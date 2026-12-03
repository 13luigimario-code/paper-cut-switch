// The disc reader on Nintendo Switch: nod's C interface (port/switch/include/nod.h) over GameCube disc images,
// ISO/GCM, CISO, GCZ and RVZ. Aurora's DVD layer (lib/dolphin/dvd) calls it as it calls nod elsewhere.
//
// Formats (all of them as Dolphin writes them):
//  - ISO/GCM: the disc's bytes as they are.
//  - CISO: a 0x8000-byte header ("CISO", the block size, one byte a block saying whether it is stored), then
//    the stored blocks in order; a block not stored reads as zeros.
//  - GCZ: a 32-byte header (little-endian), a table of block offsets (the top bit: stored uncompressed) and one
//    of checksums, then the blocks, each zlib-compressed unless marked.
//  - RVZ: Dolphin's WIA variant. Header 1 and 2 (big-endian), the raw data table and the group table
//    (compressed as the groups are), then the groups. A group is stored as it is or compressed (Zstandard here;
//    bzip2 and LZMA are refused), and may be "packed": runs of literal bytes and runs of the junk data GameCube
//    discs pad with, the latter regenerated from a 68-byte seed by Dolphin's lagged Fibonacci generator.
// Wii discs (their encrypted partitions) and WIA, WBFS, NFS and TGC images are refused, with a message.
//
// Reads go through the stream Aurora hands in (an SDL_IOStream on the SD card), one at a time under a lock, and
// a few decompressed blocks stay cached (a file is read in pieces, mostly in order).
#include "nod.h"

#include <zlib.h>
#include <zstd.h>

#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

// --- errors -----------------------------------------------------------------------------------------------------

std::mutex sErrorLock;
char sError[512];
bool sHasError;

void setError(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void setError(const char* fmt, ...) {
    std::lock_guard lock{sErrorLock};
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(sError, sizeof(sError), fmt, args);
    va_end(args);
    sHasError = true;
}

void clearError() {
    std::lock_guard lock{sErrorLock};
    sHasError = false;
}

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint64_t be64(const uint8_t* p) { return uint64_t(be32(p)) << 32 | be32(p + 4); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0]; }
uint64_t le64(const uint8_t* p) { return uint64_t(le32(p + 4)) << 32 | le32(p); }

// --- the image file ---------------------------------------------------------------------------------------------

struct Source {
    NodDiscStream stream{};
    uint64_t length = 0;

    ~Source() {
        if (stream.close != nullptr) {
            stream.close(stream.user_data);
        }
    }
    // exactly len bytes at off
    bool read(uint64_t off, void* out, size_t len) const {
        auto* p = static_cast<uint8_t*>(out);
        while (len > 0) {
            const int64_t got = stream.read_at(stream.user_data, off, p, len);
            if (got <= 0) {
                return false;
            }
            p += got;
            off += uint64_t(got);
            len -= size_t(got);
        }
        return true;
    }
};

// --- formats ----------------------------------------------------------------------------------------------------

// A disc image: its decoded bytes by disc offset. Callers hold the disc's lock.
class Blob {
public:
    virtual ~Blob() = default;
    // len bytes of the disc at off; past the disc's end reads as zeros
    virtual bool read(uint64_t off, uint8_t* out, size_t len) = 0;

    NodFormat format = NOD_FORMAT_ISO;
    NodCompressionKind compression = NOD_COMPRESSION_KIND_NONE;
    int16_t level = 0;
    uint32_t blockSize = 0;
    uint64_t discSize = 0;

protected:
    explicit Blob(std::unique_ptr<Source> source) : mSource(std::move(source)) {}
    std::unique_ptr<Source> mSource;
};

class IsoBlob final : public Blob {
public:
    explicit IsoBlob(std::unique_ptr<Source> source) : Blob(std::move(source)) {
        format = NOD_FORMAT_ISO;
        discSize = mSource->length;
    }
    bool read(uint64_t off, uint8_t* out, size_t len) override {
        if (off >= discSize) {
            std::memset(out, 0, len);
            return true;
        }
        const size_t inside = size_t(std::min<uint64_t>(len, discSize - off));
        if (!mSource->read(off, out, inside)) {
            return false;
        }
        std::memset(out + inside, 0, len - inside);
        return true;
    }
};

// Formats stored in blocks: decodes whole blocks into a small cache and copies from them.
class BlockBlob : public Blob {
public:
    bool read(uint64_t off, uint8_t* out, size_t len) override {
        while (len > 0) {
            const uint64_t index = off / blockSize;
            const size_t within = size_t(off % blockSize);
            const size_t n = std::min<size_t>(len, blockSize - within);
            const std::vector<uint8_t>* block = cached(index);
            if (block == nullptr) {
                return false;
            }
            std::memcpy(out, block->data() + within, n);
            off += n;
            out += n;
            len -= n;
        }
        return true;
    }

protected:
    using Blob::Blob;
    // block index into out (blockSize bytes; zeros where the disc has none)
    virtual bool decode(uint64_t index, std::vector<uint8_t>& out) = 0;

private:
    static constexpr size_t kCached = 12;
    struct Entry {
        uint64_t index;
        std::vector<uint8_t> data;
    };
    std::list<Entry> mCache; // most recent first

