// ame_key_dedupe.h — drop the second SDL_EVENT_KEY_DOWN that one physical key
// press produces when it reaches MC 26.3 through two SDL-internal producers.
//
// With a hardware keyboard on iPadOS, SDL 3.4.0 sends every key from its
// GCKeyboard handler (which = the GCKeyboard id). While chat is open, SDL's
// hidden UITextField produces a second copy of some keys:
//   * Backspace: textFieldTextDidChange sends BACKSPACE down/up for every
//     deleted character with which=0, even when a keyboard is attached
//     (fixed upstream only in SDL 3.4.6, commit b7726026f8). MC deletes twice.
//   * Esc / Return / arrows: SDL's key commands and textFieldShouldReturn post
//     auto-release presses (which=0). If SDL's auto-release UP is pumped before
//     the GCKeyboard DOWN arrives, MC sees two separate presses.
//
// Rule: a KEY_DOWN is dropped when the last *delivered* KEY_DOWN for the same
// scancode came from a different producer (`which`) less than WINDOW_NS ago
// (absolute difference: the GCKeyboard timestamp is taken on the GameController
// queue and can be older than an event queued earlier). KEY_UP is never dropped
// and dropped DOWNs are never recorded, so:
//   * hold-to-repeat survives (UIKit's repeats start after the key-repeat delay,
//     >= 200 ms, and repeats from one producer never collide with each other);
//   * two quick presses of the same key are both delivered (the second press's
//     first copy compares against the first press's *delivered* producer).
// Launcher pushes (on-screen controls, TrackedTextField) carry
// AME_LAUNCHER_KEYBOARD_ID and are passed through untouched.
//
// Header-only and free of Apple frameworks so it can be unit-tested on macOS
// (see scripts/test_key_dedupe.c).

#ifndef AME_KEY_DEDUPE_H
#define AME_KEY_DEDUPE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// 'AME1': SDL_KeyboardEvent.which for key events the launcher pushes itself.
// MC never reads `which`; it only tells the launcher's own filters apart.
#define AME_LAUNCHER_KEYBOARD_ID 0x414D4531u

#define AME_KEY_DEDUPE_WINDOW_NS 100000000ull   // 100 ms
#define AME_KEY_DEDUPE_SCANCODES 512

typedef struct {
    uint64_t lastDownTs[AME_KEY_DEDUPE_SCANCODES];
    uint32_t lastDownWhich[AME_KEY_DEDUPE_SCANCODES];
    uint8_t  haveLast[AME_KEY_DEDUPE_SCANCODES];
} ame_key_dedupe_state;

typedef struct {
    bool drop;
    uint32_t prevWhich;   // producer of the delivered DOWN it collided with
    uint64_t deltaNs;     // |ts - that DOWN's ts|
} ame_key_dedupe_result;

static inline void ame_key_dedupe_reset(ame_key_dedupe_state *s) {
    memset(s, 0, sizeof(*s));
}

static inline ame_key_dedupe_result ame_key_dedupe_check(ame_key_dedupe_state *s,
                                                         bool down, uint32_t which,
                                                         uint32_t scancode, uint64_t ts) {
    ame_key_dedupe_result r = { false, 0, 0 };
    if (s == NULL || !down) return r;
    if (scancode == 0 || scancode >= AME_KEY_DEDUPE_SCANCODES) return r;
    if (which == AME_LAUNCHER_KEYBOARD_ID) return r;

    if (s->haveLast[scancode] && s->lastDownWhich[scancode] != which) {
        uint64_t last = s->lastDownTs[scancode];
        uint64_t d = ts > last ? ts - last : last - ts;
        if (d < AME_KEY_DEDUPE_WINDOW_NS) {
            r.drop = true;
            r.prevWhich = s->lastDownWhich[scancode];
            r.deltaNs = d;
            return r;   // not recorded: the delivered DOWN stays the reference
        }
    }
    s->haveLast[scancode] = 1;
    s->lastDownTs[scancode] = ts;
    s->lastDownWhich[scancode] = which;
    return r;
}

#endif // AME_KEY_DEDUPE_H
