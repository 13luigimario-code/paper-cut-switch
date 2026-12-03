/* The disc reader's interface on Nintendo Switch (port/switch/nod_switch.cpp).
 *
 * Aurora reads the disc through nod (github.com/encounter/nod, MIT/Apache-2.0), a Rust library. Horizon has no
 * Rust standard library to build it against, so the Switch build has a reader of its own in C++ with the same
 * C interface: the declarations below follow nod 2.0's C header (the subset Aurora and Paper Cut use, with the
 * same names, types and layouts), so lib/dolphin/dvd builds unchanged against it.
 *
 * GameCube discs only (Paper Mario: The Thousand-Year Door is one), as ISO/GCM, CISO, GCZ and RVZ
 * (uncompressed or Zstandard groups, with RVZ's packed junk data). Wii discs and WIA/WBFS/NFS/TGC images are
 * refused with a message saying so. */
#ifndef NOD_H
#define NOD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOD_MAGIC_EQ(lhs, rhs) ((lhs)[0] == (rhs)[0] && (lhs)[1] == (rhs)[1] && (lhs)[2] == (rhs)[2] && (lhs)[3] == (rhs)[3])

#define NOD_PARTITION_KIND_DATA 0
#define NOD_PARTITION_KIND_UPDATE 1
#define NOD_PARTITION_KIND_CHANNEL 2

#define NOD_FST_STOP UINT32_MAX

typedef enum NodResult {
    NOD_RESULT_OK,
    NOD_RESULT_ERR_IO,
    NOD_RESULT_ERR_FORMAT,
    NOD_RESULT_ERR_NOT_FOUND,
    NOD_RESULT_ERR_INVALID_HANDLE,
    NOD_RESULT_ERR_OTHER,
} NodResult;

typedef enum NodPartitionEncryption {
    NOD_PARTITION_ENCRYPTION_ORIGINAL,
    NOD_PARTITION_ENCRYPTION_FORCE_ENCRYPTED,
    NOD_PARTITION_ENCRYPTION_FORCE_DECRYPTED,
    NOD_PARTITION_ENCRYPTION_FORCE_DECRYPTED_NO_HASHES,
} NodPartitionEncryption;

typedef enum NodFormat {
    NOD_FORMAT_ISO,
    NOD_FORMAT_CISO,
    NOD_FORMAT_GCZ,
    NOD_FORMAT_NFS,
    NOD_FORMAT_RVZ,
    NOD_FORMAT_WBFS,
    NOD_FORMAT_WIA,
    NOD_FORMAT_TGC,
} NodFormat;

typedef enum NodCompressionKind {
    NOD_COMPRESSION_KIND_NONE,
    NOD_COMPRESSION_KIND_BZIP2,
    NOD_COMPRESSION_KIND_DEFLATE,
    NOD_COMPRESSION_KIND_LZMA,
    NOD_COMPRESSION_KIND_LZMA2,
    NOD_COMPRESSION_KIND_ZSTANDARD,
} NodCompressionKind;

typedef enum NodNodeKind {
    NOD_NODE_KIND_FILE,
    NOD_NODE_KIND_DIRECTORY,
} NodNodeKind;

typedef struct NodHandle NodHandle;

typedef struct NodDiscOptions {
    enum NodPartitionEncryption partition_encryption;
    uint32_t preloader_threads;
} NodDiscOptions;

typedef int64_t (*NodDiscStreamReadAtCallback)(void* user_data, uint64_t offset, void* out, size_t len);
typedef int64_t (*NodDiscStreamLenCallback)(void* user_data);
typedef void (*NodDiscStreamCloseCallback)(void* user_data);

typedef struct NodDiscStream {
    void* user_data;
    NodDiscStreamReadAtCallback read_at;
    NodDiscStreamLenCallback stream_len;
    NodDiscStreamCloseCallback close;
} NodDiscStream;

typedef struct NodPartitionOptions {
    bool validate_hashes;
} NodPartitionOptions;

