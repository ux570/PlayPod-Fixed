// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

// Local-only Vintendo Music service protocol. This is intentionally distinct
// from VI-Patch UDP/9112, the Windows Radio-VI HTTP API, and Kabuki ports.
// The service owns decoding, queue/library state, persistence, and output;
// the ShellUI worker only sends commands and reads snapshots/pages.
namespace vintendo::music::ipc {

inline constexpr std::uint32_t signature = 0x31544d56; // VMT1, little-endian
// Version 3 added the current synchronized lyric line to Status. Version 4 adds
// the previous and next lines so the card can show lyric context. Keep the VMT1
// magic stable; the version prevents mismatched worker/daemon status layouts.
inline constexpr std::uint16_t version = 4;
inline constexpr std::uint16_t port = 9132;
inline constexpr std::size_t max_payload = 8192;
inline constexpr std::size_t max_tracks_per_page = 16;
inline constexpr std::size_t browse_page_size = 15; // 3 full screens of 5 rows

enum class Kind : std::uint16_t { Request = 1, Response = 2, Event = 3 };
enum class Operation : std::uint16_t {
    Status = 1, Play, Pause, TogglePlayback, Next, Previous, SetVolume,
    SetShuffle, SetRepeat, Seek, RefreshLibrary, BrowseArtists, BrowseAlbums,
    BrowsePlaylists, BrowseTracks, PlayTrack, BrowseFolders,
    WeatherStatus, WeatherSetZip, GetShare, SaveShare, DeleteTrack
};
enum class ItemKind : std::uint8_t { Track = 0, Folder = 1 };
enum class Playback : std::uint8_t { Unavailable, Stopped, Loading, Playing, Paused, Error };
enum class Repeat : std::uint8_t { Off, All, One };
enum class Source : std::uint8_t { None, Internal, Usb, Smb, Stream };
enum class LyricsState : std::uint8_t { Unavailable, Loading, Available, NotFound };

#pragma pack(push, 1)
struct Header {
    std::uint32_t magic = signature;
    std::uint16_t protocol = version;
    Kind kind = Kind::Request;
    std::uint16_t operation = 0;
    std::uint16_t reserved = 0;
    std::uint32_t request_id = 0;
    std::uint32_t payload_size = 0;
};

struct Request {
    std::uint32_t page = 0;
    std::uint32_t item_index = 0;
    std::uint32_t value = 0;
    std::uint64_t position_ms = 0;
    char item_id[40]{};
    char query[256]{};
};

struct Status {
    Playback playback = Playback::Unavailable;
    Source source = Source::None;
    Repeat repeat = Repeat::Off;
    std::uint8_t shuffle = 0;
    std::uint8_t independent_volume = 0;
    LyricsState lyrics_state = LyricsState::Unavailable;
    std::uint8_t reserved[2]{};
    std::uint32_t queue_index = 0;
    std::uint32_t queue_count = 0;
    std::uint32_t library_count = 0;
    std::uint32_t library_revision = 0;
    std::uint32_t status_revision = 0;
    std::uint64_t position_ms = 0;
    std::uint64_t duration_ms = 0;
    std::uint64_t sampled_at_ms = 0;
    char track_id[40]{};
    char title[96]{};
    char artist[80]{};
    char album[80]{};
    char artwork_path[192]{};
    char error[96]{};
    char lyric_line[128]{};
    char lyric_previous[96]{};
    char lyric_next[96]{};
};

struct PageHeader {
    std::uint32_t offset = 0;
    std::uint32_t total = 0;
    std::uint32_t revision = 0;
    std::uint16_t count = 0;
    // For BrowseFolders letter jumps only: target row within this page (0..15).
    // Zero for ordinary page requests. Packet size and VMT1 v2 stay unchanged.
    std::uint16_t reserved = 0;
};

struct PageItem {
    char id[40]{};
    char title[80]{};
    char subtitle[96]{};
    char artwork_path[256]{};
    std::uint64_t duration_ms = 0;
    ItemKind item_kind = ItemKind::Track;
};

struct Page {
    PageHeader header{};
    PageItem items[max_tracks_per_page]{};
};

struct Result {
    std::int32_t code = 0;
    std::uint32_t revision = 0;
    char message[96]{};
};

// Weather snapshot is separate from music Status, but uses the same bounded,
// loopback-only VMT1 transport so the dashboard does not depend on Kabuki.
struct WeatherStatus {
    std::uint8_t ready=0;
    std::uint8_t reserved[3]{};
    std::uint32_t revision=0;
    char zip[6]{};
    char place[48]{};
    char temperature[16]{};
    char condition[48]{};
    char high_low[32]{};
    char feels_like[24]{};
    char humidity[16]{};
    char wind[24]{};
    char rain[16]{};
    char local_time[16]{};
    char current_icon[24]{};
    char photo[32]{};
    char area[48]{};
    char forecast_day[5][8]{};
    char forecast_icon[5][24]{};
    char forecast_range[5][24]{};
    char hourly_label[6][12]{};
    char hourly_icon[6][24]{};
    char hourly_temperature[6][16]{};
    char error[96]{};
};

// Network share settings. GetShare takes an ordinary Request, SaveShare takes
// this struct, and both answer with it. The saved password is never sent back:
// has_password says there is one, and keep_password on save leaves it alone.
enum class ShareState : std::uint8_t { Idle, Connecting, Connected, Failed };
struct ShareSettings {
    std::uint8_t enabled = 0;
    std::uint8_t has_password = 0;
    std::uint8_t keep_password = 0;
    ShareState state = ShareState::Idle;
    char host[64]{};
    char share[80]{};
    char user[80]{};
    char password[128]{};
    char message[112]{};
};
#pragma pack(pop)

inline bool valid(const Header& h, Kind expected, std::uint32_t id) {
    return h.magic == signature && h.protocol == version && h.kind == expected &&
           h.request_id == id && h.payload_size <= max_payload;
}

inline bool valid_status(const Status& s) {
    return static_cast<unsigned>(s.playback) <= static_cast<unsigned>(Playback::Error) &&
           static_cast<unsigned>(s.source) <= static_cast<unsigned>(Source::Stream) &&
           static_cast<unsigned>(s.repeat) <= static_cast<unsigned>(Repeat::One) &&
           static_cast<unsigned>(s.lyrics_state) <= static_cast<unsigned>(LyricsState::NotFound) &&
           s.independent_volume <= 100 &&
           (!s.queue_count || s.queue_index < s.queue_count);
}

static_assert(std::is_trivially_copyable_v<Header>);
static_assert(std::is_trivially_copyable_v<Request>);
static_assert(std::is_trivially_copyable_v<Status>);
static_assert(sizeof(Header) == 20);
static_assert(sizeof(Status) == 956);
static_assert(sizeof(Status) <= max_payload);
static_assert(sizeof(ShareSettings) <= max_payload);
static_assert(sizeof(WeatherStatus) <= max_payload);
static_assert(sizeof(Page) <= max_payload);

// Folder thumbnails. The daemon caches one picture per SMB folder (the relative
// folder path a BrowseFolders item carries in artwork_path) as
// <runtime>/art/folder-<key>.jpg|png. The worker derives the same name, so no
// protocol field is needed and a thumbnail appears as soon as the file exists.
inline std::uint64_t folder_art_key(const char* folder) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (; folder && *folder; ++folder) { hash ^= static_cast<unsigned char>(*folder); hash *= 1099511628211ULL; }
    return hash;
}

} // namespace vintendo::music::ipc