    const std::vector<uint8_t>* cached(uint64_t index) {
        for (auto it = mCache.begin(); it != mCache.end(); ++it) {
            if (it->index == index) {
                mCache.splice(mCache.begin(), mCache, it);
                return &mCache.front().data;
            }
        }
        std::vector<uint8_t> data;
        if (mCache.size() >= kCached) {
            data = std::move(mCache.back().data); // (its allocation reused)
            mCache.pop_back();
        }
        data.assign(blockSize, 0);
        if (!decode(index, data)) {
            return nullptr;
        }
        mCache.push_front(Entry{index, std::move(data)});
        return &mCache.front().data;
    }
};

class CisoBlob final : public BlockBlob {
public:
    static constexpr size_t kHeader = 0x8000;
    static constexpr uint64_t kGameCubeDiscSize = 1459978240;

    static std::unique_ptr<Blob> open(std::unique_ptr<Source> source) {
        std::vector<uint8_t> head(kHeader);
        if (!source->read(0, head.data(), head.size())) {
            setError("CISO: the header can't be read");
            return nullptr;
        }
        const uint32_t size = le32(head.data() + 4);
        if (size == 0 || size > (64u << 20)) {
            setError("CISO: a block size of %u", size);
            return nullptr;
        }
        auto blob = std::unique_ptr<CisoBlob>(new CisoBlob(std::move(source)));
        blob->format = NOD_FORMAT_CISO;
        blob->blockSize = size;
        uint64_t stored = 0;
        uint64_t last = 0;
        for (size_t i = 0; i < kHeader - 8; i++) {
            if (head[8 + i] != 0) {
                blob->mOffsets.push_back(kHeader + stored * size);
                stored++;
                last = i + 1;
            } else {
                blob->mOffsets.push_back(UINT64_MAX);
            }
        }
        blob->mOffsets.resize(last);
        // (CISO keeps no disc size and drops trailing empty blocks: a GameCube disc's own size, at least)
        blob->discSize = std::max<uint64_t>(last * size, kGameCubeDiscSize);
        return blob;
    }

private:
    using BlockBlob::BlockBlob;
    std::vector<uint64_t> mOffsets; // per block, UINT64_MAX: not stored

    bool decode(uint64_t index, std::vector<uint8_t>& out) override {
        if (index >= mOffsets.size() || mOffsets[index] == UINT64_MAX) {
            return true; // (zeros)
        }
        if (!mSource->read(mOffsets[index], out.data(), blockSize)) {
            setError("CISO: block %llu can't be read", (unsigned long long)index);
            return false;
        }
        return true;
    }
};

class GczBlob final : public BlockBlob {
public:
    static constexpr uint32_t kMagic = 0xB10BC001u;

    static std::unique_ptr<Blob> open(std::unique_ptr<Source> source) {
        uint8_t head[32];
        if (!source->read(0, head, sizeof(head)) || le32(head) != kMagic) {
            setError("GCZ: not a GCZ header");
            return nullptr;
        }
        const uint64_t compressedSize = le64(head + 8);
        const uint64_t dataSize = le64(head + 16);
        const uint32_t size = le32(head + 24);
        const uint32_t blocks = le32(head + 28);
        if (size == 0 || size > (64u << 20) || blocks == 0 || uint64_t(blocks) * size < dataSize) {
            setError("GCZ: %u blocks of %u bytes", blocks, size);
            return nullptr;
        }
        auto blob = std::unique_ptr<GczBlob>(new GczBlob(std::move(source)));
        blob->format = NOD_FORMAT_GCZ;
        blob->compression = NOD_COMPRESSION_KIND_DEFLATE;
        blob->blockSize = size;
        blob->discSize = dataSize;
        std::vector<uint8_t> table(size_t(blocks) * 8);
        if (!blob->mSource->read(sizeof(head), table.data(), table.size())) {
            setError("GCZ: the block table can't be read");
            return nullptr;
        }
        blob->mPointers.resize(blocks);
        for (uint32_t i = 0; i < blocks; i++) {
            blob->mPointers[i] = le64(table.data() + size_t(i) * 8);
        }
        blob->mDataStart = sizeof(head) + uint64_t(blocks) * 12; // (the pointers, then a checksum a block)
        blob->mCompressedSize = compressedSize;
        return blob;
    }

private:
    using BlockBlob::BlockBlob;
    static constexpr uint64_t kUncompressed = 1ull << 63;
    std::vector<uint64_t> mPointers;
    uint64_t mDataStart = 0;
    uint64_t mCompressedSize = 0;
    std::vector<uint8_t> mPacked;

