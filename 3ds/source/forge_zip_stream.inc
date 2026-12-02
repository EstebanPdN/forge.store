// Included by the installer so ciphertext is never committed to an SD destination.
// WinZip AES uses a little-endian block counter starting at one. At most INT32_MAX
// compressed bytes are accepted, so the low 32 bits cover the entire member.
#include "forge_zip.h"
#include "aes_fast.h"
#include "bench.h"
#include <zlib.h>
#ifndef FORGE_INSTALL_HOST_TEST
#include <mbedtls/aes.h>
#endif

typedef struct {
    mbedtls_aes_context aes;
    AesFast fast;
    bool use_fast;          // aes_fast matched mbedTLS on this key
    z_stream inflate;
    uint32_t block;         // last counter value turned into keystream
    unsigned used;          // keystream bytes of mask already used
    u8 mask[4096];          // 256 blocks of keystream at a time
    u8 out[32768];
    bool ended;
    u64 plain, limit;
    mbedtls_sha256_context *sha; // optional: digest of the plaintext written to the file
} ForgeZipStream;

static bool forge_zip_begin(ForgeZipStream *s, const ForgeZipMember *member, u64 limit) {
    memset(s, 0, sizeof *s);
    s->used = sizeof s->mask;
    s->limit = limit;
    mbedtls_aes_init(&s->aes);
    if (mbedtls_aes_setkey_enc(&s->aes, member->key, 256) || inflateInit2(&s->inflate, -MAX_WBITS) != Z_OK) {
        mbedtls_aes_free(&s->aes);
        return false;
    }
    // The table implementation is used only after it reproduces mbedTLS on this key.
    aes_fast_key256(&s->fast, member->key);
    u8 probe[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}, a[16], b[16];
    s->use_fast = !mbedtls_aes_crypt_ecb(&s->aes, MBEDTLS_AES_ENCRYPT, probe, a);
    aes_fast_encrypt(&s->fast, probe, b);
    s->use_fast = s->use_fast && !memcmp(a, b, 16);
    return true;
}

static void forge_zip_end(ForgeZipStream *s) {
    inflateEnd(&s->inflate);
    mbedtls_aes_free(&s->aes);
    volatile unsigned char *p = (volatile unsigned char *)s;
    for (size_t i = 0; i < sizeof *s; i++) p[i] = 0;
}

// The next sizeof mask bytes of keystream: counter blocks 1, 2, 3... little-endian.
static bool forge_zip_refill(ForgeZipStream *s) {
    u8 counter[16] = {0};
    for (size_t off = 0; off < sizeof s->mask; off += 16) {
        ++s->block;
        for (unsigned i = 0; i < 4; i++) counter[i] = (u8)(s->block >> (8 * i));
        if (s->use_fast) aes_fast_encrypt(&s->fast, counter, s->mask + off);
        else if (mbedtls_aes_crypt_ecb(&s->aes, MBEDTLS_AES_ENCRYPT, counter, s->mask + off)) return false;
    }
    s->used = 0;
    return true;
}

// Decrypts data in place with the keystream.
static bool forge_zip_xor(ForgeZipStream *s, u8 *data, size_t len) {
    size_t pos = 0;
    while (pos < len) {
        if (s->used == sizeof s->mask && !forge_zip_refill(s)) return false;
        size_t n = sizeof s->mask - s->used;
        if (n > len - pos) n = len - pos;
        u8 *d = data + pos;
        const u8 *m = s->mask + s->used;
        size_t i = 0;
        for (; i + 4 <= n; i += 4) {  // a word at a time; any alignment
            uint32_t x;
            uint32_t y;
            memcpy(&x, d + i, 4);
            memcpy(&y, m + i, 4);
            x ^= y;
            memcpy(d + i, &x, 4);
        }
        for (; i < n; i++) d[i] ^= m[i];
        s->used += n;
        pos += n;
    }
    return true;
}

static bool forge_zip_write(ForgeZipStream *s, FILE *file, u8 *data, size_t len) {
    if (!len) return true;
    if (s->ended || len > UINT_MAX) return false;
    bool keyed;
    BENCH_TIME(B_AES, keyed = forge_zip_xor(s, data, len));
    if (!keyed) return false;
    s->inflate.next_in = data;
    s->inflate.avail_in = (uInt)len;
    do {
        s->inflate.next_out = s->out;
        s->inflate.avail_out = sizeof s->out;
        int rc;
        BENCH_TIME(B_INFLATE, rc = inflate(&s->inflate, Z_NO_FLUSH));
        size_t n = sizeof s->out - s->inflate.avail_out, put = 0;
        if (n > s->limit - s->plain) return false;
        BENCH_TIME(B_FWRITE, put = fwrite(s->out, 1, n, file));
        if (put != n) return false;
        if (s->sha && n) BENCH_TIME(B_SHA, mbedtls_sha256_update_ret(s->sha, s->out, n));
        s->plain += n;
        if (rc == Z_STREAM_END) { s->ended = true; return s->inflate.avail_in == 0; }
        if (rc == Z_BUF_ERROR && !n && !s->inflate.avail_in) break;
        if (rc != Z_OK) return false;
    } while (s->inflate.avail_in || !s->inflate.avail_out);
    return true;
}
