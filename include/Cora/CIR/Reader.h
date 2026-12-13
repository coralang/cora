/**
 * @file Reader.h
 * @brief Declares deserialization of CIR disk images into a `Module`.
 */
#ifndef CORA_CIR_READER_H
#define CORA_CIR_READER_H

#include <Cora/CIR/CIR.h>

#include <cstddef>
#include <istream>
#include <vector>

namespace cora::cir {

/**
 * @brief Reads serialized CIR images produced by `Writer`.
 *
 * Every entry point verifies the 52-byte header, the payload length, and the
 * BLAKE3 digest before decoding. A malformed image leaves the destination
 * module unchanged and throws `std::runtime_error`.
 */
class Reader {
   public:
    /**
     * @brief Reads one complete image from `is` into `module`.
     *
     * @param[out] module Destination module; replaced on success.
     * @param[in,out] is Stream positioned at the start of an image.
     * @throws std::runtime_error When the image is truncated, malformed, or
     *         fails digest verification.
     */
    static void read(Module& module, std::istream& is);

    /**
     * @brief Decodes one complete image already held in `buffer`.
     *
     * @param[out] module Destination module; replaced on success.
     * @param[in] buffer Image bytes, including the 52-byte header.
     * @throws std::runtime_error When the image is malformed or fails digest
     *         verification.
     */
    static void read(Module& module, const std::vector<std::byte>& buffer);

    /**
     * @brief Reads one complete image from `is`.
     *
     * @param[in,out] is Stream positioned at the start of an image.
     * @return Decoded module.
     * @throws std::runtime_error When the image is malformed.
     */
    [[nodiscard]] static Module read(std::istream& is);
};

}  // namespace cora::cir

#endif  // CORA_CIR_READER_H
