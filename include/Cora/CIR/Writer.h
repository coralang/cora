/**
 * @file Writer.h
 * @brief Declares serialization of a chunked CIR `Module` to disk.
 */
#ifndef CORA_CIR_WRITER_H
#define CORA_CIR_WRITER_H

// Disk image layout (all integers little-endian):
//
//   Header (52 bytes):
//     magic "CORA" (4)   version=1 (4)   kind=0 (4)   flags=0 (4)
//     payload_len (4)    digest BLAKE3(payload) (32)
//
//   The design text lists an eight-byte payload length, but a 52-byte header
//   with a 32-byte digest can only fit a 32-bit length. Payloads are already
//   indexed by 32-bit counts, so the length is stored as one `u32`.
//
//   Payload:
//     line_starts:   u32 count, then u32 × count
//     imports:       u32 count, then per import u32 length + bytes
//     decls:         u32 count, then DeclRecord × count,
//                    then u32 name_pool_len + name_pool bytes
//     chunks:        u32 count, then ChunkHeader × count,
//                    then per chunk: ops, data, src, extra, strings
//
//   DeclRecord:
//     u32 name_off, u32 name_len, u8 kind, u8 is_export, u8 flags,
//     u8 reserved, u8 sig_hash[32], u8 body_hash[32], u32 chunk_index,
//     u32 owner_off, u32 owner_len
//     (flags bit 0 = has_receiver, bit 1 = is_extern)
//
//   ChunkHeader:
//     u32 decl_src_start, u32 n_op, u32 n_extra,
//     u32 strings_bytes_len, u32 strings_lengths_len
//
//   Chunk payload:
//     op[]      u8  × n_op
//     data[]    u32 × 2 × n_op
//     src[]     u32 × n_op
//     extra[]   u32 × n_extra
//     strings   u32 × strings_lengths_len, then u8 × strings_bytes_len
//
// No paths, file IDs, or timestamps are stored, so the same module always
// produces the same bytes.

#include <Cora/CIR/CIR.h>

#include <cstddef>
#include <ostream>
#include <vector>

namespace cora::cir {

/**
 * @brief Serializes a CIR module into the versioned little-endian image.
 *
 * The payload is assembled in memory and sealed with its fixed header,
 * including the BLAKE3 payload digest. The writer never mutates `module`.
 */
class Writer {
   public:
    /**
     * @brief Writes `module` to `os` as a complete image.
     *
     * @param[in] module Module to serialize.
     * @param[in,out] os Destination stream.
     * @throws std::runtime_error When the stream rejects a write.
     */
    static void write(const Module& module, std::ostream& os);

    /**
     * @brief Encodes `module` into `buffer`, replacing its contents.
     *
     * @param[in] module Module to serialize.
     * @param[out] buffer Destination bytes.
     */
    static void write(const Module& module, std::vector<std::byte>& buffer);
};

}  // namespace cora::cir

#endif  // CORA_CIR_WRITER_H
