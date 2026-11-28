// A look at the console's own error reports (<folder>/erpt): on a Switch 2 a fault ends the program at once and nothing of it
// reaches the program (no exception is handed to it), but the system writes a report of every program it closes "because of an
// error", with where it was (the registers, the callers). This asks the reports' service for its list and copies the reports to
// <folder>/reports/, for tools/bench to read. It only reads: nothing of the system's is changed or removed.
// (Whether a homebrew program is let open the service at all is the first thing this says.)
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#include "nx2.h"

// The console's own record of a program it closed for an error between two moments, in words: what tells a run that ended in a
// fault from one the user closed, when neither left a word (log.c). Of the newest reports, the newest one of a program's fault
// (their codes begin 2168-) written from `from` to `to_time` (the console's clock, seconds; 0: no bound); only its time, which
// the list has, and its code, the first thing in a report, are read: nothing else of a report is copied anywhere.
// 1: there is one, and `to` says which; 0: none; -1: the reports can't be asked.
#ifdef __SWITCH2__
static int erpt_icase_has(const char *s, const char *sub) {
    for (; *s; s++) {
        const char *a = s, *b = sub;
        for (; *a && *b; a++, b++) {
            char ca = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
            char cb = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
            if (ca != cb) break;
        }
        if (!*b) return 1;
    }
    return 0;
}

static int erpt_want_key(const char *k) {
    return !strcmp(k, "PC") || !strcmp(k, "LR") || !strcmp(k, "SP") || !strcmp(k, "FP") || !strcmp(k, "FAR") || !strcmp(k, "ESR") ||
           erpt_icase_has(k, "fault") || erpt_icase_has(k, "exception") || erpt_icase_has(k, "stacktrace") ||
           erpt_icase_has(k, "backtrace") || erpt_icase_has(k, "register") || erpt_icase_has(k, "programcounter");
}

static int mp_read_uint(const u8 *p, u32 rem, u64 *out, u32 *used) {
    if (!rem) return 0;
    const u8 b = p[0];
    if (b <= 0x7F) { *out = b, *used = 1; return 1; }
    if (b >= 0xE0) { *out = (u64)(s64)(s8)b, *used = 1; return 1; }
    if ((b == 0xCC || b == 0xD0) && rem >= 2) { *out = p[1], *used = 2; return 1; }
    if ((b == 0xCD || b == 0xD1) && rem >= 3) { *out = ((u64)p[1] << 8) | p[2], *used = 3; return 1; }
    if ((b == 0xCE || b == 0xD2) && rem >= 5) {
        *out = ((u64)p[1] << 24) | ((u64)p[2] << 16) | ((u64)p[3] << 8) | p[4], *used = 5;
        return 1;
    }
    if ((b == 0xCF || b == 0xD3) && rem >= 9) {
        u64 v = 0;
        for (int i = 1; i <= 8; i++) v = (v << 8) | p[i];
        *out = v, *used = 9;
        return 1;
    }
    return 0;
}

