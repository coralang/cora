#pragma once

#include <Cora/Cache/Hash.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cora::cache {
/**
 * @brief Per-SCC cache manifest linking `K_cir` to CIR/interface blobs.
 */
struct Manifest {
    std::string format_version = "cora-manifest-v1";
    std::string kind = "cir";

    Hash key;  ///< Per-SCC compilation key `K_cir`.

    std::vector<std::string> source_paths;  ///< Sorted relative paths in SCC.
    std::vector<Hash> source_hashes;        ///< Parallel content hashes.

    Hash iface_hash;
    Hash impl_hash;
    Hash cir_hash;

    Hash syntactic_config_hash;
    Hash frontend_version_hash;
    std::string target;

    std::vector<std::pair<std::string, Hash>> deps;  ///< Sorted external SCCs.

    std::uint64_t created_unix = 0;  ///< Informational; not hashed.

    bool operator==(const Manifest&) const = default;
};
}  // namespace cora::cache
