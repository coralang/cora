#include "blake3.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void update_str(blake3_hasher *hasher, const char *str) {
    const uint32_t len = (uint32_t)strlen(str);
    const uint8_t le[4] = {
        (uint8_t)(len & 0xffu),
        (uint8_t)((len >> 8) & 0xffu),
        (uint8_t)((len >> 16) & 0xffu),
        (uint8_t)((len >> 24) & 0xffu),
    };
    blake3_hasher_update(hasher, le, sizeof(le));
    if (len > 0) {
        blake3_hasher_update(hasher, str, len);
    }
}

int main(int argc, char **argv) {
    const char *git_hash = (argc > 1 && argv[1] != NULL) ? argv[1] : "unknown";
    const char *build_cfg = (argc > 2 && argv[2] != NULL) ? argv[2] : "Default";

    blake3_hasher hasher;
    blake3_hasher_init_derive_key(&hasher, "cora-frontend-v1");
    update_str(&hasher, git_hash);
    update_str(&hasher, build_cfg);

    uint8_t digest[BLAKE3_OUT_LEN];
    blake3_hasher_finalize(&hasher, digest, sizeof(digest));

    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        putchar(hex[(digest[i] >> 4) & 0x0f]);
        putchar(hex[digest[i] & 0x0f]);
    }
    return 0;
}
