// Host-side test for Natives/ame_gpu_gate.h.
//
// Build & run:  cc -std=c11 -Wall -Wextra -pthread -I Natives scripts/test_gpu_gate.c -o /tmp/gg && /tmp/gg
// Baseline without the gate (shows the background submissions that lose the
// device on iPadOS): add -DAME_TEST_NO_GATE
//
// The scenario test replays latestlog 14: a render thread submits a few batches
// per frame; the app enters the background; a little later iOS revokes GPU
// access (any submission after that = MTLCommandBufferErrorNotPermitted =
// device lost); later the app returns and access is granted again.

#define _DARWIN_C_SOURCE
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "ame_gpu_gate.h"

static int fails = 0;
#define CHECK(c, ...) do { int ok_ = (c); if (!ok_) fails++; printf("%s ", ok_ ? "ok  " : "FAIL"); printf(__VA_ARGS__); printf("\n"); } while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
static void sleep_ms(unsigned ms) { usleep(ms * 1000); }

#ifdef AME_TEST_NO_GATE
#define GATE_ENTER(g, r, cb) ((void)(g), false)
#define GATE_LEAVE(g) ((void)(g))
#else
#define GATE_ENTER(g, r, cb) ame_gpu_gate_enter((g), (r), (cb))
#define GATE_LEAVE(g) ame_gpu_gate_leave(g)
#endif

// ---------------------------------------------------------------- unit cases
typedef struct { ame_gpu_gate_t *g; unsigned work_ms; double t_in, t_out; bool waited; } sub_arg;

static void *submit_once(void *p) {
    sub_arg *a = p;
    a->waited = ame_gpu_gate_enter(a->g, 0, NULL);
    a->t_in = now_ms();
    sleep_ms(a->work_ms);
    a->t_out = now_ms();
    ame_gpu_gate_leave(a->g);
    return NULL;
}

static atomic_int g_rechecks = 0;
static ame_gpu_gate_t *g_recheckGate = NULL;
static void recheck_cb(void) {
    // Stand-in for "ask the main thread whether the app is really in background":
    // on the third recheck it decides the app is active and reopens.
    if (atomic_fetch_add(&g_rechecks, 1) + 1 == 3) ame_gpu_gate_open(g_recheckGate);
}
static void *submit_with_recheck(void *p) {
    sub_arg *a = p;
    a->waited = ame_gpu_gate_enter(a->g, 30, recheck_cb);
    a->t_in = now_ms();
    ame_gpu_gate_leave(a->g);
    return NULL;
}

static void unit_cases(void) {
    // 1. open gate: no blocking, inflight bookkeeping
    ame_gpu_gate_t g = AME_GPU_GATE_INITIALIZER;
    bool w = ame_gpu_gate_enter(&g, 0, NULL);
    CHECK(!w && g.inflight == 1, "open gate: enter does not wait (inflight=%d)", g.inflight);
    ame_gpu_gate_leave(&g);
    CHECK(g.inflight == 0, "leave drops inflight to 0");

    // 2. close with nothing in flight returns at once
    double t0 = now_ms();
    int left = ame_gpu_gate_close(&g, 1000);
    CHECK(left == 0 && now_ms() - t0 < 50, "close with nothing in flight: drained at once (%.1f ms)", now_ms() - t0);
    CHECK(ame_gpu_gate_open(&g), "open reports the closed->open transition");
    CHECK(!ame_gpu_gate_open(&g), "second open is a no-op");

    // 3. close waits for a submission already inside the real submit
    sub_arg a = { &g, 120, 0, 0, false };
    pthread_t th;
    pthread_create(&th, NULL, submit_once, &a);
    sleep_ms(20);
    t0 = now_ms();
    left = ame_gpu_gate_close(&g, 1000);
    double waited = now_ms() - t0;
    CHECK(left == 0 && waited >= 80, "close waits for the in-flight submit to return (%.1f ms, left=%d)", waited, left);
    pthread_join(th, NULL);

    // 4. a submitter arriving while closed is held until open, then proceeds
    sub_arg b = { &g, 1, 0, 0, false };
    pthread_create(&th, NULL, submit_once, &b);
    sleep_ms(150);
    CHECK(b.t_in == 0, "while closed the new submitter is held (has not entered)");
    double t_open = now_ms();
    ame_gpu_gate_open(&g);
    pthread_join(th, NULL);
    CHECK(b.waited && b.t_in >= t_open, "after open it proceeds (waited=%d, entered %.1f ms after open)", b.waited, b.t_in - t_open);
    CHECK(ame_gpu_gate_held(&g) == 1, "held counter = 1 (%lu)", ame_gpu_gate_held(&g));

    // 5. bounded close: a stuck submitter does not hang the main thread
    sub_arg c = { &g, 400, 0, 0, false };
    pthread_create(&th, NULL, submit_once, &c);
    sleep_ms(20);
    t0 = now_ms();
    left = ame_gpu_gate_close(&g, 100);
    waited = now_ms() - t0;
    CHECK(left == 1 && waited >= 90 && waited < 250, "close gives up after its timeout (%.1f ms, still in flight=%d)", waited, left);
    pthread_join(th, NULL);
    CHECK(g.inflight == 0, "stuck submitter finished later, inflight back to 0");
    ame_gpu_gate_open(&g);

    // 6. missed reopen: the long-wait callback lets the app state be rechecked
    ame_gpu_gate_close(&g, 100);
    g_recheckGate = &g;
    sub_arg d = { &g, 0, 0, 0, false };
    t0 = now_ms();
    pthread_create(&th, NULL, submit_with_recheck, &d);
    pthread_join(th, NULL);
    CHECK(d.waited && atomic_load(&g_rechecks) == 3, "held submitter rechecks every 30 ms and is released by the recheck (%d rechecks, %.1f ms)", atomic_load(&g_rechecks), now_ms() - t0);
}

