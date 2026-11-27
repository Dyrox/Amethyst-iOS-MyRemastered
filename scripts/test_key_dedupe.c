// Host-side test for Natives/input/ame_key_dedupe.h.
//
// Build & run:  cc -std=c11 -Wall -Wextra -I Natives/input scripts/test_key_dedupe.c -o /tmp/kd && /tmp/kd
// Baseline without the filter (shows the SDL 3.4.0 double presses): add -DAME_TEST_NO_FILTER
//
// It replays one physical key press the way SDL 3.4.0 on iPadOS turns it into
// SDL events (GCKeyboard handler, the hidden UITextField's diff-based Backspace,
// UIKeyCommand auto-release keys), with SDL_SendKeyboardKeyInternal's merge rule
// copied from src/events/SDL_keyboard.c, and counts the KEY_DOWNs that MC 26.3
// would act on after the event-hook filter.

#include <stdio.h>
#include <stdlib.h>
#include "ame_key_dedupe.h"

#define HW 1u            // KEYBOARD_HARDWARE
#define AR 2u            // KEYBOARD_AUTORELEASE
#define GC_ID 780564192u // GCKeyboard id seen in latestlog 13
#define SC_BACKSPACE 42u
#define SC_ESC 41u
#define SC_RETURN 40u
#define SC_LEFT 80u
#define SC_W 26u
#define MS 1000000ull

typedef struct { bool down, repeat; uint32_t which, sc; uint64_t ts; } Ev;

static struct {
    uint8_t keystate[512], keysource[512];
    bool autorelease_pending;
    Ev q[4096]; int head, tail;
} sdl;

static ame_key_dedupe_state filt;
static int mcDowns[512], mcUps[512], dropped;

static void reset(void) {
    memset(&sdl, 0, sizeof(sdl));
    memset(mcDowns, 0, sizeof(mcDowns));
    memset(mcUps, 0, sizeof(mcUps));
    dropped = 0;
    ame_key_dedupe_reset(&filt);
}

// Copy of SDL_SendKeyboardKeyInternal's state logic (SDL 3.4.0).
static void sdl_send(uint64_t ts, uint8_t source, uint32_t which, uint32_t sc, bool down) {
    bool repeat = false;
    if (down) {
        if (sdl.keystate[sc]) {
            if (!(sdl.keysource[sc] & source)) { sdl.keysource[sc] |= source; return; }
            repeat = true;
        }
        sdl.keysource[sc] |= source;
    } else {
        if (!sdl.keystate[sc]) return;
        sdl.keysource[sc] = 0;
    }
    sdl.keystate[sc] = down;
    if (source == AR) sdl.autorelease_pending = true;
    sdl.q[sdl.tail++] = (Ev){ down, repeat, which, sc, ts };
}

// Launcher SDL_PushEvent: bypasses SDL's key state entirely.
static void launcher_push(uint64_t ts, uint32_t sc, bool down) {
    sdl.q[sdl.tail++] = (Ev){ down, false, AME_LAUNCHER_KEYBOARD_ID, sc, ts };
}

static void sdl_release_autorelease(uint64_t now) {
    if (!sdl.autorelease_pending) return;
    for (uint32_t sc = 0; sc < 512; sc++)
        if (sdl.keysource[sc] == AR) sdl_send(now, AR, 0, sc, false);
    sdl.autorelease_pending = false;
}

// MC frame: SDL_PollEvent pumps (auto-release) then drains through the hook filter.
static void mc_frame(uint64_t now) {
    sdl_release_autorelease(now);
    while (sdl.head < sdl.tail) {
        Ev e = sdl.q[sdl.head++];
#ifndef AME_TEST_NO_FILTER
        ame_key_dedupe_result r = ame_key_dedupe_check(&filt, e.down, e.which, e.sc, e.ts);
        if (r.drop) { dropped++; continue; }
#endif
        if (e.down) mcDowns[e.sc]++; else mcUps[e.sc]++;
    }
}

// ---- producers -------------------------------------------------------------
static void gc(uint64_t t, uint32_t sc, bool down) { sdl_send(t, HW, GC_ID, sc, down); }
static void tf_backspace(uint64_t t) {          // textFieldTextDidChange, one deleted char
    sdl_send(t, HW, 0, SC_BACKSPACE, true);
    sdl_send(t, HW, 0, SC_BACKSPACE, false);
}
static void keycmd(uint64_t t, uint32_t sc) { sdl_send(t, AR, 0, sc, true); }  // SDL_SendKeyboardKeyAutoRelease

