// A Switch 2's graphics for a Switch game that draws with OpenGL ES. The game's own driver (in its SDK modules) talks to the Switch's
// GPU through the nvdrv service, which a Switch 2 refuses a homebrew program (sm: result 1015; log, 2026-11-22), and whose GPU is
// another. But such a game reaches the driver through very little: EGL's entry points, imported by name, and every GL function
// asked of eglGetProcAddress. So those imports are bound to the host's EGL (ounce-devkit's, over Vulkan) instead of the SDK's, and
// the SDK functions that start the driver and make its window do nothing.
// The host's functions run with the host library's thread-local data in place of the SDK's (svc_entry.s, nx2_host_call).
#ifdef __SWITCH2__
#include <switch.h>

#include <EGL/egl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx2.h"

#ifndef NX2_NAME
#define NX2_NAME "game"
#endif
#define HOST_MAX 1024
extern const u32 nx2_host_pool[];
void *nx2_host_targets[HOST_MAX];
u64 nx2_tls_game[32], nx2_tls_host[32];
static u32 host_count;
static int res_w = 1920, res_h = 1080;  // the size of the picture: the window's, and what the game is told (the menu's setting)

static void font_load(void);
void nx2_gl_config(void) {
    res_h = nx2_menu_load(), res_w = res_h * 16 / 9;
    font_load();
    if (nx2_debug) {
        // (What the host's OpenGL and its Vulkan driver say of their own troubles goes to a file, <folder>/stderr.txt: they say it
        // to the error stream, which a homebrew program has nowhere to show. Asked of a game, whose pictures stop
        // with the driver saying that its work for the GPU failed and nothing of why; 2026-11-23. loader.c's watcher has the file
        // put on the card every few seconds.)
        if (freopen(NX2_F("stderr.txt"), "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
        setenv("MESA_DEBUG", "1", 1);
        setenv("MESA_LOG_LEVEL", "debug", 1);
        fprintf(stderr, "nx2: the host's own messages follow\n");
    }
    nx2_log("[gl] the picture: %ux%u (<folder>/settings.cfg, or the menu: Plus and Minus held five seconds)\n", (u64)res_w, (u64)res_h);
}

// the upper half of the main thread's thread-local region, as the host library has it: taken before the SDK makes it its own
void nx2_host_capture(void) {
    u8 *tls;
    __asm__("mrs %0, tpidrro_el0" : "=r"(tls));
    memcpy(nx2_tls_host, tls + 0x100, sizeof nx2_tls_host);
}

// The kernel's handle of the thread that is running, for the host's half of its thread-local region (svc_entry.s), or 0 when it
// isn't known. The SDK keeps it in its record of the thread (nn::os::GetCurrentThread), where isn't looked up: the record is
// searched for one of the handles the kernel gave the game's threads (svc.c keeps them) or the main thread's, once per thread.
u32 nx2_main_handle;
u32 nx2_thread_handle(void) {
    extern u32 nx2_threads[96];
    static void *(*current)(void);
    static struct {
        const void *record;
        u32 handle;
    } known[128];
    static u32 known_count;
    if (!nx2_threads[0]) return 0;  // (the game hasn't made a thread yet: the SDK may not be ready to be asked)
    if (!current) current = (void *(*)(void))nx2_symbol("_ZN2nn2os16GetCurrentThreadEv");
    const u32 *record = current ? current() : NULL;
    if (!record) return 0;
    const u32 count = __atomic_load_n(&known_count, __ATOMIC_ACQUIRE);
    for (u32 k = 0; k < count && k < 128; k++)
        if (known[k].record == record) return known[k].handle;
    u32 handle = 0;
    for (u32 i = 0; i < 0x1C0 / 4 && !handle; i++) {
        const u32 v = record[i];
        if (!v) continue;
        if (v == nx2_main_handle) handle = v;
        for (u32 k = 0; k < 96 && !handle; k++)
            if (nx2_threads[k] == v) handle = v;
    }
    const u32 at = __atomic_fetch_add(&known_count, 1, __ATOMIC_ACQ_REL);
    if (at < 128) known[at].handle = handle, known[at].record = record;
    else __atomic_store_n(&known_count, 128, __ATOMIC_RELEASE);
    return handle;
}

// what the game calls to reach a host function
static void *through_host(void *target) {
    for (u32 k = 0; k < host_count; k++)
        if (nx2_host_targets[k] == target) return (void *)(nx2_host_pool + 2 * k);
    if (host_count >= HOST_MAX) return NULL;
    nx2_host_targets[host_count] = target;
    return (void *)(nx2_host_pool + 2 * host_count++);
}

// ---------------------------------------------------------------- EGL (these run as the host: called through nx2_host_call)
static u32 proc_logged;
static void *h_get_proc(const char *name) {
    void *f = (void *)eglGetProcAddress(name);
    void *g = f ? through_host(f) : NULL;
    if (!g || proc_logged++ < 12) nx2_log("[gl] %s: %s\n", name, !f ? "the host's OpenGL doesn't have it" : g ? "bound" : "no room left");
    return g;
}
static EGLDisplay h_get_display(EGLNativeDisplayType id) {
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    nx2_log("[gl] eglGetDisplay(%p): %p (error %x)\n", (u64)id, (u64)d, (u64)eglGetError());
    return d;
}
static EGLBoolean h_initialize(EGLDisplay d, EGLint *major, EGLint *minor) {
    EGLint a = 0, b = 0;
    const EGLBoolean ok = eglInitialize(d, &a, &b);
    nx2_log("[gl] eglInitialize: %u, EGL %u.%u (error %x)\n", (u64)ok, (u64)a, (u64)b, (u64)eglGetError());
    if (major) *major = a;
    if (minor) *minor = b;
    return ok;
}
static EGLBoolean h_choose_config(EGLDisplay d, const EGLint *attribs, EGLConfig *configs, EGLint size, EGLint *count) {
    for (u32 k = 0; attribs && attribs[k] != EGL_NONE && k < 40; k += 2) nx2_log("[gl]   config asked: %x = %x\n", (u64)(u32)attribs[k], (u64)(u32)attribs[k + 1]);
    const EGLBoolean ok = eglChooseConfig(d, attribs, configs, size, count);
    nx2_log("[gl] eglChooseConfig: %u, %d configs (error %x)\n", (u64)ok, (s64)(count ? *count : -1), (u64)eglGetError());
    return ok;
}
static EGLContext h_create_context(EGLDisplay d, EGLConfig config, EGLContext share, const EGLint *attribs) {
    for (u32 k = 0; attribs && attribs[k] != EGL_NONE && k < 20; k += 2) nx2_log("[gl]   context asked: %x = %x\n", (u64)(u32)attribs[k], (u64)(u32)attribs[k + 1]);
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext c = eglCreateContext(d, config, share, attribs);
    nx2_log("[gl] eglCreateContext: %p (error %x)\n", (u64)c, (u64)eglGetError());
    return c;
}
static EGLSurface h_create_surface(EGLDisplay d, EGLConfig config, EGLNativeWindowType window, const EGLint *attribs) {
    // the window at the size the game is told the screen has (below): as it comes, the two differed and a corner of the picture
    // filled the screen (seen on the console, 2026-11-22)
    const Result sized = nwindowSetDimensions(nwindowGetDefault(), (u32)res_w, (u32)res_h);
    u32 ww = 0, wh = 0;
    nwindowGetDimensions(nwindowGetDefault(), &ww, &wh);
    nx2_log("[gl] the window: %ux%u asked (%x), %ux%u now\n", (u64)res_w, (u64)res_h, (u64)sized, (u64)ww, (u64)wh);
    EGLSurface s = eglCreateWindowSurface(d, config, nwindowGetDefault(), attribs);
    nx2_log("[gl] eglCreateWindowSurface (window %p): %p (error %x)\n", (u64)window, (u64)s, (u64)eglGetError());
    return s;
}
static EGLBoolean h_make_current(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c) {
    const EGLBoolean ok = eglMakeCurrent(d, draw, read, c);
    nx2_log("[gl] eglMakeCurrent: %u (error %x)\n", (u64)ok, (u64)eglGetError());
    return ok;
}
static u32 swaps;
static EGLBoolean h_swap(EGLDisplay d, EGLSurface s) {
    const EGLBoolean ok = eglSwapBuffers(d, s);
    if (swaps < 3 || !ok || swaps % 600 == 0) nx2_log("[gl] eglSwapBuffers %u: %u\n", (u64)swaps, (u64)ok);
    swaps++;
    return ok;
}
static EGLBoolean h_destroy_surface(EGLDisplay d, EGLSurface s) { return eglDestroySurface(d, s); }

// ---------------------------------------------------------------- the SDK's own (these run as the game: no host library in them)
// The screen, as the game is told: the size of the window above. (A game picks its size by one of these.)
static void display_resolution(int *w, int *h) { *w = res_w, *h = res_h; }
static int operation_mode(void) { return res_h > 720; }    // 1: docked
static int performance_mode(void) { return res_h > 720; }  // 1: boost

// The controllers' buttons, as the game reads them: seen here for the menu's sake.
static u64 pad_seen;  // every button down in a state read since the last picture
#define PAD(n) \
    static void (*real_pad##n)(u64 *, const u32 *); \
    static void pad##n(u64 *state, const u32 *id) { \
        real_pad##n(state, id); \
        pad_seen |= state[1]; \
    }
PAD(0) PAD(1) PAD(2) PAD(3) PAD(4)
enum { B_A = 1 << 0, B_B = 1 << 1, B_PLUS = 1 << 10, B_MINUS = 1 << 11, B_LEFT = 1 << 12 | 1 << 16, B_UP = 1 << 13 | 1 << 17,
       B_RIGHT = 1 << 14 | 1 << 18, B_DOWN = 1 << 15 | 1 << 19 };

// the buttons now, asked of the SDK as the game does (player 1 in each style it has, and the handheld)
static u64 pad_now(void) {
    u64 state[16], all = 0;
    static const u32 first = 0, handheld = 0x20;
    void (*const fn[5])(u64 *, const u32 *) = {real_pad0, real_pad1, real_pad2, real_pad3, real_pad4};
    for (int k = 0; k < 5; k++) {
        if (!fn[k]) continue;
        state[1] = 0;
        fn[k](state, k == 3 ? &handheld : &first);
        all |= state[1];
    }
    return all;
}

// The menu: the game waits here, in its eglSwapBuffers, while the menu's own pictures are shown.
static void menu(EGLDisplay d, EGLSurface s) {
    void (*const begin)(void) = (void (*)(void))through_host(nx2_menu_begin);
    void (*const end)(void) = (void (*)(void))through_host(nx2_menu_end);
    void (*const draw)(const Nx2Menu *) = (void (*)(const Nx2Menu *))through_host(nx2_menu_draw);
    void (*const save)(int) = (void (*)(int))through_host(nx2_menu_save);
    void (*const set_debug)(int) = (void (*)(int))through_host(nx2_menu_debug);
    EGLBoolean (*const swap)(EGLDisplay, EGLSurface) = (EGLBoolean (*)(EGLDisplay, EGLSurface))through_host(eglSwapBuffers);
    if (!begin || !end || !draw || !save || !swap || !set_debug) return;
    static Nx2Menu m;
    m.screen_w = res_w, m.screen_h = res_h, m.current_h = res_h, m.selected = 0, m.debug = nx2_debug;
    if (!m.res_h) m.res_h = res_h;
    begin();
    u64 before = ~0ull;  // (what is down as the menu opens isn't a press)
    for (;;) {
        const u64 now = pad_now(), press = now & ~before;
        before = now;
        if (press & B_UP) m.selected = (m.selected + 3) % 4;
        if (press & B_DOWN) m.selected = (m.selected + 1) % 4;
        if (m.selected == 2 && (press & (B_LEFT | B_RIGHT | B_A))) {
            m.debug = !m.debug;
            set_debug(m.debug);
        }
        if (m.selected == 1 && (press & (B_LEFT | B_RIGHT | B_A))) {
            m.res_h = m.res_h == 720 ? 1080 : 720;
            save(m.res_h);
        }
        if ((press & B_B) || (m.selected == 0 && (press & B_A))) break;
        if (m.selected == 3 && (press & B_A)) {
            nx2_log("[menu] the game is closed from the menu\n");
            ((void (*)(void))through_host(nx2_menu_quit))();
            nx2_exit();
        }
        draw(&m);
        swap(d, s);
    }
    end();
}

// eglSwapBuffers, as the game calls it: Plus and Minus held five seconds open the menu
static EGLBoolean (*host_swap)(EGLDisplay, EGLSurface);
static EGLBoolean g_swap(EGLDisplay d, EGLSurface s) {
    static u64 since;
    static int opened;
    const u64 seen = pad_seen, now = armGetSystemTick();
    pad_seen = 0;
    if ((seen & (B_PLUS | B_MINUS)) == (B_PLUS | B_MINUS)) {
        if (!since) since = now;
        else if (!opened && armTicksToNs(now - since) >= 5000000000ull) opened = 1, menu(d, s);
    } else {
        since = 0, opened = 0;
    }
    return host_swap(d, s);
}

// The screen's refresh, as an event a game may wait on (nn::vi::GetDisplayVsyncEvent): the SDK's own would ask the display service
// about a display that is nothing of its making, and a game was ended there (a Switch 2, 2026-11-23). The game is
// given an event the SDK makes for it, of the kind that stays within the program, and it is signalled when a picture has been
// shown (the host's swap returns at a refresh): once at the start too, so that a game which waits before its first picture goes on.
// (Not an event of the kernel's, signalled by a thread of the port's: a homebrew program isn't let make one on a Switch 2. The
// four games built with that ended before their first line of log was on the card; 2026-11-23.)
static void *vsync_event;
static u64 vsync_last;  // when it was last signalled (the system's ticks)
static void (*vsync_signal)(void *);
// A thread of the game's kind (the SDK's own: made and started by its functions) that does nothing but sleep four thousandths of
// a second at a time. The refresh event is signalled when one of the game's threads is about to sleep (nx2_vsync_tick, below), and
// a game whose threads all wait, for the refresh among other things, has none that sleeps: a game showed three
// pictures and then stood still, every thread of it waiting (a Switch 2, 2026-11-23). This one always sleeps.
static void (*ticker_sleep)(s64);
static void ticker(void *arg) {
    (void)arg;
    for (;;) ticker_sleep(4000000);
}
static void ticker_start(void) {
    static int started;
    if (__atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) return;
    u32 (*create)(void *, void (*)(void *), void *, void *, u64, int) =
        (u32 (*)(void *, void (*)(void *), void *, void *, u64, int))nx2_symbol("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi");
    void (*start)(void *) = (void (*)(void *))nx2_symbol("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE");
    void *(*aligned)(u64, u64) = (void *(*)(u64, u64))nx2_symbol("aligned_alloc");
    ticker_sleep = (void (*)(s64))nx2_symbol("_ZN2nn2os11SleepThreadENS_8TimeSpanE");
    // (the thread's record and its stack are the game's memory: the SDK maps a stack where the kernel has stacks, and that is
    // done with memory of a heap)
    u8 *room = create && start && aligned && ticker_sleep ? aligned(0x1000, 0x12000) : NULL;
    u32 rc = ~0u;
    if (room) {
        memset(room, 0, 0x12000);
        rc = create(room + 0x10000, ticker, NULL, room, 0x10000, 16);
        if (!rc) start(room + 0x10000);
    }
    nx2_log("[gl] a thread that only sleeps, for the refresh event to be signalled by: %s (%x)\n", !room ? "not to be had" : rc ? "the SDK refused it" : "started",
            (u64)rc);
}
static u32 vi_vsync(void *event, void *display) {
    (void)display;
    void (*create)(void *, int, int) = (void (*)(void *, int, int))nx2_symbol("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
    vsync_signal = (void (*)(void *))nx2_symbol("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE");
    nx2_log("[gl] the game asks for the screen's refresh event: %s\n", create && vsync_signal ? "given one of the SDK's own making" : "the SDK has no way to make one");
    if (create && vsync_signal) {
        create(event, 1, 0);  // (cleared by the wait that sees it; within this program)
        vsync_signal(event);
        vsync_event = event;
        ticker_start();
    }
    return 0;
}

// (for nvn2.c: a host function as the game may call it, and the end of a picture, the menu's check with it)
void *nx2_through_host(void *target) { return through_host(target); }
u32 nx2_present(void *d, void *s) {
    if (!host_swap) host_swap = (EGLBoolean (*)(EGLDisplay, EGLSurface))through_host(h_swap);
    const u32 ok = g_swap((EGLDisplay)d, (EGLSurface)s);
    if (vsync_event) {
        __atomic_store_n(&vsync_last, armGetSystemTick(), __ATOMIC_RELAXED);
        vsync_signal(vsync_event);
    }
    return ok;
}
// The refresh event again, when a sixtieth of a second has gone by with none: a game that waits for a refresh before it shows its
// first picture would wait for ever on one signalled only by pictures shown. A game did: every thread of it idle, and
// no picture asked for (a Switch 2, 2026-11-23). Called by svc.c when a thread of the game's is about to sleep: the signal has to
// be made by one of the game's threads (the SDK's event is not the kernel's), and one that sleeps holds nothing of the event's.
void nx2_vsync_tick(void) {
    static int busy;
    if (!vsync_event) return;
    const u64 now = armGetSystemTick(), last = __atomic_load_n(&vsync_last, __ATOMIC_RELAXED);
    if (now - last < armGetSystemTickFreq() / 60 || __atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&vsync_last, now, __ATOMIC_RELAXED);
    vsync_signal(vsync_event);
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

// The system's font, which a game asks the SDK for (nn::pl) to draw its text with. On a Switch 2 the service behind it answers a
// homebrew program with an error, and the SDK ends the game (A game, result 3e80aa; 2026-11-23). So the game is
// given a font of the port's: a TrueType file at <folder>/font.ttf, which tools/install.py puts there (a free one that comes with
// devkitPro's examples). It isn't the console's, so the letters look different, and it has no Japanese: enough for a game to run.
// Without the file the SDK's own functions are left in place.
static void *font_data;
static u64 font_size;
static void font_load(void) {  // (as the host)
    FILE *f = fopen(NX2_F("font.ttf"), "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        font_data = n > 0 ? malloc((size_t)n) : NULL;
        if (font_data && fread(font_data, 1, (size_t)n, f) == (size_t)n) font_size = (u64)n;
        fclose(f);
    }
    nx2_log("[gl] the font games are given in place of the system's (<folder>/font.ttf): %s, %u bytes\n", font_size ? "there" : "not there", font_size);
}
static u32 font_state(u32 type) {
    (void)type;
    return 1;  // loaded
}
static u64 font_bytes(u32 type) {
    (void)type;
    return font_size;
}
static void *font_address(u32 type) {
    (void)type;
    return font_data;
}
// nn::pl::GetSharedFont: the fonts a language is to be drawn with, in order. One is given, the port's. (Each entry is 24 bytes:
// which font, where it is and how long; a game reads the last two, main+41e67c. The call behind it is refused as the
// others are, result 3e80aa; log, 2026-11-23.)
static void font_list(int *count, u64 *fonts, int room, u64 language) {
    (void)language;
    if (room > 0 && fonts) fonts[0] = 0, fonts[1] = (u64)font_data, fonts[2] = font_size;
    if (count) *count = room > 0 ? 1 : 0;
}

static void nothing(void) {}
static u32 nothing_ok(void) { return 0; }
static u32 hdr_none(u8 *on, u32 *format, u16 *nits, const void *display) {
    (void)display;
    *on = 0, *format = 0, *nits = 0;
    return 0;
}
// (A try: the header of a file of the game's, asked for its first block. A game has ended many times right after its
// first such call from main+898040: said here before it can, if the header or the block isn't memory that can be read.)
static const u8 *(*real_first_block)(const u8 *);
static int can_read(u64 at, u64 size) {
    MemoryInfo mi;
    u32 pi;
    if (at < 0x10000 || R_FAILED(svcQueryMemory(&mi, &pi, at)) || !(mi.perm & Perm_R)) return 0;
    return at + size <= mi.addr + mi.size || can_read(mi.addr + mi.size, 1);
}
static const u8 *first_block_watched(const u8 *header) {
    static u32 calls, said;
    const u32 k = __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    const u64 *frame = __builtin_frame_address(0);
    const char *m = "?";
    u64 o = frame[1];
    nx2_where(frame[1], &m, &o);
    const int ok = can_read((u64)header, 0x20);
    if (!ok || (o - 4 == 0x898040 && said < 4)) {
        if (o - 4 == 0x898040) said++;
        nx2_log("[file] GetFirstBlock, call %u, from %s+%x: the header at %p %s\n", (u64)k, m, o - 4, (u64)header, ok ? "can be read" : "CAN'T BE READ");
        if (ok)
            nx2_log("[file]   it begins %x %x %x %x\n", *(const u64 *)header, *(const u64 *)(header + 8), *(const u64 *)(header + 16), *(const u64 *)(header + 24));
    }
    const u8 *block = ok ? real_first_block(header) : NULL;
    if (ok && !can_read((u64)block, 0x20))
        nx2_log("[file] GetFirstBlock, call %u, from %s+%x: the block it gives, %p, CAN'T BE READ (header at %p: %x %x %x)\n", (u64)k, m, o - 4, (u64)block,
                (u64)header, *(const u64 *)header, *(const u64 *)(header + 8), *(const u64 *)(header + 16));
    return ok ? block : real_first_block(header);
}
static void asleep_for_good(void) {
    nx2_log("[os] the thread that starts the amiibo library is put to sleep for good\n");
    for (;;) svcSleepThread(1000000000ull);
}
static void process_name(const char **name, u64 *length) {
#ifdef NX2_LOADER
    *name = nx2_game_id, *length = strlen(nx2_game_id);
#else
    static const char mine[] = NX2_NAME;
    *name = mine, *length = sizeof mine - 1;
#endif
}
static u64 dummy[8];
static u32 vi_out(void **out) {  // nn::vi::OpenDefaultDisplay, CreateLayer: an object the game only hands back
    *out = dummy;
    return 0;
}
static u32 vi_window(void **out, void *layer) {  // nn::vi::GetNativeWindow
    (void)layer;
    *out = dummy;  // (eglCreateWindowSurface, above, uses the host's window whatever it is handed)
    return 0;
}
static void nv_memory_info(u64 *info) {  // nv::GetGraphicsMemoryInfo
    for (u32 k = 0; k < 4; k++) info[k] = 0;
}

// nn::util::VSNPrintf, watched (<folder>/said): what the game writes with it, in the log. A game that stops itself over
// something it finds wrong puts the reason in words first, and those words go nowhere a homebrew program can show.
static int (*real_vsnprintf)(char *, u64, const char *, void *);
static char said_filter[64];
static int vsnprintf_watched(char *to, u64 size, const char *format, void *arguments) {
    const int n = real_vsnprintf(to, size, format, arguments);
    if (to && size) {
        char line[161];
        u32 k = 0;
        for (; k < sizeof line - 1 && k + 1 < size && to[k]; k++) line[k] = to[k] == 10 || to[k] == 13 ? ' ' : to[k];
        line[k] = 0;
        // (with text in <folder>/said: only what has that text in it is logged, and who asked for it, by the frames)
        if (!said_filter[0] || strstr(line, said_filter)) {
            nx2_log("[said] %s" "\n", line);
            if (said_filter[0]) {
                const u64 *frame = __builtin_frame_address(0);
                for (int i = 0; i < 16 && frame && !((u64)frame & 7); i++) {
                    const char *m = "?";
                    u64 o = frame[1] & ((1ull << 39) - 1);
                    nx2_where(o, &m, &o);
                    nx2_log("[said]   called from %s+%x" "\n", m, o - 4);
                    const u64 *up = (const u64 *)frame[0];
                    if (up <= frame || (u64)up - (u64)frame > 0x100000) break;
                    frame = up;
                }
            }
        }
    }
    return n;
}

// nn::os::CreateThread, watched: what it is given and whether it comes back (A game ends inside one, on a Switch 2,
// before the kernel is asked for the thread; 2026-11-23)
static u32 (*real_create_thread)(void *, void *, void *, void *, u64, int);
static u32 create_thread_watched(void *thread, void *entry, void *arg, void *stack, u64 size, int priority) {
    static u32 n;
    const u32 k = ++n;
    if (nx2_debug) nx2_log("[os] CreateThread %u: record %p, stack %p, %x bytes, priority %d\n", (u64)k, (u64)thread, (u64)stack, size, (s64)priority);
    if (nx2_debug) {
        const char *em = "?";
        u64 eo = (u64)entry & ((1ull << 39) - 1);
        nx2_where(eo, &em, &eo);
        nx2_log("[os]   its function: %s+%x, given %p\n", em, eo, (u64)arg);
    }
    if (nx2_debug) {
        // (who asked, as far up as the frames go; and, when it is a game's own thread class asking (main+6184dc), the
        // thread's name and the heap its stack was asked of: its 30th thread arrives with no record and no stack. Diagnosis, to go.)
        const u64 *frame = __builtin_frame_address(0);
        const char *m = "?";
        u64 o = 0, first = 0;
        for (int i = 0; i < 10 && frame && !((u64)frame & 7); i++) {
            m = "?", o = frame[1];
            nx2_where(frame[1], &m, &o);
            if (!i) first = o;
            nx2_log("[os]   called from %s+%x\n", m, o - 4);
            const u64 *up = (const u64 *)frame[0];
            if (up <= frame || (u64)up - (u64)frame > 0x10000) break;
            frame = up;
        }
        const Nx2Module *game = NULL;
        for (unsigned i = 0; i < nx2_module_count; i++)
            if (!strcmp(nx2_modules[i].name, "main")) game = &nx2_modules[i];
        if (first - 4 == 0x6184dc && arg && game) {
            const char *name = *(const char **)((u8 *)arg + 40);
            nx2_log("[os]   thread named %s\n", name ? name : "(none)");
            {  // (<folder>/trace may name a thread instead of a function: every call is logged from that thread's making)
                extern char nx2_trace[96];
                extern int nx2_trace_on;
                if (nx2_trace_on == 1 && name && nx2_trace[0] && strstr(name, nx2_trace)) nx2_trace_on = 2;
            }
            u64 **at = *(u64 ***)nx2_host(game, 0x12f9000 + 3656);
            u64 *manager = at ? *at : NULL;
            u64 *heap = manager ? ((u64 * (*)(u64 *)) nx2_host(game, 0x609f64))(manager) : NULL;
            nx2_log("[os]   heap manager %p, the current heap %p\n", (u64)manager, (u64)heap);
            if (heap) {
                for (int i = 0; i < 40; i += 4) nx2_log("[os]   heap +%x: %x %x %x %x\n", (u64)(i * 8), heap[i], heap[i + 1], heap[i + 2], heap[i + 3]);
                m = "?", o = heap[0];
                nx2_where(heap[0], &m, &o);
                nx2_log("[os]   the heap's table at %s+%x\n", m, o);
                // (the heap's blocks in use, when it gave nothing: where each is, its header, and how it begins)
                const u64 lo = heap[6], hi = heap[6] + heap[7];
                const u64 *p = (const u64 *)heap[31];
                for (int i = 0; !thread && i < 260 && (u64)p >= lo && (u64)p < hi && !((u64)p & 7); i++) {
                    m = "", o = p[4];
                    nx2_where(p[4], &m, &o);
                    nx2_log("[os]   block %p: %x %x | %x %x %x %x %s\n", (u64)p, p[2], p[3], p[4], p[5], p[6], p[7], m);
                    p = (const u64 *)p[1];
                }
            }
        }
    }
    const u32 rc = real_create_thread(thread, entry, arg, stack, size, priority);
    if (nx2_debug) nx2_log("[os] CreateThread %u: back, %x\n", (u64)k, (u64)rc);
    return rc;
}

// nn::os::InitializeMutex, watched where it is a game's heap class making its own (main+6089d4): which heap, of what
// size, in which, and who asked. The game ends on a Switch 2 right after one is made (log, 2026-11-23). Diagnosis, to go.
static void (*real_initialize_mutex)(void *, int, int);
#if defined(NX2_LOADER) && defined(__SWITCH2__)
static void (*real_query_mem_info)(u64 *);
static u32 (*real_set_mem_heap_size)(u64);
static u32 (*real_alloc_mem_block)(u64 *, u64);
static u64 compat_fallback_used;

#define SA_MAGIC 0x4E5832535444414Cull
#define SA_SLOTS 4096
typedef struct __attribute__((aligned(64))) {
    u8 bytes[64];
} SaSlot;
typedef struct {
    u64 count, size;
    u8 hash[24];
} SaHash;
static SaSlot sa_pool[SA_SLOTS];
static void *sa_free_head;
static u32 sa_used, sa_lock;

static struct {
    void (*c1)(void *);
    void (*init2)(void *, void *, u64);
    void (*init3)(void *, void *, u64, int);
    void (*finalize)(void *);
    void *(*alloc1)(void *, u64);
    void *(*alloc2)(void *, u64, u64);
    void (*free_fn)(void *, void *);
    void *(*realloc_fn)(void *, void *, u64);
    u64 (*shrink)(void *, void *, u64);
    void (*clear_cache)(const void *);
    void (*cleanup)(const void *);
    u64 (*size_of)(const void *, const void *);
    u64 (*total_free)(const void *);
    u64 (*allocatable)(const void *);
    void (*walk)(const void *, void *, void *);
    void (*dump)(const void *);
    SaHash (*hash)(const void *);
    int ready;
} sdk_sa;

static void sa_resolve_sdk(void) {
    if (sdk_sa.ready) return;
    sdk_sa.c1 = (void (*)(void *))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocatorC1Ev");
    sdk_sa.init2 = (void (*)(void *, void *, u64))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator10InitializeEPvm");
    sdk_sa.init3 = (void (*)(void *, void *, u64, int))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator10InitializeEPvmb");
    sdk_sa.finalize = (void (*)(void *))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator8FinalizeEv");
    sdk_sa.alloc1 = (void *(*)(void *, u64))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator8AllocateEm");
    sdk_sa.alloc2 = (void *(*)(void *, u64, u64))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator8AllocateEmm");
    sdk_sa.free_fn = (void (*)(void *, void *))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator4FreeEPv");
    sdk_sa.realloc_fn = (void *(*)(void *, void *, u64))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator10ReallocateEPvm");
    sdk_sa.shrink = (u64 (*)(void *, void *, u64))nx2_compat_std_alloc_symbol("_ZN2nn3mem17StandardAllocator6ShrinkEPvm");
    sdk_sa.clear_cache = (void (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator16ClearThreadCacheEv");
    sdk_sa.cleanup = (void (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator21CleanUpManagementAreaEv");
    sdk_sa.size_of = (u64 (*)(const void *, const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator9GetSizeOfEPKv");
    sdk_sa.total_free = (u64 (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator16GetTotalFreeSizeEv");
    sdk_sa.allocatable = (u64 (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator18GetAllocatableSizeEv");
    sdk_sa.walk = (void (*)(const void *, void *, void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator19WalkAllocatedBlocksEPFiPvmS2_ES2_");
    sdk_sa.dump = (void (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator4DumpEv");
    sdk_sa.hash = (SaHash (*)(const void *))nx2_compat_std_alloc_symbol("_ZNK2nn3mem17StandardAllocator4HashEv");
    sdk_sa.ready = 1;
}

static void *sa_slot_alloc(void) {
    while (__atomic_exchange_n(&sa_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    void *s = NULL;
    if (sa_free_head) {
        s = sa_free_head;
        sa_free_head = *(void **)s;
    } else if (sa_used < SA_SLOTS) {
        s = &sa_pool[sa_used++];
    }
    __atomic_store_n(&sa_lock, 0, __ATOMIC_RELEASE);
    if (s) {
        u64 *z = (u64 *)s;
        for (int i = 0; i < 8; i++) z[i] = 0;
    }
    return s;
}

static void sa_slot_free(void *s) {
    if (!s) return;
    while (__atomic_exchange_n(&sa_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    *(void **)s = sa_free_head;
    sa_free_head = s;
    __atomic_store_n(&sa_lock, 0, __ATOMIC_RELEASE);
}

static void *sa_bind(void *self, int reset) {
    u64 *w = (u64 *)self;
    if (!reset && w[0] == SA_MAGIC && w[1]) return (void *)w[1];
    void *slot = sa_slot_alloc();
    if (slot && sdk_sa.c1) sdk_sa.c1(slot);
    w[0] = SA_MAGIC;
    w[1] = (u64)slot;
    return slot;
}

static void *sa_unwrap(const void *self) {
    if (!self) return NULL;
    const u64 *w = (const u64 *)self;
    if (w[0] == SA_MAGIC && w[1]) return (void *)w[1];
    return (void *)self;
}

static void *sa_c1(void *self) {
    sa_bind(self, 1);
    return self;
}
static void sa_init3(void *self, void *addr, u64 size, int cache) {
    void *slot = sa_bind(self, 0);
    static u32 logged;
    if (__atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED) <= 16)
        nx2_log("[mem] StandardAllocator::Initialize(guest=%p -> slot=%p, addr=%p, size=%x, cache=%d)\n",
                (u64)self, (u64)slot, (u64)addr, size, (s64)cache);
    if (sdk_sa.init3) sdk_sa.init3(slot, addr, size, cache);
    else if (sdk_sa.init2) sdk_sa.init2(slot, addr, size);
}
static void sa_init2(void *self, void *addr, u64 size) { sa_init3(self, addr, size, 0); }
static void *sa_c1_2(void *self, void *addr, u64 size) { sa_bind(self, 1); sa_init3(self, addr, size, 0); return self; }
static void *sa_c1_3(void *self, void *addr, u64 size, int cache) { sa_bind(self, 1); sa_init3(self, addr, size, cache); return self; }
static void sa_finalize(void *self) {
    u64 *w = (u64 *)self;
    if (w[0] == SA_MAGIC && w[1]) {
        void *slot = (void *)w[1];
        if (sdk_sa.finalize) sdk_sa.finalize(slot);
        sa_slot_free(slot);
        w[0] = 0, w[1] = 0;
    } else if (sdk_sa.finalize) {
        sdk_sa.finalize(self);
    }
}
static void *sa_alloc2(void *self, u64 size, u64 align) {
    void *slot = sa_unwrap(self);
    return sdk_sa.alloc2 ? sdk_sa.alloc2(slot, size, align) : NULL;
}
static void *sa_alloc1(void *self, u64 size) {
    void *slot = sa_unwrap(self);
    return sdk_sa.alloc1 ? sdk_sa.alloc1(slot, size) : (sdk_sa.alloc2 ? sdk_sa.alloc2(slot, size, 16) : NULL);
}
static void sa_free(void *self, void *ptr) { if (sdk_sa.free_fn) sdk_sa.free_fn(sa_unwrap(self), ptr); }
static void *sa_realloc(void *self, void *ptr, u64 ns) { return sdk_sa.realloc_fn ? sdk_sa.realloc_fn(sa_unwrap(self), ptr, ns) : NULL; }
static u64 sa_shrink(void *self, void *ptr, u64 ns) { return sdk_sa.shrink ? sdk_sa.shrink(sa_unwrap(self), ptr, ns) : 0; }
static void sa_clear_cache(const void *self) { if (sdk_sa.clear_cache) sdk_sa.clear_cache(sa_unwrap(self)); }
static void sa_cleanup(const void *self) { if (sdk_sa.cleanup) sdk_sa.cleanup(sa_unwrap(self)); }
static u64 sa_size_of(const void *self, const void *ptr) { return sdk_sa.size_of ? sdk_sa.size_of(sa_unwrap(self), ptr) : 0; }
static u64 sa_total_free(const void *self) { return sdk_sa.total_free ? sdk_sa.total_free(sa_unwrap(self)) : 0; }
static u64 sa_allocatable(const void *self) { return sdk_sa.allocatable ? sdk_sa.allocatable(sa_unwrap(self)) : 0; }
static void sa_walk(const void *self, void *cb, void *ud) { if (sdk_sa.walk) sdk_sa.walk(sa_unwrap(self), cb, ud); }
static void sa_dump(const void *self) { if (sdk_sa.dump) sdk_sa.dump(sa_unwrap(self)); }
static SaHash sa_hash(const void *self) {
    SaHash z = {0};
    return sdk_sa.hash ? sdk_sa.hash(sa_unwrap(self)) : z;
}

static void *compat_std_alloc_override(const char *name) {
    if (strncmp(name, "_ZN2nn3mem17StandardAllocator", 29) && strncmp(name, "_ZNK2nn3mem17StandardAllocator", 30)) return NULL;
    sa_resolve_sdk();
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocatorC1Ev") || !strcmp(name, "_ZN2nn3mem17StandardAllocatorC2Ev")) return sa_c1;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocatorC1EPvm") || !strcmp(name, "_ZN2nn3mem17StandardAllocatorC2EPvm")) return sa_c1_2;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocatorC1EPvmb") || !strcmp(name, "_ZN2nn3mem17StandardAllocatorC2EPvmb")) return sa_c1_3;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator10InitializeEPvm")) return sa_init2;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator10InitializeEPvmb")) return sa_init3;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator8FinalizeEv")) return sa_finalize;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator8AllocateEm")) return sa_alloc1;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator8AllocateEmm")) return sa_alloc2;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator4FreeEPv")) return sa_free;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator10ReallocateEPvm")) return sa_realloc;
    if (!strcmp(name, "_ZN2nn3mem17StandardAllocator6ShrinkEPvm")) return sa_shrink;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator16ClearThreadCacheEv")) return sa_clear_cache;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator21CleanUpManagementAreaEv")) return sa_cleanup;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator9GetSizeOfEPKv")) return sa_size_of;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator16GetTotalFreeSizeEv")) return sa_total_free;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator18GetAllocatableSizeEv")) return sa_allocatable;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator19WalkAllocatedBlocksEPFiPvmS2_ES2_")) return sa_walk;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator4DumpEv")) return sa_dump;
    if (!strcmp(name, "_ZNK2nn3mem17StandardAllocator4HashEv")) return sa_hash;
    return NULL;
}

static const u8 *compat_tls_tdata;
static u64 compat_tls_tdata_sz, compat_tls_total_sz;
static u64 compat_boot_tp, compat_main_own_tp;
static int compat_tls_ready;
static u8 compat_main_tls[24576];

#define COMPAT_TLS_SLOTS 512u
static u8 compat_tls_arena[(COMPAT_TLS_SLOTS + 2u) * 8192u];
static u32 compat_tls_slot_used[COMPAT_TLS_SLOTS];

typedef struct {
    void (*entry)(void *);
    void *arg;
    u32 in_use;
    u32 tls_idx;
} CompatThreadSlot;
static CompatThreadSlot compat_threads[COMPAT_TLS_SLOTS];
static CompatThreadSlot compat_guest_threads[COMPAT_TLS_SLOTS];

typedef struct {
    u64 tp;
    void (*dtor)(void *);
    void *obj;
} CompatTlsDtor;
#define COMPAT_DTOR_MAX 2048u
static CompatTlsDtor compat_tls_dtors[COMPAT_DTOR_MAX];
static u32 compat_tls_dtor_lock;

static u64 compat_seeded_tps[256];
static u32 compat_seeded_tp_count, compat_seeded_tp_lock;

void nx2_compat_lazy_seed_tp(void) {
    if (!compat_main_own_tp || !compat_tls_tdata || !compat_tls_tdata_sz || compat_tls_tdata_sz > 900) return;
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (!tp || tp == compat_main_own_tp) return;
    if ((tp & 0x1fffull) != 0) return;
    const u32 cur_n = __atomic_load_n(&compat_seeded_tp_count, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < cur_n && i < 256; i++)
        if (compat_seeded_tps[i] == tp) return;
    while (__atomic_exchange_n(&compat_seeded_tp_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    int already = 0;
    for (u32 i = 0; i < compat_seeded_tp_count && i < 256; i++)
        if (compat_seeded_tps[i] == tp) { already = 1; break; }
    if (!already && compat_seeded_tp_count < 256) {
        const u64 new_tp = tp + 0x400ull;
        MemoryInfo mi = {0};
        u32 pi = 0;
        if (R_SUCCEEDED(svcQueryMemory(&mi, &pi, new_tp)) && (mi.perm & Perm_W) &&
            new_tp + 0x400ull <= mi.addr + mi.size) {
            for (u64 i = 0; i < 0x400ull; i++) ((u8 *)new_tp)[i] = 0;
            *(u64 *)(new_tp + 0) = *(const u64 *)(tp + 0);
            *(u64 *)(new_tp + 8) = *(const u64 *)(tp + 8);
            for (u64 i = 0; i < compat_tls_tdata_sz; i++) ((u8 *)new_tp)[16 + i] = compat_tls_tdata[i];
            __asm__ volatile("msr tpidr_el0, %0" :: "r"(new_tp) : "memory");
            if (compat_seeded_tp_count < 6)
                nx2_log("[tls] shifted+seeded worker tp %p -> %p\n", tp, new_tp);
        }
        compat_seeded_tps[compat_seeded_tp_count] = tp;
        __atomic_store_n(&compat_seeded_tp_count, compat_seeded_tp_count + 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&compat_seeded_tp_lock, 0, __ATOMIC_RELEASE);
}

static int compat_cxa_thread_atexit(void (*dtor)(void *), void *obj, void *dso) {
    (void)dso;
    nx2_compat_lazy_seed_tp();
    if (!dtor) return 0;
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    while (__atomic_exchange_n(&compat_tls_dtor_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    for (u32 i = 0; i < COMPAT_DTOR_MAX; i++) {
        if (!compat_tls_dtors[i].dtor) {
            compat_tls_dtors[i].tp = tp;
            compat_tls_dtors[i].dtor = (void (*)(void *))((u64)dtor & ((1ull << 39) - 1));
            compat_tls_dtors[i].obj = obj;
            break;
        }
    }
    __atomic_store_n(&compat_tls_dtor_lock, 0, __ATOMIC_RELEASE);
    return 0;
}

static void compat_run_thread_dtors(u64 tp) {
    if (!tp) return;
    for (;;) {
        void (*fn)(void *) = NULL;
        void *obj = NULL;
        while (__atomic_exchange_n(&compat_tls_dtor_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
        for (u32 i = COMPAT_DTOR_MAX; i > 0; i--) {
            if (compat_tls_dtors[i - 1].dtor && compat_tls_dtors[i - 1].tp == tp) {
                fn = compat_tls_dtors[i - 1].dtor;
                obj = compat_tls_dtors[i - 1].obj;
                compat_tls_dtors[i - 1].tp = 0;
                compat_tls_dtors[i - 1].dtor = NULL;
                compat_tls_dtors[i - 1].obj = NULL;
                break;
            }
        }
        __atomic_store_n(&compat_tls_dtor_lock, 0, __ATOMIC_RELEASE);
        if (!fn) break;
        fn(obj);
    }
}

static CompatThreadSlot *compat_alloc_tls_slot(CompatThreadSlot *pool) {
    for (u32 i = 0; i < COMPAT_TLS_SLOTS; i++) {
        u32 exp = 0;
        if (__atomic_compare_exchange_n(&pool[i].in_use, &exp, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            pool[i].tls_idx = ~0u;
            return &pool[i];
        }
    }
    return NULL;
}

static u64 compat_init_tp_8k(u64 tp) {
    u8 *neg = (u8 *)(tp - 0x200ull);
    for (u64 i = 0; i < 0x2000ull; i++) neg[i] = 0;
    const u64 max_copy = 0x1df0ull;
    const u64 n = compat_tls_tdata_sz < max_copy ? compat_tls_tdata_sz : max_copy;
    for (u64 i = 0; compat_tls_tdata && i < n; i++) ((u8 *)tp)[16 + i] = compat_tls_tdata[i];
    *(u64 *)tp = tp;
    return tp;
}

static u64 compat_setup_tls_buf(u8 *buf, u64 cap) {
    (void)cap;
    const u64 aligned = ((u64)buf + 0x1fffull) & ~0x1fffull;
    return compat_init_tp_8k(aligned + 0x2000ull);
}

static u64 compat_alloc_arena_tp(u32 *out_idx) {
    const u64 base = ((u64)compat_tls_arena + 0x1fffull) & ~0x1fffull;
    for (u32 i = 0; i < COMPAT_TLS_SLOTS; i++) {
        u32 exp = 0;
        if (__atomic_compare_exchange_n(&compat_tls_slot_used[i], &exp, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            if (out_idx) *out_idx = i;
            return compat_init_tp_8k(base + (u64)(i + 1u) * 0x2000ull);
        }
    }
    return 0;
}

static void compat_free_arena_tp(u32 idx) {
    if (idx < COMPAT_TLS_SLOTS)
        __atomic_store_n(&compat_tls_slot_used[idx], 0u, __ATOMIC_RELEASE);
}

static void compat_thread_entry(void *raw) {
    CompatThreadSlot *s = (CompatThreadSlot *)raw;
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (!tp && compat_tls_ready) {
        tp = compat_alloc_arena_tp(&s->tls_idx);
        if (tp) __asm__ volatile("msr tpidr_el0, %0" :: "r"(tp) : "memory");
    }
    s->entry(s->arg);
    compat_run_thread_dtors(tp);
    compat_free_arena_tp(s->tls_idx);
    __atomic_store_n(&s->in_use, 0u, __ATOMIC_RELEASE);
}

static u32 (*real_compat_create_thread6)(void *, void *, void *, void *, u64, int);
static u32 (*real_compat_create_thread7)(void *, void *, void *, void *, u64, int, int);

static void compat_guest_thread_entry(void *raw) {
    CompatThreadSlot *s = (CompatThreadSlot *)raw;
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (compat_main_own_tp) {
        __asm__ volatile("msr tpidr_el0, %0" :: "r"(0ull) : "memory");
        tp = 0;
    } else if ((!tp || (tp & 0x1fffull) != 0) && compat_tls_ready) {
        tp = compat_alloc_arena_tp(&s->tls_idx);
        if (tp) __asm__ volatile("msr tpidr_el0, %0" :: "r"(tp) : "memory");
    } else if (tp && compat_tls_tdata && compat_tls_tdata_sz <= 1400) {
        for (u64 i = 0; i < compat_tls_tdata_sz; i++) ((u8 *)tp)[16 + i] = compat_tls_tdata[i];
    }
    static u32 logged;
    if (__atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED) <= 4) {
        nx2_log("[tls] worker guest entry=%p tp=%p own_tp=%p\n", (u64)s->entry, tp, compat_main_own_tp);
    }
    s->entry(s->arg);
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    compat_run_thread_dtors(tp);
    compat_free_arena_tp(s->tls_idx);
    __atomic_store_n(&s->in_use, 0u, __ATOMIC_RELEASE);
}

static void compat_wrap_guest_thread_args(void **inout_entry, void **inout_arg) {
    if (!inout_entry || !*inout_entry) return;
    CompatThreadSlot *s = compat_alloc_tls_slot(compat_guest_threads);
    if (!s) return;
    s->entry = (void (*)(void *))((u64)*inout_entry & ((1ull << 39) - 1));
    s->arg = inout_arg ? *inout_arg : NULL;
    *inout_entry = (void *)compat_guest_thread_entry;
    if (inout_arg) *inout_arg = s;
}

static u32 compat_create_thread6(void *t, void *entry, void *arg, void *stack, u64 sz, int prio) {
    compat_wrap_guest_thread_args(&entry, &arg);
    return real_compat_create_thread6(t, entry, arg, stack, sz, prio);
}
static u32 compat_create_thread7(void *t, void *entry, void *arg, void *stack, u64 sz, int prio, int core) {
    compat_wrap_guest_thread_args(&entry, &arg);
    return real_compat_create_thread7(t, entry, arg, stack, sz, prio, core);
}
int nx2_compat_wrap_thread(u64 *inout_entry, u64 *inout_arg) {
    if (!compat_tls_ready || !inout_entry || !inout_arg) return 0;
    CompatThreadSlot *s = compat_alloc_tls_slot(compat_threads);
    if (!s) return 0;
    s->entry = (void (*)(void *))(*inout_entry & ((1ull << 39) - 1));
    s->arg = (void *)*inout_arg;
    *inout_entry = (u64)compat_thread_entry;
    *inout_arg = (u64)s;
    return 1;
}

static void *(*guest_nv_alloc)(u64, u64, void *);
static void (*guest_nv_free)(void *, void *);
static void *(*guest_nv_realloc)(void *, u64, void *);
static void *guest_nv_user;

static void *traced_nv_alloc(u64 size, u64 align, void *user) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    void *p = guest_nv_alloc ? guest_nv_alloc(size, align, user) : NULL;
    if (k <= 32 || !p)
        nx2_log("[gfx] nv_alloc #%u(size=%x, align=%x, user=%p) -> %p\n", (u64)k, size, align, (u64)user, (u64)p);
    return p;
}
static void traced_nv_free(void *ptr, void *user) {
    if (guest_nv_free) guest_nv_free(ptr, user);
}
static void *traced_nv_realloc(void *ptr, u64 size, void *user) {
    void *p = guest_nv_realloc ? guest_nv_realloc(ptr, size, user) : NULL;
    nx2_log("[gfx] nv_realloc(ptr=%p, size=%x) -> %p\n", (u64)ptr, size, (u64)p);
    return p;
}

static void (*real_nv_set_alloc)(void *, void *, void *, void *);
static void compat_nv_set_alloc(void *a, void *f, void *r, void *u) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_nv_set_alloc, &m, &o);
    guest_nv_alloc = (void *(*)(u64, u64, void *))a;
    guest_nv_free = (void (*)(void *, void *))f;
    guest_nv_realloc = (void *(*)(void *, u64, void *))r;
    guest_nv_user = u;
    nx2_log("[gfx] nv::SetGraphicsAllocator(alloc=%p, free=%p, realloc=%p, user=%p) via %s+%x\n",
            (u64)a, (u64)f, (u64)r, (u64)u, m, o);
    real_nv_set_alloc(traced_nv_alloc, traced_nv_free, traced_nv_realloc, u);
}

extern u64 nx2_compat_1b6e40_lr, nx2_compat_1b6e2c_epilogue, nx2_compat_4143028_slot;

static void (*real_nv_set_devtools_alloc)(void *, void *, void *, void *);
static void compat_nv_set_devtools_alloc(void *a, void *f, void *r, void *u) {
    nx2_log("[gfx] nv::SetGraphicsDevtoolsAllocator(alloc=%p, free=%p, realloc=%p, user=%p)\n",
            (u64)a, (u64)f, (u64)r, (u64)u);
    real_nv_set_devtools_alloc(a, f, r, u);
}

static void *compat_vi_sym(const char *name) {
    if (nx2_compat_vi_force_sdk()) {
        void *s = nx2_compat_sdk_symbol(name);
        if (s) return s;
    }
    return nx2_symbol(name);
}

static void (*real_vi_init)(void);
static void compat_vi_init(void) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_vi_init, &m, &o);
    nx2_log("[vi] nn::vi::Initialize() via %s+%x start\n", m, o);
    real_vi_init();
    nx2_log("[vi] nn::vi::Initialize() ok\n");
}
static u32 (*real_vi_open_disp)(void **);
static u32 compat_vi_open_disp(void **out_disp) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_vi_open_disp, &m, &o);
    const u32 rc = real_vi_open_disp(out_disp);
    nx2_log("[vi] OpenDefaultDisplay(out=%p) via %s+%x -> rc=%x, disp=%p\n",
            (u64)out_disp, m, o, (u64)rc, out_disp ? (u64)*out_disp : 0);
    return rc;
}
static u32 (*real_vi_create_layer2)(void **, void *);
static u32 compat_vi_create_layer2(void **out_layer, void *disp) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_vi_create_layer2, &m, &o);
    nx2_log("[vi] CreateLayer(disp=%p) via %s+%x start\n", (u64)disp, m, o);
    const u32 rc = real_vi_create_layer2(out_layer, disp);
    nx2_log("[vi] CreateLayer(disp=%p) -> rc=%x, layer=%p\n", (u64)disp, (u64)rc, out_layer ? (u64)*out_layer : 0);
    return rc;
}
static u32 (*real_vi_create_layer4)(void **, void *, int, int);
static u32 compat_vi_create_layer4(void **out_layer, void *disp, int w, int h) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_vi_create_layer4, &m, &o);
    nx2_log("[vi] CreateLayer(disp=%p, %dx%d) via %s+%x start\n", (u64)disp, (s64)w, (s64)h, m, o);
    const u32 rc = real_vi_create_layer4(out_layer, disp, w, h);
    nx2_log("[vi] CreateLayer(disp=%p, %dx%d) -> rc=%x, layer=%p\n", (u64)disp, (s64)w, (s64)h, (u64)rc, out_layer ? (u64)*out_layer : 0);
    return rc;
}
static u32 (*real_vi_get_window)(void **, void *);
static u32 compat_vi_get_window(void **out_win, void *layer) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_vi_get_window, &m, &o);
    nx2_log("[vi] GetNativeWindow(layer=%p) via %s+%x start\n", (u64)layer, m, o);
    const u32 rc = real_vi_get_window(out_win, layer);
    nx2_log("[vi] GetNativeWindow(layer=%p) -> rc=%x, win=%p\n", (u64)layer, (u64)rc, out_win ? (u64)*out_win : 0);
    return rc;
}

