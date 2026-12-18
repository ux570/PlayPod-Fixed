// SPDX-License-Identifier: AGPL-3.0-or-later
// Vintendo Music minimum local-file daemon. Decoder implementation is compiled
// unmodified from Work/Vintendo-Radio-VI/radio-v2. This daemon owns the
// authenticated voice-relay-v2 PCM server; the resident ShellUI worker connects to it.
#include "vintendo_music_protocol.hpp"
#include "radio_metadata.hpp"
#include "track_art.hpp"
#include "music_lyrics.hpp"
#include "qr_code.hpp"
#include "phone_page.h"
#ifndef VINTENDO_MUSIC_OFFLINE
#include "isrg_roots_reused.h"
#include "gts_root_r4_reused.h"
#endif

extern "C" {
#include "decoders.h"
#include "voice_relay.h"
}
#include "vintendo_music_relay.hpp"

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>
#ifndef VINTENDO_MUSIC_OFFLINE
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#endif
#include <pthread.h>
#include <poll.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <ctime>
#include <unistd.h>
#include <vector>
#include <algorithm>
#include <string>
#include <unordered_map>
extern "C" {
#include "smb2/smb2.h"
#include "smb2/libsmb2.h"
}

namespace ipc = vintendo::music::ipc;
namespace {
constexpr unsigned kRate = 48000;
constexpr unsigned kGrain = 256;
constexpr unsigned kChannelsMax = 8;
constexpr std::size_t kMaxTracks = 32768;  // about 1 KB of memory each
char g_runtime_root[256]=VINTENDO_MUSIC_RUNTIME_ROOT;
char g_relay_dir[320]=VINTENDO_MUSIC_RELAY_DIR;
char g_relay_key_path[384]=VINTENDO_MUSIC_RELAY_KEY_PATH;
char g_lock_path[320]=VINTENDO_MUSIC_RUNTIME_ROOT "/musicd.lock";
char g_log_path[320]=VINTENDO_MUSIC_RUNTIME_ROOT "/musicd.log";
std::uint16_t g_relay_port=vintendo::music::relay::port;
std::uint16_t g_ipc_port=ipc::port;
#ifdef VINTENDO_MUSIC_OFFLINE
std::uint16_t g_phone_port=0; // host tests opt in with --phone-port
#else
std::uint16_t g_phone_port=9133;
#endif
char g_relay_key[vintendo::music::relay::key_size]{};

pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_changed = PTHREAD_COND_INITIALIZER;
ipc::Status g_status{};
char g_track[512]{};
struct LibraryTrack { char path[512]{},id[40]{},title[96]{},artist[80]{},album[80]{},artwork[192]{}; std::uint64_t file_size=0; };
struct LibraryPlaylist { char path[512]{},id[40]{},title[80]{}; };
std::vector<LibraryTrack> g_library;
std::vector<LibraryTrack>* g_scan_target=&g_library;
std::vector<LibraryPlaylist> g_playlists;
std::vector<LibraryPlaylist>* g_playlist_target=&g_playlists;
std::vector<unsigned> g_queue;
// SMB is browsed lazily: a request lists one directory, never the whole share.
// The VMT1 accept loop owns these snapshots; PlayTrack consumes the last folder
// queue to preserve next/previous behavior without indexing the full network tree.
std::vector<LibraryTrack> g_smb_visible_tracks;
std::vector<LibraryTrack> g_smb_folder_tracks;
char g_smb_active_folder[256]{};
char g_library_root[512]{};
char g_config_path[384]="/user/data/vintendo-music/music.conf";
// The network share. Settings on the TV can change it at any time, so threads
// work from a copy (share_config).
struct ShareConfig{bool enabled=false;char host[128]="",ip[64]{},share[128]="music",user[128]="Guest",password[128]{},root[256]{};};
ShareConfig g_share;
pthread_mutex_t g_share_mutex=PTHREAD_MUTEX_INITIALIZER;
ipc::ShareState g_share_state=ipc::ShareState::Idle; // g_share_mutex
char g_share_message[112]{};                         // g_share_mutex
bool g_share_test_pending=false;                     // g_mutex
ShareConfig share_config(){
    pthread_mutex_lock(&g_share_mutex);const ShareConfig copy=g_share;pthread_mutex_unlock(&g_share_mutex);return copy;
}
unsigned g_current_track=0;
unsigned g_queue_position=0;
std::uint32_t g_track_generation=0;
std::uint32_t g_random=0x9e3779b9u;
std::atomic<bool> g_stop{false};
std::atomic<unsigned> g_volume_atomic{50};
std::atomic<std::uint64_t> g_total_play_sec{0};
char g_last_track[512]{};
bool g_play_requested = false;
bool g_paused = false;
bool g_seek_requested=false;
std::uint64_t g_seek_to_ms=0;
bool g_offline = false;
const char* g_offline_path = nullptr;
bool g_auto_play = false;
bool g_pacer_fallback_reported = false;
int g_listener = -1;
int g_relay_listener = -1;
int g_relay_client = -1;
bool g_relay_broken = false;
voice_relay_parser g_relay_parser{};
int g_lock = -1;
FILE* g_log = nullptr;
pthread_t g_player_thread{};
pthread_t g_lyrics_thread{};
pthread_t g_library_thread{};
pthread_t g_vmt_thread{};
pthread_t g_phone_thread{};
bool g_phone_thread_started=false;
bool g_lyrics_thread_started=false,g_library_thread_started=false,g_lyrics_pending=false;
bool g_vmt_thread_started=false;
bool g_library_refresh_pending=false;
struct LyricsQuery { std::uint32_t generation=0,duration_seconds=0;char title[96]{},artist[80]{},album[80]{}; };
LyricsQuery g_lyrics_query{};
std::vector<vintendo::music::lyrics::Cue> g_remote_lyrics;
std::uint32_t g_remote_lyrics_generation=0,g_remote_lyrics_revision=0;
std::uint64_t g_last_lyrics_lookup_ms=0;
// SMB folders on the page last browsed whose thumbnail is not cached yet. The
// lyrics thread fills them in between lookups (g_mutex guards both).
std::vector<std::string> g_folder_art_queue;
std::unordered_map<std::uint64_t,bool> g_folder_art_tried;
volatile sig_atomic_t g_signal_stop = 0;
void log_line(const char* message);
bool write_file_all(int fd,const void* data,std::size_t size);
void save_prefs(std::uint8_t volume,std::uint8_t shuffle,ipc::Repeat repeat,const char* last_track);

std::uint64_t mono_ns() {
    timespec t{};
    if (::clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return std::uint64_t(t.tv_sec) * 1000000000ULL + std::uint64_t(t.tv_nsec);
}
std::uint64_t mono_ms() { return mono_ns() / 1000000ULL; }
std::uint32_t track_hash(const char* s) {
    std::uint32_t h=2166136261u;for(;s&&*s;++s){h^=static_cast<unsigned char>(*s);h*=16777619u;}return h;
}
std::uint64_t track_hash64(const char* s) {
    std::uint64_t h=14695981039346656037ULL;for(;s&&*s;++s){h^=static_cast<unsigned char>(*s);h*=1099511628211ULL;}return h;
}
void discover_artwork(LibraryTrack& t) {
    char parent[512];std::snprintf(parent,sizeof parent,"%s",t.path);
    char* slash=std::strrchr(parent,'/');if(!slash)return;*slash=0;
    static const char* names[]={"cover.png","folder.png","album.png","cover.jpg","folder.jpg","album.jpg"};
    for(const char* name:names){char path[768];std::snprintf(path,sizeof path,"%s/%s",parent,name);
        struct stat st{};if(::stat(path,&st)==0&&S_ISREG(st.st_mode)){std::snprintf(t.artwork,sizeof t.artwork,"%.191s",path);return;}}
}
void add_track(const char* path) {
    // Duplicates are removed once, after the scan has been sorted.
    if(!path||!path[0]||g_scan_target->size()>=kMaxTracks||!vr_is_audio(path))return;
    LibraryTrack item{};std::snprintf(item.path,sizeof item.path,"%s",path);
    std::snprintf(item.id,sizeof item.id,"%016llx",static_cast<unsigned long long>(track_hash64(path)));
    const char* base=std::strrchr(path,'/');base=base?base+1:path;
    const char* dot=std::strrchr(base,'.');
    const std::size_t stem_len=dot&&dot>base?static_cast<std::size_t>(dot-base):std::strlen(base);
    std::snprintf(item.title,sizeof item.title,"%.*s",int(std::min<std::size_t>(stem_len,sizeof item.title-1)),base);
    char* sep=std::strstr(item.title," - ");
    if(sep){*sep=0;
        const std::size_t prefix=std::strlen(item.title);
        const bool number=prefix&&prefix<=2&&std::strspn(item.title,"0123456789")==prefix;
        if(!number)std::snprintf(item.artist,sizeof item.artist,"%.79s",item.title);
        char rest[96];std::snprintf(rest,sizeof rest,"%s",sep+3);std::snprintf(item.title,sizeof item.title,"%s",rest);}
    char folders[512];std::snprintf(folders,sizeof folders,"%s",path);
    char* last=std::strrchr(folders,'/');if(last){*last=0;last=std::strrchr(folders,'/');if(last){
        const char* parent=last+1;const bool library_root=!std::strcmp(parent,"radio")||!std::strcmp(parent,"music")||
            !std::strcmp(parent,"vintendo-music")||!std::strncmp(parent,"usb",3);
        if(!library_root)std::snprintf(item.album,sizeof item.album,"%.79s",parent);
        if(!item.artist[0]&&!library_root){*last=0;char* artist=std::strrchr(folders,'/');artist=artist?artist+1:folders;
            const bool artist_root=!std::strcmp(artist,"data")||!std::strcmp(artist,"mnt")||!std::strcmp(artist,"user")||
                !std::strcmp(artist,"radio")||!std::strcmp(artist,"music")||!std::strcmp(artist,"vintendo-music")||!std::strncmp(artist,"usb",3);
            if(!artist_root)std::snprintf(item.artist,sizeof item.artist,"%.79s",artist);}}}
    if(std::strncmp(path,"smb://",6)){
        struct stat st{};if(::stat(path,&st)==0&&st.st_size>0)item.file_size=static_cast<std::uint64_t>(st.st_size);
        char tagged_title[96]{},tagged_artist[80]{},tagged_album[80]{};
        FILE* f=std::fopen(path,"rb");if(f){vintendo::music::metadata::read(f,path,tagged_title,sizeof tagged_title,tagged_artist,sizeof tagged_artist,tagged_album,sizeof tagged_album);std::fclose(f);}
        if(tagged_title[0])std::snprintf(item.title,sizeof item.title,"%s",tagged_title);
        if(tagged_artist[0])std::snprintf(item.artist,sizeof item.artist,"%s",tagged_artist);
        if(tagged_album[0])std::snprintf(item.album,sizeof item.album,"%s",tagged_album);
    }
    discover_artwork(item);g_scan_target->push_back(item);
}
void add_playlist(const char* path){
    if(!path||!path[0]||g_playlist_target->size()>=512)return;
    const char* dot=std::strrchr(path,'.');if(!dot||std::strcmp(dot,".m3u"))return;
    LibraryPlaylist p{};std::snprintf(p.path,sizeof p.path,"%.511s",path);std::snprintf(p.id,sizeof p.id,"%08x",track_hash(path));
    const char* base=std::strrchr(path,'/');base=base?base+1:path;std::snprintf(p.title,sizeof p.title,"%.79s",base);
    char* ext=std::strrchr(p.title,'.');if(ext)*ext=0;g_playlist_target->push_back(p);
}
void scan_root(const char* path,unsigned depth=0) {
    if(g_stop.load()||!path||depth>8||g_scan_target->size()>=kMaxTracks)return;
    struct stat st{};if(::stat(path,&st)!=0)return;
    if(S_ISREG(st.st_mode)){add_track(path);add_playlist(path);return;}if(!S_ISDIR(st.st_mode))return;
    DIR* dir=::opendir(path);if(!dir)return;dirent* entry;
    while(!g_stop.load()&&(entry=::readdir(dir))&&g_scan_target->size()<kMaxTracks){if(entry->d_name[0]=='.')continue;
        char child[768];int n=std::snprintf(child,sizeof child,"%s/%s",path,entry->d_name);if(n<=0||std::size_t(n)>=sizeof child)continue;
        struct stat child_st{};if(::lstat(child,&child_st)==0&&S_ISDIR(child_st.st_mode))scan_root(child,depth+1);else{add_track(child);add_playlist(child);}}
    ::closedir(dir);
}
enum class ShareError{None,Off,Address,NoAnswer,Login,Share,Other};
#ifndef VINTENDO_MUSIC_OFFLINE
// libsmb2 waits far too long for an address nobody answers on, and that would
// stall the card, so knock on the SMB port first.
bool smb_reachable(const in_addr& address){
    const int fd=::socket(AF_INET,SOCK_STREAM,0);if(fd<0)return false;
    const int flags=::fcntl(fd,F_GETFL,0);(void)::fcntl(fd,F_SETFL,flags|O_NONBLOCK);
    sockaddr_in to{};to.sin_family=AF_INET;to.sin_port=htons(445);to.sin_addr=address;
    bool ok=::connect(fd,reinterpret_cast<sockaddr*>(&to),sizeof to)==0;
    if(!ok&&errno==EINPROGRESS){
        pollfd event{fd,POLLOUT,0};int error=0;socklen_t size=sizeof error;
        ok=::poll(&event,1,1500)==1&&::getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size)==0&&!error;
    }
    ::close(fd);return ok;
}
#endif
struct smb2_context* smb_connect(ShareError* why=nullptr){
    const ShareConfig share=share_config();
    auto fail=[&](ShareError error)->struct smb2_context*{if(why)*why=error;return nullptr;};
    if(!share.enabled||!share.share[0])return fail(ShareError::Off);
    const char* host=share.ip[0]?share.ip:share.host;
#ifndef VINTENDO_MUSIC_OFFLINE
    in_addr address{};
    if(::inet_pton(AF_INET,host,&address)!=1){
        if(!host[0])return fail(ShareError::Address);
        addrinfo hints{};hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;addrinfo* list=nullptr;
        if(::getaddrinfo(host,nullptr,&hints,&list)!=0||!list)return fail(ShareError::Address);
        address=reinterpret_cast<const sockaddr_in*>(list->ai_addr)->sin_addr;
        ::freeaddrinfo(list);
    }
    if(!smb_reachable(address))return fail(ShareError::NoAnswer);
#endif
    struct smb2_context* ctx=smb2_init_context();if(!ctx)return fail(ShareError::Other);
    smb2_set_timeout(ctx,4);smb2_set_version(ctx,SMB2_VERSION_ANY);
    smb2_set_security_mode(ctx,SMB2_NEGOTIATE_SIGNING_ENABLED);
    const char* user=share.user[0]?share.user:"Guest";
    smb2_set_user(ctx,user);
    smb2_set_password(ctx,share.password[0]?share.password:nullptr);
    if(smb2_connect_share(ctx,host,share.share,user)<0){
        const auto status=static_cast<std::uint32_t>(smb2_get_nterror(ctx));
        const char* text=smb2_get_error(ctx);if(!text)text="";
        char line[200];std::snprintf(line,sizeof line,"SMB connect failed status=%08x %.140s",unsigned(status),text);log_line(line);
        const ShareError error=
            status==SMB2_STATUS_BAD_NETWORK_NAME||std::strstr(text,"BAD_NETWORK_NAME")?ShareError::Share:
            status==SMB2_STATUS_LOGON_FAILURE||status==SMB2_STATUS_ACCESS_DENIED||
                std::strstr(text,"LOGON")||std::strstr(text,"ACCESS_DENIED")||std::strstr(text,"ACCOUNT")?ShareError::Login:ShareError::Other;
        smb2_destroy_context(ctx);return fail(error);
    }
    return ctx;
}
void set_share_state(ipc::ShareState state,const char* message){
    pthread_mutex_lock(&g_share_mutex);
    g_share_state=state;std::snprintf(g_share_message,sizeof g_share_message,"%s",message);
    pthread_mutex_unlock(&g_share_mutex);
}
// Tries the share just entered in Settings (library thread).
void test_share(){
    const ShareConfig share=share_config();
    if(!share.enabled){set_share_state(ipc::ShareState::Idle,"已保存，仅播放 PS5 本地与 U 盘音乐。");return;}
    set_share_state(ipc::ShareState::Connecting,"正在连接…");
    const char* host=share.ip[0]?share.ip:share.host;
    char message[112];ShareError why=ShareError::None;
    struct smb2_context* ctx=smb_connect(&why);
    if(ctx){
        unsigned items=0;struct smb2dir* dir=smb2_opendir(ctx,share.root);
        if(dir){
            struct smb2dirent* entry;while((entry=smb2_readdir(ctx,dir)))if(entry->name&&entry->name[0]&&entry->name[0]!='.')++items;
            smb2_closedir(ctx,dir);
        }
        smb2_destroy_context(ctx);
        if(dir){
            std::snprintf(message,sizeof message,"连接成功！找到 %u 个文件夹和文件。",items);
            set_share_state(ipc::ShareState::Connected,message);return;
        }
        std::snprintf(message,sizeof message,"登录成功，但无法打开该共享文件夹。");
    }else switch(why){
        case ShareError::Address:std::snprintf(message,sizeof message,"找不到 %.32s，请改用 IP 地址。",host);break;
        case ShareError::NoAnswer:std::snprintf(message,sizeof message,"%.32s 无响应，请检查地址和文件共享。",host);break;
        case ShareError::Login:std::snprintf(message,sizeof message,"用户名或密码被拒绝。");break;
        case ShareError::Share:std::snprintf(message,sizeof message,"找不到名为 %.32s 的共享文件夹。",share.share);break;
        default:std::snprintf(message,sizeof message,"无法连接到 %.32s。",host);
    }
    set_share_state(ipc::ShareState::Failed,message);
}
bool safe_relative_path(const char* path,std::size_t length){
    if(length>=256||(length&&path[0]=='/'))return false;
    for(std::size_t i=0;i<length;){
        if(path[i]=='\\')return false;
        const std::size_t start=i;while(i<length&&path[i]!='/')++i;
        const std::size_t n=i-start;
        if((n==1&&path[start]=='.')||(n==2&&path[start]=='.'&&path[start+1]=='.'))return false;
        if(i<length)++i;
    }
    return true;
}

LibraryTrack make_smb_track(const char* uri,const char* relative,const char* filename){
    LibraryTrack track{};std::snprintf(track.path,sizeof track.path,"%.511s",uri);
    std::snprintf(track.id,sizeof track.id,"%016llx",static_cast<unsigned long long>(track_hash64(uri)));
    const char* base_name=filename?filename:relative;
    const char* dot=std::strrchr(base_name,'.');
    const std::size_t stem_len=dot&&dot>base_name?static_cast<std::size_t>(dot-base_name):std::strlen(base_name);
    std::snprintf(track.title,sizeof track.title,"%.*s",int(std::min<std::size_t>(stem_len,sizeof track.title-1)),base_name);
    char* sep=std::strstr(track.title," - ");
    if(sep){*sep=0;const std::size_t prefix=std::strlen(track.title);
        const bool number=prefix&&prefix<=2&&std::strspn(track.title,"0123456789")==prefix;
        if(!number)std::snprintf(track.artist,sizeof track.artist,"%.79s",track.title);
        char rest[96];std::snprintf(rest,sizeof rest,"%s",sep+3);std::snprintf(track.title,sizeof track.title,"%s",rest);}
    const char* slash=std::strrchr(relative,'/');
    if(slash){char album[80]{};const std::size_t n=std::min<std::size_t>(std::size_t(slash-relative),sizeof album-1);
        std::memcpy(album,relative,n);const char* parent=std::strrchr(album,'/');parent=parent?parent+1:album;
        if(parent[0])std::snprintf(track.album,sizeof track.album,"%.79s",parent);}
    return track;
}
void load_radio_compatible_config(){
    // FTP uploads are usually readable by everyone. The file may hold a password,
    // so make it private rather than silently ignoring it.
    const int config_fd=::open(g_config_path,O_RDONLY
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    struct stat st{};
    if(config_fd<0||::fstat(config_fd,&st)!=0||!S_ISREG(st.st_mode)){
        if(config_fd>=0)::close(config_fd);
        log_line("config: no music.conf; using music on this PS5 and USB drives");return;}
    if(st.st_uid!=::geteuid()&&::fchown(config_fd,::geteuid(),::getegid())!=0)log_line("config: could not take ownership of music.conf");
    if(st.st_mode&077)(void)::fchmod(config_fd,0600);
    FILE* file=::fdopen(config_fd,"r");if(!file){::close(config_fd);return;}char line[512];
    while(std::fgets(line,sizeof line,file)){line[std::strcspn(line,"\r\n")]=0;
        if(!std::strncmp(line,"smb=",4))g_share.enabled=std::atoi(line+4)!=0;
        else if(!std::strncmp(line,"server=",7))std::snprintf(g_share.host,sizeof g_share.host,"%.127s",line+7);
        else if(!std::strncmp(line,"server_ip=",10))std::snprintf(g_share.ip,sizeof g_share.ip,"%.63s",line+10);
        else if(!std::strncmp(line,"share=",6))std::snprintf(g_share.share,sizeof g_share.share,"%.127s",line+6);
        else if(!std::strncmp(line,"username=",9))std::snprintf(g_share.user,sizeof g_share.user,"%.127s",line+9);
        else if(!std::strncmp(line,"password=",9))std::snprintf(g_share.password,sizeof g_share.password,"%.127s",line+9);
        // `smb_root` was a legacy Radio-VI scan restriction. Applying it here
        // hid every sibling directory when it pointed at an album. Vintendo
        // starts at the share root by default; an explicit Vintendo-only
        // `smb_browse_root` may narrow the tree when desired.
        else if(!std::strncmp(line,"smb_browse_root=",16)){
            const char* root=line+16;if(safe_relative_path(root,std::strlen(root)))std::snprintf(g_share.root,sizeof g_share.root,"%.255s",root);
        }
    }
    std::fclose(file);
}
void refresh_library() {
    char preserve[512]{};
    pthread_mutex_lock(&g_mutex);if(g_current_track<g_library.size())std::snprintf(preserve,sizeof preserve,"%s",g_library[g_current_track].path);pthread_mutex_unlock(&g_mutex);
    const auto started=mono_ms();
    log_line("library local/USB scan started; SMB is browsed on demand");
    std::vector<LibraryTrack> fresh;std::vector<LibraryPlaylist> playlists;
    g_scan_target=&fresh;g_playlist_target=&playlists;
    if(g_track[0])add_track(g_track);
    if(g_library_root[0])scan_root(g_library_root);
    else {
        scan_root("/data/vintendo-music/library");
        scan_root("/data/vi-patch/radio");
        for(unsigned i=0;i<8&&!g_stop.load();i++){char root[64],upper[64];struct stat st_low{},st_up{};
            std::snprintf(root,sizeof root,"/mnt/usb%u/music",i);
            std::snprintf(upper,sizeof upper,"/mnt/usb%u/MUSIC",i);
            const bool has_low=::stat(root,&st_low)==0&&S_ISDIR(st_low.st_mode);
            const bool has_up=::stat(upper,&st_up)==0&&S_ISDIR(st_up.st_mode);
            if(has_low)scan_root(root);
            // Skip /MUSIC when it resolves to the same directory on case-insensitive FAT32/exFAT.
            if(has_up&&(!has_low||st_up.st_dev!=st_low.st_dev||st_up.st_ino!=st_low.st_ino))scan_root(upper);
            std::snprintf(root,sizeof root,"/mnt/usb%u/radio",i);scan_root(root);}
    }
    std::sort(fresh.begin(),fresh.end(),[](const LibraryTrack& a,const LibraryTrack& b){return std::strcmp(a.path,b.path)<0;});
    fresh.erase(std::unique(fresh.begin(),fresh.end(),[](const LibraryTrack& a,const LibraryTrack& b){return !std::strcmp(a.path,b.path);}),fresh.end());
    if(!g_library_root[0]){
        // Deduplicate identical copies across local storage and USB drives by
        // case-insensitive filename + file size, always preferring internal storage.
        std::unordered_map<std::string,bool> seen_copy;
        seen_copy.reserve(fresh.size());
        auto make_copy_key=[](const LibraryTrack& t)->std::string{
            const char* b=std::strrchr(t.path,'/');b=b?b+1:t.path;
            std::string key;key.reserve(std::strlen(b)+24);
            for(const unsigned char* p=reinterpret_cast<const unsigned char*>(b);*p;++p)
                key.push_back(static_cast<char>(std::tolower(*p)));
            key.push_back('|');
            key+=std::to_string(t.file_size);
            return key;
        };
        for(const auto& t:fresh){
            if(t.file_size&&std::strncmp(t.path,"smb://",6)&&std::strncmp(t.path,"/mnt/usb",8))
                seen_copy.emplace(make_copy_key(t),true);
        }
        std::vector<LibraryTrack> deduped;
        deduped.reserve(fresh.size());
        for(auto& t:fresh){
            if(t.file_size&&!std::strncmp(t.path,"/mnt/usb",8)){
                const std::string key=make_copy_key(t);
                if(seen_copy.find(key)!=seen_copy.end())continue;
                seen_copy.emplace(key,true);
            }
            deduped.push_back(std::move(t));
        }
        fresh.swap(deduped);
    }
    std::sort(playlists.begin(),playlists.end(),[](const LibraryPlaylist& a,const LibraryPlaylist& b){return std::strcmp(a.title,b.title)<0;});
    if(g_track[0])for(std::size_t i=0;i<fresh.size();++i)if(!std::strcmp(fresh[i].path,g_track)){std::rotate(fresh.begin(),fresh.begin()+i,fresh.begin()+i+1);break;}
    g_scan_target=&g_library;g_playlist_target=&g_playlists;
    pthread_mutex_lock(&g_mutex);g_library.swap(fresh);g_playlists.swap(playlists);g_current_track=0;
    const char* wanted_path=preserve[0]?preserve:g_last_track;
    if(wanted_path[0])for(std::size_t i=0;i<g_library.size();++i)if(!std::strcmp(g_library[i].path,wanted_path)){g_current_track=static_cast<unsigned>(i);break;}
    g_status.library_count=static_cast<std::uint32_t>(g_library.size());
    if(g_library.empty())g_status.source=share_config().enabled?ipc::Source::Smb:ipc::Source::None;
    else {
        if(std::strncmp(g_library[g_current_track].path,"smb://",6))g_status.source=std::strstr(g_library[g_current_track].path,"/mnt/usb")?ipc::Source::Usb:ipc::Source::Internal;
        if(!g_status.title[0]&&g_last_track[0]&&!std::strcmp(g_library[g_current_track].path,g_last_track)){
            const auto& t=g_library[g_current_track];
            std::snprintf(g_status.track_id,sizeof g_status.track_id,"%s",t.id);
            std::snprintf(g_status.title,sizeof g_status.title,"%s",t.title);
            std::snprintf(g_status.artist,sizeof g_status.artist,"%s",t.artist);
            std::snprintf(g_status.album,sizeof g_status.album,"%s",t.album);
            std::snprintf(g_status.artwork_path,sizeof g_status.artwork_path,"%s",t.artwork);
        }
    }
    g_queue.clear();for(unsigned i=0;i<g_library.size();i++)g_queue.push_back(i);g_queue_position=0;
    for(unsigned i=0;i<g_queue.size();i++)if(g_queue[i]==g_current_track){g_queue_position=i;break;}
    g_status.queue_index=g_queue_position;
    g_status.queue_count=static_cast<std::uint32_t>(g_queue.size());++g_status.library_revision;
    g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
    const unsigned track_count=unsigned(g_library.size()),playlist_count=unsigned(g_playlists.size());
    pthread_mutex_unlock(&g_mutex);
    char line[160];std::snprintf(line,sizeof line,"library local/USB scan complete tracks=%u playlists=%u elapsed_ms=%llu",
        track_count,playlist_count,static_cast<unsigned long long>(mono_ms()-started));log_line(line);
}
std::uint64_t usb_signature(){
    std::uint64_t h=14695981039346656037ULL;
    auto mix=[&](std::uint64_t v){h^=v;h*=1099511628211ULL;};
    static constexpr const char* subs[]{"music","MUSIC","radio"};
    for(unsigned i=0;i<8;i++){
        char path[64];
        for(unsigned s=0;s<3;s++){
            std::snprintf(path,sizeof path,"/mnt/usb%u/%s",i,subs[s]);
            struct stat st{};
            if(::stat(path,&st)==0&&S_ISDIR(st.st_mode)){
                mix((std::uint64_t(i)<<8)|s);
                mix(static_cast<std::uint64_t>(st.st_dev));
                mix(static_cast<std::uint64_t>(st.st_ino));
                mix(static_cast<std::uint64_t>(st.st_mtime));
            }
        }
    }
    struct stat local_st{};
    if(::stat("/data/vintendo-music/library",&local_st)==0&&S_ISDIR(local_st.st_mode)){
        mix(0x4c4f43414cULL);
        mix(static_cast<std::uint64_t>(local_st.st_ino));
        mix(static_cast<std::uint64_t>(local_st.st_mtime));
        mix(static_cast<std::uint64_t>(local_st.st_nlink));
    }
    return h;
}
void* library_main(void*){
    const bool watch_usb=!g_offline&&!g_library_root[0];
    std::uint64_t last_usb=watch_usb?usb_signature():0;
    std::uint64_t next_usb_check_ms=mono_ms()+2000ULL;
    for(;;){
        bool usb_changed=false;
        pthread_mutex_lock(&g_mutex);
        while(!g_stop.load()&&!g_library_refresh_pending&&!g_share_test_pending){
            if(!watch_usb){
                pthread_cond_wait(&g_changed,&g_mutex);
            }else{
                timespec until{};
                if(::clock_gettime(CLOCK_REALTIME,&until)==0){
                    until.tv_sec+=2;
                    (void)pthread_cond_timedwait(&g_changed,&g_mutex,&until);
                }else{
                    pthread_cond_wait(&g_changed,&g_mutex);
                }
                if(!g_stop.load()&&!g_library_refresh_pending&&!g_share_test_pending&&mono_ms()>=next_usb_check_ms){
                    next_usb_check_ms=mono_ms()+2000ULL;
                    pthread_mutex_unlock(&g_mutex);
                    const std::uint64_t cur=usb_signature();
                    if(cur!=last_usb){last_usb=cur;usb_changed=true;pthread_mutex_lock(&g_mutex);break;}
                    pthread_mutex_lock(&g_mutex);
                }
            }
        }
        if(g_stop.load()){pthread_mutex_unlock(&g_mutex);break;}
        const bool test=g_share_test_pending,refresh=g_library_refresh_pending||usb_changed;
        const bool was_usb=g_status.source==ipc::Source::Usb;
        g_share_test_pending=g_library_refresh_pending=false;
        pthread_mutex_unlock(&g_mutex);
        if(test)test_share();
        if(!refresh)continue;
        if(watch_usb)last_usb=usb_signature();
        if(usb_changed)log_line("USB storage change detected; refreshing library automatically");
        refresh_library();
        if(usb_changed&&was_usb){
            // Check against the pre-refresh source because refresh_library() may have
            // already updated g_status.source to Internal or None when the USB vanished.
            pthread_mutex_lock(&g_mutex);
            if(g_status.track_id[0]&&
               (g_status.playback==ipc::Playback::Playing||g_status.playback==ipc::Playback::Paused)){
                bool still_present=false;
                for(const auto& t:g_library)if(!std::strcmp(t.id,g_status.track_id)){still_present=true;break;}
                if(!still_present){
                    g_paused=false;g_play_requested=false;++g_track_generation;
                    g_status.title[0]=0;g_status.artist[0]=0;g_status.album[0]=0;g_status.track_id[0]=0;
                    g_status.artwork_path[0]=0;g_status.duration_ms=0;g_status.position_ms=0;
                    ++g_status.status_revision;
                    pthread_cond_broadcast(&g_changed);
                }
            }
            pthread_mutex_unlock(&g_mutex);
        }
        if(g_auto_play){
            pthread_mutex_lock(&g_mutex);
            if(!g_library.empty()&&!g_play_requested){g_play_requested=true;pthread_cond_broadcast(&g_changed);}
            pthread_mutex_unlock(&g_mutex);
        }
    }
    return nullptr;
}
unsigned find_track_in(const std::vector<LibraryTrack>& library,const char* path){
    if(!library.empty()&&!std::strcmp(library[0].path,path))return 0;
    if(library.size()>1){const auto at=std::lower_bound(library.begin()+1,library.end(),path,
            [](const LibraryTrack& t,const char* wanted){return std::strcmp(t.path,wanted)<0;});
        if(at!=library.end()&&!std::strcmp(at->path,path))return static_cast<unsigned>(at-library.begin());}
    return static_cast<unsigned>(library.size());
}
std::vector<std::string> read_playlist_paths(const char* playlist_path){
    std::vector<std::string> paths;FILE* file=std::fopen(playlist_path,"r");if(!file)return paths;
    char base[512];std::snprintf(base,sizeof base,"%s",playlist_path);char* slash=std::strrchr(base,'/');if(slash)*slash=0;
    char line[512];while(std::fgets(line,sizeof line,file)){line[std::strcspn(line,"\r\n")]=0;if(!line[0]||line[0]=='#')continue;
        if(line[0]=='/'){paths.emplace_back(line);continue;}
        char full[768];const int n=std::snprintf(full,sizeof full,"%s/%s",base,line);
        if(n>0&&std::size_t(n)<sizeof full)paths.emplace_back(full);}
    std::fclose(file);return paths;
}
struct SmbReader { struct smb2_context* ctx; struct smb2fh* file; };
long read_smb(void* context,std::uint64_t offset,std::uint8_t* out,std::size_t size){
    auto& reader=*static_cast<SmbReader*>(context);
    std::size_t chunk=smb2_get_max_read_size(reader.ctx);if(!chunk||chunk>(256u<<10))chunk=256u<<10;
    const int got=smb2_pread(reader.ctx,reader.file,out,static_cast<std::uint32_t>(size<chunk?size:chunk),offset);
    return got<0?-1:got;
}
// A cover file next to an SMB track, copied into the local art cache.
void smb_folder_art(LibraryTrack& track,struct smb2_context* ctx,const char* remote,const char* art_dir){
    namespace art=vintendo::music::art;
    const char* slash=std::strrchr(remote,'/');const int folder=slash?static_cast<int>(slash-remote+1):0;
    static const char* names[]={"cover.jpg","folder.jpg","album.jpg","cover.png","folder.png","album.png"};
    for(const char* name:names){
        char path[768];const int n=std::snprintf(path,sizeof path,"%.*s%s",folder,remote,name);
        if(n<=0||std::size_t(n)>=sizeof path)return;
        SmbReader reader{ctx,smb2_open(ctx,path,O_RDONLY)};if(!reader.file)continue;
        struct smb2_stat_64 st{};
        if(!smb2_fstat(ctx,reader.file,&st)&&st.smb2_size&&st.smb2_size<=art::max_bytes){
            const std::size_t size=static_cast<std::size_t>(st.smb2_size);
            auto* data=static_cast<std::uint8_t*>(std::malloc(size));
            if(data&&art::read_full(read_smb,&reader,0,data,size)==static_cast<long>(size))
                (void)art::store_picture(art_dir,data,size,track.artwork,sizeof track.artwork);
            std::free(data);
        }
        smb2_close(ctx,reader.file);
        if(track.artwork[0])return;
    }
}
// Scans never read SMB file contents, so SMB names come from folders until the
// track is first played. Returns false if the SMB connection failed mid-read.
bool enrich_track(LibraryTrack& track,struct smb2_context* ctx){
    namespace art=vintendo::music::art;
    const bool remote=!std::strncmp(track.path,"smb://",6);
    if(!remote&&track.artwork[0])return true;
    char art_dir[320];std::snprintf(art_dir,sizeof art_dir,"%s/art",g_runtime_root);
    vm_tags tags{};std::uint8_t* data=nullptr;bool loaded=false;const char* relative=nullptr;
    if(remote){
        relative=std::strchr(track.path+6,'/');if(relative)relative=std::strchr(relative+1,'/');
        if(!ctx||!relative)return true;
        SmbReader reader{ctx,smb2_open(ctx,++relative,O_RDONLY)};if(!reader.file)return true;
        loaded=art::load_tags(read_smb,&reader,&tags,&data);
        smb2_close(ctx,reader.file);
    }else{
        FILE* file=std::fopen(track.path,"rb");if(!file)return true;
        loaded=art::load_tags(art::read_file,file,&tags,&data);
        std::fclose(file);
    }
    if(loaded){
        if(remote){
            if(tags.title[0])art::copy_text(track.title,sizeof track.title,tags.title);
            if(tags.artist[0])art::copy_text(track.artist,sizeof track.artist,tags.artist);
            if(tags.album[0])art::copy_text(track.album,sizeof track.album,tags.album);
        }
        if(!track.artwork[0]&&tags.pic_len)
            (void)art::store_picture(art_dir,data+tags.pic_at,tags.pic_len,track.artwork,sizeof track.artwork);
    }
    std::free(data);
    if(loaded&&remote&&!track.artwork[0])smb_folder_art(track,ctx,relative,art_dir);
    return loaded||!remote;
}

// Folder thumbnails ---------------------------------------------------------
int folder_title_compare(const char* a,const char* b);
void folder_art_file(std::uint64_t key,bool png,char* out,std::size_t cap){
    std::snprintf(out,cap,"%s/art/folder-%016llx.%s",g_runtime_root,static_cast<unsigned long long>(key),png?"png":"jpg");
}
bool folder_art_cached(std::uint64_t key){
    char path[384];struct stat st{};
    folder_art_file(key,false,path,sizeof path);if(::stat(path,&st)==0&&st.st_size>0)return true;
    folder_art_file(key,true,path,sizeof path);return ::stat(path,&st)==0&&st.st_size>0;
}
bool write_folder_art(std::uint64_t key,const std::uint8_t* data,std::size_t size){
    bool png=false;if(!vintendo::music::art::picture_magic(data,size,&png))return false;
    char dir[320];std::snprintf(dir,sizeof dir,"%s/art",g_runtime_root);(void)::mkdir(dir,0755);
    char path[384],part[400];folder_art_file(key,png,path,sizeof path);std::snprintf(part,sizeof part,"%s.part",path);
    FILE* file=std::fopen(part,"wb");if(!file)return false;
    const bool written=std::fwrite(data,1,size,file)==size;
    if(std::fclose(file)!=0||!written||std::rename(part,path)!=0){(void)::unlink(part);return false;}
    (void)::chmod(path,0644);return true;
}
bool copy_local_art(std::uint64_t key,const char* local){
    FILE* file=std::fopen(local,"rb");if(!file)return false;
    std::vector<std::uint8_t> data;
    if(std::fseek(file,0,SEEK_END)==0){const long n=std::ftell(file);
        if(n>0&&static_cast<std::size_t>(n)<=vintendo::music::art::max_bytes&&std::fseek(file,0,SEEK_SET)==0){
            data.resize(static_cast<std::size_t>(n));if(std::fread(data.data(),1,data.size(),file)!=data.size())data.clear();}}
    std::fclose(file);
    return !data.empty()&&write_folder_art(key,data.data(),data.size());
}
// A cover file in the folder, else the embedded picture of its first track,
// else (one level down) the same for its first subfolder, so an artist folder
// shows its first album.
bool find_folder_art(struct smb2_context* ctx,const char* relative,std::uint64_t key,int depth){
    const ShareConfig share=share_config();
    char remote[512];
    const int n=std::snprintf(remote,sizeof remote,"%s%s%s",share.root,(share.root[0]&&relative[0])?"/":"",relative);
    if(n<0||std::size_t(n)>=sizeof remote)return false;
    static const char* names[]={"cover.jpg","folder.jpg","album.jpg","front.jpg","cover.png","folder.png","album.png","front.png"};
    for(const char* name:names){
        char path[640];
        const int length=std::snprintf(path,sizeof path,"%s%s%s",remote,remote[0]?"/":"",name);
        if(length<0||std::size_t(length)>=sizeof path)return false;
        SmbReader reader{ctx,smb2_open(ctx,path,O_RDONLY)};if(!reader.file)continue;
        struct smb2_stat_64 st{};bool stored=false;
        if(!smb2_fstat(ctx,reader.file,&st)&&st.smb2_size&&st.smb2_size<=vintendo::music::art::max_bytes){
            std::vector<std::uint8_t> data(static_cast<std::size_t>(st.smb2_size));
            if(vintendo::music::art::read_full(read_smb,&reader,0,data.data(),data.size())==static_cast<long>(data.size()))
                stored=write_folder_art(key,data.data(),data.size());
        }
        smb2_close(ctx,reader.file);
        if(stored)return true;
    }
    struct smb2dir* dir=smb2_opendir(ctx,remote);if(!dir)return false;
    std::string first_track,first_folder;
    struct smb2dirent* entry;
    while((entry=smb2_readdir(ctx,dir))){
        if(!entry->name||entry->name[0]=='.')continue;
        if(entry->st.smb2_type==SMB2_TYPE_DIRECTORY){
            if(first_folder.empty()||folder_title_compare(entry->name,first_folder.c_str())<0)first_folder=entry->name;
            continue;
        }
        if(vr_is_audio(entry->name)&&(first_track.empty()||folder_title_compare(entry->name,first_track.c_str())<0))
            first_track=entry->name;
    }
    smb2_closedir(ctx,dir);
    if(!first_track.empty()){
        char rel[512],uri[1024];
        std::snprintf(rel,sizeof rel,"%s%s%s",relative,relative[0]?"/":"",first_track.c_str());
        std::snprintf(uri,sizeof uri,"smb://%s/%s/%s%s%s",share.ip[0]?share.ip:share.host,share.share,
            remote,remote[0]?"/":"",first_track.c_str());
        LibraryTrack track=make_smb_track(uri,rel,first_track.c_str());
        (void)enrich_track(track,ctx);
        if(track.artwork[0]&&copy_local_art(key,track.artwork))return true;
    }
    if(depth<1&&!first_folder.empty()){
        char sub[512];std::snprintf(sub,sizeof sub,"%s%s%s",relative,relative[0]?"/":"",first_folder.c_str());
        return find_folder_art(ctx,sub,key,depth+1);
    }
    return false;
}
void log_line(const char* message) {
    if (g_log) { std::fprintf(g_log, "%llu %s\n", (unsigned long long)mono_ms(), message); std::fflush(g_log); }
}

#ifndef VINTENDO_MUSIC_OFFLINE
bool decode_chunked(const std::string& in,std::string& out) {
    std::size_t at=0;out.clear();
    for(;;){const auto end=in.find("\r\n",at);if(end==std::string::npos)return false;
        char* tail=nullptr;const unsigned long n=std::strtoul(in.substr(at,end-at).c_str(),&tail,16);
        if(!tail||*tail)return false;at=end+2;if(!n)return true;
        if(n>in.size()-at||at+n+2>in.size())return false;out.append(in.data()+at,n);at+=n;
        if(in.compare(at,2,"\r\n"))return false;at+=2;
    }
}
#endif
#ifdef VINTENDO_MUSIC_OFFLINE
[[maybe_unused]] bool weather_https_get(const char*,const char*,char*,std::size_t,char* error,std::size_t error_cap) {
    if(error&&error_cap)std::snprintf(error,error_cap,"Network disabled in offline fixture");
    return false;
}
#else
bool weather_https_get(const char* host,const char* path,char* body,std::size_t cap,char* error,std::size_t error_cap) {
    auto get=[&](const char* target,const char* server,std::string& result)->bool{
        addrinfo hints{};hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;addrinfo* list=nullptr;
        if(::getaddrinfo(server,"443",&hints,&list)){std::snprintf(error,error_cap,"DNS lookup failed");return false;}
        int fd=-1;for(auto* a=list;a;a=a->ai_next){fd=::socket(a->ai_family,a->ai_socktype,a->ai_protocol);if(fd<0)continue;
            timeval timeout{6,0};(void)::setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);(void)::setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
#ifdef SO_NOSIGPIPE
            {int one=1;(void)::setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one);}
#endif
            if(::connect(fd,a->ai_addr,a->ai_addrlen)==0)break;::close(fd);fd=-1;}
        ::freeaddrinfo(list);if(fd<0){std::snprintf(error,error_cap,"Weather connection failed");return false;}
        SSL_CTX* ctx=SSL_CTX_new(TLS_client_method());if(!ctx){::close(fd);std::snprintf(error,error_cap,"TLS initialization failed");return false;}
        SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER,nullptr);SSL_CTX_set_min_proto_version(ctx,TLS1_2_VERSION);
        X509_STORE* store=SSL_CTX_get_cert_store(ctx);
        const char* roots[]={isrg_X1,isrg_X2,vintendo::music::tls::gts_root_r4};
        const std::size_t sizes[]={sizeof isrg_X1-1,sizeof isrg_X2-1,sizeof vintendo::music::tls::gts_root_r4-1};
        for(unsigned i=0;i<3;i++){BIO* bio=BIO_new_mem_buf(roots[i],static_cast<int>(sizes[i]));X509* cert=bio?PEM_read_bio_X509(bio,nullptr,nullptr,nullptr):nullptr;
            if(cert){(void)X509_STORE_add_cert(store,cert);X509_free(cert);}if(bio)BIO_free(bio);}
        SSL* ssl=SSL_new(ctx);bool ok=false;
        if(ssl){SSL_set_fd(ssl,fd);(void)SSL_set_tlsext_host_name(ssl,server);(void)SSL_set1_host(ssl,server);
            if(SSL_connect(ssl)==1){char req[2048];int n=std::snprintf(req,sizeof req,"GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Vintendo-Native-UI/0.2\r\nAccept: application/json\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n",target,server);
                ok=n>0&&static_cast<std::size_t>(n)<sizeof req&&SSL_write(ssl,req,n)==n;
                // Headers plus body may use the caller's whole buffer (lyrics
                // searches return several full lyric sets).
                const std::size_t raw_cap=cap>65536?cap:65536;
                std::string raw;char buf[4096];while(ok){int got=SSL_read(ssl,buf,sizeof buf);if(got>0){if(raw.size()+static_cast<std::size_t>(got)>raw_cap){ok=false;break;}raw.append(buf,got);continue;}int e=SSL_get_error(ssl,got);if(e==SSL_ERROR_ZERO_RETURN)break;if(e==SSL_ERROR_SYSCALL&&got==0)break;ok=false;break;}
                const auto split=raw.find("\r\n\r\n");if(split==std::string::npos)ok=false;else if(raw.compare(0,12,"HTTP/1.1 200")&&raw.compare(0,12,"HTTP/1.0 200")){
                    ok=false;std::snprintf(error,error_cap,"HTTP %.3s",raw.size()>12?raw.c_str()+9:"???");}
                else {std::string headers=raw.substr(0,split),payload=raw.substr(split+4);if(headers.find("Transfer-Encoding: chunked")!=std::string::npos||headers.find("transfer-encoding: chunked")!=std::string::npos)ok=decode_chunked(payload,result);else result.swap(payload);}
            }else std::snprintf(error,error_cap,"TLS handshake failed");
            SSL_free(ssl);
        }
        if(!ok&&error_cap&&!error[0])std::snprintf(error,error_cap,"HTTPS request failed");
        SSL_CTX_free(ctx);::shutdown(fd,SHUT_RDWR);::close(fd);return ok;
    };
    std::string response;
    if(!get(path,host,response))return false;
    if(response.size()+1>cap){std::snprintf(error,error_cap,"Weather response too large");return false;}
    std::memcpy(body,response.data(),response.size());body[response.size()]=0;return true;
}
#endif

