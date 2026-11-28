// The loader: what rtld, the console's first module, does for a game, done for modules that are part of this program.
//   1. each module's relocations (its dynamic section's RELA, JMPREL and RELR tables), a module address becoming a pointer through
//      nx2_host, since a module's data is no longer after its code;
//   2. symbols between modules (main's imports from sdk), first definition in load order;
//   3. rtld's record of each module (ModuleObject), linked in a list the SDK walks (nn::ro, the unwinder);
//   4. the start: the functions rtld calls by name, in its order, ending in nnMain.
// Written from the open reimplementation of rtld's behaviour (oss-rtld); the ModuleObject's layout is the part most likely to differ
// between SDK versions.
#include <switch.h>

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#include "compat_elf.h"
#include "nx2.h"

typedef struct {
    s64 tag;
    u64 val;
} Dyn;
typedef struct {
    u32 name;
    u8 info, other;
    u16 shndx;
    u64 value, size;
} Sym;
typedef struct {
    u64 offset, info;
    s64 addend;
} Rela;

// (libounce's headers have these names as macros since it loads shared libraries itself, 20261123: this file's own are kept)
#undef DT_PLTRELSZ
#undef DT_HASH
#undef DT_STRTAB
#undef DT_SYMTAB
#undef DT_RELA
#undef DT_RELASZ
#undef DT_STRSZ
#undef DT_SONAME
#undef DT_INIT
#undef DT_FINI
#undef DT_REL
#undef DT_RELSZ
#undef DT_JMPREL
#undef DT_INIT_ARRAY
#undef DT_INIT_ARRAYSZ
#undef DT_RELRSZ
#undef DT_RELR
#undef DT_PLTGOT
#undef DT_RELACOUNT
enum { DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6, DT_RELA = 7, DT_RELASZ = 8, DT_STRSZ = 10, DT_INIT = 12, DT_FINI = 13,
       DT_SONAME = 14, DT_REL = 17, DT_RELSZ = 18, DT_JMPREL = 23, DT_INIT_ARRAY = 25, DT_INIT_ARRAYSZ = 27, DT_RELRSZ = 35, DT_RELR = 36,
       DT_PLTGOT = 3, DT_RELACOUNT = 0x6ffffff9 };
enum { R_ABS64 = 257, R_GLOB_DAT = 1025, R_JUMP_SLOT = 1026, R_RELATIVE = 1027 };

// rtld's record of a module (oss-rtld's ModuleObject), which the module reserves in its bss
typedef struct ModuleObject {
    struct ModuleObject *next, *prev;
    void *rela_or_rel_plt, *rela_or_rel;
    u8 *module_base;
    Dyn *dynamic;
    u64 is_rela;
    u64 rela_or_rel_plt_size;
    void (*dt_init)(void);
    void (*dt_fini)(void);
    u32 *hash_bucket, *hash_chain;
    char *dynstr;
    Sym *dynsym;
    u64 dynstr_size;
    void **got;
    u64 rela_dyn_size, rel_dyn_size, rel_count, rela_count, hash_nchain_value, hash_nbucket_value;
    void *got_stub_ptr;
} ModuleObject;
static struct {
    ModuleObject *next, *prev;
} module_list;  // (a list head, as rtld's g_pAutoLoadList points at)

// The same record as a Switch 2 game's SDK has it (SDK 20: the module's first word is 1, tools/game2.py). Read from that SDK's own
// nn::ro::LoadModule, which fills one for each module it loads (A game's sdk+1567ac on; 2026-11-25): the
// module's base and its dynamic section are 8 bytes further on than in the record above, with a pointer more before them; whether
// the relocations are RELA is a bit of a byte of flags near the end, not a word of its own; the fields from the PLT's size to the
// GOT's stub are where they were; and after them are the module's name's place, a size, the SDK's number and the flags. With the
// older record, that SDK took the dynamic section for the base when it went over the game's modules as one of the game's own was
// unloaded (nn::ro::UnloadModule), and the game ended with a data abort.
typedef struct {
    ModuleObject *next, *prev;                    // 0x00
    void *rela_plt, *rela, *rel;                  // 0x10
    u8 *module_base;                              // 0x28
    Dyn *dynamic;                                 // 0x30
    u64 rela_plt_size;                            // 0x38
    void (*dt_init)(void);                        // 0x40
    void (*dt_fini)(void);                        // 0x48
    void *hash_bucket;                            // 0x50  (SysV: the buckets; GNU: the bloom filter)
    u64 hash_chain;                               // 0x58  (SysV: the chains' address; GNU: the bloom filter's size, 32 bits)
    char *dynstr;                                 // 0x60
    Sym *dynsym;                                  // 0x68
    u64 dynstr_size;                              // 0x70
    void **got;                                   // 0x78
    u64 rela_dyn_size, rel_dyn_size, rel_count, rela_count;  // 0x80
    u64 hash_nchain;                              // 0xA0  (GNU: the bloom filter's shift)
    u64 hash_nbucket;                             // 0xA8  (GNU: the hash table's address)
    u64 soname;                                   // 0xB0
    u64 size;                                     // 0xB8
    u8 sdk, pad[2], flags;                        // 0xC0: 20; 0xC3: 1 bound as called, 2 RELA, 4 bound at load, 16 a GNU hash table
    u32 pad2;
    u64 stub;                                     // 0xC8
} ModuleObject20;

// ---------------------------------------------------------------- symbols
typedef struct {
    const char *name;
    void *addr;
} Entry;
static Entry *table;
static u32 table_mask;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
static Entry *native_table;
static u32 native_mask;
static const u32 *compat_gnu[20];
static int compat_std_alloc_native, compat_vi_sdk, compat_hid_native, compat_audio_native;
#endif

static u32 hash_of(const char *s) {
    u32 h = 2166136261u;
    for (; *s; s++) h = (h ^ (u8)*s) * 16777619u;
    return h;
}
static const Sym *sym_at(const Nx2Module *m, u64 i) { return (const Sym *)nx2_host(m, m->dynsym) + i; }
static const char *name_of(const Nx2Module *m, const Sym *s) { return (const char *)nx2_host(m, m->dynstr) + s->name; }

static int entry_insert(Entry *tab, u32 mask, const char *name, void *addr) {
    u32 h = hash_of(name) & mask;
    while (tab[h].name && strcmp(tab[h].name, name)) h = (h + 1) & mask;
    if (tab[h].name) return 0;  // an earlier module has it
    tab[h].name = name;
    tab[h].addr = addr;
    return 1;
}

static void add_mod_syms(Entry *tab, u32 mask, const Nx2Module *m, u64 *defined) {
    for (u64 i = 1; i < m->nsyms; i++) {
        const Sym *s = sym_at(m, i);
        if (!s->shndx || (s->info >> 4) == 0) continue;  // undefined here, or local
        if ((s->other & 3) == 1 || (s->other & 3) == 2) continue;  // (kept to its own module: not for the others to find)
        const char *sname = name_of(m, s);
        if (nx2_compat_is_mod_boundary_sym(sname)) continue;
        if (entry_insert(tab, mask, sname, nx2_host(m, s->value)) && defined) (*defined)++;
    }
}

static void build_table(void) {
    u64 total = 0;
    for (unsigned k = 0; k < nx2_module_count; k++) total += nx2_modules[k].nsyms;
    u32 size = 1024;
    while (size < total + total / 4) size <<= 1;  // (no larger than it must be: the memory is the game's; main.c)
    table = calloc(size, sizeof *table);
    table_mask = size - 1;
    u64 defined = 0;
    for (unsigned k = 0; k < nx2_module_count; k++) add_mod_syms(table, table_mask, &nx2_modules[k], &defined);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (nx2_compat_active()) {
        // Native .nss modules (nnCompatThin outbound imports, nnCompat, opengl, sdk) bind against
        // [guest main/subsdk*] -> [nnCompat, opengl, sdk] -> [nnCompatTrampoline, nnCompatThin]
        // so Switch 2 SDK 20 structures never hit nnCompatThin's Switch 1 wrappers, while pfnc_nvn* still resolves.
        native_table = calloc(size, sizeof *native_table);
        native_mask = size - 1;
        for (unsigned k = 0; k < nx2_module_count; k++)
            if (nx2_compat_is_guest(&nx2_modules[k])) add_mod_syms(native_table, native_mask, &nx2_modules[k], NULL);
        for (unsigned k = 0; k < nx2_module_count; k++)
            if (!nx2_compat_is_guest(&nx2_modules[k]) && !nx2_compat_is_thin(&nx2_modules[k]) && strcmp(nx2_modules[k].name, "guestsdk"))
                add_mod_syms(native_table, native_mask, &nx2_modules[k], NULL);
        for (unsigned k = 0; k < nx2_module_count; k++)
            if (!nx2_compat_is_guest(&nx2_modules[k]) && nx2_compat_is_thin(&nx2_modules[k]))
                add_mod_syms(native_table, native_mask, &nx2_modules[k], NULL);
        u32 ro_logged = 0;
        for (unsigned k = 0; k < nx2_module_count && k < 20; k++) {
            const Nx2Module *m = &nx2_modules[k];
            for (const Dyn *d = (const Dyn *)nx2_host(m, m->dynamic); d->tag; d++)
                if (d->tag == 0x6ffffef5) compat_gnu[k] = (const u32 *)nx2_host(m, d->val);
            if (nx2_compat_is_guest(m) || !strcmp(m->name, "guestsdk")) continue;
            for (u64 i = 1; i < m->nsyms && ro_logged < 48; i++) {
                const Sym *s = sym_at(m, i);
                if (!s->shndx) continue;
                const char *sn = name_of(m, s);
                const int ro_detail = !strncmp(sn, "_ZN2nn2vi", 9);
                if (ro_detail) {
                    nx2_log("[compat] sym %s+%x (sz=%x): %s\n", m->name, s->value, s->size, sn);
                    ro_logged++;
                }
            }
        }
        {
            const char *m1 = "?", *m2 = "?";
            u64 o1 = 0, o2 = 0;
            void *s_c1 = nx2_symbol("_ZN2nn3mem17StandardAllocatorC1Ev");
            void *s_i4 = nx2_symbol("_ZN2nn3mem17StandardAllocator10InitializeEPvmb");
            if (s_c1) nx2_where((u64)s_c1, &m1, &o1);
            if (s_i4) nx2_where((u64)s_i4, &m2, &o2);
            compat_std_alloc_native = strcmp(m1, m2) != 0;
            nx2_log("[compat] StandardAllocator C1=%s+%x, Init4=%s+%x (force_native=%u)\n",
                    m1, o1, m2, o2, (u64)compat_std_alloc_native);
        }
        {
            const char *mv1 = "?", *mv2 = "?", *mv3 = "?", *mv4 = "?";
            u64 ov1 = 0, ov2 = 0, ov3 = 0, ov4 = 0;
            void *sv1 = nx2_symbol("_ZN2nn2vi10InitializeEv");
            void *sv2 = nx2_symbol("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE");
            void *sv3 = nx2_symbol("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE");
            void *sv4 = nx2_symbol("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE");
            if (sv1) nx2_where((u64)sv1, &mv1, &ov1);
            if (sv2) nx2_where((u64)sv2, &mv2, &ov2);
            if (sv3) nx2_where((u64)sv3, &mv3, &ov3);
            if (sv4) nx2_where((u64)sv4, &mv4, &ov4);
            compat_vi_sdk = strcmp(mv1, mv2) != 0 || strcmp(mv1, mv3) != 0 || strcmp(mv1, mv4) != 0;
            nx2_log("[compat] nn::vi Init=%s+%x Open=%s+%x Layer=%s+%x Win=%s+%x (force_sdk=%u)\n",
                    mv1, ov1, mv2, ov2, mv3, ov3, mv4, ov4, (u64)compat_vi_sdk);

            const char *mh1 = "?", *mh2 = "?", *ma1 = "?", *ma2 = "?";
            u64 oh1 = 0, oh2 = 0, oa1 = 0, oa2 = 0;
            void *sh1 = nx2_symbol("_ZN2nn3hid14InitializeNpadEv");
            void *sh2 = nx2_symbol("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj");
            void *sa1 = nx2_symbol("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm");
            void *sa2 = nx2_symbol("_ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE");
            if (sh1) nx2_where((u64)sh1, &mh1, &oh1);
            if (sh2) nx2_where((u64)sh2, &mh2, &oh2);
            if (sa1) nx2_where((u64)sa1, &ma1, &oa1);
            if (sa2) nx2_where((u64)sa2, &ma2, &oa2);
            compat_hid_native = strcmp(mh1, mh2) != 0;
            compat_audio_native = strcmp(ma1, ma2) != 0;
            nx2_log("[compat] hid Init=%s+%x State=%s+%x (split=%u) | audio Open=%s+%x Start=%s+%x (split=%u)\n",
                    mh1, oh1, mh2, oh2, (u64)compat_hid_native, ma1, oa1, ma2, oa2, (u64)compat_audio_native);
        }
    }
#endif
    nx2_log("[load] %u symbols defined in %u modules\n", defined, (u64)nx2_module_count);
}