static void compat_vi_dump_off(const u8 *base, const char *tag, u32 off, u32 rows) {
    const u32 *ins = (const u32 *)(base + off);
    for (u32 r = 0; r < rows; r++) {
        const u32 *q = ins + r * 8;
        nx2_log("[nvn]   %s +%06x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                tag, (u64)(off + r * 32), (u64)q[0], (u64)q[1], (u64)q[2], (u64)q[3],
                (u64)q[4], (u64)q[5], (u64)q[6], (u64)q[7]);
    }
}

static u64 compat_decode_plt(const u8 *base, u32 plt_off) {
    const u32 *ins = (const u32 *)(base + plt_off);
    u32 i0 = ins[0], i1 = ins[1];
    u64 pc = (u64)(base + plt_off);
    if ((i0 & 0xfffff01f) == 0xd503201f) { pc += 4; i0 = ins[1]; i1 = ins[2]; }
    if ((i0 & 0x9f00001f) == 0x90000010 && (i1 & 0xffc003e0) == 0xf9400200) {
        const s64 imm21 = (s64)((s32)(((i0 >> 5) & 0x7ffffu) << 13) >> 11) | (s64)((i0 >> 29) & 3u);
        const u64 slot_addr = (pc & ~0xfffull) + (u64)(imm21 << 12) + (((i1 >> 10) & 0xfffu) * 8ull);
        MemoryInfo mi = {0};
        u32 pt = 0;
        if (R_SUCCEEDED(svcQueryMemory(&mi, &pt, slot_addr)) && (mi.perm & Perm_R))
            return (*(const u64 *)slot_addr) & ((1ull << 39) - 1);
    }
    return 0;
}

