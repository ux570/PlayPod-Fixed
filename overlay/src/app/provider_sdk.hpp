// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <atomic>

namespace vintendo::providers {

enum class ControlKind : std::uint8_t { Button, Toggle, Slider, Menu, ScrollList };
enum class TransitionKind : std::uint8_t { None, Fade, Slide, Scale };
enum class EventKind : std::uint8_t { Status, Progress, Notification, Error, Discovery };

struct ArtworkRef { char uri[192]{}; std::uint16_t width=0,height=0; };
struct CardControl {
    // Optional right-side value text. Sliders render this beside their track;
    // other controls can use it for a count, scope, or page indicator.
    char id[24]{},label[48]{},value_text[48]{},icon[8]{};
    ControlKind kind=ControlKind::Button;
    bool enabled=true,checked=false;
    double value=0,minimum=0,maximum=1,step=0.05;
    std::uint8_t selected=0,item_count=0;
    // Menu values live only in the in-process card model; the wider capacity
    // allows a complete compact alphabet picker without changing any wire ABI.
    char items[27][40]{};
};
struct ProviderCardSnapshot {
    char provider_id[32]{},title[64]{},subtitle[96]{},status[96]{},lyric_line[128]{};
    char lyric_previous[96]{},lyric_next[96]{};
    std::uint8_t lyrics_state=0;
    ArtworkRef artwork{};
    // Optional now-playing timeline for native progress rendering. Zero duration
    // hides the progress component for providers that do not expose media time.
    std::uint64_t position_ms=0,duration_ms=0;
    std::uint32_t total_play_minutes=0;
    std::uint32_t revision=0;
    std::uint8_t control_count=0,item_count=0,columns=1;
    bool busy=false,scrollable=false;
    TransitionKind transition=TransitionKind::Fade;
    std::uint16_t transition_ms=180,gap=12;
    CardControl controls[16]{};
    char items[32][64]{};
    // Browser lists: whether L1/R1 or moving past either end can page, and a
    // local picture per control row (album/folder thumbnail), empty for none.
    bool can_page_previous=false,can_page_next=false;
    char row_art[16][128]{};
};
struct ProviderCommand {
    char control_id[24]{};
    bool checked=false;
    double value=0;
    std::uint8_t selected=0;
    char text[64]{};
};
struct ProviderCommandResult { bool accepted=false,success=false; char message[128]{}; };
struct ProviderEvent {
    EventKind kind=EventKind::Status;
    std::uint64_t timestamp_ms=0;
    char provider_id[32]{},message[128]{};
    float progress=0;
};

// Versioned wire envelope shared by the external service and ShellUI worker.
// Payload bytes carry provider-specific bounded POD data; no pointers cross IPC.
struct ServiceEnvelope {
    std::uint32_t signature=0x56545356; // VTSV
    std::uint16_t protocol=1;
    std::uint16_t kind=0;
    std::uint64_t sequence=0,provider_generation=0;
    std::uint32_t payload_size=0,flags=0;
    std::uint8_t payload[2048]{};
};
inline bool valid_envelope(const ServiceEnvelope& e) {
    return e.signature==0x56545356&&e.protocol==1&&e.payload_size<=sizeof e.payload;
}

using ProviderStart = bool (*)(void* context,char* error,std::size_t error_capacity);
using ProviderStop = void (*)(void* context);
using ProviderUpdate = void (*)(void* context,std::uint64_t now_ms);
using ProviderExecute = bool (*)(void* context,const ProviderCommand*,ProviderCommandResult*);
using ProviderSnapshot = bool (*)(void* context,ProviderCardSnapshot*);
struct ProviderCallbacks {
    ProviderStart start=nullptr;
    ProviderStop stop=nullptr;
    ProviderUpdate update=nullptr;
    ProviderExecute execute=nullptr;
    ProviderSnapshot snapshot=nullptr;
};

// Fixed storage keeps registration deterministic and avoids allocator use in ShellUI.
// Register/unregister/start/stop are serialized on the provider-management thread.
class ProviderEventMailbox {
public:
    static constexpr std::size_t capacity=32;
    bool push(const ProviderEvent& event) {
        lock();
        if(size_==capacity){dropped_.fetch_add(1,std::memory_order_relaxed);unlock();return false;}
        queue_[write_]=event;write_=(write_+1)%capacity;++size_;unlock();return true;
    }
    bool pop(ProviderEvent& event) {
        lock();if(!size_){unlock();return false;}
        event=queue_[read_];read_=(read_+1)%capacity;--size_;unlock();return true;
    }
    std::uint32_t dropped() const { return dropped_.load(std::memory_order_relaxed); }
private:
    void lock(){while(lock_.test_and_set(std::memory_order_acquire)){} }
    void unlock(){lock_.clear(std::memory_order_release);}
    ProviderEvent queue_[capacity]{};
    std::size_t read_=0,write_=0,size_=0;
    std::atomic_flag lock_=ATOMIC_FLAG_INIT;
    std::atomic<std::uint32_t> dropped_{0};
};

} // namespace vintendo::providers
