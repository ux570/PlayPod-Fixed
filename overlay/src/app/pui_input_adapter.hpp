/* SPDX-License-Identifier: GPL-3.0-or-later
 * Key mapping adapted from Kabuki's PUI EventDispatcher input adapter.
 */
#pragma once
#include <cstdint>

namespace vintendo::input {

struct PuiControllerEvent {
    bool controller=false;
    bool consumed=false;
    std::uint32_t down=0;
};

// Normalized application actions shared by the native pad and PUI event paths.
// Circle is the Kabuki-observed GamePad/PUI Back action on firmware 13.60.
constexpr std::uint32_t kUp=0x2u,kDown=0x8u,kConfirm=0x80u,kBack=0x2000u;
// GamePad.GetData's managed button flags are not the same representation as
// the PUI KeyEvent key id (6) or Kabuki's scePadGetDataInternal mask. The
// firmware 13.60 trace observed physical DualSense Circle as 0x40000 and a
// Remote Play Circle sample as the combined value 0x20040. Require the full
// Remote Play signature; 0x20000 or 0x40 by itself must never become Back.
constexpr std::uint32_t kPhysicalCircle=0x40000u;
constexpr std::uint32_t kRemotePlayCircle=0x20040u;
constexpr std::uint32_t kManagedPadCircleMask=kPhysicalCircle|0x20000u;
inline std::uint32_t managed_pad_circle_bits(std::uint32_t down){
    if(down&kPhysicalCircle)return kPhysicalCircle;
    return (down&kRemotePlayCircle)==kRemotePlayCircle?0x20000u:0u;
}
inline std::uint32_t normalize_managed_pad_down(std::uint32_t down){
    const auto circle=managed_pad_circle_bits(down);
    return (down&~circle)|(circle?kBack:0u);
}

// A closed overlay still owns the activation buttons until the physical chord
// is released. Kabuki follows the same release-on-up rule for Circle and its
// L3+R3 toggle so a held close chord cannot fall through to ShellUI.
struct PadButtons {
    std::uint32_t buttons=0,previous=0,down=0,up=0;
};

inline PadButtons mask_consumed_buttons(PadButtons sample,std::uint32_t consumed) {
    sample.buttons&=~consumed;
    sample.previous&=~consumed;
    sample.down&=~consumed;
    sample.up&=~consumed;
    return sample;
}

inline PadButtons isolate_pad_buttons(PadButtons sample,bool captured,std::uint32_t reserved) {
    if(captured)return {};
    return mask_consumed_buttons(sample,reserved);
}

// Kabuki's firmware 13.60 event observations identify PUI key values 1..5 as
// directional navigation and Cross, and key 6 as Circle/Back. Event types 1
// and 3 are Down and Repeat. While captured, consume every controller event,
// including unknown keys (Options and future keys), but only map known actions.
inline PuiControllerEvent decode_pui_controller_event(int key,int type,int device,bool captured=true) {
    const bool controller=device==1||device==3||device==6||device==9||device==10||device==12||device==13;
    if(!controller||type<0||type>3)return {};
    PuiControllerEvent out{true,captured,0};
    if(!captured)return out;
    if(type!=1&&type!=3)return out;
    if(key==1||key==2)out.down=kUp;
    else if(key==3||key==4)out.down=kDown;
    else if(key==5&&type==1)out.down=kConfirm; // confirmation is edge-triggered, never repeated
    else if(key==6&&type==1)out.down=kBack;
    return out;
}

} // namespace vintendo::input