static void erpt_append_fields(const u8 *buf, u32 got, char *to, size_t size) {
    size_t pos = strlen(to);
    for (u32 at = 0; at + 4 < got && pos + 48 < size;) {
        u32 klen = 0, khdr = 0;
        if ((buf[at] & 0xE0) == 0xA0) klen = buf[at] & 0x1F, khdr = 1;
        else if (buf[at] == 0xD9 && at + 2 < got) klen = buf[at + 1], khdr = 2;
        if (klen < 2 || klen > 40 || at + khdr + klen >= got) { at++; continue; }
        int ascii = 1;
        char key[44];
        for (u32 i = 0; i < klen; i++) {
            const u8 c = buf[at + khdr + i];
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) { ascii = 0; break; }
            key[i] = (char)c;
        }
        key[klen] = 0;
        if (!ascii || !erpt_want_key(key)) { at++; continue; }
        const u32 vo = at + khdr + klen;
        const u8 *vp = buf + vo;
        const u32 rem = got - vo;
        u64 v = 0;
        u32 used = 0;
        if (mp_read_uint(vp, rem, &v, &used)) {
            pos += (size_t)snprintf(to + pos, size - pos, "; %s=0x%llx", key, (unsigned long long)v);
            at = vo + used;
            continue;
        }
        if (((vp[0] & 0xF0) == 0x90 || (vp[0] == 0xDC && rem >= 3))) {
            const u32 cnt = (vp[0] & 0xF0) == 0x90 ? (vp[0] & 0x0Fu) : (((u32)vp[1] << 8) | vp[2]);
            u32 cur = (vp[0] & 0xF0) == 0x90 ? 1 : 3;
            pos += (size_t)snprintf(to + pos, size - pos, "; %s=[", key);
            for (u32 i = 0; i < cnt && i < 12 && cur < rem && pos + 24 < size; i++) {
                u64 iv = 0;
                u32 iu = 0;
                if (!mp_read_uint(vp + cur, rem - cur, &iv, &iu)) break;
                pos += (size_t)snprintf(to + pos, size - pos, "%s0x%llx", i ? "," : "", (unsigned long long)iv);
                cur += iu;
            }
            if (pos + 2 < size) to[pos++] = ']', to[pos] = 0;
            at = vo + cur;
            continue;
        }
        if ((vp[0] == 0xC4 && rem >= 2) || (vp[0] == 0xC5 && rem >= 3)) {
            const u32 blen = vp[0] == 0xC4 ? vp[1] : (((u32)vp[1] << 8) | vp[2]);
            const u32 bhdr = vp[0] == 0xC4 ? 2 : 3;
            if (bhdr + blen <= rem && blen >= 8) {
                pos += (size_t)snprintf(to + pos, size - pos, "; %s=bin(%u)[", key, blen);
                for (u32 off = 0; off + 8 <= blen && off < 96 && pos + 24 < size; off += 8) {
                    u64 w = 0;
                    memcpy(&w, vp + bhdr + off, 8);
                    pos += (size_t)snprintf(to + pos, size - pos, "%s0x%llx", off ? "," : "", (unsigned long long)w);
                }
                if (pos + 2 < size) to[pos++] = ']', to[pos] = 0;
                at = vo + bhdr + blen;
                continue;
            }
        }
        at = vo;
    }
}

int nx2_erpt_last(char *to, size_t size, s64 from, s64 to_time) {
    Service r, mgr;
    int found = -1;
    if (size) to[0] = 0;
    if (R_FAILED(smGetService(&r, "erpt:r"))) return -1;
    if (R_FAILED(serviceDispatch(&r, 1, .out_num_objects = 1, .out_objects = &mgr))) {
        serviceClose(&r);
        return -1;
    }
    static u8 list[0x15E8];
    const u32 type = 2;
    if (R_SUCCEEDED(serviceDispatchIn(&mgr, 0, type, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out}, .buffers = {{list, sizeof list}}))) {
        const u32 count = *(const u32 *)list;
        found = 0;
        for (u32 k = 0; k < count && k < 12 && !to[0]; k++) {
            s64 when = 0;  // (when the report was written, by the clock the user sets: the newest come first)
            memcpy(&when, list + 8 + k * 0x70 + 0x40, 8);
            if (from && when < from - 5) break;
            if (to_time && when > to_time + 90) continue;
            Service rep;
            if (R_FAILED(serviceDispatch(&r, 0, .out_num_objects = 1, .out_objects = &rep))) break;
            struct {
                u8 id[20];
            } in;
            memcpy(in.id, list + 8 + k * 0x70 + 4, 20);
            static u8 head[0x8000];
            u32 got = 0;
            if (R_SUCCEEDED(serviceDispatchIn(&rep, 0, in)) &&
                R_SUCCEEDED(serviceDispatchOut(&rep, 1, got, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out}, .buffers = {{head, sizeof head}}))) {
                for (u32 at = 0; at + 24 < got; at++) {
                    if (memcmp(head + at, "ErrorCode", 9) || (head[at + 9] & 0xE0) != 0xA0) continue;
                    const u32 len = head[at + 9] & 31;
                    char code[32] = {0};
                    memcpy(code, head + at + 10, len < 31 ? len : 31);
                    if (strncmp(code, "2168-", 5) && strncmp(code, "2162-", 5) && strncmp(code, "2128-", 5) && strncmp(code, "2001-", 5))
                        break;
                    const char *what = !strcmp(code, "2168-0000") ? "an instruction the processor doesn't know" : !strcmp(code, "2168-0001") ? "a jump to a place with no code (instruction abort)"
                                     : !strcmp(code, "2168-0002") ? "memory read or written where there is none (data abort)" : !strcmp(code, "2168-0003") ? "a misaligned access"
                                     : !strcmp(code, "2168-0006") ? "the program ended itself (a break)" : !strcmp(code, "2168-0008") ? "a system call the kernel didn't allow"
                                     : !strncmp(code, "2162-", 5) ? "an abort reported to err (svcBreak / R_ABORT_UNLESS)"
                                     : !strncmp(code, "2128-", 5) ? "an applet manager error"
                                     : !strncmp(code, "2001-", 5) ? "a kernel error"
                                     : "a system error or fault";
                    snprintf(to, size, "error %s: %s", code, what);
                    erpt_append_fields(head, got, to, size);
                    found = 1;
                    break;
                }
            }
            serviceDispatch(&rep, 4);
            serviceClose(&rep);
        }
    }
    serviceClose(&mgr);
    serviceClose(&r);
    return found;
}
#endif

