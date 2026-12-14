// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

namespace vintendo::runtime {

#ifndef VINTENDO_RUNTIME_ROOT
#define VINTENDO_RUNTIME_ROOT "/user/data/vintendo-native-ui"
#endif

inline constexpr std::uint64_t owner_magic=0x32524e54564e4956ULL; // VINTRO2
inline constexpr std::uint64_t lifecycle_magic=0x33464c54564e4956ULL; // VINTLF3
inline constexpr std::uint64_t worker_exit_magic=0x33584554564e4956ULL; // VINTEX3
inline constexpr char root_path[]=VINTENDO_RUNTIME_ROOT;

enum class RunPhase:std::uint32_t {Starting=1,Active=2,Stopping=3,Clean=4};

struct LifecycleRecord {
    std::uint64_t magic=lifecycle_magic,build_id=0,epoch=0,nonce=0,updated_ms=0,token=0;
    std::int32_t shell_pid=0,service_pid=0;
    RunPhase phase=RunPhase::Starting;
    std::uint32_t size=sizeof(LifecycleRecord);
};
struct OwnerRecord {
    std::uint64_t magic=owner_magic,build_id=0,epoch=0,nonce=0;
    std::int32_t shell_pid=0,service_pid=0;
    std::uint32_t size=sizeof(OwnerRecord);
};
struct WorkerExitRecord {
    std::uint64_t magic=worker_exit_magic,build_id=0,epoch=0,nonce=0,token=0;
    std::int32_t shell_pid=0,state=0,hook_installed=0,hook_removed=0,widgets_created=0,widget_removed=0;
    std::uint32_t size=sizeof(WorkerExitRecord);
};
// Previous production builds used one build/epoch directory without a
// lifecycle journal. These prefixes let the first nonce build adopt an
// existing epoch only when its recorded cleanup is demonstrably complete.
struct LegacyOwnerRecord {
    std::uint64_t magic=owner_magic,build_id=0,epoch=0;
    std::int32_t shell_pid=0;
    std::uint32_t size=sizeof(LegacyOwnerRecord);
};
struct LegacyStatusEvidence {
    std::uint64_t signature=0,token=0,at_ms=0,updates=0;
    std::int32_t state=0;
    std::uint32_t scene_attempts=0;
    std::int32_t game_found=0,root_found=0,hook_installed=0,hook_removed=0;
    std::int32_t widgets_created=0,widget_removed=0,text_updates=0,create_attempts=0;
};
struct LegacyAttemptRecord {
    std::uint64_t signature=0,epoch=0,token=0;
    std::int32_t pid=0;
    std::uint32_t reserved=0;
};
static_assert(sizeof(LegacyOwnerRecord)==32&&sizeof(LegacyAttemptRecord)==32&&sizeof(LegacyStatusEvidence)==72);
struct Paths {
    std::uint64_t build_id=0,epoch=0,nonce=0;
    std::int32_t shell_pid=0;
    char run_id[112]{};
    char root[256]{},runs_dir[320]{},locks_dir[320]{},run_dir[512]{};
    char ipc_dir[544]{},temp_dir[544]{},logs_dir[544]{},assets_dir[544]{};
    char owner_file[576]{},lifecycle_file[576]{},epoch_lifecycle_file[576]{},
         worker_exit_file[576]{},service_lock[384]{},service_log[640]{},worker_log[640]{};
};

inline std::uint64_t now_ms(){timespec t{};if(::clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return std::uint64_t(t.tv_sec)*1000+std::uint64_t(t.tv_nsec)/1000000;}
inline std::uint64_t make_invocation_nonce(std::int32_t service_pid){
    timespec t{};if(::clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    std::uint64_t n=(std::uint64_t(t.tv_sec)*1000000000ULL+std::uint64_t(t.tv_nsec));
    n^=(std::uint64_t(static_cast<std::uint32_t>(service_pid))<<32);
    return n?n:1;
}

inline bool derive_paths(std::uint64_t build_id,std::int32_t shell_pid,std::uint64_t epoch,Paths& p,
                         const char* root=root_path,std::uint64_t nonce=0){
    if(!build_id||shell_pid<0||!epoch||!root||!*root)return false;
    p={};p.build_id=build_id;p.shell_pid=shell_pid;p.epoch=epoch;p.nonce=nonce;
    if(std::snprintf(p.root,sizeof p.root,"%s",root)<=0||std::strlen(root)>=sizeof p.root)return false;
    int n=std::snprintf(p.run_id,sizeof p.run_id,"%016llx-%016llx-%016llx",
        static_cast<unsigned long long>(build_id),static_cast<unsigned long long>(epoch),
        static_cast<unsigned long long>(nonce));
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.run_id)return false;
    n=std::snprintf(p.runs_dir,sizeof p.runs_dir,"%s/runs",root);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.runs_dir)return false;
    n=std::snprintf(p.locks_dir,sizeof p.locks_dir,"%s/locks",root);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.locks_dir)return false;
    n=std::snprintf(p.run_dir,sizeof p.run_dir,"%s/%s",p.runs_dir,p.run_id);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.run_dir)return false;
    auto child=[&](char* out,std::size_t cap,const char* name){
        const int x=std::snprintf(out,cap,"%s/%s",p.run_dir,name);
        return x>0&&static_cast<std::size_t>(x)<cap;};
    if(!child(p.ipc_dir,sizeof p.ipc_dir,"ipc")||!child(p.temp_dir,sizeof p.temp_dir,"tmp")||
       !child(p.logs_dir,sizeof p.logs_dir,"logs")||!child(p.assets_dir,sizeof p.assets_dir,"assets"))return false;
    n=std::snprintf(p.owner_file,sizeof p.owner_file,"%s/owner.bin",p.run_dir);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.owner_file)return false;
    n=std::snprintf(p.lifecycle_file,sizeof p.lifecycle_file,"%s/lifecycle.bin",p.run_dir);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.lifecycle_file)return false;
    n=std::snprintf(p.worker_exit_file,sizeof p.worker_exit_file,"%s/worker-exit.bin",p.ipc_dir);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.worker_exit_file)return false;
    n=std::snprintf(p.epoch_lifecycle_file,sizeof p.epoch_lifecycle_file,"%s/epoch-%016llx.state",
        p.locks_dir,static_cast<unsigned long long>(epoch));
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.epoch_lifecycle_file)return false;
    n=std::snprintf(p.service_lock,sizeof p.service_lock,"%s/service.lock",p.locks_dir);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.service_lock)return false;
    n=std::snprintf(p.service_log,sizeof p.service_log,"%s/service.log",p.logs_dir);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof p.service_log)return false;
    n=std::snprintf(p.worker_log,sizeof p.worker_log,"%s/worker.log",p.logs_dir);
    return n>0&&static_cast<std::size_t>(n)<sizeof p.worker_log;
}