static u64 compat_nvn_403a068;

static int compat_ensure_writable_got(u8 *base, u32 got_off, void *fallback, const char *label) {
    u64 *slot = (u64 *)(base + got_off);
    MemoryInfo mi_slot = {0}, mi_val = {0};
    u32 pt = 0;
    const u64 val = *slot;
    int val_ok = 0;
    if (val && R_SUCCEEDED(svcQueryMemory(&mi_val, &pt, val)) && (mi_val.perm & Perm_W)) val_ok = 1;
    nx2_log("[nvn]   %s (+%x) = %p (writable=%d)\n", label, (u64)got_off, val, val_ok);
    if (!val_ok && fallback && R_SUCCEEDED(svcQueryMemory(&mi_slot, &pt, (u64)slot)) && (mi_slot.perm & Perm_W)) {
        *slot = (u64)fallback;
        nx2_log("[nvn]   %s patched NULL/RO GOT -> %p\n", label, (u64)fallback);
        return 1;
    }
    return val_ok;
}

static void __attribute__((unused)) compat_dump_tree2(const u8 *base, u32 root_start, u32 root_words) {
    u32 q_off[24] = {0}, q_lvl[24] = {0}, q_words[24] = {0};
    u32 nq = 0;
    q_off[nq] = root_start;
    q_lvl[nq] = 0;
    q_words[nq++] = root_words;
    for (u32 idx = 0; idx < nq; idx++) {
        const u32 fn = q_off[idx], lvl = q_lvl[idx], nw = q_words[idx];
        char tag[24];
        tag[0] = 'L'; tag[1] = (char)('0' + lvl); tag[2] = 0;
        compat_vi_dump_off(base, tag, fn, (nw + 7u) / 8u);
        if (lvl >= 2) continue;
        for (u32 w = 0; w < nw; w++) {
            const u32 off = fn + w * 4u;
            const u32 ins = *(const u32 *)(base + off);
            const u32 op = ins & 0xfc000000u;
            if (op != 0x94000000u && op != 0x14000000u) continue;
            const s32 imm26 = ((s32)(ins << 6)) >> 4;
            u32 tgt = off + (u32)imm26;
            if (tgt >= fn && tgt < fn + nw * 4u) continue;
            if (tgt >= 0x2bd0000u) {
                const u64 real_tgt = compat_decode_plt(base, tgt);
                const char *m = "?";
                u64 o = real_tgt;
                if (real_tgt) nx2_where(real_tgt, &m, &o);
                nx2_log("[nvn]   L%u +%x -> plt +%x -> %p (%s+%x)\n", (u64)lvl, (u64)off, (u64)tgt, real_tgt, m, o);
                if (!strcmp(m, "nnCompat") && o < 0x2bd0000u) tgt = (u32)o;
                else continue;
            } else {
                nx2_log("[nvn]   L%u +%x -> +%x\n", (u64)lvl, (u64)off, (u64)tgt);
            }
            int seen = 0;
            for (u32 k = 0; k < nq; k++) if (q_off[k] == tgt) seen = 1;
            if (!seen && nq < 24) {
                q_off[nq] = tgt;
                q_lvl[nq] = lvl + 1u;
                q_words[nq++] = (lvl == 0) ? 96u : 64u;
            }
        }
    }
}

