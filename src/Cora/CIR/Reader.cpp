/**
 * @file Reader.cpp
 * @brief Implements verification and decoding of CIR disk images.
 *
 * Decoding is bounds-checked at every section. The digest is verified before
 * any payload field is interpreted, so a damaged image is reported as a
 * single `std::runtime_error` and never partially decoded.
 */

#include <Cora/CIR/Reader.h>
#include <Cora/Cache/Hash.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <istream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace cora::cir {
namespace {

/// @brief Serialized image magic, bytes `CORA`.
constexpr std::array<std::uint8_t, 4> c_magic = {'C', 'O', 'R', 'A'};
/// @brief Supported serialization version.
constexpr std::uint32_t c_version = 1;
/// @brief Image kind for a chunked CIR module.
constexpr std::uint32_t c_kind = 0;
/// @brief Size of the fixed image header.
constexpr std::size_t c_header_size = 52;
/// @brief Encoded size of one declaration record.
constexpr std::size_t c_decl_record_size =
    4 + 4 + 1 + 1 + 1 + 1 + 32 + 32 + 4 + 4 + 4;
/// @brief Encoded size of one chunk header.
constexpr std::size_t c_chunk_header_size = 5 * sizeof(std::uint32_t);

/**
 * @brief Bounds-checked little-endian reader over one image.
 */
class ByteReader {
   public:
    /**
     * @brief Creates a reader over `[data, data + size)`.
     *
     * @param[in] data First byte.
     * @param[in] size Number of bytes.
     */
    ByteReader(const std::byte* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    /// @brief Returns the number of unread bytes.
    [[nodiscard]] std::size_t remaining() const noexcept {
        return size_ - position_;
    }

    /**
     * @brief Reads one byte.
     *
     * @return Decoded byte.
     * @throws std::runtime_error When the image is truncated.
     */
    std::uint8_t u8() {
        require(1);
        const auto value = std::to_integer<std::uint8_t>(data_[position_]);
        ++position_;
        return value;
    }

    /**
     * @brief Reads one 32-bit little-endian word.
     *
     * @return Decoded value.
     * @throws std::runtime_error When the image is truncated.
     */
    std::uint32_t u32() {
        require(4);
        std::uint32_t value = 0;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            value |= static_cast<std::uint32_t>(
                         std::to_integer<std::uint8_t>(data_[position_++]))
                     << shift;
        }
        return value;
    }

    /**
     * @brief Returns a view of the next `count` bytes without consuming them.
     *
     * @param[in] count Number of bytes.
     * @return Borrowed view into the image.
     * @throws std::runtime_error When fewer than `count` bytes remain.
     */
    [[nodiscard]] std::span<const std::byte> peek(std::size_t count) const {
        require(count);
        return std::span<const std::byte>{data_ + position_, count};
    }

    /**
     * @brief Consumes the next `count` bytes.
     *
     * @param[in] count Number of bytes.
     * @throws std::runtime_error When fewer than `count` bytes remain.
     */
    void skip(std::size_t count) {
        require(count);
        position_ += count;
    }

    /**
     * @brief Encodes the next `count` bytes as a string.
     *
     * @param[in] count Number of bytes.
     * @return Copied string.
     * @throws std::runtime_error When the image is truncated.
     */
    std::string string(std::size_t count) {
        const std::span<const std::byte> view = peek(count);
        std::string text;
        text.resize(count);
        if (count != 0) {
            std::memcpy(text.data(), view.data(), count);
        }
        skip(count);
        return text;
    }

    /**
     * @brief Copies the next `count` bytes into a byte vector.
     *
     * @param[in] count Number of bytes.
     * @return Copied bytes.
     * @throws std::runtime_error When the image is truncated.
     */
    std::vector<std::uint8_t> bytes(std::size_t count) {
        const std::span<const std::byte> view = peek(count);
        std::vector<std::uint8_t> out(count);
        if (count != 0) {
            std::memcpy(out.data(), view.data(), count);
        }
        skip(count);
        return out;
    }

    /**
     * @brief Ensures at least `count` bytes remain.
     *
     * @param[in] count Number of bytes required.
     * @throws std::runtime_error When fewer bytes remain.
     */
    void require(std::size_t count) const {
        if (count > remaining()) {
            throw std::runtime_error("truncated CIR image");
        }
    }

    /**
     * @brief Ensures a section count can be allocated from the remaining
     *        bytes.
     *
     * @param[in] count Number of entries.
     * @param[in] entry_size Minimum encoded bytes per entry.
     * @throws std::runtime_error When the count cannot fit.
     */
    void requireEntries(std::uint32_t count, std::size_t entry_size) const {
        if (entry_size != 0 &&
            static_cast<std::uint64_t>(count) >
                static_cast<std::uint64_t>(remaining()) / entry_size) {
            throw std::runtime_error("CIR section count exceeds image size");
        }
    }