    bool decode(uint64_t index, std::vector<uint8_t>& out) override {
        if (index >= mPointers.size()) {
            return true;
        }
        const uint64_t start = mPointers[index] & ~kUncompressed;
        const uint64_t end =
            index + 1 < mPointers.size() ? mPointers[index + 1] & ~kUncompressed : mCompressedSize;
        if (end < start || end - start > uint64_t(blockSize) + (1u << 16)) {
            setError("GCZ: block %llu's size is wrong", (unsigned long long)index);
            return false;
        }
        const size_t stored = size_t(end - start);
        if ((mPointers[index] & kUncompressed) != 0) {
            return mSource->read(mDataStart + start, out.data(), std::min<size_t>(stored, blockSize));
        }
        mPacked.resize(stored);
        if (!mSource->read(mDataStart + start, mPacked.data(), stored)) {
            setError("GCZ: block %llu can't be read", (unsigned long long)index);
            return false;
        }
        uLongf outLen = blockSize;
        if (uncompress(out.data(), &outLen, mPacked.data(), uLong(stored)) != Z_OK) {
            setError("GCZ: block %llu doesn't decompress", (unsigned long long)index);
            return false;
        }
        return true;
    }
};

// Dolphin's lagged Fibonacci generator: the junk data GameCube and Wii discs are padded with, from a 17-word
// seed. Kept as Dolphin keeps it (each word already in its output form), the bytes taken big-endian.
class JunkGenerator {
public:
    static constexpr size_t kK = 521, kJ = 32, kSeed = 17;

    void seed(const uint8_t* seed) {
        for (size_t i = 0; i < kSeed; i++) {
            mBuffer[i] = be32(seed + i * 4);
        }
        for (size_t i = kSeed; i < kK; i++) {
            mBuffer[i] = (mBuffer[i - 17] << 23) ^ (mBuffer[i - 16] >> 9) ^ mBuffer[i - 1];
        }
        for (uint32_t& x : mBuffer) {
            x = (x & 0xFF00FFFFu) | ((x >> 2) & 0x00FF0000u);
        }
        mPosition = 0;
        for (int i = 0; i < 4; i++) {
            step();
        }
    }
    void skip(size_t count) {
        mPosition += count;
        while (mPosition >= kK * 4) {
            step();
            mPosition -= kK * 4;
        }
    }
    void bytes(uint8_t* out, size_t count) {
        while (count > 0) {
            const uint32_t word = mBuffer[mPosition / 4];
            *out++ = uint8_t(word >> (24 - 8 * (mPosition % 4)));
            count--;
            if (++mPosition == kK * 4) {
                step();
                mPosition = 0;
            }
        }
    }

private:
    std::array<uint32_t, kK> mBuffer{};
    size_t mPosition = 0;

    void step() {
        for (size_t i = 0; i < kJ; i++) {
            mBuffer[i] ^= mBuffer[i + kK - kJ];
        }
        for (size_t i = kJ; i < kK; i++) {
            mBuffer[i] ^= mBuffer[i - kJ];
        }
    }
};

class RvzBlob final : public BlockBlob {
public:
    static std::unique_ptr<Blob> open(std::unique_ptr<Source> source) {
        uint8_t h1[0x48];
        if (!source->read(0, h1, sizeof(h1))) {
            setError("RVZ: the header can't be read");
            return nullptr;
        }
        const uint32_t h2Size = be32(h1 + 0x0C);
        if (h2Size < 0xDC || h2Size > 0x10000) {
            setError("RVZ: a second header of %u bytes", h2Size);
            return nullptr;
        }
        std::vector<uint8_t> h2(h2Size);
        if (!source->read(sizeof(h1), h2.data(), h2.size())) {
            setError("RVZ: the second header can't be read");
            return nullptr;
        }
        const uint32_t discType = be32(h2.data() + 0x00);
        const uint32_t method = be32(h2.data() + 0x04);
        if (discType != 1) {
            setError("RVZ: a Wii disc image (only GameCube discs are read here)");
            return nullptr;
        }
        auto blob = std::unique_ptr<RvzBlob>(new RvzBlob(std::move(source)));
        blob->format = NOD_FORMAT_RVZ;
        blob->discSize = be64(h1 + 0x24);
        blob->level = int16_t(int32_t(be32(h2.data() + 0x08)));
        blob->blockSize = be32(h2.data() + 0x0C);
        std::memcpy(blob->mHead.data(), h2.data() + 0x10, blob->mHead.size());
        switch (method) {
        case 0:
            blob->compression = NOD_COMPRESSION_KIND_NONE;
            break;
        case 5:
            blob->compression = NOD_COMPRESSION_KIND_ZSTANDARD;
            break;
        default:
            setError("RVZ: compression %u (bzip2 or LZMA) isn't supported on Switch; convert the image with "
                     "Dolphin to RVZ with Zstandard, or to ISO",
                     method);
            return nullptr;
        }
        if (blob->blockSize < 0x8000 || blob->blockSize > (2u << 20)) {
            setError("RVZ: a block size of %u", blob->blockSize);
            return nullptr;
        }
        const uint32_t rawCount = be32(h2.data() + 0xB4);
        const uint64_t rawOff = be64(h2.data() + 0xB8);
        const uint32_t rawSize = be32(h2.data() + 0xC0);
        const uint32_t groupCount = be32(h2.data() + 0xC4);
        const uint64_t groupOff = be64(h2.data() + 0xC8);
        const uint32_t groupSize = be32(h2.data() + 0xD0);
        std::vector<uint8_t> raw, groups;
        if (!blob->table(rawOff, rawSize, size_t(rawCount) * 24, raw) ||
            !blob->table(groupOff, groupSize, size_t(groupCount) * 12, groups)) {
            return nullptr;
        }
        for (uint32_t i = 0; i < rawCount; i++) {
            const uint8_t* e = raw.data() + size_t(i) * 24;
            Region r;
            r.offset = be64(e);
            r.size = be64(e + 8);
            r.firstGroup = be32(e + 16);
            r.groupCount = be32(e + 20);
            // (each region starts on the 0x8000-byte boundary at or before its offset, its groups from there)
            const uint64_t skipped = r.offset % 0x8000;
            r.offset -= skipped;
            r.size += skipped;
            if (uint64_t(r.firstGroup) + r.groupCount > groupCount) {
                setError("RVZ: a region's groups are past the table");
                return nullptr;
            }
            blob->mRegions.push_back(r);
        }
        blob->mGroups.resize(groupCount);
        for (uint32_t i = 0; i < groupCount; i++) {
            const uint8_t* e = groups.data() + size_t(i) * 12;
            blob->mGroups[i] = Group{uint64_t(be32(e)) << 2, be32(e + 4), be32(e + 8)};
        }
        return blob;
    }