void *nx2_symbol(const char *name) {
    for (u32 h = hash_of(name) & table_mask; table[h].name; h = (h + 1) & table_mask)
        if (!strcmp(table[h].name, name)) return table[h].addr;
    return NULL;
}

#if defined(NX2_LOADER) && defined(__SWITCH2__)
static void *nx2_native_symbol(const char *name) {
    if (!native_table) return nx2_symbol(name);
    for (u32 h = hash_of(name) & native_mask; native_table[h].name; h = (h + 1) & native_mask)
        if (!strcmp(native_table[h].name, name)) return native_table[h].addr;
    return NULL;
}

static void *mod_lookup_sym(unsigned k, const char *name) {
    const Nx2Module *m = &nx2_modules[k];
    const u32 *gh = k < 20 ? compat_gnu[k] : NULL;
    if (gh && gh[0]) {
        u32 h = 5381;
        for (const u8 *c = (const u8 *)name; *c; c++) h = h * 33 + *c;
        const u32 nbuckets = gh[0], symoffset = gh[1], maskwords = gh[2];
        const u64 *bloom = (const u64 *)(gh + 4);
        const u32 *buckets = (const u32 *)(bloom + maskwords);
        const u32 *chains = buckets + nbuckets;
        u32 idx = buckets[h % nbuckets];
        if (idx < symoffset) return NULL;
        for (; idx < m->nsyms; idx++) {
            const u32 ch = chains[idx - symoffset];
            if ((ch | 1u) == (h | 1u)) {
                const Sym *s = sym_at(m, idx);
                if (s->shndx && (s->info >> 4) != 0 && (s->other & 3) != 1 && (s->other & 3) != 2 &&
                    !strcmp(name_of(m, s), name))
                    return (void *)nx2_host(m, s->value);
            }
            if (ch & 1u) break;
        }
        return NULL;
    }
    for (u64 i = 1; i < m->nsyms; i++) {
        const Sym *s = sym_at(m, i);
        if (!s->shndx || (s->info >> 4) == 0 || (s->other & 3) == 1 || (s->other & 3) == 2) continue;
        if (!strcmp(name_of(m, s), name)) return (void *)nx2_host(m, s->value);
    }
    return NULL;
}

static void *compat_resolve_next(u64 caller_raw, const char *sym_name) {
    if (!sym_name || !*sym_name) return NULL;
    const u64 caller = caller_raw & ((1ull << 39) - 1);
    unsigned start = 0;
    int found_caller = 0;
    for (unsigned k = 0; k < nx2_module_count; k++) {
        const Nx2Module *m = &nx2_modules[k];
        if (!strcmp(m->name, "guestsdk") || !m->text) continue;
        if (caller >= (u64)m->text && caller < (u64)m->text + m->end) {
            start = k + 1;
            found_caller = 1;
            break;
        }
    }
    if (!found_caller) {
        for (unsigned k = 0; k < nx2_module_count; k++)
            if (nx2_compat_is_thin(&nx2_modules[k])) start = k + 1;
    }
    void *hit = NULL;
    unsigned hit_k = 0;
    for (unsigned k = start; k < nx2_module_count && !hit; k++) {
        if (!strcmp(nx2_modules[k].name, "guestsdk")) continue;
        hit = mod_lookup_sym(k, sym_name);
        if (hit) hit_k = k;
    }
    for (unsigned k = 0; k < nx2_module_count && !hit; k++) {
        if (!nx2_compat_is_guest(&nx2_modules[k])) continue;
        hit = mod_lookup_sym(k, sym_name);
        if (hit) hit_k = k;
    }
    for (unsigned k = 0; k < nx2_module_count && !hit; k++) {
        if (strcmp(nx2_modules[k].name, "guestsdk")) continue;
        hit = mod_lookup_sym(k, sym_name);
        if (hit) hit_k = k;
    }
    static u32 logged, missed;
    const u32 n = __atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED);
    if (!hit && __atomic_add_fetch(&missed, 1, __ATOMIC_RELAXED) <= 32)
        nx2_log("[compat] LookupNextSymbolForCompat(\"%s\") from %p (start=%u): NOT FOUND\n", sym_name, caller, (u64)start);
    else if (hit && (n <= 32 || (n & (n - 1)) == 0))
        nx2_log("[compat] LookupNextSymbolForCompat #%u (\"%s\") -> %s+%x\n",
                (u64)n, sym_name, nx2_modules[hit_k].name, (u64)hit - (u64)nx2_modules[hit_k].text);
    return hit;
}

static int c_ends_nss(const char *s) {
    if (!s) return 0;
    size_t n = strlen(s);
    return n >= 4 && !strcmp(s + n - 4, ".nss");
}

static u32 compat_lookup_out_name(u64 *out, const char *name) {
    void *v = compat_resolve_next((u64)__builtin_return_address(0), name);
    if (out) *out = (u64)v;
    return v ? 0 : 0xA16;
}
static u32 compat_lookup_out_from_name(u64 *out, u64 from_arg, const char *name) {
    void *v = compat_resolve_next(from_arg ? from_arg : (u64)__builtin_return_address(0), name);
    if (out) *out = (u64)v;
    return v ? 0 : 0xA16;
}
static u32 compat_lookup_out_str2(u64 *out, const char *a, const char *b) {
    const char *sym = c_ends_nss(b) ? a : c_ends_nss(a) ? b : a;
    void *v = compat_resolve_next((u64)__builtin_return_address(0), sym);
    if (out) *out = (u64)v;
    return v ? 0 : 0xA16;
}
static u64 compat_lookup_ret_name(const char *name) {
    return (u64)compat_resolve_next((u64)__builtin_return_address(0), name);
}
static u64 compat_lookup_ret_from_name(u64 from_arg, const char *name) {
    return (u64)compat_resolve_next(from_arg ? from_arg : (u64)__builtin_return_address(0), name);
}
static u64 compat_lookup_ret_str2(const char *a, const char *b) {
    const char *sym = c_ends_nss(b) ? a : c_ends_nss(a) ? b : a;
    return (u64)compat_resolve_next((u64)__builtin_return_address(0), sym);
}
static u32 compat_lookup_name_out(const char *name, u64 *out) {
    void *v = compat_resolve_next((u64)__builtin_return_address(0), name);
    if (out) *out = (u64)v;
    return v ? 0 : 0xA16;
}

static void compat_dump_mod_code(const char *mod_name, u64 off) {
    for (unsigned k = 0; k < nx2_module_count; k++) {
        if (strcmp(nx2_modules[k].name, mod_name)) continue;
        const u64 base_off = off >= 0x140u ? (off - 0x140u) & ~0x1full : 0;
        for (u32 r = 0; r < 16; r++) {
            const u64 roff = base_off + (u64)r * 32u;
            if (roff + 32u > nx2_modules[k].data_off) break;
            const u32 *w = (const u32 *)(nx2_modules[k].text + roff);
            nx2_log("[diag]     %s+%x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    mod_name, roff, (u64)w[0], (u64)w[1], (u64)w[2], (u64)w[3],
                    (u64)w[4], (u64)w[5], (u64)w[6], (u64)w[7]);
        }
        break;
    }
}

static void compat_log_bt(u64 lr_raw) {
    const char *m = "?";
    u64 off = lr_raw & ((1ull << 39) - 1);
    nx2_where(off, &m, &off);
    nx2_log("[diag]   caller 0: %s+%x\n", m, off);
    int main_dumped = 0;
    const u64 *fp = __builtin_frame_address(0);
    for (int i = 1; i < 12 && fp && !((u64)fp & 7) && (u64)fp > 0x10000; i++) {
        const u64 ret = fp[1] & ((1ull << 39) - 1);
        m = "?", off = ret;
        nx2_where(ret, &m, &off);
        nx2_log("[diag]   caller %d: %s+%x\n", (s64)i, m, off);
        if (!strcmp(m, "main") && main_dumped < 2) {
            main_dumped++;
            compat_dump_mod_code("main", off);
        }
        if (fp[0] <= (u64)fp || fp[0] - (u64)fp > 0x400000) break;
        fp = (const u64 *)fp[0];
    }
}

u64 nx2_compat_1b6e40_lr, nx2_compat_1b6e2c_epilogue, nx2_compat_4143028_slot;
extern void nx2_compat_abort_void_trampoline(void);

__attribute__((noreturn)) static void compat_abort_finish(void) {
    __builtin_trap();
}