static u8 (*real_nvn_dev_init)(void *, const void *);
static u8 compat_nvn_dev_init(void *dev, const void *builder) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_nvn_dev_init, &m, &o);
    u64 rem_tot = 0, rem_used = 0;
    svcGetInfo(&rem_tot, 31, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&rem_used, 32, CUR_PROCESS_HANDLE, 0);
    nx2_log("[nvn] DeviceInitialize(dev=%p, builder=%p) via %s+%x start (remote=%u/%u MB)\n",
            (u64)dev, (u64)builder, m, o, rem_used >> 20, rem_tot >> 20);
    if (!strcmp(m, "nnCompat") && o == 0x336ac0) {
        u8 *base = ((u8 *)((u64)real_nvn_dev_init & ((1ull << 39) - 1))) - o;
        compat_ensure_writable_got(base, 0x4038518, &compat_nvn_403a068, "got_4038518");
    }
    const u8 ok = real_nvn_dev_init(dev, builder);
    nx2_log("[nvn] DeviceInitialize -> ok=%u\n", (u64)ok);
    return ok;
}
static u8 (*real_nvn_pool_init)(void *, const void *);
static u8 compat_nvn_pool_init(void *pool, const void *builder) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const u64 *b = (const u64 *)builder;
    const u8 ok = real_nvn_pool_init(pool, builder);
    if (k <= 32 || !ok)
        nx2_log("[nvn] MemoryPoolInitialize #%u(pool=%p, builder=%p [0]=%p [1]=%p [2]=%p [3]=%x) -> ok=%u\n",
                (u64)k, (u64)pool, (u64)builder, b ? b[0] : 0, b ? b[1] : 0, b ? b[2] : 0, b ? b[3] : 0, (u64)ok);
    return ok;
}
static u8 (*real_nvn_queue_init)(void *, const void *);
static u8 compat_nvn_queue_init(void *q, const void *builder) {
    nx2_log("[nvn] QueueInitialize(q=%p, builder=%p) start\n", (u64)q, (u64)builder);
    const u8 ok = real_nvn_queue_init(q, builder);
    nx2_log("[nvn] QueueInitialize -> ok=%u\n", (u64)ok);
    return ok;
}
static u8 (*real_nvn_win_init)(void *, const void *);
static u8 compat_nvn_win_init(void *win, const void *builder) {
    nx2_log("[nvn] WindowInitialize(win=%p, builder=%p) start\n", (u64)win, (u64)builder);
    const u8 ok = real_nvn_win_init(win, builder);
    nx2_log("[nvn] WindowInitialize -> ok=%u\n", (u64)ok);
    return ok;
}
volatile u32 nx2_post_sync_budget;
extern int nx2_trace_on;
static int compat_post_sync_take(void) {
    u32 b = __atomic_load_n(&nx2_post_sync_budget, __ATOMIC_RELAXED);
    while (b > 0) {
        if (__atomic_compare_exchange_n(&nx2_post_sync_budget, &b, b - 1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return 1;
    }
    return 0;
}

static u8 (*real_nvn_tex_init)(void *, const void *);
static u8 compat_nvn_tex_init(void *tex, const void *builder) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 8 || ps) nx2_log("[nvn] TextureInitialize #%u(tex=%p, builder=%p) thr=%x start\n", (u64)k, (u64)tex, (u64)builder, (u64)nx2_thread_handle());
    const u8 ok = real_nvn_tex_init(tex, builder);
    if (k <= 8 || ps || !ok) nx2_log("[nvn] TextureInitialize #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u8 (*real_nvn_sync_init)(void *, void *);
static u8 compat_nvn_sync_init(void *sync, void *dev) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 8 || ps) nx2_log("[nvn] SyncInitialize #%u(sync=%p, dev=%p) start\n", (u64)k, (u64)sync, (u64)dev);
    const u8 ok = real_nvn_sync_init(sync, dev);
    if (k <= 8 || ps || !ok) nx2_log("[nvn] SyncInitialize #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u32 (*real_nvn_sync_wait)(const void *, u64);
static u32 compat_nvn_sync_wait(const void *sync, u64 timeout_ns) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 4)
        nx2_log("[nvn] SyncWait #%u(sync=%p, timeout=%x) start\n", (u64)k, (u64)sync, timeout_ns);
    const u32 r = real_nvn_sync_wait(sync, timeout_ns);
    if (k <= 4 || (r != 0 && r != 1))
        nx2_log("[nvn] SyncWait #%u -> r=%u\n", (u64)k, (u64)r);
    return r;
}
static u8 (*real_nvn_cmd_init)(void *, void *);
static u8 compat_nvn_cmd_init(void *cmd, void *dev) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 12 || ps) nx2_log("[nvn] CommandBufferInitialize #%u(cmd=%p, dev=%p) thr=%x start\n", (u64)k, (u64)cmd, (u64)dev, (u64)nx2_thread_handle());
    const u8 ok = real_nvn_cmd_init(cmd, dev);
    if (k <= 12 || ps || !ok) nx2_log("[nvn] CommandBufferInitialize #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u8 (*real_nvn_buf_init)(void *, const void *);
static u8 compat_nvn_buf_init(void *buf, const void *builder) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 8 || ps) nx2_log("[nvn] BufferInitialize #%u(buf=%p, builder=%p) thr=%x start\n", (u64)k, (u64)buf, (u64)builder, (u64)nx2_thread_handle());
    const u8 ok = real_nvn_buf_init(buf, builder);
    if (k <= 8 || ps || !ok) nx2_log("[nvn] BufferInitialize #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u8 (*real_nvn_prog_init)(void *, void *);
static u8 compat_nvn_prog_init(void *prog, void *dev) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 8 || ps) nx2_log("[nvn] ProgramInitialize #%u(prog=%p, dev=%p) thr=%x start\n", (u64)k, (u64)prog, (u64)dev, (u64)nx2_thread_handle());
    const u8 ok = real_nvn_prog_init(prog, dev);
    if (k <= 8 || ps || !ok) nx2_log("[nvn] ProgramInitialize #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u8 (*real_nvn_prog_shaders)(void *, int, const void *);
static u8 compat_nvn_prog_shaders(void *prog, int count, const void *stage_data) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 8 || ps) nx2_log("[nvn] ProgramSetShaders #%u(prog=%p, count=%d, data=%p) start\n", (u64)k, (u64)prog, (s64)count, (u64)stage_data);
    const u8 ok = real_nvn_prog_shaders(prog, count, stage_data);
    if (k <= 8 || ps || !ok) nx2_log("[nvn] ProgramSetShaders #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static u8 (*real_nvn_prog_shaders_ext)(void *, int, const void *);
static u8 compat_nvn_prog_shaders_ext(void *prog, int count, const void *ext_data) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    const int ps = compat_post_sync_take();
    if (k <= 16 || ps) nx2_log("[nvn] ProgramSetShadersExt #%u(prog=%p, count=%d, ext=%p) start\n", (u64)k, (u64)prog, (s64)count, (u64)ext_data);
    const u8 ok = real_nvn_prog_shaders_ext(prog, count, ext_data);
    if (k <= 16 || ps || !ok) nx2_log("[nvn] ProgramSetShadersExt #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static void (*real_nvn_q_submit)(void *, int, const u64 *);
static void compat_nvn_q_submit(void *q, int count, const u64 *handles) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8) nx2_log("[nvn] QueueSubmitCommands #%u(q=%p, count=%d) start\n", (u64)k, (u64)q, (s64)count);
    real_nvn_q_submit(q, count, handles);
    if (k <= 8) nx2_log("[nvn] QueueSubmitCommands #%u done\n", (u64)k);
}
static void (*real_nvn_q_flush)(void *);
static void compat_nvn_q_flush(void *q) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8) nx2_log("[nvn] QueueFlush #%u(q=%p) start\n", (u64)k, (u64)q);
    real_nvn_q_flush(q);
    if (k <= 8) nx2_log("[nvn] QueueFlush #%u done\n", (u64)k);
}
static void (*real_nvn_q_finish)(void *);
static void compat_nvn_q_finish(void *q) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8) nx2_log("[nvn] QueueFinish #%u(q=%p) start\n", (u64)k, (u64)q);
    real_nvn_q_finish(q);
    if (k <= 8) nx2_log("[nvn] QueueFinish #%u done\n", (u64)k);
}
static void (*real_nvn_q_fence)(void *, void *, int, int);
static void compat_nvn_q_fence(void *q, void *sync, int cond, int flags) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8) nx2_log("[nvn] QueueFenceSync #%u(q=%p, sync=%p, cond=%d, flags=%x) start\n", (u64)k, (u64)q, (u64)sync, (s64)cond, (u64)flags);
    real_nvn_q_fence(q, sync, cond, flags);
    if (k <= 8) nx2_log("[nvn] QueueFenceSync #%u done\n", (u64)k);
}
static u8 (*real_nvn_q_waitsync)(void *, const void *);
static u8 compat_nvn_q_waitsync(void *q, const void *sync) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8) nx2_log("[nvn] QueueWaitSync #%u(q=%p, sync=%p) start\n", (u64)k, (u64)q, (u64)sync);
    const u8 ok = real_nvn_q_waitsync(q, sync);
    if (k <= 8) nx2_log("[nvn] QueueWaitSync #%u -> ok=%u\n", (u64)k, (u64)ok);
    return ok;
}
static void __attribute__((unused)) compat_scan_addr_refs(const u8 *base, u64 target_rel, const char *label) {
    const u64 tgt_page = target_rel & ~0xfffull;
    const u32 tgt_lo = (u32)(target_rel & 0xfffull);
    u32 hits = 0;
    for (u32 off = 0; off + 32 <= 0x2bdc000u && hits < 16; off += 4) {
        const u32 i0 = *(const u32 *)(base + off);
        if ((i0 & 0x9f000000u) != 0x90000000u) continue;
        const s64 imm21 = (s64)((s32)(((i0 >> 5) & 0x7ffffu) << 13) >> 11) | (s64)((i0 >> 29) & 3u);
        const u64 page = ((u64)off & ~0xfffull) + (u64)(imm21 << 12);
        if (page != tgt_page) continue;
        const u32 rd = i0 & 0x1fu;
        for (u32 k = 1; k <= 6 && off + k * 4u < 0x2bdc000u; k++) {
            const u32 ik = *(const u32 *)(base + off + k * 4u);
            const u32 rn = (ik >> 5) & 0x1fu;
            if (rn != rd) continue;
            u32 lo = 0xffffffffu;
            if ((ik & 0xff800000u) == 0x91000000u) lo = (ik >> 10) & 0xfffu;
            else if ((ik & 0xffc00000u) == 0xf9400000u || (ik & 0xffc00000u) == 0xf9000000u)
                lo = ((ik >> 10) & 0xfffu) * 8u;
            if (lo == tgt_lo) {
                hits++;
                nx2_log("[nvn]   ref %s #%u at +%x (+%x: %08x)\n", label, (u64)hits, (u64)off, (u64)(off + k * 4u), (u64)ik);
                const u32 dump_start = off >= 0x20u ? (off - 0x20u) & ~0x1fu : 0;
                compat_vi_dump_off(base, label, dump_start, 5);
                break;
            }
        }
    }
}

