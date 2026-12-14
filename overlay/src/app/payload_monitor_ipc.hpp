/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cctype>

namespace vintendo::payload_monitor {
constexpr std::uint32_t signature=0x564e504d; // VNPM
constexpr std::uint16_t protocol=1;
// Keep more than one card page in the service snapshot so the PUI list can
// scroll locally without making network calls from its update thread.
constexpr std::size_t max_rows=32;
constexpr std::uint32_t memory_unavailable=0xffffffffu;

// Fixed-size snapshot shared between the console-side service and ShellUI.
// No pointers, heap ownership, or host Toolbox connection cross this boundary.
struct Snapshot {
    std::uint32_t magic=signature;
    std::uint16_t version=protocol;
    std::uint16_t reserved=0;
    std::uint64_t sequence=0;
    std::uint64_t sampled_at_ms=0;
    std::uint32_t total=0;
    std::uint32_t count=0;
    std::int32_t error=0;
    char title[48]{};
    char status[80]{};
    char detail[96]{};
    char names[max_rows][72]{};
    std::uint32_t pids[max_rows]{};
    // UINT32_MAX means the endpoint does not provide a memory measurement.
    std::uint32_t memory_mib_x10[max_rows]{};
};

inline bool terminated(const char* s,std::size_t n){return std::memchr(s,0,n)!=nullptr;}
inline bool valid(const Snapshot& s){
    if(s.magic!=signature||s.version!=protocol||s.count>max_rows||s.count>s.total)return false;
    if(!terminated(s.title,sizeof s.title)||!terminated(s.status,sizeof s.status)||
       !terminated(s.detail,sizeof s.detail))return false;
    for(std::size_t i=0;i<s.count;i++)
        if(!terminated(s.names[i],sizeof s.names[i])||!s.pids[i])return false;
    return true;
}

// Parse the existing Payload Manager /processes_list response. The parser is
// deliberately bounded and accepts only the JSON fields the Kabuki monitor
// consumes: processes[].{name,pid,memory}. Unknown fields are skipped.
namespace detail {
struct Cursor {const char* p;const char* end;unsigned depth=0;};
inline void ws(Cursor& c){while(c.p<c.end&&(*c.p==' '||*c.p=='\t'||*c.p=='\r'||*c.p=='\n'))++c.p;}
inline bool string(Cursor& c,char* out,std::size_t cap){
    ws(c);if(c.p>=c.end||*c.p!='"')return false;++c.p;std::size_t n=0;
    while(c.p<c.end){unsigned char ch=(unsigned char)*c.p++;
        if(ch=='"'){if(cap)out[n<cap?n:cap-1]=0;return true;}
        if(ch=='\\'){
            if(c.p>=c.end)return false;ch=(unsigned char)*c.p++;
            if(ch=='"'||ch=='\\'||ch=='/'){}
            else if(ch=='b'||ch=='f'||ch=='n'||ch=='r'||ch=='t')ch=' ';
            else if(ch=='u'){
                if(c.end-c.p<4)return false;
                for(unsigned i=0;i<4;i++)if(!std::isxdigit((unsigned char)c.p[i]))return false;
                c.p+=4;ch='?';
            } else return false;
        }
        if(ch<0x20)return false;
        if(cap&&n+1<cap)out[n++]=(char)ch;
    }
    return false;
}
inline bool number(Cursor& c,double& value){
    ws(c);if(c.p>=c.end)return false;const char* start=c.p;
    if(*c.p=='-')++c.p;
    if(c.p>=c.end||*c.p<'0'||*c.p>'9')return false;
    while(c.p<c.end&&*c.p>='0'&&*c.p<='9')++c.p;
    if(c.p<c.end&&*c.p=='.'){++c.p;const char* f=c.p;while(c.p<c.end&&*c.p>='0'&&*c.p<='9')++c.p;if(f==c.p)return false;}
    if(c.p<c.end&&(*c.p=='e'||*c.p=='E')){++c.p;if(c.p<c.end&&(*c.p=='+'||*c.p=='-'))++c.p;
        const char* e=c.p;while(c.p<c.end&&*c.p>='0'&&*c.p<='9')++c.p;if(e==c.p)return false;}
    char tmp[48];std::size_t n=(std::size_t)(c.p-start);if(!n||n>=sizeof tmp)return false;
    std::memcpy(tmp,start,n);tmp[n]=0;char* end=nullptr;value=std::strtod(tmp,&end);return end==tmp+n;
}
inline bool skip(Cursor& c){
    ws(c);if(c.p>=c.end||c.depth>16)return false;
    if(*c.p=='"')return string(c,nullptr,0);
    if(*c.p=='{'||*c.p=='['){char open=*c.p++,close=open=='{'?'}':']';++c.depth;ws(c);
        if(c.p<c.end&&*c.p==close){++c.p;--c.depth;return true;}
        for(;;){if(open=='{'){char key[2];if(!string(c,key,sizeof key))return false;ws(c);if(c.p>=c.end||*c.p++!=':')return false;}
            if(!skip(c))return false;ws(c);if(c.p>=c.end)return false;
            if(*c.p==close){++c.p;--c.depth;return true;}if(*c.p++!=',')return false;}
    }
    const char* p=c.p;while(c.p<c.end&&*c.p!=','&&*c.p!='}'&&*c.p!=']'&&*c.p!=' '&&*c.p!='\r'&&*c.p!='\n'&&*c.p!='\t')++c.p;
    return c.p>p;
}
inline bool stock(const char* n){
    static const char* const names[]={"kernel","intr","idle","usb","cam","geom","audit","pagedaemon","localpagedaemon",
        "rand_harvestq","bufdaemon","syncer","vnlru","mini-syscore.elf","AgcCompositor.elf","orbis_audiod.elf",
        "webrtc_daemon.self","fs_cleaner.elf"};
    if(!std::strncmp(n,"Sce",3))return true;
    for(const char* s:names)if(!std::strcmp(n,s))return true;
    return false;
}
struct Row {char name[72]{};std::uint32_t pid=0,memory_mib_x10=memory_unavailable;};
inline bool process(Cursor& c,Row& row){
    ws(c);if(c.p>=c.end||*c.p++!='{')return false;++c.depth;
    bool have_name=false,have_pid=false,have_memory=false;ws(c);
    while(c.p<c.end&&*c.p!='}'){
        char key[24]{};if(!string(c,key,sizeof key))return false;ws(c);if(c.p>=c.end||*c.p++!=':')return false;ws(c);
        if(!std::strcmp(key,"name")){have_name=string(c,row.name,sizeof row.name);if(!have_name)return false;}
        // The live PS5 process endpoint includes the kernel as PID 0. Parse it
        // normally so the stock-process filter can discard it; retained rows
        // still require nonzero PIDs through Snapshot::valid().
        else if(!std::strcmp(key,"pid")){double v;if(!number(c,v)||v<0||v>4294967295.0)return false;row.pid=(std::uint32_t)v;have_pid=true;}
        else if(!std::strcmp(key,"memory")){double v;if(!number(c,v)||v<0||v>429496729.0)return false;row.memory_mib_x10=(std::uint32_t)(v*10.0+0.5);have_memory=true;}
        else if(!std::strcmp(key,"memory_mib")){double v;if(!number(c,v)||v<0||v>429496729.0)return false;row.memory_mib_x10=(std::uint32_t)(v*10.0+0.5);have_memory=true;}
        else if(!skip(c))return false;
        ws(c);if(c.p<c.end&&*c.p=='}')break;if(c.p>=c.end||*c.p++!=',')return false;ws(c);
    }
    if(c.p>=c.end||*c.p++!='}')return false;--c.depth;
    return have_name&&have_pid&&(have_memory||row.memory_mib_x10==memory_unavailable);
}
inline bool array(Cursor& c,Snapshot& out){
    ws(c);if(c.p>=c.end||*c.p++!='[')return false;ws(c);
    while(c.p<c.end&&*c.p!=']'){
        Row r{};if(!process(c,r))return false;
        if(r.name[0]&&!stock(r.name)){
            ++out.total;
            std::size_t at=out.count;
            if(at<max_rows)++out.count;
            else {at=max_rows;for(std::size_t i=0;i<max_rows;i++)if(out.memory_mib_x10[i]!=memory_unavailable&&r.memory_mib_x10!=memory_unavailable&&out.memory_mib_x10[i]<r.memory_mib_x10){at=i;break;}if(at==max_rows){ws(c);if(c.p<c.end&&*c.p==']')break;if(c.p>=c.end||*c.p++!=',')return false;continue;}}
            if(at<max_rows){
                std::size_t pos=at;while(pos>0&&r.memory_mib_x10!=memory_unavailable&&out.memory_mib_x10[pos-1]!=memory_unavailable&&out.memory_mib_x10[pos-1]<r.memory_mib_x10){
                    out.memory_mib_x10[pos]=out.memory_mib_x10[pos-1];out.pids[pos]=out.pids[pos-1];std::memcpy(out.names[pos],out.names[pos-1],sizeof out.names[pos]);--pos;}
                std::snprintf(out.names[pos],sizeof out.names[pos],"%s",r.name);out.pids[pos]=r.pid;out.memory_mib_x10[pos]=r.memory_mib_x10;
            }
        }
        ws(c);if(c.p<c.end&&*c.p==']')break;if(c.p>=c.end||*c.p++!=',')return false;ws(c);
    }
    if(c.p>=c.end||*c.p++!=']')return false;return true;
}
}
inline bool parse_processes_json(const char* json,std::size_t length,std::uint64_t sampled_at_ms,Snapshot& out){
    if(!json||!length||length>32768)return false;
    Snapshot parsed{};parsed.sampled_at_ms=sampled_at_ms;std::snprintf(parsed.title,sizeof parsed.title,"Payload Manager");
    for(auto& value:parsed.memory_mib_x10)value=memory_unavailable;
    detail::Cursor c{json,json+length};detail::ws(c);if(c.p>=c.end||*c.p++!='{')return false;detail::ws(c);
    bool found=false;const char* array_key="processes";
    while(c.p<c.end&&*c.p!='}'){
        char key[32]{};if(!detail::string(c,key,sizeof key))return false;detail::ws(c);if(c.p>=c.end||*c.p++!=':')return false;
        if(!std::strcmp(key,"processes")||!std::strcmp(key,"procs")){if(found||!detail::array(c,parsed))return false;found=true;array_key=key;}
        else if(!detail::skip(c))return false;
        detail::ws(c);if(c.p<c.end&&*c.p=='}')break;if(c.p>=c.end||*c.p++!=',')return false;detail::ws(c);
    }
    if(c.p>=c.end||*c.p++!='}'||!found)return false;detail::ws(c);if(c.p!=c.end)return false;
    std::snprintf(parsed.status,sizeof parsed.status,"%u running",parsed.total);
    std::snprintf(parsed.detail,sizeof parsed.detail,"%s · up to %u rows",array_key,(unsigned)max_rows);
    out=parsed;return valid(out);
}
}