   private:
    const std::byte* data_ = nullptr;  ///< Image bytes.
    std::size_t size_ = 0;             ///< Total image size.
    std::size_t position_ = 0;         ///< Read position.
};

/**
 * @brief Decoded chunk header.
 */
struct ChunkHeader {
    std::uint32_t decl_src_start = 0;
    std::uint32_t n_op = 0;
    std::uint32_t n_extra = 0;
    std::uint32_t strings_bytes_len = 0;
    std::uint32_t strings_lengths_len = 0;
};

/**
 * @brief Decoded declaration record.
 */
struct DeclRecord {
    std::uint32_t name_off = 0;
    std::uint32_t name_len = 0;
    DeclKind kind = DeclKind::Function;
    bool is_export = false;
    bool has_receiver = false;
    bool is_extern = false;
    std::array<std::uint8_t, 32> sig_hash{};
    std::array<std::uint8_t, 32> body_hash{};
    std::uint32_t chunk_index = NO_DECL;
    std::uint32_t owner_off = 0;
    std::uint32_t owner_len = 0;
};

/**
 * @brief Decodes one complete image.
 *
 * @param[in] image Image bytes including the 52-byte header.
 * @return Decoded module.
 * @throws std::runtime_error When the image is malformed or fails its digest.
 */
[[nodiscard]] Module decode(std::span<const std::byte> image) {
    if (image.size() < c_header_size) {
        throw std::runtime_error("truncated CIR header");
    }

    ByteReader header(image.data(), image.size());
    for (const std::uint8_t expected : c_magic) {
        if (header.u8() != expected) {
            throw std::runtime_error("bad CIR magic");
        }
    }
    const std::uint32_t version = header.u32();
    const std::uint32_t kind = header.u32();
    const std::uint32_t flags = header.u32();
    const std::uint32_t payload_len = header.u32();
    const std::span<const std::byte> stored_digest = header.peek(32);
    header.skip(32);

    if (version != c_version) {
        throw std::runtime_error("unsupported CIR version");
    }
    if (kind != c_kind) {
        throw std::runtime_error("unsupported CIR image kind");
    }
    if (flags != 0) {
        throw std::runtime_error("unsupported CIR image flags");
    }
    if (payload_len != image.size() - c_header_size) {
        throw std::runtime_error("CIR payload length mismatch");
    }

    const std::span<const std::byte> payload = image.subspan(c_header_size);
    const cache::Hash digest = cache::hash_bytes(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()));
    if (std::memcmp(digest.data(), stored_digest.data(), digest.size()) != 0) {
        throw std::runtime_error("CIR digest mismatch");
    }

    ByteReader reader(payload.data(), payload.size());
    Module module;

    // line_starts
    const std::uint32_t line_count = reader.u32();
    reader.requireEntries(line_count, sizeof(std::uint32_t));
    module.line_starts.resize(line_count);
    for (std::uint32_t& start : module.line_starts) {
        start = reader.u32();
    }

    // imports
    const std::uint32_t import_count = reader.u32();
    reader.requireEntries(import_count, sizeof(std::uint32_t));
    module.imports.resize(import_count);
    for (Import& import : module.imports) {
        import.name = reader.string(reader.u32());
    }

    // decls
    const std::uint32_t decl_count = reader.u32();
    reader.requireEntries(decl_count, c_decl_record_size);
    std::vector<DeclRecord> records(decl_count);
    for (DeclRecord& record : records) {
        record.name_off = reader.u32();
        record.name_len = reader.u32();
        const auto kind_byte = reader.u8();
        if (kind_byte > static_cast<std::uint8_t>(DeclKind::Comptime)) {
            throw std::runtime_error("invalid CIR declaration kind");
        }
        record.kind = static_cast<DeclKind>(kind_byte);
        record.is_export = reader.u8() != 0;
        const std::uint8_t flags = reader.u8();
        if ((flags & ~3U) != 0) {
            throw std::runtime_error("invalid CIR declaration flags");
        }
        record.has_receiver = (flags & 1U) != 0;
        record.is_extern = (flags & 2U) != 0;
        if (reader.u8() != 0) {
            throw std::runtime_error("invalid CIR declaration flags");
        }
        const std::span<const std::byte> sig = reader.peek(32);
        std::memcpy(record.sig_hash.data(), sig.data(), sig.size());
        reader.skip(32);
        const std::span<const std::byte> body = reader.peek(32);
        std::memcpy(record.body_hash.data(), body.data(), body.size());
        reader.skip(32);
        record.chunk_index = reader.u32();
        record.owner_off = reader.u32();
        record.owner_len = reader.u32();
    }
    const std::uint32_t name_pool_len = reader.u32();
    const std::span<const std::byte> name_pool = reader.peek(name_pool_len);
    reader.skip(name_pool_len);
    module.decls.resize(decl_count);
    for (std::size_t index = 0; index < records.size(); ++index) {
        const DeclRecord& record = records[index];
        if (static_cast<std::uint64_t>(record.name_off) + record.name_len >
            name_pool_len) {
            throw std::runtime_error("CIR declaration name is out of bounds");
        }
        if (static_cast<std::uint64_t>(record.owner_off) + record.owner_len >
            name_pool_len) {
            throw std::runtime_error("CIR declaration owner is out of bounds");
        }
        Decl& decl = module.decls[index];
        decl.kind = record.kind;
        decl.is_export = record.is_export;
        decl.has_receiver = record.has_receiver;
        decl.is_extern = record.is_extern;
        decl.sig_hash = record.sig_hash;
        decl.body_hash = record.body_hash;
        decl.chunk_index = record.chunk_index;
        decl.name.assign(
            reinterpret_cast<const char*>(name_pool.data()) + record.name_off,
            record.name_len);
        decl.owner.assign(
            reinterpret_cast<const char*>(name_pool.data()) + record.owner_off,
            record.owner_len);
    }