static u8 compat_win_sync_fallback[256];
static u32 (*real_nvn_win_acquire)(void *, void *, int *);
static u32 compat_nvn_win_acquire(void *win, void *sync, int *idx) {
    static u32 n;
    const u32 k = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (k <= 8)
        nx2_log("[nvn] WindowAcquireTexture #%u(win=%p, sync=%p, idx=%p) start\n",
                (u64)k, (u64)win, (u64)sync, (u64)idx);
    if (win && !*(void **)((u8 *)win + 216))
        *(void **)((u8 *)win + 216) = compat_win_sync_fallback;
    const u32 r = real_nvn_win_acquire(win, sync, idx);
    if (k <= 8 || r != 0)
        nx2_log("[nvn] WindowAcquireTexture #%u(win=%p) -> r=%u, idx=%d\n", (u64)k, (u64)win, (u64)r, idx ? (s64)*idx : -1);
    return r;
}
static volatile u32 compat_present_count;
int nx2_compat_has_presented(void) {
    return __atomic_load_n(&compat_present_count, __ATOMIC_RELAXED) != 0;
}
static void (*real_nvn_queue_present)(void *, void *, int);
static void compat_nvn_queue_present(void *q, void *win, int idx) {
    const u32 k = __atomic_add_fetch(&compat_present_count, 1, __ATOMIC_RELAXED);
    if (k == 16 && !nx2_debug) nx2_log_wait(0);
    if (k <= 8 || (k & 255u) == 0)
        nx2_log("[nvn] QueuePresentTexture #%u(q=%p, win=%p, idx=%d) start\n", (u64)k, (u64)q, (u64)win, (s64)idx);
    real_nvn_queue_present(q, win, idx);
    if (k <= 8)
        nx2_log("[nvn] QueuePresentTexture #%u done\n", (u64)k);
}

#define NVN_TRACE_MAX 512u
extern const u32 nx2_nvn_trace_pool[];
void *nx2_nvn_trace_targets[NVN_TRACE_MAX];
u8 nx2_nvn_trace_seen[NVN_TRACE_MAX];
static char nvn_trace_names[NVN_TRACE_MAX][64];
static u32 nvn_trace_count, nvn_trace_lock;