[[maybe_unused]] std::string query_encode(const char* value){
    static constexpr char hex[]="0123456789ABCDEF";std::string out;
    for(const auto* p=reinterpret_cast<const unsigned char*>(value?value:"");*p;++p){
        const unsigned char c=*p;
        if((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')out.push_back(static_cast<char>(c));
        else{out.push_back('%');out.push_back(hex[c>>4]);out.push_back(hex[c&15]);}
    }
    return out;
}
void append_utf8(std::string& out,unsigned cp){
    if(cp<=0x7f)out.push_back(static_cast<char>(cp));
    else if(cp<=0x7ff){out.push_back(static_cast<char>(0xc0|(cp>>6)));out.push_back(static_cast<char>(0x80|(cp&0x3f)));}
    else if(cp<=0xffff){out.push_back(static_cast<char>(0xe0|(cp>>12)));out.push_back(static_cast<char>(0x80|((cp>>6)&0x3f)));out.push_back(static_cast<char>(0x80|(cp&0x3f)));}
    else if(cp<=0x10ffff){out.push_back(static_cast<char>(0xf0|(cp>>18)));out.push_back(static_cast<char>(0x80|((cp>>12)&0x3f)));out.push_back(static_cast<char>(0x80|((cp>>6)&0x3f)));out.push_back(static_cast<char>(0x80|(cp&0x3f)));}
}
[[maybe_unused]] bool json_string_field(const char* json,const char* key,std::string& out){
    const std::size_t key_len=std::strlen(key);
    const char* p=json;
    while(*p){
        if(*p!='"'){++p;continue;}
        const char* start=++p;
        while(*p&&*p!='"'){if(*p=='\\'&&p[1])p+=2;else ++p;}
        if(!*p)return false;
        const std::size_t len=static_cast<std::size_t>(p-start);
        ++p;
        const char* after=p;
        while(*after==' '||*after=='\t'||*after=='\r'||*after=='\n')++after;
        if(*after==':'&&len==key_len&&!std::memcmp(start,key,key_len)){
            p=after+1;
            while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n')++p;
            if(*p++!='"')return false;
            out.clear();
            for(;*p&&*p!='"';++p){unsigned char c=static_cast<unsigned char>(*p);
                if(c!='\\'){out.push_back(static_cast<char>(c));continue;}
                ++p;if(!*p)return false;
                switch(*p){case '"':out.push_back('"');break;case '\\':out.push_back('\\');break;case '/':out.push_back('/');break;
                    case 'n':out.push_back('\n');break;case 'r':out.push_back('\r');break;case 't':out.push_back('\t');break;
                    case 'b':out.push_back('\b');break;case 'f':out.push_back('\f');break;
                    case 'u':{
                        unsigned cp=0;for(unsigned i=0;i<4;i++){const char h=*++p;if(!h)return false;cp<<=4;
                            if(h>='0'&&h<='9')cp|=unsigned(h-'0');else if(h>='a'&&h<='f')cp|=unsigned(h-'a'+10);else if(h>='A'&&h<='F')cp|=unsigned(h-'A'+10);else return false;}
                        if(cp>=0xd800&&cp<=0xdbff&&p[1]=='\\'&&p[2]=='u'){
                            p+=2;unsigned low=0;for(unsigned i=0;i<4;i++){const char h=*++p;if(!h)return false;low<<=4;
                                if(h>='0'&&h<='9')low|=unsigned(h-'0');else if(h>='a'&&h<='f')low|=unsigned(h-'a'+10);else if(h>='A'&&h<='F')low|=unsigned(h-'A'+10);else return false;}
                            if(low<0xdc00||low>0xdfff)return false;
                            cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);
                        }
                        append_utf8(out,cp);break;
                    }
                    default:return false;
                }
                if(out.size()>vintendo::music::lyrics::max_file_bytes)return false;
            }
            return *p=='"';
        }
    }
    return false;
}
// Title as a lyrics service knows it: no leading track number ("01 ", "1-02. ")
// and no bracketed suffixes such as "(Remastered 2011)" or "[Official Audio]".
[[maybe_unused]] std::string clean_lyrics_title(const char* title){
    const char* p=title?title:"";
    const char* digits=p;while(*digits>='0'&&*digits<='9')++digits;
    if(digits>p&&digits-p<=3){
        const char* q=digits;
        if(*q=='-'&&q[1]>='0'&&q[1]<='9'){++q;while(*q>='0'&&*q<='9')++q;}
        if(*q=='.'||*q==' '||*q=='_'||*q=='-'){while(*q=='.'||*q==' '||*q=='_'||*q=='-')++q;if(*q)p=q;}
    }
    std::string out;int depth=0;
    for(;*p;++p){
        if(*p=='('||*p=='['){++depth;continue;}
        if((*p==')'||*p==']')&&depth){--depth;continue;}
        if(!depth)out.push_back(*p);
    }
    while(!out.empty()&&(out.back()==' '||out.back()=='-'||out.back()=='_'))out.pop_back();
    std::size_t lead=0;while(lead<out.size()&&out[lead]==' ')++lead;
    return out.substr(lead);
}
#ifndef VINTENDO_MUSIC_OFFLINE
// One lrclib request. The response buffer is heap-allocated: a stack array here
// once gave lyrics_main a 72 KiB frame, which silently killed the daemon on PS5.
bool lrclib_request(const std::string& path,std::vector<char>& body,char* error,std::size_t error_cap){
    body.assign(512*1024,'\0');error[0]=0;
    return weather_https_get("lrclib.net",path.c_str(),body.data(),body.size(),error,error_cap);
}
bool parse_synced(const char* json,std::vector<vintendo::music::lyrics::Cue>& cues){
    std::string synced;
    if(!json_string_field(json,"syncedLyrics",synced)||synced.empty())return false;
    cues.clear();vintendo::music::lyrics::parse(synced.data(),synced.size(),cues);
    return !cues.empty();
}
// Picks the search result whose duration is closest to the track (within
// `tolerance` seconds) among those that carry synced lyrics.
bool pick_search_result(const char* json,std::uint32_t duration,double tolerance,std::vector<vintendo::music::lyrics::Cue>& cues){
    const char* best=nullptr;double best_delta=tolerance+1;
    for(const char* at=std::strstr(json,"\"syncedLyrics\"");at;at=std::strstr(at+14,"\"syncedLyrics\"")){
        const char* value=at+14;while(*value==' '||*value==':')++value;
        if(*value!='"')continue; // null: plain lyrics only
        // lrclib orders keys ...,"duration":N,...,"syncedLyrics": within an object,
        // so the nearest earlier "duration" belongs to this result.
        const char* d=nullptr;
        for(const char* s=json;(s=std::strstr(s,"\"duration\""))&&s<at;s+=10)d=s;
        double seconds=-1;
        if(d){d+=10;while(*d==' '||*d==':')++d;seconds=std::strtod(d,nullptr);}
        const double delta=seconds<0?tolerance+1:(seconds>duration?seconds-duration:duration-seconds);
        if(delta<best_delta){best_delta=delta;best=at;}
    }
    return best&&best_delta<=tolerance&&parse_synced(best,cues);
}
#endif
// Tries, in order: exact match with album, exact match without album, a search
// by title + artist, then the same with a cleaned title, then title alone.
// `current` is polled between requests so a skipped track stops the lookup.
bool fetch_online_lyrics(const LyricsQuery& query,std::vector<vintendo::music::lyrics::Cue>& cues,
                         bool (*current)(std::uint32_t),char* detail,std::size_t detail_cap){
#ifdef VINTENDO_MUSIC_OFFLINE
    (void)query;(void)cues;(void)current;std::snprintf(detail,detail_cap,"offline");return false;
#else
    if(!query.title[0]||query.duration_seconds<1||query.duration_seconds>3600){std::snprintf(detail,detail_cap,"no title");return false;}
    std::vector<char> body;char error[96]{};
    const std::string duration=std::to_string(query.duration_seconds);
    const std::string title=query.title,cleaned=clean_lyrics_title(query.title);
    const std::string artist=query.artist;
    auto get=[&](const std::string& name,bool album,const char* label)->bool{
        if(artist.empty()||name.empty()||!current(query.generation))return false;
        std::string path="/api/get?track_name="+query_encode(name.c_str())+"&artist_name="+query_encode(artist.c_str());
        if(album&&query.album[0])path+="&album_name="+query_encode(query.album);
        path+="&duration="+duration;
        if(lrclib_request(path,body,error,sizeof error)&&parse_synced(body.data(),cues)){std::snprintf(detail,detail_cap,"%s",label);return true;}
        std::snprintf(detail,detail_cap,"%s:%s",label,error[0]?error:"no synced lyrics");return false;
    };
    auto search=[&](const std::string& name,bool with_artist,double tolerance,const char* label)->bool{
        if(name.empty()||!current(query.generation))return false;
        std::string path=with_artist&&!artist.empty()?
            "/api/search?track_name="+query_encode(name.c_str())+"&artist_name="+query_encode(artist.c_str()):
            "/api/search?q="+query_encode((artist.empty()?name:artist+" "+name).c_str());
        if(lrclib_request(path,body,error,sizeof error)&&pick_search_result(body.data(),query.duration_seconds,tolerance,cues)){
            std::snprintf(detail,detail_cap,"%s",label);return true;}
        std::snprintf(detail,detail_cap,"%s:%s",label,error[0]?error:"no close match");return false;
    };
    if(query.album[0]&&get(title,true,"get+album"))return true;
    if(get(title,false,"get"))return true;
    if(search(title,true,4,"search"))return true;
    if(cleaned!=title&&(get(cleaned,false,"get-clean")||search(cleaned,true,4,"search-clean")))return true;
    return search(cleaned.empty()?title:cleaned,false,3,"search-q");
#endif
}

struct VmtIoResult { std::size_t bytes=0; int rc=0; int error=0; bool ok=false; };
enum class VmtStage { Accept, ReceiveHeader, ValidateHeader, ReceivePayload, Dispatch, SendHeader, SendPayload };
const char* vmt_stage_name(VmtStage stage) {
    switch(stage){case VmtStage::Accept:return "accept";case VmtStage::ReceiveHeader:return "recv_header";
        case VmtStage::ValidateHeader:return "validate_header";case VmtStage::ReceivePayload:return "recv_payload";
        case VmtStage::Dispatch:return "dispatch";case VmtStage::SendHeader:return "send_header";
        case VmtStage::SendPayload:return "send_payload";}return "unknown";
}
void vmt_diag(bool failure, std::uint16_t operation, std::uint32_t request_id, VmtStage stage,
              int rc, int error, std::size_t rx, std::size_t tx, std::uint64_t elapsed_us) {
    static std::atomic<std::uint64_t> last_error{0},last_success{0},last_dispatch{0};
    auto& last=failure?last_error:(stage==VmtStage::Dispatch?last_dispatch:last_success);
    const auto now=mono_ms();
    const std::uint64_t interval=failure?2000ULL:(operation==static_cast<std::uint16_t>(ipc::Operation::Status)?15000ULL:3000ULL);
    auto previous=last.load(std::memory_order_relaxed);
    if(previous&&now>=previous&&now-previous<interval)return;
    if(!last.compare_exchange_strong(previous,now?now:1,std::memory_order_relaxed))return;
    char line[256];std::snprintf(line,sizeof line,
        "VMT1 server result=%s op=%u id=%u stage=%s rc=%d errno=%d rx=%u tx=%u elapsed_us=%llu",
        failure?"fail":"ok",unsigned(operation),unsigned(request_id),vmt_stage_name(stage),rc,error,
        unsigned(rx),unsigned(tx),(unsigned long long)elapsed_us);
    log_line(line);
}
VmtIoResult vmt_read_all(int fd,void* out,std::size_t size){
    VmtIoResult result{};auto* p=static_cast<std::uint8_t*>(out);
    while(size){const ssize_t n=::recv(fd,p,size,0);result.rc=static_cast<int>(n);
        if(n<0&&errno==EINTR)continue;
        if(n<=0){result.error=n<0?errno:0;return result;}
        result.bytes+=std::size_t(n);p+=n;size-=std::size_t(n);}
    result.ok=true;return result;
}
VmtIoResult vmt_write_all(int fd,const void* data,std::size_t size){
    VmtIoResult result{};const auto* p=static_cast<const std::uint8_t*>(data);
    while(size){
#ifdef MSG_NOSIGNAL
        const ssize_t n=::send(fd,p,size,MSG_NOSIGNAL);
#else
        const ssize_t n=::send(fd,p,size,0);
#endif
        result.rc=static_cast<int>(n);if(n<0&&errno==EINTR)continue;
        if(n<=0){result.error=n<0?errno:0;return result;}
        result.bytes+=std::size_t(n);p+=n;size-=std::size_t(n);}
    result.ok=true;return result;
}
bool read_all(int fd, void* out, std::size_t size) {
    auto* p = static_cast<std::uint8_t*>(out);
    while (size) {
        const ssize_t n = ::recv(fd, p, size, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n; size -= std::size_t(n);
    }
    return true;
}
bool write_all(int fd, const void* data, std::size_t size) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    while (size) {
#ifdef MSG_NOSIGNAL
        const ssize_t n = ::send(fd, p, size, MSG_NOSIGNAL);
#else
        const ssize_t n = ::send(fd, p, size, 0);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n; size -= std::size_t(n);
    }
    return true;
}
void set_error(const char* text) {
    pthread_mutex_lock(&g_mutex);
    g_status.playback = ipc::Playback::Error;
    std::snprintf(g_status.error, sizeof g_status.error, "%s", text);
    g_status.sampled_at_ms = mono_ms(); ++g_status.status_revision;
    pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_mutex);
}

