// Deterministic fuzz helpers shared by fuzz_net_test.c, fuzz_host_test.c, fuzz_state_test.c and fuzz_file_test.c.
// A fixed seed gives the same cases on every machine: no rand(), no clock in the input stream.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t s; } FuzzRng;
static inline uint64_t fuzz_next(FuzzRng *r) { // splitmix64
    uint64_t z = (r->s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static inline unsigned fuzz_below(FuzzRng *r, unsigned n) { return n ? (unsigned)(fuzz_next(r) % n) : 0; }
static inline int fuzz_chance(FuzzRng *r, unsigned percent) { return fuzz_below(r, 100) < percent; }

static const uint32_t fuzz_floats[] = {
    0x7fc00000u, 0xffc00001u, 0x7f800000u, 0xff800000u, // NaN, -NaN, +inf, -inf
    0x7f7fffffu, 0xff7fffffu, 0x00000001u, 0x80000000u, // FLT_MAX, -FLT_MAX, denormal, -0
    0x4f000000u, 0xcf000001u, 0x5f000000u, 0x49742400u, 0x49742401u, 0x3f800000u, // 2^31, <-2^31, 2^63, 1e6, 1e6+, 1
};
static const uint32_t fuzz_ints[] = {
    0, 1, 2, 3, 4, 0x7f, 0x80, 0xff, 0x100, 0x7fff, 0x8000, 0xffff, 0x10000, 0x7fffffffu, 0x80000000u, 0xffffffffu,
};

static inline void fuzz_put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

// One mutation of buf[0..n) in place (capacity cap). Returns the new length.
static inline size_t fuzz_mutate_once(FuzzRng *r, uint8_t *buf, size_t n, size_t cap, size_t exact) {
    switch (fuzz_below(r, 13)) {
    case 0: if (n) buf[fuzz_below(r, (unsigned)n)] ^= (uint8_t)(1u << fuzz_below(r, 8)); return n;
    case 1: if (n) buf[fuzz_below(r, (unsigned)n)] = (uint8_t)fuzz_ints[fuzz_below(r, 16)]; return n;
    case 2: return fuzz_below(r, (unsigned)n + 1); // truncation, including to zero
    case 3: { // extension with random bytes
        size_t add = 1 + fuzz_below(r, 64);
        if (n + add > cap) add = cap - n;
        for (size_t i = 0; i < add; i++) buf[n + i] = (uint8_t)fuzz_next(r);
        return n + add;
    }
    case 4: if (n >= 2) { uint32_t v = fuzz_ints[fuzz_below(r, 16)]; size_t at = fuzz_below(r, (unsigned)n - 1);
        buf[at] = (uint8_t)v; buf[at + 1] = (uint8_t)(v >> 8); } return n; // u16 ids/counts/indexes
    case 5: if (n >= 4) fuzz_put32(buf + fuzz_below(r, (unsigned)n - 3), fuzz_ints[fuzz_below(r, 16)]); return n;
    case 6: if (n >= 4) { // NaN/inf/huge floats at every aligned slot from a random phase
        size_t phase = fuzz_below(r, 4);
        for (size_t at = phase; at + 4 <= n; at += 4)
            if (fuzz_chance(r, 25)) fuzz_put32(buf + at, fuzz_floats[fuzz_below(r, sizeof fuzz_floats / 4)]);
    } return n;
    case 7: if (n) { // length/count prefix bytes: oversized string lengths, part/joint counts
        size_t at = fuzz_below(r, n < 4 ? (unsigned)n : 4);
        static const uint8_t lens[] = {0, 1, 7, 8, 62, 63, 64, 65, 127, 128, 200, 255};
        buf[at] = lens[fuzz_below(r, sizeof lens)];
    } return n;
    case 8: { // exact length +-1 (or a different valid-looking length)
        size_t want = exact ? exact : n;
        want = fuzz_chance(r, 50) ? want + 1 : (want ? want - 1 : 0);
        if (want > cap) want = cap;
        for (size_t i = n; i < want; i++) buf[i] = (uint8_t)fuzz_next(r);
        return want;
    }
    case 9: { // fully random body
        size_t len = fuzz_below(r, (unsigned)(cap < 256 ? cap : 256) + 1);
        for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)fuzz_next(r);
        return len;
    }
    case 10: if (n < cap) { size_t at = fuzz_below(r, (unsigned)n + 1); memmove(buf + at + 1, buf + at, n - at);
        buf[at] = (uint8_t)fuzz_next(r); return n + 1; } return n;
    case 11: if (n) { size_t at = fuzz_below(r, (unsigned)n); memmove(buf + at, buf + at + 1, n - at - 1); return n - 1; } return n;
    default: if (n >= 2) { size_t a = fuzz_below(r, (unsigned)n), b = fuzz_below(r, (unsigned)n);
        uint8_t t = buf[a]; buf[a] = buf[b]; buf[b] = t; } return n;
    }
}
static inline size_t fuzz_mutate(FuzzRng *r, uint8_t *buf, size_t n, size_t cap) {
    size_t exact = n;
    unsigned rounds = 1 + fuzz_below(r, 4);
    for (unsigned i = 0; i < rounds; i++) n = fuzz_mutate_once(r, buf, n, cap, exact);
    return n;
}
// Copy into an exact-size heap block so ASan sees any read past n.
static inline uint8_t *fuzz_exact(const uint8_t *buf, size_t n) {
    uint8_t *p = malloc(n ? n : 1);
    if (!p) { fprintf(stderr, "out of memory\n"); exit(2); }
    if (n) memcpy(p, buf, n);
    return n ? p : p; // n==0: a 1-byte block; the parser must not read it
}

// Seed corpus entry.
typedef struct { uint8_t type; const char *name; uint8_t body[640]; size_t n; } FuzzSeed;
typedef struct { const char *name; unsigned tried, accepted; } FuzzStat;
#define FUZZ_FAIL(...) do { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
