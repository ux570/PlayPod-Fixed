// SPDX-License-Identifier: AGPL-3.0-or-later
// Exercise the production card registry/provider/adapter against musicd.cpp.
#include "vintendo_music_provider.hpp"
#include <cstdio>
#include <cstring>
#include <chrono>
#include <thread>

using namespace vintendo::providers;

static bool require(bool value, const char* message) {
    if (!value) std::fprintf(stderr, "FAIL: %s\n", message);
    return value;
}

int main() {
    CardRegistry registry;
    // Model the injected-ELF case where its global C++ constructor did not
    // run. The real production provider start callback must initialize the
    // transport before CardRegistry enables update polling.
    VintendoMusicProvider provider(MusicTransport{nullptr, nullptr});
    bool ok = require(!provider.client.transport_ready(), "fixture begins with missing injected transport");
    ok = require(provider.register_card(registry), "production Music card registration") && ok;
    registry.update_all(900);
    ProviderCardSnapshot snapshot{};
    ok = require(!registry.snapshot("vintendo-music", snapshot),
                 "unstarted card does not expose a live status snapshot") && ok;
    ok = require(registry.start("vintendo-music"), "production Music provider start") && ok;
    ok = require(provider.client.transport_ready(), "provider start initializes the missing transport") && ok;

    registry.update_all(1000);
    ok = require(registry.snapshot("vintendo-music", snapshot), "production card status snapshot") && ok;
    ok = require(provider.client.status().library_count == 2,
                 "live status and actual library count") && ok;
    ok = require(std::strstr(snapshot.status, "Stopped") != nullptr || std::strstr(snapshot.status, "已停止") != nullptr,
                 "daemon playback state") && ok;
    std::printf("STATUS: %s | %s\n", snapshot.subtitle, snapshot.status);

    ProviderCommand command{};
    ProviderCommandResult result{};
    std::snprintf(command.control_id, sizeof command.control_id, "library-category");
    command.selected = 1; // Tracks
    ok = require(registry.execute("vintendo-music", command, false, result),
                 "production BrowseTracks command accepted") && ok;
    registry.update_all(1100);
    ok = require(registry.snapshot("vintendo-music", snapshot), "library snapshot after browse") && ok;
    ok = require(snapshot.item_count == 2, "two real library rows displayed") && ok;
    ok = require(std::strstr(snapshot.items[0], "Adapter Track A") != nullptr,
                 "first real track title") && ok;
    ok = require(std::strstr(snapshot.items[1], "Adapter Track B") != nullptr,
                 "second real track title") && ok;
    std::printf("LIBRARY: %s | %s\n", snapshot.items[0], snapshot.items[1]);

    command = ProviderCommand{};
    std::snprintf(command.control_id, sizeof command.control_id, "track-item");
    command.selected = 0;
    const bool play_queued=registry.execute("vintendo-music", command, false, result);
    ok = require(play_queued && result.accepted,
                 "production PlayTrack command queued") && ok;
    registry.update_all(1200); // Dispatches PlayTrack; status is polled on the next update.
    std::uint64_t now = 2000;
    const auto play_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        now += 800;
        registry.update_all(now);
        ok = require(registry.snapshot("vintendo-music", snapshot), "live playback status snapshot") && ok;
        if (std::strstr(snapshot.status, "Playing") || std::strstr(snapshot.status, "播放中")) break;
    } while (std::chrono::steady_clock::now() < play_deadline);
    ok = require(std::strstr(snapshot.status, "Playing") != nullptr || std::strstr(snapshot.status, "播放中") != nullptr,
                 "daemon reports selected track playing") && ok;
    ok = require(std::strstr(snapshot.title, "Adapter Track A") != nullptr,
                 "selected real track metadata reflected in card title") && ok;
    std::printf("PLAY: %s | %s\n", snapshot.subtitle, snapshot.status);

    command = ProviderCommand{};
    std::snprintf(command.control_id, sizeof command.control_id, "playback");
    command.checked = false;
    ok = require(registry.execute("vintendo-music", command, false, result),
                 "production Pause command queued") && ok;
    registry.update_all(now + 800);
    const auto pause_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        now += 800;
        registry.update_all(now);
        ok = require(registry.snapshot("vintendo-music", snapshot), "paused status snapshot") && ok;
        if (std::strstr(snapshot.status, "Paused") || std::strstr(snapshot.status, "已暂停")) break;
    } while (std::chrono::steady_clock::now() < pause_deadline);
    ok = require(std::strstr(snapshot.status, "Paused") != nullptr || std::strstr(snapshot.status, "已暂停") != nullptr,
                 "daemon reports Pause through live card") && ok;
    std::printf("PAUSE: %s\n", snapshot.status);

    registry.stop_all();
    if (!ok) return 1;
    std::puts("PASS: production VintendoMusicProvider/CardRegistry/Adapter exchanged VMT1 with the real musicd daemon, read live library/status, selected a real track, and paused it");
    return 0;
}