// ---------------------------------------------------------- device scenario
static ame_gpu_gate_t g_gate = AME_GPU_GATE_INITIALIZER;
static atomic_bool g_gpuAllowed = true;     // iOS GPU permission
static atomic_bool g_stop = false;
static atomic_int g_submits = 0, g_deviceLost = 0, g_maxInflight = 0;
static atomic_int g_inside = 0;

static void fake_real_submit(void) {        // MoltenVK vkQueueSubmit (synchronous commit)
    int in = atomic_fetch_add(&g_inside, 1) + 1;
    int m = atomic_load(&g_maxInflight);
    while (in > m && !atomic_compare_exchange_weak(&g_maxInflight, &m, in)) {}
    usleep(300);                            // encode + commit
    if (!atomic_load(&g_gpuAllowed)) atomic_fetch_add(&g_deviceLost, 1);
    atomic_fetch_add(&g_submits, 1);
    atomic_fetch_sub(&g_inside, 1);
}

static void *render_thread(void *p) {
    (void)p;
    while (!atomic_load(&g_stop)) {
        for (int i = 0; i < 3; i++) {       // a few flushes per frame
            GATE_ENTER(&g_gate, 0, NULL);
            fake_real_submit();
            GATE_LEAVE(&g_gate);
            usleep(1500);
        }
        usleep(5000);                       // CPU side of the frame
    }
    return NULL;
}

static void scenario(void) {
    pthread_t r1, r2;   // render thread + Zink's flush-queue thread
    pthread_create(&r1, NULL, render_thread, NULL);
    pthread_create(&r2, NULL, render_thread, NULL);
    sleep_ms(200);
    int fgSubmits = atomic_load(&g_submits);

    // didEnterBackground (main thread)
#ifndef AME_TEST_NO_GATE
    int left = ame_gpu_gate_close(&g_gate, 1000);
    CHECK(left == 0, "didEnterBackground: in-flight submissions drained before returning (left=%d)", left);
#endif
    int atClose = atomic_load(&g_submits);
    sleep_ms(30);
    atomic_store(&g_gpuAllowed, false);     // iOS revokes GPU access
    sleep_ms(300);
    int bgSubmits = atomic_load(&g_submits) - atClose;

    // willEnterForeground
    atomic_store(&g_gpuAllowed, true);
#ifndef AME_TEST_NO_GATE
    ame_gpu_gate_open(&g_gate);
#endif
    int atOpen = atomic_load(&g_submits);
    sleep_ms(200);
    int afterSubmits = atomic_load(&g_submits) - atOpen;
    atomic_store(&g_stop, true);
    pthread_join(r1, NULL);
    pthread_join(r2, NULL);

    CHECK(fgSubmits > 20, "foreground: render threads submit normally (%d submits)", fgSubmits);
    CHECK(bgSubmits == 0, "background: no submission reaches the GPU (%d)", bgSubmits);
    CHECK(atomic_load(&g_deviceLost) == 0, "no submission after iOS revoked GPU access -> no DEVICE LOST (%d)", atomic_load(&g_deviceLost));
    CHECK(afterSubmits > 20, "after returning: rendering resumes (%d submits)", afterSubmits);
}

int main(void) {
#ifdef AME_TEST_NO_GATE
    printf("== baseline: no gate ==\n");
    (void)unit_cases;
#else
    unit_cases();
#endif
    scenario();
    printf("\nGPU-GATE %s (%d failure%s)\n", fails ? "FAILED" : "ALL PASSED", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
