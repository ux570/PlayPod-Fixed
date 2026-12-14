// SPDX-License-Identifier: AGPL-3.0-or-later
#include "loader_control.h"
#include "protocol.hpp"
#include "log_rotation.hpp"
#include "legacy_locks.hpp"
#include "stable_shellui_injector.hpp"
#if defined(OVERLAY_APP_DYNAMIC_TEXTURE_PROBE)
#include "diagnostic_lifecycle.hpp" // VINTENDO_DIAGNOSTIC_LIFECYCLE
#endif
extern "C" int pt_stub_syscall_at;
#include <ps5/kernel.h>
#include <ps5/nid.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <pthread.h>
#include <atomic>
#include <signal.h>
#include <fcntl.h>
#include <csignal>
#include <cstdlib>
#include <cerrno>
#include <cstdarg>
#ifdef OVERLAY_APP_LAB
#include <dirent.h>
#endif
#ifndef OVERLAY_BUILD
#define OVERLAY_BUILD 0ULL
#endif
#ifndef OVERLAY_MODE
#define OVERLAY_MODE 0
#endif
#if OVERLAY_MODE<0||OVERLAY_MODE>6
#error "OVERLAY_MODE must be 0 resolve, 1 observe, 2 widget, 3 input, 4 restart, 5 service, 6 audioprobe"
#endif
extern "C" {extern const unsigned char overlay_worker_blob[];extern const unsigned int overlay_worker_blob_size;
int overlay_abort_requested=0;
int sceKernelGetAppInfo(pid_t,void*);}
using namespace overlay;
#if defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
#include "../app/synthetic_video_service.hpp" // VINTENDO_SYNTHETIC_VIDEO_SERVICE
#endif
#if defined(OVERLAY_APP_VIDEO_PLAYBACK) && !defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
#include "../app/ps5_react_video_service.hpp" // VINTENDO_PS5_REACT_VIDEO_SERVICE
#endif
#if defined(OVERLAY_APP_VINTENDO) && OVERLAY_MODE==5
#include "../app/payload_manager_monitor_service.hpp" // VINTENDO_PAYLOAD_MONITOR_SERVICE
#endif
// elfldr deploys every payload as payload.elf; the start line names the mode so
// runs in overlay-loader.log stay attributable. No copy goes to external drives.
static constexpr const char* mode_names[]{"resolve","observe","widget","input","restart","service","audioprobe"};
static FILE* logfile=nullptr;
static char logpath[256];
static pthread_mutex_t log_lock=PTHREAD_MUTEX_INITIALIZER;
#ifdef OVERLAY_VINTENDO_RUNTIME
static int runtime_run_lock=-1;
#endif
static void note(const char* fmt,...){
    char line[512];va_list ap;va_start(ap,fmt);std::vsnprintf(line,sizeof line,fmt,ap);va_end(ap);
    pthread_mutex_lock(&log_lock);
    logfile=rotate_log(logfile,logpath);
    FILE* outputs[]={stderr,logfile};for(auto f:outputs)if(f){std::fprintf(f,"[overlay-loader pid=%d ms=%llu] %s\n",getpid(),(unsigned long long)now_ms(),line);std::fflush(f);}
    pthread_mutex_unlock(&log_lock);
}
static bool target(Request& r){
    int mib[]={CTL_KERN,KERN_PROC,KERN_PROC_PROC,0};std::size_t n=0;
    if(sysctl(mib,4,nullptr,&n,nullptr,0)||!n||n>16*1024*1024)return false;
    auto* data=static_cast<unsigned char*>(std::malloc(n));if(!data)return false;unsigned matches=0;
    if(!sysctl(mib,4,data,&n,nullptr,0))for(std::size_t at=0;at+sizeof(kinfo_proc)<=n;){
        auto* info=reinterpret_cast<kinfo_proc*>(data+at);
        if(info->ki_structsize<int(sizeof(kinfo_proc))||std::size_t(info->ki_structsize)>n-at)break;
        if(!std::strcmp(info->ki_comm,"SceShellUI")){r.pid=info->ki_pid;r.epoch=std::uint64_t(info->ki_start.tv_sec)*1000000+info->ki_start.tv_usec;++matches;}
        at+=info->ki_structsize;
    }
    std::free(data);return matches==1&&r.pid>1&&r.epoch;
}
static int run(){
    // kabuki-style SDK probe: works without the kernel bridge (kern.sdk_version).
    std::uint32_t sdk=0;std::size_t sdk_len=sizeof sdk;
    bool have_sdk=sysctlbyname("kern.sdk_version",&sdk,&sdk_len,nullptr,0)==0&&sdk_len==sizeof sdk;
    auto fw=kernel_get_fw_version();
    note("START build=%016llx firmware=%08x sdk=%08x mode=%s",
        (unsigned long long)OVERLAY_BUILD,fw,have_sdk?sdk:0,mode_names[OVERLAY_MODE]);
    Request r;r.build=OVERLAY_BUILD;r.mode=static_cast<Mode>(OVERLAY_MODE);
    if(!target(r)){note("REFUSED: unique ShellUI PID/start identity missing");return 1;}
#ifdef OVERLAY_VINTENDO_RUNTIME
    const auto invocation_nonce=vintendo::runtime::make_invocation_nonce(getpid());
    if(!invocation_nonce||!configure_runtime_paths(r.pid,r.epoch,invocation_nonce)||!begin_runtime_paths(getpid())){
        note("REFUSED: Vintendo run directory unavailable or lifecycle is not clean");return 1;} // VINTENDO_RUNTIME_PARENT_INIT
    std::snprintf(logpath,sizeof logpath,"%s",runtime_paths.service_log);
    char run_lock_path[640];
    if(!path(run_lock_path,sizeof run_lock_path,parent_dir,"parent.lock")||
       (runtime_run_lock=open(run_lock_path,O_CREAT|O_RDWR,0600))<0||
       flock(runtime_run_lock,LOCK_EX|LOCK_NB)){
        note("REFUSED: Vintendo run lock unavailable");return 1;}
    if(!verify_runtime_owner()){note("REFUSED: Vintendo owner record mismatch");return 1;}
#endif
#if OVERLAY_MODE==4
    // Restart mode is the documented rollback: the system respawns SceShellUI,
    // giving the next attempt a fresh PID/start identity.
    note("RESTART killing SceShellUI pid=%d epoch=%llu",r.pid,(unsigned long long)r.epoch);
    if(kill(r.pid,SIGKILL)){note("RESTART kill failed errno=%d",errno);return 1;}
    note("RESTART done; expect home screen to reload");
    return 0;
#endif
    // Lab-only: no hooks or Mono; repeat runs share the usual worker lock.
    const bool probe=r.mode==Mode::AudioProbe;
    if(probe){char p[256];path(p,sizeof p,parent_dir,"worker.lock");int fd=open(p,O_RDWR);
        if(fd>=0){bool busy=flock(fd,LOCK_EX|LOCK_NB)!=0;close(fd);
            if(busy){note("REFUSED: worker.lock busy; turn visual overlay off before audio probe");return 1;}}}
    Attempt prior;
    if(!probe&&read_file(parent_dir,"attempt.bin",prior)&&prior.signature==magic&&prior.pid==r.pid&&prior.epoch==r.epoch){
        note("REFUSED: one attempt already recorded for this ShellUI instance; inspect evidence, do not delete marker to retry");return 1;}
    std::uint32_t mono=0,kernel=0;
    if(!probe&&(kernel_dynlib_handle(r.pid,"libmonosgen-2.0.sprx",&mono)||!mono)){
        if(kernel_dynlib_handle(r.pid,"libmonosgen-2.0.0.sprx",&mono)||!mono){note("REFUSED Mono module missing");return 1;}}
    if(!probe&&(kernel_dynlib_handle(r.pid,"libkernel_sys.sprx",&kernel)||!kernel)){note("REFUSED kernel module missing");return 1;}
    std::uint32_t web=0,libc=0,system=0;
    (void)kernel_dynlib_handle(r.pid,"libkernel_web.sprx",&web);
    (void)kernel_dynlib_handle(r.pid,"libSceSystemService.sprx",&system);
    (void)kernel_dynlib_handle(r.pid,"libSceLibcInternal.sprx",&libc);
    std::uint32_t audioout=0,audioin=0,userservice=0;
    if(probe||r.mode==Mode::Service){(void)kernel_dynlib_handle(r.pid,"libSceAudioOut.sprx",&audioout);
        (void)kernel_dynlib_handle(r.pid,"libSceAudioIn.sprx",&audioin);
        (void)kernel_dynlib_handle(r.pid,"libSceUserService.sprx",&userservice);}
    for(unsigned i=0;i<FunctionCount;i++){
        if(probe&&i<RunningBigApp)continue; // never resolve Mono for the lab
        std::uint64_t address_value=0;
        if(i>=RelayThreadCreate&&i<=RelayGetSockOpt){
            if(r.mode!=Mode::Service)continue;
            // libkernel handles used by the vendored injector's pt_resolve.
            const std::uint32_t handles[]={0x1U,0x2001U};
            for(std::uint32_t handle:handles){
                address_value=kernel_dynlib_dlsym(r.pid,handle,symbols[i]);
                if(!address(address_value)){char nid[12]{};if(nid_encode(symbols[i],nid))
                    address_value=kernel_dynlib_resolve(r.pid,handle,nid);}
                if(address(address_value))break;
            }
            r.functions[i]=address(address_value)?address_value:0;
            note("RELAY %s address=0x%llx",symbols[i],(unsigned long long)r.functions[i]);continue;
        }
        if(i>=MonoGetByteClass&&i<=MonoArrayAddrWithSize){
            address_value=kernel_dynlib_dlsym(r.pid,mono,symbols[i]);
            if(!address_value){char nid[12]{};if(nid_encode(symbols[i],nid))address_value=kernel_dynlib_resolve(r.pid,mono,nid);}
            r.functions[i]=address(address_value)?address_value:0;
            note("MONO-ARRAY %s module=%u address=0x%llx%s",symbols[i],mono,
                (unsigned long long)r.functions[i],r.functions[i]?"":" MISSING (dynamic texture disabled)");continue;
        }
        if(i>=AudioOutInit&&i<=UserGetForegroundUser){
            if(!probe&&r.mode!=Mode::Service)continue;
            const auto handle=i<=AudioOutClose?audioout:i<=AudioInClose?audioin:userservice;
            std::uint64_t value=handle?kernel_dynlib_dlsym(r.pid,handle,symbols[i]):0;
            if(handle&&!address(value)){char nid[12]{};if(nid_encode(symbols[i],nid))value=kernel_dynlib_resolve(r.pid,handle,nid);}
            r.functions[i]=address(value)?value:0;
            note("AUDIO %s module=%u address=0x%llx%s",symbols[i],handle,
                (unsigned long long)r.functions[i],r.functions[i]?"":" MISSING");continue;
        }
        if(i>=RunningBigApp&&i<=SetControllerFocus){
            if(system){address_value=kernel_dynlib_dlsym(r.pid,system,symbols[i]);
                if(!address_value){char nid[12]{};if(nid_encode(symbols[i],nid))address_value=kernel_dynlib_resolve(r.pid,system,nid);}}
            if(!address(address_value)){note("optional %s missing: the overlay cannot hold the game",symbols[i]);address_value=0;}
            r.functions[i]=address_value;continue;
        }
        if(i==TargetMmap||i==TargetMunmap){
            // Plain mmap/munmap live in whichever BSD-ish module ShellUI loaded.
            const std::uint32_t candidates[3]={web,libc,kernel};
            for(std::uint32_t handle:candidates){
                if(!handle)continue;
                address_value=kernel_dynlib_dlsym(r.pid,handle,symbols[i]);
                if(!address_value){char nid[12]{};if(nid_encode(symbols[i],nid))address_value=kernel_dynlib_resolve(r.pid,handle,nid);}
                if(address(address_value)){note("resolved %s via module %u",symbols[i],handle);break;}
            }
        } else {
            auto handle=(i==QueryProtection||i==TargetMprotect)?kernel:mono;
            address_value=kernel_dynlib_dlsym(r.pid,handle,symbols[i]);
            if(!address_value){char nid[12]{};if(nid_encode(symbols[i],nid))address_value=kernel_dynlib_resolve(r.pid,handle,nid);}
        }
        if(i==ClassValueSize){r.functions[i]=address(address_value)?address_value:0;continue;}
        if(!address(address_value)){note("REFUSED: missing %s",symbols[i]);return 1;}r.functions[i]=address_value;
    }
    {alignas(16) unsigned char info[256]{};
     if(sceKernelGetAppInfo(r.pid,info)==0)std::memcpy(&r.shell_app,info,sizeof r.shell_app);
     note("ShellUI app id 0x%08x",unsigned(r.shell_app));}
    Request current;
    if(!target(current)||current.pid!=r.pid||current.epoch!=r.epoch){
        note("REFUSED: ShellUI identity changed before injection");return 1;}

































#if defined(OVERLAY_APP_DYNAMIC_TEXTURE_PROBE)
    // Completion markers are per run. A stale marker must never short-circuit a new probe.
    char diagnostic_marker_path[256];
    if(!path(diagnostic_marker_path,sizeof diagnostic_marker_path,worker_dir,"vintendo-dynamic-probe.done")){
        note("REFUSED: dynamic probe completion marker path is invalid");return 1;}
    if(std::remove(diagnostic_marker_path)!=0&&errno!=ENOENT){
        note("REFUSED: could not clear prior dynamic probe completion marker errno=%d",errno);return 1;}
#endif // VINTENDO_DIAGNOSTIC_MARKER_RESET
    r.token=(now_ms()<<17)^std::uint64_t(getpid());r.deadline_ms=now_ms()+(probe?150000:75000);
    r.run_nonce=runtime_paths.nonce;
    if(!write_file(parent_dir,"request.bin",r)){note("request write failed");return 1;}
    Attempt a;a.pid=r.pid;a.epoch=r.epoch;a.token=r.token;
    if(!probe&&!write_file(parent_dir,"attempt.bin",a))return 1;
#ifdef OVERLAY_VINTENDO_RUNTIME
    if(!set_runtime_phase(vintendo::runtime::RunPhase::Active,r.token)){
        note("REFUSED: could not activate owned Vintendo run state");return 1;}
#endif

#if defined(OVERLAY_APP_VIDEO_PLAYBACK) && !defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
    // Prepare the shared mapped ring before worker build(), then run the PS5 React
    // player in the external service. Its destructor cooperatively joins and unlinks.
    vintendo::video::Ps5ReactVideoService video_service;
    if(!video_service.prepare(worker_dir)||!video_service.start()){
        note("VIDEO service initialization failed");return 1;}
    note("VIDEO silent 320x180 H.264 service started; bounded runtime=30s");
#endif
    auto result=common_fps::ps5::inject_shellui_stable(r.pid,overlay_worker_blob,overlay_worker_blob_size,
        common_fps::ps5::StableInjectionMode::StartRendererThread,r.epoch);
    note("LOADER target=%d epoch=%llu stage=%s attached=%u mapped=%u args=%u stager=%u functions=%u bootstrap=%u thread=%u thread_rc=%d trace=%u/%u detached=%u restored=%u stopped=%u auth_restored=%u unresolved=%u first=%s",r.pid,
        (unsigned long long)r.epoch,stable_injection_stage_name(result.stage),result.attached,result.elf_loaded,result.payload_args_ready,
        result.remote_stager_ready,result.remote_functions_ready,result.bootstrap_started,
        result.pthread_create_ok,result.pthread_create_rc,result.trace_continue_seen,result.trace_stop_seen,
        result.detached,result.registers_restored,result.target_left_stopped,result.auth_restored,
        result.imports_unresolved,result.first_unresolved?result.first_unresolved:"");
    if(pt_stub_syscall_at==-1)note("getpid stub: unreadable, used +0xa");
    else if(pt_stub_syscall_at==-3)note("getpid stub: no syscall found");
    else if(pt_stub_syscall_at==-2)note("getpid stub: syscall scan not reached");
    else if(pt_stub_syscall_at>=0)note("getpid stub: syscall at +0x%x",pt_stub_syscall_at);
    if(!result.elf_loaded||!result.pthread_create_ok||!result.detached||!result.registers_restored||!result.auth_restored||result.imports_unresolved)return 1;
    int previous=999;
#if OVERLAY_MODE==5
    // Service: no fixed end. A heartbeat every second keeps the worker; on SIGTERM (or a
    // worker that stops reporting) we stop beating, ask it to stop and wait for teardown.
    std::uint64_t last_status=now_ms(),stop_at=0;
#if defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
    // Allocate/map the external ring only after the known-good PUI scene exists.
    // The worker then attaches from a later Update tick and starts frame presentation.
    vintendo::video::SyntheticVideoService synthetic_video_service;
    bool synthetic_started=false;
    const std::uint64_t synthetic_scene_deadline=now_ms()+10000;
    std::uint64_t synthetic_stop_at=0;
#endif
#if defined(OVERLAY_APP_DYNAMIC_TEXTURE_PROBE)
    const std::uint64_t diagnostic_started=last_status;
    std::uint64_t diagnostic_done_value=0;
#ifndef OVERLAY_DIAGNOSTIC_HARD_RUNTIME_MS
#define OVERLAY_DIAGNOSTIC_HARD_RUNTIME_MS 0
#endif
#endif
#if defined(OVERLAY_APP_VINTENDO)
    std::uint64_t pm_next_poll=0,pm_sequence=0;
#endif
    for(;;){
        const std::uint64_t now=now_ms();
#if defined(OVERLAY_APP_SYNTHETIC_VIDEO)
        if(!synthetic_started&&!stop_at&&now>=synthetic_scene_deadline){
            note("SYNTHETIC scene-ready timeout; producer was never started");
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);stop_at=now;}
#endif
#if defined(OVERLAY_APP_DYNAMIC_TEXTURE_PROBE)
        const bool completion_marker=read_file(worker_dir,"vintendo-dynamic-probe.done",diagnostic_done_value)&&
            diagnostic_done_value==vintendo::diagnostic::completion_magic;
        const auto stop_reason=vintendo::diagnostic::decide_stop(now,diagnostic_started,completion_marker,
            OVERLAY_DIAGNOSTIC_HARD_RUNTIME_MS);
        if(!stop_at&&stop_reason!=vintendo::diagnostic::StopReason::Continue){
            note(stop_reason==vintendo::diagnostic::StopReason::Completed?
                 "SERVICE diagnostic completed; requesting cooperative teardown":
                 "SERVICE hard diagnostic runtime limit; requesting cooperative teardown");
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);stop_at=now;
        }