bool relay_frame_on(int fd, std::uint8_t type, std::uint8_t flags, const void* payload, unsigned size) {
    if (size > VOICE_RELAY_MAX) return false;
    std::uint8_t frame[4 + VOICE_RELAY_MAX];
    voice_relay_header(frame, type, flags, size);
    if (size) std::memcpy(frame + 4, payload, size);
    return write_all(fd, frame, 4 + size);
}
bool relay_send_frame(std::uint8_t type, std::uint8_t flags, const void* payload, unsigned size) {
    pthread_mutex_lock(&g_mutex);
    const int fd=g_relay_client;
    const bool ok=fd>=0&&!g_relay_broken&&relay_frame_on(fd,type,flags,payload,size);
    if(fd>=0&&!ok)g_relay_broken=true;
    if(!ok)pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_mutex);
    return ok;
}
bool relay_wait_connected() {
    pthread_mutex_lock(&g_mutex);
    while(!g_stop.load()&&(g_relay_client<0||g_relay_broken))pthread_cond_wait(&g_changed,&g_mutex);
    const bool connected=!g_stop.load()&&g_relay_client>=0&&!g_relay_broken;
    pthread_mutex_unlock(&g_mutex);
    return connected;
}
bool relay_send_control(unsigned flags) {
    const std::uint32_t generation = std::uint32_t(mono_ms());
    std::uint8_t le[4]; for(unsigned i=0;i<4;i++)le[i]=std::uint8_t(generation>>(i*8));
    return relay_send_frame('C',std::uint8_t(flags),le,sizeof le);
}
bool relay_resume_playback() {
    while(!g_stop.load()) {
        if(!relay_wait_connected())return false;
        if(relay_send_control(1))return true;
    }
    return false;
}
void wait_deadline(std::uint64_t deadline) {
    timespec t{time_t(deadline / 1000000000ULL), long(deadline % 1000000000ULL)};
    while (!g_stop) {
        const int rc = ::clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr);
        if (rc == 0) return;
        if (rc == EINTR) continue;

        // The old error branch silently returned on a non-EINTR result,
        // letting decoding overrun the worker's bounded PCM queue. Preserve
        // the monotonic deadline and fall back to relative nanosleep.
        if (!g_pacer_fallback_reported) {
            char message[128];
            std::snprintf(message,sizeof message,"clock_nanosleep failed rc=%d; using relative monotonic fallback",rc);
            log_line(message);
#ifdef VINTENDO_MUSIC_OFFLINE
            std::fprintf(stderr,"%s\n",message);
            std::fflush(stderr);
#endif
            g_pacer_fallback_reported=true;
        }
        while (!g_stop) {
            const std::uint64_t now=mono_ns();
            if (now>=deadline) return;
            const std::uint64_t left=deadline-now;
            timespec relative{time_t(left/1000000000ULL),long(left%1000000000ULL)};
            if (::nanosleep(&relative,nullptr)==0) continue;
            if (errno==EINTR) continue;
            ::usleep(1000);
        }
        return;
    }
}
void status_update(ipc::Playback playback, std::uint64_t pos, std::uint64_t duration) {
    pthread_mutex_lock(&g_mutex);
    g_status.playback = playback;
    g_status.position_ms = pos;
    g_status.duration_ms = duration;
    const std::uint64_t mins = g_total_play_sec.load(std::memory_order_relaxed) / 60ULL;
    const std::uint16_t packed = mins > 65535ULL ? 65535u : static_cast<std::uint16_t>(mins);
    g_status.reserved[0] = static_cast<std::uint8_t>(packed & 0xffu);
    g_status.reserved[1] = static_cast<std::uint8_t>((packed >> 8) & 0xffu);
    g_status.sampled_at_ms = mono_ms();
    ++g_status.status_revision;
    pthread_mutex_unlock(&g_mutex);
}
void status_track(const LibraryTrack& track,unsigned index) {
    pthread_mutex_lock(&g_mutex);
    std::snprintf(g_status.track_id,sizeof g_status.track_id,"%s",track.id);
    std::snprintf(g_status.title,sizeof g_status.title,"%s",track.title);
    std::snprintf(g_status.artist,sizeof g_status.artist,"%s",track.artist);
    std::snprintf(g_status.album,sizeof g_status.album,"%s",track.album);
    std::snprintf(g_status.artwork_path,sizeof g_status.artwork_path,"%s",track.artwork);
    (void)index;g_status.queue_index=g_queue_position;g_status.source=!std::strncmp(track.path,"smb://",6)?ipc::Source::Smb:
        std::strstr(track.path,"/mnt/usb")?ipc::Source::Usb:ipc::Source::Internal;
    g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
    pthread_mutex_unlock(&g_mutex);
}