    bool read(uint64_t off, uint8_t* out, size_t len) override {
        // the first 0x80 bytes are in the header (the regions start after them)
        while (len > 0 && off < mHead.size()) {
            const size_t n = std::min<size_t>(len, size_t(mHead.size() - off));
            std::memcpy(out, mHead.data() + off, n);
            out += n;
            off += n;
            len -= n;
        }
        // whole blocks (a region's groups) by the disc's offset; what no region covers is zeros
        while (len > 0) {
            const Region* region = nullptr;
            for (const Region& r : mRegions) {
                if (off >= r.offset && off < r.offset + r.size) {
                    region = &r;
                    break;
                }
            }
            if (region == nullptr) {
                // up to the next region, as zeros
                uint64_t next = UINT64_MAX;
                for (const Region& r : mRegions) {
                    if (r.offset > off) {
                        next = std::min(next, r.offset);
                    }
                }
                const size_t n = size_t(std::min<uint64_t>(len, next - off));
                std::memset(out, 0, n);
                out += n;
                off += n;
                len -= n;
                continue;
            }
            const uint64_t within = off - region->offset;
            const uint64_t group = within / blockSize;
            const size_t at = size_t(within % blockSize);
            const size_t n = size_t(std::min<uint64_t>({uint64_t(len), uint64_t(blockSize - at), region->size - within}));
            if (group >= region->groupCount) {
                std::memset(out, 0, n); // (past the region's stored groups)
            } else {
                mRegion = region;
                if (!BlockBlob::read(blockKey(*region, group) * blockSize + at, out, n)) {
                    return false;
                }
            }
            out += n;
            off += n;
            len -= n;
        }
        return true;
    }

private:
    using BlockBlob::BlockBlob;
    struct Region {
        uint64_t offset = 0, size = 0;
        uint32_t firstGroup = 0, groupCount = 0;
    };
    struct Group {
        uint64_t offset;
        uint32_t size; // the top bit: compressed
        uint32_t packedSize;
    };
    std::array<uint8_t, 0x80> mHead{};
    std::vector<Region> mRegions;
    std::vector<Group> mGroups;
    const Region* mRegion = nullptr; // the region of the block being decoded
    std::vector<uint8_t> mStored, mUnpacked;
    JunkGenerator mJunk;

    // the cache's key for a region's group: the group's own index in the group table
    static uint64_t blockKey(const Region& region, uint64_t group) { return region.firstGroup + group; }

    // a table (the raw data or the group table), decompressed as the groups are
    bool table(uint64_t off, uint32_t stored, size_t size, std::vector<uint8_t>& out) {
        std::vector<uint8_t> data(stored);
        if (!mSource->read(off, data.data(), data.size())) {
            setError("RVZ: a table can't be read");
            return false;
        }
        if (compression == NOD_COMPRESSION_KIND_NONE) {
            if (data.size() < size) {
                setError("RVZ: a table is short");
                return false;
            }
            out = std::move(data);
            return true;
        }
        out.assign(size, 0);
        const size_t got = ZSTD_decompress(out.data(), out.size(), data.data(), data.size());
        if (ZSTD_isError(got) || got != size) {
            setError("RVZ: a table doesn't decompress");
            return false;
        }
        return true;
    }

