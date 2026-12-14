// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Minimal QR encoder for the phone-remote address: byte mode, version 4,
// error correction M (up to 62 bytes), mask 0. Plus a PNG writer (stored
// deflate, RGBA) with the required four-module quiet zone.
namespace vintendo::qr {
inline constexpr int kSize=33;                    // version 4
inline constexpr std::size_t kMaxText=62;
inline constexpr int kData=32,kEcc=18,kBlocks=2;  // per block, version 4-M

inline std::uint8_t gf_mul(std::uint8_t a,std::uint8_t b){
    unsigned r=0;
    for(int i=7;i>=0;i--){r=(r<<1)^((r>>7)*0x11Du);r^=((b>>i)&1u)*a;}
    return static_cast<std::uint8_t>(r);
}
struct Code {
    bool dark[kSize][kSize]{};      // [y][x]
    bool function[kSize][kSize]{};
    void set(int x,int y,bool on){dark[y][x]=on;function[y][x]=true;}
};
inline bool encode(const std::string& text,Code& q){
    if(text.empty()||text.size()>kMaxText)return false;
    q=Code{};
    // Data codewords: mode 0100, 8-bit length, bytes, terminator, padding.
    std::vector<bool> bits;
    auto put=[&](unsigned value,int count){for(int i=count-1;i>=0;i--)bits.push_back((value>>i)&1u);};
    put(4,4);put(static_cast<unsigned>(text.size()),8);
    for(unsigned char c:text)put(c,8);
    put(0,4);
    while(bits.size()%8)bits.push_back(false);
    std::uint8_t data[kData*kBlocks]{};std::size_t n=bits.size()/8;
    if(n>sizeof data)return false;
    for(std::size_t i=0;i<bits.size();i++)if(bits[i])data[i/8]|=static_cast<std::uint8_t>(0x80u>>(i%8));
    for(bool first=true;n<sizeof data;first=!first)data[n++]=first?0xEC:0x11;
    // Reed-Solomon.
    std::uint8_t divisor[kEcc]{};divisor[kEcc-1]=1;std::uint8_t root=1;
    for(int i=0;i<kEcc;i++){
        for(int j=0;j<kEcc;j++){divisor[j]=gf_mul(divisor[j],root);if(j+1<kEcc)divisor[j]^=divisor[j+1];}
        root=gf_mul(root,2);
    }
    std::uint8_t ecc[kBlocks][kEcc]{};
    for(int b=0;b<kBlocks;b++)for(int i=0;i<kData;i++){
        const std::uint8_t factor=data[b*kData+i]^ecc[b][0];
        std::memmove(ecc[b],ecc[b]+1,kEcc-1);ecc[b][kEcc-1]=0;
        for(int j=0;j<kEcc;j++)ecc[b][j]^=gf_mul(divisor[j],factor);
    }
    std::vector<std::uint8_t> words;
    for(int i=0;i<kData;i++)for(int b=0;b<kBlocks;b++)words.push_back(data[b*kData+i]);
    for(int i=0;i<kEcc;i++)for(int b=0;b<kBlocks;b++)words.push_back(ecc[b][i]);
    // Function patterns.
    for(int i=0;i<kSize;i++){q.set(6,i,i%2==0);q.set(i,6,i%2==0);}
    const int centers[3][2]{{3,3},{kSize-4,3},{3,kSize-4}};
    for(const auto& c:centers)for(int dy=-4;dy<=4;dy++)for(int dx=-4;dx<=4;dx++){
        const int x=c[0]+dx,y=c[1]+dy;if(x<0||y<0||x>=kSize||y>=kSize)continue;
        const int ax=dx<0?-dx:dx,ay=dy<0?-dy:dy,d=ax>ay?ax:ay;q.set(x,y,d!=2&&d!=4);
    }
    for(int dy=-2;dy<=2;dy++)for(int dx=-2;dx<=2;dx++){
        const int ax=dx<0?-dx:dx,ay=dy<0?-dy:dy,d=ax>ay?ax:ay;q.set(26+dx,26+dy,d!=1);
    }
    // Format: level M (00), mask 0.
    unsigned rem=0;for(int i=0;i<10;i++)rem=(rem<<1)^((rem>>9)*0x537u);
    const unsigned format=((0u<<10)|rem)^0x5412u;
    auto bit=[&](int i){return ((format>>i)&1u)!=0;};
    for(int i=0;i<=5;i++)q.set(8,i,bit(i));
    q.set(8,7,bit(6));q.set(8,8,bit(7));q.set(7,8,bit(8));
    for(int i=9;i<15;i++)q.set(14-i,8,bit(i));
    for(int i=0;i<8;i++)q.set(kSize-1-i,8,bit(i));
    for(int i=8;i<15;i++)q.set(8,kSize-15+i,bit(i));
    q.set(8,kSize-8,true);
    // Codewords, zigzag, with mask 0.
    std::size_t at=0;
    for(int right=kSize-1;right>=1;right-=2){
        if(right==6)right=5;
        for(int vertical=0;vertical<kSize;vertical++)for(int j=0;j<2;j++){
            const int x=right-j,y=((right+1)&2)==0?kSize-1-vertical:vertical;
            if(q.function[y][x])continue;
            bool on=at<words.size()*8&&((words[at/8]>>(7-at%8))&1u);
            at++;
            if((x+y)%2==0)on=!on;
            q.dark[y][x]=on;
        }
    }
    return true;
}

inline std::string png(const Code& q,int scale=8,int quiet=4){
    const unsigned side=static_cast<unsigned>((kSize+quiet*2)*scale);
    std::string raw;raw.reserve(std::size_t(side)*(side*4+1));
    for(unsigned y=0;y<side;y++){
        raw.push_back(0);
        for(unsigned x=0;x<side;x++){
            const int mx=int(x)/scale-quiet,my=int(y)/scale-quiet;
            const bool on=mx>=0&&my>=0&&mx<kSize&&my<kSize&&q.dark[my][mx];
            raw.append(3,on?'\0':'\xff');raw.push_back('\xff');
        }
    }
    auto be32=[](std::string& out,std::uint32_t v){for(int i=3;i>=0;i--)out.push_back(static_cast<char>(v>>(i*8)));};
    std::string zlib("\x78\x01",2);
    for(std::size_t i=0;i<raw.size();){
        const std::size_t n=raw.size()-i<65535?raw.size()-i:65535;
        zlib.push_back(i+n==raw.size()?1:0);
        zlib.push_back(static_cast<char>(n));zlib.push_back(static_cast<char>(n>>8));
        zlib.push_back(static_cast<char>(~n));zlib.push_back(static_cast<char>(~n>>8));
        zlib.append(raw,i,n);i+=n;
    }
    std::uint32_t a=1,b=0;for(unsigned char c:raw){a=(a+c)%65521;b=(b+a)%65521;}
    be32(zlib,(b<<16)|a);
    std::string out("\x89PNG\r\n\x1a\n",8);
    auto chunk=[&](const char* kind,const std::string& body){
        be32(out,static_cast<std::uint32_t>(body.size()));
        const std::size_t start=out.size();out.append(kind,4);out+=body;
        std::uint32_t crc=0xffffffffu;
        for(std::size_t i=start;i<out.size();i++){crc^=static_cast<unsigned char>(out[i]);
            for(int k=0;k<8;k++)crc=(crc>>1)^(0xEDB88320u&(0u-(crc&1u)));}
        be32(out,~crc);
    };
    std::string header;be32(header,side);be32(header,side);header.append("\x08\x06\0\0\0",5);
    chunk("IHDR",header);chunk("IDAT",zlib);chunk("IEND","");
    return out;
}
} // namespace vintendo::qr