// ---- scripted timeline -----------------------------------------------------
typedef struct { uint64_t t; int kind; uint32_t sc; uint64_t tsOverride; } Step;
enum { GC_DOWN, GC_UP, TF_BS, KEYCMD, FRAME, L_DOWN, L_UP };

static void run(const Step *s, int n) {
    for (int i = 0; i < n; i++) {
        uint64_t ts = s[i].tsOverride ? s[i].tsOverride : s[i].t;
        switch (s[i].kind) {
            case GC_DOWN: gc(ts, s[i].sc, true); break;
            case GC_UP:   gc(ts, s[i].sc, false); break;
            case TF_BS:   tf_backspace(ts); break;
            case KEYCMD:  keycmd(ts, s[i].sc); break;
            case FRAME:   mc_frame(s[i].t); break;
            case L_DOWN:  launcher_push(ts, s[i].sc, true); break;
            case L_UP:    launcher_push(ts, s[i].sc, false); break;
        }
    }
    mc_frame(s[n - 1].t + 50 * MS);
}

static int failures = 0;
static void expect(const char *name, uint32_t sc, int downs) {
    bool ok = mcDowns[sc] == downs;
    if (!ok) failures++;
    printf("%-4s %-62s MC downs=%d (want %d) ups=%d dropped=%d\n",
           ok ? "ok" : "FAIL", name, mcDowns[sc], downs, mcUps[sc], dropped);
}

#define RUN(name, sc, want, ...) do { reset(); Step st_[] = { __VA_ARGS__ }; \
    run(st_, (int)(sizeof(st_) / sizeof(st_[0]))); expect(name, sc, want); } while (0)

