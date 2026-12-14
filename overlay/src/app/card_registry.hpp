// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "provider_sdk.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace vintendo::providers {

enum class CardAvailability : std::uint8_t { Unknown, Ready, Starting, Unavailable, Disabled };
enum CardCapability : std::uint32_t {
    CardReadOnly = 1u << 0,
    CardCommands = 1u << 1,
    CardLiveUpdates = 1u << 2,
    CardArtwork = 1u << 3,
    CardCrossConfirmation = 1u << 4
};

struct CardDefinition {
    const char* id = nullptr;
    const char* provider_id = nullptr;
    const char* title = nullptr;
    const char* backend = nullptr;
    const char* icon_uri = nullptr;
    std::uint16_t order = 500;
    std::uint32_t capabilities = 0;
};

struct RegisteredCard {
    char id[32]{};
    char provider_id[32]{};
    char title[64]{};
    char backend[64]{};
    char icon_uri[192]{};
    std::uint16_t order = 500;
    std::uint32_t capabilities = 0;
    CardAvailability availability = CardAvailability::Unknown;
    bool started = false;
};

// Fixed-capacity registry: card metadata and callbacks stay in process-local storage,
// while provider payloads continue across the versioned Vintendo IPC envelope.
// Insert order is stable for equal `order` values, so navigation does not jump as
// providers are discovered.
class CardRegistry {
public:
    static constexpr std::size_t capacity = 32;

    bool add(const CardDefinition& definition, const ProviderCallbacks& callbacks = {}, void* context = nullptr) {
        if (!valid_id(definition.id) || !nonempty(definition.provider_id) ||
            !nonempty(definition.title) || !nonempty(definition.backend) ||
            size_ == capacity || find(definition.id)) return false;
        RegisteredCard card{};
        copy(card.id, sizeof card.id, definition.id);
        copy(card.provider_id, sizeof card.provider_id, definition.provider_id);
        copy(card.title, sizeof card.title, definition.title);
        copy(card.backend, sizeof card.backend, definition.backend);
        copy(card.icon_uri, sizeof card.icon_uri, definition.icon_uri ? definition.icon_uri : "");
        card.order = definition.order;
        card.capabilities = definition.capabilities;
        std::size_t at = size_;
        while (at && entries_[at - 1].metadata.order > card.order) {
            entries_[at] = entries_[at - 1];
            --at;
        }
        entries_[at] = Entry{card, callbacks, context};
        ++size_;
        return true;
    }

    bool remove(const char* id) {
        const std::size_t at = index_of(id);
        if (at == size_) return false;
        stop_entry(entries_[at]);
        for (std::size_t i = at + 1; i < size_; ++i) entries_[i - 1] = entries_[i];
        entries_[--size_] = Entry{};
        return true;
    }

    bool start(const char* id, char* error = nullptr, std::size_t error_capacity = 0) {
        Entry* entry = entry_for(id);
        if (!entry) return false;
        if (entry->metadata.started) return true;
        entry->metadata.availability = CardAvailability::Starting;
        if (entry->callbacks.start && !entry->callbacks.start(entry->context, error, error_capacity)) {
            entry->metadata.availability = CardAvailability::Unavailable;
            return false;
        }
        entry->metadata.started = true;
        entry->metadata.availability = CardAvailability::Ready;
        return true;
    }

    void stop(const char* id) { Entry* entry = entry_for(id); if (entry) stop_entry(*entry); }
    void start_all() { for (std::size_t i = 0; i < size_; ++i) (void)start(entries_[i].metadata.id); }
    void stop_all() { for (std::size_t i = size_; i; --i) stop_entry(entries_[i - 1]); }
    void update_all(std::uint64_t now_ms) {
        for (std::size_t i = 0; i < size_; ++i) {
            Entry& entry = entries_[i];
            if (entry.metadata.started && entry.callbacks.update) entry.callbacks.update(entry.context, now_ms);
        }
    }

    bool snapshot(const char* id, ProviderCardSnapshot& out) const {
        const Entry* entry = entry_for_const(id);
        if (!entry || !entry->metadata.started || !entry->callbacks.snapshot ||
            !entry->callbacks.snapshot(entry->context, &out)) return false;
        return true;
    }

    bool execute(const char* id, const ProviderCommand& command, bool cross_confirmed,
                 ProviderCommandResult& result) {
        result = {};
        Entry* entry = entry_for(id);
        if (!entry || !entry->metadata.started || !(entry->metadata.capabilities & CardCommands) ||
            !entry->callbacks.execute) {
            std::snprintf(result.message, sizeof result.message, "Card has no command handler");
            return false;
        }
        if ((entry->metadata.capabilities & CardCrossConfirmation) && !cross_confirmed) {
            std::snprintf(result.message, sizeof result.message, "Press Cross to confirm this action");
            return false;
        }
        return entry->callbacks.execute(entry->context, &command, &result);
    }

    const RegisteredCard* find(const char* id) const {
        const Entry* entry = entry_for_const(id);
        return entry ? &entry->metadata : nullptr;
    }
    const RegisteredCard* at(std::size_t index) const {
        return index < size_ ? &entries_[index].metadata : nullptr;
    }
    std::size_t size() const { return size_; }

private:
    struct Entry { RegisteredCard metadata{}; ProviderCallbacks callbacks{}; void* context = nullptr; };
    Entry entries_[capacity]{};
    std::size_t size_ = 0;

    static bool nonempty(const char* s) { return s && s[0]; }
    static bool valid_id(const char* s) {
        if (!nonempty(s)) return false;
        std::size_t n = 0;
        for (; s[n]; ++n) {
            const char c = s[n];
            if (n >= 31 || !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
        }
        return n > 0;
    }
    static void copy(char* out, std::size_t cap, const char* value) {
        if (!cap) return;
        std::snprintf(out, cap, "%s", value ? value : "");
    }
    std::size_t index_of(const char* id) const {
        if (!id) return size_;
        for (std::size_t i = 0; i < size_; ++i)
            if (!std::strcmp(entries_[i].metadata.id, id)) return i;
        return size_;
    }
    Entry* entry_for(const char* id) { const auto i = index_of(id); return i < size_ ? &entries_[i] : nullptr; }
    const Entry* entry_for_const(const char* id) const { const auto i = index_of(id); return i < size_ ? &entries_[i] : nullptr; }
    static void stop_entry(Entry& entry) {
        if (!entry.metadata.started) return;
        if (entry.callbacks.stop) entry.callbacks.stop(entry.context);
        entry.metadata.started = false;
        entry.metadata.availability = CardAvailability::Unknown;
    }
};

class CardNavigator {
public:
    std::size_t selected() const { return selected_; }
    void reset() { selected_ = 0; }
    const RegisteredCard* current(const CardRegistry& registry) const { return registry.at(selected_); }
    bool move(const CardRegistry& registry, int delta) {
        const std::size_t count = registry.size();
        if (!count || !delta) return false;
        const std::size_t old = selected_ < count ? selected_ : 0;
        const long long next = (static_cast<long long>(old) + delta % static_cast<int>(count) +
                                static_cast<long long>(count)) % static_cast<long long>(count);
        selected_ = static_cast<std::size_t>(next);
        return selected_ != old;
    }
    void reconcile(const CardRegistry& registry) { if (selected_ >= registry.size()) selected_ = 0; }
private:
    std::size_t selected_ = 0;
};

} // namespace vintendo::providers
