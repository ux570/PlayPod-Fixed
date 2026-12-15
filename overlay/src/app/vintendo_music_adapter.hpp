// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "i18n.hpp"
#include "provider_sdk.hpp"
#include "vintendo_music_protocol.hpp"
#ifndef VINTENDO_MUSIC_RUNTIME_ROOT
#define VINTENDO_MUSIC_RUNTIME_ROOT "/user/data/vintendo-native-ui"
#endif
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <time.h>
#include <unistd.h>

#if defined(OVERLAY_APP_VINTENDO) && defined(OVERLAY_VINTENDO_RUNTIME)
extern void vintendo_overlay_note_async(const char*, ...);
#endif

#if defined(__PS5__) || defined(__PROSPERO__)
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace vintendo::providers {

namespace music_diag {
enum class Stage : unsigned { Args, Socket, Connect, SendHeader, SendPayload, ReceiveHeader,
    ValidateHeader, ReceivePayload, ValidatePayloadSize, ValidateBrowsePage, ValidateStatus };
inline const char* name(Stage s) {
    switch (s) {
    case Stage::Args: return "arguments"; case Stage::Socket: return "socket";
    case Stage::Connect: return "connect"; case Stage::SendHeader: return "send_header";
    case Stage::SendPayload: return "send_payload"; case Stage::ReceiveHeader: return "recv_header";
    case Stage::ValidateHeader: return "validate_header"; case Stage::ReceivePayload: return "recv_payload";
    case Stage::ValidatePayloadSize: return "validate_payload_size";
    case Stage::ValidateBrowsePage: return "validate_browse_page";
    case Stage::ValidateStatus: return "validate_status";
    }
    return "unknown";
}
inline std::uint64_t now_us() {
    timespec t{};
    if (::clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return std::uint64_t(t.tv_sec) * 1000000ULL + std::uint64_t(t.tv_nsec) / 1000ULL;
}
inline bool permit_log(bool failure, std::uint16_t operation) {
    static std::atomic<std::uint64_t> last_failure{0}, last_success{0};
    auto& last = failure ? last_failure : last_success;
    const auto now = now_us();
    const std::uint64_t period = failure ? 2000000ULL :
        (operation == static_cast<std::uint16_t>(music::ipc::Operation::Status) ? 15000000ULL : 3000000ULL);
    auto previous = last.load(std::memory_order_relaxed);
    if (previous && now >= previous && now - previous < period) return false;
    return last.compare_exchange_strong(previous, now ? now : 1, std::memory_order_relaxed);
}
inline void log(bool failure, std::uint16_t operation, Stage stage, int rc, int err,
                std::size_t sent, std::size_t received, std::uint64_t elapsed_us,
                std::uint32_t request_id, int socket_rc=-999, int connect_rc=-999) {
    if (!permit_log(failure, operation)) return;
#if defined(OVERLAY_APP_VINTENDO) && defined(OVERLAY_VINTENDO_RUNTIME)
    ::vintendo_overlay_note_async("VMT1 client result=%s op=%u id=%u stage=%s rc=%d errno=%d socket_rc=%d connect_rc=%d sent=%u recv=%u elapsed_us=%llu",
        failure ? "fail" : "ok", unsigned(operation), unsigned(request_id), name(stage), rc, err,
        socket_rc, connect_rc, unsigned(sent), unsigned(received), (unsigned long long)elapsed_us);
#else
    std::fprintf(stderr, "VMT1 client result=%s op=%u id=%u stage=%s rc=%d errno=%d socket_rc=%d connect_rc=%d sent=%u recv=%u elapsed_us=%llu\n",
        failure ? "fail" : "ok", unsigned(operation), unsigned(request_id), name(stage), rc, err,
        socket_rc, connect_rc, unsigned(sent), unsigned(received), (unsigned long long)elapsed_us);
#endif
}
} // namespace music_diag

struct MusicTransport {
    int (*exchange)(void*, const music::ipc::Header&, const void*, void*,
                    std::size_t, music::ipc::Header*) = nullptr;
    void* context = nullptr;
};

// One bounded loopback request per update cycle. This provider never decodes,
// scans a share, or plays audio inside ShellUI. Its transport is injectable so
// host fixtures can verify real wire operations without fabricated playback.
inline int music_loopback_exchange(void*, const music::ipc::Header& request,
                                   const void* request_payload, void* response_payload,
                                   std::size_t response_capacity, music::ipc::Header* response) {
#if defined(__PS5__) || defined(__PROSPERO__)
    using music_diag::Stage;
    const auto started = music_diag::now_us();
    Stage stage = Stage::Args;
    std::size_t sent = 0, received = 0;
    int last_rc = -1, last_errno = 0;
    int socket_rc = -999, connect_rc = -999;
    auto finish = [&](int result, bool failed) {
        music_diag::log(failed, request.operation, stage, last_rc, last_errno,
                        sent, received, music_diag::now_us() - started, request.request_id,
                        socket_rc, connect_rc);
        return result;
    };
    if (!response || request.payload_size > music::ipc::max_payload ||
        response_capacity > music::ipc::max_payload || (request.payload_size && !request_payload))
        return finish(-1001, true);
    stage = Stage::Socket;
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    socket_rc = fd;
    if (fd < 0) { last_rc = fd; last_errno = errno; return finish(-1002, true); }
    // Lists may come from a network share. This runs on the worker thread and
    // stays under the loader's 2 s heartbeat limit.
    const bool listing = request.operation == static_cast<std::uint16_t>(music::ipc::Operation::BrowseFolders);
    timeval timeout{listing ? 1 : 0, listing ? 200000 : 150000};
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    // The header and payload go out as two sends. Without NODELAY the payload
    // waits for the header ACK, which the daemon delays ~100 ms on console;
    // that consumed two thirds of the 150 ms deadline.
    { int one = 1; (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
      (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(music::ipc::port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    stage = Stage::Connect;
    last_rc = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address);
    connect_rc = last_rc;
    if (last_rc != 0) {
        last_errno = errno; ::close(fd); return finish(-1003, true);
    }
    auto send_all = [fd, &sent, &last_rc, &last_errno](const void* bytes, std::size_t size) {
        const auto* p = static_cast<const std::uint8_t*>(bytes);
        while (size) {
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(fd, p, size, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(fd, p, size, 0);
#endif
            if (n < 0 && errno == EINTR) continue;
            last_rc = static_cast<int>(n);
            if (n <= 0) { last_errno = n < 0 ? errno : 0; return false; }
            sent += static_cast<std::size_t>(n);
            p += n; size -= static_cast<std::size_t>(n);
        }
        return true;
    };
    auto recv_all = [fd, &received, &last_rc, &last_errno](void* bytes, std::size_t size) {
        auto* p = static_cast<std::uint8_t*>(bytes);
        while (size) {
            const ssize_t n = ::recv(fd, p, size, 0);
            if (n < 0 && errno == EINTR) continue;
            last_rc = static_cast<int>(n);
            if (n <= 0) { last_errno = n < 0 ? errno : 0; return false; }
            received += static_cast<std::size_t>(n);
            p += n; size -= static_cast<std::size_t>(n);
        }
        return true;
    };
    stage = Stage::SendHeader;
    bool ok = send_all(&request, sizeof request);
    if (ok && request.payload_size) { stage = Stage::SendPayload; ok = send_all(request_payload, request.payload_size); }
    music::ipc::Header head{};
    if (ok) { stage = Stage::ReceiveHeader; ok = recv_all(&head, sizeof head); }
    if (ok) {
        stage = Stage::ValidateHeader;
        ok = music::ipc::valid(head, music::ipc::Kind::Response, request.request_id) &&
             head.operation == request.operation && head.payload_size <= response_capacity;
        if (!ok) { last_rc = -1; last_errno = 0; }
    }
    if (ok && head.payload_size) { stage = Stage::ReceivePayload; ok = recv_all(response_payload, head.payload_size); }
    ::close(fd);
    if (!ok) return finish(-3000 - static_cast<int>(stage), true);
    *response = head;
    return finish(static_cast<int>(head.payload_size), false);
#else
    (void)request; (void)request_payload; (void)response_payload; (void)response_capacity; (void)response;
    return -1;
#endif
}

class VintendoMusicAdapter {
public:
    explicit VintendoMusicAdapter(MusicTransport transport = {music_loopback_exchange, nullptr})
        : transport_(transport) {
        std::snprintf(status_.error, sizeof status_.error, "音乐服务暂不可用");
    }

    // The ShellUI loader enters this ELF at elf_main rather than through the
    // platform CRT, so global C++ dynamic initializers are not guaranteed to
    // have run. The provider lifecycle calls this before marking the card
    // started. Keep it idempotent so a normal constructed host instance is
    // unchanged while a zero-initialized injected instance gains its transport.
    void initialize_runtime() {
        lock_.clear(std::memory_order_release);
        if (!transport_.exchange) {
            transport_.exchange = music_loopback_exchange;
            transport_.context = nullptr;
        }
        if (!status_.error[0] && status_.playback == music::ipc::Playback::Unavailable)
            std::snprintf(status_.error, sizeof status_.error, "音乐服务暂不可用");
        if (current_browse_ == static_cast<music::ipc::Operation>(0))
            current_browse_ = music::ipc::Operation::BrowseTracks;
        changed_.store(true, std::memory_order_release);
    }

    bool transport_ready() const { return transport_.exchange != nullptr; }

    // Network share settings (see music_settings.hpp).
    void share_watch(bool on) { lock(); share_watch_ = on; share_next_ms_ = 0; unlock(); }
    void share_save(const music::ipc::ShareSettings& draft) {
        lock(); share_draft_ = draft; share_save_pending_ = true;
        share_.state = music::ipc::ShareState::Connecting;
        std::snprintf(share_.message, sizeof share_.message, "正在连接…");
        unlock();
    }
    // False until the service has answered.
    bool share_settings(music::ipc::ShareSettings& out) const {
        lock(); out = share_; const bool ready = share_loaded_; unlock(); return ready;
    }
    bool share_off() const { lock(); const bool off = share_loaded_ && !share_.enabled; unlock(); return off; }

    void update(std::uint64_t now_ms) {
        lock();
        const bool saving = share_save_pending_;
        const bool reading = !saving && (share_watch_ || (!share_loaded_ && status_.playback != music::ipc::Playback::Unavailable)) && now_ms >= share_next_ms_;
        music::ipc::ShareSettings share{};
        if (saving) { share = share_draft_; share_draft_ = music::ipc::ShareSettings{}; share_save_pending_ = false; }
        if (saving || reading) share_next_ms_ = now_ms + 500;
        unlock();
        if (saving || reading) {
            music::ipc::Header response{};
            music::ipc::ShareSettings reply{};
            const music::ipc::Request ask{};
            const int bytes = saving
                ? transact(music::ipc::Operation::SaveShare, &share, sizeof share, &reply, sizeof reply, response)
                : transact(music::ipc::Operation::GetShare, &ask, sizeof ask, &reply, sizeof reply, response);
            const bool ok = bytes == static_cast<int>(sizeof reply);
            reply.message[sizeof reply.message - 1] = reply.host[sizeof reply.host - 1] = 0;
            reply.share[sizeof reply.share - 1] = reply.user[sizeof reply.user - 1] = 0;
            lock();
            if (ok && !share_save_pending_) { share_ = reply; share_loaded_ = true; }
            else if (saving) {
                share_.state = music::ipc::ShareState::Failed;
                std::snprintf(share_.message, sizeof share_.message, "播放器无响应，请重试。");
            }
            unlock();
            changed_.store(true, std::memory_order_release);
            if (saving) return;
        }
        music::ipc::Operation queued_operation{};
        music::ipc::Request queued_payload{};
        bool have_command = false;
        lock();
        if (command_pending_ && now_ms >= browse_retry_ms_) {
            queued_operation = pending_operation_;
            queued_payload = pending_payload_;
            command_pending_ = false;
            have_command = true;
        }
        const bool waiting = command_pending_;
        unlock();
        if (waiting) return; // a list is retried shortly
        if (have_command) {
            music::ipc::Header response{};
            bool valid_reply = false;
            if (is_browse(queued_operation)) {
                music::ipc::Page page{};
                const int bytes = transact(queued_operation, queued_payload, &page, sizeof page, response);
                const bool folder_jump=queued_operation==music::ipc::Operation::BrowseFolders&&
                    (queued_payload.value=='#'||(queued_payload.value>='A'&&queued_payload.value<='Z')||
                     (queued_payload.value>='a'&&queued_payload.value<='z'));
                valid_reply = bytes == static_cast<int>(sizeof page) && page.header.count <= music::ipc::browse_page_size &&
                    (page.header.offset % music::ipc::browse_page_size) == 0 &&
                    page.header.offset <= page.header.total && page.header.count <= page.header.total - page.header.offset &&
                    (!folder_jump||!page.header.count||page.header.reserved<page.header.count);
                if (bytes >= 0 && bytes != static_cast<int>(sizeof page))
                    music_diag::log(true, static_cast<std::uint16_t>(queued_operation), music_diag::Stage::ValidatePayloadSize,
                        bytes, 0, 0, static_cast<std::size_t>(bytes), 0, response.request_id);
                else if (bytes == static_cast<int>(sizeof page) && !valid_reply)
                    music_diag::log(true, static_cast<std::uint16_t>(queued_operation), music_diag::Stage::ValidateBrowsePage,
                        bytes, 0, 0, static_cast<std::size_t>(bytes), 0, response.request_id);
                // A slow share still finishes the listing after we stop waiting,
                // and the service keeps it, so asking again is quick.
                if (bytes < 0) {
                    lock();
                    if (!command_pending_ && !discard_browse_ && browse_tries_ < 2) {
                        ++browse_tries_; browse_retry_ms_ = now_ms + 300;
                        pending_operation_ = queued_operation; pending_payload_ = queued_payload;
                        command_pending_ = true;
                        unlock();
                        return;
                    }
                    unlock();
                }
                lock();
                if (!command_pending_) browse_waiting_ = false;
                browse_failed_ = !valid_reply || (!page.header.count && page.header.reserved == 0xffff);
                unlock();
                if (valid_reply) {
                    lock();
                    // The user already went back to the player: do not reopen the list.
                    if(!discard_browse_)page_=page;
                    if (queued_operation == music::ipc::Operation::BrowseFolders && queued_payload.value && page.header.count) {
                        const unsigned focus = page.header.reserved < page.header.count ? page.header.reserved : 0;
                        display_offset_ = (focus / 5) * 5;
                        if(!discard_browse_)selection_hint_ = 1 + focus - display_offset_;
                    } else {
                        display_offset_=pending_page_to_last_&&page.header.count?
                            ((page.header.count-1)/5)*5:0;
                    }
                    page_action_selection_=0xff;
                    pending_page_to_last_=false;unlock();
                }else{lock();pending_page_to_last_=false;unlock();}
            } else {
                music::ipc::Result reply{};
                const int bytes = transact(queued_operation, queued_payload, &reply, sizeof reply, response);
                valid_reply = bytes == static_cast<int>(sizeof reply);
                if (bytes >= 0 && !valid_reply)
                    music_diag::log(true, static_cast<std::uint16_t>(queued_operation), music_diag::Stage::ValidatePayloadSize,
                        bytes, 0, 0, static_cast<std::size_t>(bytes), 0, response.request_id);
                lock();
                if (valid_reply) {
                    std::snprintf(last_command_, sizeof last_command_, "%s", reply.message[0] ? reply.message : (reply.code == 0 ? "Command applied" : "Command queued"));
                    if (queued_operation == music::ipc::Operation::DeleteTrack && reply.code == 0 && !command_pending_ &&
                        current_browse_ == music::ipc::Operation::BrowseTracks) {
                        const unsigned cur_page = page_.header.offset / music::ipc::browse_page_size;
                        const unsigned new_total = page_.header.total > 0 ? page_.header.total - 1 : 0;
                        const unsigned max_page = new_total > 0 ? (new_total - 1) / music::ipc::browse_page_size : 0;
                        pending_operation_ = music::ipc::Operation::BrowseTracks;
                        pending_payload_ = music::ipc::Request{};
                        pending_payload_.page = cur_page <= max_page ? cur_page : max_page;
                        std::snprintf(pending_payload_.query, sizeof pending_payload_.query, "%s", active_query_);
                        command_pending_ = true;
                        browse_waiting_ = true;
                        browse_failed_ = false;
                    }
                }
                unlock();
            }
            lock();
            if (is_browse(queued_operation))
                std::snprintf(last_command_, sizeof last_command_, "%s", valid_reply ? "Library page loaded" : "Music library request failed");
            else if (!valid_reply)
                std::snprintf(last_command_, sizeof last_command_, "Music service did not acknowledge command");
            changed_.store(true, std::memory_order_release);
            unlock();
            return;
        }
        if (now_ms < next_poll_ms_) return;
        next_poll_ms_ = now_ms + (status_.playback == music::ipc::Playback::Unavailable ? 1500 :
            (status_.playback == music::ipc::Playback::Playing ? 250 : 750));
        music::ipc::Request payload{};
        music::ipc::Header response{};
        music::ipc::Status fresh{};
        const auto bytes = transact(music::ipc::Operation::Status, payload, &fresh, sizeof fresh, response);
        if (bytes != static_cast<int>(sizeof fresh) || !music::ipc::valid_status(fresh)) {
            if (bytes >= 0 && bytes != static_cast<int>(sizeof fresh))
                music_diag::log(true, static_cast<std::uint16_t>(music::ipc::Operation::Status),
                    music_diag::Stage::ValidatePayloadSize, bytes, 0, 0, static_cast<std::size_t>(bytes), 0, response.request_id);
            else if (bytes == static_cast<int>(sizeof fresh))
                music_diag::log(true, static_cast<std::uint16_t>(music::ipc::Operation::Status),
                    music_diag::Stage::ValidateStatus, bytes, 0, 0, static_cast<std::size_t>(bytes), 0, response.request_id);
            lock();
            status_.playback = music::ipc::Playback::Unavailable;
            std::snprintf(status_.error, sizeof status_.error, "音乐服务暂不可用");
            status_.sampled_at_ms = now_ms;
            changed_.store(true, std::memory_order_release);
            unlock();
            return;
        }
        fresh.sampled_at_ms = now_ms;
        lock();
        const bool library_changed = status_.library_revision != 0 &&
            (fresh.library_revision != status_.library_revision || fresh.library_count != status_.library_count);
        const bool changed = !same(status_, fresh);
        if (changed) fresh.library_revision = fresh.library_revision ? fresh.library_revision : status_.library_revision + 1;
        status_ = fresh;
        // Automatically reload the visible local/USB browse page when the
        // daemon finishes a background rescan (e.g. USB hotplug or upload).
        if (library_changed && !command_pending_ && !discard_browse_ && !library_home_ &&
            current_browse_ != music::ipc::Operation::BrowseFolders &&
            (page_.header.total > 0 || page_.header.count > 0 || browse_failed_)) {
            const unsigned current_page = page_.header.offset / music::ipc::browse_page_size;
            const unsigned max_page = fresh.library_count ? (fresh.library_count - 1) / music::ipc::browse_page_size : 0;
            pending_operation_ = current_browse_;
            pending_payload_ = music::ipc::Request{};
            pending_payload_.page = current_page <= max_page ? current_page : max_page;
            std::snprintf(pending_payload_.query, sizeof pending_payload_.query, "%s", active_query_);
            browse_retry_ms_ = 0;
            browse_tries_ = 0;
            browse_waiting_ = true;
            browse_failed_ = false;
            command_pending_ = true;
        }
        changed_.store(changed, std::memory_order_release);
        unlock();
    }

    bool execute(const ProviderCommand& command, ProviderCommandResult& result) {
        result = {};
        music::ipc::Operation operation{};
        music::ipc::Request payload{};
        if (!std::strcmp(command.control_id, "playback")) operation = command.checked ? music::ipc::Operation::Play : music::ipc::Operation::Pause;
        else if (!std::strcmp(command.control_id, "next")) operation = music::ipc::Operation::Next;
        else if (!std::strcmp(command.control_id, "previous")) operation = music::ipc::Operation::Previous;
        else if (!std::strcmp(command.control_id, "shuffle")) { operation = music::ipc::Operation::SetShuffle; payload.value = command.checked ? 1 : 0; }
        else if (!std::strcmp(command.control_id, "repeat")) {
            if (command.selected > static_cast<unsigned>(music::ipc::Repeat::One)) {
                std::snprintf(result.message, sizeof result.message, "Repeat mode is invalid"); return false;
            }
            operation = music::ipc::Operation::SetRepeat; payload.value = command.selected;
        } else if (!std::strcmp(command.control_id, "volume")) {
            if (!std::isfinite(command.value) || command.value < 0 || command.value > 100) {
                std::snprintf(result.message, sizeof result.message, "Volume must be 0 to 100"); return false;
            }
            operation = music::ipc::Operation::SetVolume; payload.value = static_cast<std::uint32_t>(command.value + 0.5);
        } else if (!std::strcmp(command.control_id, "seek")) {
            if (!std::isfinite(command.value) || command.value < 0 || command.value > 86400) {
                std::snprintf(result.message, sizeof result.message, "Position is invalid"); return false;
            }
            operation = music::ipc::Operation::Seek; payload.position_ms = static_cast<std::uint64_t>(command.value * 1000.0);
        } else if (!std::strcmp(command.control_id, "refresh")) operation = music::ipc::Operation::RefreshLibrary;
        else if (!std::strcmp(command.control_id, "play-track")) {
            if (!command.text[0] || std::strlen(command.text) >= sizeof payload.item_id) {
                std::snprintf(result.message, sizeof result.message, "Track identifier is invalid"); return false;
            }
            operation = music::ipc::Operation::PlayTrack;
            std::snprintf(payload.item_id, sizeof payload.item_id, "%s", command.text);
        } else if (!std::strcmp(command.control_id, "delete-current")) {
            lock(); const auto s = status_; unlock();
            if (!s.track_id[0] || s.source == music::ipc::Source::Smb) {
                std::snprintf(result.message, sizeof result.message, "仅支持删除当前播放的本地或 U 盘歌曲"); return false;
            }
            operation = music::ipc::Operation::DeleteTrack;
            std::snprintf(payload.item_id, sizeof payload.item_id, "%s", s.track_id);
        } else if (!std::strcmp(command.control_id, "delete-track")) {
            lock(); const auto page = page_; const auto browse = current_browse_; unlock();
            if (browse != music::ipc::Operation::BrowseTracks || command.selected >= page.header.count ||
                command.selected >= music::ipc::max_tracks_per_page) {
                std::snprintf(result.message, sizeof result.message, "仅支持删除本地或 U 盘曲库中的歌曲"); return false;
            }
            operation = music::ipc::Operation::DeleteTrack;
            std::snprintf(payload.item_id, sizeof payload.item_id, "%s", page.items[command.selected].id);
        } else if (!std::strcmp(command.control_id, "track-item")) {
            lock(); const auto page = page_; const auto browse = current_browse_; unlock();
            if (command.selected >= page.header.count || command.selected >= music::ipc::max_tracks_per_page) {
                std::snprintf(result.message, sizeof result.message, "Selected library item is no longer available"); return false;
            }
            if (browse == music::ipc::Operation::BrowseArtists || browse == music::ipc::Operation::BrowseAlbums) {
                operation = music::ipc::Operation::BrowseTracks;
                std::snprintf(payload.query, sizeof payload.query, "%s", page.items[command.selected].title);
                lock();
                std::snprintf(active_query_,sizeof active_query_,"%s",page.items[command.selected].title);
                if(browse==music::ipc::Operation::BrowseArtists)
                    std::snprintf(active_scope_,sizeof active_scope_,"Artist %.15s",page.items[command.selected].title);
                else std::snprintf(active_scope_,sizeof active_scope_,"Album %.16s",page.items[command.selected].title);
                parent_browse_=browse;
                active_playlist_[0]=0;unlock();
            } else if (browse == music::ipc::Operation::BrowsePlaylists) {
                operation = music::ipc::Operation::BrowseTracks;
                std::snprintf(payload.query, sizeof payload.query, "p:%.38s", page.items[command.selected].id);
                lock();std::snprintf(active_playlist_,sizeof active_playlist_,"%s",page.items[command.selected].id);
                std::snprintf(active_query_,sizeof active_query_,"p:%.38s",page.items[command.selected].id);
                std::snprintf(active_scope_,sizeof active_scope_,"Playlist %.14s",page.items[command.selected].title);
                parent_browse_=browse;unlock();
            } else {
                operation = music::ipc::Operation::PlayTrack;
                std::snprintf(payload.item_id, sizeof payload.item_id, "%s", page.items[command.selected].id);
                if(browse==music::ipc::Operation::BrowseFolders)payload.item_index=1; // select from current SMB directory queue
                lock();if(active_playlist_[0])std::snprintf(payload.query,sizeof payload.query,"p:%.38s",active_playlist_);unlock();
            }
        } else if (!std::strcmp(command.control_id, "folder-item")) {
            lock();const auto page=page_;unlock();
            if(command.selected>=page.header.count||page.items[command.selected].item_kind!=music::ipc::ItemKind::Folder){
                std::snprintf(result.message,sizeof result.message,"Selected SMB folder is no longer available");return false;
            }
            operation=music::ipc::Operation::BrowseFolders;
            std::snprintf(payload.query,sizeof payload.query,"%s",page.items[command.selected].artwork_path);
            lock();std::snprintf(active_folder_,sizeof active_folder_,"%s",payload.query);display_offset_=0;pending_page_to_last_=false;unlock();
        } else if (!std::strcmp(command.control_id, "folder-up")) {
            char parent[sizeof active_folder_]{};lock();std::snprintf(parent,sizeof parent,"%s",active_folder_);unlock();
            char* slash=std::strrchr(parent,'/');if(slash)*slash=0;else parent[0]=0;
            operation=music::ipc::Operation::BrowseFolders;
            std::snprintf(payload.query,sizeof payload.query,"%s",parent);
            lock();std::snprintf(active_folder_,sizeof active_folder_,"%s",parent);display_offset_=0;pending_page_to_last_=false;unlock();
        } else if (!std::strcmp(command.control_id, "folder-letter")) {
            if(command.selected>26){std::snprintf(result.message,sizeof result.message,"Folder letter is invalid");return false;}
            lock();letter_selection_=command.selected;unlock();
            if(!command.checked){
                changed_.store(true,std::memory_order_release);result.accepted=true;result.success=true;
                std::snprintf(result.message,sizeof result.message,"Folder letter selected");return true;
            }
            operation=music::ipc::Operation::BrowseFolders;
            payload.value=command.selected?static_cast<std::uint32_t>('A'+command.selected-1):static_cast<std::uint32_t>('#');
            payload.item_index=0;
            lock();std::snprintf(payload.query,sizeof payload.query,"%s",active_folder_);
            display_offset_=0;pending_page_to_last_=false;unlock();
        } else if (!std::strcmp(command.control_id, "now-playing")) {
            lock(); page_ = music::ipc::Page{};display_offset_=0;pending_page_to_last_=false;discard_browse_=true;
            active_playlist_[0]=0;active_query_[0]=0;active_scope_[0]=0;active_folder_[0]=0;
            // Leaving a browse page must also leave its mode. Otherwise the
            // cleared page is rendered as the one-row empty-folder view, so
            // the user cannot get back to the player controls.
            current_browse_=music::ipc::Operation::BrowseTracks;library_home_=false;parent_browse_=music::ipc::Operation::Status;
            unlock();
            changed_.store(true, std::memory_order_release);
            result.accepted = true;
            result.success = true;
            std::snprintf(result.message, sizeof result.message, "Now playing controls"); return true;
        } else if (!std::strcmp(command.control_id, "browse-smb")) {
            operation=music::ipc::Operation::BrowseFolders;
            payload.page=0;
            lock();display_offset_=0;pending_page_to_last_=false;library_home_=true;
            active_playlist_[0]=0;active_query_[0]=0;active_scope_[0]=0;active_folder_[0]=0;unlock();
        } else if (!std::strcmp(command.control_id, "browse")) {
            // Opens the library home page: one row per category.
            lock();page_.header=music::ipc::PageHeader{};display_offset_=0;pending_page_to_last_=false;library_home_=true;
            parent_browse_=music::ipc::Operation::Status;
            active_playlist_[0]=0;active_query_[0]=0;active_scope_[0]=0;active_folder_[0]=0;
            current_browse_=music::ipc::Operation::BrowseTracks;unlock();
            changed_.store(true,std::memory_order_release);
            result.accepted=true;result.success=true;
            std::snprintf(result.message,sizeof result.message,"Library");return true;
        } else if (!std::strcmp(command.control_id, "library-view")) {
            // ←/→ picks Tracks/Artists/Albums/Playlists/Refresh (checked=false); × opens it.
            if(command.selected>4){std::snprintf(result.message,sizeof result.message,"Library view is invalid");return false;}
            lock();view_selection_=command.selected;unlock();
            if(!command.checked){
                changed_.store(true,std::memory_order_release);result.accepted=true;result.success=true;
                std::snprintf(result.message,sizeof result.message,"Library view selected");return true;
            }
            ProviderCommand open{};std::snprintf(open.control_id,sizeof open.control_id,"library-category");
            open.selected=static_cast<std::uint8_t>(command.selected+1);
            return execute(open,result);
        } else if (!std::strcmp(command.control_id, "library-category")) {
            // 0 SMB folders, 1 Tracks, 2 Artists, 3 Albums, 4 Playlists, 5 Refresh.
            static constexpr music::ipc::Operation operations[]{music::ipc::Operation::BrowseFolders,
                music::ipc::Operation::BrowseTracks,music::ipc::Operation::BrowseArtists,
                music::ipc::Operation::BrowseAlbums,music::ipc::Operation::BrowsePlaylists,
                music::ipc::Operation::RefreshLibrary};
            if(command.selected>=sizeof operations/sizeof operations[0]){
                std::snprintf(result.message,sizeof result.message,"Library view is invalid");return false;}
            operation=operations[command.selected];
            payload.page=0;
            lock();display_offset_=0;pending_page_to_last_=false;browse_selection_=command.selected;
            parent_browse_=music::ipc::Operation::Status;
            active_playlist_[0]=0;active_query_[0]=0;active_scope_[0]=0;active_folder_[0]=0;unlock();
        } else if (!std::strcmp(command.control_id, "back")) {
            // Circle: one level up. Folder -> parent folder -> library home;
            // artist/album/playlist tracks -> that list; any list -> library
            // home; library home -> player.
            lock();
            const auto browse=current_browse_;const auto parent=parent_browse_;
            const bool in_folder=active_folder_[0]!=0,home=library_home_,listing=page_.header.count!=0;
            unlock();
            ProviderCommand step{};
            if(browse==music::ipc::Operation::BrowseFolders&&in_folder){
                std::snprintf(step.control_id,sizeof step.control_id,"folder-up");return execute(step,result);
            }
            if(browse==music::ipc::Operation::BrowseFolders||listing){
                if(listing&&parent!=music::ipc::Operation::Status){
                    operation=parent;payload.page=0;
                    lock();display_offset_=0;pending_page_to_last_=false;parent_browse_=music::ipc::Operation::Status;
                    active_playlist_[0]=0;active_query_[0]=0;active_scope_[0]=0;unlock();
                }else{
                    std::snprintf(step.control_id,sizeof step.control_id,"now-playing");return execute(step,result);
                }
            }else if(home){
                std::snprintf(step.control_id,sizeof step.control_id,"now-playing");return execute(step,result);
            }else{
                std::snprintf(result.message,sizeof result.message,"Already at the player");return false;
            }
        } else if (!std::strcmp(command.control_id, "library-action")) {
            char query_copy[sizeof payload.query]{};
            lock(); const auto current = page_.header.offset; const auto count = page_.header.count;
            const auto total = page_.header.total; const auto browse_op = current_browse_;
            const auto local_offset=display_offset_;
            std::snprintf(query_copy,sizeof query_copy,"%s",
                browse_op==music::ipc::Operation::BrowseFolders?active_folder_:active_query_);unlock();
            if (command.selected > 2) {
                std::snprintf(result.message, sizeof result.message, "Library action is invalid"); return false;
            }
            if(!command.checked){
                lock();page_action_selection_=command.selected;unlock();
                changed_.store(true,std::memory_order_release);
                result.accepted=true;result.success=true;
                std::snprintf(result.message,sizeof result.message,"Library action selected");return true;
            }
            if (command.selected == 2) {
                operation = music::ipc::Operation::RefreshLibrary;
            } else if(command.selected==1&&local_offset+5<count){
                lock();display_offset_=local_offset+5;page_action_selection_=0xff;unlock();
                changed_.store(true,std::memory_order_release);
                result.accepted=true;result.success=true;
                std::snprintf(result.message,sizeof result.message,"Library page selected");return true;
            } else if(command.selected==0&&local_offset>0){
                lock();display_offset_=local_offset>=5?local_offset-5:0;page_action_selection_=0xff;unlock();
                changed_.store(true,std::memory_order_release);
                result.accepted=true;result.success=true;
                std::snprintf(result.message,sizeof result.message,"Library page selected");return true;
            } else {
                const auto current_page = current / music::ipc::browse_page_size;
                payload.page = current_page;
                if (command.selected == 1) {
                    if (current + count >= total) {
                        std::snprintf(result.message, sizeof result.message, "End of library"); return false;
                    }
                    ++payload.page;
                } else {
                    if (!current_page) { std::snprintf(result.message, sizeof result.message, "First library page"); return false; }
                    --payload.page;
                }
                operation = browse_op;
                std::snprintf(payload.query,sizeof payload.query,"%s",query_copy);
                lock();pending_page_to_last_=command.selected==0;unlock();
            }
        } else {
            std::snprintf(result.message, sizeof result.message, "Unsupported Vintendo Music command"); return false;
        }

        lock();
        if (command_pending_) {
            std::snprintf(result.message, sizeof result.message, "Music service is processing a command");
            unlock();
            return false;
        }
        pending_operation_ = operation;
        pending_payload_ = payload;
        browse_retry_ms_ = 0; browse_tries_ = 0;
        if (is_browse(operation)) { current_browse_ = operation; discard_browse_ = false; browse_waiting_ = true; browse_failed_ = false; }
        command_pending_ = true;
        unlock();
        result.accepted = true;
        result.success = false;
        std::snprintf(result.message, sizeof result.message, "Queued; service acknowledgement pending");
        return true;
    }

    bool snapshot(ProviderCardSnapshot& out) const {
        out = ProviderCardSnapshot{};
        char command_message[sizeof last_command_]{};
        char active_scope[sizeof active_scope_]{};
        char active_folder[sizeof active_folder_]{};
        lock();
        const auto s = status_;
        std::snprintf(command_message, sizeof command_message, "%s", last_command_);
        const auto page = page_;
        const auto current_browse = current_browse_;
        const auto display_offset = display_offset_;
        const bool library_home = library_home_;
        const bool browse_waiting = browse_waiting_;
        const bool browse_failed = browse_failed_;
        const auto letter_selection = letter_selection_;
        const auto view_selection = view_selection_;
        std::snprintf(active_scope, sizeof active_scope, "%s", active_scope_);
        std::snprintf(active_folder, sizeof active_folder, "%s", active_folder_);
        unlock();
        std::snprintf(out.provider_id, sizeof out.provider_id, "vintendo-music");
        std::snprintf(out.title, sizeof out.title, "Vintendo Music");
        out.revision = s.status_revision ? s.status_revision : s.library_revision;
        out.busy = s.playback == music::ipc::Playback::Loading;
        out.scrollable = page.header.total > 5;
        out.position_ms=s.position_ms;
        out.duration_ms=s.duration_ms;
        out.total_play_minutes=std::uint32_t(s.reserved[0])|(std::uint32_t(s.reserved[1])<<8);
        std::snprintf(out.lyric_line,sizeof out.lyric_line,"%.127s",s.lyric_line);
        std::snprintf(out.lyric_previous,sizeof out.lyric_previous,"%.95s",s.lyric_previous);
        std::snprintf(out.lyric_next,sizeof out.lyric_next,"%.95s",s.lyric_next);
        out.lyrics_state=static_cast<std::uint8_t>(s.lyrics_state);
        if (s.artwork_path[0]) std::snprintf(out.artwork.uri, sizeof out.artwork.uri, "%s", s.artwork_path);
        out.control_count = 8;
        const char* playback = s.playback == music::ipc::Playback::Playing ? i18n::tr("播放中","Playing") :
            s.playback == music::ipc::Playback::Paused ? i18n::tr("已暂停","Paused") :
            s.playback == music::ipc::Playback::Loading ? i18n::tr("加载中","Loading") :
            s.playback == music::ipc::Playback::Stopped ? i18n::tr("已停止","Stopped") : i18n::tr("不可用","Unavailable");
        const char* source = s.source == music::ipc::Source::Smb ? i18n::tr("SMB 共享","SMB Share") :
            s.source == music::ipc::Source::Usb ? i18n::tr("U 盘","USB") :
            s.source == music::ipc::Source::Internal ? i18n::tr("本地存储","Internal") :
            s.source == music::ipc::Source::Stream ? i18n::tr("在线流","Stream") : i18n::tr("无曲库","No Library");
        const char* detail = s.error[0] ? s.error : command_message;
        if(s.title[0]){
            std::snprintf(out.title,sizeof out.title,"%.63s",s.title);
            if(s.artist[0]&&s.album[0])
                std::snprintf(out.subtitle,sizeof out.subtitle,"%.43s  ·  %.43s",s.artist,s.album);
            else std::snprintf(out.subtitle,sizeof out.subtitle,"%.95s",s.artist[0]?s.artist:
                (s.album[0]?s.album:(source[0]?source:i18n::tr("音频播放器","Audio Player"))));
            std::snprintf(out.status,sizeof out.status,"%s  ·  %s  ·  %llu:%02llu / %llu:%02llu",playback,source,
                static_cast<unsigned long long>((s.position_ms/1000)/60),static_cast<unsigned long long>((s.position_ms/1000)%60),
                static_cast<unsigned long long>((s.duration_ms/1000)/60),static_cast<unsigned long long>((s.duration_ms/1000)%60));
            if(s.error[0])std::snprintf(out.status,sizeof out.status,"%s  ·  %s",playback,s.error);
        }else{
            std::snprintf(out.title,sizeof out.title,"%s",i18n::tr("Play POD 音乐","Play POD Music"));
            if(s.error[0])std::snprintf(out.subtitle,sizeof out.subtitle,"%.95s",s.error);
            else std::snprintf(out.subtitle,sizeof out.subtitle,i18n::tr("%s  ·  共 %u 首歌曲","%s  ·  %u tracks"),source,s.library_count);
            std::snprintf(out.status,sizeof out.status,"%s%s%s",playback,
                detail[0]?"  ·  ":"",detail);
        }
        if (page.header.count) {
            out.item_count = static_cast<std::uint8_t>(page.header.count);
            for (unsigned i = 0; i < out.item_count; ++i)
                std::snprintf(out.items[i], sizeof out.items[i], "%s%s%s", page.items[i].title,
                    page.items[i].subtitle[0] ? " · " : "", page.items[i].subtitle);
        } else if (s.title[0]) {
            std::snprintf(out.items[0], sizeof out.items[0], "%s", s.title);
            out.item_count = 1;
        }
        const bool available = s.playback != music::ipc::Playback::Unavailable;
        auto letter_control=[&](CardControl& jump){
            set(jump,ControlKind::Menu,"folder-letter","Jump to letter");
            jump.item_count=27;jump.enabled=true;
            std::snprintf(jump.items[0],sizeof jump.items[0],"#");
            for(unsigned letter=0;letter<26;letter++){
                jump.items[letter+1][0]=static_cast<char>('A'+letter);
                jump.items[letter+1][1]=0;
            }
            jump.selected=letter_selection<=26?letter_selection:1;
            jump.value_text[0]=jump.items[jump.selected][0];jump.value_text[1]=0;
        };
        if (page.header.count) {
            // Browser list: row 0 leads back, then up to five items. Folder
            // views append the letter rail as a non-row control. Paging is
            // done with L1/R1 or by moving past either end of the list.
            const unsigned start=display_offset<page.header.count?display_offset:((page.header.count-1)/5)*5;
            const unsigned remaining=page.header.count-start;
            const unsigned shown=remaining<5?remaining:5;
            const unsigned first=page.header.offset+start+1,last=page.header.offset+start+shown;
            const bool folder_view=current_browse==music::ipc::Operation::BrowseFolders;
            const char* category=current_browse==music::ipc::Operation::BrowseArtists?i18n::tr("艺术家","Artists"):
                current_browse==music::ipc::Operation::BrowseAlbums?i18n::tr("专辑","Albums"):
                current_browse==music::ipc::Operation::BrowsePlaylists?i18n::tr("歌单","Playlists"):
                folder_view?i18n::tr("SMB 文件夹","SMB Folders"):i18n::tr("全部歌曲","All Tracks");
            set(out.controls[0],ControlKind::Button,"now-playing",i18n::tr("返回播放器","Back to Player"));
            std::snprintf(out.controls[0].value_text,sizeof out.controls[0].value_text,
                i18n::tr("%s  ·  第 %u-%u / 共 %u 项","%s  ·  %u-%u of %u"),active_scope[0]?active_scope:category,first,last,page.header.total);
            if(folder_view){
                if(active_folder[0])set(out.controls[0],ControlKind::Button,"folder-up",i18n::tr("返回上一级文件夹","Parent Folder"));
                std::snprintf(out.controls[0].value_text,sizeof out.controls[0].value_text,"%.52s  ·  %u-%u / %u",
                    active_folder[0]?active_folder:i18n::tr("SMB 根目录","SMB Root"),first,last,page.header.total);
            }
            out.control_count=static_cast<std::uint8_t>(shown+1+(folder_view?1:0));
            for (unsigned i = 0; i < shown; ++i) {
                const unsigned item=start+i;
                const auto& source=page.items[item];
                const bool folder=folder_view&&source.item_kind==music::ipc::ItemKind::Folder;
                auto& row=out.controls[i+1];
                set(row, ControlKind::Button, folder?"folder-item":"track-item", source.title);
                std::snprintf(row.icon,sizeof row.icon,"%s",folder?"FOL":
                    current_browse==music::ipc::Operation::BrowseArtists?"ART":
                    current_browse==music::ipc::Operation::BrowseAlbums?"ALB":
                    current_browse==music::ipc::Operation::BrowsePlaylists?"PLS":"TRK");
                row.selected = static_cast<std::uint8_t>(item);
                row.enabled = true;
                const bool now_playing=!folder&&current_browse==music::ipc::Operation::BrowseTracks&&
                    s.track_id[0]&&!std::strcmp(source.id,s.track_id);
                if(folder)std::snprintf(row.value_text,sizeof row.value_text,"%s",i18n::tr("文件夹","Folder"));
                else if(now_playing&&source.subtitle[0])std::snprintf(row.value_text,sizeof row.value_text,i18n::tr("[播放中] · %.30s","[Playing] · %.30s"),source.subtitle);
                else if(now_playing)std::snprintf(row.value_text,sizeof row.value_text,"%s",i18n::tr("[播放中]","[Playing]"));
                else if(source.subtitle[0])std::snprintf(row.value_text,sizeof row.value_text,"%.42s",source.subtitle);
                else std::snprintf(row.value_text,sizeof row.value_text,"%s",i18n::tr("歌曲","Track"));
                // Thumbnail: a folder's cached cover (see ipc::folder_art_key),
                // or a track's own local artwork once the daemon has it.
                if(folder){
                    const auto key=static_cast<unsigned long long>(music::ipc::folder_art_key(source.artwork_path));
                    for(const char* ext:{"jpg","png"}){
                        char path[128];
                        std::snprintf(path,sizeof path,VINTENDO_MUSIC_RUNTIME_ROOT "/art/folder-%016llx.%s",key,ext);
                        if(::access(path,R_OK)==0){std::snprintf(out.row_art[i+1],sizeof out.row_art[i+1],"%s",path);break;}
                    }
                }else if(source.artwork_path[0]=='/'&&std::strlen(source.artwork_path)<sizeof out.row_art[i+1])
                    std::snprintf(out.row_art[i+1],sizeof out.row_art[i+1],"%s",source.artwork_path);
            }
            out.can_page_previous=display_offset>0||page.header.offset>0;
            out.can_page_next=start+shown<page.header.count||page.header.offset+page.header.count<page.header.total;
            if(folder_view)letter_control(out.controls[shown+1]);
        } else if(current_browse==music::ipc::Operation::BrowseFolders){
            out.control_count=2;
            set(out.controls[0],ControlKind::Button,active_folder[0]?"folder-up":"now-playing",
                active_folder[0]?"返回上一级文件夹":"返回播放器");
            std::snprintf(out.controls[0].value_text,sizeof out.controls[0].value_text,"%s",
                browse_waiting?i18n::tr("加载中…","Loading..."):
                browse_failed?i18n::tr("共享文件夹无响应，请检查设置或重试","Share did not respond; check settings or retry"):
                i18n::tr("这里没有文件夹或歌曲","No folders or tracks here"));
            letter_control(out.controls[1]);
        } else if(library_home){
            static constexpr const char* labels_zh[]{"SMB 文件夹","全部歌曲","艺术家","专辑","歌单","刷新曲库"};
            static constexpr const char* labels_en[]{"SMB Folders","All Tracks","Artists","Albums","Playlists","Refresh Library"};
            static constexpr const char* icons[]{"FOL","TRK","ART","ALB","PLS","RFR"};
            static constexpr const char* details_zh[]{"按目录浏览网络共享音乐","本地和 U 盘里的全部歌曲",
                "按艺术家分组浏览","按专辑分组浏览","M3U 播放列表","重新扫描本地与 U 盘曲库"};
            static constexpr const char* details_en[]{"Browse network share folders","All local and USB tracks",
                "Browse by artist","Browse by album","M3U playlists","Rescan local and USB storage"};
            const char* const* labels=i18n::is_english()?labels_en:labels_zh;
            const char* const* details=i18n::is_english()?details_en:details_zh;
            set(out.controls[0],ControlKind::Button,"now-playing",i18n::tr("返回播放器","Back to Player"));
            std::snprintf(out.controls[0].value_text,sizeof out.controls[0].value_text,i18n::tr("曲库  ·  共 %u 首歌曲","Library  ·  %u tracks"),s.library_count);
            for(unsigned i=0;i<6;i++){
                auto& row=out.controls[i+1];
                set(row,ControlKind::Button,"library-category",labels[i]);
                std::snprintf(row.icon,sizeof row.icon,"%s",icons[i]);
                std::snprintf(row.value_text,sizeof row.value_text,"%s",details[i]);
                row.selected=static_cast<std::uint8_t>(i);row.enabled=available||i==0;
            }
            out.control_count=7;
        } else {
            // Player, in screen order: 0 Lyrics (header), 1-5 transport
            // (shuffle, previous, play/pause, next, repeat), 6-10 settings rows
            // (volume, repeat, shuffle, SMB folders, other library views), 11 Phone
            // (header; the hub shows its QR code), 12 Settings (header).
            auto& lyrics=out.controls[0];
            set(lyrics,ControlKind::Toggle,"lyrics","Lyrics");std::snprintf(lyrics.icon,sizeof lyrics.icon,"LYR");
            lyrics.enabled=true;
            auto& shuffle=out.controls[1];
            set(shuffle,ControlKind::Toggle,"shuffle","Shuffle");shuffle.checked=s.shuffle!=0;shuffle.enabled=available;
            auto& previous=out.controls[2];
            set(previous,ControlKind::Button,"previous","Previous");previous.enabled=available;
            auto& playback=out.controls[3];
            set(playback,ControlKind::Button,"playback",s.playback==music::ipc::Playback::Playing?"Pause":"Play");
            playback.checked=s.playback==music::ipc::Playback::Playing;playback.enabled=available;
            auto& next=out.controls[4];
            set(next,ControlKind::Button,"next","Next");next.enabled=available;
            auto repeat_menu=[&](CardControl& c){
                set(c,ControlKind::Menu,"repeat",i18n::tr("循环模式","Repeat"));c.enabled=available;
                c.selected=static_cast<std::uint8_t>(s.repeat);c.item_count=3;
                std::snprintf(c.items[0],sizeof c.items[0],"%s",i18n::tr("顺序播放","Sequential"));
                std::snprintf(c.items[1],sizeof c.items[1],"%s",i18n::tr("列表循环","Repeat All"));
                std::snprintf(c.items[2],sizeof c.items[2],"%s",i18n::tr("单曲循环","Repeat One"));
            };
            repeat_menu(out.controls[5]);
            auto& volume=out.controls[6];
            set(volume,ControlKind::Slider,"volume",i18n::tr("音乐音量","Music Volume"));
            volume.minimum=0;volume.maximum=100;volume.step=5;volume.value=s.independent_volume;
            std::snprintf(volume.value_text,sizeof volume.value_text,"%u%%",unsigned(s.independent_volume));
            volume.enabled=available;
            repeat_menu(out.controls[7]);
            auto& shuffle_row=out.controls[8];
            set(shuffle_row,ControlKind::Toggle,"shuffle",i18n::tr("随机播放","Shuffle"));shuffle_row.checked=s.shuffle!=0;shuffle_row.enabled=available;
            auto& folders=out.controls[9];
            set(folders,ControlKind::Button,"browse-smb",i18n::tr("浏览 SMB 共享文件夹","Browse SMB Shares"));folders.enabled=true;
            auto& views=out.controls[10];
            set(views,ControlKind::Menu,"library-view",i18n::tr("本地与 U 盘曲库","Local & USB Library"));views.enabled=available;
            views.item_count=5;
            std::snprintf(views.items[4],sizeof views.items[4],"%s",i18n::tr("刷新曲库","Refresh"));
            std::snprintf(views.items[0],sizeof views.items[0],"%s",i18n::tr("全部歌曲","All Tracks"));
            std::snprintf(views.items[1],sizeof views.items[1],"%s",i18n::tr("艺术家","Artists"));
            std::snprintf(views.items[2],sizeof views.items[2],"%s",i18n::tr("专辑","Albums"));
            std::snprintf(views.items[3],sizeof views.items[3],"%s",i18n::tr("歌单","Playlists"));
            views.selected=view_selection<5?view_selection:2;
            auto& phone=out.controls[11];
            set(phone,ControlKind::Button,"phone",i18n::tr("手机","Phone"));phone.enabled=true;
            auto& settings=out.controls[12];
            set(settings,ControlKind::Button,"settings",i18n::tr("设置","Settings"));settings.enabled=true;
            auto& del=out.controls[13];
            set(del,ControlKind::Button,"delete-current",i18n::tr("删除","Delete"));del.enabled=available&&s.track_id[0]!=0&&s.source!=music::ipc::Source::Smb;
            out.control_count=14;
        }
        return true;
    }

    music::ipc::Status status() const { lock(); const auto value = status_; unlock(); return value; }
    music::ipc::Page page() const { lock(); const auto value = page_; unlock(); return value; }
    bool consume_changed() { return changed_.exchange(false, std::memory_order_acq_rel); }
    int consume_selection_hint() {
        lock();const int value=selection_hint_;selection_hint_=-1;unlock();return value;
    }

private:
    static bool is_browse(music::ipc::Operation operation) {
        return operation == music::ipc::Operation::BrowseTracks || operation == music::ipc::Operation::BrowseArtists ||
            operation == music::ipc::Operation::BrowseAlbums || operation == music::ipc::Operation::BrowsePlaylists ||
            operation == music::ipc::Operation::BrowseFolders;
    }
    static void set(CardControl& c, ControlKind kind, const char* id, const char* label) {
        c = {}; c.kind = kind;
        std::snprintf(c.id, sizeof c.id, "%s", id);
        std::snprintf(c.label, sizeof c.label, "%s", label);
    }
    static bool same(const music::ipc::Status& a, const music::ipc::Status& b) {
        return a.playback == b.playback && a.source == b.source && a.repeat == b.repeat &&
            a.shuffle == b.shuffle && a.independent_volume == b.independent_volume &&
            a.lyrics_state == b.lyrics_state &&
            a.queue_index == b.queue_index && a.queue_count == b.queue_count &&
            a.library_count == b.library_count && a.library_revision == b.library_revision &&
            a.position_ms == b.position_ms &&
            a.duration_ms == b.duration_ms && a.status_revision == b.status_revision && !std::strcmp(a.track_id, b.track_id) &&
            !std::strcmp(a.title, b.title) && !std::strcmp(a.artist, b.artist) &&
            !std::strcmp(a.album, b.album) && !std::strcmp(a.artwork_path, b.artwork_path) &&
            !std::strcmp(a.lyric_line, b.lyric_line) &&
            !std::strcmp(a.lyric_previous, b.lyric_previous) && !std::strcmp(a.lyric_next, b.lyric_next) &&
            !std::strcmp(a.error, b.error);
    }
    void lock() const {
        while (lock_.test_and_set(std::memory_order_acquire)) {
#if defined(__x86_64__) || defined(__i386__)
            __asm__ volatile("pause" ::: "memory");
#endif
        }
    }
    void unlock() const { lock_.clear(std::memory_order_release); }
    int transact(music::ipc::Operation op, const music::ipc::Request& payload,
                 void* output, std::size_t cap, music::ipc::Header& response) {
        return transact(op, &payload, sizeof payload, output, cap, response);
    }
    int transact(music::ipc::Operation op, const void* payload, std::size_t payload_size,
                 void* output, std::size_t cap, music::ipc::Header& response) {
        if (!transport_.exchange || !output || !cap || cap > music::ipc::max_payload) {
            music_diag::log(true, static_cast<std::uint16_t>(op), music_diag::Stage::Args,
                            -1100, 0, 0, 0, 0, request_id_);
            return -1100;
        }
        music::ipc::Header request{};
        request.kind = music::ipc::Kind::Request;
        request.operation = static_cast<std::uint16_t>(op);
        request.request_id = ++request_id_;
        request.payload_size = static_cast<std::uint32_t>(payload_size);
        return transport_.exchange(transport_.context, request, payload, output, cap, &response);
    }
    MusicTransport transport_{};
    music::ipc::Status status_{};
    music::ipc::Operation pending_operation_{};
    music::ipc::Operation current_browse_ = music::ipc::Operation::BrowseTracks;
    char active_playlist_[40]{};
    char active_query_[128]{},active_scope_[24]{};
    char active_folder_[256]{};
    std::uint8_t browse_selection_=0;
    // Library home is the category page; parent_browse_ is the list an
    // artist/album/playlist was opened from (Status means none).
    bool library_home_=false;
    bool browse_waiting_=false,browse_failed_=false;
    unsigned browse_tries_=0;
    std::uint64_t browse_retry_ms_=0;
    bool discard_browse_=false; // a list requested before returning to the player
    std::uint8_t view_selection_=0; // "本地与 U 盘曲库": 默认全部歌曲
    music::ipc::Operation parent_browse_=music::ipc::Operation::Status;
    std::uint8_t page_action_selection_=0xff;
    unsigned display_offset_=0;
    std::uint8_t letter_selection_=1;
    int selection_hint_=-1;
    bool pending_page_to_last_=false;
    music::ipc::Request pending_payload_{};
    music::ipc::Page page_{};
    char last_command_[96]{};
    music::ipc::ShareSettings share_{}, share_draft_{};
    bool share_watch_ = false, share_loaded_ = false, share_save_pending_ = false;
    std::uint64_t share_next_ms_ = 0;
    bool command_pending_ = false;
    mutable std::atomic_flag lock_ = ATOMIC_FLAG_INIT;
    std::uint32_t request_id_ = 0;
    std::uint64_t next_poll_ms_ = 0;
    std::atomic<bool> changed_{true};
};

} // namespace vintendo::providers
