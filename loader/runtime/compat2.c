// Unified Switch 2 .nss compatibility stack attachment for 0100 NUP titles launched over a 0100 host.
// On a 0100 host, Horizon 20+ maps [nnCompatTrampoline.nss, nnCompatThin.nss, nnCompat.nss, opengl.nss, nnSdk.nss]
// into MemType_CodeStatic in place of the Switch 1 sdk. Attaching those .nss modules (and wrapping nnSdk.nss
// via whole.c so all syscalls still pass through nx2_svc) unifies main + compat + sdk with zero missing symbols.
#if defined(NX2_LOADER) && defined(__SWITCH2__)
#include <switch.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compat_elf.h"
#include "nx2.h"
void nx2_log(const char *fmt, ...);

typedef struct {
    s64 tag;
    u64 val;
} CompatDyn;

typedef struct {
    u32 name;
    u8 info, other;
    u16 shndx;
    u64 value, size;
} CompatSym;

enum {
    C_DT_HASH = 4, C_DT_STRTAB = 5, C_DT_SYMTAB = 6, C_DT_STRSZ = 10,
    C_DT_SONAME = 14, C_DT_GNU_HASH = 0x6ffffef5
};

#define STATIC_MAX 16
typedef struct {
    char name_buf[24];
    char ro_name[96];
    const char *soname;
    u8 *text;
    u64 rx_size, ro_size, data_off, bss_start, end;
    u64 mod0, dynamic, dynsym, nsyms, dynstr, dynstr_size, module_object;
    u32 first_word, nsvcs;
} HostMod;

static HostMod host_mods[STATIC_MAX];
static u32 host_mod_count;
static int compat_on;
static unsigned guest_limit;
static u32 thin_bits;
static u32 tipc77_reply_words = 2;
static int thin_pool_patched;

static void compat_dump_img_words(const u8 *img, u64 rx_size, const char *tag, u32 off, u32 nlines) {
    if ((u64)off + nlines * 32ull > rx_size) return;
    for (u32 i = 0; i < nlines; i++) {
        const u32 o = off + i * 32u;
        const u32 *w = (const u32 *)(img + o);
        nx2_log("[compat]   %s +%x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                tag, (u64)o, (u64)w[0], (u64)w[1], (u64)w[2], (u64)w[3],
                (u64)w[4], (u64)w[5], (u64)w[6], (u64)w[7]);
    }
}

static int wrap_host_mod(HostMod *hm, const char *mod_name, Nx2Module *out_m, Nx2Image *out_im) {
    const u64 img_size = hm->bss_start;
    u8 *block = nx2_big_alloc(0x1000ull + ((img_size + 0xFFFull) & ~0xFFFull), 1);
    u32 *svcs = malloc((hm->nsvcs ? hm->nsvcs : 1) * 8);
    if (!block || !svcs) {
        if (block) nx2_big_free(block);
        free(svcs);
        nx2_log("[compat] no memory to wrap host %s (%u KB)\n", hm->soname, img_size >> 10);
        return -1;
    }
    u8 *img = block + 0x1000;
    memcpy(img, hm->text, img_size);
    u32 sc = 0;
    for (u64 a = 0; a + 4 <= hm->rx_size; a += 4) {
        const u32 w = *(const u32 *)(img + a);
        if ((w & 0xFFE0001Fu) == 0xD4000001u) svcs[2 * sc] = (u32)a, svcs[2 * sc + 1] = w >> 5 & 0xFFFF, sc++;
    }
    snprintf(hm->name_buf, sizeof hm->name_buf, "%s", mod_name);
    *out_m = (Nx2Module){
        hm->name_buf, NULL, NULL, hm->data_off, hm->end,
        hm->mod0, hm->dynamic, hm->dynsym, hm->nsyms, hm->dynstr, hm->dynstr_size, hm->module_object
    };
    *out_im = (Nx2Image){img, img_size, hm->rx_size, hm->rx_size, hm->ro_size, svcs, sc};
    nx2_log("[compat] wrapped host %s as %s (%u KB image, %u KB bss, %u system calls)\n",
            hm->soname, hm->name_buf, img_size >> 10, (hm->end > img_size ? hm->end - img_size : 0) >> 10, (u64)sc);
    return 0;
}