void status_lyric(const char* line,const char* previous="",const char* next="") {
    pthread_mutex_lock(&g_mutex);
    const char* value=line?line:"";
    const char* before=previous?previous:"";
    const char* after=next?next:"";
    if(std::strncmp(g_status.lyric_line,value,sizeof g_status.lyric_line)||
       std::strncmp(g_status.lyric_previous,before,sizeof g_status.lyric_previous-1)||
       std::strncmp(g_status.lyric_next,after,sizeof g_status.lyric_next-1)){
        std::snprintf(g_status.lyric_line,sizeof g_status.lyric_line,"%.127s",value);
        std::snprintf(g_status.lyric_previous,sizeof g_status.lyric_previous,"%.95s",before);
        std::snprintf(g_status.lyric_next,sizeof g_status.lyric_next,"%.95s",after);
        g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
    }
    pthread_mutex_unlock(&g_mutex);
}
// `cursor` is one past the active cue: the active line is cues[cursor-1].
void publish_lyric(const std::vector<vintendo::music::lyrics::Cue>& cues,std::size_t cursor,const std::string& active){
    const char* previous=cursor>=2?cues[cursor-2].text.c_str():"";
    const char* next=cursor<cues.size()?cues[cursor].text.c_str():"";
    status_lyric(active.c_str(),previous,next);
}

std::vector<vintendo::music::lyrics::Cue> load_lyrics(const char* track_path,struct smb2_context* ctx) {
    namespace lyrics=vintendo::music::lyrics;
    namespace art=vintendo::music::art;
    std::vector<lyrics::Cue> cues;
    char sidecar[800]{};
    const bool remote=track_path&&!std::strncmp(track_path,"smb://",6);
    if(remote){
        const char* host=std::strchr(track_path+6,'/');
        const char* relative=host?std::strchr(host+1,'/'):nullptr;
        if(!relative||!ctx||!lyrics::sidecar_path(relative+1,sidecar,sizeof sidecar))return cues;
        struct smb2fh* file=smb2_open(ctx,sidecar,O_RDONLY);if(!file)return cues;
        struct smb2_stat_64 st{};const bool valid=!smb2_fstat(ctx,file,&st)&&st.smb2_size&&st.smb2_size<=lyrics::max_file_bytes;
        if(valid){
            const auto size=static_cast<std::size_t>(st.smb2_size);
            std::vector<char> data(size);
            SmbReader reader{ctx,file};
            if(art::read_full(read_smb,&reader,0,reinterpret_cast<std::uint8_t*>(data.data()),size)==static_cast<long>(size))
                lyrics::parse(data.data(),size,cues);
        }
        smb2_close(ctx,file);
    }else{
        if(!lyrics::sidecar_path(track_path,sidecar,sizeof sidecar))return cues;
        FILE* file=std::fopen(sidecar,"rb");if(!file)return cues;
        if(::fseek(file,0,SEEK_END)==0){const long n=::ftell(file);if(n>0&&static_cast<std::size_t>(n)<=lyrics::max_file_bytes&&::fseek(file,0,SEEK_SET)==0){
            std::vector<char> data(static_cast<std::size_t>(n));
            if(std::fread(data.data(),1,data.size(),file)==data.size())lyrics::parse(data.data(),data.size(),cues);
        }}
        std::fclose(file);
    }
    return cues;
}

void request_online_lyrics(const LibraryTrack& track,std::uint32_t generation,std::uint64_t duration_ms,bool local_found,
                           std::uint32_t& seen_revision){
    pthread_mutex_lock(&g_mutex);
    g_remote_lyrics.clear();g_remote_lyrics_generation=generation;++g_remote_lyrics_revision;
    const auto seconds=static_cast<std::uint32_t>(duration_ms/1000ULL);
    if(local_found){
        g_status.lyrics_state=ipc::LyricsState::Available;
    }else if(g_lyrics_thread_started&&!g_offline&&track.title[0]&&seconds>=1&&seconds<=3600){
        g_lyrics_query={};g_lyrics_query.generation=generation;g_lyrics_query.duration_seconds=seconds;
        std::snprintf(g_lyrics_query.title,sizeof g_lyrics_query.title,"%.95s",track.title);
        std::snprintf(g_lyrics_query.artist,sizeof g_lyrics_query.artist,"%.79s",track.artist);
        std::snprintf(g_lyrics_query.album,sizeof g_lyrics_query.album,"%.79s",track.album);
        g_lyrics_pending=true;g_status.lyrics_state=ipc::LyricsState::Loading;
        pthread_cond_broadcast(&g_changed);
    }else{
        g_status.lyrics_state=ipc::LyricsState::NotFound;
    }
    seen_revision=g_remote_lyrics_revision;
    g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
    pthread_mutex_unlock(&g_mutex);
}

bool lyrics_generation_current(std::uint32_t generation){
    pthread_mutex_lock(&g_mutex);
    const bool current=!g_stop&&g_track_generation==generation&&g_remote_lyrics_generation==generation;
    pthread_mutex_unlock(&g_mutex);return current;
}
// Caches thumbnails for the queued folders over one SMB connection. Yields as
// soon as a lyrics lookup is waiting, since that is visible on the player.
void drain_folder_art(){
    struct smb2_context* ctx=smb_connect();
    unsigned cached=0,missing=0;
    for(;;){
        pthread_mutex_lock(&g_mutex);
        if(g_stop||g_lyrics_pending||g_folder_art_queue.empty()){
            if(!ctx)g_folder_art_queue.clear(); // SMB unreachable: retried on the next browse
            pthread_mutex_unlock(&g_mutex);break;
        }
        const std::string folder=g_folder_art_queue.front();g_folder_art_queue.erase(g_folder_art_queue.begin());
        const auto key=ipc::folder_art_key(folder.c_str());
        if(ctx)g_folder_art_tried[key]=true;
        pthread_mutex_unlock(&g_mutex);
        if(!ctx)continue;
        if(folder_art_cached(key)||find_folder_art(ctx,folder.c_str(),key,0))++cached;else ++missing;
    }
    if(ctx)smb2_destroy_context(ctx);
    char line[128];std::snprintf(line,sizeof line,"folder art batch cached=%u none=%u smb=%s",cached,missing,ctx?"ok":"connect-failed");
    log_line(line);
}
void* lyrics_main(void*){
    for(;;){
        pthread_mutex_lock(&g_mutex);
        while(!g_stop&&!g_lyrics_pending&&g_folder_art_queue.empty())pthread_cond_wait(&g_changed,&g_mutex);
        if(g_stop){pthread_mutex_unlock(&g_mutex);break;}
        if(!g_lyrics_pending){pthread_mutex_unlock(&g_mutex);drain_folder_art();continue;}
        const LyricsQuery query=g_lyrics_query;g_lyrics_pending=false;
        pthread_mutex_unlock(&g_mutex);

        // Space requests to lrclib when tracks are skipped quickly. Wait rather
        // than drop the lookup (dropping left that track with no lyrics).
        while(g_last_lyrics_lookup_ms&&mono_ms()-g_last_lyrics_lookup_ms<1000&&!g_stop)::usleep(100000);
        if(!lyrics_generation_current(query.generation))continue;
        g_last_lyrics_lookup_ms=mono_ms();
        std::vector<vintendo::music::lyrics::Cue> fetched;char detail[96]{};
        const bool ok=fetch_online_lyrics(query,fetched,lyrics_generation_current,detail,sizeof detail);
        const unsigned cue_count=ok?unsigned(fetched.size()):0u;
        pthread_mutex_lock(&g_mutex);
        if(!g_stop&&g_track_generation==query.generation&&g_remote_lyrics_generation==query.generation){
            if(ok){g_remote_lyrics.swap(fetched);g_status.lyrics_state=ipc::LyricsState::Available;}
            else g_status.lyrics_state=ipc::LyricsState::NotFound;
            ++g_remote_lyrics_revision;g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
        }
        pthread_mutex_unlock(&g_mutex);
        char line[256];
        std::snprintf(line,sizeof line,"synced lyrics lookup %s via=%.60s title=%.60s artist=%.40s cues=%u",
            ok?"found":"none",detail,query.title,query.artist,cue_count);
        log_line(line);
    }
    return nullptr;
}

