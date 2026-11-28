#pragma once
#include <stdint.h>

#define NX2_PROGRAM_MEMORY_DEFAULT (128ull << 20)
#define NX2_COMPAT_NSS_STATIC_MEMORY (512ull << 20)

static inline uint64_t nx2_program_memory(uint64_t budget, uint64_t modules) {
    if (budget && budget <= NX2_PROGRAM_MEMORY_DEFAULT && modules && modules < budget) return modules;
    return NX2_PROGRAM_MEMORY_DEFAULT;
}

static inline uint64_t nx2_compat_program_memory(uint64_t program, int compat_active) {
    return program + (compat_active ? NX2_COMPAT_NSS_STATIC_MEMORY : 0);
}

static inline uint64_t nx2_reported_memory(uint64_t heap, uint64_t program, uint64_t allocated, uint32_t type) {
    if (type == 6 || type == 21) return program + heap;
    const uint64_t taken = allocated < heap ? allocated : heap;
    return program + taken;
}

static inline uint64_t nx2_guest_heap_region(uint64_t raw, uint64_t live_host, uint32_t type) {
    if (type == 4) return raw + live_host;
    if (type == 5) return raw > live_host ? raw - live_host : 0;
    return raw;
}

// On a host with 0 system resource, MapPhysicalMemory cannot use `apart`, so the game's SDK
// asks SetHeapSize for the entire figure it was told of: do not add `apart` when sysres is 0.
static inline uint64_t nx2_live_heap_limit(uint64_t most, uint64_t heap_given, uint64_t apart, uint64_t slack, uint64_t sysres) {
    const uint64_t usable_apart = sysres ? apart : 0;
    if (heap_given + usable_apart < most + slack)
        return heap_given + usable_apart > slack ? (heap_given + usable_apart - slack) & ~0x1FFFFFull : 0;
    return most;
}

