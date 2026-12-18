/**
 * @file Writer.cpp
 * @brief Implements CIR `Module` serialization.
 *
 * The payload is built first so its BLAKE3 digest can be sealed into the
 * fixed 52-byte header. All fields are encoded explicitly in little-endian
 * order, making images portable across hosts.
 */

#include <Cora/CIR/Writer.h>
#include <Cora/Cache/Hash.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace cora::cir {
namespace {

/// @brief Serialized image magic, bytes `CORA`.
constexpr std::array<std::uint8_t, 4> c_magic = {'C', 'O', 'R', 'A'};
/// @brief Current serialization version.
constexpr std::uint32_t c_version = 1;
/// @brief Image kind for a chunked CIR module.
constexpr std::uint32_t c_kind = 0;
/// @brief Reserved flags word.
constexpr std::uint32_t c_flags = 0;
/// @brief Size of the fixed image header.
constexpr std::size_t c_header_size = 52;
/**
 * @brief Appends one byte to a byte buffer.
 *
 * @param[in,out] out Destination buffer.
 * @param[in] value Byte to append.
 */
void put_u8(std::vector<std::byte>& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

/**
 * @brief Appends a 32-bit little-endian word.
 *
 * @param[in,out] out Destination buffer.
 * @param[in] value Value to append.
 */
void put_u32(std::vector<std::byte>& out, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) {
        put_u8(out, static_cast<std::uint8_t>((value >> shift) & 0xFFu));
    }
}

/**
 * @brief Appends raw bytes.
 *
 * @param[in,out] out Destination buffer.
 * @param[in] data First byte; may be null when `size` is zero.
 * @param[in] size Number of bytes.
 */
void put_bytes(std::vector<std::byte>& out, const void* data,
               std::size_t size) {
    const auto* bytes = static_cast<const std::byte*>(data);
    if (size != 0) {
        out.insert(out.end(), bytes, bytes + size);
    }
}

/**
 * @brief Encodes one declaration record.
 *
 * @param[in,out] out Destination buffer.
 * @param[in] decl Declaration to encode.
 * @param[in] name_offset Offset of the declaration name in the name pool.
 * @param[in] owner_offset Offset of the owning type name in the name pool.
 */
void put_decl(std::vector<std::byte>& out, const Decl& decl,
              std::uint32_t name_offset, std::uint32_t owner_offset) {
    const std::size_t name_len = decl.name.size();
    const std::size_t owner_len = decl.owner.size();
    if (name_len > UINT32_MAX) {
        throw std::length_error("CIR declaration name is too long");
    }
    if (owner_len > UINT32_MAX) {
        throw std::length_error("CIR declaration owner is too long");
    }
    put_u32(out, name_offset);
    put_u32(out, static_cast<std::uint32_t>(name_len));
    put_u8(out, static_cast<std::uint8_t>(decl.kind));
    put_u8(out, decl.is_export ? 1 : 0);
    put_u8(out, static_cast<std::uint8_t>(
                    (decl.has_receiver ? 1U : 0U) |
                    (decl.is_extern ? 2U : 0U)));
    put_u8(out, 0);
    put_bytes(out, decl.sig_hash.data(), decl.sig_hash.size());
    put_bytes(out, decl.body_hash.data(), decl.body_hash.size());
    put_u32(out, decl.chunk_index);
    put_u32(out, owner_offset);
    put_u32(out, static_cast<std::uint32_t>(owner_len));
}

/**
 * @brief Encodes the header and payload into a complete image.
 *
 * @param[in] module Module to encode.
 * @return Complete image bytes.
 */
[[nodiscard]] std::vector<std::byte> encode(const Module& module) {
    std::vector<std::byte> payload;

    if (module.line_starts.size() > UINT32_MAX ||
        module.imports.size() > UINT32_MAX ||
        module.decls.size() > UINT32_MAX || module.chunks.size() > UINT32_MAX) {
        throw std::length_error("CIR module has too many entries");
    }

    // line_starts
    put_u32(payload, static_cast<std::uint32_t>(module.line_starts.size()));
    for (const std::uint32_t start : module.line_starts) {
        put_u32(payload, start);
    }

    // imports
    put_u32(payload, static_cast<std::uint32_t>(module.imports.size()));
    for (const Import& import : module.imports) {
        if (import.name.size() > UINT32_MAX) {
            throw std::length_error("CIR import name is too long");
        }
        put_u32(payload, static_cast<std::uint32_t>(import.name.size()));
        put_bytes(payload, import.name.data(), import.name.size());
    }

    // decls: fixed records followed by the name pool.
    std::vector<std::byte> names;
    std::vector<std::byte> records;
    for (const Decl& decl : module.decls) {
        if (names.size() > UINT32_MAX) {
            throw std::length_error("CIR declaration name pool is too large");
        }
        put_decl(records, decl, static_cast<std::uint32_t>(names.size()),
                 static_cast<std::uint32_t>(names.size() +
                                            decl.name.size()));
        put_bytes(names, decl.name.data(), decl.name.size());
        put_bytes(names, decl.owner.data(), decl.owner.size());
    }
    put_u32(payload, static_cast<std::uint32_t>(module.decls.size()));
    payload.insert(payload.end(), records.begin(), records.end());
    put_u32(payload, static_cast<std::uint32_t>(names.size()));
    payload.insert(payload.end(), names.begin(), names.end());

    // chunks: headers, then concatenated payloads.
    put_u32(payload, static_cast<std::uint32_t>(module.chunks.size()));
    for (const Chunk& chunk : module.chunks) {
        if (chunk.data.size() != chunk.op.size() ||
            chunk.src.size() != chunk.op.size()) {
            throw std::length_error("CIR chunk columns are inconsistent");
        }
        if (chunk.op.size() > UINT32_MAX || chunk.extra.size() > UINT32_MAX ||
            chunk.strings.bytes().size() > UINT32_MAX ||
            chunk.strings.lengths().size() > UINT32_MAX) {
            throw std::length_error("CIR chunk exceeds 32-bit limits");
        }
        put_u32(payload, chunk.decl_src_start);
        put_u32(payload, static_cast<std::uint32_t>(chunk.op.size()));
        put_u32(payload, static_cast<std::uint32_t>(chunk.extra.size()));
        put_u32(payload,
                static_cast<std::uint32_t>(chunk.strings.bytes().size()));
        put_u32(payload,
                static_cast<std::uint32_t>(chunk.strings.lengths().size()));
    }
    for (const Chunk& chunk : module.chunks) {
        for (const Op op : chunk.op) {
            put_u8(payload, static_cast<std::uint8_t>(op));
        }
        for (const InstData& data : chunk.data) {
            put_u32(payload, data.a);
            put_u32(payload, data.b);
        }
        for (const std::uint32_t src : chunk.src) {
            put_u32(payload, src);
        }
        for (const std::uint32_t word : chunk.extra) {
            put_u32(payload, word);
        }
        for (const std::uint32_t length : chunk.strings.lengths()) {
            put_u32(payload, length);
        }
        put_bytes(payload, chunk.strings.bytes().data(),
                  chunk.strings.bytes().size());
    }

    if (payload.size() > UINT32_MAX) {
        throw std::length_error("CIR payload exceeds 4 GiB");
    }

    const cache::Hash digest = cache::hash_bytes(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));

    std::vector<std::byte> image;
    image.reserve(c_header_size + payload.size());
    put_bytes(image, c_magic.data(), c_magic.size());
    put_u32(image, c_version);
    put_u32(image, c_kind);
    put_u32(image, c_flags);
    put_u32(image, static_cast<std::uint32_t>(payload.size()));
    put_bytes(image, digest.data(), digest.size());
    image.insert(image.end(), payload.begin(), payload.end());
    return image;
}

}  // namespace

void Writer::write(const Module& module, std::vector<std::byte>& buffer) {
    buffer = encode(module);
}

void Writer::write(const Module& module, std::ostream& os) {
    const std::vector<std::byte> image = encode(module);
    if (image.size() >
        static_cast<std::size_t>(std::numeric_limits<std::streamsize>::max())) {
        throw std::length_error("CIR image exceeds stream size limit");
    }
    os.write(reinterpret_cast<const char*>(image.data()),
             static_cast<std::streamsize>(image.size()));
    if (!os) {
        throw std::runtime_error("failed to write CIR image");
    }
}

}  // namespace cora::cir
