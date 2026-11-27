#import <Foundation/Foundation.h>
#import "SurfaceViewController.h"

#include <dlfcn.h>
#include <mach/mach_time.h>
#include <stdatomic.h>
#include "environ.h"
#include "utils.h"

#include "bridge_tbl.h"
#include "osm_bridge.h"
#include "osmesa_internal.h"

static osmesa_library handle;

void dlsym_OSMesa() {
    void* dl_handle = dlopen([NSString stringWithFormat:@"@rpath/%s", getenv("AMETHYST_RENDERER")].UTF8String, RTLD_GLOBAL);
    assert(dl_handle);
    handle.OSMesaMakeCurrent = dlsym(dl_handle,"OSMesaMakeCurrent");
    handle.OSMesaGetCurrentContext = dlsym(dl_handle,"OSMesaGetCurrentContext");
    handle.OSMesaCreateContext = dlsym(dl_handle, "OSMesaCreateContext");
    handle.OSMesaDestroyContext = dlsym(dl_handle, "OSMesaDestroyContext");
    handle.OSMesaPixelStore = dlsym(dl_handle,"OSMesaPixelStore");
    handle.glGetString = dlsym(dl_handle,"glGetString");
    handle.glClearColor = dlsym(dl_handle, "glClearColor");
    handle.glClear = dlsym(dl_handle,"glClear");
    handle.glFinish = dlsym(dl_handle,"glFinish");
}

bool osm_init() {
    dlsym_OSMesa();
    return true; // no more specific initialization required
}

osm_render_window_t* osm_init_context(osm_render_window_t* share) {
    osm_render_window_t* render_window = calloc(1, sizeof(osm_render_window_t));
    OSMesaContext context = handle.OSMesaCreateContext(GL_RGBA, share ? share->context : NULL);
    if(!context) {
        NSLog(@"OSMBridge: FAILED to create context");
        free(render_window);
        return NULL;
    }
    render_window->context = context;
    return render_window;
}

void osm_apply_current_ll() {
    if (currentBundle->osm.width == windowWidth && currentBundle->osm.height == windowHeight) {
        return;
    }

    currentBundle->osm.width = windowWidth;
    currentBundle->osm.height = windowHeight;
    currentBundle->osm.buffer = reallocf(currentBundle->osm.buffer, windowWidth * windowHeight * 4);

    handle.OSMesaMakeCurrent(currentBundle->osm.context, currentBundle->osm.buffer, GL_UNSIGNED_BYTE, currentBundle->osm.width, currentBundle->osm.height);
    handle.OSMesaPixelStore(OSMESA_ROW_LENGTH, currentBundle->osm.width);
    handle.OSMesaPixelStore(OSMESA_Y_UP, 0);
}

void osm_make_current(osm_render_window_t* bundle) {
    if(!bundle) {
        free(currentBundle->osm.buffer);
        CGColorSpaceRelease(currentBundle->osm.color_space);
        currentBundle->osm.buffer = NULL;
        currentBundle->osm.color_space = NULL;
        currentBundle->osm.width = currentBundle->osm.height = 0;
        currentBundle = NULL;
        //technically this does nothing as its not possible to unbind a context in OSMesa
        handle.OSMesaMakeCurrent(NULL, NULL, 0, 0, 0);
        return;
    }

    currentBundle = (basic_render_window_t *)bundle;
    currentBundle->osm.color_space = CGColorSpaceCreateDeviceRGB();
    osm_apply_current_ll();
}

// ---------------------------------------------------------------------------
// [ZINK-PERF] Present path for OSMesa (Zink).
//
// OSMesa has no swapchain: every frame glFinish() waits for the GPU and copies
// the rendered image into `buffer`, which is then handed to CoreAnimation as a
// CGImage on the main thread (CA copies it again at commit, ~22.7 MB per frame at
// 2752x2064). Two changes here:
//   * Coalescing: if the main thread has not consumed the previous frame yet, do
//     not queue another present. The pending block reads `buffer` when it runs and
//     therefore already shows the newest frame; extra blocks only made CA copy the
//     same image again and built a backlog on the main thread.
//   * Timing: every 120 frames log the average frame interval, the time spent in
//     glFinish (GPU completion + readback) and the main-thread present latency, so
//     a log tells whether the game is GPU-bound or CPU-bound under Zink.
// ---------------------------------------------------------------------------
static atomic_int g_osmPresentPending = 0;
static _Atomic uint64_t g_osmPresentTicks = 0;   // dispatch -> layer.contents set, main thread
static uint64_t g_osmLastSwap = 0, g_osmFrameTicks = 0, g_osmFinishTicks = 0;
static unsigned g_osmFrames = 0, g_osmPresents = 0, g_osmSkipped = 0;