void* player_main(void*) {
    unsigned consecutive_open_errors = 0;
    for (;;) {
        char track_path[512]{};LibraryTrack track{};unsigned track_index=0;std::uint32_t track_generation=0;
        pthread_mutex_lock(&g_mutex);
        while (!g_stop && !g_play_requested) pthread_cond_wait(&g_changed, &g_mutex);
        if (g_stop) { pthread_mutex_unlock(&g_mutex); break; }
        g_play_requested = false; g_paused = false;g_seek_requested=false;
        track_generation=g_track_generation;track_index=g_current_track;
        if(track_index<g_library.size())track=g_library[track_index];
        std::snprintf(track_path,sizeof track_path,"%s",track.path[0]?track.path:g_track);
        pthread_mutex_unlock(&g_mutex);

        unsigned rate=0, channels=0;
        status_update(ipc::Playback::Loading, 0, 0);
        status_lyric("");
        if(!track_path[0]){set_error("No music tracks are available");continue;}
        struct smb2_context* track_smb=nullptr;
        if(!std::strncmp(track_path,"smb://",6)){
            track_smb=smb_connect();if(!track_smb){set_error("Could not connect to configured SMB music share");continue;}
            vr_smb_set_context(track_smb);
        }
        if(track.path[0]){
            if(!enrich_track(track,track_smb)&&track_smb){
                // Replace a connection that failed while reading tags.
                vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);track_smb=smb_connect();
                if(!track_smb){set_error("Could not connect to configured SMB music share");continue;}
                vr_smb_set_context(track_smb);
            }
            pthread_mutex_lock(&g_mutex);
            if(track_index<g_library.size()&&!std::strcmp(g_library[track_index].path,track.path))g_library[track_index]=track;
            pthread_mutex_unlock(&g_mutex);
        }
        auto lyrics=load_lyrics(track_path,track_smb);
        vr_dec* decoder = vr_open(track_path, &rate, &channels);
        if (!decoder || !rate || !channels || channels > kChannelsMax) {
            if (decoder) vr_close(decoder);
            if(track_smb){vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);}
            bool skipped = false;
            if(!g_offline && consecutive_open_errors < 3){
                pthread_mutex_lock(&g_mutex);
                if(g_track_generation==track_generation && g_queue.size()>1){
                    ++consecutive_open_errors;
                    g_queue_position=(g_queue_position+1)%static_cast<unsigned>(g_queue.size());
                    g_current_track=g_queue[g_queue_position];
                    ++g_track_generation;g_play_requested=true;pthread_cond_broadcast(&g_changed);
                    skipped=true;
                }
                pthread_mutex_unlock(&g_mutex);
            }
            if(skipped){log_line("skipping unreadable audio track");continue;}
            consecutive_open_errors = 0;
            set_error("无法打开音频文件");
            continue;
        }
        consecutive_open_errors = 0;
        const unsigned long long source_frames = vr_length(decoder);
        const std::uint64_t duration_ms = source_frames ? source_frames * 1000ULL / rate : 0;
        status_track(track,track_index);
        if(!g_offline&&track_path[0]){
            std::uint8_t pv=50,ps=0;ipc::Repeat pr=ipc::Repeat::Off;
            pthread_mutex_lock(&g_mutex);
            std::snprintf(g_last_track,sizeof g_last_track,"%s",track_path);
            pv=g_status.independent_volume;ps=g_status.shuffle;pr=g_status.repeat;
            pthread_mutex_unlock(&g_mutex);
            save_prefs(pv,ps,pr,track_path);
        }
        std::uint32_t seen_lyrics_revision=0;
        request_online_lyrics(track,track_generation,duration_ms,!lyrics.empty(),seen_lyrics_revision);
        const double step = double(rate) / double(kRate);
        double phase = 0.0;
        long have = 0;
        std::uint64_t played_frames = 0;
        std::uint64_t accum_play_frames = 0;
        std::uint64_t last_total_save_sec = g_total_play_sec.load(std::memory_order_relaxed);
        std::size_t lyric_cursor=0;std::string active_lyric;
        bool ended = false, failed = false;
        FILE* offline = nullptr;
        if (g_offline) offline = std::fopen(g_offline_path, "wb");
        else if(!relay_wait_connected()) { vr_close(decoder);if(track_smb){vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);}break; }
        if (g_offline && !offline) {
            vr_close(decoder); set_error("VUI ShellUI audio relay is unavailable");
            if(track_smb){vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);}
            continue;
        }
        if(!g_offline&&!relay_resume_playback()) {vr_close(decoder);if(track_smb){vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);}break;}
        status_update(ipc::Playback::Playing, 0, duration_ms);
        char decoder_info[192];
        std::snprintf(decoder_info,sizeof decoder_info,"decoder ready; source is local; rate=%u channels=%u source_frames=%llu duration_ms=%llu output=authenticated VUI relay",rate,channels,source_frames,(unsigned long long)duration_ms);
        log_line(decoder_info);

        std::int16_t raw[kGrain*16]{};
        std::int16_t source[kGrain*8]{};
        std::int16_t converted[kGrain*2]{};
        std::uint64_t deadline = mono_ns();
        const std::uint64_t playback_started_ns=deadline;
        while (!ended && !g_stop) {
            pthread_mutex_lock(&g_mutex);
            const bool pause = g_paused;
            const bool switched=g_track_generation!=track_generation;
            const bool seek=g_seek_requested;const std::uint64_t seek_ms=g_seek_to_ms;g_seek_requested=false;
            pthread_mutex_unlock(&g_mutex);
            if(switched){ended=true;break;}
            if(seek){
                const std::uint64_t target=seek_ms*rate/1000ULL;
                if(vr_seek(decoder,target)==0){played_frames=seek_ms*kRate/1000ULL;phase=0;have=0;lyric_cursor=0;active_lyric.clear();
                    while(lyric_cursor<lyrics.size()&&lyrics[lyric_cursor].at_ms<=seek_ms)active_lyric=lyrics[lyric_cursor++].text;
                    publish_lyric(lyrics,lyric_cursor,active_lyric);
                    if(!g_offline&&!pause){(void)relay_send_control(0);if(!relay_resume_playback()){failed=true;break;}}
                    deadline=mono_ns();
                    status_update(pause?ipc::Playback::Paused:ipc::Playback::Playing,played_frames*1000ULL/kRate,duration_ms);}
            }
            if (pause) {
                if (!g_offline) (void)relay_send_control(0);
                status_update(ipc::Playback::Paused, played_frames*1000ULL/kRate, duration_ms);
                bool stop=false,track_switched=false,seek_while_paused=false;
                pthread_mutex_lock(&g_mutex);
                while (!g_stop && g_paused && g_track_generation==track_generation && !g_seek_requested)
                    pthread_cond_wait(&g_changed, &g_mutex);
                stop = g_stop;
                track_switched = g_track_generation!=track_generation;
                seek_while_paused = g_paused && g_seek_requested;
                pthread_mutex_unlock(&g_mutex);
                if (stop) break;
                if (track_switched) { ended=true; break; }
                if (seek_while_paused) continue;
                if(!g_offline&&!relay_resume_playback()) {failed=true;break;}
                deadline=mono_ns(); status_update(ipc::Playback::Playing, played_frames*1000ULL/kRate,duration_ms);
                continue;
            }
            unsigned out_frames=0;
            while (out_frames<kGrain) {
                while (long(phase)+1>=have) {
                    long keep=0;
                    if (have>0) { source[0]=source[(have-1)*2]; source[1]=source[(have-1)*2+1]; keep=1; phase-=double(have-1); }
                    else phase=0;
                    long want=(long)(kGrain*16)/long(channels);
                    if (want>(long)kGrain*4-1) want=(long)kGrain*4-1;
                    const long got=vr_read(decoder,raw,want);
                    if (got<=0) { ended=true; break; }
                    for (long i=0;i<got;i++) {
                        source[(keep+i)*2]=raw[i*long(channels)];
                        source[(keep+i)*2+1]=raw[i*long(channels)+(channels>1?1:0)];
                    }
                    have=keep+got;
                }
                // When the decoder reaches EOF, the final source sample still
                // has a valid nearest-neighbour value. Emit it once rather than
                // losing the last resampled output frame.
                if (ended && long(phase)>=have) break;
                if (ended && have<=0) break;
                const long i0=long(phase); const double frac=phase-double(i0);
                const long i1=i0+1<have?i0+1:i0;
                for (int c=0;c<2;c++) {
                    const double a=source[i0*2+c], b=source[i1*2+c];
                    const double value=a+(b-a)*frac;
                    converted[out_frames*2+c]=std::int16_t(value>32767?32767:value< -32768?-32768:value);
                }
                ++out_frames; phase+=step;
            }
            if (!out_frames) break;
            const unsigned volume=g_volume_atomic.load(std::memory_order_relaxed);
            if(volume<100){
                const std::int32_t gain=std::int32_t(volume)*std::int32_t(volume);
                for(unsigned i=0;i<out_frames*2;i++)converted[i]=std::int16_t((std::int32_t(converted[i])*gain)/10000);
            }
            if (source_frames) {
                const std::uint64_t target_frames =
                    (source_frames / rate) * kRate + (source_frames % rate) * kRate / rate;
                if (played_frames >= target_frames) { ended=true; break; }
                const std::uint64_t remaining = target_frames - played_frames;
                if (out_frames > remaining) { out_frames=unsigned(remaining); ended=true; }
                if (!out_frames) break;
            }
            if (out_frames<kGrain) std::memset(converted+out_frames*2,0,(kGrain-out_frames)*4);
            bool wrote=false;
            if (g_offline) wrote=std::fwrite(converted,4,out_frames,offline)==out_frames;
            else wrote=relay_send_frame('P',0,converted,kGrain*4);
            if(!wrote&&!g_offline&&!g_stop.load())
                wrote=relay_resume_playback()&&relay_send_frame('P',0,converted,kGrain*4);
            if (!wrote) { failed=true; break; }
            played_frames+=out_frames;
            accum_play_frames+=out_frames;
            if(accum_play_frames>=kRate){
                const std::uint64_t add_sec=accum_play_frames/kRate;
                accum_play_frames%=kRate;
                const std::uint64_t total_now=g_total_play_sec.fetch_add(add_sec,std::memory_order_relaxed)+add_sec;
                if(!g_offline&&total_now>=last_total_save_sec+15){
                    last_total_save_sec=total_now;
                    std::uint8_t pv=50,ps=0;ipc::Repeat pr=ipc::Repeat::Off;char pt[512]{};
                    pthread_mutex_lock(&g_mutex);
                    pv=g_status.independent_volume;ps=g_status.shuffle;pr=g_status.repeat;
                    std::snprintf(pt,sizeof pt,"%s",g_last_track);
                    pthread_mutex_unlock(&g_mutex);
                    save_prefs(pv,ps,pr,pt);
                }
            }
            status_update(ipc::Playback::Playing,played_frames*1000ULL/kRate,duration_ms);
            const std::uint64_t lyric_position_ms=played_frames*1000ULL/kRate;
            bool lyrics_replaced=false;
            pthread_mutex_lock(&g_mutex);
            if(g_remote_lyrics_generation==track_generation&&g_remote_lyrics_revision!=seen_lyrics_revision){
                lyrics=g_remote_lyrics;seen_lyrics_revision=g_remote_lyrics_revision;lyrics_replaced=true;
            }
            pthread_mutex_unlock(&g_mutex);
            if(lyrics_replaced){
                lyric_cursor=0;active_lyric.clear();
                while(lyric_cursor<lyrics.size()&&lyrics[lyric_cursor].at_ms<=lyric_position_ms)
                    active_lyric=lyrics[lyric_cursor++].text;
            }
            while(lyric_cursor<lyrics.size()&&lyrics[lyric_cursor].at_ms<=lyric_position_ms)
                active_lyric=lyrics[lyric_cursor++].text;
            publish_lyric(lyrics,lyric_cursor,active_lyric);
            // The ShellUI relay drains one 256-frame grain per AudioOutOutput call.
            // Pace the producer at 48 kHz instead of allowing the bounded relay ring to overrun.
            deadline+=std::uint64_t(out_frames)*1000000000ULL/kRate;
            wait_deadline(deadline);
        }
        if (offline) std::fclose(offline);
        if(ended&&!failed&&!g_stop){
            char completion[160];
            std::snprintf(completion,sizeof completion,"playback reached decoder EOF emitted_frames=%llu source_frames=%llu elapsed_ms=%llu",(unsigned long long)played_frames,source_frames,(unsigned long long)((mono_ns()-playback_started_ns)/1000000ULL));
            log_line(completion);
        }
        if(!g_offline)(void)relay_send_control(ended&&!failed?vintendo::music::relay::control_drain:0);
        vr_close(decoder);
        if(track_smb){vr_smb_set_context(nullptr);smb2_destroy_context(track_smb);}
        if (failed) set_error("PCM relay disconnected or write failed");
        else if (!g_stop) {
            pthread_mutex_lock(&g_mutex);const bool switched=g_track_generation!=track_generation;
            const auto repeat=g_status.repeat;const bool has_tracks=!g_queue.empty();
            if(ended&&!switched&&has_tracks){
                bool advance=false;
                if(repeat==ipc::Repeat::One){
                    advance=true;
                }else if(repeat==ipc::Repeat::All){
                    const unsigned n=static_cast<unsigned>(g_queue.size());
                    if(g_status.shuffle){
                        g_random^=g_random<<13;g_random^=g_random>>17;g_random^=g_random<<5;
                        g_queue_position=n>1?(g_queue_position+1+(g_random%(n-1)))%n:0;
                    }else{
                        g_queue_position=(g_queue_position+1)%n;
                    }
                    g_current_track=g_queue[g_queue_position];
                    advance=true;
                }else if(g_status.shuffle&&g_queue.size()>1){
                    const unsigned n=static_cast<unsigned>(g_queue.size());
                    g_random^=g_random<<13;g_random^=g_random>>17;g_random^=g_random<<5;
                    g_queue_position=(g_queue_position+1+(g_random%(n-1)))%n;
                    g_current_track=g_queue[g_queue_position];
                    advance=true;
                }else if(g_queue_position+1<g_queue.size()){
                    ++g_queue_position;
                    g_current_track=g_queue[g_queue_position];
                    advance=true;
                }
                if(advance){track_generation=++g_track_generation;g_play_requested=true;pthread_cond_broadcast(&g_changed);}
            }
            const bool restart=g_play_requested||switched;
            pthread_mutex_unlock(&g_mutex);
            if(!restart)status_update(ipc::Playback::Stopped,played_frames*1000ULL/kRate,duration_ms);
        }
    }
    return nullptr;
}

bool text_matches(const char* value,const char* query){return !query||!query[0]||::strcasestr(value,query)!=nullptr;}
unsigned folder_letter_rank(const char* text){
    const unsigned char c=static_cast<unsigned char>(text&&text[0]?text[0]:0);
    const unsigned char upper=(c>='a'&&c<='z')?static_cast<unsigned char>(c-('a'-'A')):c;
    return upper>='A'&&upper<='Z'?unsigned(upper-'A'+1):0;
}
int folder_title_compare(const char* a,const char* b){
    const unsigned ra=folder_letter_rank(a),rb=folder_letter_rank(b);
    if(ra!=rb)return ra<rb?-1:1;
    const auto* pa=reinterpret_cast<const unsigned char*>(a);
    const auto* pb=reinterpret_cast<const unsigned char*>(b);
    while(*pa&&*pb){
        const unsigned char ca=(*pa>='A'&&*pa<='Z')?static_cast<unsigned char>(*pa+('a'-'A')):*pa;
        const unsigned char cb=(*pb>='A'&&*pb<='Z')?static_cast<unsigned char>(*pb+('a'-'A')):*pb;
        if(ca!=cb)return ca<cb?-1:1;
        ++pa;++pb;
    }
    return *pa==*pb?0:(*pa?1:-1);
}
struct SmbBrowseEntry { bool folder=false;char path[512]{},title[96]{};LibraryTrack track{}; };
// Lists one SMB folder (relative to the configured root), sorted. Touches no
// shared state, so the VMT1 and phone threads may each call it.
bool list_smb_folder(const char* query,std::size_t query_len,std::vector<SmbBrowseEntry>& entries,std::vector<LibraryTrack>& folder_tracks){
    const ShareConfig share=share_config();
    if(!share.enabled||query_len>=sizeof ipc::Request::query||!safe_relative_path(query,query_len)||
       !safe_relative_path(share.root,std::strlen(share.root)))return false;
    char remote[512]{};
    int n=std::snprintf(remote,sizeof remote,"%s%s%.*s",share.root,
        (share.root[0]&&query_len)?"/":"",int(query_len),query);
    if(n<0||std::size_t(n)>=sizeof remote)return false;
    struct smb2_context* ctx=smb_connect();
    if(!ctx){log_line("SMB folder browse failed stage=connect");return false;}
    struct smb2dir* dir=smb2_opendir(ctx,remote[0]?remote:"");
    if(!dir){smb2_destroy_context(ctx);log_line("SMB folder browse failed stage=opendir");return false;}
    struct smb2dirent* entry;
    while((entry=smb2_readdir(ctx,dir))){
        if(!entry->name||!entry->name[0]||!std::strcmp(entry->name,".")||!std::strcmp(entry->name,".."))continue;
        const std::size_t name_len=std::strlen(entry->name);
        if(!safe_relative_path(entry->name,name_len)||std::strchr(entry->name,'/'))continue;
        SmbBrowseEntry item{};
        n=std::snprintf(item.path,sizeof item.path,"%.*s%s%.*s",int(query_len),query,
            query_len?"/":"",int(name_len),entry->name);
        if(n<0||std::size_t(n)>=sizeof item.path||!safe_relative_path(item.path,std::size_t(n)))continue;
        std::snprintf(item.title,sizeof item.title,"%.95s",entry->name);
        if(entry->st.smb2_type==SMB2_TYPE_DIRECTORY)item.folder=true;
        else {
            char full_relative[768]{};
            n=std::snprintf(full_relative,sizeof full_relative,"%s%s%s",share.root,
                (share.root[0]&&item.path[0])?"/":"",item.path);
            if(n<0||std::size_t(n)>=sizeof full_relative)continue;
            char uri[1024]{};
            n=std::snprintf(uri,sizeof uri,"smb://%s/%s/%s",share.ip[0]?share.ip:share.host,share.share,full_relative);
            if(n<0||std::size_t(n)>=sizeof uri||!vr_is_audio(uri))continue;
            item.track=make_smb_track(uri,item.path,entry->name);
            folder_tracks.push_back(item.track);
        }
        entries.push_back(item);
    }
    smb2_closedir(ctx,dir);smb2_destroy_context(ctx);
    std::sort(entries.begin(),entries.end(),[](const SmbBrowseEntry& a,const SmbBrowseEntry& b){
        if(a.folder!=b.folder)return a.folder;
        const int by_title=folder_title_compare(a.title,b.title);return by_title?by_title<0:std::strcmp(a.path,b.path)<0;
    });
    std::sort(folder_tracks.begin(),folder_tracks.end(),[](const LibraryTrack& a,const LibraryTrack& b){
        const int by_title=folder_title_compare(a.title,b.title);return by_title?by_title<0:std::strcmp(a.path,b.path)<0;
    });
    return true;
}
// Queues thumbnails for folders that are not cached. A TV page replaces the
// queue; a phone page adds to it.
void queue_folder_art(const std::vector<std::string>& wanted,bool replace){
    pthread_mutex_lock(&g_mutex);
    if(replace)g_folder_art_queue.clear();
    for(const auto& path:wanted)
        if(g_folder_art_queue.size()<256&&!g_folder_art_tried.count(ipc::folder_art_key(path.c_str()))&&
           std::find(g_folder_art_queue.begin(),g_folder_art_queue.end(),path)==g_folder_art_queue.end())g_folder_art_queue.push_back(path);
    if(!g_folder_art_queue.empty())pthread_cond_broadcast(&g_changed);
    pthread_mutex_unlock(&g_mutex);
}
// Recent listings, for the VMT1 thread only: connecting to the share can take
// longer than the card waits, and paging or a letter jump needs no re-read.
// RefreshLibrary (from any thread) makes them stale.
struct SmbListing{std::string path;std::uint64_t at_ms=0;unsigned generation=0;
    std::vector<SmbBrowseEntry> entries;std::vector<LibraryTrack> tracks;};