inline bool is_real_directory(const char* path){
    struct stat st{};return path&&::lstat(path,&st)==0&&S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode);
}
inline bool ensure_directory(const char* path){
    if(!path||!*path)return false;
    if(is_real_directory(path))return true;
    struct stat st{};
    if(::lstat(path,&st)==0)return false;
    if(errno!=ENOENT)return false;
    if(::mkdir(path,0700)==0)return is_real_directory(path);
    return errno==EEXIST&&is_real_directory(path);
}
inline bool ensure_tree(const char* path){
    if(!path||path[0]!='/')return false;
    char prefix[768]{};const std::size_t len=std::strlen(path);if(len>=sizeof prefix)return false;
    std::memcpy(prefix,path,len+1);
    for(char* p=prefix+1;*p;++p)if(*p=='/'){
        *p=0;const bool ok=ensure_directory(prefix);*p='/';if(!ok)return false;
    }
    return ensure_directory(prefix);
}
inline bool ensure_layout(const Paths& p){return ensure_tree(p.root)&&ensure_tree(p.runs_dir)&&ensure_tree(p.locks_dir);}

inline bool read_exact_record(const char* path,void* out,std::size_t size){
    const int fd=::open(path,O_RDONLY|O_NONBLOCK
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    if(fd<0)return false;
    struct stat st{};bool ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size==static_cast<off_t>(size);
    if(ok)ok=::read(fd,out,size)==static_cast<ssize_t>(size);
    ::close(fd);return ok;
}
inline bool read_prefix_record(const char* path,void* out,std::size_t size){
    const int fd=::open(path,O_RDONLY|O_NONBLOCK
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    if(fd<0)return false;
    struct stat st{};bool ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size>=static_cast<off_t>(size);
    if(ok)ok=::read(fd,out,size)==static_cast<ssize_t>(size);
    ::close(fd);return ok;
}
inline bool atomic_record(const char* path,const void* record,std::size_t size,std::int32_t pid,std::uint64_t nonce){
    char temp[768]{};const int n=std::snprintf(temp,sizeof temp,"%s.tmp.%d.%016llx",path,pid,
        static_cast<unsigned long long>(nonce));
    if(n<=0||static_cast<std::size_t>(n)>=sizeof temp)return false;
    const int fd=::open(temp,O_WRONLY|O_CREAT|O_EXCL
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0)return false;
    bool ok=::write(fd,record,size)==static_cast<ssize_t>(size)&&::fsync(fd)==0;
    const int close_rc=::close(fd);if(close_rc)ok=false;
    if(ok)ok=::rename(temp,path)==0;
    if(ok){
        char parent[768]{};const std::size_t length=std::strlen(path);
        if(length>=sizeof parent)ok=false;
        else{
            std::memcpy(parent,path,length+1);
            char* slash=std::strrchr(parent,'/');
            if(!slash)ok=false;
            else{
                *slash=0;
                const int dir=::open(parent,O_RDONLY
#ifdef O_DIRECTORY
                    |O_DIRECTORY
#endif
                );
                if(dir<0)ok=false;
                else{if(::fsync(dir)!=0)ok=false;::close(dir);}
            }
        }
    }
    if(!ok)::unlink(temp);
    return ok;
}

inline bool read_lifecycle(const char* path,LifecycleRecord& record,bool& missing){
    missing=false;const int fd=::open(path,O_RDONLY|O_NONBLOCK
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    if(fd<0){missing=errno==ENOENT;return false;}
    struct stat st{};bool ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size==static_cast<off_t>(sizeof record);
    if(ok)ok=::read(fd,&record,sizeof record)==static_cast<ssize_t>(sizeof record);
    ::close(fd);
    return ok&&record.magic==lifecycle_magic&&record.size==sizeof record&&record.build_id&&record.epoch&&
        record.nonce&&record.shell_pid>1&&record.service_pid>1&&
        (record.phase==RunPhase::Starting||record.phase==RunPhase::Active||
         record.phase==RunPhase::Stopping||record.phase==RunPhase::Clean);
}
inline bool verify_owner(const Paths& p);
inline bool same_invocation(const LifecycleRecord& r,const Paths& p){
    return r.magic==lifecycle_magic&&r.size==sizeof r&&r.build_id==p.build_id&&r.epoch==p.epoch&&
        r.nonce==p.nonce&&(p.shell_pid<=1||r.shell_pid==p.shell_pid);
}
inline bool legacy_epoch_is_clean(const Paths& p,bool& found);
inline bool write_phase(const Paths& p,std::int32_t service_pid,RunPhase next,std::uint64_t token=0){
    if(!p.nonce||service_pid<=1||!verify_owner(p))return false;
    LifecycleRecord current{};bool missing=false;
    const bool have=read_lifecycle(p.epoch_lifecycle_file,current,missing);
    if(!have||missing||!same_invocation(current,p)||current.service_pid!=service_pid)return false;
    const bool allowed=(current.phase==RunPhase::Starting&&next==RunPhase::Active)||
        ((current.phase==RunPhase::Active||current.phase==RunPhase::Stopping)&&next==RunPhase::Stopping)||
        (current.phase==RunPhase::Stopping&&next==RunPhase::Clean);
    if(!allowed)return false;
    current.phase=next;current.updated_ms=now_ms();if(token)current.token=token;
    if(!atomic_record(p.lifecycle_file,&current,sizeof current,service_pid,p.nonce))return false;
    return atomic_record(p.epoch_lifecycle_file,&current,sizeof current,service_pid,p.nonce);
}
inline bool begin_run(const Paths& p,std::int32_t service_pid){
    if(!p.nonce||p.shell_pid<=1||service_pid<=1||!ensure_layout(p))return false;
    LifecycleRecord previous{};bool missing=false;
    const bool have=read_lifecycle(p.epoch_lifecycle_file,previous,missing);
    if(!have&&!missing)return false; // corrupt or ambiguous lifecycle state is fail-closed
    if(have&&(previous.epoch!=p.epoch||previous.shell_pid!=p.shell_pid||previous.phase!=RunPhase::Clean))return false;
    if(missing){bool legacy_found=false;if(!legacy_epoch_is_clean(p,legacy_found))return false;}
    LifecycleRecord starting{};starting.build_id=p.build_id;starting.epoch=p.epoch;starting.nonce=p.nonce;
    starting.shell_pid=p.shell_pid;starting.service_pid=service_pid;starting.phase=RunPhase::Starting;
    starting.updated_ms=now_ms();
    if(!atomic_record(p.epoch_lifecycle_file,&starting,sizeof starting,service_pid,p.nonce))return false;
    if(::mkdir(p.run_dir,0700)!=0)return false; // nonce makes each invocation's evidence immutable
    const char* children[]={p.ipc_dir,p.temp_dir,p.logs_dir,p.assets_dir};
    for(const char* child:children)if(::mkdir(child,0700)!=0)return false; // leave STARTING on any partial failure
    const int fd=::open(p.owner_file,O_WRONLY|O_CREAT|O_EXCL
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0)return false;
    const OwnerRecord owner{owner_magic,p.build_id,p.epoch,p.nonce,p.shell_pid,service_pid,sizeof(OwnerRecord)};
    bool ok=::write(fd,&owner,sizeof owner)==static_cast<ssize_t>(sizeof owner)&&::fsync(fd)==0;
    if(::close(fd)!=0)ok=false;
    if(!ok)return false;
    return atomic_record(p.lifecycle_file,&starting,sizeof starting,service_pid,p.nonce);
}
// Compatibility path for the separate decoder-only experiment. Production
// ShellUI services must use begin_run() and the phase/exit proof lifecycle.
inline bool create_run(const Paths& p){
    if(p.nonce)return begin_run(p,static_cast<std::int32_t>(::getpid()));
    if(!ensure_layout(p)||::mkdir(p.run_dir,0700)!=0)return false;
    const char* children[]={p.ipc_dir,p.temp_dir,p.logs_dir,p.assets_dir};
    for(const char* child:children)if(::mkdir(child,0700)!=0)return false;
    const int fd=::open(p.owner_file,O_WRONLY|O_CREAT|O_EXCL
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0)return false;
    const auto pid=static_cast<std::int32_t>(::getpid());
    const OwnerRecord owner{owner_magic,p.build_id,p.epoch,0,p.shell_pid>1?p.shell_pid:pid,pid,sizeof(OwnerRecord)};
    bool ok=::write(fd,&owner,sizeof owner)==static_cast<ssize_t>(sizeof owner)&&::fsync(fd)==0;
    if(::close(fd)!=0)ok=false;
    return ok;
}
inline bool lock_is_idle(const char* path){
    const int fd=::open(path,O_RDWR
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    if(fd<0)return false;
    const bool idle=::flock(fd,LOCK_EX|LOCK_NB)==0;
    if(idle)(void)::flock(fd,LOCK_UN);
    ::close(fd);return idle;
}
inline bool legacy_run_is_clean(const Paths& p,const char* run_dir){
    auto child=[](char* out,std::size_t cap,const char* dir,const char* name){
        const int n=std::snprintf(out,cap,"%s/%s",dir,name);return n>0&&static_cast<std::size_t>(n)<cap;};
    char owner_path[768]{},status_path[768]{},worker_lock_path[768]{},parent_lock_path[768]{},attempt_path[768]{};
    char ipc_dir[768]{};
    if(!child(ipc_dir,sizeof ipc_dir,run_dir,"ipc")||!is_real_directory(ipc_dir)||
       !child(owner_path,sizeof owner_path,run_dir,"owner.bin")||
       !child(status_path,sizeof status_path,run_dir,"ipc/status.bin")||
       !child(worker_lock_path,sizeof worker_lock_path,run_dir,"ipc/worker.lock")||
       !child(parent_lock_path,sizeof parent_lock_path,run_dir,"ipc/parent.lock")||
       !child(attempt_path,sizeof attempt_path,run_dir,"ipc/attempt.bin"))return false;
    LegacyOwnerRecord owner{};
    if(!read_exact_record(owner_path,&owner,sizeof owner)||owner.magic!=owner_magic||
       owner.size!=sizeof owner||owner.epoch!=p.epoch||owner.shell_pid!=p.shell_pid)return false;
    LegacyStatusEvidence status{};
    if(!read_prefix_record(status_path,&status,sizeof status)||status.signature!=0x31434f504c564f44ULL||
       !status.token||status.state!=3||status.hook_installed<=0||status.hook_removed!=status.hook_installed||
       status.widgets_created!=1||status.widget_removed!=1)return false;
    struct stat attempt_stat{};LegacyAttemptRecord attempt{};
    if(::lstat(attempt_path,&attempt_stat)==0){
        if(!S_ISREG(attempt_stat.st_mode)||!read_exact_record(attempt_path,&attempt,sizeof attempt)||
           attempt.signature!=status.signature||attempt.epoch!=p.epoch||attempt.pid!=p.shell_pid||attempt.token!=status.token)return false;
    }else if(errno!=ENOENT)return false;
    return lock_is_idle(worker_lock_path)&&lock_is_idle(parent_lock_path);
}
inline bool legacy_epoch_is_clean(const Paths& p,bool& found){
    found=false;char epoch_text[24]{};
    const int epoch_len=std::snprintf(epoch_text,sizeof epoch_text,"%016llx",static_cast<unsigned long long>(p.epoch));
    if(epoch_len!=16)return false;
    DIR* dir=::opendir(p.runs_dir);if(!dir)return false;
    bool clean=true;
    for(dirent* entry=::readdir(dir);entry;entry=::readdir(dir)){
        const char* name=entry->d_name;
        if(std::strlen(name)!=33||name[16]!='-'||std::strncmp(name+17,epoch_text,16))continue;
        char run_dir[768]{};const int n=std::snprintf(run_dir,sizeof run_dir,"%s/%s",p.runs_dir,name);
        if(n<=0||static_cast<std::size_t>(n)>=sizeof run_dir){clean=false;break;}
        if(!is_real_directory(run_dir))continue;
        found=true;
        if(!legacy_run_is_clean(p,run_dir)){clean=false;break;}
    }
    ::closedir(dir);return clean;
}
inline bool read_worker_exit(const Paths& p,WorkerExitRecord& exit_record){
    return read_exact_record(p.worker_exit_file,&exit_record,sizeof exit_record)&&
        exit_record.magic==worker_exit_magic&&exit_record.size==sizeof exit_record&&
        exit_record.build_id==p.build_id&&exit_record.epoch==p.epoch&&exit_record.nonce==p.nonce&&
        exit_record.shell_pid==p.shell_pid&&exit_record.token!=0;
}
inline bool write_worker_exit(const Paths& p,std::uint64_t token,std::int32_t state,
                              std::int32_t hooks_installed,std::int32_t hooks_removed,
                              std::int32_t widgets_created,std::int32_t widget_removed){
    if(!verify_owner(p)||!p.nonce||!token)return false;
    WorkerExitRecord r{};r.build_id=p.build_id;r.epoch=p.epoch;r.nonce=p.nonce;r.token=token;
    r.shell_pid=p.shell_pid;r.state=state;r.hook_installed=hooks_installed;r.hook_removed=hooks_removed;
    r.widgets_created=widgets_created;r.widget_removed=widget_removed;
    const int fd=::open(p.worker_exit_file,O_WRONLY|O_CREAT|O_EXCL
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0)return false;
    bool ok=::write(fd,&r,sizeof r)==static_cast<ssize_t>(sizeof r)&&::fsync(fd)==0;
    if(::close(fd)!=0)ok=false;
    return ok;
}
inline bool mark_clean(const Paths& p,std::int32_t service_pid,std::uint64_t token){
    WorkerExitRecord exit_record{};
    if(!read_worker_exit(p,exit_record)||exit_record.token!=token||exit_record.state!=3||
       exit_record.hook_installed<=0||exit_record.hook_removed!=exit_record.hook_installed||
       exit_record.widgets_created!=1||exit_record.widget_removed!=1)return false;
    return write_phase(p,service_pid,RunPhase::Clean,token);
}
inline bool verify_owner(const Paths& p){
    OwnerRecord owner{};
    if(!read_exact_record(p.owner_file,&owner,sizeof owner)||owner.magic!=owner_magic||owner.size!=sizeof owner||
       owner.build_id!=p.build_id||owner.nonce!=p.nonce||owner.epoch!=p.epoch||owner.shell_pid<=1||
       (p.shell_pid>1&&owner.shell_pid!=p.shell_pid))return false;
    LifecycleRecord state{};bool missing=false;
    return read_lifecycle(p.epoch_lifecycle_file,state,missing)&&same_invocation(state,p)&&
        state.service_pid==owner.service_pid&&state.phase!=RunPhase::Clean;
}
inline int acquire_service_lock(const Paths& p){
    if(!ensure_layout(p))return -1;
    int fd=::open(p.service_lock,O_RDWR|O_CREAT
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0)return -1;
    if(::flock(fd,LOCK_EX|LOCK_NB)!=0){::close(fd);return -1;}
    return fd;
}
inline bool path_in_run(const Paths& p,const char* candidate){
    if(!candidate)return false;
    const std::size_t n=std::strlen(p.run_dir);
    if(!n||std::strncmp(candidate,p.run_dir,n)!=0||candidate[n]!='/')return false;
    const char* segment=candidate+n+1;
    for(const char* cursor=segment;;++cursor){
        if(*cursor=='/'||!*cursor){const std::size_t length=static_cast<std::size_t>(cursor-segment);
            if(!length||(length==1&&segment[0]=='.')||(length==2&&segment[0]=='.'&&segment[1]=='.'))return false;
            if(!*cursor)break;segment=cursor+1;}
        if(*cursor=='\\')return false;
    }
    return true;
}
inline bool remove_owned_file(const Paths& p,const char* candidate){
    if(!verify_owner(p)||!path_in_run(p,candidate)||!is_real_directory(p.run_dir))return false;
    char parent[768]{};const std::size_t n=std::strlen(candidate);if(n>=sizeof parent)return false;
    std::memcpy(parent,candidate,n+1);
    for(char* slash=parent+std::strlen(p.run_dir);*slash;++slash)if(*slash=='/'){
        *slash=0;const bool ok=is_real_directory(parent);*slash='/';if(!ok)return false;
    }
    return ::unlink(candidate)==0;
}
inline bool bootstrap_log_path(char* out,std::size_t cap,std::uint64_t build_id,const char* root=root_path){
    if(!out||!cap||!root)return false;
    char logs[384]{};int n=std::snprintf(logs,sizeof logs,"%s/logs",root);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof logs||!ensure_tree(logs))return false;
    n=std::snprintf(out,cap,"%s/bootstrap-%016llx.log",logs,static_cast<unsigned long long>(build_id));
    return n>0&&static_cast<std::size_t>(n)<cap;
}

} // namespace vintendo::runtime
