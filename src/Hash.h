#pragma once

#include "Planet.h"

#include <cstdint>

// Deterministic hashing for generation: splitmix64's finaliser and helpers on top of it.
inline uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

inline uint64_t columnHash(uint32_t seed, const planet::Column& c, uint64_t salt) {
    return mix64((uint64_t(seed) << 48) ^ (uint64_t(c.face) << 40) ^ (uint64_t(uint32_t(c.i)) << 20) ^ uint64_t(uint32_t(c.j)) ^
                 (salt * 0x9e3779b97f4a7c15ULL));
}

// [0, 1) from the low 16 bits.
inline double unitHash(uint64_t bits) { return static_cast<double>(bits & 0xffff) / 65536.0; }

// Small deterministic generator (splitmix64), for feature generation seeded from a hash.
struct SplitMix {
    uint64_t state;
    explicit SplitMix(uint64_t seed) : state(seed) {}
    uint64_t next() {
        state += 0x9e3779b97f4a7c15ULL;
        return mix64(state);
    }
    int nextInt(int n) { return n <= 0 ? 0 : static_cast<int>(next() % static_cast<uint64_t>(n)); }
    double nextDouble() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
};
