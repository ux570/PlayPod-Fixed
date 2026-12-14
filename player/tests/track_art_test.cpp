// SPDX-License-Identifier: AGPL-3.0-or-later
// Embedded tags and cover art: ID3 APIC, FLAC PICTURE past the first read,
// truncated files, the content-addressed cache and UTF-8 safe field copies.
#include "track_art.hpp"
#include <string>
#include <vector>

namespace art = vintendo::music::art;
static int failures = 0;
static void check(bool value, const char* message) {
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}

struct Memory { std::vector<std::uint8_t> bytes; };
static long read_memory(void* context, std::uint64_t offset, std::uint8_t* out, std::size_t size) {
    const auto& bytes = static_cast<Memory*>(context)->bytes;
    if (offset >= bytes.size()) return 0;
    std::size_t n = bytes.size() - offset;
    if (n > size) n = size;
    if (n > 7000) n = 7000;   // short reads, as SMB returns them
    std::memcpy(out, bytes.data() + offset, n);
    return static_cast<long>(n);
}
static void add(std::vector<std::uint8_t>& v, const std::string& s) { v.insert(v.end(), s.begin(), s.end()); }
static void be(std::vector<std::uint8_t>& v, std::uint32_t x, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) v.push_back(static_cast<std::uint8_t>(x >> (8 * i)));
}
static std::vector<std::uint8_t> jpeg(std::size_t n, std::uint8_t fill) {
    std::vector<std::uint8_t> v(n, fill);
    v[0] = 0xFF; v[1] = 0xD8;
    return v;
}
static std::vector<std::uint8_t> mp3(const std::vector<std::uint8_t>& picture) {
    std::vector<std::uint8_t> frames, file;
    add(frames, "TIT2"); be(frames, 6, 4); be(frames, 0, 2); frames.push_back(3); add(frames, "Hello");
    std::vector<std::uint8_t> body;
    body.push_back(0); add(body, "image/jpeg"); body.push_back(0); body.push_back(3); body.push_back(0);
    body.insert(body.end(), picture.begin(), picture.end());
    add(frames, "APIC"); be(frames, static_cast<std::uint32_t>(body.size()), 4); be(frames, 0, 2);
    frames.insert(frames.end(), body.begin(), body.end());
    add(file, "ID3"); file.push_back(3); file.push_back(0); file.push_back(0);
    const std::uint32_t n = static_cast<std::uint32_t>(frames.size());
    for (int shift = 21; shift >= 0; shift -= 7) file.push_back((n >> shift) & 0x7F);
    file.insert(file.end(), frames.begin(), frames.end());
    file.resize(file.size() + 100, 0x55);
    return file;
}
static std::vector<std::uint8_t> flac(const std::vector<std::uint8_t>& picture) {
    std::vector<std::uint8_t> file, block;
    add(file, "fLaC");
    file.push_back(1); be(file, 100000, 3); file.resize(file.size() + 100000, 0);   // padding first
    be(block, 3, 4); be(block, 10, 4); add(block, "image/jpeg"); be(block, 0, 4);
    for (int i = 0; i < 4; ++i) be(block, 0, 4);
    be(block, static_cast<std::uint32_t>(picture.size()), 4);
    block.insert(block.end(), picture.begin(), picture.end());
    file.push_back(0x86); be(file, static_cast<std::uint32_t>(block.size()), 3);
    file.insert(file.end(), block.begin(), block.end());
    return file;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto picture = jpeg(200000, 0x42);
    for (const auto& bytes : {mp3(picture), flac(picture)}) {
        Memory memory{bytes};
        vm_tags tags{};
        std::uint8_t* data = nullptr;
        check(art::load_tags(read_memory, &memory, &tags, &data), "tags load");
        check(tags.pic_len == picture.size() && data && !std::memcmp(data + tags.pic_at, picture.data(), picture.size()),
              "embedded picture found whole");
        char first[192] = "", second[192] = "";
        check(tags.pic_len && art::store_picture(argv[1], data + tags.pic_at, tags.pic_len, first, sizeof first), "picture cached");
        check(art::store_picture(argv[1], picture.data(), picture.size(), second, sizeof second) && !std::strcmp(first, second),
              "same picture shares one cache file");
        struct stat st{};
        check(::stat(first, &st) == 0 && static_cast<std::size_t>(st.st_size) == picture.size(), "cache file size");
        std::free(data);
    }
    // Cut anywhere: no crash (run under sanitizers) and never a partial picture.
    const auto small = jpeg(300, 7);
    for (const auto& bytes : {mp3(small), flac(small)}) {
        const std::size_t step = bytes.size() > 5000 ? 997 : 1;
        for (std::size_t cut = 0; cut + 101 < bytes.size(); cut += step) {
            Memory memory{std::vector<std::uint8_t>(bytes.begin(), bytes.begin() + static_cast<long>(cut))};
            vm_tags tags{};
            std::uint8_t* data = nullptr;
            check(art::load_tags(read_memory, &memory, &tags, &data), "truncated file loads");
            check(!tags.pic_len || tags.pic_len == small.size(), "no partial picture");
            std::free(data);
        }
    }
    char out[192] = "";
    check(!art::store_picture(argv[1], reinterpret_cast<const std::uint8_t*>("not a picture"), 13, out, sizeof out), "non-image rejected");
    char field[6];
    art::copy_text(field, sizeof field, "ab\xC3\xA9\xC3\xA9");
    check(!std::strcmp(field, "ab\xC3\xA9"), "UTF-8 not split");
    if (failures) return 1;
    std::puts("PASS: embedded tags and cover art");
    return 0;
}
