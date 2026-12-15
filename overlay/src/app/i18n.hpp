// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <cstdio>

namespace vintendo::i18n {

inline constexpr const char* kLangFile = "/user/data/vintendo-native-ui/lang.conf";

inline bool& english_flag() {
    static bool english = false;
    return english;
}

inline bool is_english() { return english_flag(); }

inline const char* tr(const char* zh, const char* en) {
    return english_flag() ? en : zh;
}

inline void load_language() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    FILE* f = std::fopen(kLangFile, "r");
    if (!f) return;
    char buf[16]{};
    if (std::fgets(buf, sizeof buf, f)) {
        english_flag() = (buf[0] == 'e' && buf[1] == 'n');
    }
    std::fclose(f);
}

inline void save_language() {
    FILE* f = std::fopen(kLangFile, "wb");
    if (!f) return;
    const char* val = english_flag() ? "en\n" : "zh\n";
    (void)std::fwrite(val, 1, 3, f);
    std::fclose(f);
}

inline void toggle_language() {
    english_flag() = !english_flag();
    save_language();
}

} // namespace vintendo::i18n