void *nx2_nvn_trace_called(u32 id, u64 a0, u64 a1, u64 a2, u64 a3, u64 lr) {
    if (id >= NVN_TRACE_MAX) return NULL;
    void *fn = nx2_nvn_trace_targets[id];
    const int ps = compat_post_sync_take();
    u8 c = __atomic_load_n(&nx2_nvn_trace_seen[id], __ATOMIC_RELAXED);
    if (c < 250) c = __atomic_add_fetch(&nx2_nvn_trace_seen[id], 1, __ATOMIC_RELAXED);
    if (c <= 4 || ps) {
        const char *cm = "?", *tm = "?";
        u64 co = lr, to = (u64)fn;
        nx2_where(lr, &cm, &co);
        if (fn) nx2_where((u64)fn, &tm, &to);
        nx2_log("[nvn-call] %s #%u(x0=%p, x1=%p, x2=%p, x3=%p) thr=%x from %s+%x -> %s+%x\n",
                nvn_trace_names[id], (u64)c, a0, a1, a2, a3, (u64)nx2_thread_handle(), cm, co, tm, to);
    }
    return fn;
}

static void *compat_nvn_wrap_generic(const char *fname, void *fn) {
    while (__atomic_exchange_n(&nvn_trace_lock, 1, __ATOMIC_ACQUIRE)) svcSleepThread(0);
    void *out = fn;
    for (u32 i = 0; i < nvn_trace_count; i++) {
        if (!strncmp(nvn_trace_names[i], fname, sizeof(nvn_trace_names[i]) - 1)) {
            out = (void *)(nx2_nvn_trace_pool + 2u * i);
            __atomic_store_n(&nvn_trace_lock, 0, __ATOMIC_RELEASE);
            return out;
        }
    }
    if (nvn_trace_count < NVN_TRACE_MAX) {
        const u32 idx = nvn_trace_count++;
        u32 j = 0;
        for (; fname[j] && j + 1 < sizeof(nvn_trace_names[idx]); j++) nvn_trace_names[idx][j] = fname[j];
        nvn_trace_names[idx][j] = 0;
        __atomic_store_n(&nx2_nvn_trace_targets[idx], fn, __ATOMIC_RELEASE);
        out = (void *)(nx2_nvn_trace_pool + 2u * idx);
    }
    __atomic_store_n(&nvn_trace_lock, 0, __ATOMIC_RELEASE);
    return out;
}

static void *(*real_nvn_get_proc)(void *, const char *);
static void *compat_nvn_get_proc(void *dev, const char *fname) {
    void *raw = real_nvn_get_proc(dev, fname);
    void *fn = (void *)((u64)raw & ((1ull << 39) - 1));
    static u32 logged;
    const u32 k = __atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED);
    if (k <= 24 || !fn || (u64)raw != (u64)fn) {
        const char *m = "?";
        u64 o = (u64)fn;
        if (fn) nx2_where((u64)fn, &m, &o);
        nx2_log("[nvn] GetProc #%u(\"%s\") -> %p (%s+%x%s)\n",
                (u64)k, fname ? fname : "(null)", (u64)fn, m, o, (u64)raw != (u64)fn ? ", PAC stripped" : "");
    }
    if (fname && fn) {
        if (!strcmp(fname, "nvnDeviceInitialize")) { real_nvn_dev_init = (u8 (*)(void *, const void *))fn; return compat_nvn_dev_init; }
        if (!strcmp(fname, "nvnMemoryPoolInitialize")) { real_nvn_pool_init = (u8 (*)(void *, const void *))fn; return compat_nvn_pool_init; }
        if (!strcmp(fname, "nvnQueueInitialize")) { real_nvn_queue_init = (u8 (*)(void *, const void *))fn; return compat_nvn_queue_init; }
        if (!strcmp(fname, "nvnWindowInitialize")) { real_nvn_win_init = (u8 (*)(void *, const void *))fn; return compat_nvn_win_init; }
        if (!strcmp(fname, "nvnTextureInitialize")) { real_nvn_tex_init = (u8 (*)(void *, const void *))fn; return compat_nvn_tex_init; }
        if (!strcmp(fname, "nvnSyncInitialize")) { real_nvn_sync_init = (u8 (*)(void *, void *))fn; return compat_nvn_sync_init; }
        if (!strcmp(fname, "nvnSyncWait")) { real_nvn_sync_wait = (u32 (*)(const void *, u64))fn; return compat_nvn_sync_wait; }
        if (!strcmp(fname, "nvnCommandBufferInitialize")) { real_nvn_cmd_init = (u8 (*)(void *, void *))fn; return compat_nvn_cmd_init; }
        if (!strcmp(fname, "nvnBufferInitialize")) { real_nvn_buf_init = (u8 (*)(void *, const void *))fn; return compat_nvn_buf_init; }
        if (!strcmp(fname, "nvnProgramInitialize")) { real_nvn_prog_init = (u8 (*)(void *, void *))fn; return compat_nvn_prog_init; }
        if (!strcmp(fname, "nvnProgramSetShaders")) { real_nvn_prog_shaders = (u8 (*)(void *, int, const void *))fn; return compat_nvn_prog_shaders; }
        if (!strcmp(fname, "nvnProgramSetShadersExt")) { real_nvn_prog_shaders_ext = (u8 (*)(void *, int, const void *))fn; return compat_nvn_prog_shaders_ext; }
        if (!strcmp(fname, "nvnQueueSubmitCommands")) { real_nvn_q_submit = (void (*)(void *, int, const u64 *))fn; return compat_nvn_q_submit; }
        if (!strcmp(fname, "nvnQueueFlush")) { real_nvn_q_flush = (void (*)(void *))fn; return compat_nvn_q_flush; }
        if (!strcmp(fname, "nvnQueueFinish")) { real_nvn_q_finish = (void (*)(void *))fn; return compat_nvn_q_finish; }
        if (!strcmp(fname, "nvnQueueFenceSync")) { real_nvn_q_fence = (void (*)(void *, void *, int, int))fn; return compat_nvn_q_fence; }
        if (!strcmp(fname, "nvnQueueWaitSync")) { real_nvn_q_waitsync = (u8 (*)(void *, const void *))fn; return compat_nvn_q_waitsync; }
        if (!strcmp(fname, "nvnWindowAcquireTexture")) { real_nvn_win_acquire = (u32 (*)(void *, void *, int *))fn; return compat_nvn_win_acquire; }
        if (!strcmp(fname, "nvnQueuePresentTexture")) { real_nvn_queue_present = (void (*)(void *, void *, int))fn; return compat_nvn_queue_present; }
        if (!strcmp(fname, "nvnDeviceGetProcAddress")) { real_nvn_get_proc = (void *(*)(void *, const char *))fn; return compat_nvn_get_proc; }
        (void)compat_nvn_wrap_generic;
    }
    return fn;
}

static void *(*real_nvn_bootstrap)(const char *);
static void *compat_nvn_bootstrap(const char *fname) {
    void *raw = real_nvn_bootstrap(fname);
    void *fn = (void *)((u64)raw & ((1ull << 39) - 1));
    const char *m = "?";
    u64 o = (u64)fn;
    if (fn) nx2_where((u64)fn, &m, &o);
    nx2_log("[nvn] nvnBootstrapLoader(\"%s\") -> %p (%s+%x%s)\n",
            fname ? fname : "(null)", (u64)fn, m, o, (u64)raw != (u64)fn ? ", PAC stripped" : "");
    if (fname && fn) {
        if (!strcmp(fname, "nvnDeviceGetProcAddress")) { real_nvn_get_proc = (void *(*)(void *, const char *))fn; return compat_nvn_get_proc; }
        if (!strcmp(fname, "nvnDeviceInitialize")) { real_nvn_dev_init = (u8 (*)(void *, const void *))fn; return compat_nvn_dev_init; }
    }
    return fn;
}

static u64 compat_gsv_cb_slot;
static void (*real_nv_init_gfx)(void *, u64);
static void compat_nv_init_gfx(void *addr, u64 size) {
    const char *m = "?";
    u64 o = 0;
    nx2_where((u64)real_nv_init_gfx, &m, &o);
    MemoryInfo mi1 = {0}, mi2 = {0};
    u32 pi1 = 0, pi2 = 0;
    svcQueryMemory(&mi1, &pi1, (u64)addr);
    svcQueryMemory(&mi2, &pi2, size ? (u64)addr + size - 1 : (u64)addr);
    nx2_log("[gfx] nv::InitializeGraphics(addr=%p, size=%x (%u MB)) via %s+%x perm=%x/%x..%x/%x\n",
            (u64)addr, size, size >> 20, m, o, (u64)mi1.type, (u64)mi1.perm, (u64)mi2.type, (u64)mi2.perm);
    if (!strcmp(m, "nnCompat") && o == 0x26fb40) {
        u8 *base = ((u8 *)((u64)real_nv_init_gfx & ((1ull << 39) - 1))) - o;
        u64 got_cb = *(const u64 *)(base + 0x4037758);
        MemoryInfo m_got = {0}, m_cb = {0};
        u32 p_tmp = 0;
        svcQueryMemory(&m_got, &p_tmp, (u64)(base + 0x4037758));
        if (got_cb) svcQueryMemory(&m_cb, &p_tmp, got_cb);
        if ((!got_cb || !(m_cb.perm & Perm_W)) && (m_got.perm & Perm_W))
            *(u64 *)(base + 0x4037758) = (u64)&compat_gsv_cb_slot;
        nx2_log("[gfx]   alloc_5c9e710=%p before real nv::InitializeGraphics\n",
                *(const u64 *)(base + 0x5c9e710));
        real_nv_init_gfx(addr, size);
        nx2_log("[gfx] nv::InitializeGraphics returned! slot_5ca2750=%p, slot_5ca2758=%p, guard=%x\n",
                *(const u64 *)(base + 0x5ca2750), *(const u64 *)(base + 0x5ca2758),
                (u64)*(const u32 *)(base + 0x5ca2748));
        return;
    }
    real_nv_init_gfx(addr, size);
    nx2_log("[gfx] nv::InitializeGraphics returned!\n");
}

static u32 (*real_compat_get_entry_type)(void *, const char *);
static u32 compat_get_entry_type(void *out_type, const char *path) {
    static u32 logged;
    const u32 n = __atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED);
    const u32 rc = real_compat_get_entry_type(out_type, path);
    if (n <= 32 || rc)
        nx2_log("[fs] GetEntryType #%u (path=\"%s\") -> rc=%x, type=%u\n",
                (u64)n, path ? path : "(null)", (u64)rc, out_type ? (u64)*(const u32 *)out_type : 0xffull);
    return rc;
}

static u32 (*real_compat_open_file)(void *, const char *, int);
static u32 compat_open_file(void *out_handle, const char *path, int mode) {
    static u32 logged, err_logged;
    const u32 n = __atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED);
    if (n <= 48) {
        const char *m = "?";
        u64 o = 0;
        nx2_where((u64)real_compat_open_file, &m, &o);
        nx2_log("[fs] OpenFile #%u (out=%p, path=\"%s\", mode=%d) via %s+%x\n",
                (u64)n, (u64)out_handle, path ? path : "(null)", (s64)mode, m, o);
    }
    const u32 rc = real_compat_open_file(out_handle, path, mode);
    if (n <= 48) nx2_log("[fs] OpenFile #%u -> rc=%x\n", (u64)n, (u64)rc);
    else if (rc && __atomic_add_fetch(&err_logged, 1, __ATOMIC_RELAXED) <= 32)
        nx2_log("[fs] OpenFile #%u (path=\"%s\", mode=%d) -> rc=%x\n",
                (u64)n, path ? path : "(null)", (s64)mode, (u64)rc);
    return rc;
}

void nx2_compat_ensure_main_tls(void) {
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (!tp) {
        tp = compat_setup_tls_buf(compat_main_tls, sizeof compat_main_tls);
        compat_boot_tp = tp;
        __asm__ volatile("msr tpidr_el0, %0" :: "r"(tp) : "memory");
    }
    compat_tls_ready = 1;
}

static int compat_nnmusl_init_dso(u64 x0, u64 x1, u64 x2, u64 x3, u64 x4, u64 x5, u64 x6, u64 x7) {
    (void)x0, (void)x1, (void)x4, (void)x5;
    u64 tp = 0;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    if (x2 && x3 >= x2 && x7 >= x3 && (x7 - x2) <= 1536) {
        compat_tls_tdata = (const u8 *)x2;
        compat_tls_tdata_sz = x3 - x2;
        compat_tls_total_sz = x7 - x2;
    }
    compat_tls_ready = 1;
    if (tp && tp != compat_boot_tp) compat_main_own_tp = tp;
    if (!tp) {
        tp = compat_setup_tls_buf(compat_main_tls, sizeof compat_main_tls);
        __asm__ volatile("msr tpidr_el0, %0" :: "r"(tp) : "memory");
    } else if (compat_tls_tdata && compat_tls_tdata_sz <= 1400) {
        for (u64 i = 0; i < compat_tls_tdata_sz; i++) ((u8 *)tp)[16 + i] = compat_tls_tdata[i];
    }
    nx2_log("[init] main __nnmusl_init_dso: tdata=%p..%p (%x B) tbss=%p..%p (%x B) tp=%p (own=%p)\n",
            x2, x3, compat_tls_tdata_sz, x6, x7, x7 >= x6 ? x7 - x6 : 0, tp, compat_main_own_tp);
    void (**arr)(void) = NULL;
    u64 count = 0;
    nx2_compat_main_inits(&arr, &count);
    for (u64 i = 0; arr && i < count; i++) {
        if ((i & 1023) == 0) {
            const char *m = "?";
            u64 off = (u64)arr[i];
            nx2_where((u64)arr[i], &m, &off);
            nx2_log("[init] main ctor %u/%u (%s+%x)\n", i, count, m, off);
        }
        if (arr[i] && (u64)arr[i] != ~0ull) arr[i]();
    }
    nx2_log("[init] main all %u ctors finished\n", count);
    return 1;
}

static void compat_query_mem_info(u64 *q) {
    real_query_mem_info(q);
    static u32 logged;
    if (q && __atomic_add_fetch(&logged, 1, __ATOMIC_RELAXED) <= 16)
        nx2_log("[os] QueryMemoryInfo: avail=%x used=%x heap_tot=%x heap_alloc=%x prog=%x stack=%x\n",
                q[0], q[1], q[2], q[3], q[4], q[5]);
}

