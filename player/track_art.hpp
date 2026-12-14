// SPDX-License-Identifier: AGPL-3.0-or-later
// Tags and cover art for the one track that is about to play. Scans never read
// SMB file contents, so this is where SMB tracks get their real names; local
// and SMB tracks without a cover file get the picture embedded in the file.
// Pictures are cached under content-hash names, so one album cover is stored once.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "embedded_tags.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace vintendo::music::art {

inline constexpr std::size_t max_bytes = 4u << 20;

// Reads up to size bytes at offset. Returns the count read, or -1 on an I/O error.
using ReadAt = long (*)(void* context, std::uint64_t offset, std::uint8_t* out, std::size_t size);

inline long read_file(void* context, std::uint64_t offset, std::uint8_t* out, std::size_t size) {
    FILE* file = static_cast<FILE*>(context);
    if (std::fseek(file, static_cast<long>(offset), SEEK_SET)) return -1;
    const std::size_t got = std::fread(out, 1, size, file);
    return std::ferror(file) ? -1 : static_cast<long>(got);
}

// Reads until size bytes or end of file.
inline long read_full(ReadAt read, void* context, std::uint64_t offset, std::uint8_t* out, std::size_t size) {
    std::size_t done = 0;
    while (done < size) {
        const long got = read(context, offset + done, out + done, size - done);
        if (got < 0) return -1;
        if (!got) break;
        done += static_cast<std::size_t>(got);
    }
    return static_cast<long>(done);
}

// Loads the tag area at the start of an MP3 or FLAC file and parses it.
// *data is malloc'd (the caller frees it) and tags->pic_at points into it.
// Returns false only on an I/O or memory error.
inline bool load_tags(ReadAt read, void* context, vm_tags* tags, std::uint8_t** data) {
    *tags = vm_tags{};
    *data = nullptr;
    std::uint8_t head[10]{};
    const long first = read_full(read, context, 0, head, sizeof head);
    if (first < 0) return false;
    if (first < 10) return true;
    std::size_t want = vm_id3_size(head, sizeof head);
    const bool flac = !std::memcmp(head, "fLaC", 4);
    if (!want && !flac) return true;
    if (flac) want = 64u << 10;
    if (want > max_bytes) want = max_bytes;
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::uint8_t* grown = static_cast<std::uint8_t*>(std::realloc(*data, want));
        if (!grown) return false;
        *data = grown;
        const long got = read_full(read, context, 0, grown, want);
        if (got < 0) return false;
        *tags = vm_tags{};
        if (!flac) { (void)vm_id3(grown, static_cast<std::size_t>(got), tags); break; }
        std::size_t need = 0;
        (void)vm_flac(grown, static_cast<std::size_t>(got), tags, &need);
        // A block ran past what was read: fetch through it and the next header.
        if (!need || static_cast<std::size_t>(got) < want || want >= max_bytes) break;
        want = need + (64u << 10);
        if (want > max_bytes) want = max_bytes;
    }
    return true;
}

inline bool picture_magic(const std::uint8_t* p, std::size_t n, bool* png) {
    if (n > 8 && p[0] == 0xFF && p[1] == 0xD8) { *png = false; return true; }
    if (n > 8 && !std::memcmp(p, "\x89PNG", 4)) { *png = true; return true; }
    return false;
}

// Writes the picture as <directory>/<hash>.jpg|png and returns that path in out.
inline bool store_picture(const char* directory, const std::uint8_t* p, std::size_t n, char* out, std::size_t cap) {
    bool png = false;
    if (!picture_magic(p, n, &png)) return false;
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::size_t i = 0; i < n; ++i) { hash ^= p[i]; hash *= 1099511628211ULL; }
    char path[512], part[528];
    const int length = std::snprintf(path, sizeof path, "%s/%016llx.%s", directory,
        static_cast<unsigned long long>(hash), png ? "png" : "jpg");
    if (length <= 0 || static_cast<std::size_t>(length) >= sizeof path || static_cast<std::size_t>(length) >= cap) return false;
    struct stat st{};
    if (::stat(path, &st) != 0 || static_cast<std::size_t>(st.st_size) != n) {
        (void)::mkdir(directory, 0755);
        std::snprintf(part, sizeof part, "%s.part", path);
        FILE* file = std::fopen(part, "wb");
        if (!file) return false;
        const bool written = std::fwrite(p, 1, n, file) == n;
        if (std::fclose(file) != 0 || !written || std::rename(part, path) != 0) { (void)::unlink(part); return false; }
        (void)::chmod(path, 0644);
    }
    std::memcpy(out, path, static_cast<std::size_t>(length) + 1);
    return true;
}

// Copies a tag into a fixed field without splitting a UTF-8 character.
inline void copy_text(char* out, std::size_t cap, const char* in) {
    std::size_t n = std::strlen(in);
    if (n >= cap) {
        n = cap - 1;
        while (n && (static_cast<unsigned char>(in[n]) & 0xC0) == 0x80) --n;
    }
    std::memcpy(out, in, n);
    out[n] = 0;
}

} // namespace vintendo::music::art