    bool decode(uint64_t key, std::vector<uint8_t>& out) override {
        const Region& region = *mRegion;
        const uint64_t group = key - region.firstGroup;
        // this group's bytes on the disc
        const uint64_t start = region.offset + group * blockSize;
        const size_t length = size_t(std::min<uint64_t>(blockSize, region.offset + region.size - start));
        const Group& g = mGroups[size_t(key)];
        const uint32_t storedSize = g.size & 0x7FFFFFFFu;
        if (storedSize == 0) {
            return true; // (all zeros)
        }
        mStored.resize(storedSize);
        if (!mSource->read(g.offset, mStored.data(), storedSize)) {
            setError("RVZ: group %llu can't be read", (unsigned long long)key);
            return false;
        }
        const std::vector<uint8_t>* data = &mStored;
        if ((g.size & 0x80000000u) != 0) {
            const size_t want = g.packedSize != 0 ? g.packedSize : length;
            mUnpacked.assign(want, 0);
            const size_t got = ZSTD_decompress(mUnpacked.data(), mUnpacked.size(), mStored.data(), mStored.size());
            if (ZSTD_isError(got) || got != want) {
                setError("RVZ: group %llu doesn't decompress", (unsigned long long)key);
                return false;
            }
            data = &mUnpacked;
        }
        if (g.packedSize == 0) {
            std::memcpy(out.data(), data->data(), std::min(length, data->size()));
            return true;
        }
        return unpack(*data, start, out.data(), length, key);
    }

    // a packed group: runs of literal bytes and of junk data, each after a big-endian size (top bit: junk, its
    // 68-byte seed next), the junk generator advanced to the run's place in its 0x8000-byte block
    bool unpack(const std::vector<uint8_t>& in, uint64_t discOffset, uint8_t* out, size_t length, uint64_t key) {
        size_t at = 0, done = 0;
        while (done < length) {
            if (at + 4 > in.size()) {
                setError("RVZ: group %llu's packed data ends early", (unsigned long long)key);
                return false;
            }
            const uint32_t word = be32(in.data() + at);
            at += 4;
            const size_t size = std::min<size_t>(word & 0x7FFFFFFFu, length - done);
            if ((word & 0x80000000u) != 0) {
                if (at + JunkGenerator::kSeed * 4 > in.size()) {
                    setError("RVZ: group %llu's junk seed is cut", (unsigned long long)key);
                    return false;
                }
                mJunk.seed(in.data() + at);
                at += JunkGenerator::kSeed * 4;
                mJunk.skip(size_t((discOffset + done) % 0x8000));
                mJunk.bytes(out + done, size);
            } else {
                if (at + size > in.size()) {
                    setError("RVZ: group %llu's packed data ends early", (unsigned long long)key);
                    return false;
                }
                std::memcpy(out + done, in.data() + at, size);
                at += size;
            }
            done += size;
        }
        return true;
    }
};

std::unique_ptr<Blob> openBlob(std::unique_ptr<Source> source) {
    uint8_t magic[0x20]{};
    if (source->length < sizeof(magic) || !source->read(0, magic, sizeof(magic))) {
        setError("the disc image is too short or can't be read");
        return nullptr;
    }
    if (std::memcmp(magic, "CISO", 4) == 0) {
        return CisoBlob::open(std::move(source));
    }
    if (le32(magic) == GczBlob::kMagic) {
        return GczBlob::open(std::move(source));
    }
    if (std::memcmp(magic, "RVZ\x01", 4) == 0) {
        return RvzBlob::open(std::move(source));
    }
    if (std::memcmp(magic, "WIA\x01", 4) == 0) {
        setError("WIA images aren't supported on Switch: convert it with Dolphin to RVZ or ISO");
        return nullptr;
    }
    if (std::memcmp(magic, "WBFS", 4) == 0 || std::memcmp(magic, "EGGS", 4) == 0 || be32(magic) == 0xAE0F38A2u) {
        setError("WBFS, NFS and TGC images aren't supported on Switch: convert it with Dolphin to RVZ or ISO");
        return nullptr;
    }
    return std::make_unique<IsoBlob>(std::move(source));
}

// --- handles ----------------------------------------------------------------------------------------------------

constexpr uint32_t kGcnMagic = 0xC2339F3Du;
constexpr uint32_t kWiiMagic = 0x5D1C9EA3u;

struct Disc {
    std::mutex lock;
    std::unique_ptr<Blob> blob;
    NodDiscHeader header{};

    bool read(uint64_t off, void* out, size_t len) {
        std::lock_guard guard{lock};
        return blob->read(off, static_cast<uint8_t*>(out), len);
    }
};

struct FstNode {
    bool dir;
    uint32_t nameOffset;
    uint32_t offset; // a file's place on the disc; a directory's parent
    uint32_t length; // a file's size; a directory's end
};

struct Partition {
    std::shared_ptr<Disc> disc;
    std::vector<uint8_t> boot, bi2, apploader, dol, fst;
    std::vector<FstNode> nodes;
    const char* names = nullptr;
    size_t namesSize = 0;

    const char* name(const FstNode& node) const {
        return node.nameOffset < namesSize ? names + node.nameOffset : "<invalid>";
    }
};

struct File {
    std::shared_ptr<Disc> disc;
    uint64_t start = 0;
    uint64_t size = 0;
    uint64_t position = 0;
};

enum class Kind { Disc, Partition, File };

} // namespace

struct NodHandle {
    Kind kind;
    std::shared_ptr<Disc> disc;
    std::shared_ptr<Partition> partition;
    File file;
};

