// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "card_registry.hpp"
#include "vintendo_music_adapter.hpp"

namespace vintendo::providers {

// Provider lifecycle adapter. The ShellUI side owns only this client and its
// presentation snapshot; media decoding, library access and playback belong
// to the separate Vintendo Music service.
struct VintendoMusicProvider {
    VintendoMusicAdapter client{};

    explicit VintendoMusicProvider(MusicTransport transport = {music_loopback_exchange, nullptr})
        : client(transport) {}

    static bool start(void* context, char* error, std::size_t error_capacity) {
        (void)error;
        (void)error_capacity;
        if (!context) return false;
        static_cast<VintendoMusicProvider*>(context)->client.initialize_runtime();
        return true;
    }
    static void stop(void*) {
        // Hiding/unregistering the card must not stop independent playback.
    }
    static void update(void* context, std::uint64_t now_ms) {
        if (context) static_cast<VintendoMusicProvider*>(context)->client.update(now_ms);
    }
    static bool execute(void* context, const ProviderCommand* command, ProviderCommandResult* result) {
        if (!context || !command || !result) return false;
        return static_cast<VintendoMusicProvider*>(context)->client.execute(*command, *result);
    }
    static bool snapshot(void* context, ProviderCardSnapshot* result) {
        if (!context || !result) return false;
        return static_cast<VintendoMusicProvider*>(context)->client.snapshot(*result);
    }

    bool register_card(CardRegistry& registry, std::uint16_t order = 250) {
        const ProviderCallbacks callbacks{start, stop, update, execute, snapshot};
        const CardDefinition definition{
            "vintendo-music", "vintendo-music", "Vintendo Music",
            "independent music service · loopback IPC :9132", "icon:music", order,
            CardCommands | CardLiveUpdates | CardArtwork};
        return registry.add(definition, callbacks, this);
    }
};

} // namespace vintendo::providers
