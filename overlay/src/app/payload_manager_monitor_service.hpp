/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "payload_monitor_ipc.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <strings.h>
#include <cstdlib>

namespace vintendo::payload_monitor::service {
constexpr std::uint64_t poll_period_ms=2000;
constexpr std::size_t response_capacity=32768;
inline char last_raw[response_capacity+1]{};
inline std::size_t last_raw_size=0;
inline int last_status=0;
inline std::size_t last_body_size=0;
inline bool last_chunked=false;
struct RawHttpDiagnostic {std::uint32_t magic=0x564e4854;std::int32_t status=0;std::uint32_t size=0,body_size=0,chunked=0;char bytes[response_capacity+1]{};};
inline RawHttpDiagnostic raw_diagnostic{};

inline bool send_all(int fd,const char* data,std::size_t size){
    while(size){const ssize_t n=send(fd,data,size,0);if(n<=0)return false;data+=n;size-=static_cast<std::size_t>(n);}return true;
}
inline const char* find_bytes(const char* p,std::size_t n,const char* needle,std::size_t m){
    if(!needle||!m||n<m)return nullptr;for(std::size_t i=0;i<=n-m;i++)if(!std::memcmp(p+i,needle,m))return p+i;return nullptr;
}
inline bool parse_http(const char* response,std::size_t length,const char*& body,std::size_t& body_size,int& code){
    body=nullptr;body_size=0;code=0;
    const char* end=response+length;const char* line_end=find_bytes(response,length,"\r\n",2);
    if(!line_end||std::sscanf(response,"HTTP/%*u.%*u %d",&code)!=1)return false;
    const char* header_end=find_bytes(response,length,"\r\n\r\n",4);if(!header_end)return false;
    bool have_length=false;std::size_t content_length=0;
    bool chunked=false;const char* p=line_end+2;
    while(p<header_end){const char* e=find_bytes(p,(std::size_t)(end-p),"\r\n",2);if(!e||e>header_end)return false;
        const char* colon=static_cast<const char*>(std::memchr(p,':',(std::size_t)(e-p)));
        if(colon){const std::size_t key=(std::size_t)(colon-p);if(key==14&&!strncasecmp(p,"Content-Length",14)){
                const char* value=colon+1;while(value<e&&(*value==' '||*value=='\t'))++value;
                const char* value_end=e;while(value_end>value&&(value_end[-1]==' '||value_end[-1]=='\t'))--value_end;
                char tmp[24]{};const std::size_t n=(std::size_t)(value_end-value);
                if(!n||n>=sizeof tmp)return false;std::memcpy(tmp,value,n);char* tail=nullptr;unsigned long v=std::strtoul(tmp,&tail,10);
                if(!tail||*tail||v>response_capacity)return false;content_length=(std::size_t)v;have_length=true;}
            else if(key==17&&!strncasecmp(p,"Transfer-Encoding",17)&&find_bytes(colon+1,(std::size_t)(e-colon-1),"chunked",7))chunked=true;}
        p=e+2;
    }
    body=header_end+4;const std::size_t available=(std::size_t)(end-body);
    if(chunked)return false; // Raw bounded response remains available for diagnostics.
    if(have_length){if(available<content_length)return false;body_size=content_length;}
    else body_size=available;
    last_body_size=body_size;
    return true;
}
inline int fetch_json(char* response,std::size_t cap,std::size_t& length){
    length=0;int fd=socket(AF_INET,SOCK_STREAM,0);if(fd<0)return errno?errno:-1;
#ifdef SO_NOSIGPIPE
    int no_sigpipe=1;(void)setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&no_sigpipe,sizeof no_sigpipe);
#endif
    timeval timeout{1,0};(void)setsockopt(fd,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof timeout);
    (void)setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof timeout);
    sockaddr_in addr{};addr.sin_family=AF_INET;addr.sin_port=htons(8084);addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(connect(fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)<0){const int e=errno?errno:-1;close(fd);return e;}
    static constexpr char request[]="GET /processes_list HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\nAccept: application/json\r\n\r\n";
    if(!send_all(fd,request,sizeof request-1)){const int e=errno?errno:-2;close(fd);return e;}
    char raw[response_capacity+1]{};std::size_t used=0;
    while(used<response_capacity){const ssize_t n=recv(fd,raw+used,response_capacity-used,0);if(n==0)break;
        if(n<0){const int e=errno?errno:-3;close(fd);return e;}used+=static_cast<std::size_t>(n);}
    close(fd);if(!used||used>=response_capacity)return -4;raw[used]=0;
    std::memcpy(last_raw,raw,used+1);last_raw_size=used;last_status=0;last_body_size=0;last_chunked=false;
    const char* body=nullptr;std::size_t body_size=0;int code=0;
    if(!parse_http(raw,used,body,body_size,code))return -5;
    last_status=code;if(code!=200)return code?code:-6;
    if(body_size>=cap||std::memchr(body,0,body_size))return -7;
    std::memcpy(response,body,body_size);response[body_size]=0;length=body_size;return 0;
}
inline void publish_error(std::int32_t error,std::uint64_t sequence,std::uint64_t now,Snapshot& out){
    out=Snapshot{};out.sequence=sequence;out.sampled_at_ms=now;out.error=error;
    std::snprintf(out.title,sizeof out.title,"Payload Manager");
    std::snprintf(out.status,sizeof out.status,"Payload Manager unavailable");
    std::snprintf(out.detail,sizeof out.detail,"/processes_list error %d",error);
}
// Runs on the external console-side Vintendo service thread, never on a PUI
// callback. The snapshot is atomically replaced in worker_dir for the renderer.
inline bool poll(std::uint64_t now,const char* worker_dir,std::uint64_t& next_poll,std::uint64_t& sequence){
    if(now<next_poll)return false;next_poll=now+poll_period_ms;
    char json[response_capacity+1]{};std::size_t length=0;Snapshot snapshot{};++sequence;
    const int rc=fetch_json(json,sizeof json,length);
    if(rc){publish_error(rc,sequence,now,snapshot);}
    else if(!parse_processes_json(json,length,now,snapshot)){
        publish_error(-8,sequence,now,snapshot);
        raw_diagnostic.status=last_status;raw_diagnostic.size=(std::uint32_t)last_raw_size;
        raw_diagnostic.body_size=(std::uint32_t)last_body_size;raw_diagnostic.chunked=last_chunked?1u:0u;
        if(last_raw_size<=sizeof raw_diagnostic.bytes){std::memcpy(raw_diagnostic.bytes,last_raw,last_raw_size);raw_diagnostic.bytes[last_raw_size]=0;}
        (void)overlay::write_file(worker_dir,"payload-monitor-http.bin",raw_diagnostic);
    }
    snapshot.sequence=sequence;
    return overlay::write_file(worker_dir,"payload-monitor.bin",snapshot);
}
}