std::atomic<unsigned> g_smb_listing_generation{0};
const SmbListing* smb_listing(const char* query,std::size_t query_len,bool opening){
    static std::vector<SmbListing> cache;
    const unsigned generation=g_smb_listing_generation.load();
    const std::string path(query,query_len);
    const std::uint64_t max_age=opening?60000:600000;
    for(std::size_t i=0;i<cache.size();++i)if(cache[i].path==path){
        if(cache[i].generation==generation&&mono_ms()-cache[i].at_ms<max_age){
            std::rotate(cache.begin(),cache.begin()+i,cache.begin()+i+1);return &cache.front();}
        cache.erase(cache.begin()+i);break;
    }
    SmbListing fresh;fresh.path=path;fresh.generation=generation;
    if(!list_smb_folder(query,query_len,fresh.entries,fresh.tracks))return nullptr;
    fresh.at_ms=mono_ms();
    cache.insert(cache.begin(),std::move(fresh));if(cache.size()>4)cache.pop_back();
    return &cache.front();
}
void make_smb_folder_page(const ipc::Request& payload,ipc::Page& page){
    pthread_mutex_lock(&g_mutex);page.header.revision=g_status.library_revision;pthread_mutex_unlock(&g_mutex);
    const std::size_t query_len=strnlen(payload.query,sizeof payload.query);
    const SmbListing* listing=smb_listing(payload.query,query_len,!payload.page&&!payload.value);
    if(!listing){
        page.header.reserved=0xffff; // the card tells this apart from an empty folder
        g_smb_folder_tracks.clear();g_smb_active_folder[0]=0;return;}
    const auto& entries=listing->entries;
    g_smb_folder_tracks=listing->tracks;
    std::snprintf(g_smb_active_folder,sizeof g_smb_active_folder,"%.255s",payload.query);
    page.header.total=static_cast<std::uint32_t>(entries.size());
    const bool letter_jump=payload.value=='#'||(payload.value>='A'&&payload.value<='Z')||
        (payload.value>='a'&&payload.value<='z');
    if(letter_jump&&!entries.empty()){
        const char requested[]{static_cast<char>(payload.value),0};
        const unsigned wanted=payload.value=='#'?0:folder_letter_rank(requested);
        std::size_t target=entries.size()-1;
        for(std::size_t i=0;i<entries.size();++i)if(folder_letter_rank(entries[i].title)>=wanted){target=i;break;}
        page.header.offset=static_cast<std::uint32_t>(target/ipc::browse_page_size*ipc::browse_page_size);
        page.header.reserved=static_cast<std::uint16_t>(target-page.header.offset);
    }else page.header.offset=payload.page*ipc::browse_page_size;
    if(page.header.offset<page.header.total){
        const unsigned count=std::min<unsigned>(ipc::browse_page_size,page.header.total-page.header.offset);
        page.header.count=static_cast<std::uint16_t>(count);
        for(unsigned i=0;i<count;i++){
            const auto& source=entries[page.header.offset+i];auto& out=page.items[i];
            if(source.folder){out.item_kind=ipc::ItemKind::Folder;
                std::snprintf(out.id,sizeof out.id,"%08x",track_hash(source.path));
                std::snprintf(out.title,sizeof out.title,"%.79s",source.title);
                std::snprintf(out.subtitle,sizeof out.subtitle,"Folder");
                std::snprintf(out.artwork_path,sizeof out.artwork_path,"%.255s",source.path);
            }else{
                out.item_kind=ipc::ItemKind::Track;
                std::snprintf(out.id,sizeof out.id,"%s",source.track.id);
                std::snprintf(out.title,sizeof out.title,"%.79s",source.track.title);
                std::snprintf(out.subtitle,sizeof out.subtitle,"%.36s%s%.36s",source.track.artist,
                    source.track.album[0]?" · ":"",source.track.album);
                std::snprintf(out.artwork_path,sizeof out.artwork_path,"%.255s",source.track.artwork);
            }
        }
    }
    // Queue thumbnails for this page's folders; the newest page replaces the queue.
    {
        std::vector<std::string> wanted;
        for(unsigned i=0;i<page.header.count;i++){
            const auto& item=page.items[i];
            if(item.item_kind!=ipc::ItemKind::Folder||!item.artwork_path[0])continue;
            const auto key=ipc::folder_art_key(item.artwork_path);
            if(folder_art_cached(key))continue;
            wanted.emplace_back(item.artwork_path);
        }
        queue_folder_art(wanted,true);
    }
    char line[192];std::snprintf(line,sizeof line,"SMB folder browse ok path=%.64s entries=%u tracks=%u page=%u",
        payload.query,unsigned(page.header.total),unsigned(g_smb_folder_tracks.size()),unsigned(page.header.offset/ipc::browse_page_size));
    log_line(line);
}
void make_browse_page(const ipc::Header& request,const ipc::Request& payload,ipc::Page& page){
    page=ipc::Page{};
    const auto op=static_cast<ipc::Operation>(request.operation);
    if(op==ipc::Operation::BrowseFolders){make_smb_folder_page(payload,page);return;}
    if(op==ipc::Operation::BrowsePlaylists){
        pthread_mutex_lock(&g_mutex);
        page.header.revision=g_status.library_revision;
        page.header.total=static_cast<std::uint32_t>(g_playlists.size());page.header.offset=payload.page*ipc::browse_page_size;
        if(page.header.offset<page.header.total){const unsigned n=std::min<unsigned>(ipc::browse_page_size,page.header.total-page.header.offset);page.header.count=static_cast<std::uint16_t>(n);
            for(unsigned i=0;i<n;i++){const auto& playlist=g_playlists[page.header.offset+i];auto& out=page.items[i];std::snprintf(out.id,sizeof out.id,"%s",playlist.id);
                std::snprintf(out.title,sizeof out.title,"%s",playlist.title);std::snprintf(out.subtitle,sizeof out.subtitle,"M3U playlist");}}
        pthread_mutex_unlock(&g_mutex);return;
    }
    // Snapshot library metadata under the lock, then filter/sort and read any
    // .m3u playlist file outside g_mutex so playback is never stalled.
    std::vector<LibraryTrack> library_snapshot;
    char playlist_path[512]{};
    pthread_mutex_lock(&g_mutex);
    page.header.revision=g_status.library_revision;
    library_snapshot=g_library;
    if(op==ipc::Operation::BrowseTracks&&!std::strncmp(payload.query,"p:",2)){
        for(const auto& p:g_playlists)if(!std::strcmp(p.id,payload.query+2)){
            std::snprintf(playlist_path,sizeof playlist_path,"%s",p.path);break;}
    }
    pthread_mutex_unlock(&g_mutex);

    std::vector<const LibraryTrack*> tracks;
    if(op==ipc::Operation::BrowseTracks){
        if(!std::strncmp(payload.query,"p:",2)){
            if(playlist_path[0]){
                for(const auto& path:read_playlist_paths(playlist_path)){
                    const unsigned at=find_track_in(library_snapshot,path.c_str());
                    if(at<library_snapshot.size())tracks.push_back(&library_snapshot[at]);
                }
            }
        }else {
            for(const auto& track:library_snapshot)
                if(text_matches(track.title,payload.query)||text_matches(track.artist,payload.query)||text_matches(track.album,payload.query))
                    tracks.push_back(&track);
            // The playback queue may move the current track to its front. Keep
            // the library browser stable and predictable, independent of which
            // track is playing or whether shuffle is enabled.
            std::sort(tracks.begin(),tracks.end(),[](const LibraryTrack* a,const LibraryTrack* b){
                const int by_title=std::strcmp(a->title,b->title);
                return by_title?by_title<0:std::strcmp(a->path,b->path)<0;
            });
        }
    }else if(op==ipc::Operation::BrowseArtists||op==ipc::Operation::BrowseAlbums){
        std::vector<const char*> names;
        for(const auto& track:library_snapshot){const char* name=op==ipc::Operation::BrowseArtists?track.artist:track.album;
            if(name[0]&&text_matches(name,payload.query))names.push_back(name);}
        std::sort(names.begin(),names.end(),[](const char* a,const char* b){return std::strcmp(a,b)<0;});
        names.erase(std::unique(names.begin(),names.end(),[](const char* a,const char* b){return !std::strcmp(a,b);}),names.end());
        page.header.total=static_cast<std::uint32_t>(names.size());page.header.offset=payload.page*ipc::browse_page_size;
        if(page.header.offset<page.header.total){const unsigned n=std::min<unsigned>(ipc::browse_page_size,page.header.total-page.header.offset);page.header.count=static_cast<std::uint16_t>(n);
            for(unsigned i=0;i<n;i++){const char* name=names[page.header.offset+i];auto& out=page.items[i];std::snprintf(out.id,sizeof out.id,"%08x",track_hash(name));
                std::snprintf(out.title,sizeof out.title,"%s",name);std::snprintf(out.subtitle,sizeof out.subtitle,"%s",op==ipc::Operation::BrowseArtists?"Artist":"Album");}}
        return;
    }
    page.header.total=static_cast<std::uint32_t>(tracks.size());page.header.offset=payload.page*ipc::browse_page_size;
    if(page.header.offset<page.header.total){const unsigned n=std::min<unsigned>(ipc::browse_page_size,page.header.total-page.header.offset);page.header.count=static_cast<std::uint16_t>(n);
        for(unsigned i=0;i<n;i++){const auto& t=*tracks[page.header.offset+i];auto& out=page.items[i];std::snprintf(out.id,sizeof out.id,"%s",t.id);
            std::snprintf(out.title,sizeof out.title,"%.79s",t.title);std::snprintf(out.subtitle,sizeof out.subtitle,"%.36s%s%.36s",t.artist,t.album[0]?" · ":"",t.album);
            std::snprintf(out.artwork_path,sizeof out.artwork_path,"%.159s",t.artwork);}}
}
// Plays `id` with its folder as the queue. g_mutex must be held.
int queue_folder_tracks(const std::vector<LibraryTrack>& tracks,const char* id){
    if(std::none_of(tracks.begin(),tracks.end(),[&](const LibraryTrack& track){return !std::strcmp(track.id,id);}))return -4;
    std::unordered_map<std::string,unsigned> by_path;by_path.reserve(g_library.size()+tracks.size());
    for(unsigned i=0;i<g_library.size();i++)by_path.emplace(g_library[i].path,i);
    std::vector<unsigned> folder_queue;folder_queue.reserve(tracks.size());
    for(const auto& track:tracks){
        auto found=by_path.find(track.path);unsigned at;
        if(found!=by_path.end())at=found->second;
        else if(g_library.size()<kMaxTracks){at=static_cast<unsigned>(g_library.size());g_library.push_back(track);by_path.emplace(track.path,at);}
        else continue;
        folder_queue.push_back(at);
    }
    g_queue.swap(folder_queue);
    for(unsigned q=0;q<g_queue.size();q++)if(!std::strcmp(g_library[g_queue[q]].id,id)){
        g_queue_position=q;g_current_track=g_queue[q];g_paused=false;g_play_requested=true;++g_track_generation;
        g_status.library_count=static_cast<std::uint32_t>(g_library.size());
        g_status.queue_count=static_cast<std::uint32_t>(g_queue.size());g_status.queue_index=q;
        return 0;
    }
    return -4;
}
struct PrefsData {
    bool valid=false,has_volume=false,has_shuffle=false,has_repeat=false,has_track=false,has_total=false;
    std::uint8_t volume=50,shuffle=0;
    ipc::Repeat repeat=ipc::Repeat::Off;
    char last_track[512]{};
    std::uint64_t total_play_sec=0;
};
PrefsData read_prefs_file(const char* path){
    PrefsData d{};
    FILE* file=std::fopen(path,"r");if(!file)return d;
    char line[600];
    while(std::fgets(line,sizeof line,file)){
        line[std::strcspn(line,"\r\n")]=0;
        if(!std::strncmp(line,"volume=",7)){
            const unsigned long v=std::strtoul(line+7,nullptr,10);
            d.volume=v>100?100:static_cast<std::uint8_t>(v);d.has_volume=d.valid=true;
        }else if(!std::strncmp(line,"shuffle=",8)){
            d.shuffle=std::atoi(line+8)!=0?1:0;d.has_shuffle=d.valid=true;
        }else if(!std::strncmp(line,"repeat=",7)){
            const unsigned long r=std::strtoul(line+7,nullptr,10);
            if(r<=static_cast<unsigned>(ipc::Repeat::One)){d.repeat=static_cast<ipc::Repeat>(r);d.has_repeat=d.valid=true;}
        }else if(!std::strncmp(line,"last_track=",11)){
            std::snprintf(d.last_track,sizeof d.last_track,"%.511s",line+11);d.has_track=d.valid=true;
        }else if(!std::strncmp(line,"total_play_sec=",15)){
            d.total_play_sec=std::strtoull(line+15,nullptr,10);d.has_total=d.valid=true;
        }
    }
    std::fclose(file);
    return d;
}
bool write_prefs_file(const char* path,const char* content,std::size_t len){
    const std::string tmp=std::string(path)+".new";
    FILE* file=std::fopen(tmp.c_str(),"wb");if(!file)return false;
    bool ok=std::fwrite(content,1,len,file)==len && std::fflush(file)==0;
    if(ok)(void)::fsync(fileno(file));
    if(std::fclose(file)!=0)ok=false;
    if(!ok||std::rename(tmp.c_str(),path)!=0){(void)::unlink(tmp.c_str());return false;}
    return true;
}
void load_prefs(){
    char primary_path[384],backup_path[392];
    std::snprintf(primary_path,sizeof primary_path,"%s/prefs.conf",g_runtime_root);
    std::snprintf(backup_path,sizeof backup_path,"%s/prefs.conf.bak",g_runtime_root);
    const PrefsData a=read_prefs_file(primary_path),b=read_prefs_file(backup_path);
    const PrefsData& src=a.valid?a:b;
    if(!src.valid)return;
    if(src.has_volume){g_status.independent_volume=src.volume;g_volume_atomic.store(src.volume,std::memory_order_relaxed);}
    if(src.has_shuffle)g_status.shuffle=src.shuffle;
    if(src.has_repeat)g_status.repeat=src.repeat;
    if(src.has_track)std::snprintf(g_last_track,sizeof g_last_track,"%.511s",src.last_track);
    const std::uint64_t best_sec=(a.has_total&&b.has_total)?std::max(a.total_play_sec,b.total_play_sec):
        (a.has_total?a.total_play_sec:(b.has_total?b.total_play_sec:0ULL));
    if(a.has_total||b.has_total){
        g_total_play_sec.store(best_sec,std::memory_order_relaxed);
        const std::uint64_t mins=best_sec/60ULL;
        const std::uint16_t packed=mins>65535ULL?65535u:static_cast<std::uint16_t>(mins);
        g_status.reserved[0]=static_cast<std::uint8_t>(packed&0xffu);
        g_status.reserved[1]=static_cast<std::uint8_t>((packed>>8)&0xffu);
    }
    if(!a.valid&&b.valid)log_line("Recovered prefs.conf from backup after unclean shutdown");
}
void save_prefs(std::uint8_t volume,std::uint8_t shuffle,ipc::Repeat repeat,const char* last_track){
    if(g_offline)return;
    static pthread_mutex_t prefs_mutex=PTHREAD_MUTEX_INITIALIZER;
    char path[384],bak[392],content[768];
    std::snprintf(path,sizeof path,"%s/prefs.conf",g_runtime_root);
    std::snprintf(bak,sizeof bak,"%s/prefs.conf.bak",g_runtime_root);
    const unsigned long long total_sec=static_cast<unsigned long long>(g_total_play_sec.load(std::memory_order_relaxed));
    const int n=std::snprintf(content,sizeof content,"volume=%u\nshuffle=%u\nrepeat=%u\nlast_track=%s\ntotal_play_sec=%llu\n",
        unsigned(volume),unsigned(shuffle),static_cast<unsigned>(repeat),last_track?last_track:"",total_sec);
    if(n<=0||static_cast<std::size_t>(n)>=sizeof content)return;
    pthread_mutex_lock(&prefs_mutex);
    if(write_prefs_file(path,content,static_cast<std::size_t>(n))){
        static std::uint64_t last_bak_ms=0;
        const std::uint64_t now=mono_ms();
        if(!last_bak_ms||now-last_bak_ms>=30000ULL){
            if(write_prefs_file(bak,content,static_cast<std::size_t>(n)))last_bak_ms=now;
        }
    }
    pthread_mutex_unlock(&prefs_mutex);
}
// One playback/library command, from the TV card (VMT1) or a phone.
ipc::Result apply_command(ipc::Operation op,const ipc::Request& payload){
        ipc::Result result{};
        bool persist_prefs=false;
        std::uint8_t pref_vol=50,pref_shuf=0;
        ipc::Repeat pref_rep=ipc::Repeat::Off;
        char pref_track[512]{};
        pthread_mutex_lock(&g_mutex);
        if (op==ipc::Operation::Play) {
            if (g_status.playback==ipc::Playback::Paused) g_paused=false;
            else if (g_status.playback==ipc::Playback::Stopped||g_status.playback==ipc::Playback::Error) {
                if(!g_queue.empty()){if(g_queue_position>=g_queue.size())g_queue_position=0;g_current_track=g_queue[g_queue_position];g_play_requested=true;++g_track_generation;result.code=0;}
                else result.code=-3;
            }else result.code=0;
            std::snprintf(result.message,sizeof result.message,result.code?"No music tracks are available":"Play accepted");
        } else if (op==ipc::Operation::Pause||op==ipc::Operation::TogglePlayback) {
            g_paused=(op==ipc::Operation::Pause)?true:!g_paused;
            result.code=0; std::snprintf(result.message,sizeof result.message,"Playback state changed");
        } else if(op==ipc::Operation::Next||op==ipc::Operation::Previous){
            if(g_queue.empty())result.code=-3;
            else {unsigned n=static_cast<unsigned>(g_queue.size());
                if(g_status.shuffle){g_random^=g_random<<13;g_random^=g_random>>17;g_random^=g_random<<5;
                    g_queue_position=n>1?(g_queue_position+1+(g_random%(n-1)))%n:0;}
                else if(op==ipc::Operation::Next)g_queue_position=(g_queue_position+1)%n;else g_queue_position=(g_queue_position+n-1)%n;
                g_current_track=g_queue[g_queue_position];
                g_paused=false;g_play_requested=true;++g_track_generation;result.code=0;}
            std::snprintf(result.message,sizeof result.message,result.code?"No music tracks are available":"Track change accepted");
        } else if(op==ipc::Operation::SetVolume){
            const std::uint8_t vol=payload.value>100?100:static_cast<std::uint8_t>(payload.value);
            g_status.independent_volume=vol;g_volume_atomic.store(vol,std::memory_order_relaxed);
            persist_prefs=true;result.code=0;std::snprintf(result.message,sizeof result.message,"Volume updated");
        }
        else if(op==ipc::Operation::SetShuffle){g_status.shuffle=payload.value!=0;persist_prefs=true;result.code=0;std::snprintf(result.message,sizeof result.message,"Shuffle updated");}
        else if(op==ipc::Operation::SetRepeat){if(payload.value>static_cast<unsigned>(ipc::Repeat::One))result.code=-2;else{g_status.repeat=static_cast<ipc::Repeat>(payload.value);persist_prefs=true;result.code=0;}std::snprintf(result.message,sizeof result.message,result.code?"Invalid repeat mode":"Repeat updated");}
        else if(op==ipc::Operation::Seek){g_seek_to_ms=payload.position_ms;g_seek_requested=true;pthread_cond_broadcast(&g_changed);result.code=0;std::snprintf(result.message,sizeof result.message,"Seek queued");}
        else if(op==ipc::Operation::RefreshLibrary){
            result.code=0;
            g_library_refresh_pending=true;
            ++g_smb_listing_generation;
            pthread_cond_broadcast(&g_changed);
            std::snprintf(result.message,sizeof result.message,"Library refresh queued");
        }
        else if(op==ipc::Operation::PlayTrack){
            result.code=-4;
            if(payload.item_index==1){
                result.code=queue_folder_tracks(g_smb_folder_tracks,payload.item_id);
            }else{
                unsigned index=static_cast<unsigned>(g_library.size());
                for(unsigned i=0;i<g_library.size();i++)if(!std::strcmp(g_library[i].id,payload.item_id)){index=i;break;}
                if(index<g_library.size()){
                std::vector<std::string> pl_paths;
                if(!std::strncmp(payload.query,"p:",2)){
                    char pl_file[512]{};
                    for(const auto& playlist:g_playlists)if(!std::strcmp(playlist.id,payload.query+2)){std::snprintf(pl_file,sizeof pl_file,"%s",playlist.path);break;}
                    if(pl_file[0]){
                        pthread_mutex_unlock(&g_mutex);
                        pl_paths=read_playlist_paths(pl_file);
                        pthread_mutex_lock(&g_mutex);
                        index=static_cast<unsigned>(g_library.size());
                        for(unsigned i=0;i<g_library.size();i++)if(!std::strcmp(g_library[i].id,payload.item_id)){index=i;break;}
                    }
                }
                if(index<g_library.size()){
                    g_queue.clear();
                    for(const auto& path:pl_paths){const unsigned at=find_track_in(g_library,path.c_str());if(at<g_library.size())g_queue.push_back(at);}
                    if(g_queue.empty())for(unsigned i=0;i<g_library.size();i++)g_queue.push_back(i);
                    bool found=false;for(unsigned i=0;i<g_queue.size();i++)if(g_queue[i]==index){g_queue_position=i;found=true;break;}
                    if(!found){g_queue.clear();for(unsigned i=0;i<g_library.size();i++)g_queue.push_back(i);g_queue_position=0;}
                    g_status.queue_count=static_cast<std::uint32_t>(g_queue.size());g_status.queue_index=g_queue_position;
                    g_current_track=index;g_paused=false;g_play_requested=true;++g_track_generation;result.code=0;
                }
                }
            }
            std::snprintf(result.message,sizeof result.message,result.code?"Track was not found":"Track queued for playback");}
        else if(op==ipc::Operation::DeleteTrack){
            unsigned index=static_cast<unsigned>(g_library.size());
            for(unsigned i=0;i<g_library.size();i++)if(!std::strcmp(g_library[i].id,payload.item_id)){index=i;break;}
            if(index>=g_library.size()){
                result.code=-4;std::snprintf(result.message,sizeof result.message,"未找到该歌曲");
            }else if(!std::strncmp(g_library[index].path,"smb://",6)||g_library[index].path[0]!='/'||std::strstr(g_library[index].path,"..")){
                result.code=-5;std::snprintf(result.message,sizeof result.message,"网络共享歌曲不支持删除");
            }else{
                char del_path[512]{};std::snprintf(del_path,sizeof del_path,"%s",g_library[index].path);
                const bool was_shown=!std::strcmp(g_status.track_id,payload.item_id);
                const bool was_current=(index==g_current_track)&&(g_status.playback==ipc::Playback::Playing||g_status.playback==ipc::Playback::Paused||g_status.playback==ipc::Playback::Loading);
                if(was_current){g_paused=false;g_play_requested=false;++g_track_generation;pthread_cond_broadcast(&g_changed);}
                pthread_mutex_unlock(&g_mutex);
                struct stat st{};
                const bool is_reg=::lstat(del_path,&st)==0&&S_ISREG(st.st_mode);
                const bool unlinked=is_reg&&::unlink(del_path)==0;
                pthread_mutex_lock(&g_mutex);
                if(!unlinked){
                    result.code=-6;std::snprintf(result.message,sizeof result.message,"删除文件失败");
                }else{
                    // Re-locate by path in case library changed while unlocked.
                    unsigned pos=static_cast<unsigned>(g_library.size());
                    for(unsigned i=0;i<g_library.size();i++)if(!std::strcmp(g_library[i].path,del_path)){pos=i;break;}
                    if(pos<g_library.size()){
                        g_library.erase(g_library.begin()+pos);
                        std::vector<unsigned> next_queue;next_queue.reserve(g_queue.size());
                        unsigned removed_before=0;
                        for(unsigned qi=0;qi<g_queue.size();++qi){
                            const unsigned q=g_queue[qi];
                            if(q==pos){if(qi<g_queue_position)++removed_before;continue;}
                            next_queue.push_back(q>pos?q-1:q);
                        }
                        g_queue.swap(next_queue);
                        if(g_queue.empty()){g_queue_position=0;g_current_track=0;}
                        else{
                            if(g_queue_position>=removed_before)g_queue_position-=removed_before;
                            if(g_queue_position>=g_queue.size())g_queue_position=0;
                            g_current_track=g_queue[g_queue_position];
                        }
                        if(!std::strcmp(g_last_track,del_path)){
                            if(!g_library.empty())std::snprintf(g_last_track,sizeof g_last_track,"%s",g_library[g_current_track].path);
                            else g_last_track[0]=0;
                            persist_prefs=true;
                        }
                        if(was_current){
                            if(!g_queue.empty()){g_play_requested=true;++g_track_generation;}
                            else{g_status.title[0]=0;g_status.artist[0]=0;g_status.album[0]=0;g_status.track_id[0]=0;g_status.artwork_path[0]=0;g_status.duration_ms=0;g_status.position_ms=0;g_status.source=ipc::Source::None;}
                        }else if(was_shown){
                            if(!g_queue.empty()){
                                const auto& t=g_library[g_current_track];
                                std::snprintf(g_status.track_id,sizeof g_status.track_id,"%s",t.id);
                                std::snprintf(g_status.title,sizeof g_status.title,"%s",t.title);
                                std::snprintf(g_status.artist,sizeof g_status.artist,"%s",t.artist);
                                std::snprintf(g_status.album,sizeof g_status.album,"%s",t.album);
                                std::snprintf(g_status.artwork_path,sizeof g_status.artwork_path,"%s",t.artwork);
                                g_status.duration_ms=0;g_status.position_ms=0;
                                g_status.source=std::strstr(t.path,"/mnt/usb")?ipc::Source::Usb:ipc::Source::Internal;
                            }else{
                                g_status.title[0]=0;g_status.artist[0]=0;g_status.album[0]=0;g_status.track_id[0]=0;g_status.artwork_path[0]=0;g_status.duration_ms=0;g_status.position_ms=0;g_status.source=ipc::Source::None;
                            }
                        }
                        g_status.library_count=static_cast<std::uint32_t>(g_library.size());
                        g_status.queue_count=static_cast<std::uint32_t>(g_queue.size());
                        g_status.queue_index=g_queue_position;
                        ++g_status.library_revision;g_status.sampled_at_ms=mono_ms();++g_status.status_revision;
                    }
                    result.code=0;std::snprintf(result.message,sizeof result.message,"已删除歌曲");
                }
            }
        }
        else {
            result.code=-2; std::snprintf(result.message,sizeof result.message,"Unsupported VMT1 operation");
        }
        if(persist_prefs){
            pref_vol=g_status.independent_volume;pref_shuf=g_status.shuffle;pref_rep=g_status.repeat;
            std::snprintf(pref_track,sizeof pref_track,"%s",g_last_track);
        }
        pthread_cond_broadcast(&g_changed);
        pthread_mutex_unlock(&g_mutex);
        if(persist_prefs)save_prefs(pref_vol,pref_shuf,pref_rep,pref_track);
        return result;
}
ipc::ShareSettings share_settings(){
    ipc::ShareSettings out{};
    pthread_mutex_lock(&g_share_mutex);
    out.enabled=g_share.enabled;out.has_password=g_share.password[0]!=0;out.state=g_share_state;
    std::snprintf(out.host,sizeof out.host,"%.63s",g_share.ip[0]?g_share.ip:g_share.host);
    std::snprintf(out.share,sizeof out.share,"%.79s",g_share.share);
    std::snprintf(out.user,sizeof out.user,"%.79s",g_share.user);
    std::snprintf(out.message,sizeof out.message,"%s",g_share_message);
    pthread_mutex_unlock(&g_share_mutex);
    return out;
}
bool write_config(const ShareConfig& c){
    char folder[sizeof g_config_path],temporary[sizeof g_config_path+8];
    std::snprintf(folder,sizeof folder,"%s",g_config_path);
    char* slash=std::strrchr(folder,'/');
    if(slash&&slash!=folder){*slash=0;if(::mkdir(folder,0755)&&errno!=EEXIST)return false;}
    std::snprintf(temporary,sizeof temporary,"%s.new",g_config_path);
    (void)::unlink(temporary);
    const int fd=::open(temporary,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW,0600);if(fd<0)return false;
    char text[1280];
    const int n=std::snprintf(text,sizeof text,"# Saved by Play Pod. You can change these in Settings on the TV.\nsmb=%d\nserver=%s\nserver_ip=%s\nshare=%s\nusername=%s\npassword=%s\nsmb_browse_root=%s\n",
        c.enabled?1:0,c.host,c.ip,c.share,c.user,c.password,c.root);
    const bool ok=n>0&&std::size_t(n)<sizeof text&&write_file_all(fd,text,std::size_t(n))&&::fsync(fd)==0;
    if(::close(fd)!=0||!ok||::rename(temporary,g_config_path)!=0){(void)::unlink(temporary);return false;}
    return true;
}
ipc::ShareSettings save_share(ipc::ShareSettings in){
    auto refuse=[&](const char* message){set_share_state(ipc::ShareState::Failed,message);return share_settings();};
    in.host[sizeof in.host-1]=in.share[sizeof in.share-1]=in.user[sizeof in.user-1]=in.password[sizeof in.password-1]=0;
    for(const char* text:{in.host,in.share,in.user,in.password})
        for(const char* p=text;*p;++p)if(static_cast<unsigned char>(*p)<32||*p==127)return refuse("输入内容包含无效字符。");
    if(in.enabled&&!in.host[0])return refuse("请输入电脑或 NAS 的 IP 地址。");
    if(in.enabled&&!in.share[0])return refuse("请输入共享文件夹名称。");
    if(std::strpbrk(in.share,"/\\"))return refuse("只需填写共享文件夹名，不要包含斜杠。");
    ShareConfig next=share_config();const ShareConfig before=next;
    next.enabled=in.enabled!=0;
    in_addr address{};const bool numeric=::inet_pton(AF_INET,in.host,&address)==1;
    std::snprintf(next.ip,sizeof next.ip,"%s",numeric?in.host:"");
    std::snprintf(next.host,sizeof next.host,"%s",numeric?"":in.host);
    std::snprintf(next.share,sizeof next.share,"%s",in.share);
    std::snprintf(next.user,sizeof next.user,"%s",in.user[0]?in.user:"Guest");
    if(!in.keep_password)std::snprintf(next.password,sizeof next.password,"%s",in.password);
    // A folder limit set by hand belongs to the share it was written for.
    const bool moved=std::strcmp(next.ip,before.ip)||std::strcmp(next.host,before.host)||std::strcmp(next.share,before.share);
    if(moved)next.root[0]=0;
    if(!write_config(next))return refuse("Couldn't save the settings on this PS5.");
    pthread_mutex_lock(&g_share_mutex);
    g_share=next;g_share_state=ipc::ShareState::Connecting;
    std::snprintf(g_share_message,sizeof g_share_message,"Connecting...");
    pthread_mutex_unlock(&g_share_mutex);
    ++g_smb_listing_generation;
    pthread_mutex_lock(&g_mutex);
    g_share_test_pending=true;
    if(moved||next.enabled!=before.enabled){
        g_library_refresh_pending=true; // drops songs queued from the old share
        g_folder_art_queue.clear();g_folder_art_tried.clear();
    }
    pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
    log_line("share settings saved");
    return share_settings();
}
void handle_client(int fd) {
    const auto started=mono_ns();
    ipc::Header header{}; ipc::Request payload{};
    VmtStage stage=VmtStage::ReceiveHeader;std::size_t rx=0,tx=0;int rc=0,error=0;
    auto elapsed=[&](){const auto end=mono_ns();return end>=started?(end-started)/1000ULL:0;};
    auto fail=[&](std::uint16_t op,std::uint32_t id,int result,int err){
        vmt_diag(true,op,id,stage,result,err,rx,tx,elapsed());
    };
    auto in=vmt_read_all(fd,&header,sizeof header);rx+=in.bytes;rc=in.rc;error=in.error;
    if(!in.ok){fail(0,0,rc,error);return;}
    stage=VmtStage::ValidateHeader;
    const char* invalid=nullptr;
    if(header.magic!=ipc::signature)invalid="magic";
    else if(header.protocol!=ipc::version)invalid="version";
    else if(header.kind!=ipc::Kind::Request)invalid="kind";
    else if(header.payload_size>ipc::max_payload)invalid="payload_limit";
    else if(header.payload_size!=(header.operation==static_cast<std::uint16_t>(ipc::Operation::SaveShare)?sizeof(ipc::ShareSettings):sizeof payload))invalid="request_size";
    if(invalid){
        char line[224];std::snprintf(line,sizeof line,"VMT1 server validation=fail field=%s magic=%08x version=%u kind=%u payload=%u id=%u",
            invalid,unsigned(header.magic),unsigned(header.protocol),unsigned(header.kind),unsigned(header.payload_size),unsigned(header.request_id));
        log_line(line);fail(header.operation,header.request_id,-1,0);return;
    }
    ipc::ShareSettings settings{};
    stage=VmtStage::ReceivePayload;
    in=header.payload_size==sizeof settings?vmt_read_all(fd,&settings,sizeof settings):vmt_read_all(fd,&payload,sizeof payload);rx+=in.bytes;rc=in.rc;error=in.error;
    if(!in.ok){fail(header.operation,header.request_id,rc,error);return;}
    const auto op=static_cast<ipc::Operation>(header.operation);
    stage=VmtStage::Dispatch;
    vmt_diag(false,header.operation,header.request_id,stage,0,0,rx,tx,elapsed());
    if (op==ipc::Operation::Status) {
        ipc::Status snapshot{};
        pthread_mutex_lock(&g_mutex); snapshot=g_status; pthread_mutex_unlock(&g_mutex);
        ipc::Header response{};response.kind=ipc::Kind::Response;response.operation=header.operation;
        response.request_id=header.request_id;response.payload_size=sizeof snapshot;
        stage=VmtStage::SendHeader;auto out=vmt_write_all(fd,&response,sizeof response);tx+=out.bytes;rc=out.rc;error=out.error;
        if(out.ok){stage=VmtStage::SendPayload;out=vmt_write_all(fd,&snapshot,sizeof snapshot);tx+=out.bytes;rc=out.rc;error=out.error;}
        vmt_diag(!out.ok,header.operation,header.request_id,stage,rc,error,rx,tx,elapsed());
    } else if(op==ipc::Operation::BrowseTracks||op==ipc::Operation::BrowseArtists||op==ipc::Operation::BrowseAlbums||op==ipc::Operation::BrowsePlaylists||op==ipc::Operation::BrowseFolders){
        ipc::Page page{};make_browse_page(header,payload,page);
        ipc::Header response{};response.kind=ipc::Kind::Response;response.operation=header.operation;
        response.request_id=header.request_id;response.payload_size=sizeof page;
        stage=VmtStage::SendHeader;auto out=vmt_write_all(fd,&response,sizeof response);tx+=out.bytes;rc=out.rc;error=out.error;
        if(out.ok){stage=VmtStage::SendPayload;out=vmt_write_all(fd,&page,sizeof page);tx+=out.bytes;rc=out.rc;error=out.error;}
        vmt_diag(!out.ok,header.operation,header.request_id,stage,rc,error,rx,tx,elapsed());
    } else if(op==ipc::Operation::GetShare||op==ipc::Operation::SaveShare){
        const ipc::ShareSettings reply=op==ipc::Operation::SaveShare?save_share(settings):share_settings();
        ipc::Header response{};response.kind=ipc::Kind::Response;response.operation=header.operation;
        response.request_id=header.request_id;response.payload_size=sizeof reply;
        stage=VmtStage::SendHeader;auto out=vmt_write_all(fd,&response,sizeof response);tx+=out.bytes;rc=out.rc;error=out.error;
        if(out.ok){stage=VmtStage::SendPayload;out=vmt_write_all(fd,&reply,sizeof reply);tx+=out.bytes;rc=out.rc;error=out.error;}
        vmt_diag(!out.ok,header.operation,header.request_id,stage,rc,error,rx,tx,elapsed());
    } else {
        const ipc::Result result=apply_command(op,payload);
        ipc::Header response{};response.kind=ipc::Kind::Response;response.operation=header.operation;
        response.request_id=header.request_id;response.payload_size=sizeof result;
        stage=VmtStage::SendHeader;auto out=vmt_write_all(fd,&response,sizeof response);tx+=out.bytes;rc=out.rc;error=out.error;
        if(out.ok){stage=VmtStage::SendPayload;out=vmt_write_all(fd,&result,sizeof result);tx+=out.bytes;rc=out.rc;error=out.error;}
        vmt_diag(!out.ok,header.operation,header.request_id,stage,rc,error,rx,tx,elapsed());
    }
}
void on_signal(int) { g_signal_stop=1; }
// Every daemon thread gets an explicit stack, matching the overlay's own threads.
// The PS5 default pthread stack is far below glibc's 8 MiB host default, so host
// fixtures cannot reveal a thread-stack overflow.
constexpr std::size_t kThreadStackBytes=2u*1024u*1024u;
int start_thread(pthread_t* thread,void*(*entry)(void*)){
    pthread_attr_t attr;int rc=pthread_attr_init(&attr);if(rc)return rc;
    rc=pthread_attr_setstacksize(&attr,kThreadStackBytes);
    if(!rc)rc=pthread_create(thread,&attr,entry,nullptr);
    pthread_attr_destroy(&attr);return rc;
}
void* vmt_server_main(void*) {
    // Keep VMT1 independent of the PCM relay handshake. A worker may connect to
    // the relay and stall before sending its hello; that must not consume the
    // Music card's short status-request deadline.
    while(!g_stop.load(std::memory_order_acquire)) {
        pollfd event{g_listener,POLLIN,0};
        const int ready=::poll(&event,1,100);
        if(ready<0){if(errno==EINTR)continue;break;}
        if(!ready)continue;
        if(event.revents&(POLLERR|POLLHUP|POLLNVAL))break;
        if(!(event.revents&POLLIN))continue;
        int client=::accept(g_listener,nullptr,nullptr);
        if(client<0){if(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK)continue;
            const int e=errno;vmt_diag(true,0,0,VmtStage::Accept,client,e,0,0,0);continue;}
        timeval timeout{0,200000};
        (void)::setsockopt(client,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
        // Header and payload are separate writes; without NODELAY, Nagle plus
        // delayed ACK added ~100 ms to every request on console.
        {int one=1;(void)::setsockopt(client,IPPROTO_TCP,TCP_NODELAY,&one,sizeof one);}
        handle_client(client);
        ::close(client);
    }
    return nullptr;
}
bool ensure_dir_recursive(const char* dir) {
    if(!dir||!dir[0])return false;
    char path[512];std::snprintf(path,sizeof path,"%s",dir);
    for(char* p=path+1;*p;++p){
        if(*p=='/'){*p=0;if(::mkdir(path,0755)&&errno!=EEXIST)return false;*p='/';}
    }
    return ::mkdir(path,0755)==0||errno==EEXIST;
}
bool ensure_runtime_root() {
    struct stat st{};
    if (::lstat(g_runtime_root,&st)==0) return S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode);
    if (errno!=ENOENT || ::mkdir(g_runtime_root,0700)) return false;
    return ::lstat(g_runtime_root,&st)==0&&S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode);
}
bool ensure_private_dir(const char* path) {
    struct stat st{};
    if(::lstat(path,&st)==0)return S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode)&&
        st.st_uid==::geteuid()&&(st.st_mode&077)==0;
    if(errno!=ENOENT||::mkdir(path,0700))return false;
    return ::lstat(path,&st)==0&&S_ISDIR(st.st_mode)&&!S_ISLNK(st.st_mode)&&
        st.st_uid==::geteuid()&&(st.st_mode&077)==0;
}
bool read_existing_key(char out[vintendo::music::relay::key_size]) {
    int fd=::open(g_relay_key_path,O_RDONLY
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );
    if(fd<0)return false;
    struct stat st{};
    bool ok=::fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size==off_t(vintendo::music::relay::key_size)&&
        st.st_uid==::geteuid()&&(st.st_mode&077)==0;
    std::size_t at=0;
    while(ok&&at<vintendo::music::relay::key_size){
        ssize_t n=::read(fd,out+at,vintendo::music::relay::key_size-at);
        if(n<0&&errno==EINTR)continue;
        if(n<=0){ok=false;break;}at+=std::size_t(n);
    }
    char extra=0;
    if(ok)ok=::read(fd,&extra,1)==0;
    ::close(fd);
    for(std::size_t i=0;ok&&i<vintendo::music::relay::key_size;i++)
        ok=(out[i]>='0'&&out[i]<='9')||(out[i]>='a'&&out[i]<='f');
    return ok;
}
bool write_file_all(int fd,const void* data,std::size_t size) {
    const auto* p=static_cast<const std::uint8_t*>(data);
    while(size){
        const ssize_t n=::write(fd,p,size);
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return false;
        p+=n;size-=std::size_t(n);
    }
    return true;
}
bool provision_key() {
    if(read_existing_key(g_relay_key))return true;
    struct stat existing{};
    if(::lstat(g_relay_key_path,&existing)==0){
        if(!S_ISREG(existing.st_mode)){
            std::fprintf(stderr,"provision_key: existing key is not a regular file mode=%o\n",unsigned(existing.st_mode));
            return false;
        }
        if(::unlink(g_relay_key_path)!=0){
            std::fprintf(stderr,"provision_key: unlink stale key failed errno=%d\n",errno);
            return false;
        }
    }else if(errno!=ENOENT){
        std::fprintf(stderr,"provision_key: lstat failed errno=%d\n",errno);
        return false;
    }
    std::uint8_t raw[32]{};::arc4random_buf(raw,sizeof raw);
    static constexpr char hex[]="0123456789abcdef";
    for(unsigned i=0;i<sizeof raw;i++){g_relay_key[i*2]=hex[raw[i]>>4];g_relay_key[i*2+1]=hex[raw[i]&15];}
    char suffix[9]{};for(unsigned i=0;i<4;i++)std::snprintf(suffix+i*2,3,"%02x",raw[i]);
    char temp[448]{};
    const int n=std::snprintf(temp,sizeof temp,"%s.new.%d.%s",g_relay_key_path,::getpid(),suffix);
    if(n<=0||std::size_t(n)>=sizeof temp){std::memset(raw,0,sizeof raw);std::memset(g_relay_key,0,sizeof g_relay_key);return false;}
    int fd=::open(temp,O_WRONLY|O_CREAT|O_EXCL
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
        ,0600);
    if(fd<0){
        std::fprintf(stderr,"provision_key: open temp failed errno=%d\n",errno);
        std::memset(raw,0,sizeof raw);std::memset(g_relay_key,0,sizeof g_relay_key);return false;
    }
    (void)::fchmod(fd,0600);
    bool ok=write_file_all(fd,g_relay_key,sizeof g_relay_key);
    if(!ok)std::fprintf(stderr,"provision_key: write failed errno=%d\n",errno);
    if(ok)(void)::fsync(fd);
    if(::close(fd)!=0){std::fprintf(stderr,"provision_key: close failed errno=%d\n",errno);ok=false;}
    if(ok&&::rename(temp,g_relay_key_path)!=0){
        std::fprintf(stderr,"provision_key: rename failed errno=%d\n",errno);
        ok=false;
    }
    if(!ok)(void)::unlink(temp);
    if(ok){
        int dir=::open(g_relay_dir,O_RDONLY
#ifdef O_DIRECTORY
            |O_DIRECTORY
#endif
        );
        if(dir>=0){(void)::fsync(dir);::close(dir);}
    }
    std::memset(raw,0,sizeof raw);
    if(!ok)std::memset(g_relay_key,0,sizeof g_relay_key);
    return ok;
}
int open_listener(std::uint16_t port) {
    int fd=::socket(AF_INET,SOCK_STREAM,0);if(fd<0){int e=errno;char line[160];std::snprintf(line,sizeof line,"Vintendo listener socket port=%u rc=%d errno=%d",unsigned(port),fd,e);log_line(line);return -1;}
    int yes=1;(void)::setsockopt(fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);
    sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(port);address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int rc=::bind(fd,reinterpret_cast<sockaddr*>(&address),sizeof address);int e=rc?errno:0;
    if(!rc){rc=::listen(fd,4);if(rc)e=errno;}
    if(rc){char line[160];std::snprintf(line,sizeof line,"Vintendo listener setup port=%u rc=%d errno=%d",unsigned(port),rc,e);log_line(line);::close(fd);return -1;}
    char line[160];std::snprintf(line,sizeof line,"Vintendo listener ready loopback port=%u socket_rc=%d bind_listen_rc=0",unsigned(port),fd);log_line(line);
    return fd;
}
int relay_client_frame(void*,std::uint8_t type,std::uint8_t,const std::uint8_t*,unsigned n) {
    if(type=='S')return n==0;
    if(type=='T')return n==12;
    if(type=='A')return n==4;
    return 0;
}
void relay_drop(int fd,const char* why) {
    pthread_mutex_lock(&g_mutex);
    if(fd>=0&&g_relay_client==fd){::shutdown(g_relay_client,SHUT_RDWR);::close(g_relay_client);g_relay_client=-1;
        g_relay_broken=false;g_relay_parser={};pthread_cond_broadcast(&g_changed);}
    pthread_mutex_unlock(&g_mutex);
    log_line(why);
}
bool accept_relay_client() {
    int fd=::accept(g_relay_listener,nullptr,nullptr);if(fd<0)return false;
    pthread_mutex_lock(&g_mutex);const bool busy=g_relay_client>=0;pthread_mutex_unlock(&g_mutex);
    if(busy){::close(fd);return false;}
    timeval timeout{0,500000};
    (void)::setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
    (void)::setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
#ifdef SO_NOSIGPIPE
    int one=1;(void)::setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&one,sizeof one);