void nx2_erpt_look(void) {
    static const char *const names[] = {"erpt:r", "erpt:c", "fatal:u"};  // (the other two: only to know what is open to this program)
    Service s[3];
    Result rc[3];
    for (int k = 0; k < 3; k++) {
        rc[k] = smGetService(&s[k], names[k]);
        nx2_log("[erpt] the service %s: %s (%x)\n", names[k], R_SUCCEEDED(rc[k]) ? "opened" : "not opened", (u64)rc[k]);
        if (k && R_SUCCEEDED(rc[k])) serviceClose(&s[k]);
    }
    nx2_log_flush();
    if (R_FAILED(rc[0])) return;
    Service mgr;
    Result r = serviceDispatch(&s[0], 1, .out_num_objects = 1, .out_objects = &mgr);
    nx2_log("[erpt] its manager: %x\n", (u64)r);
    if (R_FAILED(r)) return;
    static u8 list[0x4000];
    static const u32 sizes[] = {0x15E8, 0x15E0, 0x15E4, 0x2000, 0x4000};  // (the list's size is checked by the service: a Switch's first)
    u32 size = 0;
    for (unsigned k = 0; k < sizeof sizes / sizeof *sizes; k++) {
        const u32 type = 2;  // (any kind)
        memset(list, 0, sizeof list);
        r = serviceDispatchIn(&mgr, 0, type, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out}, .buffers = {{list, sizes[k]}});
        nx2_log("[erpt] the list, asked with %x bytes: %x\n", (u64)sizes[k], (u64)r);
        if (R_SUCCEEDED(r)) {
            size = sizes[k];
            break;
        }
    }
    nx2_log_flush();
    if (!size) return;
    mkdir(NX2_F("reports"), 0777);
    FILE *f = fopen(NX2_F("reports/list.bin"), "wb");
    if (f) fwrite(list, 1, size, f), fclose(f);
    const u32 count = *(const u32 *)list;
    nx2_log("[erpt] %u reports in the list\n", (u64)count);
    static u8 buf[0x10000];
    for (u32 k = 0; k < count && k < 50; k++) {
        const u8 *info = list + 8 + k * 0x70;
        Service rep;
        r = serviceDispatch(&s[0], 0, .out_num_objects = 1, .out_objects = &rep);
        if (R_FAILED(r)) {
            nx2_log("[erpt] report %u: not made (%x)\n", (u64)k, (u64)r);
            break;
        }
        struct {
            u8 id[20];
        } in;
        memcpy(in.id, info + 4, 20);
        r = serviceDispatchIn(&rep, 0, in);
        s64 length = 0;
        const Result r2 = R_SUCCEEDED(r) ? serviceDispatchOut(&rep, 5, length) : r;
        nx2_log("[erpt] report %u: opened %x, its size %x: %d bytes\n", (u64)k, (u64)r, (u64)r2, length);
        if (R_SUCCEEDED(r)) {
            char name[64];
            snprintf(name, sizeof name, NX2_F("reports/%02u.bin"), (unsigned)k);
            f = fopen(name, "wb");
            for (s64 done = 0; f && done < 0x100000;) {
                u32 got = 0;
                const Result r3 = serviceDispatchOut(&rep, 1, got, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out}, .buffers = {{buf, sizeof buf}});
                if (R_FAILED(r3) || !got) break;
                fwrite(buf, 1, got, f);
                done += got;
            }
            if (f) fclose(f);
            serviceDispatch(&rep, 4);
        }
        serviceClose(&rep);
    }
    serviceClose(&mgr);
    serviceClose(&s[0]);
    nx2_log_flush();
}
