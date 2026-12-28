// TLS seed from timebase jitter. Fine for a game lobby; this is NOT a hardware random generator.
#pragma once
#include <stddef.h>
#include <mbedtls/sha256.h>
inline int sceKernelGetRandomNumber(void *out, size_t n)
{
    static unsigned char state[32];
    unsigned char *o = (unsigned char *)out;
    while (n) {
        unsigned long long t[64];
        volatile unsigned spin = 0;
        for (int i = 0; i < 64; ++i) {
            for (unsigned k = 0; k < (state[i & 31] & 63u) + 16; ++k) spin += k;
            __asm__ volatile("mftb %0" : "=r"(t[i]));
        }
        unsigned char mix[sizeof(t) + 32];
        __builtin_memcpy(mix, t, sizeof(t));
        __builtin_memcpy(mix + sizeof(t), state, 32);
        mbedtls_sha256_ret(mix, sizeof(mix), state, 0);
        unsigned char block[32];
        mbedtls_sha256_ret(state, 32, block, 0);
        for (int i = 0; i < 32 && n; ++i, --n) *o++ = block[i];
    }
    return 0;
}