#endif
    std::uint8_t hello[vintendo::music::relay::hello_size]{};
    const char ack[2]={'O','K'};
    if(!read_all(fd,hello,sizeof hello)||!vintendo::music::relay::valid_hello(hello,sizeof hello,g_relay_key)||
       !write_all(fd,ack,sizeof ack)){::close(fd);return false;}
    pthread_mutex_lock(&g_mutex);
    if(g_relay_client>=0){pthread_mutex_unlock(&g_mutex);::close(fd);return false;}
    const bool playing=g_status.playback==ipc::Playback::Playing;
    const std::uint32_t generation=std::uint32_t(mono_ms());
    std::uint8_t le[4];for(unsigned i=0;i<4;i++)le[i]=std::uint8_t(generation>>(i*8));
    const bool primed=relay_frame_on(fd,'C',playing?1:0,le,sizeof le);
    if(primed){g_relay_client=fd;g_relay_broken=false;g_relay_parser={};pthread_cond_broadcast(&g_changed);}
    pthread_mutex_unlock(&g_mutex);
    if(!primed){::close(fd);return false;}
    log_line("authenticated ShellUI audio worker connected");
    return true;
}
bool read_relay_client(int fd) {
    std::uint8_t bytes[4096];
    for(unsigned i=0;i<8;i++){
        const ssize_t n=::recv(fd,bytes,sizeof bytes,MSG_DONTWAIT);
        if(n>0){if(!voice_relay_feed(&g_relay_parser,bytes,std::size_t(n),relay_client_frame,nullptr))return false;continue;}
        if(n==0)return false;
        if(errno==EINTR){--i;continue;}
        if(errno==EAGAIN||errno==EWOULDBLOCK)return true;
        return false;
    }
    return true;
}
#include "phone_remote.inc"
#ifdef VINTENDO_MUSIC_OFFLINE
bool set_test_paths(const char* root,std::uint16_t relay_port,std::uint16_t ipc_port) {
    if(!root||root[0]!='/'||std::strlen(root)>=sizeof g_runtime_root)return false;
    std::snprintf(g_runtime_root,sizeof g_runtime_root,"%s",root);
    int n=std::snprintf(g_relay_dir,sizeof g_relay_dir,"%s/music-relay",root);
    if(n<=0||std::size_t(n)>=sizeof g_relay_dir)return false;
    n=std::snprintf(g_relay_key_path,sizeof g_relay_key_path,"%s/control.key",g_relay_dir);
    if(n<=0||std::size_t(n)>=sizeof g_relay_key_path)return false;
    n=std::snprintf(g_lock_path,sizeof g_lock_path,"%s/musicd.lock",root);
    if(n<=0||std::size_t(n)>=sizeof g_lock_path)return false;
    n=std::snprintf(g_log_path,sizeof g_log_path,"%s/musicd.log",root);
    if(n<=0||std::size_t(n)>=sizeof g_log_path)return false;
    g_relay_port=relay_port;g_ipc_port=ipc_port;return relay_port&&ipc_port&&relay_port!=ipc_port;
}
#endif
}