#endif
        #if defined(OVERLAY_APP_VINTENDO)
        (void)vintendo::payload_monitor::service::poll(now,worker_dir,pm_next_poll,pm_sequence);
#endif
        if(!stop_at&&!overlay_cancelled()){Keepalive k;k.token=r.token;k.at_ms=now;(void)write_file(parent_dir,"keepalive.bin",k);}
        Status s;
        if(read_file(parent_dir,"status.bin",s)&&s.signature==magic&&s.token==r.token&&s.at_ms<=now+1000&&now<=s.at_ms+2000){
            last_status=now;
#if defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
            if(!synthetic_started&&!stop_at&&s.widgets_created==1&&s.widget_removed==0){
                note("SYNTHETIC PUI scene ready; now creating isolated shared-frame ring");
                if(!synthetic_video_service.prepare(worker_dir)||!synthetic_video_service.start()){
                    note("SYNTHETIC producer initialization failed after scene-ready checkpoint");
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);stop_at=now;
                }else{
                    synthetic_started=true;synthetic_stop_at=now_ms()+13000;
                    note("SYNTHETIC producer started after scene-ready; target=30Hz; producer limit=12s; no decoder/FFmpeg");
                }
            }
#endif
            if(int(s.state)!=previous){note("STATE=%d updates=%llu widgets=%d/%d text=%u pad=%llu chords=%u hooks=%d/%d",
                int(s.state),(unsigned long long)s.updates,s.widgets_created,s.widget_removed,s.text_updates,
                (unsigned long long)s.pad_polls,s.chords,s.hook_removed,s.hook_installed);previous=int(s.state);}
                                                if(s.state==State::Passed&&s.hook_installed>0&&s.hook_removed==s.hook_installed){
#ifdef OVERLAY_VINTENDO_RUNTIME
                if(s.widgets_created!=1||s.widget_removed!=1){note("LIFECYCLE refusal: scene removal not verified");return 1;}
                vintendo::runtime::WorkerExitRecord exit_record{};
                const auto exit_deadline=now_ms()+2500;
                while(now_ms()<exit_deadline&&!vintendo::runtime::read_worker_exit(runtime_paths,exit_record))usleep(50000);
                if(exit_record.token!=r.token||exit_record.state!=static_cast<std::int32_t>(State::Passed)||
                   exit_record.hook_installed!=s.hook_installed||exit_record.hook_removed!=s.hook_removed||
                   exit_record.widgets_created!=s.widgets_created||exit_record.widget_removed!=s.widget_removed){
                    note("LIFECYCLE refusal: worker exit or cleanup proof incomplete; run remains blocked");return 1;}
                // Reconcile the service phase only after the worker's nonce-bound
                // teardown proof is complete. This handles both the normal signal
                // path and an externally requested cooperative stop without
                // weakening the CLEAN gate.
                if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token)){
                    note("LIFECYCLE refusal: verified worker exit but owned ACTIVE->STOPPING transition failed; run remains blocked");return 1;}
                note("LIFECYCLE phase=STOPPING nonce=%016llx worker_exit_fence=1 scene=1 hooks=%d/%d",
                    (unsigned long long)runtime_paths.nonce,s.hook_removed,s.hook_installed);
                usleep(250000); // allow the acknowledged remote entrypoint to return before releasing the epoch gate
                Status quiescent{};
                if(!read_file(parent_dir,"status.bin",quiescent)){
                    note("LIFECYCLE refusal: post-exit status record unreadable; run remains blocked");return 1;}
                if(quiescent.token!=r.token){note("LIFECYCLE refusal: post-exit status token mismatch; run remains blocked");return 1;}
                if(quiescent.state!=State::Passed){note("LIFECYCLE refusal: post-exit worker state is not Passed; run remains blocked");return 1;}
                if(quiescent.hook_removed!=quiescent.hook_installed||quiescent.hook_installed!=s.hook_installed){
                    note("LIFECYCLE refusal: post-exit hook restoration counts mismatch; run remains blocked");return 1;}
                if(quiescent.widgets_created!=1||quiescent.widget_removed!=1){
                    note("LIFECYCLE refusal: post-exit scene removal counts mismatch; run remains blocked");return 1;}
                if(!mark_runtime_clean(r.token)){
                    note("LIFECYCLE refusal: verified STOPPING run could not transition to CLEAN; run remains blocked");return 1;}
                note("LIFECYCLE clean nonce=%016llx worker_exit_fence=1 scene=1 hooks=%d/%d",
                    (unsigned long long)runtime_paths.nonce,s.hook_removed,s.hook_installed);
