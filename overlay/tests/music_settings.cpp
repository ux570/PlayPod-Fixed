// SPDX-License-Identifier: AGPL-3.0-or-later
// The Settings screen and its keyboard, driven by controller presses only.
#include "app/music_settings.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
namespace st = vintendo::ui::settings;

static st::Panel panel;
static void press(std::uint32_t button) { (void)st::pad(panel, button, false, false); }
static void key(char c) {
    for (unsigned row = 0; row < 4; ++row) for (unsigned col = 0; col < st::kCols; ++col)
        if (st::letters[row][col] == c) {
            while (panel.key_row != row) press(st::kDown);
            while (panel.key_col != col) press(st::kRight);
            press(st::kCross);
            return;
        }
    assert(false);
}
static void function(unsigned index) {
    while (panel.key_row != 4) press(st::kDown);
    while (panel.key_col / 2 != index) press(st::kRight);
    press(st::kCross);
}
static void text(const char* t) { for (; *t; ++t) key(*t); }

// The whole card has to fit in the engine's widget pool, or it never appears.
static void count_widgets() {
    static unsigned made;
    oui::Builder::Vt vt{};
    vt.add_panel_fn = [](void*, const oui::Rect*, const oui::Color*) -> void* { ++made; return &made; };
    vt.add_label_fn = [](void*, void*, const oui::Rect*, const char*) -> void* { ++made; return &made; };
    vt.add_image_fn = [](void*, const oui::Rect*, const char*) -> void* { ++made; return &made; };
    vt.set_text_fn = [](void*, void*, const char*) { return true; };
    vt.set_visible_fn = [](void*, void*, bool) { return true; };
    vt.set_color_fn = vt.set_tint_fn = [](void*, void*, const oui::Color*) { return true; };
    vt.set_image_fn = [](void*, void*, const char*) { return true; };
    vt.set_rect_fn = [](void*, void*, const oui::Rect*) { return true; };
    vt.set_text_style_fn = [](void*, void*, float, int, const oui::Color*, int) { return true; };
    vt.set_text_valign_fn = [](void*, void*, int) { return true; };
    oui::Builder b;
    b.vt = &vt;
    vintendo::ui::CardWidgets card;
    vintendo::ui::Palette palette;
    vintendo::providers::ProviderCardSnapshot model{};
    std::snprintf(model.provider_id, sizeof model.provider_id, "vintendo-music");
    st::Panel settings;
    const bool built = vintendo::ui::build_provider_card(b, model, {0, 0, 1180, 850}, card, palette) &&
        st::build(b, {0, 0, 1180, 850}, settings, palette);
    assert(built);
    // Room for what the hub adds later, such as the artwork.
    std::printf("Card widgets: %u of %u\n", made, oui::widget_limit);
    assert(made + 16 <= oui::widget_limit);
}

int main() {
    count_widgets();
    // Every printable ASCII character can be typed.
    for (char c = 33; c < 127; ++c) {
        bool found = c >= 'A' && c <= 'Z';
        for (unsigned row = 0; row < 4; ++row) found |= std::strchr(st::letters[row], c) || std::strchr(st::symbols[row], c);
        assert(found);
    }
    for (unsigned row = 0; row < 4; ++row) assert(std::strlen(st::letters[row]) == 10 && std::strlen(st::symbols[row]) == 10);

    st::ShareSettings saved{};
    saved.has_password = 1;
    std::snprintf(saved.share, sizeof saved.share, "music");
    std::snprintf(saved.user, sizeof saved.user, "Guest");
    st::open(panel);
    press(st::kDown); press(st::kCross);
    assert(!panel.keyboard); // nothing to edit until the saved settings arrive
    st::load(panel, saved);
    press(st::kCross);
    assert(panel.keyboard);
    text("192.168.0.9");
    press(st::kSquare); key('8'); function(2); // the stray space is dropped
    function(4);
    assert(!panel.keyboard && panel.enabled && panel.row == st::RowShare);
    auto out = st::draft(panel);
    assert(!std::strcmp(out.host, "192.168.0.8") && out.enabled && out.keep_password);
    assert(!std::strcmp(out.share, "music"));

    // Circle throws the edit away.
    press(st::kCross); key('x');
    (void)st::pad(panel, 0, false, true);
    assert(!std::strcmp(st::draft(panel).share, "music"));

    panel.row = st::RowPassword;
    press(st::kCross);
    function(0); key('p'); key('w');
    function(1); // symbols
    assert(st::key_char(panel, 1, 0) == '!');
    function(4);
    out = st::draft(panel);
    assert(!std::strcmp(out.password, "Pw") && !out.keep_password);

    // Text stops at the size the service accepts.
    panel.row = st::RowHost; press(st::kCross);
    for (int i = 0; i < 200; ++i) key('a');
    function(4);
    assert(std::strlen(st::draft(panel).host) == 63);

    panel.row = st::RowSave;
    assert(st::pad(panel, st::kCross, true, false) == st::Action::None); // held, not pressed
    assert(st::pad(panel, st::kCross, false, false) == st::Action::Save);
    assert(st::pad(panel, 0, false, true) == st::Action::Close);
    st::close(panel);
    assert(!st::draft(panel).password[0]);
    std::puts("Settings screen passed");
}
