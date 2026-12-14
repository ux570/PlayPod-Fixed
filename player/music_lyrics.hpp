// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace vintendo::music::lyrics {
struct Cue { std::uint64_t at_ms=0; std::string text; };
inline constexpr std::size_t max_file_bytes=128u*1024u;

inline bool timestamp(const char*& p,const char* end,std::uint64_t& out) {
    if(p>=end||*p<'0'||*p>'9')return false;
    std::uint64_t minutes=0;
    while(p<end&&*p>='0'&&*p<='9'){minutes=minutes*10+std::uint64_t(*p-'0');++p;}
    if(p>=end||*p++!=':')return false;
    if(end-p<2||p[0]<'0'||p[0]>'9'||p[1]<'0'||p[1]>'9')return false;
    const unsigned seconds=unsigned(p[0]-'0')*10u+unsigned(p[1]-'0');p+=2;
    if(seconds>=60)return false;
    unsigned fraction_ms=0;
    if(p<end&&(*p=='.'||*p==':')){
        ++p;unsigned digits=0,value=0;
        while(p<end&&*p>='0'&&*p<='9'&&digits<3){value=value*10u+unsigned(*p-'0');++p;++digits;}
        if(!digits)return false;
        fraction_ms=digits==1?value*100u:digits==2?value*10u:value;
        while(p<end&&*p>='0'&&*p<='9')++p;
    }
    out=(minutes*60u+seconds)*1000u+fraction_ms;
    return true;
}

inline void parse(const char* bytes,std::size_t size,std::vector<Cue>& cues) {
    cues.clear();if(!bytes||!size||size>max_file_bytes)return;
    const char* cur=bytes;const char* end=bytes+size;
    while(cur<end){
        const char* line_end=static_cast<const char*>(std::memchr(cur,'\n',std::size_t(end-cur)));
        if(!line_end)line_end=end;
        const char* p=cur;while(p<line_end&&(*p==' '||*p=='\t'||*p=='\r'))++p;
        std::vector<std::uint64_t> times;
        while(p<line_end&&*p=='['){
            const char* close=static_cast<const char*>(std::memchr(p,']',std::size_t(line_end-p)));
            if(!close)break;
            const char* t=p+1;std::uint64_t at=0;
            if(timestamp(t,close,at)&&t==close)times.push_back(at);
            else if(times.empty())break; // metadata tags are not lyric timestamps
            p=close+1;
        }
        while(p<line_end&&(*p==' '||*p=='\t'))++p;
        if(!times.empty()){
            const char* text_end=line_end;while(text_end>p&&(text_end[-1]=='\r'||text_end[-1]=='\n'))--text_end;
            std::string text(p,text_end);
            for(const auto at:times)cues.push_back({at,text});
        }
        cur=line_end<end?line_end+1:end;
    }
    std::stable_sort(cues.begin(),cues.end(),[](const Cue& a,const Cue& b){return a.at_ms<b.at_ms;});
}

inline bool sidecar_path(const char* track,char* out,std::size_t capacity) {
    if(!track||!track[0]||!out||!capacity)return false;
    const std::size_t n=std::strlen(track);if(n+5>=capacity)return false;
    std::memcpy(out,track,n+1);
    const char* slash=std::strrchr(out,'/');char* dot=std::strrchr(out,'.');
    if(dot&&(!slash||dot>slash))*dot=0;
    const std::size_t base=std::strlen(out);std::memcpy(out+base,".lrc",5);return true;
}
} // namespace vintendo::music::lyrics
