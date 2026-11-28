#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Pure ELF / symbol helpers for Switch 2 0100 compatibility-module discovery (compat2.c),
// kept header-only so host regression tests compile them with -Wall -Wextra / /W4 /WX.

static inline uint32_t nx2_compat_r32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// Symbol count from a 64-bit ELF DT_GNU_HASH table (where no nchain header field exists).
// Header: [0]=nbuckets, [1]=symoffset, [2]=bloom_size (64-bit words), [3]=bloom_shift.
static inline uint64_t nx2_gnu_hash_nsyms(const uint8_t *gnu_hash, uint64_t room_bytes) {
    if (!gnu_hash || room_bytes < 16) return 0;
    const uint32_t nbuckets = nx2_compat_r32(gnu_hash + 0);
    const uint32_t symoffset = nx2_compat_r32(gnu_hash + 4);
    const uint32_t bloom_size = nx2_compat_r32(gnu_hash + 8);
    if (!nbuckets || nbuckets > (1u << 20) || bloom_size > (1u << 20)) return 0;
    const uint64_t buckets_off = 16ull + (uint64_t)bloom_size * 8ull;
    const uint64_t chains_off = buckets_off + (uint64_t)nbuckets * 4ull;
    if (chains_off > room_bytes) return 0;
    uint32_t max_sym = 0;
    for (uint32_t b = 0; b < nbuckets; b++) {
        const uint32_t idx = nx2_compat_r32(gnu_hash + buckets_off + (uint64_t)b * 4ull);
        if (idx > max_sym) max_sym = idx;
    }
    if (max_sym < symoffset) return symoffset;
    uint64_t cur = (uint64_t)max_sym;
    for (;;) {
        const uint64_t pos = chains_off + (cur - (uint64_t)symoffset) * 4ull;
        if (pos + 4ull > room_bytes) return 0;
        const uint32_t chain = nx2_compat_r32(gnu_hash + pos);
        cur++;
        if (chain & 1u) break;
    }
    return cur;
}

static inline int nx2_compat_icontains(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return 0;
    for (const char *h = haystack; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b) {
            char ca = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
            char cb = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
            if (ca != cb) break;
            a++, b++;
        }
        if (!*b) return 1;
    }
    return 0;
}

static inline int nx2_compat_is_thin_name(const char *ro_name, const char *soname) {
    return nx2_compat_icontains(ro_name, "compatthin") || nx2_compat_icontains(soname, "compatthin");
}

// Which nnCompatThin exports may interpose ahead of the NUP game's own Switch 1 sdk:
// keep nn::fs, nn::init, and nn::oe on the NUP's sdk so RomFS/DLC/saves, SetHeapSize/GetInfo,
// and svc.c's single-session applet proxy keep serving the NUP container.
static inline int nx2_compat_allow_override(const char *name) {
    if (!name || !*name) return 0;
    if (!strncmp(name, "_ZN2nn2fs", 9)) return 0;
    if (!strncmp(name, "_ZN2nn4init", 11)) return 0;
    if (!strncmp(name, "_ZN2nn2oe", 9)) return 0;
    return 1;
}

static inline int nx2_compat_ends_with(const char *s, const char *suffix) {
    if (!s || !suffix) return 0;
    const size_t ls = strlen(s), lf = strlen(suffix);
    return ls >= lf && memcmp(s + (ls - lf), suffix, lf) == 0;
}

static inline int nx2_compat_is_nss_soname(const char *soname) {
    return nx2_compat_ends_with(soname, ".nss");
}

static inline int nx2_compat_is_sdk_soname(const char *ro_name, const char *soname) {
    return (soname && !strcmp(soname, "nnSdk.nss")) || (ro_name && !strcmp(ro_name, "nnSdk"));
}

static inline int nx2_compat_is_thin_mod(const char *ro_name, const char *soname) {
    return nx2_compat_icontains(ro_name, "compatthin") || nx2_compat_icontains(soname, "compatthin") ||
           nx2_compat_icontains(soname, "compattrampoline");
}

// Linker-generated ELF section-boundary / per-DSO symbols must never interpose across modules:
// each module's DT_INIT (__nnmusl_init_dso) reads its own __init_array_start..end, __tdata_start..end,
// __tbss_start..end, __eh_frame_hdr_start..end, and __dso_handle.
static inline int nx2_compat_is_mod_boundary_sym(const char *s) {
    if (!s || s[0] != '_') return 0;
    if (!strcmp(s, "_DYNAMIC") || !strcmp(s, "_GLOBAL_OFFSET_TABLE_") ||
        !strcmp(s, "_edata") || !strcmp(s, "_end") || !strcmp(s, "_etext"))
        return 1;
    if (s[1] != '_') return 0;
    return !strcmp(s, "__dso_handle") ||
           !strncmp(s, "__init_array_", 13) ||
           !strncmp(s, "__fini_array_", 13) ||
           !strncmp(s, "__preinit_array_", 16) ||
           !strncmp(s, "__tdata_", 8) ||
           !strncmp(s, "__tbss_", 7) ||
           !strncmp(s, "__eh_frame", 10) ||
           !strncmp(s, "__bss_", 6) ||
           !strncmp(s, "__data_", 7) ||
           !strncmp(s, "__rodata_", 9) ||
           !strncmp(s, "__rel_", 6) ||
           !strncmp(s, "__rela_", 7) ||
           !strncmp(s, "__exidx_", 8) ||
           !strncmp(s, "__stop_", 7) ||
           !strncmp(s, "__start_", 8);
}


