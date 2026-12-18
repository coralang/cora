#pragma once

#include <Cora/Cache/Manifest.h>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace cora::cache {
/// @brief Encodes `manifest` into the deterministic binary `CRM1` format.
[[nodiscard]] std::vector<std::uint8_t> serialize_manifest(
    const Manifest& manifest);

/// @brief Decodes `bytes` into a `Manifest`; returns `nullopt` on
/// invalid/unknown data.
[[nodiscard]] std::optional<Manifest> deserialize_manifest(
    std::span<const std::uint8_t> bytes);
}  // namespace cora::cache
