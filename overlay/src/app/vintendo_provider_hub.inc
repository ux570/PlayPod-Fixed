// SPDX-License-Identifier: AGPL-3.0-or-later
// Vintendo Native UI production overlay: standalone SMB music player.
#include "card_registry.hpp"
#include "card_renderer.hpp"
#include "music_settings.hpp"
#include "vintendo_music_provider.hpp"
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace oui { namespace app {
namespace {
namespace ui=vintendo::ui;
using vintendo::providers::ControlKind;
using vintendo::providers::ProviderCommand;
using vintendo::providers::ProviderCommandResult;
vintendo::providers::VintendoMusicProvider music_provider;
vintendo::providers::CardRegistry card_registry;
ui::CardWidgets widgets{};
ui::settings::Panel settings_panel{};
vintendo::providers::ProviderCardSnapshot model{};
oui::Rect layout_bounds{};
unsigned selected=ui::SlotPlay;   // focused control
unsigned player_selected=ui::SlotPlay,transport_column=ui::SlotPlay; // restored when leaving a list
bool shown=false;
std::atomic<bool> card_dirty{true};
std::atomic<std::uint8_t> audio_spectrum[24]{};
float visualizer_level[24]{};
constexpr ui::Palette palette{};
constexpr std::uint32_t kLeft=0x1u,kUp=0x2u,kRight=0x4u,kDown=0x8u,kSquare=0x10u,kTriangle=0x20u,kCross=0x80u,kL1=0x400u,kR1=0x800u;
unsigned delete_confirm_slot=0xff;
std::uint64_t delete_confirm_until=0;
std::uint64_t player_delete_until=0;

void register_music_card(){
    if(card_registry.find("vintendo-music"))return;
    (void)music_provider.register_card(card_registry,100);
    (void)card_registry.start("vintendo-music");
}
void fallback_model(){
    std::snprintf(model.provider_id,sizeof model.provider_id,"vintendo-music");
    std::snprintf(model.title,sizeof model.title,"Play POD 音乐");
    std::snprintf(model.subtitle,sizeof model.subtitle,"SMB 与本地音乐播放器");
    std::snprintf(model.status,sizeof model.status,"正在连接音乐服务…");
    model.control_count=0;
}

void sync_settings(Builder& b);

void sync_card(Builder& b){
    const bool was_browser=widgets.browser_view;
    model={};
    if(!card_registry.snapshot("vintendo-music",model))fallback_model();
    if(model.artwork.uri[0]){
        if(!widgets.artwork)widgets.artwork=b.add_image(widgets.art_image_bounds,model.artwork.uri);
        else (void)b.set_image(widgets.artwork,model.artwork.uri);
    }else if(widgets.artwork)(void)b.set_image(widgets.artwork,"");
    const bool first_layout=!widgets.laid_out;
    ui::sync_provider_card(b,model,widgets,palette);
    if(first_layout&&!settings_panel.open)sync_settings(b);
    // Entering a list starts on its first item; returning restores the player focus.
    if(widgets.browser_view!=was_browser)selected=widgets.browser_view?1:player_selected;
    const unsigned count=ui::selectable_count(model);
    if(count&&selected>=count)selected=count-1;
    if(!widgets.browser_view)player_selected=selected;
    ui::focus_provider_control(b,model,widgets,selected,palette);
    // Keep delete-confirmation prompts visible across 250ms periodic refreshes.
    const auto now=overlay::now_ms();
    if(widgets.browser_view&&delete_confirm_until&&now<=delete_confirm_until&&
       delete_confirm_slot==selected&&selected<model.control_count){
        if(widgets.now_label){
            char warn[200]{};
            std::snprintf(warn,sizeof warn,vintendo::i18n::tr(
                "请再按一次 △ 确认永久删除：%.60s（移动光标取消）",
                "Press △ again to delete: %.60s (move cursor to cancel)"),model.controls[selected].label);
            b.set_text(widgets.now_label,warn);
        }
        if(selected<ui::kBrowserRows){
            (void)b.set_tint(widgets.browser_bg[selected],{0.48f,0.12f,0.15f,0.98f});
            (void)b.set_tint(widgets.browser_ring[selected],{1.0f,0.35f,0.35f,0.98f});
        }
    }else if(!widgets.browser_view&&player_delete_until&&now<=player_delete_until){
        if(widgets.status){
            b.set_text(widgets.status,vintendo::i18n::tr("请再按一次确认永久删除当前歌曲","Press again to delete current track"));
            if(widgets.status_ring)(void)b.set_tint(widgets.status_ring,{1.0f,0.35f,0.35f,0.95f});
        }
        if(widgets.delete_text)b.set_text(widgets.delete_text,vintendo::i18n::tr("确认删除?","Confirm?"));
        if(widgets.delete_bg)(void)b.set_tint(widgets.delete_bg,{0.65f,0.14f,0.18f,1.0f});
        if(widgets.delete_ring)b.set_visible(widgets.delete_ring,true);
    }else if(!widgets.browser_view&&widgets.delete_text){
        b.set_text(widgets.delete_text,vintendo::i18n::tr("删除","Delete"));
    }
}

void sync_visualizer(Builder& b){
    if(widgets.browser_view||!widgets.visualizer_bars[0])return;
    const bool playing=model.control_count>ui::SlotPlay&&model.controls[ui::SlotPlay].checked;
    for(unsigned i=0;i<24;i++){
        const float target=playing?static_cast<float>(audio_spectrum[i].load(std::memory_order_relaxed)):0.0f;
        const float rate=target>visualizer_level[i]?0.62f:0.20f;
        visualizer_level[i]+=(target-visualizer_level[i])*rate;
        if(!playing&&visualizer_level[i]<1.0f)visualizer_level[i]=0.0f;
        ui::set_spectrum_bar(b,widgets,i,visualizer_level[i]/255.0f);
    }
}

bool run(const char* id,std::uint8_t choice,bool checked,double value=0){
    ProviderCommand command{};ProviderCommandResult result{};
    std::snprintf(command.control_id,sizeof command.control_id,"%s",id);
    command.selected=choice;command.checked=checked;command.value=value;
    return card_registry.execute("vintendo-music",command,false,result);
}
void refresh(Builder& b){card_dirty.store(true,std::memory_order_release);sync_card(b);}

// Shows the QR code the music service published (see phone_remote.inc).
void open_phone_panel(Builder& b){
    char address[64]{},picture[128]{};
    if(FILE* file=std::fopen("/user/data/vintendo-native-ui/art/phone.txt","r")){
        if(std::fgets(address,sizeof address,file)&&std::fgets(picture,sizeof picture,file)){
            address[std::strcspn(address,"\r\n")]=0;picture[std::strcspn(picture,"\r\n")]=0;
        }
        std::fclose(file);
    }
    ui::show_phone_panel(b,widgets,true,address,picture);
}

void sync_settings(Builder& b){
    vintendo::music::ipc::ShareSettings saved{};
    const bool answered=music_provider.client.share_settings(saved);
    if(answered&&!settings_panel.loaded)ui::settings::load(settings_panel,saved);
    ui::settings::render(b,settings_panel,saved,answered,palette);
}
// Hide underlying player widgets so nothing can obscure the settings overlay on first paint.
void open_settings(Builder& b){
    ui::settings::open(settings_panel);music_provider.client.share_watch(true);
    ui::for_player_widgets(widgets,[&](void* x){if(x)b.set_visible(x,false);});
    for(void* x:{widgets.artwork,widgets.art_placeholder,widgets.artwork_frame,widgets.art_ring,
                 widgets.text_layer,widgets.progress_track,widgets.progress_fill,widgets.progress_knob,
                 widgets.time_left,widgets.time_right,widgets.lyrics_ring,widgets.phone_ring,
                 widgets.settings_ring,widgets.delete_ring})if(x)b.set_visible(x,false);
    for(unsigned i=0;i<ui::kTransport;i++)if(widgets.transport_ring[i])b.set_visible(widgets.transport_ring[i],false);
    for(unsigned i=0;i<ui::kSettings;i++){
        if(widgets.row_bg[i])b.set_visible(widgets.row_bg[i],false);
        if(widgets.row_ring[i])b.set_visible(widgets.row_ring[i],false);
    }
    sync_settings(b);
    settings_panel.first_open_kick=true;
    card_dirty.store(true,std::memory_order_release);
}
void close_settings(Builder& b){
    settings_panel.first_open_kick=false;
    ui::settings::close(settings_panel);music_provider.client.share_watch(false);
    if(widgets.text_layer)b.set_visible(widgets.text_layer,true);
    widgets.laid_out=false; // force full layout + language refresh when returning to player
    sync_settings(b);refresh(b);
}

void trigger_player_delete(Builder& b){
    if(!(model.duration_ms||(model.control_count>ui::SlotPlay&&model.controls[ui::SlotPlay].enabled)))return;
    const auto now=overlay::now_ms();
    if(player_delete_until&&now<=player_delete_until){
        player_delete_until=0;
        (void)run("delete-current",0,true);
    }else{
        player_delete_until=now+4500;
    }
    refresh(b);
}

// × on the focused control.
void press(Builder& b){
    if(selected>=model.control_count)return;
    const auto& c=model.controls[selected];
    if(!std::strcmp(c.id,"delete-current")){trigger_player_delete(b);return;}
    if(!std::strcmp(c.id,"lyrics")){ui::flip_cover(widgets);refresh(b);return;}
    if(!std::strcmp(c.id,"phone")){open_phone_panel(b);return;}
    if(!std::strcmp(c.id,"settings")||(!std::strcmp(c.id,"browse-smb")&&music_provider.client.share_off())){open_settings(b);return;}
    if(!std::strcmp(c.id,"repeat")){(void)run("repeat",static_cast<std::uint8_t>((c.selected+1)%3),false);refresh(b);return;}
    if(!std::strcmp(c.id,"shuffle")){(void)run("shuffle",0,!c.checked);refresh(b);return;}
    if(!std::strcmp(c.id,"volume"))return;
    if(!std::strcmp(c.id,"library-view")){(void)run("library-view",c.selected,true);refresh(b);return;}
    if(!std::strcmp(c.id,"playback")){(void)run("playback",c.selected,!c.checked);refresh(b);return;}
    (void)run(c.id,c.selected,c.kind==ControlKind::Toggle?!c.checked:c.checked);
    refresh(b);
}

// ←/→ on the focused player row: move along the transport, or adjust the row.
void player_horizontal(int direction,Builder& b){
    if(model.control_count<ui::kPlayerControls)return;
    if(selected>=ui::SlotShuffle&&selected<=ui::SlotRepeat){
        const int next=static_cast<int>(selected)+direction;
        if(next>=static_cast<int>(ui::SlotShuffle)&&next<=static_cast<int>(ui::SlotRepeat))
            selected=transport_column=static_cast<unsigned>(next);
        refresh(b);return;
    }
    if(selected==ui::SlotLyrics||selected==ui::SlotPhone||selected==ui::SlotSettings||selected==ui::SlotDelete){
        // Left to right: Delete, Settings, Phone, Lyrics.
        static constexpr unsigned order[4]{ui::SlotDelete,ui::SlotSettings,ui::SlotPhone,ui::SlotLyrics};
        int pos=3;
        for(int i=0;i<4;i++)if(order[i]==selected){pos=i;break;}
        const int next=pos+direction;
        if(next>=0&&next<4)selected=order[next];
        refresh(b);return;
    }
    const auto& c=model.controls[selected];
    if(selected==ui::SlotVolume){
        double v=c.value+5.0*direction;if(v<0)v=0;if(v>100)v=100;(void)run("volume",0,false,v);
    }else if(selected==ui::SlotRepeatRow){
        (void)run("repeat",static_cast<std::uint8_t>((c.selected+3+direction)%3),false);
    }else if(selected==ui::SlotShuffleRow){
        (void)run("shuffle",0,!c.checked);
    }else if(selected==ui::SlotViews&&c.item_count){
        (void)run("library-view",static_cast<std::uint8_t>((c.selected+c.item_count+direction)%c.item_count),false);
    }
    refresh(b);
}
// ↑/↓ in the player: header (Settings, Phone, Lyrics) -> transport -> volume -> repeat -> shuffle -> folders -> views.
void player_vertical(int direction){
    unsigned line=selected==ui::SlotLyrics||selected>=ui::SlotPhone?0:selected<=ui::SlotRepeat?1:selected-ui::SlotVolume+2;
    const int target=static_cast<int>(line)+direction;
    if(target<0||target>6)return;
    line=static_cast<unsigned>(target);
    selected=line==0?ui::SlotLyrics:line==1?transport_column:ui::SlotVolume+line-2;
}

// Lists: moving past either end pages; L1/R1 page directly.
void page(bool forward,Builder& b){
    if(forward?!model.can_page_next:!model.can_page_previous)return;
    (void)run("library-action",forward?1:0,true);
    refresh(b);
    const unsigned count=ui::selectable_count(model);
    selected=forward||count<2?1:count-1;
    refresh(b);
}
void browser_pad(std::uint32_t down,Builder& b){
    const unsigned count=ui::selectable_count(model);
    if(down&kTriangle){
        if(down&kPadRepeat)return;
        if(selected<model.control_count&&!std::strcmp(model.controls[selected].id,"track-item")&&
           !std::strcmp(model.controls[selected].icon,"TRK")){
            const auto now=overlay::now_ms();
            if(delete_confirm_slot==selected&&now<=delete_confirm_until){
                delete_confirm_slot=0xff;delete_confirm_until=0;
                (void)run("delete-track",model.controls[selected].selected,true);
            }else{
                delete_confirm_slot=selected;delete_confirm_until=now+4500;
            }
            refresh(b);
        }
        return;
    }
    delete_confirm_slot=0xff;delete_confirm_until=0;
    if(down&kCross){
        // Opening a folder starts on its first item; playing a track keeps the cursor.
        const bool opens=selected<model.control_count&&(!std::strcmp(model.controls[selected].id,"folder-item")||
            !std::strcmp(model.controls[selected].id,"folder-up")||!std::strcmp(model.controls[selected].icon,"ART")||
            !std::strcmp(model.controls[selected].icon,"ALB")||!std::strcmp(model.controls[selected].icon,"PLS"));
        press(b);
        if(opens&&widgets.browser_view)selected=1;
        return;
    }
    if(down&kR1){page(true,b);return;}
    if(down&kL1){page(false,b);return;}
    if(down&(kLeft|kRight)){
        int letter=-1;
        for(unsigned i=0;i<model.control_count;i++)if(!std::strcmp(model.controls[i].id,"folder-letter")){letter=static_cast<int>(i);break;}
        if(letter>=0){
            const auto& c=model.controls[letter];
            (void)run("folder-letter",static_cast<std::uint8_t>((c.selected+((down&kLeft)?26u:1u))%27u),true);
            refresh(b);
        }else page((down&kRight)!=0,b);
        return;
    }
    if(down&kDown){
        if(selected+1<count)++selected;else{page(true,b);return;}
    }else if(down&kUp){
        if(selected>1)--selected;
        else if(selected==1&&model.can_page_previous){page(false,b);return;}
        else if(selected)--selected;
    }
    refresh(b);
}
}

// Called by the authenticated PCM relay consumer on its audio thread. The
// bounded Goertzel bank reads the exact stereo frames sent to AudioOut and
// publishes only 24 small levels; the PUI thread owns all widget updates.
void on_audio_pcm(const std::int16_t* pcm,unsigned frames){
    if(!pcm||frames<256)return;
    static constexpr float coefficients[24]={
        1.999397637f,1.997590912f,1.994580913f,1.990369453f,1.984959069f,1.978353020f,
        1.970555285f,1.961570561f,1.940062506f,1.913880671f,1.865985598f,1.807978586f,
        1.715457220f,1.576692855f,1.414213562f,1.191398609f,0.899222659f,0.533425515f,
        0.098135349f,-0.390180644f,-0.942793474f,-1.414213562f,-1.715457220f,-1.883088130f};
    for(unsigned band=0;band<24;band++){
        float q1=0.0f,q2=0.0f;
        const float coefficient=coefficients[band];
        for(unsigned i=0;i<256;i++){
            const float sample=(static_cast<float>(pcm[i*2])+static_cast<float>(pcm[i*2+1]))*(1.0f/65536.0f);
            const float q0=sample+coefficient*q1-q2;q2=q1;q1=q0;
        }
        float power=q1*q1+q2*q2-coefficient*q1*q2;
        if(power<0.0f)power=0.0f;
        const float amplitude=__builtin_sqrtf(power)*(1.0f/128.0f);
        const float perceptual=__builtin_sqrtf(amplitude);
        float level=(perceptual-0.04f)*1.28f;
        if(level<0.0f)level=0.0f;if(level>1.0f)level=1.0f;
        audio_spectrum[band].store(static_cast<std::uint8_t>(level*255.0f),std::memory_order_relaxed);
    }
}

void reset(){
    card_registry.stop_all();
    while(card_registry.size())(void)card_registry.remove(card_registry.at(0)->id);
    model={};widgets={};settings_panel={};selected=player_selected=transport_column=ui::SlotPlay;shown=false;
    for(auto& band:audio_spectrum)band.store(0,std::memory_order_relaxed);
    for(auto& level:visualizer_level)level=0.0f;
    card_dirty.store(true,std::memory_order_release);
}

bool build(Builder& b){
    vintendo::i18n::load_language();
    register_music_card();
    b.set_open(1,0x4000u|0x8000u);
    const float w=1180,h=850,x=(b.screen_width()-w)*.5f,y=(b.screen_height()-h)*.5f;
    layout_bounds={x,y,w,h};
    if(!card_registry.snapshot("vintendo-music",model))fallback_model();
    if(!ui::build_provider_card(b,model,{x,y,w,h},widgets,palette))return false;
    if(!ui::settings::build(b,{x,y,w,h},settings_panel,palette))return false;
    b.set_visible(nullptr,false);
    return true;
}

void on_gesture(Gesture g,Builder& b){
    shown=g==Gesture::ForcedClose?false:!shown;
    if(widgets.phone_open)ui::show_phone_panel(b,widgets,false);
    if(settings_panel.open)close_settings(b);
    b.set_capture(shown);b.set_visible(nullptr,shown);
    if(shown){card_dirty.store(true,std::memory_order_release);sync_card(b);}
}
void on_text(const char*,Builder&){}
void on_chat(const char*,Builder&){}
void on_tick(std::uint64_t,Builder& b){
    if(!shown)return;
    if(settings_panel.open){
        if(settings_panel.first_open_kick){
            settings_panel.first_open_kick=false;
            // Force a PUI visibility transition on first open so labels/panels commit without needing close+reopen.
            settings_panel.open=false;sync_settings(b);
            settings_panel.open=true;sync_settings(b);
            b.set_visible(nullptr,false);b.set_visible(nullptr,true);
            return;
        }
        if(card_dirty.exchange(false,std::memory_order_acq_rel)&&!settings_panel.keyboard)sync_settings(b);
        return;
    }
    const auto now=overlay::now_ms();
    if(player_delete_until&&now>player_delete_until){player_delete_until=0;card_dirty.store(true,std::memory_order_release);}
    if(delete_confirm_until&&now>delete_confirm_until){delete_confirm_slot=0xff;delete_confirm_until=0;card_dirty.store(true,std::memory_order_release);}
    if(ui::step_cover_flip(b,widgets,model.artwork.uri[0]!=0))return;
    if(card_dirty.exchange(false,std::memory_order_acq_rel))sync_card(b);
    sync_visualizer(b);
}

bool pump_io(){
    static std::uint64_t next_poll=0;
    const auto now=overlay::now_ms();
    card_registry.update_all(now);
    bool updated=music_provider.client.consume_changed();
    const int hint=music_provider.client.consume_selection_hint();
    if(hint>=0){selected=static_cast<unsigned>(hint);updated=true;}
    if(now>=next_poll){next_poll=now+250;updated=true;}
    if(updated)card_dirty.store(true,std::memory_order_release);
    return updated;
}

void shutdown(){shown=false;}

// Player: ↑/↓ rows, ←/→ along the transport or adjust the row, × select, R1 lyrics, ○ close.
// Lists:  ↑/↓ rows (paging past the ends), ←/→ letter or page, L1/R1 page, × open, ○ back.
// □ always returns to the player (from a list, or from the lyrics side).
void on_pad(std::uint32_t down,float,float,Builder& b){
    if(settings_panel.open){
        const auto action=ui::settings::pad(settings_panel,down,(down&kPadRepeat)!=0,(down&kPadBack)!=0);
        if(action==ui::settings::Action::Close){close_settings(b);return;}
        if(action==ui::settings::Action::Save)music_provider.client.share_save(ui::settings::draft(settings_panel));
        sync_settings(b);return;
    }
    if(widgets.phone_open){
        if(!(down&kPadRepeat)&&(down&(kPadBack|kCross|kSquare)))ui::show_phone_panel(b,widgets,false);
        return;
    }
    if(down&kPadBack){
        if(widgets.browser_view){(void)run("back",0,false);refresh(b);return;}
        if(widgets.lyrics_side&&!widgets.flipping){ui::flip_cover(widgets);return;}
        shown=false;b.set_capture(false);b.set_visible(nullptr,false);return;
    }
    if(widgets.flipping)return;
    if(down&kSquare){
        if(down&kPadRepeat)return;
        if(widgets.browser_view){(void)run("now-playing",0,false);refresh(b);}
        else if(widgets.lyrics_side)ui::flip_cover(widgets);
        else trigger_player_delete(b);
        return;
    }
    if(!(down&kCross)||selected!=ui::SlotDelete)player_delete_until=0;
    if(!widgets.browser_view&&(down&kR1)){
        if(!(down&kPadRepeat)){ui::flip_cover(widgets);refresh(b);}
        return;
    }
    if(!widgets.browser_view&&(down&(kL1|kTriangle))){
        if(model.duration_ms){
            const std::uint64_t step=10000ULL;
            std::uint64_t target=model.position_ms;
            if(down&kL1)target=target>step?target-step:0;
            else target=target+step<model.duration_ms?target+step:model.duration_ms;
            (void)run("seek",0,false,static_cast<double>(target)/1000.0);
            refresh(b);
        }
        return;
    }
    // Holding a direction may move or change volume, never toggle over and over.
    if((down&kPadRepeat)&&!widgets.browser_view&&(down&(kLeft|kRight))&&selected>=ui::SlotRepeatRow)return;
    if(widgets.browser_view){browser_pad(down,b);return;}
    if(down&kCross){press(b);return;}
    if(down&kLeft){player_horizontal(-1,b);return;}
    if(down&kRight){player_horizontal(1,b);return;}
    if(down&kUp){player_vertical(-1);refresh(b);return;}
    if(down&kDown){player_vertical(1);refresh(b);return;}
}
}}