static double osm_ticks_to_ms(uint64_t ticks) {
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)ticks * tb.numer / tb.denom / 1e6;
}

void osm_swap_buffers() {
    osm_apply_current_ll();
    uint64_t t0 = mach_absolute_time();
    handle.glFinish(); // this will force osmesa to write the last rendered image into the buffer
    uint64_t t1 = mach_absolute_time();

    // A gap of over a second means the render thread was held (app in background,
    // [GPU-BG] in main_hook.m): start a fresh measuring window instead of
    // folding the pause into the averages.
    if (g_osmLastSwap != 0 && osm_ticks_to_ms(t1 - g_osmLastSwap) > 1000.0) {
        g_osmFrames = g_osmPresents = g_osmSkipped = 0;
        g_osmFrameTicks = g_osmFinishTicks = 0;
        atomic_store(&g_osmPresentTicks, 0);
        g_osmLastSwap = 0;
    }

    if (g_osmLastSwap != 0) {
        g_osmFrameTicks += t1 - g_osmLastSwap;
        g_osmFinishTicks += t1 - t0;
        if (++g_osmFrames == 120) {
            uint64_t presentTicks = atomic_exchange(&g_osmPresentTicks, 0);
            double frameMs = osm_ticks_to_ms(g_osmFrameTicks) / g_osmFrames;
            NSLog(@"[ZinkPerf] %u frames @ %ux%u: frame %.1f ms (%.1f fps), glFinish %.1f ms, "
                  @"present latency %.1f ms (%u presented, %u coalesced)",
                  g_osmFrames, currentBundle->osm.width, currentBundle->osm.height,
                  frameMs, frameMs > 0 ? 1000.0 / frameMs : 0.0,
                  osm_ticks_to_ms(g_osmFinishTicks) / g_osmFrames,
                  g_osmPresents ? osm_ticks_to_ms(presentTicks) / g_osmPresents : 0.0,
                  g_osmPresents, g_osmSkipped);
            g_osmFrames = g_osmPresents = g_osmSkipped = 0;
            g_osmFrameTicks = g_osmFinishTicks = 0;
        }
    }
    g_osmLastSwap = t1;

    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_osmPresentPending, &expected, 1)) {
        g_osmSkipped++;
        return;
    }
    g_osmPresents++;
    osm_render_window_t bundle = currentBundle->osm;
    dispatch_async(dispatch_get_main_queue(), ^{
        // Use this frame's own dimensions: windowWidth/windowHeight may already
        // describe a resized window whose buffer has not been reallocated yet.
        CGDataProviderRef bitmapProvider = CGDataProviderCreateWithData(NULL, bundle.buffer, (size_t)bundle.width * bundle.height * 4, NULL);
        CGImageRef bitmap = CGImageCreate(bundle.width, bundle.height, 8, 32, 4 * (size_t)bundle.width, bundle.color_space, kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault, bitmapProvider, NULL, FALSE, kCGRenderingIntentDefault);
        SurfaceViewController.surface.layer.contents = (__bridge id)bitmap;
        CGImageRelease(bitmap);
        CGDataProviderRelease(bitmapProvider);
        atomic_fetch_add(&g_osmPresentTicks, mach_absolute_time() - t1);
        atomic_store(&g_osmPresentPending, 0);
    });
}

void osm_swap_interval(int swapInterval) {
    // Nothing to do here
}

void osm_terminate() {
    // Nothing to do here
}

void set_osm_bridge_tbl() {
    br_init = osm_init;
    br_init_context = (br_init_context_t) osm_init_context;
    br_make_current = (br_make_current_t) osm_make_current;
    br_swap_buffers = osm_swap_buffers;
    br_swap_interval = osm_swap_interval;
    br_terminate = osm_terminate;
}