namespace {

bool readBlob(Disc& disc, uint64_t off, size_t len, std::vector<uint8_t>& out, const char* what) {
    out.resize(len);
    if (!disc.read(off, out.data(), len)) {
        setError("%s can't be read (at 0x%llx)", what, (unsigned long long)off);
        return false;
    }
    return true;
}

// the DOL's size from its header: the furthest of its sections' ends
uint32_t dolSize(const uint8_t* head) {
    uint32_t end = 0x100;
    for (int i = 0; i < 18; i++) {
        const uint32_t off = be32(head + i * 4);
        const uint32_t size = be32(head + 0x90 + i * 4);
        if (off != 0 && size != 0) {
            end = std::max(end, off + size);
        }
    }
    return end;
}

std::shared_ptr<Partition> openPartition(const std::shared_ptr<Disc>& disc) {
    auto p = std::make_shared<Partition>();
    p->disc = disc;
    if (!readBlob(*disc, 0, 0x440, p->boot, "boot.bin") || !readBlob(*disc, 0x440, 0x2000, p->bi2, "bi2.bin")) {
        return nullptr;
    }
    uint8_t loader[0x20];
    if (!disc->read(0x2440, loader, sizeof(loader))) {
        setError("the apploader can't be read");
        return nullptr;
    }
    const uint32_t loaderSize = 0x20 + be32(loader + 0x14) + be32(loader + 0x18);
    const uint32_t dolOff = be32(p->boot.data() + 0x420);
    const uint32_t fstOff = be32(p->boot.data() + 0x424);
    const uint32_t fstSize = be32(p->boot.data() + 0x428);
    if (loaderSize > (16u << 20) || fstSize < 12 || fstSize > (64u << 20)) {
        setError("the disc's header is damaged (apploader %u bytes, file table %u bytes)", loaderSize, fstSize);
        return nullptr;
    }
    uint8_t dolHead[0x100];
    if (!readBlob(*disc, 0x2440, loaderSize, p->apploader, "the apploader") || !disc->read(dolOff, dolHead, sizeof(dolHead)) ||
        !readBlob(*disc, dolOff, dolSize(dolHead), p->dol, "the DOL") ||
        !readBlob(*disc, fstOff, fstSize, p->fst, "the file table")) {
        return nullptr;
    }
    // the file table: 12-byte nodes (the root's length is their count), then their names
    const uint8_t* f = p->fst.data();
    const uint32_t count = be32(f + 8);
    if (count == 0 || uint64_t(count) * 12 > fstSize) {
        setError("the disc's file table is damaged (%u entries in %u bytes)", count, fstSize);
        return nullptr;
    }
    p->nodes.resize(count);
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = f + size_t(i) * 12;
        const uint32_t word = be32(e);
        p->nodes[i] = FstNode{(word >> 24) != 0, word & 0xFFFFFFu, be32(e + 4), be32(e + 8)};
    }
    p->namesSize = fstSize - size_t(count) * 12;
    // (the names must end inside the table: a last NUL makes every one end)
    p->fst.push_back(0);
    p->names = reinterpret_cast<const char*>(p->fst.data()) + size_t(count) * 12;
    return p;
}

int64_t fileRead(File& file, uint8_t* buf, size_t len) {
    if (file.position >= file.size || len == 0) {
        return 0;
    }
    const size_t n = size_t(std::min<uint64_t>(len, file.size - file.position));
    if (!file.disc->read(file.start + file.position, buf, n)) {
        return -1;
    }
    file.position += n;
    return int64_t(n);
}

bool namesEqual(const char* a, const char* b, size_t bLen) {
    for (size_t i = 0; i < bLen; i++) {
        if (a[i] == '\0' || std::tolower(uint8_t(a[i])) != std::tolower(uint8_t(b[i]))) {
            return false;
        }
    }
    return a[bLen] == '\0';
}

struct FileSource {
    std::FILE* file;
    std::mutex lock;
};

int64_t fileReadAt(void* user, uint64_t offset, void* out, size_t len) {
    auto* f = static_cast<FileSource*>(user);
    std::lock_guard guard{f->lock};
    if (fseeko(f->file, off_t(offset), SEEK_SET) != 0) {
        return -1;
    }
    const size_t got = std::fread(out, 1, len, f->file);
    return got == 0 && std::ferror(f->file) ? -1 : int64_t(got);
}

int64_t fileLength(void* user) {
    auto* f = static_cast<FileSource*>(user);
    std::lock_guard guard{f->lock};
    if (fseeko(f->file, 0, SEEK_END) != 0) {
        return -1;
    }
    return int64_t(ftello(f->file));
}

void fileClose(void* user) {
    auto* f = static_cast<FileSource*>(user);
    std::fclose(f->file);
    delete f;
}

} // namespace