/* the disc's first 0x400 bytes */
typedef struct NodDiscHeader {
    char game_id[6];
    uint8_t disc_num;
    uint8_t disc_version;
    uint8_t audio_streaming;
    uint8_t audio_stream_buf_size;
    uint8_t _pad1[14];
    uint8_t wii_magic[4];
    uint8_t gcn_magic[4];
    char game_title[64];
    uint8_t no_partition_hashes;
    uint8_t no_partition_encryption;
    uint8_t _pad2[926];
} NodDiscHeader;

typedef struct NodCompression {
    enum NodCompressionKind kind;
    int16_t level;
} NodCompression;

typedef struct NodDiscMeta {
    enum NodFormat format;
    struct NodCompression compression;
    uint32_t block_size;
    bool decrypted;
    bool needs_hash_recovery;
    bool lossless;
    uint64_t disc_size;
    uint32_t crc32;
    uint8_t md5[16];
    uint8_t sha1[20];
    uint64_t xxh64;
} NodDiscMeta;

typedef struct NodPartitionInfo {
    uint32_t index;
    uint32_t kind;
    uint64_t data_size;
} NodPartitionInfo;

typedef struct NodBlob {
    const uint8_t* data;
    size_t size;
} NodBlob;

typedef struct NodPartitionMeta {
    struct NodBlob raw_boot;
    struct NodBlob raw_bi2;
    struct NodBlob raw_apploader;
    struct NodBlob raw_dol;
    struct NodBlob raw_fst;
    struct NodBlob raw_ticket;
    struct NodBlob raw_tmd;
    struct NodBlob raw_cert_chain;
    struct NodBlob raw_h3_table;
} NodPartitionMeta;

/* (index, kind, name, size, user_data): a file's size, or a directory's end (the index after its last child).
 * Returns the next index to visit, or NOD_FST_STOP. */
typedef uint32_t (*NodFstCallback)(uint32_t, enum NodNodeKind, const char*, uint32_t, void*);

#ifdef __cplusplus
extern "C" {
#endif

/* the calling thread's last error, or NULL */
const char* nod_error_message(void);
enum NodResult nod_disc_open(const char* path, const struct NodDiscOptions* options, struct NodHandle** out);
enum NodResult nod_disc_open_stream(const struct NodDiscStream* stream, const struct NodDiscOptions* options,
                                    struct NodHandle** out);
/* GameCube: index 0, the whole disc */
enum NodResult nod_disc_open_partition(struct NodHandle* disc, uint32_t index, const struct NodPartitionOptions* options,
                                       struct NodHandle** out);
/* GameCube: NOD_PARTITION_KIND_DATA, the whole disc */
enum NodResult nod_disc_open_partition_kind(struct NodHandle* disc, uint32_t kind,
                                            const struct NodPartitionOptions* options, struct NodHandle** out);
enum NodResult nod_partition_open_file(struct NodHandle* partition, uint32_t fst_index, struct NodHandle** out);
/* any handle; NULL is a no-op. A partition must be freed before its disc. */
void nod_free(struct NodHandle* handle);
/* up to len bytes (fewer is not the end); 0 at the end, -1 on an error */
int64_t nod_read(struct NodHandle* handle, uint8_t* buf, size_t len);
/* whence 0 from the start, 1 from here, 2 from the end; the new position, or -1 */
int64_t nod_seek(struct NodHandle* handle, int64_t offset, int32_t whence);
enum NodResult nod_disc_header(const struct NodHandle* disc, struct NodDiscHeader* out);
enum NodResult nod_disc_meta(const struct NodHandle* disc, struct NodDiscMeta* out);
uint64_t nod_disc_size(const struct NodHandle* disc);
size_t nod_disc_partitions(const struct NodHandle* disc, struct NodPartitionInfo* out, size_t cap);
bool nod_partition_is_wii(const struct NodHandle* partition);
/* the blobs stay valid while the partition handle does */
enum NodResult nod_partition_meta(const struct NodHandle* partition, struct NodPartitionMeta* out);
uint32_t nod_partition_find_file(const struct NodHandle* partition, const char* path, enum NodNodeKind* out_kind,
                                 uint32_t* out_length);
void nod_partition_iterate_fst(const struct NodHandle* partition, NodFstCallback callback, void* user_data);

#ifdef __cplusplus
}
#endif
#endif /* NOD_H */