static void extract_ro_name(const u8 *ro, u64 ro_size, char *out, size_t cap) {
    out[0] = 0;
    if (!ro || ro_size < 12 || *(const u32 *)ro != 0) return;
    const u32 len = *(const u32 *)(ro + 4);
    if (!len || len >= 256 || 8ull + len > ro_size) return;
    size_t n = 0;
    for (u32 i = 0; i < len && n + 1 < cap; i++) {
        const u8 c = ro[8 + i];
        if (!c) break;
        if (c < 0x20 || c >= 0x7F) {
            out[0] = 0;
            return;
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
}

static int parse_host_mod(HostMod *m, u8 *base, u64 rx_size, u64 ro_size, u64 mapped_end) {
    memset(m, 0, sizeof *m);
    m->text = base, m->rx_size = rx_size, m->ro_size = ro_size;
    m->data_off = rx_size + ro_size;
    if (rx_size < 0x20 || mapped_end <= m->data_off) return -1;
    m->first_word = *(const u32 *)base;
    const u32 mod0 = *(const u32 *)(base + 4);
    if ((u64)mod0 + 0x1C > m->data_off || memcmp(base + mod0, "MOD0", 4) != 0) return -1;
    m->mod0 = mod0;
    m->dynamic = mod0 + (s64)(s32)*(const u32 *)(base + mod0 + 4);
    m->bss_start = mod0 + (s64)(s32)*(const u32 *)(base + mod0 + 8);
    const u64 bss_end = mod0 + (s64)(s32)*(const u32 *)(base + mod0 + 12);
    m->module_object = mod0 + (s64)(s32)*(const u32 *)(base + mod0 + 24);
    m->end = (mapped_end > bss_end ? mapped_end : bss_end + 0xFFFull) & ~0xFFFull;
    if (m->bss_start < m->data_off || m->bss_start > mapped_end) m->bss_start = mapped_end;
    if (m->dynamic < m->rx_size || m->dynamic + 16 > m->end) return -1;
    u64 hash = 0, gnu_hash = 0, soname_off = 0;
    for (const CompatDyn *d = (const CompatDyn *)(base + m->dynamic); (u64)((const u8 *)(d + 1) - base) <= m->end && d->tag; d++) {
        switch ((u64)d->tag) {
        case C_DT_SYMTAB: m->dynsym = d->val; break;
        case C_DT_STRTAB: m->dynstr = d->val; break;
        case C_DT_STRSZ: m->dynstr_size = d->val; break;
        case C_DT_HASH: hash = d->val; break;
        case C_DT_GNU_HASH: gnu_hash = d->val; break;
        case C_DT_SONAME: soname_off = d->val; break;
        }
    }
    if (!m->dynsym || !m->dynstr || m->dynsym >= m->data_off || m->dynstr >= m->data_off) return -1;
    if (hash && hash + 8 <= m->data_off) m->nsyms = *(const u32 *)(base + hash + 4);
    else if (gnu_hash && gnu_hash < m->data_off) m->nsyms = nx2_gnu_hash_nsyms(base + gnu_hash, m->data_off - gnu_hash);
    if (!m->nsyms && m->dynstr > m->dynsym) m->nsyms = (m->dynstr - m->dynsym) / sizeof(CompatSym);
    extract_ro_name(ro_size ? base + rx_size : NULL, ro_size, m->ro_name, sizeof m->ro_name);
    m->soname = (soname_off && soname_off < m->dynstr_size) ? (const char *)(base + m->dynstr + soname_off) : "";
    for (u64 a = 0; a + 4 <= rx_size; a += 4)
        if ((*(const u32 *)(base + a) & 0xFFE0001Fu) == 0xD4000001u) m->nsvcs++;
    return 0;
}

static void short_nss_name(const char *soname, char *out, size_t cap, u32 idx) {
    if (!soname || !*soname) {
        snprintf(out, cap, "compat%u", (unsigned)idx);
        return;
    }
    size_t n = 0;
    for (const char *c = soname; *c && *c != '.' && n + 1 < cap; c++) out[n++] = *c;
    out[n] = 0;
}

int nx2_compat_attach(unsigned *count, unsigned max_modules) {
    compat_on = 0, guest_limit = *count, thin_bits = 0, host_mod_count = 0, thin_pool_patched = 0;
    FILE *off = fopen(NX2_F("nocompat"), "rb");
    if (off) {
        fclose(off);
        nx2_log("[compat] <folder>/nocompat is there: using the NUP's own sdk\n");
        return 0;
    }
    for (u64 addr = 0;;) {
        MemoryInfo mi;
        u32 page = 0;
        if (R_FAILED(svcQueryMemory(&mi, &page, addr))) break;
        u64 next = mi.addr + mi.size;
        if ((mi.type & 0xFF) == 3 && mi.perm == 5 && host_mod_count < STATIC_MAX) {
            u8 *base = (u8 *)mi.addr;
            const u64 rx_size = mi.size;
            u64 ro_size = 0, cur = mi.addr + rx_size;
            MemoryInfo ro;
            if (R_SUCCEEDED(svcQueryMemory(&ro, &page, cur)) && ro.addr == cur && (ro.type & 0xFF) == 3 && ro.perm == 1)
                ro_size = ro.size, cur += ro_size;
            u64 end_addr = cur;
            for (;;) {
                MemoryInfo rw;
                if (R_FAILED(svcQueryMemory(&rw, &page, end_addr)) || rw.addr != end_addr || (rw.type & 0xFF) != 4) break;
                end_addr += rw.size;
            }
            if (end_addr > cur && !parse_host_mod(&host_mods[host_mod_count], base, rx_size, ro_size, end_addr - mi.addr)) {
                const HostMod *hm = &host_mods[host_mod_count];
                nx2_log("[compat] static %u: at %p (rx %u KB, ro %u KB, rw %u KB, data %u KB), first=%x, syms=%u, svcs=%u, ro=\"%s\", soname=\"%s\"\n",
                        (u64)host_mod_count, (u64)hm->text, hm->rx_size >> 10, hm->ro_size >> 10, (hm->end - hm->data_off) >> 10,
                        (hm->bss_start - hm->data_off) >> 10, (u64)hm->first_word, hm->nsyms, (u64)hm->nsvcs, hm->ro_name, hm->soname);
                host_mod_count++;
                next = end_addr;
            }
        }
        if (next <= addr) break;
        addr = next;
    }

    int first_nss = -1, sdk_nss = -1, has_thin = 0;
    for (u32 i = 1; i < host_mod_count; i++) {
        if (!nx2_compat_is_nss_soname(host_mods[i].soname)) continue;
        if (first_nss < 0) first_nss = (int)i;
        if (nx2_compat_is_thin_mod(host_mods[i].ro_name, host_mods[i].soname)) has_thin = 1;
        if (nx2_compat_is_sdk_soname(host_mods[i].ro_name, host_mods[i].soname)) sdk_nss = (int)i;
    }
    if (first_nss < 0 || sdk_nss < 0 || !has_thin) {
        nx2_log("[compat] no host .nss compatibility stack found (need a 0100 host)\n");
        return 0;
    }
    const unsigned need = (unsigned)(sdk_nss - first_nss + 1);
    if (*count + need > max_modules) {
        nx2_log("[compat] %u compatibility modules don't fit in %u slots\n", (u64)need, (u64)max_modules);
        return 0;
    }

    // Wrap both nnCompat.nss and nnSdk.nss into whole.c image buffers so all syscalls (svcGetInfo heap bounds,
    // GSV worker TIPC 0x77->0x75, RomFS, AOC, saves, applet) go cleanly through nx2_svc.
    const unsigned base_count = *count;
    for (int i = first_nss; i < sdk_nss; i++) {
        HostMod *hm = &host_mods[i];
        short_nss_name(hm->soname, hm->name_buf, sizeof hm->name_buf, (u32)(i - first_nss));
        const unsigned slot = (*count)++;
        if (nx2_compat_is_thin_mod(hm->ro_name, hm->soname)) thin_bits |= 1u << slot;
        if (!strcmp(hm->soname, "nnCompatThin.nss")) {
            if (wrap_host_mod(hm, "nnCompatThin", &nx2_modules[slot], &nx2_images[slot]) != 0) {
                *count = base_count;
                return 0;
            }
            u8 *timg = (u8 *)nx2_images[slot].image;
            compat_dump_img_words(timg, hm->rx_size, "thin_a9c0", 0xa9c0, 10);
            for (u32 qoff = 0xa8e0u; qoff <= 0xa940u && qoff + 8u <= hm->rx_size; qoff += 0x20u) {
                if (*(const u32 *)(timg + qoff) == 0xd503237fu) {
                    *(u32 *)(timg + qoff) = 0xd2800000u;      // mov x0, #0
                    *(u32 *)(timg + qoff + 4) = 0xd65f03c0u;  // ret
                }
            }
            for (u32 off = 0; off + 4u <= hm->rx_size; off += 4u) {
                const u32 w = *(const u32 *)(timg + off);
                u32 nw = w;
                if ((w & 0x7fffffe0u) == 0x52b80000u) nw = (w & 0x8000001fu) | 0x52a60000u;
                else if ((w & 0xffffffe0u) == 0x320207e0u) nw = 0x320407e0u | (w & 0x1fu);
                else if ((w & 0xffffffe0u) == 0xb26207e0u) nw = 0xb26407e0u | (w & 0x1fu);
                if (nw != w) {
                    *(u32 *)(timg + off) = nw;
                    thin_pool_patched++;
                    nx2_log("[compat]   nnCompatThin +%x: patched 3GB->768MB (%08x -> %08x)\n", (u64)off, (u64)w, (u64)nw);
                }
            }
            for (u64 off = hm->rx_size; off + 8u <= hm->bss_start; off += 8u) {
                if (*(const u64 *)(timg + off) == 0xc0000000ull) {
                    *(u64 *)(timg + off) = 0x30000000ull;
                    thin_pool_patched++;
                    nx2_log("[compat]   nnCompatThin data +%x: patched 3GB->768MB\n", off);
                }
            }
            continue;
        }
        if (!strcmp(hm->soname, "nnCompat.nss")) {
            if (wrap_host_mod(hm, "nnCompat", &nx2_modules[slot], &nx2_images[slot]) != 0) {
                *count = base_count;
                return 0;
            }
            const u8 *cimg = nx2_images[slot].image;
            compat_dump_img_words(cimg, hm->rx_size, "1adae0", 0x1adb60, 6);
            compat_dump_img_words(cimg, hm->rx_size, "1ae3c0", 0x1ae440, 3);
            u32 movk_seen = 0;
            for (u32 off = 0x1ae3c0; off + 4 <= 0x1ae480 && (u64)off + 4 <= hm->rx_size; off += 4) {
                const u32 w = *(const u32 *)(cimg + off);
                if ((w & 0xFFE00000u) == 0xF2C00000u) {
                    const u32 imm = (w >> 5) & 0xFFFFu;
                    movk_seen++;
                    if (movk_seen == 2 && imm >= 1 && imm <= 8) tipc77_reply_words = imm;
                }
            }
            nx2_log("[compat]   nnCompat +1ae3c0 TIPC 0x77 expected reply_words=%u\n", (u64)tipc77_reply_words);
            continue;
        }
        nx2_modules[slot] = (Nx2Module){
            hm->name_buf, hm->text, hm->text + hm->data_off, hm->data_off, hm->end,
            hm->mod0, hm->dynamic, hm->dynsym, hm->nsyms, hm->dynstr, hm->dynstr_size, hm->module_object
        };
        nx2_images[slot] = (Nx2Image){0};
        nx2_log("[compat] attached in-place %s at %p (syms=%u, svcs=%u)\n", hm->name_buf, (u64)hm->text, hm->nsyms, (u64)hm->nsvcs);
        if (hm->nsvcs && hm->nsvcs <= 32) {
            for (u64 a = 0; a + 4 <= hm->rx_size; a += 4) {
                const u32 w = *(const u32 *)(hm->text + a);
                if ((w & 0xFFE0001Fu) == 0xD4000001u)
                    nx2_log("[compat]   %s raw svc 0x%02x at +%x\n", hm->name_buf, (u64)(w >> 5 & 0xFFFF), a);
            }
        }
    }

    const unsigned sdk_slot = (*count)++;
    if (wrap_host_mod(&host_mods[sdk_nss], "sdk", &nx2_modules[sdk_slot], &nx2_images[sdk_slot]) != 0) {
        *count = base_count;
        return 0;
    }
    compat_on = 1;
    return 1;
}

u32 nx2_compat_tipc77_reply_words(void) { return tipc77_reply_words; }
int nx2_compat_pool_trimmed(void) { return thin_pool_patched > 0; }

int nx2_compat_active(void) { return compat_on; }

int nx2_compat_is_guest(const Nx2Module *m) {
    if (!compat_on) return 1;
    const unsigned idx = (unsigned)(m - nx2_modules);
    return idx < guest_limit;
}

int nx2_compat_is_thin(const Nx2Module *m) {
    if (!compat_on) return 0;
    const unsigned idx = (unsigned)(m - nx2_modules);
    return idx < 32 && ((thin_bits >> idx) & 1u) != 0;
}
#endif