#endif
                return 0;}
            if(int(s.state)<0)return 1;}
#if defined(OVERLAY_APP_SYNTHETIC_VIDEO) && OVERLAY_MODE==5
        if(!stop_at&&synthetic_started&&(now>=synthetic_stop_at||!synthetic_video_service.running())){
            note("SYNTHETIC bounded producer complete; requesting worker scene cleanup");
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);stop_at=now;}
#endif
        if(!stop_at&&(overlay_cancelled()||now-last_status>15000)){
            note(overlay_cancelled()?"SERVICE stop requested":"SERVICE worker stopped reporting");
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);stop_at=now;}
        if(stop_at&&now-stop_at>10000){note("SERVICE teardown not confirmed; inspect overlay-worker.log");return 1;}
        usleep(250000);
    }
#endif
    while(now_ms()<r.deadline_ms+(probe?2000:0)&&!overlay_cancelled()){
        Status s;if(read_file(parent_dir,"status.bin",s)&&s.signature==magic&&s.token==r.token&&s.at_ms<=now_ms()+1000&&now_ms()<=s.at_ms+2000){
            if(int(s.state)!=previous){note("STATE=%d updates=%llu game=%d root=%d widgets=%d/%d text=%u pad=%llu share=%u chords=%u doubles=%u hooks=%d/%d",
                int(s.state),(unsigned long long)s.updates,s.game_found,s.root_found,s.widgets_created,s.widget_removed,
                s.text_updates,(unsigned long long)s.pad_polls,s.share_events,s.chords,s.double_presses,s.hook_removed,s.hook_installed);
                previous=int(s.state);}
            if(s.state==State::Resolved||(probe&&s.state==State::Passed))return 0;
                                                if(s.state==State::Passed&&s.hook_installed>0&&s.hook_removed==s.hook_installed){
#ifdef OVERLAY_VINTENDO_RUNTIME
                if(s.widgets_created!=1||s.widget_removed!=1){note("LIFECYCLE refusal: scene removal not verified");return 1;}
                vintendo::runtime::WorkerExitRecord exit_record{};
                const auto exit_deadline=now_ms()+2500;
                while(now_ms()<exit_deadline&&!vintendo::runtime::read_worker_exit(runtime_paths,exit_record))usleep(50000);
                if(exit_record.token!=r.token||exit_record.state!=static_cast<std::int32_t>(State::Passed)||
                   exit_record.hook_installed!=s.hook_installed||exit_record.hook_removed!=s.hook_removed||
                   exit_record.widgets_created!=s.widgets_created||exit_record.widget_removed!=s.widget_removed){
                    note("LIFECYCLE refusal: worker exit or cleanup proof incomplete; run remains blocked");return 1;}
                // Reconcile the service phase only after the worker's nonce-bound
                // teardown proof is complete. This handles both the normal signal
                // path and an externally requested cooperative stop without
                // weakening the CLEAN gate.
                if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token)){
                    note("LIFECYCLE refusal: verified worker exit but owned ACTIVE->STOPPING transition failed; run remains blocked");return 1;}
                note("LIFECYCLE phase=STOPPING nonce=%016llx worker_exit_fence=1 scene=1 hooks=%d/%d",
                    (unsigned long long)runtime_paths.nonce,s.hook_removed,s.hook_installed);
                usleep(250000); // allow the acknowledged remote entrypoint to return before releasing the epoch gate
                Status quiescent{};
                if(!read_file(parent_dir,"status.bin",quiescent)){
                    note("LIFECYCLE refusal: post-exit status record unreadable; run remains blocked");return 1;}
                if(quiescent.token!=r.token){note("LIFECYCLE refusal: post-exit status token mismatch; run remains blocked");return 1;}
                if(quiescent.state!=State::Passed){note("LIFECYCLE refusal: post-exit worker state is not Passed; run remains blocked");return 1;}
                if(quiescent.hook_removed!=quiescent.hook_installed||quiescent.hook_installed!=s.hook_installed){
                    note("LIFECYCLE refusal: post-exit hook restoration counts mismatch; run remains blocked");return 1;}
                if(quiescent.widgets_created!=1||quiescent.widget_removed!=1){
                    note("LIFECYCLE refusal: post-exit scene removal counts mismatch; run remains blocked");return 1;}
                if(!mark_runtime_clean(r.token)){
                    note("LIFECYCLE refusal: verified STOPPING run could not transition to CLEAN; run remains blocked");return 1;}
                note("LIFECYCLE clean nonce=%016llx worker_exit_fence=1 scene=1 hooks=%d/%d",
                    (unsigned long long)runtime_paths.nonce,s.hook_removed,s.hook_installed);
#endif
                return 0;}
            if(int(s.state)<0)return 1;
        }
        usleep(100000);
    }
    if(probe){note("AUDIOPROBE deadline/stop; worker has independent deadline; inspect overlay-worker.log");return 1;}
        #ifdef OVERLAY_VINTENDO_RUNTIME
        if(!set_runtime_phase(vintendo::runtime::RunPhase::Stopping,r.token))
            note("LIFECYCLE warning: STOPPING transition failed; relaunch remains blocked");
        #endif
        (void)write_file(parent_dir,"stop.bin",r.token);note("deadline/stop; worker has independent deadline; inspect overlay-worker.log");return 1;
}
static void stop(int){overlay_cancel();}
#ifdef OVERLAY_APP_LAB
// Prune abandoned lab rasters outside the worker so worker imports stay minimal.
static void prune_abandoned_lab_files(){
    char dir_path[256];
    if(!path(dir_path,sizeof dir_path,parent_dir,"lab"))return;
    DIR* dir=opendir(dir_path);if(!dir)return;
    for(unsigned i=0;i<512;i++){
        const dirent* entry=readdir(dir);if(!entry)break;
        const char* name=entry->d_name;
        if(std::strncmp(name,"pill_",5)!=0)continue;
        const std::size_t n=std::strlen(name);
        const bool is_png=(n>9&&!std::strcmp(name+n-4,".png"))||(n>13&&!std::strcmp(name+n-8,".png.tmp"));
        if(!is_png)continue;
        char file[320];
        if(path(file,sizeof file,dir_path,name))(void)std::remove(file);
    }
    closedir(dir);
}
#endif
#if OVERLAY_MODE!=5 // the service runs its loader in its own process (main)
static void* thread_main(void*){return reinterpret_cast<void*>(std::intptr_t(run()));}
#endif
extern "C" int sceKernelSetProcessName(const char* name);
int main(){
#ifdef OVERLAY_VINTENDO_RUNTIME
    vintendo::runtime::Paths service_lock_paths{};
    if(!vintendo::runtime::derive_paths(OVERLAY_BUILD,0,1,service_lock_paths))return 1;
    int lock=vintendo::runtime::acquire_service_lock(service_lock_paths);
    if(lock<0)return 1;
    if(!vintendo::runtime::bootstrap_log_path(logpath,sizeof logpath,OVERLAY_BUILD)){close(lock);return 1;}
#else
    int lock=-1;
#endif    // Payload managers list elfldr's processes as payload.elf: say whose this one is.
#if OVERLAY_MODE==5
#ifdef OVERLAY_VINTENDO_RUNTIME
    sceKernelSetProcessName("vintendo-native-ui.elf");
#else
    sceKernelSetProcessName("dcord-overlay.elf");
#endif
#elif OVERLAY_MODE==4
    sceKernelSetProcessName("dcord-overlay-restart.elf");
#endif
#ifdef OVERLAY_VINTENDO_RUNTIME
    logfile=std::fopen(logpath,"a");
    if(!logfile){if(lock>=0)close(lock);return 1;}
#else
    if(mkdir("/data/dcord",0700)&&errno!=EEXIST)return 1;
    if(mkdir(parent_dir,0700)&&errno!=EEXIST)return 1;
    if(mkdir(parent_logs,0700)&&errno!=EEXIST)return 1;
    char p[256];path(p,sizeof p,parent_dir,"parent.lock");lock=open(p,O_CREAT|O_RDWR,0600);
    path(logpath,sizeof logpath,parent_logs,"overlay-loader.log");
#if OVERLAY_MODE!=4
    if(lock<0||flock(lock,LOCK_EX|LOCK_NB)){
#if OVERLAY_MODE==6
        logfile=std::fopen(logpath,"a");
        note("REFUSED: parent.lock busy/unavailable; turn visual overlay off before audio probe");
        if(logfile)std::fclose(logfile);
#endif
        return 1;}
#endif
    logfile=std::fopen(logpath,"a");
#endif
#if OVERLAY_MODE!=4
    // Old workers use different runtime files and locks. Never run two engines at once;
    // leave their files untouched. Restart mode may reload ShellUI to retire the old worker.
#ifndef OVERLAY_VINTENDO_RUNTIME
    const auto legacy=probe_legacy_locks();
    if(legacy==LegacyLocks::unavailable){note("REFUSED: cannot check legacy overlay lock");return 1;}
    if(legacy==LegacyLocks::busy){note("REFUSED: legacy overlay still running; reload the home screen or reboot");return 1;}
#endif
#endif
#ifdef OVERLAY_APP_LAB
    prune_abandoned_lab_files();
#endif
    std::signal(SIGTERM,stop);std::signal(SIGINT,stop);
#if OVERLAY_MODE==5
    // Service: one process (it was a parent watching a forked loader; payload managers listed
    // both as dcord-overlay.elf). The loader runs in a thread; this one is its watchdog and
    // ends the whole process if the loader hangs, which also ends its tracing of ShellUI.
    static std::atomic<int> loader_done{0};static std::intptr_t loader_result=1;
    struct Loader{static void* go(void*){loader_result=std::intptr_t(run());loader_done.store(1);return nullptr;}};
    auto began=now_ms();
    {pthread_attr_t attr;pthread_t loader;if(pthread_attr_init(&attr))return 1;
        int rc=pthread_attr_setstacksize(&attr,2*1024*1024);if(!rc)rc=pthread_create(&loader,&attr,Loader::go,nullptr);
        pthread_attr_destroy(&attr);if(rc)return 1;
        for(bool asked=false;!loader_done.load();usleep(50000)){
            // The watchdog only counts while the worker is not reporting.
            {Status s;if(read_file(parent_dir,"status.bin",s)&&s.signature==magic&&s.state==State::Observing&&
                 s.at_ms<=now_ms()+1000&&now_ms()<=s.at_ms+2000&&!overlay_cancelled())began=now_ms();}
            auto elapsed=now_ms()-began;
            if(!asked&&elapsed>=80000){overlay_cancel();asked=true;} // the loader stops beating, asks the worker to stop
            if(elapsed>=90000){overlay_watchdog_cutoff();}}
        pthread_join(loader,nullptr);}
    const int status=int(loader_result)<<8; // as a child's exit status was logged
#else
    auto began=now_ms();pid_t child=fork();if(child<0)return 1;
    if(!child){pthread_attr_t attr;pthread_t worker;if(pthread_attr_init(&attr))_exit(1);
        int rc=pthread_attr_setstacksize(&attr,2*1024*1024);if(!rc)rc=pthread_create(&worker,&attr,thread_main,nullptr);
        pthread_attr_destroy(&attr);if(rc)_exit(1);void* result=nullptr;if(pthread_join(worker,&result))_exit(1);_exit(int(reinterpret_cast<std::intptr_t>(result)));}
    int status=0;bool signaled=false;
    for(;;){auto rc=waitpid(child,&status,WNOHANG);if(rc==child)break;if(rc<0&&errno!=EINTR)return 1;
#if OVERLAY_MODE==5
        // Service lives on: the watchdog only counts while the worker is not reporting.
        {Status s;if(read_file(parent_dir,"status.bin",s)&&s.signature==magic&&s.state==State::Observing&&
             s.at_ms<=now_ms()+1000&&now_ms()<=s.at_ms+2000&&!overlay_cancelled())began=now_ms();}
#endif
        auto elapsed=now_ms()-began;if(!signaled&&(overlay_cancelled()||elapsed>=(OVERLAY_MODE==6?160000:80000))){kill(child,SIGTERM);signaled=true;}
        if(elapsed>=(OVERLAY_MODE==6?170000:90000)){kill(child,SIGKILL);while(waitpid(child,&status,0)<0&&errno==EINTR){}break;}usleep(50000);}
#endif
#ifdef OVERLAY_VINTENDO_RUNTIME
    if(runtime_run_lock>=0){close(runtime_run_lock);runtime_run_lock=-1;}
#endif
    note("worker status=0x%x",status);if(lock>=0)close(lock);if(logfile)std::fclose(logfile);
    return WIFEXITED(status)?WEXITSTATUS(status):1;
}