int main(int argc,char** argv) {
    for (int i=1;i<argc;i++) {
        if (!std::strcmp(argv[i],"--auto-play")) g_auto_play=true;
        else if (!std::strcmp(argv[i],"--library-root")&&i+1<argc) {
            if(std::strlen(argv[++i])>=sizeof g_library_root)return 2;
            std::snprintf(g_library_root,sizeof g_library_root,"%s",argv[i]);
        } else if(argv[i][0]=='/'&&!g_track[0]) {
            if(std::strlen(argv[i])>=sizeof g_track)return 2;
            std::snprintf(g_track,sizeof g_track,"%s",argv[i]);
        } else if (!std::strcmp(argv[i],"--config")&&i+1<argc) {
            if(std::strlen(argv[++i])>=sizeof g_config_path)return 2;
            std::snprintf(g_config_path,sizeof g_config_path,"%s",argv[i]);
#ifdef VINTENDO_MUSIC_OFFLINE
        } else if(!std::strcmp(argv[i],"--offline-dump")&&i+1<argc){g_offline=true;g_offline_path=argv[++i];
        } else if(!std::strcmp(argv[i],"--test-root")&&i+1<argc){
            if(!set_test_paths(argv[++i],g_relay_port,g_ipc_port))return 2;
        } else if(!std::strcmp(argv[i],"--relay-port")&&i+1<argc){const unsigned long value=std::strtoul(argv[++i],nullptr,10);if(!value||value>65535)return 2;g_relay_port=std::uint16_t(value);
        } else if(!std::strcmp(argv[i],"--phone-port")&&i+1<argc){const unsigned long value=std::strtoul(argv[++i],nullptr,10);if(!value||value>65535)return 2;g_phone_port=std::uint16_t(value);
        } else if(!std::strcmp(argv[i],"--ipc-port")&&i+1<argc){const unsigned long value=std::strtoul(argv[++i],nullptr,10);if(!value||value>65535)return 2;g_ipc_port=std::uint16_t(value);
#endif
        } else {std::fprintf(stderr,"unknown argument: %s\n",argv[i]);return 2;}
    }
#ifdef VINTENDO_MUSIC_OFFLINE
    if(g_relay_port==g_ipc_port)return 2;
#endif
    if (g_track[0]&&g_track[0]!='/') { std::fprintf(stderr,"track path must be absolute\n"); return 2; }
    if (!g_offline && !ensure_runtime_root()) { std::fprintf(stderr,"Vintendo runtime root unavailable or unsafe\n"); return 3; }
    if (!g_offline) {
        ::umask(077);
        if(!ensure_private_dir(g_relay_dir)){std::fprintf(stderr,"Vintendo Music relay directory unavailable or unsafe\n");return 3;}
        g_lock=::open(g_lock_path,O_CREAT|O_RDWR
#ifdef O_NOFOLLOW
            |O_NOFOLLOW
#endif
            ,0600);
        if (g_lock<0||::flock(g_lock,LOCK_EX|LOCK_NB)) { std::fprintf(stderr,"Vintendo Music already owns its service lock\n"); return 4; }
        if(!provision_key()){
            std::fprintf(stderr,"Vintendo Music relay key provisioning failed closed\n");
            (void)::flock(g_lock,LOCK_UN);::close(g_lock);g_lock=-1;return 3;}
        struct stat log_st{};
        const bool rotate_log_file = (::stat(g_log_path, &log_st) == 0 && log_st.st_size > 512 * 1024);
        g_log=std::fopen(g_log_path, rotate_log_file ? "w" : "a");
        const char* lib_dir = g_library_root[0] ? g_library_root : "/data/vintendo-music/library";
        if(ensure_dir_recursive(lib_dir))log_line("local music library directory ready");
        else log_line("warning: could not auto-create local music library directory");
    }
    load_radio_compatible_config();
    g_status.playback=ipc::Playback::Stopped; g_status.source=g_share.enabled?ipc::Source::Smb:ipc::Source::None;
    const std::uint8_t default_vol=g_offline?100:50;
    g_status.independent_volume=default_vol; g_volume_atomic.store(default_vol,std::memory_order_relaxed);
    if(!g_offline)load_prefs();
    g_status.sampled_at_ms=mono_ms();
    g_status.queue_count=0;g_status.library_count=0;
    std::signal(SIGINT,on_signal); std::signal(SIGTERM,on_signal); std::signal(SIGPIPE,SIG_IGN);
    g_listener=open_listener(g_ipc_port);
    if(g_listener<0){std::fprintf(stderr,"VMT1 IPC listener failed\n");return 6;}
    g_relay_listener=open_listener(g_relay_port);
    if(g_relay_listener<0){::close(g_listener);g_listener=-1;std::fprintf(stderr,"Vintendo PCM relay listener failed\n");return 7;}
    // Start listeners before any disk or network library work. SMB is enumerated
    // only for the directory the user opens; local/USB indexing is isolated in
    // its own cooperative thread so VMT1 and the PCM relay stay responsive.
    // Start required Music threads before optional network lyrics. The previous
    // order stopped on PS5 after the lyrics thread marker, before player-ready;
    // lyrics must never prevent VMT1/PCM service startup.
    int thread_rc=start_thread(&g_player_thread,player_main);
    if(thread_rc){
        char line[128];std::snprintf(line,sizeof line,"thread_start name=player rc=%d; startup aborted",thread_rc);
        log_line(line);
        g_stop=true;pthread_mutex_lock(&g_mutex);pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
        if(g_lyrics_thread_started)pthread_join(g_lyrics_thread,nullptr);
        ::close(g_relay_listener);::close(g_listener);g_relay_listener=g_listener=-1;
        if(g_log){std::fclose(g_log);g_log=nullptr;}
        if(g_lock>=0){(void)::flock(g_lock,LOCK_UN);::close(g_lock);g_lock=-1;}
        std::fprintf(stderr,"player worker thread creation failed: rc=%d\n",thread_rc);return 5;}
    log_line("thread_start name=player rc=0");
    // SMB is the active source for SMB-configured installations. Avoid walking
    // local/USB trees during startup; the user can explicitly request that scan
    // with RefreshLibrary without delaying the SMB browser or relay.
    pthread_mutex_lock(&g_mutex);g_library_refresh_pending=!g_share.enabled;pthread_mutex_unlock(&g_mutex);
    thread_rc=start_thread(&g_library_thread,library_main);
    if(thread_rc){
        char line[128];std::snprintf(line,sizeof line,"thread_start name=library rc=%d; startup aborted",thread_rc);log_line(line);
        pthread_mutex_lock(&g_mutex);g_stop=true;pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
        pthread_join(g_player_thread,nullptr);if(g_lyrics_thread_started)pthread_join(g_lyrics_thread,nullptr);
        ::close(g_relay_listener);::close(g_listener);g_relay_listener=g_listener=-1;
        if(g_log){std::fclose(g_log);g_log=nullptr;}if(g_lock>=0){(void)::flock(g_lock,LOCK_UN);::close(g_lock);g_lock=-1;}
        std::fprintf(stderr,"library worker thread creation failed: rc=%d\n",thread_rc);return 5;
    }
    g_library_thread_started=true;
    log_line(g_share.enabled
        ?"thread_start name=library rc=0; SMB mode defers local/USB scan until RefreshLibrary"
        :"thread_start name=library rc=0; initial local/USB scan queued");
    thread_rc=start_thread(&g_vmt_thread,vmt_server_main);
    if(thread_rc){
        char line[128];std::snprintf(line,sizeof line,"thread_start name=vmt1 rc=%d; startup aborted",thread_rc);log_line(line);
        pthread_mutex_lock(&g_mutex);g_stop=true;pthread_cond_broadcast(&g_changed);pthread_mutex_unlock(&g_mutex);
        pthread_join(g_player_thread,nullptr);if(g_library_thread_started)pthread_join(g_library_thread,nullptr);
        ::close(g_relay_listener);::close(g_listener);g_relay_listener=g_listener=-1;
        if(g_log){std::fclose(g_log);g_log=nullptr;}if(g_lock>=0){(void)::flock(g_lock,LOCK_UN);::close(g_lock);g_lock=-1;}
        std::fprintf(stderr,"VMT1 worker thread creation failed: rc=%d\n",thread_rc);return 5;
    }
    g_vmt_thread_started=true;
    log_line("thread_start name=vmt1 rc=0");
    char ready[128]{};
    std::snprintf(ready,sizeof ready,"Vintendo Music authenticated PCM server ready loopback relay=%u ipc=%u",
        unsigned(g_relay_port),unsigned(g_ipc_port));log_line(ready);
    thread_rc=start_thread(&g_lyrics_thread,lyrics_main);
    if(thread_rc){
        char line[160];std::snprintf(line,sizeof line,
            "thread_start name=lyrics rc=%d; online lyrics disabled; local LRC remains active",thread_rc);
        log_line(line);
    } else {
        g_lyrics_thread_started=true;
        log_line("thread_start name=lyrics rc=0");
    }
    // Optional, like lyrics: phones on the LAN can control the player.
    if(g_phone_port&&!g_offline){
        thread_rc=start_thread(&g_phone_thread,phone_main);
        g_phone_thread_started=thread_rc==0;
        char line[96];std::snprintf(line,sizeof line,"thread_start name=phone rc=%d",thread_rc);log_line(line);
    }
    while (!g_signal_stop) {
        pthread_mutex_lock(&g_mutex);const int relay_fd=g_relay_client;const bool relay_broken=g_relay_broken;pthread_mutex_unlock(&g_mutex);
        if(relay_fd>=0&&relay_broken){relay_drop(relay_fd,"ShellUI audio worker disconnected");continue;}
        pollfd events[2]={{g_relay_listener,POLLIN,0},{relay_fd,POLLIN,0}};
        const nfds_t count=relay_fd>=0?2:1;
        const int ready=::poll(events,count,100);
        if(ready<0){if(errno==EINTR)continue;break;}
        if(relay_fd>=0&&events[1].revents){
            bool ok=!(events[1].revents&(POLLERR|POLLHUP|POLLNVAL));
            if(ok&&(events[1].revents&POLLIN))ok=read_relay_client(relay_fd);
            if(!ok)relay_drop(relay_fd,"ShellUI audio worker disconnected");
        }
        if(events[0].revents&POLLIN)(void)accept_relay_client();
    }
    pthread_mutex_lock(&g_mutex);g_stop=true;pthread_cond_broadcast(&g_changed);
    const int relay_fd=g_relay_client;g_relay_client=-1;g_relay_broken=false;pthread_mutex_unlock(&g_mutex);
    if(relay_fd>=0){const std::uint8_t zero[4]{};(void)relay_frame_on(relay_fd,'C',0,zero,sizeof zero);::shutdown(relay_fd,SHUT_RDWR);::close(relay_fd);}
    if(g_relay_listener>=0){::shutdown(g_relay_listener,SHUT_RDWR);::close(g_relay_listener);g_relay_listener=-1;}
    if(g_phone_thread_started){pthread_join(g_phone_thread,nullptr);g_phone_thread_started=false;}
    if(g_vmt_thread_started){pthread_join(g_vmt_thread,nullptr);g_vmt_thread_started=false;}
    if(g_listener>=0){::shutdown(g_listener,SHUT_RDWR);::close(g_listener);g_listener=-1;}
    pthread_join(g_player_thread,nullptr);
    if(g_lyrics_thread_started)pthread_join(g_lyrics_thread,nullptr);
    if(g_library_thread_started)pthread_join(g_library_thread,nullptr);
    if(!g_offline)save_prefs(g_status.independent_volume,g_status.shuffle,g_status.repeat,g_last_track);
    log_line("Vintendo Music stopped cleanly");
    if (g_log) std::fclose(g_log);
    if (g_lock>=0) { (void)::flock(g_lock,LOCK_UN); ::close(g_lock); }
    std::memset(g_relay_key,0,sizeof g_relay_key);
    return 0;
}
