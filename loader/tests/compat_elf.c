#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../runtime/compat_elf.h"

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int main(void) {
    // 1. GNU hash symbol counting: 2 buckets, symoffset = 3, bloom_size = 1 (8 bytes),
    // bucket[0] = 0 (empty), bucket[1] = 3; chain for sym 3 = 0x10 (continues), sym 4 = 0x21 (end -> nsyms = 5).
    uint8_t gnu[16 + 8 + 8 + 8];
    memset(gnu, 0, sizeof gnu);
    put32(gnu + 0, 2);
    put32(gnu + 4, 3);
    put32(gnu + 8, 1);
    put32(gnu + 12, 6);
    put32(gnu + 24, 0);
    put32(gnu + 28, 3);
    put32(gnu + 32, 0x10);
    put32(gnu + 36, 0x21);
    assert(nx2_gnu_hash_nsyms(gnu, sizeof gnu) == 5);
    // All buckets empty -> returns symoffset.
    put32(gnu + 28, 0);
    assert(nx2_gnu_hash_nsyms(gnu, sizeof gnu) == 3);
    // Truncated buffer -> returns 0 safely.
    assert(nx2_gnu_hash_nsyms(gnu, 12) == 0);

    // 2. Module name matching.
    assert(nx2_compat_is_thin_name("nnCompatThin", ""));
    assert(nx2_compat_is_thin_name("sdk/nnCompatThin.nss", NULL));
    assert(nx2_compat_is_thin_name("", "libnnCompatThin.so"));
    assert(!nx2_compat_is_thin_name("nnSdk", ""));

    // 3. Symbol override filter: graphics/display/OS affinity allowed; fs/init/oe kept on guest sdk.
    assert(nx2_compat_allow_override("_ZN2nv18InitializeGraphicsEPvm"));
    assert(nx2_compat_allow_override("nvnBootstrapLoader"));
    assert(nx2_compat_allow_override("_ZN2nn2vi10InitializeEv"));
    assert(nx2_compat_allow_override("_ZN2nn2os26GetThreadAvailableCoreMaskEv"));
    assert(!nx2_compat_allow_override("_ZN2nn2fs8MountRomEPKcPvm"));
    assert(!nx2_compat_allow_override("_ZN2nn4init5StartEmmPFvvES2_"));
    assert(!nx2_compat_allow_override("_ZN2nn2oe10InitializeEv"));

    // 4. Unified .nss compatibility stack classification.
    assert(nx2_compat_is_nss_soname("nnCompatTrampoline.nss"));
    assert(nx2_compat_is_nss_soname("nnCompatThin.nss"));
    assert(nx2_compat_is_nss_soname("nnCompat.nss"));
    assert(nx2_compat_is_nss_soname("opengl.nss"));
    assert(nx2_compat_is_nss_soname("nnSdk.nss"));
    assert(!nx2_compat_is_nss_soname(""));
    assert(nx2_compat_is_sdk_soname("nnSdk", "nnSdk.nss"));
    assert(!nx2_compat_is_sdk_soname("opengl", "opengl.nss"));
    assert(nx2_compat_is_thin_mod("", "nnCompatTrampoline.nss"));
    assert(nx2_compat_is_thin_mod("", "nnCompatThin.nss"));
    assert(!nx2_compat_is_thin_mod("", "nnCompat.nss"));

    // 5. Per-DSO linker section-boundary symbols stay module-local; runtime symbols remain global.
    assert(nx2_compat_is_mod_boundary_sym("__init_array_start"));
    assert(nx2_compat_is_mod_boundary_sym("__init_array_end"));
    assert(nx2_compat_is_mod_boundary_sym("__dso_handle"));
    assert(nx2_compat_is_mod_boundary_sym("__tdata_start"));
    assert(nx2_compat_is_mod_boundary_sym("__tbss_end"));
    assert(nx2_compat_is_mod_boundary_sym("__eh_frame_hdr_start"));
    assert(nx2_compat_is_mod_boundary_sym("__rel_dyn_start"));
    assert(nx2_compat_is_mod_boundary_sym("_DYNAMIC"));
    assert(!nx2_compat_is_mod_boundary_sym("__nnmusl_init_dso"));
    assert(!nx2_compat_is_mod_boundary_sym("__cxa_guard_acquire"));
    assert(!nx2_compat_is_mod_boundary_sym("__udivti3"));
    assert(!nx2_compat_is_mod_boundary_sym("_ZN2nn2vi10InitializeEv"));

    puts("Compat ELF helper regression checks passed");
    return 0;
}