int main(void) {
    printf("-- Backspace in chat (SDL 3.4.0 double backspace) --\n");
    RUN("GC first, text field 3 ms later", SC_BACKSPACE, 1,
        {0, GC_DOWN, SC_BACKSPACE, 0}, {3 * MS, TF_BS, 0, 0}, {8 * MS, FRAME, 0, 0},
        {90 * MS, GC_UP, SC_BACKSPACE, 0}, {96 * MS, FRAME, 0, 0});
    RUN("GC first, frame between GC and text field", SC_BACKSPACE, 1,
        {0, GC_DOWN, SC_BACKSPACE, 0}, {2 * MS, FRAME, 0, 0}, {6 * MS, TF_BS, 0, 0},
        {10 * MS, FRAME, 0, 0}, {90 * MS, GC_UP, SC_BACKSPACE, 0}, {96 * MS, FRAME, 0, 0});
    RUN("text field first, GC 4 ms later", SC_BACKSPACE, 1,
        {0, TF_BS, 0, 0}, {4 * MS, GC_DOWN, SC_BACKSPACE, 0}, {8 * MS, FRAME, 0, 0},
        {90 * MS, GC_UP, SC_BACKSPACE, 0}, {96 * MS, FRAME, 0, 0});
    RUN("text field first, frame between, then GC", SC_BACKSPACE, 1,
        {0, TF_BS, 0, 0}, {2 * MS, FRAME, 0, 0}, {6 * MS, GC_DOWN, SC_BACKSPACE, 0},
        {10 * MS, FRAME, 0, 0}, {90 * MS, GC_UP, SC_BACKSPACE, 0}, {96 * MS, FRAME, 0, 0});
    RUN("GC first, main thread busy: text field 70 ms late", SC_BACKSPACE, 1,
        {0, GC_DOWN, SC_BACKSPACE, 0}, {8 * MS, FRAME, 0, 0}, {70 * MS, TF_BS, 0, 0},
        {72 * MS, FRAME, 0, 0}, {120 * MS, GC_UP, SC_BACKSPACE, 0}, {128 * MS, FRAME, 0, 0});
    RUN("GC timestamp older than an already queued text-field event", SC_BACKSPACE, 1,
        {5 * MS, TF_BS, 0, 0}, {6 * MS, GC_DOWN, SC_BACKSPACE, 1 * MS}, {8 * MS, FRAME, 0, 0},
        {90 * MS, GC_UP, SC_BACKSPACE, 0}, {96 * MS, FRAME, 0, 0});
    RUN("two quick taps 80 ms apart, GC first both times", SC_BACKSPACE, 2,
        {0, GC_DOWN, SC_BACKSPACE, 0}, {3 * MS, TF_BS, 0, 0}, {8 * MS, FRAME, 0, 0},
        {40 * MS, GC_UP, SC_BACKSPACE, 0}, {48 * MS, FRAME, 0, 0},
        {80 * MS, GC_DOWN, SC_BACKSPACE, 0}, {83 * MS, TF_BS, 0, 0}, {88 * MS, FRAME, 0, 0},
        {120 * MS, GC_UP, SC_BACKSPACE, 0}, {128 * MS, FRAME, 0, 0});
    RUN("two quick taps 80 ms apart, text field first both times", SC_BACKSPACE, 2,
        {0, TF_BS, 0, 0}, {3 * MS, GC_DOWN, SC_BACKSPACE, 0}, {8 * MS, FRAME, 0, 0},
        {40 * MS, GC_UP, SC_BACKSPACE, 0}, {48 * MS, FRAME, 0, 0},
        {80 * MS, TF_BS, 0, 0}, {83 * MS, GC_DOWN, SC_BACKSPACE, 0}, {88 * MS, FRAME, 0, 0},
        {120 * MS, GC_UP, SC_BACKSPACE, 0}, {128 * MS, FRAME, 0, 0});
    RUN("tap 1 GC first, tap 2 (60 ms later) text field first", SC_BACKSPACE, 2,
        {0, GC_DOWN, SC_BACKSPACE, 0}, {3 * MS, TF_BS, 0, 0}, {8 * MS, FRAME, 0, 0},
        {40 * MS, GC_UP, SC_BACKSPACE, 0}, {48 * MS, FRAME, 0, 0},
        {60 * MS, TF_BS, 0, 0}, {62 * MS, GC_DOWN, SC_BACKSPACE, 0}, {64 * MS, FRAME, 0, 0},
        {100 * MS, GC_UP, SC_BACKSPACE, 0}, {104 * MS, FRAME, 0, 0});
    {
        // Hold Backspace 1.5 s: UIKit repeats deleteBackward after 500 ms, every 100 ms.
        reset();
        Step st[64]; int n = 0;
        st[n++] = (Step){0, GC_DOWN, SC_BACKSPACE, 0};
        st[n++] = (Step){2 * MS, TF_BS, 0, 0};
        st[n++] = (Step){8 * MS, FRAME, 0, 0};
        for (uint64_t t = 500; t <= 1500; t += 100) {
            st[n++] = (Step){t * MS, TF_BS, 0, 0};
            st[n++] = (Step){(t + 6) * MS, FRAME, 0, 0};
        }
        st[n++] = (Step){1510 * MS, GC_UP, SC_BACKSPACE, 0};
        st[n++] = (Step){1516 * MS, FRAME, 0, 0};
        run(st, n);
        expect("hold 1.5 s: 1 press + 11 UIKit repeats", SC_BACKSPACE, 12);
    }
    {
        // Same hold with the shortest iPadOS key-repeat delay (~200 ms), 30 ms interval.
        reset();
        Step st[128]; int n = 0;
        st[n++] = (Step){0, GC_DOWN, SC_BACKSPACE, 0};
        st[n++] = (Step){2 * MS, TF_BS, 0, 0};
        st[n++] = (Step){8 * MS, FRAME, 0, 0};
        int reps = 0;
        for (uint64_t t = 200; t <= 800; t += 30, reps++) {
            st[n++] = (Step){t * MS, TF_BS, 0, 0};
            st[n++] = (Step){(t + 4) * MS, FRAME, 0, 0};
        }
        st[n++] = (Step){810 * MS, GC_UP, SC_BACKSPACE, 0};
        run(st, n);
        expect("hold with 200 ms delay / 30 ms repeat interval", SC_BACKSPACE, 1 + reps);
    }
    RUN("software keyboard only (no GC): 3 presses 50 ms apart", SC_BACKSPACE, 3,
        {0, TF_BS, 0, 0}, {8 * MS, FRAME, 0, 0}, {50 * MS, TF_BS, 0, 0}, {58 * MS, FRAME, 0, 0},
        {100 * MS, TF_BS, 0, 0}, {108 * MS, FRAME, 0, 0});

    printf("-- Esc / Return in chat (UIKeyCommand auto-release + GC) --\n");
    RUN("Esc: key command first, pump before GC arrives", SC_ESC, 1,
        {0, KEYCMD, SC_ESC, 0}, {2 * MS, FRAME, 0, 0}, {5 * MS, GC_DOWN, SC_ESC, 0},
        {8 * MS, FRAME, 0, 0}, {80 * MS, GC_UP, SC_ESC, 0}, {88 * MS, FRAME, 0, 0});
    RUN("Esc: key command first, GC before pump (SDL merges)", SC_ESC, 1,
        {0, KEYCMD, SC_ESC, 0}, {1 * MS, GC_DOWN, SC_ESC, 0}, {8 * MS, FRAME, 0, 0},
        {80 * MS, GC_UP, SC_ESC, 0}, {88 * MS, FRAME, 0, 0});
    RUN("Esc: GC first, key command after", SC_ESC, 1,
        {0, GC_DOWN, SC_ESC, 0}, {3 * MS, KEYCMD, SC_ESC, 0}, {8 * MS, FRAME, 0, 0},
        {80 * MS, GC_UP, SC_ESC, 0}, {88 * MS, FRAME, 0, 0});
    RUN("Esc: GC first, key command after GC UP (short tap)", SC_ESC, 1,
        {0, GC_DOWN, SC_ESC, 0}, {8 * MS, FRAME, 0, 0}, {30 * MS, GC_UP, SC_ESC, 0},
        {35 * MS, KEYCMD, SC_ESC, 0}, {40 * MS, FRAME, 0, 0});
    RUN("Return: key command first, pump before GC arrives", SC_RETURN, 1,
        {0, KEYCMD, SC_RETURN, 0}, {2 * MS, FRAME, 0, 0}, {6 * MS, GC_DOWN, SC_RETURN, 0},
        {10 * MS, FRAME, 0, 0}, {80 * MS, GC_UP, SC_RETURN, 0}, {88 * MS, FRAME, 0, 0});
    {
        // Hold Left arrow in chat: GC DOWN, key command merged, UIKit repeats the
        // key command after 500 ms every 100 ms (posted as repeat=1 by SDL).
        reset();
        Step st[64]; int n = 0;
        st[n++] = (Step){0, GC_DOWN, SC_LEFT, 0};
        st[n++] = (Step){2 * MS, KEYCMD, SC_LEFT, 0};
        st[n++] = (Step){8 * MS, FRAME, 0, 0};
        for (uint64_t t = 500; t <= 1000; t += 100) {
            st[n++] = (Step){t * MS, KEYCMD, SC_LEFT, 0};
            st[n++] = (Step){(t + 6) * MS, FRAME, 0, 0};
        }
        st[n++] = (Step){1010 * MS, GC_UP, SC_LEFT, 0};
        st[n++] = (Step){1016 * MS, FRAME, 0, 0};
        run(st, n);
        expect("hold Left in chat: 1 press + 6 repeats keep moving the caret", SC_LEFT, 7);
    }

    printf("-- In game --\n");
    RUN("Esc in game: GC only", SC_ESC, 1,
        {0, GC_DOWN, SC_ESC, 0}, {8 * MS, FRAME, 0, 0}, {80 * MS, GC_UP, SC_ESC, 0},
        {88 * MS, FRAME, 0, 0});
    RUN("Esc pressed twice quickly (70 ms apart) in game", SC_ESC, 2,
        {0, GC_DOWN, SC_ESC, 0}, {8 * MS, FRAME, 0, 0}, {30 * MS, GC_UP, SC_ESC, 0},
        {70 * MS, GC_DOWN, SC_ESC, 0}, {78 * MS, FRAME, 0, 0}, {100 * MS, GC_UP, SC_ESC, 0},
        {108 * MS, FRAME, 0, 0});
    RUN("hold W 3 s", SC_W, 1,
        {0, GC_DOWN, SC_W, 0}, {8 * MS, FRAME, 0, 0}, {3000 * MS, GC_UP, SC_W, 0},
        {3008 * MS, FRAME, 0, 0});
    RUN("on-screen W button overlapping hardware W (launcher tag passes)", SC_W, 2,
        {0, GC_DOWN, SC_W, 0}, {10 * MS, L_DOWN, SC_W, 0}, {16 * MS, FRAME, 0, 0},
        {200 * MS, L_UP, SC_W, 0}, {300 * MS, GC_UP, SC_W, 0}, {308 * MS, FRAME, 0, 0});

    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "ALL PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
