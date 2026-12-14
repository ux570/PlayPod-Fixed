// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "card_renderer.hpp"
#include "vintendo_music_protocol.hpp"

// Network share settings, with an on-screen keyboard. Covers the whole card
// while it is open, so it is built after (above) everything else.
namespace vintendo::ui {
namespace settings {
using music::ipc::ShareSettings;
using music::ipc::ShareState;
inline constexpr unsigned kRows=6,kFields=4,kCols=10,kFunctions=5;
enum Row : unsigned { RowUse=0,RowHost,RowShare,RowUser,RowPassword,RowSave };
enum class Action { None, Close, Save };
inline constexpr std::uint32_t kLeft=0x1u,kUp=0x2u,kRight=0x4u,kDown=0x8u,kSquare=0x10u,kTriangle=0x20u,kCross=0x80u;
inline constexpr unsigned limits[kFields]{sizeof ShareSettings::host-1,sizeof ShareSettings::share-1,
    sizeof ShareSettings::user-1,sizeof ShareSettings::password-1};
inline constexpr const char* names[kRows]{"Use a network share","PC or NAS address","Shared folder name",
    "User name","Password","Save and connect"};
inline constexpr const char* examples[kFields]{"like 192.x.x.x","like music","Guest","None"};
inline constexpr const char* letters[4]{"1234567890","qwertyuiop","asdfghjkl.","zxcvbnm-_@"};
inline constexpr const char* symbols[4]{"1234567890","!\"#$%&'()*","+,/:;<=>?[","\\]^`{|}~.@"};
inline constexpr const char* functions[kFunctions]{"Shift","Symbols","Space","Delete","Done"};

struct Panel {
    oui::Rect bounds{};
    void* background=nullptr;void* ring=nullptr;void* divider=nullptr;void* layer=nullptr;
    void* title=nullptr;void* help=nullptr;void* hint=nullptr;void* status=nullptr;
    void* row_bg[kRows]{};void* row_ring[kRows]{};void* row_label[kRows]{};void* row_value[kRows]{};
    void* field_bg=nullptr;void* field_text=nullptr;
    void* key_bg[4*kCols+kFunctions]{};void* key_label[4*kCols+kFunctions]{};void* key_highlight=nullptr;
    oui::Rect key_rect[4*kCols+kFunctions]{};
    // State.
    bool open=false,loaded=false,dirty=false,keyboard=false;
    unsigned row=0,key_row=0,key_col=0,length=0;
    bool shift=false,symbol_page=false;
    char typing[128]{};
    bool enabled=false,has_password=false,password_changed=false;
    char field[kFields][128]{};
};

inline unsigned key_index(const Panel& p){return p.key_row<4?p.key_row*kCols+p.key_col:4*kCols+p.key_col/2;}
inline char key_char(const Panel& p,unsigned row,unsigned col){
    const char c=(p.symbol_page?symbols:letters)[row][col];
    return p.shift&&c>='a'&&c<='z'?static_cast<char>(c-32):c;
}

inline bool build(oui::Builder& b,const oui::Rect& bounds,Panel& out,const Palette& p={}){
    out=Panel{};out.bounds=bounds;
    const float W=bounds.w;
    auto at=[&](float x,float y,float w,float h){return oui::Rect{bounds.x+x,bounds.y+y,w,h};};
    out.background=add_shape(b,bounds,"card",{0.030f,0.042f,0.085f,1.0f});
    out.ring=add_shape(b,bounds,"card-ring",p.glow);
    out.divider=b.add_panel(at(24,118,W-48,1),p.line);
    for(unsigned i=0;i<kRows;i++){
        const auto r=at(40,140+i*80.0f,W-80,68);
        out.row_bg[i]=add_shape(b,r,"row",p.surface);out.row_ring[i]=add_shape(b,r,"row-ring",p.accent);
        if(!out.row_bg[i])return false;
    }
    out.field_bg=add_shape(b,at(54,140,W-108,68),"row",p.surface);
    const float gap=8.0f,key_w=(W-108.0f-gap*(kCols-1))/kCols,key_h=76.0f;
    for(unsigned i=0;i<4*kCols+kFunctions;i++){
        const bool function=i>=4*kCols;const unsigned row=function?4:i/kCols,col=function?(i-4*kCols)*2:i%kCols;
        out.key_rect[i]=at(54+col*(key_w+gap),240+row*(key_h+gap),function?key_w*2+gap:key_w,key_h);
        out.key_bg[i]=b.add_panel(out.key_rect[i],p.surface);
        if(!out.key_bg[i])return false;
    }
    out.key_highlight=b.add_panel(out.key_rect[0],p.accent);
    out.layer=b.add_panel(bounds,p.clear);
    if(!out.layer||!out.key_highlight)return false;
    auto label=[&](float x,float y,float w,float h,float size,int weight,const oui::Color& color,int align)->void*{
        void* l=b.add_label(out.layer,{x,y,w,h},"");if(l)b.set_text_style(l,size,weight,color,align);return l;
    };
    out.title=label(40,26,W-80,46,30,1,p.text,0);
    out.help=label(40,74,W-80,30,17,0,p.muted,0);
    for(unsigned i=0;i<kRows;i++){
        const float y=140+i*80.0f;
        out.row_label[i]=label(72,y+18,360,34,20,1,p.text,0);
        out.row_value[i]=label(430,y+18,W-510,34,20,0,p.muted,2);
    }
    out.status=label(40,640,W-80,36,21,1,p.text,1);
    out.field_text=label(80,158,W-160,36,24,1,p.text,0);
    for(unsigned i=0;i<4*kCols+kFunctions;i++){
        const auto& r=out.key_rect[i];
        out.key_label[i]=label(r.x-bounds.x,r.y-bounds.y+(r.h-34)*0.5f,r.w,34,22,1,p.text,1);
        if(!out.key_label[i])return false;
    }
    out.hint=label(34,bounds.h-38,W-68,24,14,0,p.faint,1);
    if(!out.title||!out.status||!out.field_text||!out.hint)return false;
    for(unsigned i=0;i<kRows;i++)b.set_text(out.row_label[i],names[i]);
    return true;
}

inline void render(oui::Builder& b,Panel& s,const ShareSettings& saved,bool answered,const Palette& p={}){
    const bool list=s.open&&!s.keyboard,keys=s.open&&s.keyboard;
    for(void* x:{s.background,s.ring,s.divider,s.layer,s.title,s.help,s.hint})b.set_visible(x,s.open);
    for(unsigned i=0;i<kRows;i++){
        for(void* x:{s.row_bg[i],s.row_label[i],s.row_value[i]})b.set_visible(x,list);
        b.set_visible(s.row_ring[i],list&&i==s.row);
    }
    b.set_visible(s.status,list);b.set_visible(s.field_bg,keys);b.set_visible(s.field_text,keys);b.set_visible(s.key_highlight,keys);
    for(unsigned i=0;i<4*kCols+kFunctions;i++){b.set_visible(s.key_bg[i],keys);b.set_visible(s.key_label[i],keys);}
    if(list){
        b.set_text(s.title,"Settings");
        b.set_text(s.help,"Play music from a shared folder on your PC or NAS.");
        b.set_text(s.hint,"↑ ↓ choose     × change     ○ close");
        for(unsigned i=0;i<kRows;i++){
            const bool field=i>=RowHost&&i<=RowPassword;
            char value[160]{};bool example=false;
            if(i==RowUse)std::snprintf(value,sizeof value,"%s",s.enabled?"On":"Off");
            else if(i==RowPassword){
                const bool any=s.password_changed?s.field[3][0]!=0:s.has_password;
                std::snprintf(value,sizeof value,"%s",any?"••••••••":examples[3]);example=!any;
            }else if(field){
                example=!s.field[i-RowHost][0];
                std::snprintf(value,sizeof value,"%s",example?examples[i-RowHost]:s.field[i-RowHost]);
            }
            b.set_text(s.row_value[i],value);
            b.set_text_style(s.row_value[i],20,example?0:1,example||(field&&!s.enabled)?p.faint:p.text,2);
            b.set_text_style(s.row_label[i],20,1,field&&!s.enabled?p.faint:p.text,0);
            (void)b.set_tint(s.row_bg[i],i==s.row?p.selected:p.surface);
        }
        const bool unsaved=s.dirty;
        b.set_text(s.status,!answered?"Waiting for the player...":unsaved?"Choose Save and connect when you're done.":saved.message);
        b.set_text_style(s.status,21,1,unsaved||!answered?p.muted:
            saved.state==ShareState::Connected?oui::Color{0.35f,0.90f,0.55f,1.0f}:
            saved.state==ShareState::Failed?oui::Color{1.0f,0.55f,0.50f,1.0f}:p.muted,1);
    }
    if(keys){
        b.set_text(s.title,names[s.row]);
        b.set_text(s.help,s.row==RowHost?"The IP address of the PC or NAS, like 192.x.x.x":
            s.row==RowShare?"The name it's shared under":
            s.row==RowUser?"Your sign-in for that PC or NAS. Leave it as Guest if it doesn't need one.":
            "Your password for that PC or NAS. Leave it blank if it doesn't need one.");
        b.set_text(s.hint,"× type     □ delete     Done saves     ○ cancel");
        // The end of long text stays in view.
        char shown[160];const unsigned from=s.length>64?s.length-64:0;
        std::snprintf(shown,sizeof shown,"%s%s|",from?"...":"",s.typing+from);
        b.set_text(s.field_text,shown);
        for(unsigned i=0;i<4*kCols;i++){const char one[2]{key_char(s,i/kCols,i%kCols),0};b.set_text(s.key_label[i],one);}
        for(unsigned i=0;i<kFunctions;i++){
            b.set_text(s.key_label[4*kCols+i],i==1&&s.symbol_page?"Letters":functions[i]);
            b.set_text_style(s.key_label[4*kCols+i],20,1,i==0&&s.shift?p.accent:p.text,1);
        }
        b.set_rect(s.key_highlight,s.key_rect[key_index(s)]);
        const unsigned focused=key_index(s);
        if(focused==4*kCols&&s.shift)b.set_text_style(s.key_label[focused],20,1,p.text,1);
    }
}

// Copies the saved settings in, once, when they arrive.
inline void load(Panel& s,const ShareSettings& saved){
    s.enabled=saved.enabled!=0;s.has_password=saved.has_password!=0;s.password_changed=false;s.dirty=false;s.loaded=true;
    std::snprintf(s.field[0],sizeof s.field[0],"%s",saved.host);
    std::snprintf(s.field[1],sizeof s.field[1],"%s",saved.share);
    std::snprintf(s.field[2],sizeof s.field[2],"%s",saved.user);
    s.field[3][0]=0;
}
inline ShareSettings draft(const Panel& s){
    ShareSettings out{};
    out.enabled=s.enabled?1:0;out.keep_password=s.password_changed?0:1;
    std::snprintf(out.host,sizeof out.host,"%.63s",s.field[0]);
    std::snprintf(out.share,sizeof out.share,"%.79s",s.field[1]);
    std::snprintf(out.user,sizeof out.user,"%.79s",s.field[2]);
    std::snprintf(out.password,sizeof out.password,"%.127s",s.field[3]);
    return out;
}
inline void open(Panel& s){
    s.open=true;s.loaded=s.dirty=s.keyboard=false;s.row=RowUse;
}
inline void close(Panel& s){
    s.open=s.keyboard=false;
    for(char& c:s.field[3])c=0;
    for(char& c:s.typing)c=0;
}
inline void edit(Panel& s){
    const unsigned f=s.row-RowHost;
    std::snprintf(s.typing,sizeof s.typing,"%s",s.field[f]);s.length=static_cast<unsigned>(std::strlen(s.typing));
    s.keyboard=true;s.shift=s.symbol_page=false;s.key_row=f?1:0;s.key_col=0;
}
inline void finish(Panel& s){
    const unsigned f=s.row-RowHost;
    char* text=s.typing;
    if(f!=3){ // stray spaces around an address or name are never meant
        while(*text==' ')++text;
        unsigned n=static_cast<unsigned>(std::strlen(text));while(n&&text[n-1]==' ')text[--n]=0;
    }
    if(f==3||std::strcmp(text,s.field[f])){
        s.dirty=true;s.enabled=true;
        std::snprintf(s.field[f],sizeof s.field[f],"%s",text);
        if(f==3)s.password_changed=true;
    }
    s.keyboard=false;
    for(char& c:s.typing)c=0;
    s.length=0;
    if(s.row<RowSave)++s.row; // on to the next one
}
inline void type(Panel& s,char c){
    if(s.length>=limits[s.row-RowHost])return;
    s.typing[s.length++]=c;s.typing[s.length]=0;
}
inline void erase(Panel& s){if(s.length)s.typing[--s.length]=0;}

// `repeat` marks a held button; `back` is Circle.
inline Action pad(Panel& s,std::uint32_t down,bool repeat,bool back){
    if(!s.keyboard){
        if(back)return repeat?Action::None:Action::Close;
        if(down&kUp){if(s.row)--s.row;}
        else if(down&kDown){if(s.row+1<kRows)++s.row;}
        else if(repeat||!s.loaded)return Action::None;
        else if((down&(kLeft|kRight|kCross))&&s.row==RowUse){s.enabled=!s.enabled;s.dirty=true;}
        else if((down&kCross)&&s.row==RowSave){s.dirty=false;return Action::Save;}
        else if(down&kCross)edit(s);
        return Action::None;
    }
    if(back){if(!repeat){s.keyboard=false;for(char& c:s.typing)c=0;s.length=0;}return Action::None;}
    const unsigned step=s.key_row==4?2:1;
    if(down&kUp){s.key_row=(s.key_row+4)%5;}
    else if(down&kDown){s.key_row=(s.key_row+1)%5;}
    else if(down&kLeft){s.key_col=(s.key_col+kCols-step)%kCols;}
    else if(down&kRight){s.key_col=(s.key_col+step)%kCols;}
    else if(down&kSquare)erase(s);
    else if(repeat)return Action::None;
    else if(down&kTriangle)type(s,' ');
    else if(down&kCross){
        if(s.key_row<4){type(s,key_char(s,s.key_row,s.key_col));s.shift=false;}
        else switch(s.key_col/2){
            case 0:s.shift=!s.shift;break;
            case 1:s.symbol_page=!s.symbol_page;break;
            case 2:type(s,' ');break;
            case 3:erase(s);break;
            default:finish(s);
        }
    }
    return Action::None;
}
} // namespace settings
} // namespace vintendo::ui