static u32 compat_set_mem_heap_size(u64 size) {
    const u32 rc = real_set_mem_heap_size(size);
    nx2_log("[os] SetMemoryHeapSize(%x = %u MB) -> rc=%x\n", size, size >> 20, (u64)rc);
    if (rc) {
        u64 hb = 0, hs = 0;
        nx2_live_heap_state(&hb, &hs);
        if (hb && size <= hs) {
            nx2_log("[os]   kernel heap already holds %u MB at %p: reporting ok\n", hs >> 20, hb);
            return 0;
        }
    }
    return rc;
}

static u32 compat_alloc_mem_block(u64 *out_addr, u64 size) {
    const u32 rc = real_alloc_mem_block(out_addr, size);
    nx2_log("[os] AllocateMemoryBlock(size=%x = %u MB) -> rc=%x, addr=%p\n",
            size, size >> 20, (u64)rc, out_addr ? *out_addr : 0);
    if (rc && out_addr) {
        u64 hb = 0, hs = 0;
        nx2_live_heap_state(&hb, &hs);
        const u64 aligned = (size + 0x1FFFFFull) & ~0x1FFFFFull;
        if (hb && compat_fallback_used + aligned <= hs) {
            const u64 carved = hb + compat_fallback_used;
            compat_fallback_used += aligned;
            *out_addr = carved;
            nx2_log("[os]   fallback carved %u MB from live kernel heap at %p\n", aligned >> 20, carved);
            return 0;
        }
    }
    return rc;
}
#endif
static void initialize_mutex_watched(void *mutex, int recursive, int level) {
    real_initialize_mutex(mutex, recursive, level);
    if (!nx2_debug) return;
    const u64 *frame = __builtin_frame_address(0);
    const char *m = "?";
    u64 o = frame[1];
    nx2_where(frame[1], &m, &o);
    if (strcmp(m, "main") || o - 4 != 0x6089d4) return;
    static u32 said;  // (the first few hundred: the game makes one for each picture later on, and the log held it back)
    if (__atomic_add_fetch(&said, 1, __ATOMIC_RELAXED) > 300) return;
    const u64 *heap = (const u64 *)((u8 *)mutex - 0xb0);
    const char *name = (const char *)heap[5];
    nx2_log("[os] a heap named %s: at %p, %x bytes from %p, in the heap at %p\n", name ? name : "(none)", (u64)heap, heap[7], heap[6], heap[8]);
    for (int i = 0; i < 10 && frame && !((u64)frame & 7); i++) {
        m = "?", o = frame[1];
        nx2_where(frame[1], &m, &o);
        nx2_log("[os]   called from %s+%x\n", m, o - 4);
        const u64 *up = (const u64 *)frame[0];
        if (up <= frame || (u64)up - (u64)frame > 0x10000) break;
        frame = up;
    }
}

