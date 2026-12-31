// First runtime: paints the start screen's background colour.
#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <stddef.h>
#include <stdint.h>
#include "app.h"

static void paint(ANativeActivity *activity, ANativeWindow *window) {
    (void)activity;
    ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBA_8888);
    ANativeWindow_Buffer buffer;
    if (ANativeWindow_lock(window, &buffer, NULL) != 0) return;
    uint32_t *pixels = buffer.bits;
    for (int y = 0; y < buffer.height; y++)
        for (int x = 0; x < buffer.width; x++) pixels[y * buffer.stride + x] = ETC_BG;
    ANativeWindow_unlockAndPost(window);
}

// Input must be consumed, otherwise Android shows "app not responding".
static int drain(int fd, int events, void *data) {
    (void)fd;
    (void)events;
    AInputQueue *queue = data;
    AInputEvent *event = NULL;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event)) continue;
        AInputQueue_finishEvent(queue, event, 0);
    }
    return 1;
}

static void queue_created(ANativeActivity *activity, AInputQueue *queue) {
    (void)activity;
    AInputQueue_attachLooper(queue, ALooper_forThread(), ALOOPER_POLL_CALLBACK, drain, queue);
}

static void queue_destroyed(ANativeActivity *activity, AInputQueue *queue) {
    (void)activity;
    AInputQueue_detachLooper(queue);
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *state, size_t size) {
    (void)state;
    (void)size;
    activity->callbacks->onNativeWindowCreated = paint;
    activity->callbacks->onNativeWindowRedrawNeeded = paint;
    activity->callbacks->onInputQueueCreated = queue_created;
    activity->callbacks->onInputQueueDestroyed = queue_destroyed;
}
