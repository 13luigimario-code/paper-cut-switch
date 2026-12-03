// The Switch disc reader (port/switch/nod_switch.cpp) on the host: every image make_test_discs.py writes must
// read back as the ISO it was made from, through nod's interface as Aurora uses it (open, the data partition,
// the header, the partition's blobs, the file table walked as Aurora walks it, each file read in odd pieces).
//
//   python3 tests/switch/make_test_discs.py build-test-discs
//   c++ -std=c++20 -O1 -Iport/switch/include tests/switch/nod_switch_test.cpp port/switch/nod_switch.cpp
//       -lz -lzstd -o nod_switch_test && ./nod_switch_test build-test-discs
#include "nod.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int sFailures = 0;

#define CHECK(cond, ...)                                                                                               \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                           \
            std::printf(__VA_ARGS__);                                                                                  \
            std::printf(" (%s)\n", nod_error_message() ? nod_error_message() : "no error");                            \
            sFailures++;                                                                                               \
        }                                                                                                              \
    } while (0)

std::vector<uint8_t> readAll(const std::string& path) {
    std::vector<uint8_t> out;
    if (std::FILE* f = std::fopen(path.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        out.resize(size_t(std::ftell(f)));
        std::fseek(f, 0, SEEK_SET);
        if (std::fread(out.data(), 1, out.size(), f) != out.size()) {
            out.clear();
        }
        std::fclose(f);
    }
    return out;
}

struct Walk {
    std::vector<std::pair<std::string, uint32_t>> dirs{{"", UINT32_MAX}}; // (path, end)
    std::vector<std::pair<std::string, uint32_t>> files;                   // (path, index)
};

uint32_t onNode(uint32_t index, NodNodeKind kind, const char* name, uint32_t size, void* user) {
    auto* w = static_cast<Walk*>(user);
    while (index >= w->dirs.back().second) {
        w->dirs.pop_back();
    }
    const std::string path = w->dirs.back().first + name;
    if (kind == NOD_NODE_KIND_DIRECTORY) {
        w->dirs.emplace_back(path + "/", size);
    } else {
        w->files.emplace_back(path, index);
    }
    return index + 1;
}

// the image's files, by path, read in pieces of odd sizes
std::vector<std::pair<std::string, std::vector<uint8_t>>> readFiles(const std::string& image, NodHandle** discOut) {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> out;
    NodHandle* disc = nullptr;
    NodHandle* part = nullptr;
    const NodDiscOptions options{NOD_PARTITION_ENCRYPTION_ORIGINAL, 1};
    CHECK(nod_disc_open(image.c_str(), &options, &disc) == NOD_RESULT_OK, "%s opens", image.c_str());
    if (disc == nullptr) {
        return out;
    }
    CHECK(nod_disc_open_partition_kind(disc, NOD_PARTITION_KIND_DATA, nullptr, &part) == NOD_RESULT_OK,
          "%s: the data partition", image.c_str());
    if (part == nullptr) {
        nod_free(disc);
        return out;
    }
    NodDiscHeader header{};
    CHECK(nod_disc_header(disc, &header) == NOD_RESULT_OK && std::memcmp(header.game_id, "GZZE99", 6) == 0,
          "%s: the header's game ID", image.c_str());
    NodPartitionMeta meta{};
    CHECK(nod_partition_meta(part, &meta) == NOD_RESULT_OK, "%s: the partition's blobs", image.c_str());
    CHECK(meta.raw_boot.size == 0x440 && meta.raw_bi2.size == 0x2000, "%s: boot.bin and bi2.bin", image.c_str());
    CHECK(meta.raw_apploader.size == 0x420, "%s: the apploader's size (%zu)", image.c_str(), meta.raw_apploader.size);
    CHECK(meta.raw_dol.size == 0x1100, "%s: the DOL's size (%zu)", image.c_str(), meta.raw_dol.size);
    Walk walk;
    nod_partition_iterate_fst(part, onNode, &walk);
    for (const auto& [path, index] : walk.files) {
        NodHandle* file = nullptr;
        CHECK(nod_partition_open_file(part, index, &file) == NOD_RESULT_OK, "%s: %s opens", image.c_str(), path.c_str());
        if (file == nullptr) {
            continue;
        }
        std::vector<uint8_t> body;
        uint8_t buf[70001];
        size_t piece = 1;
        for (;;) {
            const int64_t got = nod_read(file, buf, piece);
            CHECK(got >= 0, "%s: %s reads", image.c_str(), path.c_str());
            if (got <= 0) {
                break;
            }
            body.insert(body.end(), buf, buf + got);
            piece = piece * 7 % sizeof(buf) + 1;
        }
        NodNodeKind kind{};
        uint32_t length = 0;
        CHECK(nod_partition_find_file(part, ("/" + path).c_str(), &kind, &length) == index && length == body.size(),
              "%s: %s found by its path", image.c_str(), path.c_str());
        CHECK(nod_seek(file, -3, 2) == int64_t(body.size()) - 3 || body.size() < 3, "%s: %s seeks", image.c_str(),
              path.c_str());
        nod_free(file);
        out.emplace_back(path, std::move(body));
    }
    nod_free(part);
    *discOut = disc;
    return out;
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : ".";
    const std::vector<uint8_t> iso = readAll(dir + "/disc.iso");
    if (iso.empty()) {
        std::printf("no %s/disc.iso: run tests/switch/make_test_discs.py %s first\n", dir.c_str(), dir.c_str());
        return 2;
    }
    NodHandle* isoDisc = nullptr;
    const auto expected = readFiles(dir + "/disc.iso", &isoDisc);
    CHECK(expected.size() == 6, "the ISO's six files (%zu)", expected.size());
    nod_free(isoDisc);
    for (const char* name : {"disc.ciso", "disc.gcz", "disc-stored.rvz", "disc-zstd.rvz"}) {
        const std::string image = dir + "/" + name;
        if (std::FILE* f = std::fopen(image.c_str(), "rb")) {
            std::fclose(f);
        } else {
            std::printf("skip %s (not made)\n", name);
            continue;
        }
        NodHandle* disc = nullptr;
        const auto got = readFiles(image, &disc);
        CHECK(got == expected, "%s: the same files as the ISO", name);
        if (disc != nullptr) {
            // the whole disc as a stream, in 1 MiB pieces: every byte as the ISO's (the junk run included)
            std::vector<uint8_t> all(iso.size());
            size_t at = 0;
            while (at < all.size()) {
                const int64_t n = nod_read(disc, all.data() + at, std::min<size_t>(1 << 20, all.size() - at));
                if (n <= 0) {
                    break;
                }
                at += size_t(n);
            }
            size_t bad = 0;
            while (bad < iso.size() && all[bad] == iso[bad]) {
                bad++;
            }
            CHECK(at == iso.size() && bad == iso.size(), "%s: the disc's bytes (first difference at 0x%zx)", name, bad);
            nod_free(disc);
        }
        std::printf("%s: %zu files\n", name, got.size());
    }
    // what isn't a GameCube disc is refused, with a reason
    NodHandle* none = nullptr;
    CHECK(nod_disc_open((dir + "/files.txt").c_str(), nullptr, &none) != NOD_RESULT_OK && none == nullptr &&
              nod_error_message() != nullptr,
          "a text file is refused");
    std::printf(sFailures == 0 ? "nod_switch_test: all passed\n" : "nod_switch_test: %d failed\n", sFailures);
    return sFailures == 0 ? 0 : 1;
}