extern "C" {

const char* nod_error_message(void) {
    std::lock_guard lock{sErrorLock};
    return sHasError ? sError : nullptr;
}

enum NodResult nod_disc_open_stream(const struct NodDiscStream* stream, const struct NodDiscOptions* options,
                                    struct NodHandle** out) {
    (void)options; // (no preloader threads: reads are synchronous, under the disc's lock)
    clearError();
    if (stream == nullptr || out == nullptr || stream->read_at == nullptr || stream->stream_len == nullptr) {
        setError("null stream");
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    *out = nullptr;
    auto source = std::make_unique<Source>();
    source->stream = *stream;
    const int64_t length = stream->stream_len(stream->user_data);
    if (length <= 0) {
        setError("the disc image is empty or can't be read");
        return NOD_RESULT_ERR_IO;
    }
    source->length = uint64_t(length);
    auto disc = std::make_shared<Disc>();
    disc->blob = openBlob(std::move(source));
    if (disc->blob == nullptr) {
        return NOD_RESULT_ERR_FORMAT;
    }
    if (!disc->read(0, &disc->header, sizeof(disc->header))) {
        setError("the disc's header can't be read");
        return NOD_RESULT_ERR_IO;
    }
    if (be32(disc->header.wii_magic) == kWiiMagic) {
        setError("a Wii disc image: only GameCube discs are read on Switch");
        return NOD_RESULT_ERR_FORMAT;
    }
    if (be32(disc->header.gcn_magic) != kGcnMagic) {
        setError("not a GameCube disc image");
        return NOD_RESULT_ERR_FORMAT;
    }
    *out = new NodHandle{Kind::Disc, std::move(disc), nullptr, {}};
    return NOD_RESULT_OK;
}

enum NodResult nod_disc_open(const char* path, const struct NodDiscOptions* options, struct NodHandle** out) {
    clearError();
    if (path == nullptr || out == nullptr) {
        setError("null argument");
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    std::FILE* file = std::fopen(path, "rb");
    if (file == nullptr) {
        setError("%s can't be opened", path);
        return NOD_RESULT_ERR_IO;
    }
    auto* source = new FileSource{file, {}};
    const NodDiscStream stream{source, fileReadAt, fileLength, fileClose};
    // (the source is closed with the disc, or by the open itself when it fails)
    return nod_disc_open_stream(&stream, options, out);
}

enum NodResult nod_disc_open_partition(struct NodHandle* disc, uint32_t index, const struct NodPartitionOptions* options,
                                       struct NodHandle** out) {
    (void)options;
    clearError();
    if (disc == nullptr || disc->kind != Kind::Disc || out == nullptr) {
        setError("handle is not a disc");
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    *out = nullptr;
    if (index != 0) {
        setError("a GameCube disc has one partition (index 0)");
        return NOD_RESULT_ERR_NOT_FOUND;
    }
    auto partition = openPartition(disc->disc);
    if (partition == nullptr) {
        return NOD_RESULT_ERR_FORMAT;
    }
    *out = new NodHandle{Kind::Partition, disc->disc, std::move(partition), {}};
    return NOD_RESULT_OK;
}

enum NodResult nod_disc_open_partition_kind(struct NodHandle* disc, uint32_t kind,
                                            const struct NodPartitionOptions* options, struct NodHandle** out) {
    if (kind != NOD_PARTITION_KIND_DATA) {
        clearError();
        setError("a GameCube disc has only a data partition");
        if (out != nullptr) {
            *out = nullptr;
        }
        return NOD_RESULT_ERR_NOT_FOUND;
    }
    return nod_disc_open_partition(disc, 0, options, out);
}

enum NodResult nod_partition_open_file(struct NodHandle* partition, uint32_t fst_index, struct NodHandle** out) {
    clearError();
    if (partition == nullptr || partition->kind != Kind::Partition || out == nullptr) {
        setError("handle is not a partition");
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    *out = nullptr;
    const Partition& p = *partition->partition;
    if (fst_index == 0 || fst_index >= p.nodes.size() || p.nodes[fst_index].dir) {
        setError("file table entry %u is not a file", fst_index);
        return NOD_RESULT_ERR_NOT_FOUND;
    }
    const FstNode& node = p.nodes[fst_index];
    auto* handle = new NodHandle{Kind::File, partition->disc, nullptr, {}};
    handle->file.disc = partition->disc;
    handle->file.start = node.offset;
    handle->file.size = node.length;
    *out = handle;
    return NOD_RESULT_OK;
}

void nod_free(struct NodHandle* handle) { delete handle; }

int64_t nod_read(struct NodHandle* handle, uint8_t* buf, size_t len) {
    if (handle == nullptr || buf == nullptr) {
        return -1;
    }
    switch (handle->kind) {
    case Kind::File:
        return fileRead(handle->file, buf, len);
    case Kind::Disc: {
        // the disc's own bytes, as a stream from its start
        File& f = handle->file;
        if (f.disc == nullptr) {
            f.disc = handle->disc;
            f.size = handle->disc->blob->discSize;
        }
        return fileRead(f, buf, len);
    }
    default:
        setError("a partition can't be read as a stream");
        return -1;
    }
}

int64_t nod_seek(struct NodHandle* handle, int64_t offset, int32_t whence) {
    if (handle == nullptr || handle->kind == Kind::Partition) {
        return -1;
    }
    File& f = handle->file;
    if (handle->kind == Kind::Disc && f.disc == nullptr) {
        f.disc = handle->disc;
        f.size = handle->disc->blob->discSize;
    }
    int64_t base = 0;
    switch (whence) {
    case 0:
        base = 0;
        break;
    case 1:
        base = int64_t(f.position);
        break;
    case 2:
        base = int64_t(f.size);
        break;
    default:
        return -1;
    }
    if (base + offset < 0) {
        return -1;
    }
    f.position = uint64_t(base + offset);
    return int64_t(f.position);
}

enum NodResult nod_disc_header(const struct NodHandle* disc, struct NodDiscHeader* out) {
    if (disc == nullptr || disc->kind != Kind::Disc || out == nullptr) {
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    *out = disc->disc->header;
    return NOD_RESULT_OK;
}

enum NodResult nod_disc_meta(const struct NodHandle* disc, struct NodDiscMeta* out) {
    if (disc == nullptr || disc->kind != Kind::Disc || out == nullptr) {
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    const Blob& b = *disc->disc->blob;
    *out = NodDiscMeta{};
    out->format = b.format;
    out->compression = NodCompression{b.compression, b.level};
    out->block_size = b.blockSize;
    out->decrypted = true;
    out->lossless = true;
    out->disc_size = b.discSize;
    return NOD_RESULT_OK;
}

uint64_t nod_disc_size(const struct NodHandle* disc) {
    return disc != nullptr && disc->kind == Kind::Disc ? disc->disc->blob->discSize : 0;
}

size_t nod_disc_partitions(const struct NodHandle* disc, struct NodPartitionInfo* out, size_t cap) {
    if (disc == nullptr || disc->kind != Kind::Disc) {
        return 0;
    }
    if (out != nullptr && cap > 0) {
        out[0] = NodPartitionInfo{0, NOD_PARTITION_KIND_DATA, disc->disc->blob->discSize};
    }
    return 1;
}

bool nod_partition_is_wii(const struct NodHandle* partition) {
    (void)partition;
    return false;
}

enum NodResult nod_partition_meta(const struct NodHandle* partition, struct NodPartitionMeta* out) {
    if (partition == nullptr || partition->kind != Kind::Partition || out == nullptr) {
        return NOD_RESULT_ERR_INVALID_HANDLE;
    }
    const Partition& p = *partition->partition;
    *out = NodPartitionMeta{};
    out->raw_boot = NodBlob{p.boot.data(), p.boot.size()};
    out->raw_bi2 = NodBlob{p.bi2.data(), p.bi2.size()};
    out->raw_apploader = NodBlob{p.apploader.data(), p.apploader.size()};
    out->raw_dol = NodBlob{p.dol.data(), p.dol.size()};
    out->raw_fst = NodBlob{p.fst.data(), p.fst.size() - 1}; // (without the NUL added after the names)
    return NOD_RESULT_OK;
}

uint32_t nod_partition_find_file(const struct NodHandle* partition, const char* path, enum NodNodeKind* out_kind,
                                 uint32_t* out_length) {
    if (partition == nullptr || partition->kind != Kind::Partition || path == nullptr) {
        return NOD_FST_STOP;
    }
    const Partition& p = *partition->partition;
    uint32_t dir = 0;
    uint32_t found = 0;
    while (*path == '/') {
        path++;
    }
    while (*path != '\0') {
        const char* end = std::strchr(path, '/');
        const size_t len = end != nullptr ? size_t(end - path) : std::strlen(path);
        // the directory's children: from the one after it to its end, skipping each subdirectory's own
        found = 0;
        for (uint32_t i = dir + 1; i < p.nodes[dir].length && i < p.nodes.size();) {
            if (namesEqual(p.name(p.nodes[i]), path, len)) {
                found = i;
                break;
            }
            i = p.nodes[i].dir ? std::max(p.nodes[i].length, i + 1) : i + 1;
        }
        if (found == 0) {
            return NOD_FST_STOP;
        }
        path += len;
        while (*path == '/') {
            path++;
        }
        if (*path != '\0') {
            if (!p.nodes[found].dir) {
                return NOD_FST_STOP;
            }
            dir = found;
        }
    }
    if (found == 0) {
        return NOD_FST_STOP;
    }
    if (out_kind != nullptr) {
        *out_kind = p.nodes[found].dir ? NOD_NODE_KIND_DIRECTORY : NOD_NODE_KIND_FILE;
    }
    if (out_length != nullptr) {
        *out_length = p.nodes[found].length;
    }
    return found;
}

void nod_partition_iterate_fst(const struct NodHandle* partition, NodFstCallback callback, void* user_data) {
    if (partition == nullptr || partition->kind != Kind::Partition || callback == nullptr) {
        return;
    }
    const Partition& p = *partition->partition;
    // from the node after the root, as nod does; a directory's "size" is its end
    uint32_t index = 1;
    while (index < p.nodes.size()) {
        const FstNode& node = p.nodes[index];
        index = callback(index, node.dir ? NOD_NODE_KIND_DIRECTORY : NOD_NODE_KIND_FILE, p.name(node), node.length,
                         user_data);
    }
}

} // extern "C"