// A video decoder that decodes nothing. The SDK's player decodes with the console's own video decoder, through a driver a homebrew
// program on a Switch 2 isn't given; told that the start had failed, a game went on asking for room to put the video's
// data in, and the menu that shows the video ("one player") waited on its first picture for ever (2026-11-24). So the decoder's
// part is played here: the game is given room for its data, which is dropped, and for each piece it sends it is given a dark
// picture with that piece's time, by the same events the real one would tell it with. The game's own decoder object is left
// as its constructor made it; none of its other functions run.
static struct {
    void **events;  // (the game's: room for input, output ready, a change of format, an error; the order found by trying)
    int w, h, count, said;
    s64 time[16];
    u32 flags[16];
    u8 out[4];  // the pictures the game holds, by their numbers: four at most, as a real decoder has only so many buffers
} mv;
static u8 mv_in[2u << 20], mv_out[3u << 20];
static void mv_signal(int which) {
    static void (*signal)(void *);
    if (!signal) signal = (void (*)(void *))nx2_symbol("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
    if (signal && mv.events && mv.events[which]) signal(mv.events[which]);
}
static u32 mv_size(void) { return (u32)(mv.w > 0 && mv.h > 0 ? mv.w * mv.h * 3 / 2 : 0); }
static void mv_say(const char *what, s64 a, s64 b) {
    if (mv.said < 400) mv.said++, nx2_log("[movie] %s (%d, %d)\n", what, a, b);
}
static void mv_buffer(void *buffer, void *memory, u32 room, u32 used) {
    static void (*set)(void *, void *, u64);
    static void (*range)(void *, int, int);
    if (!set) set = (void (*)(void *, void *, u64))nx2_symbol("_ZN5movie6Buffer18SetDataAndCapacityEPvm");
    if (!range) range = (void (*)(void *, int, int))nx2_symbol("_ZN5movie6Buffer8SetRangeEii");
    if (set) set(buffer, memory, room);
    if (range) range(buffer, 0, (int)used);
}
static void mv_format(void *data) {
    static void (*set)(void *, const char *, int);
    static void (*rect)(void *, const char *, int, int, int, int);
    if (!set) set = (void (*)(void *, const char *, int))nx2_symbol("_ZN5movie9MediaData8SetInt32EPKci");
    if (!rect) rect = (void (*)(void *, const char *, int, int, int, int))nx2_symbol("_ZN5movie9MediaData7SetRectEPKciiii");
    if (!data || !set) return;
    set(data, "width", mv.w), set(data, "height", mv.h), set(data, "stride", mv.w), set(data, "slice-height", mv.h), set(data, "color-format", 21);
    if (rect) rect(data, "crop", 0, 0, mv.w - 1, mv.h - 1);
}
static u32 mv_configure(void *decoder, void *format) {
    (void)decoder;
    static int (*find)(const void *, const char *, int *);
    if (!find) find = (int (*)(const void *, const char *, int *))nx2_symbol("_ZNK5movie9MediaData9FindInt32EPKcPi");
    mv.w = mv.h = 0, mv.count = 0;
    if (find && format) find(format, "width", &mv.w), find(format, "height", &mv.h);
    if (mv.w <= 0 || mv.h <= 0 || mv_size() > sizeof mv_out) mv.w = 1280, mv.h = 720;
    memset(mv_out, 16, (size_t)mv.w * (size_t)mv.h);  // (a dark picture: luma, then the two colors' middle)
    memset(mv_out + (size_t)mv.w * (size_t)mv.h, 128, (size_t)mv.w * (size_t)mv.h / 2);
    nx2_log("[movie] the game sets a video decoder up: %d x %d. There is none for this port on a Switch 2: the game is given dark pictures, at the video's own times\n", (s64)mv.w, (s64)mv.h);
    return 0;
}
static u32 mv_events(void *decoder, void **events) {
    (void)decoder;
    mv.events = events;
    return 0;
}
static u32 mv_out_size(void *decoder, int *size, int *align) {
    (void)decoder;
    if (size) *size = (int)mv_size();
    if (align) *align = 16;
    return 0;
}
static u32 mv_start(void *decoder) {
    (void)decoder;
    mv.count = 0;
    mv_say("started", 0, 0);
    {
        extern void nx2_trail(int lines);
        nx2_trail(6000);
    }
    mv_signal(2), mv_signal(0);
    return 0;
}
static u32 mv_stop(void *decoder) {
    (void)decoder;
    mv.count = 0;
    memset(mv.out, 0, sizeof mv.out);
    mv_say("stopped, flushed or reset", 0, 0);
    return 0;
}
static u32 mv_in_index(void *decoder, int *index, int *remaining) {
    (void)decoder;
    if (mv.count >= 3) {  // (pictures wait that the game hasn't taken: no room for more data until it does)
        if (index) *index = -1;
        if (remaining) *remaining = 0;
        mv_say("room for input asked: none for now", 0, 0);
        return 1;
    }
    if (index) *index = 0;
    if (remaining) *remaining = 0;
    mv_say("room for input asked", 0, 0);
    return 0;
}
static u32 mv_in_buffer(void *decoder, int index, void *buffer) {
    (void)decoder, (void)index;
    mv_buffer(buffer, mv_in, sizeof mv_in, 0);
    return 0;
}
static u32 mv_send(void *decoder, int index, int offset, int size, s64 time, u32 flags) {
    (void)decoder, (void)index, (void)offset;
    mv_say("input sent: its size, its flags", size, flags);
    {
        // (No faster than the video itself, a fifth of a second ahead at most: the real decoder takes its time, and the game
        // counts on it. Given every picture at once, as fast as it could send the data, a game ended.)
        static s64 first_time, last_time;
        static u64 first_tick;
        const u64 now = armGetSystemTick();
        if (!first_tick || time < last_time || time > last_time + 2000000) first_tick = now, first_time = time;
        last_time = time;
        for (int tries = 0; tries < 400; tries++) {
            const s64 played = (s64)(armTicksToNs(armGetSystemTick() - first_tick) / 1000);
            if (time - first_time <= played + 200000) break;
            svcSleepThread(5000000);
        }
    }
    if (mv.count < 16) mv.time[mv.count] = time, mv.flags[mv.count] = flags, mv.count++;
    mv_signal(1);
    if (mv.count < 3) mv_signal(0);
    return 0;
}
static u32 mv_out_index(void *decoder, int *index, s64 *time, u32 *flags, int *remaining) {
    (void)decoder;
    if (!mv.count) {
        if (index) *index = -1;
        if (remaining) *remaining = 0;
        mv_say("a picture asked for, none ready", 0, 0);
        return 1;
    }
    int number = -1;
    for (int k = 0; k < 4 && number < 0; k++)
        if (!mv.out[k]) number = k;
    if (number < 0) {  // (the game holds every picture there is: it lets one go first)
        if (index) *index = -1;
        if (remaining) *remaining = mv.count;
        mv_say("a picture asked for: the game holds all four", 0, 0);
        return 1;
    }
    mv.out[number] = 1;
    if (index) *index = number;
    if (time) *time = mv.time[0];
    if (flags) *flags = mv.flags[0];
    mv.count--;
    memmove(mv.time, mv.time + 1, sizeof mv.time[0] * (size_t)mv.count), memmove(mv.flags, mv.flags + 1, sizeof mv.flags[0] * (size_t)mv.count);
    if (remaining) *remaining = mv.count;
    mv_say("a picture given: its number, how many more wait", number, mv.count);
    mv_signal(0);
    return 0;
}
static u32 mv_out_buffer(void *decoder, int index, void *buffer) {
    (void)decoder, (void)index;
    // (the picture is copied into the memory the game's buffer already has: the game gives it its own, and reads the picture there)
    static void *(*base)(const void *);
    static u64 (*capacity)(const void *);
    static void (*range)(void *, int, int);
    if (!base) base = (void *(*)(const void *))nx2_symbol("_ZNK5movie6Buffer4BaseEv");
    if (!capacity) capacity = (u64 (*)(const void *))nx2_symbol("_ZNK5movie6Buffer8CapacityEv");
    if (!range) range = (void (*)(void *, int, int))nx2_symbol("_ZN5movie6Buffer8SetRangeEii");
    void *to = base && buffer ? base(buffer) : NULL;
    const u64 room = capacity && buffer ? capacity(buffer) : 0;
    const u64 size = mv_size() < room ? mv_size() : room;
    mv_say("a picture copied to the game's buffer: its room, what is copied", (s64)room, (s64)size);
    if (to && size) memcpy(to, mv_out, size);
    if (range && to) range(buffer, 0, (int)size);
    return 0;
}
static u32 mv_out_buffer_format(void *decoder, int index, void *buffer, void *format) {
    mv_format(format);
    return mv_out_buffer(decoder, index, buffer);
}
static u32 mv_out_copy(void *decoder, int index, void *to, int *size) {
    (void)decoder, (void)index;
    mv_say("a picture copied out", size ? *size : -1, 0);
    if (to) memcpy(to, mv_out, mv_size());
    if (size) *size = (int)mv_size();
    return 0;
}
static u32 mv_release(void *decoder, int index) {
    (void)decoder;
    if (index >= 0 && index < 4) mv.out[index] = 0;
    mv_say("a picture let go: its number", index, 0);
    if (mv.count) mv_signal(1);
    return 0;
}
static u32 mv_get_format(void *decoder, void *format) {
    (void)decoder;
    mv_say("the pictures' format asked", 0, 0);
    mv_format(format);
    return 0;
}
static u32 mv_get_buffer_format(void *decoder, int index, void *format) {
    (void)decoder, (void)index;
    mv_format(format);
    return 0;
}
static u32 mv_no_error(void *decoder) {
    (void)decoder;
    return 0;
}

void *nx2_override(const char *name) {
    static const struct {
        const char *name;
        void *with;
    } movie[] = {{"9ConfigureEPNS_9MediaDataE", mv_configure}, {"20RegisterClientEventsEPNS_13DecoderEventsE", mv_events},
                 {"19GetOutputBufferSizeEPiS1_", mv_out_size}, {"5StartEv", mv_start}, {"4StopEv", mv_stop}, {"5FlushEv", mv_stop}, {"5ResetEv", mv_stop},
                 {"23AcquireInputBufferIndexEPiS1_", mv_in_index}, {"14GetInputBufferEiPNS_6BufferE", mv_in_buffer},
                 {"24SendInputBufferForDecodeEiiilj", mv_send}, {"24AcquireOutputBufferIndexEPiPlPjS1_", mv_out_index},
                 {"15GetOutputBufferEiPNS_6BufferE", mv_out_buffer}, {"15GetOutputBufferEiPNS_6BufferEPNS_9MediaDataE", mv_out_buffer_format},
                 {"15GetOutputBufferEiPvPi", mv_out_copy}, {"24ReleaseOutputBufferIndexEi", mv_release}, {"15GetOutputFormatEPNS_9MediaDataE", mv_get_format},
                 {"21GetOutputBufferFormatEiPNS_9MediaDataE", mv_get_buffer_format}, {"12GetLastErrorEv", mv_no_error}};
    if (!strncmp(name, "_ZN5movie11DecoderImpl", 22))
        for (u32 k = 0; k < sizeof movie / sizeof *movie; k++)
            if (!strcmp(name + 22, movie[k].name)) return movie[k].with;
    // The process's name, which a Switch 2 game's SDK puts on its log's lines: it is read from the header of the module nnMain is
    // in, found by walking the memory map from nnMain's address back to where its memory begins. Here that is the port's own start,
    // not the game's module, and a game ended in that search at its first printed line (log, 2026-11-24). The name is
    // the port's to give.
    if (!strcmp(name, "_ZN2nn4diag6detail21GetProcessNamePointerEPPKcPm")) return process_name;
#ifdef NX2_GAME_MB
    // (A try: the thread that starts the amiibo library never comes back from it. A game is closed by the system a
    // moment after that thread's start, every run; 2026-11-24.)
    {  // (tries, chosen by <folder>/nfptry: letters for what is left out)
        static int tries = -1;
        if (tries < 0) {
            tries = 0;
            FILE *f = fopen(NX2_F("nfptry"), "rb");
            if (f) {
                char t[16] = {0};
                fread(t, 1, sizeof t - 1, f);
                fclose(f);
                for (const char *c = t; *c; c++) tries |= *c == 'n' ? 1 : *c == 'b' ? 2 : *c == 'h' ? 4 : *c == 'q' ? 8 : *c == 'a' ? 16 : 0;
            }
        }
        if (!strcmp(name, "_ZNK2nn4util16BinaryFileHeader13GetFirstBlockEv")) {
            real_first_block = (const u8 *(*)(const u8 *))nx2_symbol(name);
            if (real_first_block) return first_block_watched;
        }
        if ((tries & 1) && !strcmp(name, "_ZN2nn3nfp10InitializeEv")) return asleep_for_good;
        if ((tries & 2) && !strcmp(name, "_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE")) return nothing;
        if ((tries & 4) && (!strcmp(name, "_ZN2nn2vi35SetLayerNextHdrContentGamutMetadataEPNS0_5LayerENS0_15HdrContentGamutE") ||
                            !strcmp(name, "_ZN2nn2vi39SetLayerNextHdrToSdrToneMappingMetadataEPNS0_5LayerENS0_14HdrToneMappingE")))
            return nothing_ok;
        if ((tries & 16) && !strcmp(name, "_ZN2nn5audio18StartAudioRendererENS0_19AudioRendererHandleE")) return nothing_ok;
        if ((tries & 8) && !strcmp(name, "_ZN2nn2vi21QueryDisplayHdrStatusEPbPNS0_15HdrOutputFormatEPtPKNS0_7DisplayE")) return hdr_none;
    }
#endif
    if (!strcmp(name, "_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi")) {
        real_initialize_mutex = (void (*)(void *, int, int))nx2_symbol(name);
        if (real_initialize_mutex) return initialize_mutex_watched;
    }
    if (!strcmp(name, "_ZN2nn4util9VSNPrintfEPcmPKcSt9__va_list")) {
        static int said = -1;
        if (said < 0) {
            FILE *f = fopen(NX2_F("said"), "rb");
            said = f != NULL;
            if (f) {
                size_t got = fread(said_filter, 1, sizeof said_filter - 1, f);
                while (got && (said_filter[got - 1] == 10 || said_filter[got - 1] == 13 || said_filter[got - 1] == ' ')) got--;
                said_filter[got] = 0;
                if (got <= 1) said_filter[0] = 0;  // (a file made with one character in it: no filter)
                fclose(f);
            }
        }
        real_vsnprintf = (int (*)(char *, u64, const char *, void *))nx2_symbol(name);
        if (said && real_vsnprintf) return vsnprintf_watched;
    }
    if (!strcmp(name, "_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi")
#ifdef NX2_LOADER
        && !nx2_compat_active()
#endif
    ) {
        real_create_thread = (u32 (*)(void *, void *, void *, void *, u64, int))nx2_symbol(name);
        if (real_create_thread) return create_thread_watched;
    }
    // A Switch 2 game (<folder>/native is there): its SDK's own graphics are left to it, the display and NVN's driver, which
    // is made for this console's graphics processor. Nothing of those is replaced, and the host's own are never started.
    static int native = -1;
    if (native < 0) {
        FILE *f = fopen(NX2_F("native"), "rb");
        native = f != NULL;
        if (f) fclose(f);
#ifdef NX2_GAME_MB
        native = 1;  // (built as a Switch 2 game, tools/build.py: the file is for a try with any other)
#endif
        if (native) nx2_log("[gl] a Switch 2 game, or <folder>/native is there: the game's own graphics are left to its SDK\n");
    }
    if (native) {
        extern void *nx2_nvn_watch(const char *name);  // (nvnwatch.c: the driver's own functions, counted as the game calls them)
#ifdef NX2_LOADER
        void *watch = nx2_compat_active() ? NULL : nx2_nvn_watch(name);
#else
        void *watch = nx2_nvn_watch(name);
#endif
        if (watch) return watch;
#ifdef NX2_GAME_MB
        if (!strcmp(name, "_ZN2nn2fs18CreateCacheStorageEill") && nx2_has_sd_save_fs())
            return nx2_create_cache_storage;
        if (!strncmp(name, "_ZN2nn2ec40ShowShopApplicationInformationForUpgrade", 51))
            return nothing_ok;
        {
            extern unsigned __int128 __udivti3(unsigned __int128, unsigned __int128);
            extern unsigned __int128 __fixunsdfti(double);
            extern void nx2_compat_atomic_load(size_t, const void *, void *, int);
            extern void nx2_compat_atomic_store(size_t, void *, const void *, int);
            if (!strcmp(name, "__udivti3")) return __udivti3;
            if (!strcmp(name, "__fixunsdfti")) return __fixunsdfti;
            if (!strcmp(name, "__atomic_load")) return nx2_compat_atomic_load;
            if (!strcmp(name, "__atomic_store")) return nx2_compat_atomic_store;
        }
#ifdef NX2_LOADER
        if (nx2_compat_active()) {
            if (!strcmp(name, "__cxa_thread_atexit") || !strcmp(name, "__cxa_thread_atexit_impl"))
                return compat_cxa_thread_atexit;
            if (!strcmp(name, "_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi")) {
                real_compat_create_thread6 = (u32 (*)(void *, void *, void *, void *, u64, int))nx2_symbol(name);
                if (real_compat_create_thread6) return compat_create_thread6;
            }
            if (!strcmp(name, "_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mii")) {
                real_compat_create_thread7 = (u32 (*)(void *, void *, void *, void *, u64, int, int))nx2_symbol(name);
                if (real_compat_create_thread7) return compat_create_thread7;
            }
            if (!strcmp(name, "_ZN2nn2os15QueryMemoryInfoEPNS0_10MemoryInfoE")) {
                real_query_mem_info = (void (*)(u64 *))nx2_symbol(name);
                if (real_query_mem_info) return compat_query_mem_info;
            }
            if (!strcmp(name, "_ZN2nn2os17SetMemoryHeapSizeEm")) {
                real_set_mem_heap_size = (u32 (*)(u64))nx2_symbol(name);
                if (real_set_mem_heap_size) return compat_set_mem_heap_size;
            }
            if (!strcmp(name, "_ZN2nn2os19AllocateMemoryBlockEPmm")) {
                real_alloc_mem_block = (u32 (*)(u64 *, u64))nx2_symbol(name);
                if (real_alloc_mem_block) return compat_alloc_mem_block;
            }
            if (!strcmp(name, "__nnmusl_init_dso")) return compat_nnmusl_init_dso;
            if (!strcmp(name, "_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc")) {
                real_compat_get_entry_type = (u32 (*)(void *, const char *))nx2_compat_std_alloc_symbol(name);
                if (real_compat_get_entry_type) return compat_get_entry_type;
            }
            if (!strcmp(name, "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci")) {
                real_compat_open_file = (u32 (*)(void *, const char *, int))nx2_compat_std_alloc_symbol(name);
                if (real_compat_open_file) return compat_open_file;
            }
            if (!strcmp(name, "_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_")) {
                real_nv_set_alloc = (void (*)(void *, void *, void *, void *))nx2_symbol(name);
                if (real_nv_set_alloc) return compat_nv_set_alloc;
            }
            if (!strcmp(name, "_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_")) {
                real_nv_set_devtools_alloc = (void (*)(void *, void *, void *, void *))nx2_symbol(name);
                if (real_nv_set_devtools_alloc) return compat_nv_set_devtools_alloc;
            }
            if (!strcmp(name, "_ZN2nv18InitializeGraphicsEPvm")) {
                real_nv_init_gfx = (void (*)(void *, u64))nx2_symbol(name);
                if (real_nv_init_gfx) return compat_nv_init_gfx;
            }
            if (!strcmp(name, "nvnBootstrapLoader")) {
                real_nvn_bootstrap = (void *(*)(const char *))nx2_symbol(name);
                if (real_nvn_bootstrap) return compat_nvn_bootstrap;
            }
            if (!strcmp(name, "_ZN2nn2vi10InitializeEv")) {
                real_vi_init = (void (*)(void))compat_vi_sym(name);
                if (real_vi_init) return compat_vi_init;
            }
            if (!strcmp(name, "_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE")) {
                real_vi_open_disp = (u32 (*)(void **))compat_vi_sym(name);
                if (real_vi_open_disp) return compat_vi_open_disp;
            }
            if (!strcmp(name, "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE")) {
                real_vi_create_layer2 = (u32 (*)(void **, void *))compat_vi_sym(name);
                if (real_vi_create_layer2) return compat_vi_create_layer2;
            }
            if (!strcmp(name, "_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEii")) {
                real_vi_create_layer4 = (u32 (*)(void **, void *, int, int))compat_vi_sym(name);
                if (real_vi_create_layer4) return compat_vi_create_layer4;
            }
            if (!strcmp(name, "_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE")) {
                real_vi_get_window = (u32 (*)(void **, void *))compat_vi_sym(name);
                if (real_vi_get_window) return compat_vi_get_window;
            }
            {
                void *sa = compat_std_alloc_override(name);
                if (sa) return sa;
            }
        }
#endif

        // A Switch 2 game's AudioOut is its SDK's own, as its audio renderer is: this console's SDK reaches both through aud:u
        // (its ListAudioOuts and its audio renderer manager open the same session of it), which the game the port is started
        // over may open. The silent output of audio2.c is for a Switch game, whose SDK asks for audout:u and is refused; it was
        // given here as well, and a Switch 2 game that plays through AudioOut ran with no sound (reports, 2026-11-26).
        // (<folder>/silentaudio: the silent output all the same, for a game that doesn't get past opening its sound.)
        static int silent = -1;
        if (silent < 0) {
            FILE *f = fopen(NX2_F("silentaudio"), "rb");
            silent = f != NULL;
            if (f) fclose(f);
            if (silent) nx2_log("[audio] <folder>/silentaudio is there: the game's AudioOut is given a silent output\n");
        }
        if (!silent) {
            extern int nx2_audio_out_name(const char *name);  // (audio2.c)
            static int said;
            if (!said && nx2_audio_out_name(name))
                said = 1, nx2_log("[audio] the game asks for the SDK's AudioOut: left to its SDK, as its audio renderer is\n");
            return NULL;
        }
#endif
        return nx2_audio_override(name);
    }
    static const struct {
        const char *name;
        void *fn;
        int host;
    } table[] = {
        {"eglGetDisplay", h_get_display, 1},
        {"eglInitialize", h_initialize, 1},
        {"eglChooseConfig", h_choose_config, 1},
        {"eglCreateContext", h_create_context, 1},
        {"eglCreateWindowSurface", h_create_surface, 1},
        {"eglMakeCurrent", h_make_current, 1},
        {"eglSwapBuffers", g_swap, 0},
        {"_ZN2nn2oe27GetDefaultDisplayResolutionEPiS1_", display_resolution, 0},
        {"_ZN2nn2oe16GetOperationModeEv", operation_mode, 0},
        {"_ZN2nn2oe18GetPerformanceModeEv", performance_mode, 0},
        {"eglDestroySurface", h_destroy_surface, 1},
        {"eglGetProcAddress", h_get_proc, 1},
        {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nothing, 0},
        {"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nothing, 0},
        {"_ZN2nv18InitializeGraphicsEPvm", nothing, 0},
        {"_ZN2nv22DumpGraphicsMemoryInfoEv", nothing, 0},
        {"_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE", nv_memory_info, 0},
        {"_ZN2nn2vi10InitializeEv", nothing, 0},
        {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", vi_out, 0},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", vi_out, 0},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayEii", vi_out, 0},
        {"_ZN2nn2vi12DestroyLayerEPNS0_5LayerE", nothing, 0},
        {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", vi_window, 0},
        // (the layer handed out above is nothing of the SDK's: what it would do to one is left undone. A game was ended in
        // SetLayerScalingMode, given it; log, 2026-11-23)
        {"_ZN2nn2vi19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE", nothing, 0},
        {"_ZN2nn2vi12SetLayerCropEPNS0_5LayerEiiii", nothing, 0},
        {"_ZN2nn2vi12SetLayerSizeEPNS0_5LayerEii", nothing, 0},
        {"_ZN2nn2vi13SetLayerAlphaEPNS0_5LayerEf", nothing, 0},
        {"_ZN2nn2vi12CloseDisplayEPNS0_7DisplayE", nothing, 0},
        {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vi_vsync, 0},
    };
    if (!host_swap) host_swap = (EGLBoolean (*)(EGLDisplay, EGLSurface))through_host(h_swap);
    // nn::hid::GetNpadState, for each kind of state the game reads: the SDK's, with a look at the buttons
    static const struct {
        const char *name;
        void *fn;
        void (**real)(u64 *, const u32 *);
    } pads[] = {
        {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", pad0, &real_pad0},
        {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", pad1, &real_pad1},
        {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyLeftStateERKj", pad2, &real_pad2},
        {"_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", pad3, &real_pad3},
        {"_ZN2nn3hid12GetNpadStateEPNS0_17NpadJoyRightStateERKj", pad4, &real_pad4},
    };
    for (u32 k = 0; k < sizeof pads / sizeof *pads; k++)
        if (!strcmp(pads[k].name, name)) {
            *pads[k].real = (void (*)(u64 *, const u32 *))nx2_symbol(name);
            return *pads[k].real ? pads[k].fn : NULL;
        }
    for (u32 k = 0; k < sizeof table / sizeof *table; k++)
        if (!strcmp(table[k].name, name)) return table[k].host ? through_host(table[k].fn) : table[k].fn;
    if (font_size) {
        if (!strcmp(name, "_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE")) return font_state;
        if (!strcmp(name, "_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE")) return font_bytes;
        if (!strcmp(name, "_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE")) return font_address;
        if (!strcmp(name, "_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE")) return nothing;
        if (!strcmp(name, "_ZN2nn2pl13GetSharedFontEPiPNS0_14SharedFontDataEiNS_8settings12LanguageCodeE")) return font_list;
    }
    void *nvn = nx2_nvn_override(name);
    return nvn ? nvn : nx2_audio_override(name);
}
#endif
