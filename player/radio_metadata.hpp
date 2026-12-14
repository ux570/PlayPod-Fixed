// SPDX-License-Identifier: AGPL-3.0-or-later
// Small bounded tag reader for the MP3/FLAC tags already used by Radio-VI.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>

namespace vintendo::music::metadata {
inline void put_utf8(char* out,std::size_t cap,std::size_t& used,std::uint32_t cp){
    if(cp<0x20||cp==0x7f)cp=' ';
    char bytes[4];std::size_t n=1;
    if(cp<0x80)bytes[0]=char(cp);
    else if(cp<0x800){bytes[0]=char(0xc0|(cp>>6));bytes[1]=char(0x80|(cp&63));n=2;}
    else if(cp<0x10000){bytes[0]=char(0xe0|(cp>>12));bytes[1]=char(0x80|((cp>>6)&63));bytes[2]=char(0x80|(cp&63));n=3;}
    else{bytes[0]=char(0xf0|(cp>>18));bytes[1]=char(0x80|((cp>>12)&63));bytes[2]=char(0x80|((cp>>6)&63));bytes[3]=char(0x80|(cp&63));n=4;}
    if(used+n>=cap)return;
    std::memcpy(out+used,bytes,n);used+=n;
}
inline void trim(char* out){std::size_t n=std::strlen(out);while(n&&(out[n-1]==' '||out[n-1]=='\0'))out[--n]=0;std::size_t s=0;while(out[s]==' ')++s;if(s)std::memmove(out,out+s,std::strlen(out+s)+1);}
inline void text(const std::uint8_t* data,std::size_t size,char* out,std::size_t cap){
    if(!cap)return;
    out[0]=0;if(!size)return;const unsigned enc=*data++;--size;std::size_t used=0;
    if(enc==1||enc==2){bool be=enc==2;if(size>=2&&data[0]==0xff&&data[1]==0xfe){be=false;data+=2;size-=2;}else if(size>=2&&data[0]==0xfe&&data[1]==0xff){be=true;data+=2;size-=2;}
        for(std::size_t i=0;i+1<size;i+=2){std::uint32_t cp=be?(std::uint32_t(data[i])<<8|data[i+1]):(std::uint32_t(data[i+1])<<8|data[i]);if(!cp)break;
            if(cp>=0xd800&&cp<=0xdbff&&i+3<size){std::uint32_t lo=be?(std::uint32_t(data[i+2])<<8|data[i+3]):(std::uint32_t(data[i+3])<<8|data[i+2]);if(lo>=0xdc00&&lo<=0xdfff){cp=0x10000+((cp-0xd800)<<10)+(lo-0xdc00);i+=2;}}
            put_utf8(out,cap,used,cp);}}
    else if(enc==3){for(std::size_t i=0;i<size&&data[i]&&used+1<cap;i++)out[used++]=data[i]<0x20?' ':char(data[i]);}
    else{for(std::size_t i=0;i<size&&data[i];i++)put_utf8(out,cap,used,data[i]);}
    out[used]=0;trim(out);
}
inline std::uint32_t syncsafe(const std::uint8_t* p){return (std::uint32_t(p[0]&0x7f)<<21)|(std::uint32_t(p[1]&0x7f)<<14)|(std::uint32_t(p[2]&0x7f)<<7)|(p[3]&0x7f);}
inline std::uint32_t be32(const std::uint8_t* p){return(std::uint32_t(p[0])<<24)|(std::uint32_t(p[1])<<16)|(std::uint32_t(p[2])<<8)|p[3];}
inline std::uint32_t le32(const std::uint8_t* p){return p[0]|(std::uint32_t(p[1])<<8)|(std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);}
inline void id3(FILE* f,char* title,std::size_t title_cap,char* artist,std::size_t artist_cap,char* album,std::size_t album_cap){
    std::uint8_t h[10]{};if(std::fseek(f,0,SEEK_SET)||std::fread(h,1,10,f)!=10||std::memcmp(h,"ID3",3))return;
    if(h[3]<2||h[3]>4)return;
    std::uint32_t size=syncsafe(h+6);if(size>(4u<<20))return;
    auto* bytes=new(std::nothrow) std::uint8_t[size?size:1];if(!bytes)return;if(std::fread(bytes,1,size,f)!=size){delete[] bytes;return;}
    std::size_t at=0;const unsigned version=h[3];
    if((h[5]&0x40)&&version>=3&&size>=4)at=version==4?syncsafe(bytes):4+be32(bytes);
    const std::size_t frame_head=version==2?6:10;
    while(at+frame_head<=size&&bytes[at]){
        const std::uint8_t* frame=bytes+at;std::uint32_t n=version==2?(std::uint32_t(frame[3])<<16|std::uint32_t(frame[4])<<8|frame[5]):version==4?syncsafe(frame+4):be32(frame+4);
        if(n>size-at-frame_head)break;
        const char* ti=version==2?"TT2":"TIT2";const char* ar=version==2?"TP1":"TPE1";const char* al=version==2?"TAL":"TALB";
        const std::size_t idlen=version==2?3:4;char* out=nullptr;std::size_t cap=0;
        if(!std::memcmp(frame,ti,idlen)){out=title;cap=title_cap;}else if(!std::memcmp(frame,ar,idlen)){out=artist;cap=artist_cap;}else if(!std::memcmp(frame,al,idlen)){out=album;cap=album_cap;}
        if(out&&!out[0]&&n)text(frame+frame_head,n,out,cap);
        at+=frame_head+n;
    }
    delete[] bytes;
}
inline void id3v1(FILE* f,char* title,std::size_t tc,char* artist,std::size_t ac,char* album,std::size_t alc){
    std::uint8_t tag[128]{};if(std::fseek(f,-128,SEEK_END)||std::fread(tag,1,sizeof tag,f)!=sizeof tag||std::memcmp(tag,"TAG",3))return;
    auto copy=[&](const std::uint8_t* src,std::size_t n,char* out,std::size_t cap){if(out[0])return;std::size_t used=0;for(std::size_t i=0;i<n&&src[i];i++)put_utf8(out,cap,used,src[i]);out[used]=0;trim(out);};
    copy(tag+3,30,title,tc);copy(tag+33,30,artist,ac);copy(tag+63,30,album,alc);
}
inline void flac(FILE* f,char* title,std::size_t tc,char* artist,std::size_t ac,char* album,std::size_t alc){
    std::uint8_t h[4]{};if(std::fseek(f,0,SEEK_SET)||std::fread(h,1,4,f)!=4||std::memcmp(h,"fLaC",4))return;
    for(unsigned block=0;block<64&&std::fread(h,1,4,f)==4;block++){
        const bool last=(h[0]&0x80)!=0;const unsigned type=h[0]&0x7f;const std::uint32_t n=(std::uint32_t(h[1])<<16)|(std::uint32_t(h[2])<<8)|h[3];
        if(type==4&&n<=(1u<<20)){auto* b=new(std::nothrow) std::uint8_t[n?n:1];if(!b)return;if(std::fread(b,1,n,f)!=n){delete[] b;return;}
            if(n>=8){std::uint64_t at=4ULL+le32(b);if(at+4<=n){const std::uint32_t count=le32(b+at);at+=4;for(std::uint32_t i=0;i<count&&at+4<=n;i++){
                const std::uint32_t len=le32(b+at);at+=4;if(len>n-at)break;const char* item=reinterpret_cast<const char*>(b+at);char* out=nullptr;std::size_t cap=0;std::size_t key=0;
                if(len>6&&!std::memcmp(item,"TITLE=",6)){out=title;cap=tc;key=6;}else if(len>7&&!std::memcmp(item,"ARTIST=",7)){out=artist;cap=ac;key=7;}else if(len>6&&!std::memcmp(item,"ALBUM=",6)){out=album;cap=alc;key=6;}
                if(out&&!out[0]){std::size_t copy=len-key<cap-1?len-key:cap-1;std::memcpy(out,item+key,copy);out[copy]=0;trim(out);}at+=len;}}}
            delete[] b;return;}
        if(last)return;
        if(std::fseek(f,n,SEEK_CUR))return;
    }
}
inline void read(FILE* f,const char* path,char* title,std::size_t tc,char* artist,std::size_t ac,char* album,std::size_t alc){
    if(!f||!path||!std::strncmp(path,"smb://",6))return;
    const char* ext=std::strrchr(path,'.');if(!ext)return;
    if(!std::strcmp(ext,".mp3")||!std::strcmp(ext,".MP3")){id3(f,title,tc,artist,ac,album,alc);id3v1(f,title,tc,artist,ac,album,alc);}
    else if(!std::strcmp(ext,".flac")||!std::strcmp(ext,".FLAC"))flac(f,title,tc,artist,ac,album,alc);
}
} // namespace vintendo::music::metadata
