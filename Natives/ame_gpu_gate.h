// ame_gpu_gate.h — hold every Vulkan queue submission while the app is in the
// background (Zink / OSMesa path).
//
// iPadOS forbids GPU work from a background app. Under Zink, MC keeps rendering
// after the user swipes out (Task56 drops SDL's MINIMIZED on purpose), so the
// render thread kept submitting. Once iOS revoked GPU access (~1.8 s after
// didEnterBackground in latestlog 14), Metal failed the command buffer with
// MTLCommandBufferErrorNotPermitted (code 7, "Insufficient Permission (to
// submit GPU work from background)"). MoltenVK marks the *physical* device lost
// for that code no matter what MVK_CONFIG_RESUME_LOST_DEVICE says, Zink logs
// "DEVICE LOST!", and the next glFinish asserts (check_id) in
// zink_screen_check_last_finished: the render thread never comes back and the
// game sits at 0 fps after returning.
//
// The gate: the main thread closes it on didEnterBackground and waits (bounded)
// until no submission is inside the real vkQueueSubmit. A submitter that
// arrives while it is closed blocks right there and carries on with the same
// batch once willEnterForeground / didBecomeActive reopens it, so the frame in
// progress simply resumes.
//
// Header-only, pthread only (no Apple frameworks) so the logic is unit-tested
// on macOS: scripts/test_gpu_gate.c.

#ifndef AME_GPU_GATE_H
#define AME_GPU_GATE_H

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <time.h>

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;          // signalled on open and when inflight drops to 0
    bool closed;                // app in background: submissions must wait
    int inflight;               // callers currently inside the real submit
    unsigned long held;         // submissions that had to wait (statistics)
} ame_gpu_gate_t;

#define AME_GPU_GATE_INITIALIZER { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false, 0, 0 }

static inline struct timespec ame_gpu_gate_deadline(unsigned ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    return ts;
}

// Called by a submitting thread before the real queue submit. Blocks while the
// gate is closed. While blocked, `on_long_wait` (may be NULL) is called every
// `recheck_ms` without the lock held, so the caller can ask the main thread to
// re-verify the app state in case a reopen notification was missed.
// Returns true when this call had to wait.
static inline bool ame_gpu_gate_enter(ame_gpu_gate_t *g, unsigned recheck_ms,
                                      void (*on_long_wait)(void)) {
    bool waited = false;
    pthread_mutex_lock(&g->mu);
    while (g->closed) {
        if (!waited) { waited = true; g->held++; }
        if (on_long_wait == NULL || recheck_ms == 0) {
            pthread_cond_wait(&g->cv, &g->mu);
            continue;
        }
        struct timespec dl = ame_gpu_gate_deadline(recheck_ms);
        if (pthread_cond_timedwait(&g->cv, &g->mu, &dl) == ETIMEDOUT && g->closed) {
            pthread_mutex_unlock(&g->mu);
            on_long_wait();
            pthread_mutex_lock(&g->mu);
        }
    }
    g->inflight++;
    pthread_mutex_unlock(&g->mu);
    return waited;
}

// Called by the submitting thread after the real queue submit returned.
static inline void ame_gpu_gate_leave(ame_gpu_gate_t *g) {
    pthread_mutex_lock(&g->mu);
    if (g->inflight > 0 && --g->inflight == 0) pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
}

// Main thread, app entering the background: close the gate, then wait up to
// `timeout_ms` for submissions already inside the real submit to return.
// Returns how many are still in flight (0 = fully drained).
static inline int ame_gpu_gate_close(ame_gpu_gate_t *g, unsigned timeout_ms) {
    struct timespec dl = ame_gpu_gate_deadline(timeout_ms);
    pthread_mutex_lock(&g->mu);
    g->closed = true;
    while (g->inflight > 0) {
        if (pthread_cond_timedwait(&g->cv, &g->mu, &dl) == ETIMEDOUT) break;
    }
    int left = g->inflight;
    pthread_mutex_unlock(&g->mu);
    return left;
}

// App back in the foreground: release every held submitter. Returns true when
// the gate was closed (so callers log only real transitions).
static inline bool ame_gpu_gate_open(ame_gpu_gate_t *g) {
    pthread_mutex_lock(&g->mu);
    bool was = g->closed;
    g->closed = false;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
    return was;
}

static inline unsigned long ame_gpu_gate_held(ame_gpu_gate_t *g) {
    pthread_mutex_lock(&g->mu);
    unsigned long n = g->held;
    pthread_mutex_unlock(&g->mu);
    return n;
}

#endif // AME_GPU_GATE_H
