// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "i18n.hpp"
#include "overlay_ui.hpp"
#include "provider_sdk.hpp"
#include <cstdio>
#include <cstring>
#include <initializer_list>

// Vintendo Music card, laid out like the approved mockup:
//  header   breadcrumb + Lyrics button (flips the cover to its lyrics side)
//  player   cover | title, artist · album, status pills, live spectrum, timeline
//           transport pills (shuffle, previous, play/pause, next, repeat)
//           settings list (volume, repeat, shuffle, SMB folders, library views)
//  browser  list rows with thumbnail/icon, letter rail, now-playing strip.
// Rounded shapes and icons are white PNGs (music_assets) tinted with set_tint.
// Draw order matters: every picture/panel is added first, then one transparent
// text layer, so labels are never hidden under a later background.
namespace vintendo::ui {
struct Palette {
    // Obsidian smoked glass aesthetic inspired by native PS5 Media / Apple Music dark UI.
    oui::Color background{0.032f,0.036f,0.048f,0.95f};
    oui::Color surface{0.090f,0.100f,0.126f,0.92f};
    oui::Color raised{0.062f,0.070f,0.090f,0.94f};
    oui::Color disabled_surface{0.056f,0.060f,0.074f,0.88f};
    oui::Color selected{0.165f,0.220f,0.325f,0.96f};
    oui::Color text{0.965f,0.975f,0.992f,1.0f};
    oui::Color muted{0.640f,0.680f,0.755f,1.0f};
    oui::Color faint{0.420f,0.455f,0.525f,1.0f};
    oui::Color accent{0.440f,0.730f,1.0f,1.0f};
    oui::Color glow{0.720f,0.790f,0.900f,0.34f};
    oui::Color line{0.640f,0.700f,0.800f,0.15f};
    oui::Color white{1.0f,1.0f,1.0f,1.0f};
    oui::Color clear{0.0f,0.0f,0.0f,0.0f};
};

inline constexpr const char* music_assets="/user/data/vintendo-native-ui/music/assets/";
inline constexpr unsigned kPlayerControls=14,kTransport=5,kSettings=5,kBrowserRows=7,kFlipFrames=12;
// Player control order (see VintendoMusicClient::snapshot).
enum PlayerSlot : unsigned { SlotLyrics=0,SlotShuffle,SlotPrevious,SlotPlay,SlotNext,SlotRepeat,
    SlotVolume,SlotRepeatRow,SlotShuffleRow,SlotFolders,SlotViews,SlotPhone,SlotSettings,SlotDelete };

struct CardWidgets {
    oui::Rect bounds{};
    void* glow=nullptr;void* background=nullptr;void* ring=nullptr;void* logo=nullptr;void* divider=nullptr;
    void* text_layer=nullptr;void* breadcrumb=nullptr;
    void* lyrics_bg=nullptr;void* lyrics_ring=nullptr;void* lyrics_icon=nullptr;void* lyrics_text=nullptr;
    oui::Rect lyrics_button{};
    // Phone remote: header button and its QR panel.
    void* phone_bg=nullptr;void* phone_ring=nullptr;void* phone_icon=nullptr;void* phone_text=nullptr;oui::Rect phone_button{};
    void* settings_bg=nullptr;void* settings_ring=nullptr;void* settings_icon=nullptr;void* settings_text=nullptr;oui::Rect settings_button{};
    void* delete_bg=nullptr;void* delete_ring=nullptr;void* delete_text=nullptr;oui::Rect delete_button{};
    void* modal_bg=nullptr;void* modal_ring=nullptr;void* modal_qr=nullptr;void* modal_layer=nullptr;
    void* modal_title=nullptr;void* modal_help=nullptr;void* modal_address=nullptr;void* modal_note=nullptr;void* modal_close=nullptr;
    bool phone_open=false;
    // Cover card. Front: ring, frame, artwork (hub-created) or placeholder.
    void* art_ring=nullptr;void* artwork_frame=nullptr;void* artwork=nullptr;void* art_placeholder=nullptr;
    oui::Rect art_bounds{},art_image_bounds{},placeholder_bounds{};
    void* title=nullptr;void* subtitle=nullptr;
    void* status_pill=nullptr;void* status_ring=nullptr;void* status_icon=nullptr;void* status=nullptr;
    void* format_pill=nullptr;void* format_ring=nullptr;void* format_icon=nullptr;void* format_label=nullptr;
    void* spectrum_caption=nullptr;void* visualizer_bars[24]{};oui::Rect visualizer_bounds{};
    void* time_left=nullptr;void* time_right=nullptr;void* progress_track=nullptr;void* progress_fill=nullptr;
    void* progress_knob=nullptr;oui::Rect progress_bounds{};
    // Back of the cover card: lyrics.
    void* lyric_bg=nullptr;void* lyric_title=nullptr;void* lyric_previous=nullptr;void* lyric_label=nullptr;
    void* lyric_label2=nullptr;void* lyric_next=nullptr;void* lyric_footer=nullptr;oui::Rect lyric_bounds{};
    // Transport.
    void* transport_bg[kTransport]{};void* transport_ring[kTransport]{};void* transport_icon[kTransport]{};
    void* separators[2]{};oui::Rect transport_bounds[kTransport]{},transport_icon_bounds[kTransport]{};
    char transport_paths[kTransport][128]{};
    // Settings list.
    void* list_bg=nullptr;void* list_ring=nullptr;
    void* row_bg[kSettings]{};void* row_ring[kSettings]{};void* row_icon[kSettings]{};void* row_label[kSettings]{};
    void* dividers[kSettings-1]{};oui::Rect row_bounds[kSettings]{};
    void* volume_track=nullptr;void* volume_fill=nullptr;void* volume_knob=nullptr;void* volume_value=nullptr;
    oui::Rect volume_bounds{};
    void* repeat_left=nullptr;void* repeat_value=nullptr;void* repeat_right=nullptr;
    void* switch_track=nullptr;void* switch_knob=nullptr;oui::Rect switch_bounds{};
    void* folders_chevron=nullptr;void* views_value=nullptr;void* views_chevron=nullptr;
    // Browser.
    void* browser_bg[kBrowserRows]{};void* browser_ring[kBrowserRows]{};void* browser_thumb[kBrowserRows]{};
    void* browser_title[kBrowserRows]{};void* browser_detail[kBrowserRows]{};
    oui::Rect browser_bounds[kBrowserRows]{};char browser_paths[kBrowserRows][128]{};bool browser_art[kBrowserRows]{};
    oui::Rect letter_bounds{};void* letter_layer=nullptr;void* letter_rail=nullptr;void* letter_title=nullptr;void* letter_selected=nullptr;void* letter_hint=nullptr;
    void* letter_cells[27]{};
    void* now_strip=nullptr;void* now_icon=nullptr;void* now_label=nullptr;void* hint=nullptr;
    // State.
    char lyric_cache[3][128]{};int lyric_state_cache=-1;int letter_index=-1;
    bool lyrics_side=false,flipping=false;unsigned flip_frame=0;
    bool letter_visible=false,browser_view=false,music_card=false,laid_out=false,lang_english=false;
};

inline void asset_path(const char* kind,const char* name,char* out,std::size_t capacity){
    std::snprintf(out,capacity,"%s%s-%s.png",music_assets,kind,name&&name[0]?name:"note");
}
inline void* add_icon(oui::Builder& b,const oui::Rect& r,const char* name,const oui::Color& tint){
    char path[128];asset_path("icon",name,path,sizeof path);
    void* image=b.add_image(r,path);if(image)(void)b.set_tint(image,tint);return image;
}
inline void* add_shape(oui::Builder& b,const oui::Rect& r,const char* name,const oui::Color& tint){
    char path[128];asset_path("shape",name,path,sizeof path);
    void* image=b.add_image(r,path);if(image)(void)b.set_tint(image,tint);return image;
}
inline const char* code_icon(const char* code){
    if(!std::strcmp(code,"FOL"))return "folder";
    if(!std::strcmp(code,"ART"))return "artist";
    if(!std::strcmp(code,"ALB"))return "album";
    if(!std::strcmp(code,"PLS"))return "playlist";
    if(!std::strcmp(code,"RFR"))return "refresh";
    return "track";
}
inline const char* browser_icon(const providers::CardControl& c){
    if(!std::strcmp(c.id,"folder-item"))return "folder";
    if(!std::strcmp(c.id,"folder-up"))return "up";
    if(!std::strcmp(c.id,"now-playing"))return "now";
    return code_icon(c.icon);
}
inline bool is_row(const providers::CardControl& c){return std::strcmp(c.id,"folder-letter")!=0;}
inline bool is_browser(const providers::ProviderCardSnapshot& model){
    return model.control_count>0&&
        (!std::strcmp(model.controls[0].id,"now-playing")||!std::strcmp(model.controls[0].id,"folder-up"));
}
// Controls the cursor can land on (the letter rail is driven by ←/→ instead).
inline unsigned selectable_count(const providers::ProviderCardSnapshot& m){
    unsigned n=0;for(unsigned i=0;i<m.control_count&&i<16;i++)if(is_row(m.controls[i]))n=i+1;return n;
}
inline oui::Rect scaled_x(const oui::Rect& r,float s){
    const float w=r.w*s<1.0f?1.0f:r.w*s;return {r.x+(r.w-w)*0.5f,r.y,w,r.h};
}
inline oui::Rect rel(const CardWidgets& w,const oui::Rect& r){return {r.x-w.bounds.x,r.y-w.bounds.y,r.w,r.h};}

inline bool build_provider_card(oui::Builder& b,const providers::ProviderCardSnapshot& model,
                                const oui::Rect& bounds,CardWidgets& out,const Palette& p={}){
    out=CardWidgets{};
    out.bounds=bounds;
    out.music_card=!std::strcmp(model.provider_id,"vintendo-music");
    const float X=bounds.x,Y=bounds.y,W=bounds.w,H=bounds.h;
    auto at=[&](float x,float y,float w,float h){return oui::Rect{X+x,Y+y,w,h};};

    // Frame: subtle ambient halo, smoked glass body, hairline metallic rim.
    out.glow=add_shape(b,{X-7,Y-7,W+14,H+14},"card-ring",{0.68f,0.76f,0.90f,0.10f});
    out.background=add_shape(b,bounds,"card",p.background);
    out.ring=add_shape(b,bounds,"card-ring",{0.74f,0.80f,0.90f,0.32f});
    if(!out.background)return false;
    out.logo=add_icon(b,at(30,20,24,24),"note",p.accent);
    out.divider=b.add_panel(at(24,64,W-48,1),p.line);
    out.lyrics_button=at(W-160,14,126,42);
    out.lyrics_bg=add_shape(b,out.lyrics_button,"pill-126",p.surface);
    out.lyrics_ring=add_shape(b,out.lyrics_button,"pill-126-ring",p.accent);
    out.lyrics_icon=add_icon(b,{out.lyrics_button.x+18,out.lyrics_button.y+10,22,22},"lyrics",p.muted);
    out.phone_button=at(W-298,14,126,42);
    out.phone_bg=add_shape(b,out.phone_button,"pill-126",p.surface);
    out.phone_ring=add_shape(b,out.phone_button,"pill-126-ring",p.accent);
    out.phone_icon=add_icon(b,{out.phone_button.x+18,out.phone_button.y+10,22,22},"phone",p.muted);
    out.settings_button=at(W-436,14,126,42);
    out.settings_bg=add_shape(b,out.settings_button,"pill-126",p.surface);
    out.settings_ring=add_shape(b,out.settings_button,"pill-126-ring",p.accent);
    out.settings_icon=add_icon(b,{out.settings_button.x+16,out.settings_button.y+10,22,22},"settings",p.muted);
    out.delete_button=at(W-574,14,126,42);
    out.delete_bg=add_shape(b,out.delete_button,"pill-126",{0.19f,0.085f,0.105f,0.88f});
    out.delete_ring=add_shape(b,out.delete_button,"pill-126-ring",{0.96f,0.42f,0.46f,0.92f});

    // Now playing.
    out.art_bounds=at(40,84,268,260);
    out.art_image_bounds={out.art_bounds.x+4,out.art_bounds.y+4,out.art_bounds.w-8,out.art_bounds.h-8};
    out.placeholder_bounds={out.art_bounds.x+74,out.art_bounds.y+70,120,120};
    out.artwork_frame=b.add_panel(out.art_image_bounds,p.surface);
    out.art_placeholder=add_icon(b,out.placeholder_bounds,"note",p.faint);
    out.art_ring=add_shape(b,out.art_bounds,"art-ring",{0.78f,0.84f,0.92f,0.28f});
    out.status_pill=add_shape(b,at(338,176,340,40),"pill-340",p.raised);
    out.status_ring=add_shape(b,at(338,176,340,40),"pill-340-ring",{0.72f,0.78f,0.88f,0.30f});
    out.status_icon=add_icon(b,at(358,186,20,20),"play",p.accent);
    out.format_pill=add_shape(b,at(690,176,196,40),"pill-196",p.raised);
    out.format_ring=add_shape(b,at(690,176,196,40),"pill-196-ring",{0.72f,0.78f,0.88f,0.22f});
    out.format_icon=add_icon(b,at(708,186,20,20),"now",p.muted);
    out.visualizer_bounds=at(338,246,W-378,76);
    {
        const float gap=6.0f,bar_w=(out.visualizer_bounds.w-gap*23.0f)/24.0f;
        for(unsigned i=0;i<24;i++){
            // Refined monochrome ice-white -> platinum-blue -> soft-indigo gradient.
            const float t=static_cast<float>(i)/23.0f;
            const oui::Color color{0.78f-0.36f*t, 0.88f-0.22f*t, 0.99f-0.06f*t, 0.82f-0.14f*t};
            out.visualizer_bars[i]=b.add_panel({out.visualizer_bounds.x+i*(bar_w+gap),
                out.visualizer_bounds.y+out.visualizer_bounds.h-4.0f,bar_w,4.0f},color);
            if(!out.visualizer_bars[i])return false;
        }
    }
    out.progress_bounds=at(408,342,W-544,6);
    out.progress_track=b.add_panel(out.progress_bounds,{0.24f,0.27f,0.34f,0.85f});
    out.progress_fill=b.add_panel({out.progress_bounds.x,out.progress_bounds.y,0,6},p.accent);
    out.progress_knob=add_shape(b,{out.progress_bounds.x-9,out.progress_bounds.y-6,18,18},"disc",p.white);

    // Back of the cover card (lyrics): covers the cover and the track details.
    out.lyric_bounds=at(40,84,W-80,240);
    out.lyric_bg=add_shape(b,out.lyric_bounds,"panel",p.raised);

    // Transport.
    {
        const float widths[kTransport]{110,120,86,120,110},heights[kTransport]{50,54,86,54,50};
        const float gaps[kTransport]{57,48,48,57,0}; // shuffle|sep|prev, prev..play, play..next, next|sep|repeat
        float x=(W-756.0f)*0.5f;const float cy=414.0f;
        // One pill picture per size, so the round ends are never stretched.
        static const char* pills[kTransport]{"pill-110","pill-120","disc","pill-120","pill-110"};
        static const char* pill_rings[kTransport]{"pill-110-ring","pill-120-ring","disc-ring","pill-120-ring","pill-110-ring"};
        static const char* icons[kTransport]{"shuffle","prev","play","next","repeat"};
        for(unsigned i=0;i<kTransport;i++){
            out.transport_bounds[i]=at(x,cy-heights[i]*0.5f,widths[i],heights[i]);
            const bool round=i==2;
            out.transport_bg[i]=add_shape(b,out.transport_bounds[i],round?"disc":pills[i],p.surface);
            out.transport_ring[i]=add_shape(b,out.transport_bounds[i],round?"disc-ring":pill_rings[i],p.accent);
            const float size=round?36.0f:26.0f;
            out.transport_icon_bounds[i]={out.transport_bounds[i].x+(widths[i]-size)*0.5f,Y+cy-size*0.5f,size,size};
            asset_path("icon",icons[i],out.transport_paths[i],sizeof out.transport_paths[i]);
            out.transport_icon[i]=b.add_image(out.transport_icon_bounds[i],out.transport_paths[i]);
            if(!out.transport_bg[i]||!out.transport_icon[i])return false;
            if(i==0||i==3)out.separators[i==0?0:1]=b.add_panel(at(x+widths[i]+28,cy-17,1,34),p.line);
            x+=widths[i]+gaps[i];
        }
    }

    // Settings list.
    out.list_bg=add_shape(b,at(34,474,W-68,326),"panel",{0.055f,0.062f,0.080f,0.94f});
    out.list_ring=add_shape(b,at(34,474,W-68,326),"panel-ring",{0.72f,0.78f,0.88f,0.20f});
    {
        static const char* icons[kSettings]{"volume","repeat","shuffle","folder","library"};
        for(unsigned i=0;i<kSettings;i++){
            const oui::Rect r=at(42,482+i*63.0f,W-84,58);out.row_bounds[i]=r;
            out.row_bg[i]=add_shape(b,r,"row",p.selected);
            out.row_ring[i]=add_shape(b,r,"row-ring",p.accent);
            out.row_icon[i]=add_icon(b,{r.x+28,r.y+15,28,28},icons[i],p.text);
            if(i+1<kSettings)out.dividers[i]=b.add_panel({r.x+24,r.y+60,r.w-48,1},p.line);
            if(!out.row_bg[i])return false;
        }
        const auto& v=out.row_bounds[0];
        out.volume_bounds={v.x+340,v.y+27,v.w-500,5};
        out.volume_track=b.add_panel(out.volume_bounds,{0.20f,0.25f,0.40f,1.0f});
        out.volume_fill=b.add_panel({out.volume_bounds.x,out.volume_bounds.y,0,5},p.accent);
        out.volume_knob=add_shape(b,{out.volume_bounds.x-11,out.volume_bounds.y-9,22,22},"disc",p.white);
        const auto& rp=out.row_bounds[1];
        out.repeat_left=add_icon(b,{rp.x+rp.w-236,rp.y+17,24,24},"chevron-left",p.muted);
        out.repeat_right=add_icon(b,{rp.x+rp.w-60,rp.y+17,24,24},"chevron-right",p.muted);
        const auto& sh=out.row_bounds[2];
        out.switch_bounds={sh.x+sh.w-104,sh.y+15,62,30};
        out.switch_track=add_shape(b,out.switch_bounds,"pill-62",{0.22f,0.27f,0.42f,1.0f});
        out.switch_knob=add_shape(b,{out.switch_bounds.x+4,out.switch_bounds.y+4,22,22},"disc",p.white);
        out.folders_chevron=add_icon(b,{out.row_bounds[3].x+out.row_bounds[3].w-60,out.row_bounds[3].y+17,24,24},"chevron-right",p.muted);
        out.views_chevron=add_icon(b,{out.row_bounds[4].x+out.row_bounds[4].w-60,out.row_bounds[4].y+17,24,24},"chevron-right",p.muted);
    }

    // Browser rows (hidden in the player).
    for(unsigned i=0;i<kBrowserRows;i++){
        const oui::Rect r=at(40,84+i*80.0f,W-80,72);out.browser_bounds[i]=r;
        out.browser_bg[i]=add_shape(b,r,"row",p.surface);
        out.browser_ring[i]=add_shape(b,r,"row-ring",p.accent);
        asset_path("icon","note",out.browser_paths[i],sizeof out.browser_paths[i]);
        out.browser_thumb[i]=b.add_image({r.x+20,r.y+18,36,36},out.browser_paths[i]);
        if(!out.browser_bg[i]||!out.browser_thumb[i])return false;
    }
    const oui::Rect rail=at(W-266,84,232,196);
    out.letter_rail=b.add_panel(rail,p.surface);
    if(!out.letter_rail)return false;
    // Highlight sits between the rail and its letters; panels use card-absolute rects.
    out.letter_bounds=rail;
    out.letter_selected=b.add_panel({rail.x+12,rail.y+38,26,26},p.selected);
    out.letter_layer=b.add_panel(rail,p.clear);
    if(!out.letter_layer)return false;
    out.letter_title=b.add_label(out.letter_layer,{14,10,204,20},"按字母跳转");
    out.letter_hint=b.add_label(out.letter_layer,{14,168,204,20},"← → 跳转");
    if(!out.letter_title||!out.letter_selected||!out.letter_hint)return false;
    b.set_text_style(out.letter_title,12,3,p.accent);
    b.set_text_style(out.letter_hint,12,0,p.muted);
    static char alpha[26][2]{};
    const char* letters[27]{};letters[0]="#";
    for(unsigned i=0;i<26;i++){alpha[i][0]=static_cast<char>('A'+i);alpha[i][1]=0;letters[i+1]=alpha[i];}
    for(unsigned i=0;i<27;i++){
        const unsigned col=i%7,row=i/7;
        out.letter_cells[i]=b.add_label(out.letter_layer,{12.0f+col*30.0f,38.0f+row*31.0f,26,26},letters[i]);
        if(!out.letter_cells[i])return false;
        b.set_text_style(out.letter_cells[i],15,1,p.muted,1);
    }
    out.now_strip=b.add_panel(at(34,H-128,W-68,60),p.raised);
    if(!out.now_strip)return false;
    out.now_icon=add_icon(b,at(52,H-114,32,32),"now",p.accent);
    out.now_label=b.add_label(out.now_strip,{66,14,W-68-86,32},"");
    if(!out.now_label)return false;
    b.set_text_style(out.now_label,18,1,p.text);

    // Text layer: every remaining label, above all pictures.
    out.text_layer=b.add_panel(bounds,p.clear);
    if(!out.text_layer)return false;
    auto label=[&](const oui::Rect& r,float size,int weight,const oui::Color& color,int align)->void*{
        void* l=b.add_label(out.text_layer,rel(out,r),"");
        if(l)b.set_text_style(l,size,weight,color,align);return l;
    };
    out.breadcrumb=label(at(66,20,W-650,26),15,1,{0.70f,0.78f,0.90f,1.0f},0);
    out.lyrics_text=label({out.lyrics_button.x+46,out.lyrics_button.y+7,74,28},15,1,p.text,0);
    out.phone_text=label({out.phone_button.x+46,out.phone_button.y+7,74,28},15,1,p.text,0);
    out.settings_text=label({out.settings_button.x+44,out.settings_button.y+7,78,28},15,1,p.text,0);
    out.delete_text=label({out.delete_button.x+6,out.delete_button.y+7,114,28},15,1,{1.0f,0.72f,0.72f,1.0f},1);
    out.title=label(at(338,82,W-378,52),36,1,p.text,0);
    out.subtitle=label(at(340,134,W-380,30),19,0,p.muted,0);
    out.status=label(at(388,182,280,28),15,1,p.text,0);
    out.format_label=label(at(736,182,144,28),15,1,p.text,0);
    out.spectrum_caption=label(at(338,224,W-378,20),12,3,p.accent,2);
    out.time_left=label(at(338,332,60,24),14,1,p.muted,0);
    out.time_right=label(at(W-128,332,88,24),14,1,p.muted,2);
    out.lyric_title=label({out.lyric_bounds.x+24,out.lyric_bounds.y+16,out.lyric_bounds.w-48,20},12,3,p.accent,1);
    const float lx=out.lyric_bounds.x+24,lw=out.lyric_bounds.w-48,ly=out.lyric_bounds.y;
    out.lyric_previous=label({lx,ly+50,lw,34},18,0,p.faint,1);
    out.lyric_label=label({lx,ly+96,lw,60},30,1,p.text,1);
    out.lyric_label2=label({lx,ly+138,lw,46},30,1,p.text,1);
    out.lyric_next=label({lx,ly+178,lw,34},18,0,p.muted,1);
    out.lyric_footer=label({lx,ly+212,lw,22},13,0,p.faint,1);
    for(unsigned i=0;i<kSettings;i++){
        const auto& r=out.row_bounds[i];
        out.row_label[i]=label({r.x+76,r.y+13,300,32},19,0,p.text,0);
    }
    const auto& v=out.row_bounds[0];
    out.volume_value=label({v.x+v.w-140,v.y+13,110,32},19,1,p.text,2);
    const auto& rp=out.row_bounds[1];
    out.repeat_value=label({rp.x+rp.w-210,rp.y+13,148,32},19,0,p.text,1);
    const auto& vw=out.row_bounds[4];
    out.views_value=label({vw.x+vw.w-300,vw.y+13,230,32},19,0,p.muted,2);
    for(unsigned i=0;i<kBrowserRows;i++){
        const auto& r=out.browser_bounds[i];
        out.browser_title[i]=label({r.x+88,r.y+8,r.w-120,30},20,1,p.text,0);
        out.browser_detail[i]=label({r.x+88,r.y+40,r.w-120,24},14,0,p.muted,0);
    }
    out.hint=label(at(34,H-38,W-68,24),14,0,p.faint,1);
    if(!out.breadcrumb||!out.title||!out.subtitle||!out.status||!out.lyric_label||!out.hint)return false;
    (void)b.set_text_valign(out.lyric_label,1);
    b.set_text(out.lyrics_text,i18n::tr("歌词","Lyrics"));
    b.set_text(out.phone_text,i18n::tr("手机","Phone"));
    b.set_text(out.settings_text,i18n::tr("设置","Settings"));
    b.set_text(out.delete_text,i18n::tr("删除","Delete"));
    b.set_text(out.spectrum_caption,i18n::tr("实时音频频谱","LIVE SPECTRUM"));
    b.set_text(out.lyric_title,i18n::tr("同步歌词","SYNCED LYRICS"));
    b.set_text(out.format_label,i18n::tr("48 kHz  ·  立体声","48 kHz  ·  Stereo"));
    static const char* row_names_zh[kSettings]{"音乐音量","循环模式","随机播放","浏览 SMB 共享文件夹","本地与 U 盘曲库"};
    static const char* row_names_en[kSettings]{"Music Volume","Repeat Mode","Shuffle","Browse SMB Shares","Local & USB Library"};
    for(unsigned i=0;i<kSettings;i++)b.set_text(out.row_label[i],(i18n::is_english()?row_names_en:row_names_zh)[i]);
    // QR panel, above everything else.
    const oui::Rect modal=at((W-560)*0.5f,110,560,570);
    out.modal_bg=add_shape(b,modal,"modal",{0.042f,0.048f,0.064f,0.98f});
    out.modal_ring=add_shape(b,modal,"modal-ring",{0.74f,0.80f,0.90f,0.34f});
    out.modal_qr=add_icon(b,{modal.x+116,modal.y+104,328,328},"phone",p.white);
    out.modal_layer=b.add_panel(modal,p.clear);
    if(!out.modal_bg||!out.modal_qr||!out.modal_layer)return false;
    auto modal_label=[&](float y,float h,float size,int weight,const oui::Color& color)->void*{
        void* l=b.add_label(out.modal_layer,{24,y,512,h},"");if(l)b.set_text_style(l,size,weight,color,1);return l;
    };
    out.modal_title=modal_label(22,42,28,1,p.text);
    out.modal_help=modal_label(64,28,17,0,p.muted);
    out.modal_address=modal_label(446,32,20,1,p.text);
    out.modal_note=modal_label(482,26,15,0,p.muted);
    out.modal_close=modal_label(528,26,14,0,p.faint);
    if(!out.modal_title||!out.modal_help)return false;
    b.set_text(out.modal_note,i18n::tr("手机必须与这台 PS5 连接在同一个局域网。","Phone and PS5 must be on the same local network."));
    b.set_text(out.modal_close,i18n::tr("○ 关闭","○ Close"));
    out.laid_out=false; // the first sync applies the view
    return true;
}

inline void format_time(std::uint64_t ms,char* out,std::size_t capacity){
    const auto seconds=ms/1000;
    std::snprintf(out,capacity,"%llu:%02llu",static_cast<unsigned long long>(seconds/60),
        static_cast<unsigned long long>(seconds%60));
}
inline double slider_fraction(const providers::CardControl& c){
    if(!(c.maximum>c.minimum))return 0.0;
    const double f=(c.value-c.minimum)/(c.maximum-c.minimum);
    return f<0.0?0.0:f>1.0?1.0:f;
}
// One spectrum bar, level 0..1 (the hub animates the levels).
inline void set_spectrum_bar(oui::Builder& b,const CardWidgets& w,unsigned i,float level){
    if(i>=24||!w.visualizer_bars[i])return;
    const auto& r=w.visualizer_bounds;const float gap=6.0f,bar_w=(r.w-gap*23.0f)/24.0f;
    const float h=4.0f+(r.h-4.0f)*(level<0?0:level>1?1:level);
    (void)b.set_rect(w.visualizer_bars[i],{r.x+i*(bar_w+gap),r.y+r.h-h,bar_w,h});
}

// The phone QR panel. `address` and `picture` come from the music service;
// empty means it has not published them (no network, or not running).
inline void show_phone_panel(oui::Builder& b,CardWidgets& w,bool open,const char* address="",const char* picture=""){
    w.phone_open=open;
    const bool ready=open&&address[0]&&picture[0];
    for(void* x:{w.modal_bg,w.modal_ring,w.modal_layer,w.modal_title,w.modal_help,w.modal_close})b.set_visible(x,open);
    for(void* x:{w.modal_address,w.modal_note})b.set_visible(x,ready);
    const bool shown=ready&&b.set_image(w.modal_qr,picture);
    b.set_visible(w.modal_qr,shown);
    if(!open)return;
    b.set_text(w.modal_title,ready?i18n::tr("手机远程控制","Phone Remote"):i18n::tr("手机控制未就绪","Phone Remote Not Ready"));
    b.set_text(w.modal_help,ready?i18n::tr("用手机相机扫码即可直接遥控","Scan with your phone camera to control playback"):i18n::tr("请检查 PS5 是否已连接到局域网","Check that your PS5 is connected to the local network"));
    b.set_text(w.modal_note,i18n::tr("手机必须与这台 PS5 连接在同一个局域网。","Phone and PS5 must be on the same local network."));
    b.set_text(w.modal_close,i18n::tr("○ 关闭","○ Close"));
    b.set_text(w.modal_address,address);
}

// Widgets that belong to the player only / browser only.
template<class F> void for_player_widgets(CardWidgets& w,F f){
    for(void* x:{w.lyrics_bg,w.lyrics_icon,w.lyrics_text,w.phone_bg,w.phone_icon,w.phone_text,w.settings_bg,w.settings_icon,w.settings_text,
                 w.delete_bg,w.delete_text,w.status_pill,w.status_ring,w.status_icon,w.status,
                 w.format_pill,w.format_ring,w.format_icon,w.format_label,w.spectrum_caption,w.title,w.subtitle,
                 w.list_bg,w.list_ring,w.volume_track,w.volume_fill,w.volume_knob,w.volume_value,w.repeat_left,
                 w.repeat_value,w.repeat_right,w.switch_track,w.switch_knob,w.folders_chevron,w.views_value,
                 w.views_chevron,w.separators[0],w.separators[1]})f(x);
    for(void* x:w.visualizer_bars)f(x);
    for(unsigned i=0;i<kTransport;i++){f(w.transport_bg[i]);f(w.transport_icon[i]);}
    for(unsigned i=0;i<kSettings;i++){f(w.row_icon[i]);f(w.row_label[i]);}
    for(void* x:w.dividers)f(x);
}
template<class F> void for_browser_widgets(CardWidgets& w,F f){
    for(void* x:{w.now_strip,w.now_icon,w.now_label})f(x);
}

// Cover card faces at full size (no flip running).
inline void show_cover_faces(oui::Builder& b,CardWidgets& w,bool player,bool has_art){
    const bool back=player&&w.lyrics_side,front=player&&!w.lyrics_side;
    b.set_rect(w.art_ring,w.art_bounds);b.set_visible(w.art_ring,front);
    b.set_rect(w.artwork_frame,w.art_image_bounds);b.set_visible(w.artwork_frame,front);
    if(w.artwork){b.set_rect(w.artwork,w.art_image_bounds);b.set_visible(w.artwork,front&&has_art);}
    if(w.art_placeholder){b.set_rect(w.art_placeholder,w.placeholder_bounds);b.set_visible(w.art_placeholder,front&&!has_art);}
    b.set_rect(w.lyric_bg,w.lyric_bounds);b.set_visible(w.lyric_bg,back);
    for(void* l:{w.lyric_title,w.lyric_previous,w.lyric_label,w.lyric_label2,w.lyric_next,w.lyric_footer})b.set_visible(l,back);
    // Track details sit under the lyrics side; hide their text there.
    for(void* l:{w.title,w.subtitle,w.status,w.format_label,w.spectrum_caption})b.set_visible(l,front);
}
inline void flip_cover(CardWidgets& w){
    if(w.flipping||w.browser_view)return;
    w.lyrics_side=!w.lyrics_side;w.flipping=true;w.flip_frame=0;
}
// One animation step per frame; returns true while turning. First half: the
// side being left narrows to an edge. Second half: the new side opens.
inline bool step_cover_flip(oui::Builder& b,CardWidgets& w,bool has_art){
    if(!w.flipping)return false;
    const float t=static_cast<float>(++w.flip_frame)/static_cast<float>(kFlipFrames);
    if(t>=1.0f){w.flipping=false;show_cover_faces(b,w,!w.browser_view,has_art);return false;}
    const bool first_half=t<0.5f;
    const float s=first_half?1.0f-2.0f*t:2.0f*t-1.0f;
    const bool back=first_half?!w.lyrics_side:w.lyrics_side;
    for(void* l:{w.lyric_title,w.lyric_previous,w.lyric_label,w.lyric_label2,w.lyric_next,w.lyric_footer,
                 w.title,w.subtitle,w.status,w.format_label,w.spectrum_caption})b.set_visible(l,false);
    b.set_visible(w.lyric_bg,back);
    b.set_visible(w.art_ring,!back);b.set_visible(w.artwork_frame,!back);
    if(w.artwork)b.set_visible(w.artwork,!back&&has_art);
    if(w.art_placeholder)b.set_visible(w.art_placeholder,!back&&!has_art);
    if(back)b.set_rect(w.lyric_bg,scaled_x(w.lyric_bounds,s));
    else{
        b.set_rect(w.art_ring,scaled_x(w.art_bounds,s));b.set_rect(w.artwork_frame,scaled_x(w.art_image_bounds,s));
        if(w.artwork)b.set_rect(w.artwork,scaled_x(w.art_image_bounds,s));
        if(w.art_placeholder)b.set_rect(w.art_placeholder,scaled_x(w.placeholder_bounds,s));
    }
    return true;
}

// Sets a centered label, shrinking the text until it fits `avail` pixels.
inline void fit_line(oui::Builder& b,void* label,const char* text,float size,float minimum,int weight,
                     const oui::Color& color,float avail){
    b.set_text(label,text);b.set_text_style(label,size,weight,color,1);
    if(!text[0])return;
    const float width=b.text_width(label);
    if(width>avail&&width>0){float fitted=size*avail/width*0.97f;if(fitted<minimum)fitted=minimum;
        b.set_text_style(label,fitted,weight,color,1);}
}
// The current lyric: one line if it fits, else two lines split at the space
// nearest the middle.
inline void fit_current_lyric(oui::Builder& b,CardWidgets& w,const char* line,const Palette& p){
    const float avail=w.lyric_bounds.w-48,x=w.lyric_bounds.x+24-w.bounds.x,y=w.lyric_bounds.y-w.bounds.y;
    b.set_text(w.lyric_label,line);b.set_text_style(w.lyric_label,30,1,p.text,1);
    const float width=line[0]?b.text_width(w.lyric_label):0;
    if(width<=avail){b.set_text(w.lyric_label2,"");b.set_rect(w.lyric_label,{x,y+96,avail,60});return;}
    const std::size_t n=std::strlen(line);std::size_t best=n;
    auto distance=[&](std::size_t i){return i>n/2?i-n/2:n/2-i;};
    for(std::size_t i=1;i+1<n;i++)if(line[i]==' '&&(best==n||distance(i)<distance(best)))best=i;
    if(best==n){b.set_text(w.lyric_label2,"");b.set_rect(w.lyric_label,{x,y+96,avail,60});
        fit_line(b,w.lyric_label,line,30,16,1,p.text,avail);return;}
    char first[128]{};std::snprintf(first,sizeof first,"%.*s",static_cast<int>(best),line);
    b.set_rect(w.lyric_label,{x,y+88,avail,46});b.set_rect(w.lyric_label2,{x,y+132,avail,46});
    fit_line(b,w.lyric_label,first,28,16,1,p.text,avail);
    fit_line(b,w.lyric_label2,line+best+1,28,16,1,p.text,avail);
}

inline void sync_player(oui::Builder& b,const providers::ProviderCardSnapshot& m,CardWidgets& w,const Palette& p){
    const auto& c=m.controls;
    b.set_text(w.title,m.title);b.set_text(w.subtitle,m.subtitle);b.set_text(w.status,m.status);
    const bool playing=m.control_count>SlotPlay&&c[SlotPlay].checked;
    const bool is_paused=std::strstr(m.status,"已暂停")!=nullptr||std::strstr(m.status,"Paused")!=nullptr;
    const bool is_error=std::strstr(m.status,"不可用")!=nullptr||std::strstr(m.status,"无法")!=nullptr||std::strstr(m.status,"Unavailable")!=nullptr||std::strstr(m.status,"Error")!=nullptr;
    const oui::Color state_color=is_error?oui::Color{0.96f,0.42f,0.44f,1.0f}:
        playing?oui::Color{0.26f,0.84f,0.62f,1.0f}:
        is_paused?oui::Color{0.96f,0.76f,0.38f,1.0f}:p.accent;
    char path[128];
    asset_path("icon",playing?"play":"pause",path,sizeof path);(void)b.set_image(w.status_icon,path);
    (void)b.set_tint(w.status_icon,state_color);
    (void)b.set_tint(w.status_ring,{state_color.r,state_color.g,state_color.b,0.46f});
    // Transport icons and states.
    asset_path("icon",playing?"pause":"play",path,sizeof path);
    if(std::strcmp(path,w.transport_paths[2])&&b.set_image(w.transport_icon[2],path))
        std::snprintf(w.transport_paths[2],sizeof w.transport_paths[2],"%s",path);
    // Timeline.
    if(m.duration_ms){
        const double f=m.position_ms>=m.duration_ms?1.0:double(m.position_ms)/double(m.duration_ms);
        const auto& r=w.progress_bounds;const float fill=static_cast<float>(r.w*f);
        b.set_rect(w.progress_fill,{r.x,r.y,fill,r.h});b.set_rect(w.progress_knob,{r.x+fill-9,r.y-6,18,18});
        char a[24],t[24];format_time(m.position_ms,a,sizeof a);format_time(m.duration_ms,t,sizeof t);
        b.set_text(w.time_left,a);b.set_text(w.time_right,t);
    }else{b.set_text(w.time_left,"0:00");b.set_text(w.time_right,"0:00");
        b.set_rect(w.progress_fill,{w.progress_bounds.x,w.progress_bounds.y,0,w.progress_bounds.h});
        b.set_rect(w.progress_knob,{w.progress_bounds.x-9,w.progress_bounds.y-6,18,18});}
    for(void* x:{w.progress_track,w.progress_fill,w.progress_knob,w.time_left,w.time_right})b.set_visible(x,true);
    if(m.control_count<kPlayerControls)return;
    // Volume.
    const float vf=static_cast<float>(slider_fraction(c[SlotVolume]));
    const auto& v=w.volume_bounds;
    b.set_rect(w.volume_fill,{v.x,v.y,v.w*vf,v.h});b.set_rect(w.volume_knob,{v.x+v.w*vf-11,v.y-9,22,22});
    b.set_text(w.volume_value,c[SlotVolume].value_text);
    // Repeat / shuffle / views.
    const auto& rp=c[SlotRepeatRow];
    b.set_text(w.repeat_value,rp.selected<rp.item_count?rp.items[rp.selected]:i18n::tr("顺序播放","Sequential"));
    const bool shuffle=c[SlotShuffleRow].checked;
    (void)b.set_tint(w.switch_track,shuffle?p.accent:oui::Color{0.22f,0.27f,0.42f,1.0f});
    b.set_rect(w.switch_knob,{w.switch_bounds.x+(shuffle?36.0f:4.0f),w.switch_bounds.y+4,22,22});
    const auto& views=c[SlotViews];
    b.set_text(w.views_value,views.selected<views.item_count?views.items[views.selected]:"");
}

inline void sync_browser(oui::Builder& b,const providers::ProviderCardSnapshot& m,CardWidgets& w,const Palette& p,bool narrow){
    for(unsigned i=0;i<kBrowserRows;i++){
        const bool present=i<m.control_count&&is_row(m.controls[i]);
        const auto& c=m.controls[i];
        auto r=w.browser_bounds[i];if(narrow)r.w-=250;
        for(void* x:{w.browser_bg[i],w.browser_thumb[i],w.browser_title[i],w.browser_detail[i]})b.set_visible(x,present);
        if(!present){b.set_visible(w.browser_ring[i],false);continue;}
        b.set_rect(w.browser_bg[i],r);b.set_rect(w.browser_ring[i],r);
        b.set_rect(w.browser_title[i],rel(w,{r.x+88,r.y+8,r.w-120,30}));
        b.set_rect(w.browser_detail[i],rel(w,{r.x+88,r.y+40,r.w-120,24}));
        b.set_text(w.browser_title[i],!std::strcmp(c.id,"now-playing")?i18n::tr("返回播放器","Back to Player"):c.label);
        char detail[96]{};
        if(c.value_text[0])std::snprintf(detail,sizeof detail,"%s",c.value_text);
        b.set_text(w.browser_detail[i],detail);
        const bool art=m.row_art[i][0]!=0;
        char path[128];
        if(art)std::snprintf(path,sizeof path,"%s",m.row_art[i]);else asset_path("icon",browser_icon(c),path,sizeof path);
        if(std::strcmp(path,w.browser_paths[i])&&b.set_image(w.browser_thumb[i],path))
            std::snprintf(w.browser_paths[i],sizeof w.browser_paths[i],"%s",path);
        w.browser_art[i]=art;
        b.set_rect(w.browser_thumb[i],art?oui::Rect{r.x+8,r.y+6,60,60}:oui::Rect{r.x+20,r.y+18,36,36});
        if(art)(void)b.set_tint(w.browser_thumb[i],p.white);
    }
    if(w.now_label){
        char now[200]{};
        if(m.duration_ms)std::snprintf(now,sizeof now,"%.60s   ·   %.110s",m.title,m.lyric_line[0]?m.lyric_line:m.subtitle);
        else std::snprintf(now,sizeof now,"%s",i18n::tr("当前未播放   ·   选择一首歌曲开始播放","Not playing   ·   Select a track to play"));
        b.set_text(w.now_label,now);
    }
}

inline void sync_provider_card(oui::Builder& b,const providers::ProviderCardSnapshot& model,
                               CardWidgets& w,const Palette& p={}){
    int letter_control=-1;
    for(unsigned i=0;i<model.control_count&&i<16;i++)
        if(!std::strcmp(model.controls[i].id,"folder-letter")){letter_control=static_cast<int>(i);break;}
    const bool show_letters=letter_control>=0;
    const bool browser=is_browser(model);
    const bool has_art=model.artwork.uri[0]!=0;
    const bool lang_changed=!w.laid_out||w.lang_english!=i18n::is_english();
    if(lang_changed){
        w.lang_english=i18n::is_english();
        b.set_text(w.lyrics_text,i18n::tr("歌词","Lyrics"));
        b.set_text(w.phone_text,i18n::tr("手机","Phone"));
        b.set_text(w.settings_text,i18n::tr("设置","Settings"));
        b.set_text(w.delete_text,i18n::tr("删除","Delete"));
        b.set_text(w.spectrum_caption,i18n::tr("实时音频频谱","LIVE SPECTRUM"));
        b.set_text(w.lyric_title,i18n::tr("同步歌词","SYNCED LYRICS"));
        b.set_text(w.format_label,i18n::tr("48 kHz  ·  立体声","48 kHz  ·  Stereo"));
        b.set_text(w.letter_title,i18n::tr("按字母跳转","JUMP TO LETTER"));
        b.set_text(w.letter_hint,i18n::tr("← → 跳转","← → Jump"));
        static const char* row_names_zh[kSettings]{"音乐音量","循环模式","随机播放","浏览 SMB 共享文件夹","本地与 U 盘曲库"};
        static const char* row_names_en[kSettings]{"Music Volume","Repeat Mode","Shuffle","Browse SMB Shares","Local & USB Library"};
        for(unsigned i=0;i<kSettings;i++)b.set_text(w.row_label[i],(w.lang_english?row_names_en:row_names_zh)[i]);
    }
    if(w.letter_visible!=show_letters||w.browser_view!=browser||!w.laid_out||lang_changed){
        if(!w.laid_out)show_phone_panel(b,w,false);
        w.letter_visible=show_letters;w.browser_view=browser;w.laid_out=true;
        if(browser)w.flipping=false;
        for_player_widgets(w,[&](void* x){if(x)b.set_visible(x,!browser);});
        for_browser_widgets(w,[&](void* x){if(x)b.set_visible(x,browser);});
        for(unsigned i=0;i<kBrowserRows;i++)if(browser)b.set_visible(w.browser_ring[i],false);
        else for(void* x:{w.browser_bg[i],w.browser_ring[i],w.browser_thumb[i],w.browser_title[i],w.browser_detail[i]})b.set_visible(x,false);
        if(!browser)for(void* x:{w.progress_track,w.progress_fill,w.progress_knob,w.time_left,w.time_right})b.set_visible(x,true);
        else for(void* x:{w.progress_track,w.progress_fill,w.progress_knob,w.time_left,w.time_right,w.lyrics_ring,w.phone_ring,w.settings_ring,w.delete_ring})b.set_visible(x,false);
        for(unsigned i=0;i<kTransport;i++)b.set_visible(w.transport_ring[i],false);
        for(unsigned i=0;i<kSettings;i++){b.set_visible(w.row_bg[i],false);b.set_visible(w.row_ring[i],false);}
        b.set_visible(w.letter_rail,show_letters);b.set_visible(w.letter_layer,show_letters);b.set_visible(w.letter_selected,show_letters);
        b.set_text(w.hint,browser?
            (show_letters?i18n::tr("↑ ↓ 选择     × 打开     ← → 字母     L1 R1 翻页     ○ 返回     □ 播放器",
                                   "↑ ↓ Select     × Open     ← → Letter     L1 R1 Page     ○ Back     □ Player"):
                          i18n::tr("↑ ↓ 选择     × 播放     △ 删除     L1 R1 翻页     ○ 返回     □ 播放器",
                                   "↑ ↓ Select     × Play     △ Delete     L1 R1 Page     ○ Back     □ Player")):
            i18n::tr("× 确认   L1/△ 快退快进   □ 删当前歌   R1 歌词   ○ 关闭",
                     "× Select   L1/△ Seek   □ Delete Track   R1 Lyrics   ○ Close"));
    }
    if(!w.flipping)show_cover_faces(b,w,!browser,has_art);
    char crumb[160];
    if(browser)std::snprintf(crumb,sizeof crumb,"Play POD   /   %.100s",model.controls[0].value_text);
    else if(model.total_play_minutes>=60)
        std::snprintf(crumb,sizeof crumb,i18n::tr("Play POD   ·   累计听歌 %u小时%u分","Play POD   ·   Played %uh %um"),
            unsigned(model.total_play_minutes/60),unsigned(model.total_play_minutes%60));
    else std::snprintf(crumb,sizeof crumb,i18n::tr("Play POD   ·   累计听歌 %u分钟","Play POD   ·   Played %um"),unsigned(model.total_play_minutes));
    b.set_text(w.breadcrumb,crumb);

    // Lyrics (back of the cover card).
    {
        const bool has_line=model.lyric_line[0]!=0;
        const char* line=has_line?model.lyric_line:
            model.lyrics_state==1?i18n::tr("正在在线搜索歌词…","Searching for lyrics..."):
            model.lyrics_state==2?(model.lyric_next[0]?"…":i18n::tr("歌词已加载","Lyrics loaded")):
            model.lyrics_state==3?i18n::tr("未找到当前歌曲的同步歌词","No synced lyrics found"):
            i18n::tr("开始播放歌曲后将在此显示歌词","Play a track to show synced lyrics");
        const char* previous=has_line?model.lyric_previous:"";
        const char* next=model.lyrics_state==2?model.lyric_next:"";
        const float avail=w.lyric_bounds.w-48;
        if(std::strcmp(line,w.lyric_cache[0])||w.lyric_state_cache!=(has_line?1:0)){
            std::snprintf(w.lyric_cache[0],sizeof w.lyric_cache[0],"%s",line);w.lyric_state_cache=has_line?1:0;
            if(has_line)fit_current_lyric(b,w,line,p);
            else{b.set_text(w.lyric_label2,"");
                b.set_rect(w.lyric_label,{w.lyric_bounds.x+24-w.bounds.x,w.lyric_bounds.y+96-w.bounds.y,avail,60});
                fit_line(b,w.lyric_label,line,22,14,0,p.muted,avail);}
        }
        if(std::strcmp(previous,w.lyric_cache[1])){std::snprintf(w.lyric_cache[1],sizeof w.lyric_cache[1],"%s",previous);
            fit_line(b,w.lyric_previous,previous,18,13,0,p.faint,avail);}
        if(std::strcmp(next,w.lyric_cache[2])){std::snprintf(w.lyric_cache[2],sizeof w.lyric_cache[2],"%s",next);
            fit_line(b,w.lyric_next,next,18,13,0,p.muted,avail);}
        char footer[160]{};if(model.duration_ms)std::snprintf(footer,sizeof footer,"%.70s   ·   %.70s",model.title,model.subtitle);
        b.set_text(w.lyric_footer,footer);
    }

    if(browser)sync_browser(b,model,w,p,show_letters);else sync_player(b,model,w,p);

    if(show_letters){
        const unsigned selected=model.controls[letter_control].selected<=26?model.controls[letter_control].selected:1;
        const unsigned col=selected%7,row=selected/7;
        b.set_rect(w.letter_selected,{w.letter_bounds.x+10.0f+col*30.0f,w.letter_bounds.y+37.0f+row*31.0f,30,28});
        if(w.letter_index!=static_cast<int>(selected)){
            if(w.letter_index>=0&&w.letter_index<27)b.set_text_style(w.letter_cells[w.letter_index],15,1,p.muted,1);
            b.set_text_style(w.letter_cells[selected],15,3,p.text,1);
            w.letter_index=static_cast<int>(selected);
        }
    }
}

// Focus: rings and highlight follow `selected`; icon tints show state.
inline void focus_provider_control(oui::Builder& b,const providers::ProviderCardSnapshot& m,
                                   CardWidgets& w,unsigned selected,const Palette& p={}){
    if(w.browser_view){
        for(unsigned i=0;i<kBrowserRows;i++){
            const bool present=i<m.control_count&&is_row(m.controls[i]),focused=present&&i==selected;
            b.set_visible(w.browser_ring[i],focused);
            (void)b.set_tint(w.browser_bg[i],focused?p.selected:p.surface);
            if(present&&!w.browser_art[i])(void)b.set_tint(w.browser_thumb[i],focused?p.text:p.muted);
        }
        return;
    }
    if(m.control_count<kPlayerControls)return;
    const auto& c=m.controls;
    b.set_visible(w.lyrics_ring,selected==SlotLyrics);
    b.set_visible(w.phone_ring,selected==SlotPhone);
    b.set_visible(w.settings_ring,selected==SlotSettings);
    b.set_visible(w.delete_ring,selected==SlotDelete);
    (void)b.set_tint(w.delete_bg,selected==SlotDelete?oui::Color{0.52f,0.13f,0.17f,0.98f}:oui::Color{0.19f,0.085f,0.105f,0.88f});
    (void)b.set_tint(w.settings_bg,selected==SlotSettings?p.selected:p.surface);
    (void)b.set_tint(w.phone_bg,selected==SlotPhone?p.selected:p.surface);
    (void)b.set_tint(w.lyrics_bg,selected==SlotLyrics?p.selected:p.surface);
    (void)b.set_tint(w.lyrics_icon,w.lyrics_side?p.accent:p.muted);
    for(unsigned i=0;i<kTransport;i++){
        const unsigned slot=SlotShuffle+i;const bool focused=selected==slot;
        b.set_visible(w.transport_ring[i],focused||slot==SlotPlay);
        (void)b.set_tint(w.transport_ring[i],focused?p.white:oui::Color{0.72f,0.80f,0.92f,0.42f});
        (void)b.set_tint(w.transport_bg[i],focused?p.selected:(slot==SlotPlay?oui::Color{0.13f,0.155f,0.21f,0.96f}:p.surface));
        const bool lit=(slot==SlotShuffle&&c[SlotShuffle].checked)||(slot==SlotRepeat&&c[SlotRepeat].selected!=0);
        (void)b.set_tint(w.transport_icon[i],!c[slot].enabled?p.faint:lit?p.accent:p.text);
    }
    for(unsigned i=0;i<kSettings;i++){
        const bool focused=selected==SlotVolume+i;
        b.set_visible(w.row_bg[i],focused);b.set_visible(w.row_ring[i],focused);
    }
}
} // namespace vintendo::ui