void nx2_compat_abort_void_real(void) {
    nx2_log("[diag] AbortImpl()\n");
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_abort_res(const u32 *res) {
    const u32 r = res ? *res : 0;
    nx2_log("[diag] AbortImpl(Result=0x%x, mod=%u, desc=%u)\n", (u64)r, (u64)(r & 0x1FF), (u64)((r >> 9) & 0x1FFF));
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_abort_cfl(const char *cond, const char *fn, const char *file, int line) {
    nx2_log("[diag] AbortImpl(cond=\"%s\", fn=\"%s\", %s:%d)\n",
            cond ? cond : "", fn ? fn : "", file ? file : "", (s64)line);
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_abort_cfl_fmt(const char *cond, const char *fn, const char *file, int line, const char *fmt) {
    nx2_log("[diag] AbortImpl(cond=\"%s\", fn=\"%s\", %s:%d, fmt=\"%s\")\n",
            cond ? cond : "", fn ? fn : "", file ? file : "", (s64)line, fmt ? fmt : "");
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_abort_cfl_res(const char *cond, const char *fn, const char *file, int line, const u32 *res, const char *fmt) {
    const u32 r = res ? *res : 0;
    nx2_log("[diag] AbortImpl(Result=0x%x mod=%u desc=%u, cond=\"%s\", fn=\"%s\", %s:%d, fmt=\"%s\")\n",
            (u64)r, (u64)(r & 0x1FF), (u64)((r >> 9) & 0x1FFF),
            cond ? cond : "", fn ? fn : "", file ? file : "", (s64)line, fmt ? fmt : "");
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_abort_cfl_res_exc(const char *cond, const char *fn, const char *file, int line, const u32 *res, const void *exc, const char *fmt) {
    (void)exc;
    const u32 r = res ? *res : 0;
    nx2_log("[diag] VAbortImpl(Result=0x%x mod=%u desc=%u, cond=\"%s\", fn=\"%s\", %s:%d, fmt=\"%s\")\n",
            (u64)r, (u64)(r & 0x1FF), (u64)((r >> 9) & 0x1FFF),
            cond ? cond : "", fn ? fn : "", file ? file : "", (s64)line, fmt ? fmt : "");
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void compat_assert_fail(int kind, const char *cond, const char *fn, const char *file, int line, const char *fmt) {
    nx2_log("[diag] OnAssertionFailure(kind=%d, cond=\"%s\", fn=\"%s\", %s:%d, fmt=\"%s\")\n",
            (s64)kind, cond ? cond : "", fn ? fn : "", file ? file : "", (s64)line, fmt ? fmt : "");
    compat_log_bt((u64)__builtin_return_address(0));
    compat_abort_finish();
}

static void *compat_diag_override(const char *name) {
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEv")) return nx2_compat_abort_void_trampoline;
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKNS_6ResultE") ||
        !strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKNS_6ResultEPKNS_2os17UserExceptionInfoE"))
        return compat_abort_res;
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i")) return compat_abort_cfl;
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iS3_z")) return compat_abort_cfl_fmt;
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultES3_z")) return compat_abort_cfl_res;
    if (!strcmp(name, "_ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_z") ||
        !strcmp(name, "_ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_RSt9__va_list"))
        return compat_abort_cfl_res_exc;
    if (!strcmp(name, "_ZN2nn4diag6detail18OnAssertionFailureENS0_13AssertionTypeEPKcS4_S4_iS4_z"))
        return compat_assert_fail;
    return NULL;
}

static void *compat_lookup_override(const Nx2Module *m, const char *name) {
    const char *p = strstr(name, "LookupNextSymbolForCompat");
    const char *sig = p ? p + 25 : NULL;
    if (!sig) {
        p = strstr(name, "16LookupNextSymbolE");
        if (p) sig = p + 18;
    }
    if (!sig) return NULL;
    void *fn = NULL;
    if (!strcmp(sig, "EPmPKc") || !strcmp(sig, "EPPvPKc")) fn = compat_lookup_out_name;
    else if (!strcmp(sig, "EPmPKvPKc") || !strcmp(sig, "EPmPvPKc") || !strcmp(sig, "EPmmPKc") ||
             !strcmp(sig, "EPPvPKvPKc") || !strcmp(sig, "EPPvPvPKc") || !strcmp(sig, "EPPvmPKc"))
        fn = compat_lookup_out_from_name;
    else if (!strcmp(sig, "EPmPKcS1_") || !strcmp(sig, "EPPvPKcS1_")) fn = compat_lookup_out_str2;
    else if (!strcmp(sig, "EPKc")) fn = compat_lookup_ret_name;
    else if (!strcmp(sig, "EPKvPKc") || !strcmp(sig, "EPvPKc") || !strcmp(sig, "EmPKc")) fn = compat_lookup_ret_from_name;
    else if (!strcmp(sig, "EPKcS0_")) fn = compat_lookup_ret_str2;
    else if (!strcmp(sig, "EPKcPm") || !strcmp(sig, "EPKcPPv")) fn = compat_lookup_name_out;
    nx2_log("[compat] %s imports %s (sig=\"%s\", hooked=%u)\n", m->name, name, sig, (u64)(fn != NULL));
    return fn;
}

void *nx2_compat_std_alloc_symbol(const char *name) {
    return nx2_native_symbol(name);
}
void *nx2_compat_sdk_symbol(const char *name) {
    for (unsigned k = 0; k < nx2_module_count; k++)
        if (!strcmp(nx2_modules[k].name, "sdk")) return mod_lookup_sym(k, name);
    return NULL;
}
int nx2_compat_vi_force_sdk(void) {
    return compat_vi_sdk;
}
#endif

int nx2_where(u64 host, const char **module, u64 *offset) {
#ifdef __SWITCH2__
    host &= (1ull << 39) - 1;  // (a Switch 2 game signs its return addresses: the high bits are the signature)
#endif
    for (unsigned k = 0; k < nx2_module_count; k++) {
        const Nx2Module *m = &nx2_modules[k];
        if (host >= (u64)m->text && host < (u64)m->text + m->data_off) {
            *module = m->name, *offset = host - (u64)m->text;
            return 1;
        }
        if (host >= (u64)m->data && host < (u64)m->data + (m->end - m->data_off)) {
            *module = m->name, *offset = host - (u64)m->data + m->data_off;
            return 1;
        }
    }
    return 0;
}

// (the SDK's own way into the modules a game loads as it runs: nn::ro leaves its function for it where rtld would look, below)
static void *manual_lookup;
// a symbol no module has, called: said, and the game ends
static void unresolved(void) {
    nx2_log("[load] the game called a function no module defines (returning to %p)\n", (u64)__builtin_return_address(0));
    nx2_crash("the game called a function that none of its modules has (the log's lines \"no module defines\" name what was missing)");
    nx2_exit();
}

// ---------------------------------------------------------------- calls between modules, in the log
// Each PLT slot of the game's own modules (not the SDK's: its calls to itself are too many) goes through a small piece of code
// (svc_entry.s) that says here which slot it was. From nnMain on, a slot's first call is logged, with where it was called from: when
// the game ends without a word (a fault ends the program at once on a Switch 2), the last of these lines says how far it got.
#define PLT_MAX 8192
extern const u32 nx2_plt_pool[];
static struct {
    void *target;
    const char *name;
    u32 calls;
    u64 *slot;  // the module's own slot that was pointed here, to be given the function itself once its first call is said
} plt[PLT_MAX];
static u32 plt_count;
static int plt_on, plt_nnmain;
static int plt_budget = 4000;

static u32 compat_atomic_locks[64];
void nx2_compat_atomic_load(size_t size, const void *src, void *dst, int model) {
    (void)model;
    if (size == 1) { *(u8 *)dst = __atomic_load_n((const u8 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 2) { *(u16 *)dst = __atomic_load_n((const u16 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 4) { *(u32 *)dst = __atomic_load_n((const u32 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 8) { *(u64 *)dst = __atomic_load_n((const u64 *)src, __ATOMIC_SEQ_CST); return; }
    u32 *lk = &compat_atomic_locks[((u64)src >> 4) & 63];
    while (__atomic_exchange_n(lk, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    const u8 *s = (const u8 *)src;
    u8 *d = (u8 *)dst;
    for (size_t i = 0; i < size; i++) d[i] = s[i];
    __atomic_store_n(lk, 0, __ATOMIC_RELEASE);
}
void nx2_compat_atomic_store(size_t size, void *dst, const void *src, int model) {
    (void)model;
    if (size == 1) { __atomic_store_n((u8 *)dst, *(const u8 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 2) { __atomic_store_n((u16 *)dst, *(const u16 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 4) { __atomic_store_n((u32 *)dst, *(const u32 *)src, __ATOMIC_SEQ_CST); return; }
    if (size == 8) { __atomic_store_n((u64 *)dst, *(const u64 *)src, __ATOMIC_SEQ_CST); return; }
    u32 *lk = &compat_atomic_locks[((u64)dst >> 4) & 63];
    while (__atomic_exchange_n(lk, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    const u8 *s = (const u8 *)src;
    u8 *d = (u8 *)dst;
    for (size_t i = 0; i < size; i++) d[i] = s[i];
    __atomic_store_n(lk, 0, __ATOMIC_RELEASE);
}

// <folder>/peek: "module offset [offset ...]", all hex: the 8 bytes at that place of the module, and then, each taken as an
// address, the 8 bytes that many further on; said at every look of the watcher's, and at every call <folder>/tracein logs. For a
// game that ends reading through an object of its own: which link of the chain is the empty one, and when it is filled.
static int peek_count = -1;
static char peek_module[16];
static unsigned long long peek_at[6];
static void peek_values(u64 *v, int *bad) {
    u64 at = 0;
    *bad = -1;
    for (unsigned q = 0; q < nx2_module_count; q++) {  // (the module's place: its code, or its data past data_off)
        const Nx2Module *pm = &nx2_modules[q];
        if (strcmp(pm->name, peek_module)) continue;
        at = peek_at[0] < pm->data_off ? (u64)pm->text : (u64)pm->data - pm->data_off;
    }
    for (int k = 0; k < peek_count; k++) {
        v[k] = 0;
        if (!at || *bad >= 0) continue;
        at += peek_at[k];
        MemoryInfo info;
        u32 page;
        if (R_FAILED(svcQueryMemory(&info, &page, at)) || !(info.perm & Perm_R)) {
            *bad = k;
            continue;
        }
        v[k] = *(const volatile u64 *)at;
        at = v[k];
    }
}
static void nx2_peek_say(int look) {  // (the watcher's thread: the file is read here, with the C library)
    if (peek_count < 0) {
        peek_count = 0;
        FILE *f = fopen(NX2_F("peek"), "rb");
        if (f) {
            int n = 0;
            if (fscanf(f, "%15s", peek_module) == 1)
                while (n < 6 && fscanf(f, "%llx", &peek_at[n]) == 1) n++;
            fclose(f);
            peek_count = n;
        }
    }
    if (peek_count <= 0) return;
    u64 v[6] = {0};
    int bad;
    peek_values(v, &bad);
    nx2_log("[peek] look %d: %x %x %x %x (no memory at link %d)" "\n", (s64)look, v[0], v[1], v[2], v[3], (s64)bad);
}
static void nx2_peek_at_call(void) {  // (a thread of the game's: system calls and the log only)
    if (peek_count <= 0) return;
    u64 v[6] = {0};
    int bad;
    peek_values(v, &bad);
    nx2_log("[peek] at that call: %x %x %x %x (no memory at link %d)" "\n", v[0], v[1], v[2], v[3], (s64)bad);
}

char nx2_trace[96];
int nx2_trace_on;  // 0: off; 1: waiting for the function named; 2: every call is logged
char nx2_tracein_module[16];
u64 nx2_tracein[16];
int nx2_tracein_count;
u64 nx2_tracebt;
u32 nx2_tracebt_thread;
static int tracebt_budget = 600;
u64 nx2_traceat;  // (<folder>/traceat: a call from this offset of the traced module turns the log of every call on)
// <folder>/slow: the calls of functions whose name has the file's text in it each wait a little first, one thread at a time (with
// "!" first: the calls of every other function). For a game that ends at no fixed place when it runs at its own speed and doesn't
// when every call is logged: which calls have to be kept apart.
char nx2_slow[64];
static u32 slow_lock;

static int trace_budget = 800;
int nx2_net_on;  // (netwatch.c: a computer is being told; every call between modules is put in the ring it sends)
void *nx2_plt_called(u32 i, u64 from) {
#ifdef __SWITCH2__  // (the ring is the Switch 2 port's: nvnwatch.c)
    if (nx2_net_on) {
        const u32 at = __atomic_fetch_add(&nx2_nvn_ring_in, 1, __ATOMIC_RELAXED) % NX2_NVN_RING;
        u64 tls;
        __asm__("mrs %0, tpidrro_el0" : "=r"(tls));
        nx2_nvn_ring[at] = (struct nx2_nvn_mark){.thread = tls, .a = from, .b = (u64)plt[i].target, .r = 0, .call = i, .what = 0xFFFF, .phase = 2};
    }
#endif
    // A function no module had when the program was put together: looked for again now that it is called. A game whose own code
    // is a module it loads as it runs has its first module call into that one, and on its console the call is bound at its first
    // use, among the modules loaded by then (rtld's lazy binding, which asks nn::ro for those it loaded). Bound to the end of the
    // program from the start, as this was, such a game ended at that call (report, 2026-11-25).
    if (plt[i].target == (void *)unresolved) {
        void *v = nx2_symbol(plt[i].name);
        if (!v && manual_lookup) v = (void *)((u64 (*)(const char *))manual_lookup)(plt[i].name);
        if (v) {
            nx2_log("[load] %s, which no module had at the start, is in a module loaded since: bound now" "\n", plt[i].name);
            plt[i].target = v;
        } else {
            nx2_log("[load] the game called %s, which no module defines" "\n", plt[i].name);
            nx2_crash("the game called a function that none of its modules has (the log's last \"[load]\" line names it)");
            nx2_exit();
        }
    }
    if (nx2_tracein_count && plt_on) {  // (<folder>/tracein: the calls made from chosen stretches of a module's code, every one)
        const char *module = "?";
        u64 off = from;
        if (nx2_where(from, &module, &off) && !strcmp(module, nx2_tracein_module))
            for (int k = 0; k < nx2_tracein_count; k++)
                if (off >= nx2_tracein[2 * k] && off < nx2_tracein[2 * k + 1]) {
                    u64 tls;
                    __asm__("mrs %0, tpidrro_el0" : "=r"(tls));
                    nx2_log("[in] %s, from %s+%x, on thread %x" "\n", plt[i].name, module, off - 4, (u64) * (const u32 *)(tls + 0x110));
                    if (!*(const volatile u16 *)(tls + 0x100)) nx2_peek_at_call();
                    if (nx2_traceat && off - 4 == nx2_traceat) nx2_trace_on = 2, nx2_log("[in] every call between modules is logged from here (<folder>/traceat)" "\n");
                    break;
                }
    }
    if (nx2_tracebt && nx2_trace_on == 2 && plt_on) {  // (<folder>/tracebt: who called, by the frames, at one call site, on one thread)
        const char *module = "?";
        u64 off = from, tp;
        __asm__("mrs %0, tpidrro_el0" : "=r"(tp));
        if (nx2_where(from, &module, &off) && off - 4 == nx2_tracebt && (!nx2_tracebt_thread || *(const u32 *)(tp + 0x110) == nx2_tracebt_thread) &&
            __atomic_fetch_sub(&tracebt_budget, 1, __ATOMIC_RELAXED) > 0) {
            const u64 *frame = __builtin_frame_address(0);
            char line[220];
            u32 len = 0;
            static const char hex[] = "0123456789abcdef";
            frame = frame ? (const u64 *)frame[0] : NULL;  // (the game's own frames begin one up)
            for (int k = 0; k < 9 && frame && !((u64)frame & 7) && (u64)frame > 0x10000; k++) {
                const char *m = "?";
                u64 o = frame[1] & ((1ull << 39) - 1);
                nx2_where(o, &m, &o);
                o -= 4;
                line[len++] = ' ';
                for (const char *c = m; *c && len < sizeof line - 20; c++) line[len++] = *c;
                line[len++] = '+';
                int digits = 1;
                while (digits < 16 && o >> (4 * digits)) digits++;
                for (int d = digits - 1; d >= 0; d--) line[len++] = hex[o >> (4 * d) & 15];
                const u64 *up = (const u64 *)frame[0];
                if (up <= frame || (u64)up - (u64)frame > 0x100000) break;
                frame = up;
            }
            line[len] = 0;
            nx2_log("[bt]%s" "\n", line);
        }
    }
    if (nx2_trace_on && plt_on) {
        if (nx2_trace_on == 1 && nx2_trace[0] && strstr(plt[i].name, nx2_trace)) nx2_trace_on = 2;
        if (nx2_trace_on == 2) {
            const char *nm = plt[i].name;
            const int noisy = strstr(nm, "Mutex") || strstr(nm, "Vibration") || strstr(nm, "Reverb") ||
                              strstr(nm, "Biquad") || strstr(nm, "ConvertToTimeSpan") || strstr(nm, "SleepThread");
            if (!noisy) {
                if (__atomic_fetch_sub(&trace_budget, 1, __ATOMIC_RELAXED) > 0) {
                    const char *module = "?";
                    u64 off = from;
                    nx2_where(from, &module, &off);
                    u64 tp;
                    __asm__("mrs %0, tpidrro_el0" : "=r"(tp));
                    nx2_log("[t] %s, from %s+%x, thread %x\n", nm, module, off - 4, (u64) * (const u32 *)(tp + 0x110));
                } else {
                    nx2_trace_on = 0;
                }
            }
        }
    }
    if (nx2_slow[0] && plt_on) {
        const int not = nx2_slow[0] == '!';
        if ((strstr(plt[i].name, nx2_slow + not) != NULL) != not) {
            while (__atomic_exchange_n(&slow_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(20000);
            svcSleepThread(100000);
            __atomic_store_n(&slow_lock, 0, __ATOMIC_RELEASE);
        }
    }
    if (plt_on && !plt_nnmain) {
        static u32 early_calls;
        const u32 ec = __atomic_add_fetch(&early_calls, 1, __ATOMIC_RELAXED);
        if (ec <= 128) {
            const char *module = "?";
            u64 off = from;
            nx2_where(from, &module, &off);
            nx2_log("[early-call] #%u %s, from %s+%x\n", (u64)ec, plt[i].name, module, off - 4);
        }
        return plt[i].target;
    }
    if (plt_on && __atomic_fetch_add(&plt[i].calls, 1, __ATOMIC_RELAXED) < 1 && __atomic_fetch_sub(&plt_budget, 1, __ATOMIC_RELAXED) > 0) {
        const char *module = "?";
        u64 off = from;
        nx2_where(from, &module, &off);
        nx2_log("[call] %s, from %s+%x\n", plt[i].name, module, off - 4);
    }
    // Once its first call is said, a slot is given the function itself, and the game's later calls go straight to it, as on its
    // console. Left as they were, every call from the game's code to its SDK or its C library came through here for the whole
    // run: its registers kept, a stack taken under a lock all the threads share, a count they all write. A game in play makes
    // such calls by the hundred thousand for each picture, and one ran at a fraction of its speed where its films, which make few,
    // played as they should (seen on a console, 2026-11-25). A slot stays routed only while one of the folder's switches asks to
    // see every call.
    if (plt_on && plt[i].slot && plt[i].target != (void *)unresolved && !nx2_tracein_count && !nx2_tracebt && !nx2_trace_on && !nx2_slow[0]
#ifdef __SWITCH2__
        && !nx2_net_on
#endif
    )
        __atomic_store_n(plt[i].slot, (u64)plt[i].target, __ATOMIC_RELEASE);
    return plt[i].target;
}
static u64 late_slot(const char *name, u64 *slot) {  // (whatever the module and the switches: this one is needed to run, not to log)
    plt[plt_count].target = (void *)unresolved, plt[plt_count].name = name, plt[plt_count].slot = slot;
    return (u64)(nx2_plt_pool + 2 * plt_count++);
}
static u64 plt_slot(const Nx2Module *m, const char *name, void *target, u64 *slot) {
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (!nx2_compat_is_guest(m)) return (u64)target;
#endif
    if (plt_count >= PLT_MAX || nx2_noplt || !strcmp(m->name, "sdk")) return (u64)target;
    plt[plt_count].target = target, plt[plt_count].name = name, plt[plt_count].slot = slot;
    return (u64)(nx2_plt_pool + 2 * plt_count++);
}

// a function reached through a slot of its own, so that its first call is said in the log by name (nvn2.c's)
void *nx2_traced(const char *name, void *target) {
    if (plt_count >= PLT_MAX) return target;
    plt[plt_count].target = target, plt[plt_count].name = name;
    return (void *)(nx2_plt_pool + 2 * plt_count++);
}

// ---------------------------------------------------------------- relocations
static u32 bad_writes, missing, relro_skipped, relro_mismatch;
static u32 overridden __attribute__((unused));

static u64 *slot(const Nx2Module *m, u64 off, int *out_readonly) {
    if (out_readonly) *out_readonly = 0;
    if (off < m->data_off || off + 8 > m->end) {  // in the code or the read-only data, which this program can't write
        if (bad_writes++ < 8) nx2_log("[load] %s: a relocation at %x is outside the data: left as it was\n", m->name, off);
        return NULL;
    }
    u64 *p = (u64 *)nx2_host(m, off);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (nx2_compat_active() && !nx2_compat_is_guest(m) && m->data == m->text + m->data_off) {
        static u64 w_start, w_end;
        static u32 w_perm;
        const u64 addr = (u64)p;
        if (addr < w_start || addr + 8 > w_end) {
            MemoryInfo mi;
            u32 page = 0;
            if (R_FAILED(svcQueryMemory(&mi, &page, addr))) return NULL;
            w_start = mi.addr, w_end = mi.addr + mi.size, w_perm = mi.perm;
        }
        if (!(w_perm & Perm_W)) {
            relro_skipped++;
            if (out_readonly) *out_readonly = 1;
        }
    }
#endif
    return p;
}

#if defined(NX2_LOADER) && defined(__SWITCH2__)
static u64 compat_thin_quirk_zero(void) {
    static u32 n;
    if (__atomic_add_fetch(&n, 1, __ATOMIC_RELAXED) <= 8)
        nx2_log("[compat] compat_thin_quirk_zero() -> 0\n");
    return 0;
}
#endif

static void apply_rela(const Nx2Module *m, const Rela *r, u64 count) {
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    const int guest = nx2_compat_is_guest(m);
    static u32 weak_said, mismatch_said;
#endif
    for (u64 i = 0; i < count; i++, r++) {
        int readonly = 0;
        u64 *p = slot(m, r->offset, &readonly);
        if (!p) continue;
        const u32 type = (u32)r->info, symi = (u32)(r->info >> 32);
        if (type == R_RELATIVE) {
            const u64 want = (u64)nx2_host(m, (u64)r->addend);
            if (!readonly) *p = want;
            else if (*p != want) relro_mismatch++;
        } else if (type == R_ABS64 || type == R_GLOB_DAT || type == R_JUMP_SLOT) {
            const Sym *s = sym_at(m, symi);
            const char *name = name_of(m, s);
            // Whose is a symbol that this module defines itself? Its console's loader looks every symbol of the usual visibility up
            // among all the modules, in their order (the game's own first, its SDK last), and the first to define it is everyone's:
            // so a game's own `operator new` serves its SDK too, and a thing defined once in a header and built into two modules
            // (a function's static object, a type's description) is one thing, not two. Given each module's own copy, as this did,
            // the video player's two halves (one in the SDK, one in a module beside it) each had their own "heap manager": one
            // was set up and the other asked, and a game ended as it started a film's sound, another as it opened a film
            // (reports, 2026-11-25). A local symbol, or one its module keeps to itself (hidden, protected), is its module's own.
            const int mod_boundary = nx2_compat_is_mod_boundary_sym(name);
            if (mod_boundary && !s->shndx) {
                if (!readonly) *p = 0;
                continue;
            }
            const int kept = mod_boundary || (s->shndx && ((s->info >> 4) == 0 || (s->other & 3)));
#if defined(NX2_LOADER) && defined(__SWITCH2__)
            const int force_vi_sdk = nx2_compat_active() && guest && compat_vi_sdk && !strncmp(name, "_ZN2nn2vi", 9);
            const int bypass_thin = nx2_compat_active() &&
                                    ((compat_std_alloc_native && !strncmp(name, "_ZN2nn3mem17StandardAllocator", 29)) ||
                                     (compat_hid_native && !strncmp(name, "_ZN2nn3hid", 10)) ||
                                     (compat_audio_native && !strncmp(name, "_ZN2nn5audio", 12)) ||
                                     !strncmp(name, "_ZN2nn2fs", 9));
            void *(*sym_fn)(const char *) = force_vi_sdk ? nx2_compat_sdk_symbol : (guest && !bypass_thin) ? nx2_symbol : nx2_native_symbol;
#else
            void *(*sym_fn)(const char *) = nx2_symbol;
#endif
            void *v = kept ? (void *)nx2_host(m, s->value) : sym_fn(name);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
            if (!v && force_vi_sdk) v = nx2_symbol(name);
#endif
            if (!v && s->shndx) v = (void *)nx2_host(m, s->value);
#ifdef __SWITCH2__
            const int allow_override =
#ifdef NX2_LOADER
                guest;
#else
                1;
#endif
            if (allow_override && !s->shndx) {  // an import the port answers itself (gl2.c)
                void *mine = nx2_override(name);
                if (mine) v = mine, overridden++;
#ifdef NX2_LOADER
                else if (nx2_compat_active() && strstr(name, "StandardAllocator"))
                    nx2_log("[compat] UNWRAPPED StandardAllocator import in %s: %s\n", m->name, name);
#endif
            } else if (allow_override && (!strncmp(name, "_ZN5movie", 9) || !strncmp(name, "_ZN2nn4diag6detail21GetProcessName", 34))) {
                // (and a few a module calls of its own: the video player's start, the process's name)
                void *mine = nx2_override(name);
                if (mine) v = mine, overridden++;
            }
#ifdef NX2_LOADER
            if (nx2_compat_active()) {
                void *compat_fn = compat_lookup_override(m, name);
                if (compat_fn) v = compat_fn;
                else if (type == R_JUMP_SLOT && compat_diag_override(name))
                    v = compat_diag_override(name);
                else if ((type == R_JUMP_SLOT || type == R_GLOB_DAT) && !guest && v &&
                         strcmp(m->name, "guestsdk") && !nx2_compat_is_thin(m)) {
                    const char *tm = "?";
                    u64 to = 0;
                    nx2_where((u64)v, &tm, &to);
                    if (!strcmp(tm, "nnCompatThin") && to < 0xc000u) {
                        static u32 thin_imp_said;
                        const int stubbed = (to >= 0xa8e0u && to < 0xa960u);
                        if (thin_imp_said++ < 32 || stubbed)
                            nx2_log("[compat] %s reloc +%x (t=%u) -> nnCompatThin+%x (%s)%s\n",
                                    m->name, r->offset, (u64)type, to, name, stubbed ? " -> quirk=0" : "");
                        if (stubbed) v = (void *)compat_thin_quirk_zero;
                    }
                }
            }
#endif
#endif
            if (!v && s->shndx == 0) v = sym_fn(name);
            if (!v) {
                const int weak = (s->info >> 4) == 2;
                if (!weak && missing++ < 40) nx2_log("[load] %s: no module defines %s\n", m->name, name);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
                if (weak && nx2_compat_active() && !guest && weak_said++ < 32)
                    nx2_log("[load] %s: weak undefined +%x (ro=%u, was=%p): %s\n", m->name, r->offset, (u64)readonly, *p, name);
#endif
                // (a function that is called through a slot: the slot is one of the log's own, with the name, so that the call can
                // look for it again; loader's nx2_plt_called)
                if (!readonly)
                    *p = weak ? 0 : type != R_JUMP_SLOT ? 0 : plt_count < PLT_MAX ? late_slot(name, (u64 *)p) : (u64)(void *)unresolved;
                else if (*p != 0)
                    relro_mismatch++;
                continue;
            }
            const u64 want = (type == R_JUMP_SLOT && !readonly) ? plt_slot(m, name, v, (u64 *)p) : (u64)v + (u64)r->addend;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
            if (nx2_compat_active() && !strcmp(m->name, "nnCompat") &&
                (r->offset == 0x40375f8 || r->offset == 0x40376b8 || r->offset == 0x4037758))
                nx2_log("[load] nnCompat GOT +%x (ro=%u, type=%u, sym=\"%s\"): was=%p, want=%p\n",
                        r->offset, (u64)readonly, (u64)type, name, *p, want);
            if (readonly) {
                if (*p != want) {
                    relro_mismatch++;
                    if (mismatch_said++ < 40)
                        nx2_log("[load] %s: RELRO mismatch +%x (%s): has=%p, want=%p\n", m->name, r->offset, name, *p, want);
                }
                continue;
            }
#endif
            *p = want;
        } else if (type >= 1028 && type <= 1031) {
            // (a module's thread-local storage: left alone here, as the console's own loader leaves it. The game's SDK fills it in
            // when the module's start hands the module to its C library; seen done on a console, 2026-11-25.)
            static u32 said;
            if (said++ < 4) nx2_log("[load] %s: thread-local storage of its own (relocation type %u): left to the game's SDK, as on its console\n", m->name, (u64)type);
        } else if (type) {
            if (bad_writes++ < 8) nx2_log("[load] %s: relocation type %u isn't handled\n", m->name, (u64)type);
        }
    }
}

// DT_RELR: packed relative relocations. An even word is an address to relocate; an odd one is a bitmap for the 63 words after the last.
static void apply_relr(const Nx2Module *m, const u64 *e, u64 count) {
    u64 where = 0, skipped_high = 0;
    for (u64 i = 0; i < count; i++) {
        const u64 v = e[i];
        if (!(v & 1)) {
            int ro = 0;
            u64 *p = slot(m, v, &ro);
            if (p && !ro && *p < m->end) *p = (u64)nx2_host(m, *p);
            else if (p && !ro && skipped_high++ < 8) nx2_log("[load] %s: RELR at %x had *p=%p (>= end %x)\n", m->name, v, *p, m->end);
            where = v + 8;
        } else {
            for (u64 bits = v >> 1, k = 0; bits; bits >>= 1, k++)
                if (bits & 1) {
                    int ro = 0;
                    u64 *p = slot(m, where + k * 8, &ro);
                    if (p && !ro && *p < m->end) *p = (u64)nx2_host(m, *p);
                    else if (p && !ro && skipped_high++ < 8) nx2_log("[load] %s: RELR at %x had *p=%p (>= end %x)\n", m->name, where + k * 8, *p, m->end);
                }
            where += 63 * 8;
        }
    }
}

typedef void (*Fn)(void);
#define INIT_MAX 20
static struct {
    Fn *array;
    u64 count;
    Fn init;
} inits[INIT_MAX];
#if defined(NX2_LOADER) && defined(__SWITCH2__)
static ModuleObject20 guest_obj20[INIT_MAX];
void nx2_compat_main_inits(void (***out_arr)(void), u64 *out_count) {
    if (out_arr) *out_arr = inits[0].array;
    if (out_count) *out_count = inits[0].count;
}
#endif

static void relocate(unsigned k) {
    const Nx2Module *m = &nx2_modules[k];
    if (memcmp(nx2_host(m, m->mod0), "MOD0", 4)) {
        nx2_log("[load] %s: no MOD0 header where the tool said\n", m->name);
        return;
    }
    u64 tag[40] = {0}, relacount = 0;
    for (const Dyn *d = (const Dyn *)nx2_host(m, m->dynamic); d->tag; d++) {
        if (d->tag >= 0 && d->tag < 40) tag[d->tag] = d->val;
        else if (d->tag == DT_RELACOUNT) relacount = d->val;
        else if (d->tag != 0x6ffffef5 && d->tag != 0x6ffffff0 && d->tag != 0x6ffffffe && d->tag != 0x6fffffff)
            nx2_log("[load] %s: high dynamic tag %x = %x\n", m->name, (u64)d->tag, d->val);
    }
    if (tag[DT_RELR]) apply_relr(m, (const u64 *)nx2_host(m, tag[DT_RELR]), tag[DT_RELRSZ] / 8);
    if (tag[DT_RELA]) apply_rela(m, (const Rela *)nx2_host(m, tag[DT_RELA]), tag[DT_RELASZ] / sizeof(Rela));
    if (tag[DT_JMPREL]) apply_rela(m, (const Rela *)nx2_host(m, tag[DT_JMPREL]), tag[DT_PLTRELSZ] / sizeof(Rela));
    if (tag[DT_REL]) nx2_log("[load] %s: has REL relocations (%x bytes), which aren't handled\n", m->name, tag[DT_RELSZ]);
    if (k < INIT_MAX && strcmp(m->name, "guestsdk")) {
        inits[k].init = tag[DT_INIT] ? (Fn)nx2_host(m, tag[DT_INIT]) : NULL;
        inits[k].array = tag[DT_INIT_ARRAY] ? (Fn *)nx2_host(m, tag[DT_INIT_ARRAY]) : NULL;
        inits[k].count = tag[DT_INIT_ARRAYSZ] / 8;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
        if (nx2_compat_active() && inits[k].init && (!strcmp(m->name, "main") || !strcmp(m->name, "sdk"))) {
            const u32 *ins = (const u32 *)((u64)inits[k].init & ((1ull << 39) - 1));
            nx2_log("[load] %s DT_INIT (%p): %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    m->name, (u64)inits[k].init, (u64)ins[0], (u64)ins[1], (u64)ins[2], (u64)ins[3],
                    (u64)ins[4], (u64)ins[5], (u64)ins[6], (u64)ins[7]);
            nx2_log("[load] %s DT_INIT+20: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    m->name, (u64)ins[8], (u64)ins[9], (u64)ins[10], (u64)ins[11],
                    (u64)ins[12], (u64)ins[13], (u64)ins[14], (u64)ins[15]);
        }
#endif
    }
    if (!strcmp(m->name, "guestsdk")) {
        nx2_log("[load] %s: passive symbol fallback at %p (not initialized)\n", m->name, (u64)m->text);
        return;
    }
    // rtld's record, in the module's bss, on the list
    const int is_sdk20 = *(const u32 *)nx2_host(m, 0) == 1 && m->module_object >= m->data_off && m->module_object + sizeof(ModuleObject20) <= m->end;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    const int use_obj20 = is_sdk20 || (nx2_compat_active() && k < INIT_MAX);
#else
    const int use_obj20 = is_sdk20;
#endif
    if (use_obj20) {
        // (a Switch 2 game's module, or a guest module in a unified SDK 20 compatibility list: the record as SDK 20 has it)
        ModuleObject20 *o = is_sdk20 ? (ModuleObject20 *)nx2_host(m, m->module_object) :
#if defined(NX2_LOADER) && defined(__SWITCH2__)
                                       &guest_obj20[k];
#else
                                       (ModuleObject20 *)nx2_host(m, m->module_object);
#endif
        memset(o, 0, sizeof *o);
        o->module_base = m->text;
        o->dynamic = (Dyn *)nx2_host(m, m->dynamic);
        // The relocations are said to be none for a module that was relinked: the SDK goes over them with the base and each one's
        // offset (to take back what a module being unloaded had given), and a relinked module's data is not at that distance from
        // its code. They were all seen to here, at load, and none is ever bound to a module loaded later.
        if (nx2_images[k].image || m->data == m->text + m->data_off) {
            o->rela = tag[DT_RELA] ? nx2_host(m, tag[DT_RELA]) : NULL;
            o->rela_dyn_size = tag[DT_RELASZ];
            o->rela_count = relacount;
            o->rela_plt = tag[DT_JMPREL] ? nx2_host(m, tag[DT_JMPREL]) : NULL;
            o->rela_plt_size = tag[DT_PLTRELSZ];
        }
        o->dt_init = inits[k < INIT_MAX ? k : 0].init;
        o->dt_fini = tag[DT_FINI] ? (Fn)nx2_host(m, tag[DT_FINI]) : NULL;
        o->sdk = 20, o->flags = 2 | 4;
        u64 gnu = 0;
        for (const Dyn *d = (const Dyn *)nx2_host(m, m->dynamic); d->tag; d++)
            if (d->tag == 0x6ffffef5) gnu = d->val;  // DT_GNU_HASH
        if (gnu) {
            const u32 *h = (const u32 *)nx2_host(m, gnu);
            o->hash_bucket = (void *)(h + 4), o->hash_chain = h[2], o->hash_nchain = h[3], o->hash_nbucket = (u64)h;
            o->flags |= 16;
        } else if (tag[DT_HASH]) {
            u32 *h = (u32 *)nx2_host(m, tag[DT_HASH]);
            o->hash_nbucket = h[0], o->hash_nchain = h[1];
            o->hash_bucket = h + 2, o->hash_chain = (u64)(h + 2 + h[0]);
        }
        o->dynstr = (char *)nx2_host(m, m->dynstr);
        o->dynstr_size = m->dynstr_size;
        o->dynsym = (Sym *)nx2_host(m, m->dynsym);
        o->got = tag[DT_PLTGOT] ? (void **)nx2_host(m, tag[DT_PLTGOT]) : NULL;
        o->soname = o->dynstr ? (u64)(o->dynstr + (tag[DT_SONAME] < m->dynstr_size ? tag[DT_SONAME] : 0)) : 0;
        o->size = (nx2_images[k].image || m->data == m->text + m->data_off) ? m->end : 0;
        // oss-rtld pushes modules at front (+0) so walking back (+8) traverses load order [main -> ... -> sdk],
        // which nnCompat+13fdc0 (LookupNextSymbolForCompat) requires (`ldr x22, [x8, #8]`).
        o->next = module_list.next;
        o->prev = (ModuleObject *)&module_list;
        module_list.next->prev = (ModuleObject *)o;
        module_list.next = (ModuleObject *)o;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
        if (nx2_compat_active())
            nx2_log("[load] %s: obj20 at %p (in_mod=%u), base=%p, size=%x, soname=\"%s\"\n",
                    m->name, (u64)o, (u64)is_sdk20, (u64)o->module_base, o->size, o->soname ? (const char *)o->soname : "");
#endif
    } else if (m->module_object >= m->data_off && m->module_object + sizeof(ModuleObject) <= m->end) {
        ModuleObject *o = (ModuleObject *)nx2_host(m, m->module_object);
        memset(o, 0, sizeof *o);
        o->module_base = m->text;
        o->dynamic = (Dyn *)nx2_host(m, m->dynamic);
        o->is_rela = 1;
        o->rela_or_rel = tag[DT_RELA] ? nx2_host(m, tag[DT_RELA]) : NULL;
        o->rela_dyn_size = tag[DT_RELASZ];
        o->rela_count = relacount;
        o->rela_or_rel_plt = tag[DT_JMPREL] ? nx2_host(m, tag[DT_JMPREL]) : NULL;
        o->rela_or_rel_plt_size = tag[DT_PLTRELSZ];
        o->dt_init = inits[k < INIT_MAX ? k : 0].init;
        o->dt_fini = tag[DT_FINI] ? (Fn)nx2_host(m, tag[DT_FINI]) : NULL;
        if (tag[DT_HASH]) {
            u32 *h = (u32 *)nx2_host(m, tag[DT_HASH]);
            o->hash_nbucket_value = h[0], o->hash_nchain_value = h[1];
            o->hash_bucket = h + 2, o->hash_chain = h + 2 + h[0];
        }
        o->dynstr = (char *)nx2_host(m, m->dynstr);
        o->dynstr_size = m->dynstr_size;
        o->dynsym = (Sym *)nx2_host(m, m->dynsym);
        o->got = tag[DT_PLTGOT] ? (void **)nx2_host(m, tag[DT_PLTGOT]) : NULL;
        o->prev = module_list.prev;
        o->next = (ModuleObject *)&module_list;
        module_list.prev->next = o;
        module_list.prev = o;
    }
    nx2_log("[load] %s: code at %p, data at %p; RELA %x, JMPREL %x, RELR %x bytes; %u initializers\n", m->name, (u64)m->text, (u64)m->data,
            tag[DT_RELASZ], tag[DT_PLTRELSZ], tag[DT_RELRSZ], (u64)(k < INIT_MAX ? inits[k].count : 0));
}

int nx2_map_modules(void);  // whole.c: the modules kept whole, mapped by the console's loader service

int nx2_load(void) {
#ifdef __SWITCH2__
    nx2_ro_start();  // (memory for the modules a game loads as it runs, asked for now, on a thread of the host's; ro.c)
#endif
    if (nx2_whole && nx2_map_modules()) {
        nx2_log("[load] the modules couldn't be put in memory: the game isn't started\n");
        nx2_log_flush();
        return -1;
    }
    module_list.next = module_list.prev = (ModuleObject *)&module_list;
    build_table();
    for (unsigned k = 0; k < nx2_module_count; k++) relocate(k);
    // what rtld sets in the SDK when the SDK has it
    static const char *k_lists[] = {"_ZN2nn2ro6detail15g_pAutoLoadListE", "_ZN2nn2ro6detail17g_pManualLoadListE"};
    static struct {
        void *next, *prev;
    } manual;
    manual.next = manual.prev = &manual;
    void **p = nx2_symbol(k_lists[0]);
    if (p) *p = &module_list;
    p = nx2_symbol(k_lists[1]);
    if (p) *p = &manual;
    // The SDK's nn::ro, when a game starts it (to load modules of its own as it runs), puts its function for looking a name up in
    // those modules where rtld keeps one: at the place this pointer of the SDK's names, which rtld sets to a variable of its own.
    // Left null, the SDK wrote to address 0 in nn::ro::Initialize: a game ended there (data abort,
    // 2168-0002 in the console's report; sdk+156034, 2026-11-25).
    p = nx2_symbol("_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
    if (p) *p = &manual_lookup;
    // (and a flag of rtld's that the SDK reads through a pointer of the same kind as it puts a module in its list: left null, the
    // SDK read address 0 when the game's first module was in memory, sdk+156d28; the same game, the same day. The flag: nothing
    // said by the SDK about the names it binds.)
    static u8 ro_debug;
    p = nx2_symbol("_ZN2nn2ro6detail14g_pRoDebugFlagE");
    if (p) *p = &ro_debug;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (nx2_compat_active()) {
        for (unsigned k = 0; k < nx2_module_count; k++) {
            void **q;
            q = (void **)mod_lookup_sym(k, k_lists[0]);
            if (q) *q = &module_list;
            q = (void **)mod_lookup_sym(k, k_lists[1]);
            if (q) *q = &manual;
            q = (void **)mod_lookup_sym(k, "_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
            if (q) *q = &manual_lookup;
            q = (void **)mod_lookup_sym(k, "_ZN2nn2ro6detail14g_pRoDebugFlagE");
            if (q) *q = &ro_debug;
        }
    }
#endif
    nx2_log("[load] done: %u relocations skipped, %u symbols missing, %u relro (%u mismatched)\n",
            (u64)bad_writes, (u64)missing, (u64)relro_skipped, (u64)relro_mismatch);
    return 0;
}

#if defined(NX2_LOADER) && defined(__SWITCH2__)
static Fn compat_real_ctor0;
static volatile u32 compat_ctor0_ran;
static void compat_ctor0_probe(void) {
    compat_ctor0_ran = 1;
    if (compat_real_ctor0) compat_real_ctor0();
}
#endif

// rtld's call_initializator: every module's DT_INIT and its array, the last module first (the SDK before the game)
static void call_initializers(void) {
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (nx2_compat_active()) nx2_compat_ensure_main_tls();
#endif
    for (int k = (int)(nx2_module_count < INIT_MAX ? nx2_module_count : INIT_MAX) - 1; k >= 0; k--) {
        if (!strcmp(nx2_modules[k].name, "guestsdk")) continue;
        nx2_log("[init] %s: its init function, then %u initializers\n", nx2_modules[k].name, inits[k].count);
        // A module's init function (the SDK's crt's) sees to its own initializers: it hands them to the C library
        // (__nnmusl_init_dso) or, failing that, calls each. Called here as well they ran twice, which two games bore and one didn't:
        // an object of a game's put itself on a list a second time, and the walk to the list's end never
        // ended (main's initializer 11; log, 2026-11-22). So the list is this loader's only for a module with no init function.
        if (inits[k].init) {
            nx2_log("[init] %s: its init function sees to them\n", nx2_modules[k].name);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
            if (nx2_compat_active() && !nx2_compat_is_guest(&nx2_modules[k]) && inits[k].count && inits[k].array) {
                MemoryInfo mi = {0};
                u32 pi = 0;
                const int can_probe = R_SUCCEEDED(svcQueryMemory(&mi, &pi, (u64)&inits[k].array[0])) && (mi.perm & Perm_W) &&
                                      inits[k].array[0] && (u64)inits[k].array[0] != ~0ull;
                Fn orig0 = can_probe ? inits[k].array[0] : NULL;
                compat_ctor0_ran = 0;
                if (can_probe) {
                    compat_real_ctor0 = (Fn)((u64)orig0 & ((1ull << 39) - 1));
                    inits[k].array[0] = compat_ctor0_probe;
                }
                inits[k].init();
                if (can_probe) inits[k].array[0] = orig0;
                nx2_log("[init] %s: DT_INIT ran_array=%u\n", nx2_modules[k].name, (u64)compat_ctor0_ran);
                if (compat_ctor0_ran) continue;
                for (u64 i = 0; i < inits[k].count; i++) {
                    const u64 fn_addr = (u64)inits[k].array[i] & ((1ull << 39) - 1);
                    if (fn_addr && (u64)inits[k].array[i] != ~0ull) {
                        const u64 rel = fn_addr - (u64)nx2_modules[k].text;
                        if (!strcmp(nx2_modules[k].name, "nnCompat") && rel == 0x32d1f0) {
                            u8 *base = nx2_modules[k].text;
                            *(u64 *)(base + 0x5ca4758) = 0;
                            __atomic_store_n(base + 0x5ca4760, (u8)1, __ATOMIC_RELEASE);
                        }
                        if ((i & 63) == 0)
                            nx2_log("[init] %s ctor %u/%u (+%x)\n", nx2_modules[k].name, i, inits[k].count, rel);
                        ((Fn)fn_addr)();
                    }
                }
                nx2_log("[init] %s all %u ctors finished\n", nx2_modules[k].name, inits[k].count);
                continue;
            }
#endif
            inits[k].init();
            continue;
        }
        for (u64 i = 0; i < inits[k].count; i++)
            if (inits[k].array[i] && (u64)inits[k].array[i] != ~0ull) {
                nx2_log("[init] %s %u\n", nx2_modules[k].name, i);  // (one that doesn't return is the last named)
                inits[k].array[i]();
            }
    }
}

// A fault in the game (or in the port), written to the log before the system ends the program: where it was, what it touched, who
// called. libnx hands a fault here when the loader passes it on, on a stack of its own. Without this a crash leaves nothing in the
// log (A game on a Switch 2, ended somewhere after its first textures; 2026-11-23).
__attribute__((aligned(16))) u8 __nx_exception_stack[0x8000];
u64 __nx_exception_stack_size = sizeof __nx_exception_stack;
u32 __nx_exception_ignoredebug = 1;  // (told here even with a debugger attached, as the kernel may say of a Switch 2's loader)
void __libnx_exception_handler(ThreadExceptionDump *ctx) {
    const char *m1 = "?", *m2 = "?";
    u64 o1 = ctx->pc.x, o2 = ctx->lr.x;
    nx2_where(ctx->pc.x, &m1, &o1), nx2_where(ctx->lr.x, &m2, &o2);
    nx2_log("[fault] kind %x at %s+%x, called from %s+%x; the address touched %x (esr %x)\n", (u64)ctx->error_desc, m1, o1, m2, o2, ctx->far.x, (u64)ctx->esr);
    nx2_log("[fault] x0 %x, x1 %x, x2 %x, x3 %x, x4 %x, x8 %x, x9 %x, x19 %x, x20 %x, sp %x\n", ctx->cpu_gprs[0].x, ctx->cpu_gprs[1].x, ctx->cpu_gprs[2].x,
            ctx->cpu_gprs[3].x, ctx->cpu_gprs[4].x, ctx->cpu_gprs[8].x, ctx->cpu_gprs[9].x, ctx->cpu_gprs[19].x, ctx->cpu_gprs[20].x, ctx->sp.x);
    // (who called, a few frames up: the frame pointer's chain, as far as it stays near the stack pointer)
    u64 fp = ctx->fp.x;
    for (int k = 0; k < 8 && fp >= ctx->sp.x && fp - ctx->sp.x < 0x100000 && !(fp & 7); k++) {
        const u64 *frame = (const u64 *)fp;
        const char *m = "?";
        u64 o = frame[1];
        nx2_where(frame[1], &m, &o);
        nx2_log("[fault]   called from %s+%x\n", m, o);
        if (frame[0] <= fp) break;
        fp = frame[0];
    }
    nx2_crash_now("a fault in the game's code, which the console handed to the program (the log's lines that begin \"[fault]\" say where)");
}

// Where the game's main thread is, said every few seconds for its first minutes: a game that shows nothing and makes no system call
// leaves no other trace (A game, a black screen and a log that ends at its initializers; 2026-11-22). The main
// thread is stopped for the look, as the kernel asks.
static Thread watcher;
static u32 watched;
static void watch(void *arg) {
    (void)arg;
#ifdef NX2_GAME_MB
    enum { LOOKS = 1200, RUNNING_ONLY = 1 };  // (a Switch 2 game's own: a look a second, and of the other threads only those in the game's code)
#else
    enum { LOOKS = 36, RUNNING_ONLY = 0 };
#endif
    for (int n = 0; n < LOOKS; n++) {
        svcSleepThread(RUNNING_ONLY ? (n < 11 ? 1000000000ull : 100000000ull) : n < 6 ? 1000000000ull : n < 12 ? 5000000000ull : 20000000000ull);  // (the first few looks a second apart: a start that stops at once)
#ifdef __SWITCH2__
        fflush(stderr), fsync(fileno(stderr));  // (the host's own messages, to the card: gl2.c)
        // (For a game the system closes with no word: <folder>/pause holds a look's number and, after it, which of the game's
        // threads are stopped there for good, "all" or a range "from-to" (0 the main thread). Closed all the same, the cause isn't
        // in those threads.)
        {
            static int pause_at = -1, from, to = 95;
            if (pause_at < 0) {
                pause_at = 0;
                FILE *f = fopen(NX2_F("pause"), "rb");
                if (f) {
                    if (fscanf(f, "%d %d-%d", &pause_at, &from, &to) < 1) pause_at = 0;
                    fclose(f);
                }
            }
            if (RUNNING_ONLY && n >= 10 && n % 5 == 0) nx2_log("[watch] look %d\n", (s64)n);
            nx2_peek_say(n);
            if (pause_at && n == pause_at) {
                extern u32 nx2_threads[96];
                u32 stopped = 0;
                if (from == 0) stopped += R_SUCCEEDED(svcSetThreadActivity(watched, ThreadActivity_Paused));
                for (int k = from > 1 ? from - 1 : 0; k < 96 && k < to; k++)
                    if (nx2_threads[k]) stopped += R_SUCCEEDED(svcSetThreadActivity(nx2_threads[k], ThreadActivity_Paused));
                nx2_log("[watch] look %d: the game's threads %d to %d are stopped for good (%u of them; <folder>/pause)\n", (s64)n, (s64)from, (s64)to, (u64)stopped);
                for (int k = 0; k < 60; k++) {
                    svcSleepThread(1000000000ull);
                    nx2_log("[watch] %d s after they were stopped: the program is still here\n", (s64)(k + 1));
                }
            }
        }
#endif
        ThreadContext c;
        if (R_FAILED(svcSetThreadActivity(watched, ThreadActivity_Paused))) continue;
        const Result rc = svcGetThreadContext3(&c, watched);
        svcSetThreadActivity(watched, ThreadActivity_Runnable);
        if (R_FAILED(rc)) continue;
        const char *m1 = "?", *m2 = "?";
        u64 o1 = c.pc.x, o2 = c.lr;
        nx2_where(c.pc.x, &m1, &o1), nx2_where(c.lr, &m2, &o2);
        if (!RUNNING_ONLY || n < 11 || nx2_where(c.pc.x, &m1, &o1))
        nx2_log("[watch] the main thread is at %s+%x, called from %s+%x; x0 %x, x1 %x, x8 %x, sp %x\n", m1, o1, m2, o2, c.cpu_gprs[0].x,
                c.cpu_gprs[1].x, c.cpu_gprs[8].x, c.sp);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
        extern int nx2_compat_has_presented(void);
        extern const u32 nx2_svc_stubs[];
        if (nx2_compat_active() && n == 60 && !nx2_compat_has_presented()) {
            const u64 stubs_lo = (u64)nx2_svc_stubs, stubs_hi = stubs_lo + 0xc0u * 8u;
            {
                char mline[440];
                int mat = 0;
                u64 mpcs[12] = {c.pc.x, c.lr}, mcnt = 2;
                const u64 *mfp = (const u64 *)c.fp;
                while (mcnt < 12 && mfp && !((u64)mfp & 7) && (u64)mfp >= c.sp && (u64)mfp - c.sp < 0x400000) {
                    mpcs[mcnt++] = mfp[1];
                    const u64 *up = (const u64 *)mfp[0];
                    if (up <= mfp) break;
                    mfp = up;
                }
                for (u64 i = 0; i < mcnt && mat < 390; i++) {
                    const u64 rawp = mpcs[i] & ((1ull << 39) - 1);
                    if (rawp >= stubs_lo && rawp < stubs_hi) {
                        mat += snprintf(mline + mat, sizeof mline - (size_t)mat, "%ssvc#%llx", i ? ", " : "", (unsigned long long)((rawp - stubs_lo) >> 3));
                    } else {
                        const char *mm = "?";
                        u64 mo = rawp;
                        nx2_where(rawp, &mm, &mo);
                        mat += snprintf(mline + mat, sizeof mline - (size_t)mat, "%s%s+%llx", i ? ", " : "", mm, (unsigned long long)mo);
                    }
                }
                nx2_log("[watch]   main stack: %s\n", mline);
            }
            extern u32 nx2_threads[96];
            for (u32 k = 0; k < 96; k++) {
                const u32 h = nx2_threads[k];
                if (!h || R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) continue;
                ThreadContext t;
                const Result got = svcGetThreadContext3(&t, h);
                char line[440];
                int at = 0;
                if (R_SUCCEEDED(got)) {
                    u64 pcs[10] = {t.pc.x, t.lr}, count = 2;
                    const u64 *frame = (const u64 *)t.fp;
                    while (count < 10 && frame && !((u64)frame & 7) && (u64)frame >= t.sp && (u64)frame - t.sp < 0x400000) {
                        pcs[count++] = frame[1];
                        const u64 *up = (const u64 *)frame[0];
                        if (up <= frame) break;
                        frame = up;
                    }
                    for (u64 i = 0; i < count && at < 390; i++) {
                        const u64 rawp = pcs[i] & ((1ull << 39) - 1);
                        if (rawp >= stubs_lo && rawp < stubs_hi) {
                            at += snprintf(line + at, sizeof line - (size_t)at, "%ssvc#%llx", i ? ", " : "", (unsigned long long)((rawp - stubs_lo) >> 3));
                        } else {
                            const char *m = "?";
                            u64 o = rawp;
                            nx2_where(rawp, &m, &o);
                            at += snprintf(line + at, sizeof line - (size_t)at, "%s%s+%llx", i ? ", " : "", m, (unsigned long long)o);
                        }
                    }
                }
                svcSetThreadActivity(h, ThreadActivity_Runnable);
                if (at) nx2_log("[watch]   thread %u (%x, x0=%x, x1=%x): %s\n", (u64)(k + 1), (u64)h, t.cpu_gprs[0].x, t.cpu_gprs[1].x, line);
            }
        }
#endif
        // (and, from the fourth look on, where each of the game's other threads is and who called it there, by its frames: a game
        // that shows nothing and ends nothing is waiting somewhere; a game, a Switch 2, 2026-11-23)
        extern u32 nx2_threads[96];
        for (u32 k = 0; n >= 3 && nx2_debug && k < 96; k++) {
            const u32 h = nx2_threads[k];
            if (!h || R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) continue;
            ThreadContext t;
            const Result got = svcGetThreadContext3(&t, h);
            char line[400];
            int at = 0;
            const char *in = "?";
            u64 in_off = 0;
            if (R_SUCCEEDED(got) && (!RUNNING_ONLY || nx2_where(t.pc.x, &in, &in_off))) {
                u64 pcs[7] = {t.pc.x, t.lr}, count = 2;
                const u64 *frame = (const u64 *)t.fp;
                while (count < 7 && frame && !((u64)frame & 15) && (u64)frame >= t.sp && (u64)frame - t.sp < 0x80000) {
                    pcs[count++] = frame[1];
                    const u64 *up = (const u64 *)frame[0];
                    if (up <= frame) break;
                    frame = up;
                }
                for (u64 i = 0; i < count && at < 340; i++) {
                    const char *m = "?";
                    u64 o = pcs[i] & ((1ull << 39) - 1);
                    nx2_where(pcs[i], &m, &o);
                    at += snprintf(line + at, sizeof line - (size_t)at, "%s%s+%llx", i ? ", " : "", m, (unsigned long long)o);
                }
            }
            svcSetThreadActivity(h, ThreadActivity_Runnable);
            if (at) nx2_log("[watch]   thread %u: %s\n", (u64)(k + 1), line);
        }
    }
}

static void step(const char *name) {
    Fn f = (Fn)nx2_symbol(name);
    nx2_log("[start] %s%s\n", name, f ? "" : ": not in this game");
    if (f) f();
}

// The SDK's own start (nn::init::Start, in the SDKs that have it) calls this when the exception handler may be used: rtld's concern.
static void handler_ready(void) {}
// ... and this for the modules' initializers, just before nnMain: from here on the game's calls into the SDK are logged
static void initializers_then_watch(void) {
    nx2_log("[start] the modules' initializers\n");
    call_initializers();
    nx2_log("[start] nnMain next\n");
    plt_nnmain = 1;
    plt_on = 1;
}
// (asked by the SDK's nn::ro for each name a module loaded as the game runs takes from the game's own modules; and by lazy binding)
static u64 lookup(const char *name) {
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    void *v = nx2_compat_active() ? nx2_native_symbol(name) : nx2_symbol(name);
#else
    void *v = nx2_symbol(name);
#endif
    static u32 asked, missing_said;
    const u32 n = __atomic_add_fetch(&asked, 1, __ATOMIC_RELAXED);
    if (!v && __atomic_add_fetch(&missing_said, 1, __ATOMIC_RELAXED) <= 40) nx2_log("[ro] a name asked for at run time that no module has: %s\n", name);
    else if (n <= 4 || (n & (n - 1)) == 0) nx2_log("[ro] name %u asked for at run time: %s, at %p\n", (u64)n, name, (u64)v);
    return (u64)v;
}

// rtld's __rtld_start_app
void nx2_start(u32 main_thread) {
    nx2_log_wait(1);
    // what a module asks rtld for by name at run time (nn::ro::LookupSymbol, lazy binding)
    u64 (**look)(const char *) = nx2_symbol("_ZN2nn2ro6detail34g_pLookupGlobalAutoFunctionPointerE");
    if (look) *look = lookup;
#if defined(NX2_LOADER) && defined(__SWITCH2__)
    if (nx2_compat_active()) {
        for (unsigned k = 0; k < nx2_module_count; k++) {
            u64 (**lk)(const char *) = (u64 (**)(const char *))mod_lookup_sym(k, "_ZN2nn2ro6detail34g_pLookupGlobalAutoFunctionPointerE");
            if (lk) *lk = lookup;
        }
    }
#endif
    // A newer SDK starts itself: rtld only calls nn::init::Start, which does the steps below in its own order and, between them,
    // nninitInitializeSdkModule (nn::oe, nn::fs and others made ready: without it the game's first nn::oe call faulted; log,
    // 2026-11-22).
    // (A later SDK's takes a third function, called after nnMain returns, for the modules' finalizers: a game's,
    // 11.4. Without this name the steps below were done by hand, and the game stayed in its initializers: log, 2026-11-22.)
    void (*sdk_start)(u64, u64, Fn, Fn, Fn) = (void (*)(u64, u64, Fn, Fn, Fn))nx2_symbol("_ZN2nn4init5StartEmmPFvvES2_");
    if (!sdk_start) sdk_start = (void (*)(u64, u64, Fn, Fn, Fn))nx2_symbol("_ZN2nn4init5StartEmmPFvvES2_S2_");
    watched = main_thread;
#ifdef __SWITCH2__
    {
        extern u32 nx2_main_handle;  // (gl2.c)
        nx2_main_handle = main_thread;
        // (Will a fault be told? The loader hands one to this program's start, and the host library's code there gives up, with
        // no word, unless the kernel answers whether a debugger is attached: said here, since a Switch 2 has never logged one.)
        u64 attached = 0;
        const Result asked = svcGetInfo(&attached, InfoType_DebuggerAttached, INVALID_HANDLE, 0);
        nx2_log("[fault] is a debugger attached: the kernel says %x (answer %x); a fault is %s\n", (u64)asked, attached,
                asked ? "NOT told to this port" : "told to this port");
        extern void nx2_fault_loader(void);  // (fault_raw.c)
        nx2_fault_loader();
        extern void nx2_pac_test(void);  // (pactest.c)
        nx2_pac_test();
        extern void nx2_net_watch(void);  // (netwatch.c)
        nx2_net_watch();
        FILE *test = fopen(NX2_F("faulttest"), "rb");  // (a fault made on purpose, to see whether one reaches the log at all)
        if (test) {
            fclose(test);
            nx2_log("[fault] <folder>/faulttest is there: a fault is made now\n");
            *(volatile u32 *)0x10 = 1;
        }
    }
#endif
    {  // (<folder>/nowatch: no looks at all, for a game the looking itself may end)
        FILE *off = fopen(NX2_F("nowatch"), "rb");
        if (off) fclose(off);
        else if (R_SUCCEEDED(threadCreate(&watcher, watch, NULL, NULL, 0x8000, 0x2B, -2))) threadStart(&watcher);
    }
    // The main thread's local region is the game's from here, and a game's starts as zeros. The host library's record of the thread
    // was still in its last 32 bytes, where a later SDK keeps a pointer of its C library's: a game
    // (SDK 16.2) followed the host's record as that pointer, in pthread_self, from its initializers (crash report, 2026-11-22).
    // (On a Switch 2 the host's half was saved by nx2_host_capture, and comes back for each call into the host.)
    // Not its first 32 bytes, which are the kernel's own and stay as the kernel has them: its count of the thread's pinning (0x100),
    // and, on a later system, the thread's own handle at 0x110, which the kernel writes and an SDK from 22 on reads to know which
    // thread it is on (23 places of one game's sdk read it, none writes it). Zeroed with the rest, as this was, the first lock
    // that SDK took looked held by "thread 0", itself, and the SDK ended the program in its own initializers (crash report,
    // 2026-11-25). An SDK before 22 keeps the handle in its own record of the thread, and never looked there.
    {
        u8 *local = armGetTls();
        nx2_log("[start] the main thread's local region, the kernel's part: %x %x %x %x" "\n",
                *(const u64 *)(local + 0x100), *(const u64 *)(local + 0x108), *(const u64 *)(local + 0x110), *(const u64 *)(local + 0x118));
        for (u32 k = 0x120; k < 0x200; k++) local[k] = 0;
    }
    if (sdk_start) {
        nx2_log("[start] nn::init::Start\n");
        nx2_svc_verbose(1);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
        if (nx2_compat_active()) plt_on = 1;
#endif
        sdk_start(main_thread, 0, handler_ready, initializers_then_watch, handler_ready);
        nx2_log("[start] nn::init::Start returned\n");
        nx2_exit();
    }
    step("__nnDetailInitLibc0");
    void (*os_init)(u32, void *) = (void (*)(u32, void *))nx2_symbol("nnosInitialize");
    nx2_log("[start] nnosInitialize%s\n", os_init ? "" : ": not in this game");
    if (os_init) os_init(main_thread, NULL);
    step("__nnDetailInitLibc1");
    step("nndiagStartup");
    step("nninitInitializeSdkModule");
    step("nninitStartup");
    step("__nnDetailInitLibc2");
    initializers_then_watch();
    nx2_svc_verbose(1);
    step("nnMain");
    nx2_log("[start] nnMain returned\n");
    nx2_exit();
}