    // chunks
    const std::uint32_t chunk_count = reader.u32();
    reader.requireEntries(chunk_count, c_chunk_header_size);
    std::vector<ChunkHeader> headers(chunk_count);
    for (ChunkHeader& chunk : headers) {
        chunk.decl_src_start = reader.u32();
        chunk.n_op = reader.u32();
        chunk.n_extra = reader.u32();
        chunk.strings_bytes_len = reader.u32();
        chunk.strings_lengths_len = reader.u32();
    }
    module.chunks.resize(chunk_count);
    for (std::size_t index = 0; index < headers.size(); ++index) {
        const ChunkHeader& header_value = headers[index];
        Chunk& chunk = module.chunks[index];
        chunk.decl_src_start = header_value.decl_src_start;

        reader.requireEntries(header_value.n_op, 1);
        chunk.op.reserve(header_value.n_op);
        for (std::uint32_t item = 0; item < header_value.n_op; ++item) {
            const auto byte = static_cast<Op>(reader.u8());
            if (byte >= Op::Count) {
                throw std::runtime_error("invalid CIR opcode");
            }
            chunk.op.push_back(byte);
        }

        reader.requireEntries(header_value.n_op, 2 * sizeof(std::uint32_t));
        chunk.data.reserve(header_value.n_op);
        for (std::uint32_t item = 0; item < header_value.n_op; ++item) {
            chunk.data.push_back(
                InstData{.a = reader.u32(), .b = reader.u32()});
        }

        reader.requireEntries(header_value.n_op, sizeof(std::uint32_t));
        chunk.src.reserve(header_value.n_op);
        for (std::uint32_t item = 0; item < header_value.n_op; ++item) {
            chunk.src.push_back(reader.u32());
        }

        reader.requireEntries(header_value.n_extra, sizeof(std::uint32_t));
        chunk.extra.reserve(header_value.n_extra);
        for (std::uint32_t item = 0; item < header_value.n_extra; ++item) {
            chunk.extra.push_back(reader.u32());
        }

        reader.requireEntries(header_value.strings_lengths_len,
                              sizeof(std::uint32_t));
        std::vector<std::uint32_t> lengths(header_value.strings_lengths_len);
        for (std::uint32_t& length : lengths) {
            length = reader.u32();
        }
        const std::vector<std::uint8_t> bytes =
            reader.bytes(header_value.strings_bytes_len);
        chunk.strings.loadFrom(bytes, lengths);
    }

    if (reader.remaining() != 0) {
        throw std::runtime_error("trailing bytes in CIR image");
    }
    return module;
}

/**
 * @brief Reads every remaining byte from `is`.
 *
 * @param[in,out] is Source stream.
 * @return Image bytes.
 */
[[nodiscard]] std::vector<std::byte> read_all(std::istream& is) {
    std::vector<std::byte> buffer;
    std::array<char, 8192> chunk{};
    while (is) {
        is.read(chunk.data(), static_cast<std::streamsize>(sizeof(chunk)));
        const std::streamsize got = is.gcount();
        for (std::streamsize index = 0; index < got; ++index) {
            buffer.push_back(static_cast<std::byte>(
                static_cast<unsigned char>(chunk[index])));
        }
    }
    if (!is.eof()) {
        throw std::runtime_error("failed to read CIR image");
    }
    return buffer;
}

}  // namespace

void Reader::read(Module& module, const std::vector<std::byte>& buffer) {
    Module decoded = decode(buffer);
    module = std::move(decoded);
}

void Reader::read(Module& module, std::istream& is) {
    read(module, read_all(is));
}

Module Reader::read(std::istream& is) {
    Module module;
    read(module, is);
    return module;
}

}  // namespace cora::cir
