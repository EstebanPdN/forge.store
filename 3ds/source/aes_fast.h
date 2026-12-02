// AES-256 encryption with 32-bit lookup tables, only for the .forge CTR keystream.
// mbedTLS as built for the 3DS manages about 2.9 MB/s on an Old 3DS with one call per
// 16-byte block; this one fills a whole keystream buffer per call with the classic
// four-table rounds. Callers check it against mbedTLS once per stream (forge_zip_begin)
// and keep using mbedTLS if the two ever disagree.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

typedef struct { uint32_t rk[60]; } AesFast;

static uint32_t af_te[4][256];
static uint8_t af_s[256];
static bool af_ready;

static inline uint8_t af_rotl8(uint8_t x, int n) { return (uint8_t)((x << n) | (x >> (8 - n))); }
static inline uint32_t af_ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void af_tables(void) {
    if (af_ready) return;
    // S-box from the multiplicative inverse in GF(2^8) and the affine map.
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ (p & 0x80 ? 0x1B : 0));
        q ^= (uint8_t)(q << 1);
        q ^= (uint8_t)(q << 2);
        q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        af_s[p] = (uint8_t)(q ^ af_rotl8(q, 1) ^ af_rotl8(q, 2) ^ af_rotl8(q, 3) ^ af_rotl8(q, 4) ^ 0x63);
    } while (p != 1);
    af_s[0] = 0x63;
    for (int i = 0; i < 256; i++) {
        uint32_t s = af_s[i], s2 = (uint32_t)(uint8_t)((s << 1) ^ (s & 0x80 ? 0x1B : 0)), s3 = s2 ^ s;
        uint32_t t = (s2 << 24) | (s << 16) | (s << 8) | s3;
        af_te[0][i] = t;
        af_te[1][i] = af_ror(t, 8);
        af_te[2][i] = af_ror(t, 16);
        af_te[3][i] = af_ror(t, 24);
    }
    __atomic_store_n(&af_ready, true, __ATOMIC_RELEASE);
}

static inline uint32_t af_get(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static inline void af_put(uint8_t *b, uint32_t v) { b[0] = (uint8_t)(v >> 24); b[1] = (uint8_t)(v >> 16); b[2] = (uint8_t)(v >> 8); b[3] = (uint8_t)v; }
static inline uint32_t af_sub(uint32_t w) {
    return (uint32_t)af_s[w >> 24] << 24 | (uint32_t)af_s[(w >> 16) & 255] << 16 | (uint32_t)af_s[(w >> 8) & 255] << 8 | af_s[w & 255];
}

static void aes_fast_key256(AesFast *k, const uint8_t key[32]) {
    af_tables();
    uint32_t *rk = k->rk, rcon = 0x01000000;
    for (int i = 0; i < 8; i++) rk[i] = af_get(key + 4 * i);
    for (int i = 8; i < 60; i++) {
        uint32_t t = rk[i - 1];
        if (i % 8 == 0) {
            t = af_sub((t << 8) | (t >> 24)) ^ rcon;
            rcon = (uint32_t)(uint8_t)((rcon >> 24 << 1) ^ (rcon >> 24 & 0x80 ? 0x1B : 0)) << 24;
        } else if (i % 8 == 4) t = af_sub(t);
        rk[i] = rk[i - 8] ^ t;
    }
}

static void aes_fast_encrypt(const AesFast *k, const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *rk = k->rk;
    const uint32_t *T0 = af_te[0], *T1 = af_te[1], *T2 = af_te[2], *T3 = af_te[3];
    uint32_t s0 = af_get(in) ^ rk[0], s1 = af_get(in + 4) ^ rk[1], s2 = af_get(in + 8) ^ rk[2], s3 = af_get(in + 12) ^ rk[3];
    uint32_t t0, t1, t2, t3;
    for (int r = 1; r < 14; r++) {
        rk += 4;
        t0 = T0[s0 >> 24] ^ T1[(s1 >> 16) & 255] ^ T2[(s2 >> 8) & 255] ^ T3[s3 & 255] ^ rk[0];
        t1 = T0[s1 >> 24] ^ T1[(s2 >> 16) & 255] ^ T2[(s3 >> 8) & 255] ^ T3[s0 & 255] ^ rk[1];
        t2 = T0[s2 >> 24] ^ T1[(s3 >> 16) & 255] ^ T2[(s0 >> 8) & 255] ^ T3[s1 & 255] ^ rk[2];
        t3 = T0[s3 >> 24] ^ T1[(s0 >> 16) & 255] ^ T2[(s1 >> 8) & 255] ^ T3[s2 & 255] ^ rk[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
    rk += 4;
    af_put(out, ((uint32_t)af_s[s0 >> 24] << 24 | (uint32_t)af_s[(s1 >> 16) & 255] << 16 | (uint32_t)af_s[(s2 >> 8) & 255] << 8 | af_s[s3 & 255]) ^ rk[0]);
    af_put(out + 4, ((uint32_t)af_s[s1 >> 24] << 24 | (uint32_t)af_s[(s2 >> 16) & 255] << 16 | (uint32_t)af_s[(s3 >> 8) & 255] << 8 | af_s[s0 & 255]) ^ rk[1]);
    af_put(out + 8, ((uint32_t)af_s[s2 >> 24] << 24 | (uint32_t)af_s[(s3 >> 16) & 255] << 16 | (uint32_t)af_s[(s0 >> 8) & 255] << 8 | af_s[s1 & 255]) ^ rk[2]);
    af_put(out + 12, ((uint32_t)af_s[s3 >> 24] << 24 | (uint32_t)af_s[(s0 >> 16) & 255] << 16 | (uint32_t)af_s[(s1 >> 8) & 255] << 8 | af_s[s2 & 255]) ^ rk[3]);
}
