// SPDX-License-Identifier: AGPL-3.0-or-later
// Host-side ShellUI relay peer. It uses the production hello and frame parser.
#include "vintendo_music_relay.hpp"
extern "C" {
#include "voice_relay.h"
}
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {
struct Seen { unsigned pcm=0; bool playing=false,stopped=false,bad=false; };
bool read_exact(int fd,void* out,std::size_t size){
    auto* p=static_cast<unsigned char*>(out);
    while(size){ssize_t n=::recv(fd,p,size,0);if(n<0&&errno==EINTR)continue;if(n<=0)return false;p+=n;size-=std::size_t(n);}return true;
}
bool write_exact(int fd,const void* data,std::size_t size){
    const auto* p=static_cast<const unsigned char*>(data);
    while(size){
#ifdef MSG_NOSIGNAL
        ssize_t n=::send(fd,p,size,MSG_NOSIGNAL);
#else
        ssize_t n=::send(fd,p,size,0);
#endif
        if(n<0&&errno==EINTR)continue;
        if(n<=0)return false;
        p+=n;size-=std::size_t(n);
    }return true;
}
bool read_key(const char* path,char key[vintendo::music::relay::key_size]){
    int fd=::open(path,O_RDONLY
#ifdef O_NOFOLLOW
        |O_NOFOLLOW
#endif
    );if(fd<0)return false;
    std::size_t at=0;while(at<vintendo::music::relay::key_size){ssize_t n=::read(fd,key+at,vintendo::music::relay::key_size-at);
        if(n<0&&errno==EINTR)continue;
        if(n<=0){::close(fd);return false;}
        at+=std::size_t(n);}
    char extra=0;const bool ok=::read(fd,&extra,1)==0;::close(fd);
    for(std::size_t i=0;ok&&i<vintendo::music::relay::key_size;i++)
        if(!((key[i]>='0'&&key[i]<='9')||(key[i]>='a'&&key[i]<='f')))return false;
    return ok;
}
int connect_to(unsigned port){
    int fd=::socket(AF_INET,SOCK_STREAM,0);if(fd<0)return -1;
    timeval timeout{1,0};(void)::setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
    sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(port);addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(::connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)){::close(fd);return -1;}return fd;
}
bool try_bad_auth(unsigned port,const char* path){
    char key[vintendo::music::relay::key_size]{};if(!read_key(path,key))return false;
    key[0]=key[0]=='0'?'1':'0';
    int fd=connect_to(port);if(fd<0)return false;
    std::uint8_t hello[vintendo::music::relay::hello_size]{};vintendo::music::relay::make_hello(key,hello);
    bool sent=write_exact(fd,hello,sizeof hello);
    pollfd p{fd,POLLIN,0};const int ready=sent?::poll(&p,1,1000):-1;
    char ack[2]{};const ssize_t n=ready>0?::recv(fd,ack,sizeof ack,0):-1;
    ::close(fd);std::memset(key,0,sizeof key);
    return ready>0&&n==0;
}
bool authenticate(unsigned port,const char* path,int& fd){
    char key[vintendo::music::relay::key_size]{};if(!read_key(path,key))return false;
    fd=connect_to(port);if(fd<0){std::memset(key,0,sizeof key);return false;}
    std::uint8_t hello[vintendo::music::relay::hello_size]{};vintendo::music::relay::make_hello(key,hello);
    char ack[2]{};const bool ok=write_exact(fd,hello,sizeof hello)&&read_exact(fd,ack,sizeof ack)&&vintendo::music::relay::valid_ack(ack);
    std::memset(key,0,sizeof key);
    if(!ok){::close(fd);fd=-1;return false;}
    return true;
}
int on_frame(void* context,std::uint8_t type,std::uint8_t flags,const std::uint8_t* data,unsigned size){
    auto& seen=*static_cast<Seen*>(context);
    if(type=='C'){
        if(size!=4)return 0;
        if(flags&1)seen.playing=true;else if(seen.playing)seen.stopped=true;
        return 1;
    }
    if(type=='P'){
        if(size!=256*4){seen.bad=true;return 0;}
        bool nonzero=false;for(unsigned i=0;i<size;i++)nonzero|=data[i]!=0;
        if(!nonzero)seen.bad=true;
        ++seen.pcm;return 1;
    }
    return type=='S'?size==0:(type=='T'?size==12:(type=='A'?size==4:0));
}
bool send_status(int fd){std::uint8_t frame[4]{};voice_relay_header(frame,'S',1,0);return write_exact(fd,frame,sizeof frame);}
bool collect_session(int fd,Seen& seen,unsigned minimum,bool require_stop,unsigned timeout_ms){
    voice_relay_parser parser{};const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeout_ms);
    std::uint8_t bytes[8192];
    while(std::chrono::steady_clock::now()<end){
        if(seen.pcm>=minimum&&(!require_stop||seen.stopped))return !seen.bad;
        pollfd p{fd,POLLIN,0};const int rc=::poll(&p,1,100);if(rc<0){if(errno==EINTR)continue;return false;}
        if(!rc)continue;
        if(p.revents&(POLLERR|POLLHUP|POLLNVAL))return false;
        const ssize_t n=::recv(fd,bytes,sizeof bytes,0);if(n<=0)return false;
        if(!voice_relay_feed(&parser,bytes,std::size_t(n),on_frame,&seen))return false;
    }
    return false;
}
}

int main(int argc,char** argv){
    if(argc!=4){std::fprintf(stderr,"usage: relay-client <port> <key-path> <reconnect-delay-ms>\n");return 2;}
    const unsigned port=unsigned(std::strtoul(argv[1],nullptr,10));
    const unsigned delay=unsigned(std::strtoul(argv[3],nullptr,10));
    if(!port||port>65535||delay>2000)return 2;
    if(!try_bad_auth(port,argv[2])){std::fprintf(stderr,"FAIL: bad authentication was not rejected\n");return 3;}
    std::puts("PASS: invalid key rejected");std::fflush(stdout);
    int first=-1;if(!authenticate(port,argv[2],first)){std::fprintf(stderr,"FAIL: valid authentication rejected\n");return 4;}
    if(!send_status(first)){::close(first);return 5;}
    std::puts("PASS: session 1 authenticated");std::fflush(stdout);
    Seen one{};
    if(!collect_session(first,one,8,false,5000)||!one.playing){::close(first);std::fprintf(stderr,"FAIL: no PCM in first session\n");return 6;}
    ::shutdown(first,SHUT_RDWR);::close(first);
    std::printf("PASS: session 1 PCM frames=%u; disconnected\n",one.pcm);std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    int second=-1;if(!authenticate(port,argv[2],second)){std::fprintf(stderr,"FAIL: reconnect authentication rejected\n");return 7;}
    if(!send_status(second)){::close(second);return 8;}
    std::puts("PASS: session 2 authenticated after reconnect");std::fflush(stdout);
    Seen two{};
    if(!collect_session(second,two,8,true,8000)||!two.playing||two.bad){::close(second);std::fprintf(stderr,"FAIL: no resumed PCM or stop frame\n");return 9;}
    ::shutdown(second,SHUT_RDWR);::close(second);
    std::printf("PASS: session 2 PCM frames=%u; control stop received; all PCM nonzero\n",two.pcm);
    return 0;
}
