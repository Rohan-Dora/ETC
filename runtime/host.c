// Runtime: draws the compiled screens with Android's Canvas, called through JNI.
#include <android/asset_manager.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <unistd.h>

typedef struct { int size, bold; uint32_t color[3], back[3]; int round; } Look;
typedef struct {
    int kind, row;
    const char *label;
    Look look, active;
    int width, height, pad, top, group, selected, fill;
} Item;
typedef struct { Item *items; int count; uint32_t back; int pad_x, gap, center, wait_ms, next; } Screen;

#include "app.h"

enum { TEXT, IMAGE, BUTTON, INPUT };
typedef struct { float x, y, w, h; } Box;

static ANativeActivity *app;
static ANativeWindow *window;
static int current, timer_fd = -1;
static float density = 2, down_x, down_y;
static Box boxes[128];

static jmethodID method(JNIEnv *env, const char *cls, const char *name, const char *sig) {
    return (*env)->GetMethodID(env, (*env)->FindClass(env, cls), name, sig);
}

static jobject make(JNIEnv *env, const char *cls, const char *sig, ...) {
    jclass c = (*env)->FindClass(env, cls);
    jmethodID init = (*env)->GetMethodID(env, c, "<init>", sig);
    va_list args;
    va_start(args, sig);
    jobject o = (*env)->NewObjectV(env, c, init, args);
    va_end(args);
    return o;
}

#define CALL_VOID(obj, cls, name, sig, ...) (*env)->CallVoidMethod(env, obj, method(env, cls, name, sig), __VA_ARGS__)
#define PAINT "android/graphics/Paint"
#define CANVAS "android/graphics/Canvas"

// A paint filled with one colour, or a diagonal gradient across the box.
static jobject paint_for(JNIEnv *env, const uint32_t *c, Box b, int size, int bold) {
    jobject paint = make(env, PAINT, "(I)V", 1);
    CALL_VOID(paint, PAINT, "setColor", "(I)V", (jint)c[0]);
    CALL_VOID(paint, PAINT, "setTextSize", "(F)V", size * density);
    jclass face = (*env)->FindClass(env, "android/graphics/Typeface");
    jmethodID get = (*env)->GetStaticMethodID(env, face, "defaultFromStyle", "(I)Landroid/graphics/Typeface;");
    jobject typeface = (*env)->CallStaticObjectMethod(env, face, get, bold ? 1 : 0);
    (*env)->CallObjectMethod(env, paint, method(env, PAINT, "setTypeface",
        "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;"), typeface);
    if (c[1] != c[0] || c[2] != c[0]) {
        jintArray colors = (*env)->NewIntArray(env, 3);
        (*env)->SetIntArrayRegion(env, colors, 0, 3, (const jint *)c);
        jclass tile = (*env)->FindClass(env, "android/graphics/Shader$TileMode");
        jfieldID clamp = (*env)->GetStaticFieldID(env, tile, "CLAMP", "Landroid/graphics/Shader$TileMode;");
        jobject shader = make(env, "android/graphics/LinearGradient",
            "(FFFF[I[FLandroid/graphics/Shader$TileMode;)V", b.x, b.y, b.x + b.w, b.y + b.h,
            colors, NULL, (*env)->GetStaticObjectField(env, tile, clamp));
        (*env)->CallObjectMethod(env, paint, method(env, PAINT, "setShader",
            "(Landroid/graphics/Shader;)Landroid/graphics/Shader;"), shader);
    }
    return paint;
}

static float ask(JNIEnv *env, jobject paint, const char *name) {
    return (*env)->CallFloatMethod(env, paint, method(env, PAINT, name, "()F"));
}

static float text_width(JNIEnv *env, jobject paint, const char *s) {
    jstring js = (*env)->NewStringUTF(env, s);
    return (*env)->CallFloatMethod(env, paint, method(env, PAINT, "measureText", "(Ljava/lang/String;)F"), js);
}

static void rounded(JNIEnv *env, jobject canvas, Box b, float r, jobject paint) {
    CALL_VOID(canvas, CANVAS, "drawRoundRect", "(FFFFFFLandroid/graphics/Paint;)V",
        b.x, b.y, b.x + b.w, b.y + b.h, r, r, paint);
}

static void image(JNIEnv *env, jobject canvas, const char *path, Box b, float r) {
    AAsset *asset = AAssetManager_open(app->assetManager, path, AASSET_MODE_BUFFER);
    if (!asset) return;
    jsize length = (jsize)AAsset_getLength(asset);
    jbyteArray bytes = (*env)->NewByteArray(env, length);
    (*env)->SetByteArrayRegion(env, bytes, 0, length, AAsset_getBuffer(asset));
    AAsset_close(asset);
    jclass factory = (*env)->FindClass(env, "android/graphics/BitmapFactory");
    jmethodID decode = (*env)->GetStaticMethodID(env, factory, "decodeByteArray", "([BII)Landroid/graphics/Bitmap;");
    jobject bitmap = (*env)->CallStaticObjectMethod(env, factory, decode, bytes, 0, length);
    if (!bitmap) return;
    jobject rect = make(env, "android/graphics/RectF", "(FFFF)V", b.x, b.y, b.x + b.w, b.y + b.h);
    jobject shape = make(env, "android/graphics/Path", "()V");
    jclass direction = (*env)->FindClass(env, "android/graphics/Path$Direction");
    jfieldID cw = (*env)->GetStaticFieldID(env, direction, "CW", "Landroid/graphics/Path$Direction;");
    CALL_VOID(shape, "android/graphics/Path", "addRoundRect", "(FFFFFFLandroid/graphics/Path$Direction;)V",
        b.x, b.y, b.x + b.w, b.y + b.h, r, r, (*env)->GetStaticObjectField(env, direction, cw));
    (*env)->CallIntMethod(env, canvas, method(env, CANVAS, "save", "()I"));
    (*env)->CallBooleanMethod(env, canvas, method(env, CANVAS, "clipPath", "(Landroid/graphics/Path;)Z"), shape);
    CALL_VOID(canvas, CANVAS, "drawBitmap",
        "(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/RectF;Landroid/graphics/Paint;)V",
        bitmap, NULL, rect, NULL);
    (*env)->CallVoidMethod(env, canvas, method(env, CANVAS, "restore", "()V"));
}

static float status_bar(JNIEnv *env) {
    jobject res = (*env)->CallObjectMethod(env, app->clazz,
        method(env, "android/app/Activity", "getResources", "()Landroid/content/res/Resources;"));
    int id = (*env)->CallIntMethod(env, res, method(env, "android/content/res/Resources", "getIdentifier",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)I"),
        (*env)->NewStringUTF(env, "status_bar_height"), (*env)->NewStringUTF(env, "dimen"),
        (*env)->NewStringUTF(env, "android"));
    if (!id) return 24 * density;
    return (float)(*env)->CallIntMethod(env, res,
        method(env, "android/content/res/Resources", "getDimensionPixelSize", "(I)I"), id);
}

// Size of one item in pixels.
static Box measure(JNIEnv *env, const Item *it, const Look *look, float full) {
    int size = look->size ? look->size : 16;
    float px = (float)(it->pad & 0xffff) * density, py = (float)(it->pad >> 16) * density;
    Box b = {0, 0, it->width * density, it->height * density};
    if (it->kind == IMAGE) {
        if (!b.w) b.w = full;
        if (!b.h) b.h = b.w;
        return b;
    }
    if (it->kind == BUTTON && !px) px = 16 * density, py = 8 * density;
    jobject paint = paint_for(env, look->color, b, size, look->bold);
    if (!b.w) b.w = it->kind == INPUT ? full : text_width(env, paint, it->label) + 2 * px;
    if (!b.h) b.h = ask(env, paint, "descent") - ask(env, paint, "ascent") + 2 * py;
    return b;
}

static void item(JNIEnv *env, jobject canvas, const Item *it, const Look *look, Box b) {
    float r = look->round * density;
    if (r > b.h / 2 && it->kind != IMAGE) r = b.h / 2;
    if (it->kind == IMAGE) {
        image(env, canvas, it->label, b, r);
        return;
    }
    int size = look->size ? look->size : 16;
    if (look->back[0]) rounded(env, canvas, b, r, paint_for(env, look->back, b, size, 0));
    uint32_t color[3] = {look->color[0], look->color[1], look->color[2]};
    if (!color[0]) color[0] = color[1] = color[2] = 0xffffffffu;
    if (it->kind == INPUT) color[0] = color[1] = color[2] = 0xff9a9ab8u;
    jobject paint = paint_for(env, color, b, size, look->bold);
    float width = text_width(env, paint, it->label);
    float x = it->kind == INPUT ? b.x + (it->pad & 0xffff) * density : b.x + (b.w - width) / 2;
    float y = b.y + (b.h - ask(env, paint, "ascent") - ask(env, paint, "descent")) / 2;
    CALL_VOID(canvas, CANVAS, "drawText", "(Ljava/lang/String;FFLandroid/graphics/Paint;)V",
        (*env)->NewStringUTF(env, it->label), x, y, paint);
}

// Lays the items out top to bottom; items with the same row number sit side by side.
static float layout(JNIEnv *env, jobject canvas, const Screen *s, float width, float y, int fill_only) {
    float pad = s->pad_x * density, gap = s->gap * density, x = pad, row_height = 0;
    int row = 0;
    for (int i = 0; i < s->count && i < 128; i++) {
        const Item *it = &s->items[i];
        if (it->fill != fill_only) continue;
        const Look *look = it->selected ? &it->active : &it->look;
        (*env)->PushLocalFrame(env, 64);
        Box b = measure(env, it, look, width - 2 * pad);
        if (it->row && it->row == row) {
            b.x = x;
            b.y = y;
        } else {
            if (row_height) y += row_height + gap;
            y += it->top * density;
            row_height = 0;
            b.x = (s->center || fill_only) ? (width - b.w) / 2 : pad;
            b.y = y;
        }
        row = it->row;
        x = b.x + b.w + gap;
        if (b.h > row_height) row_height = b.h;
        boxes[i] = b;
        if (canvas) item(env, canvas, it, look, b);
        (*env)->PopLocalFrame(env, NULL);
    }
    return y + row_height;
}

static void draw(void) {
    if (!window) return;
    JNIEnv *env = app->env;
    if ((*env)->PushLocalFrame(env, 64) != 0) return;
    float width = ANativeWindow_getWidth(window), height = ANativeWindow_getHeight(window);
    jobject surface = ANativeWindow_toSurface(env, window);
    jobject canvas = (*env)->CallObjectMethod(env, surface, method(env, "android/view/Surface",
        "lockCanvas", "(Landroid/graphics/Rect;)Landroid/graphics/Canvas;"), NULL);
    if (canvas && !(*env)->ExceptionCheck(env)) {
        const Screen *s = &screens[current];
        CALL_VOID(canvas, CANVAS, "drawColor", "(I)V", (jint)s->back);
        float top = status_bar(env) + 12 * density;
        if (s->center) top = (height - layout(env, NULL, s, width, 0, 0)) / 2;
        float end = layout(env, canvas, s, width, top, 0);
        float rest = layout(env, NULL, s, width, 0, 1);
        layout(env, canvas, s, width, end + (height - end - rest) / 2, 1);
        CALL_VOID(surface, "android/view/Surface", "unlockCanvasAndPost",
            "(Landroid/graphics/Canvas;)V", canvas);
    }
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env);
        (*env)->ExceptionClear(env);
    }
    (*env)->PopLocalFrame(env, NULL);
}

static void arm(void) {
    int ms = screens[current].wait_ms;
    if (screens[current].next < 0 || timer_fd < 0) return;
    if (ms < 1) ms = 1;
    struct itimerspec spec = {{0, 0}, {ms / 1000, (ms % 1000) * 1000000L}};
    timerfd_settime(timer_fd, 0, &spec, NULL);
}

static int tick(int fd, int events, void *data) {
    (void)events;
    (void)data;
    uint64_t count;
    if (read(fd, &count, sizeof count) != sizeof count) return 1;
    if (screens[current].next >= 0) current = screens[current].next;
    arm();
    draw();
    return 1;
}

static void tap(float x, float y) {
    const Screen *s = &screens[current];
    for (int i = 0; i < s->count && i < 128; i++) {
        Box b = boxes[i];
        int group = s->items[i].group;
        if (!group || x < b.x || x > b.x + b.w || y < b.y || y > b.y + b.h) continue;
        for (int j = 0; j < s->count; j++)
            if (s->items[j].group == group) s->items[j].selected = i == j;
        draw();
        return;
    }
}

// Input must be consumed, otherwise Android shows "app not responding".
static int drain(int fd, int events, void *data) {
    (void)fd;
    (void)events;
    AInputQueue *queue = data;
    AInputEvent *event = NULL;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event)) continue;
        int handled = 0;
        if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION) {
            int action = AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK;
            float x = AMotionEvent_getX(event, 0), y = AMotionEvent_getY(event, 0);
            if (action == AMOTION_EVENT_ACTION_DOWN) down_x = x, down_y = y;
            if (action == AMOTION_EVENT_ACTION_UP && abs((int)(x - down_x)) < 16 * density
                && abs((int)(y - down_y)) < 16 * density) tap(x, y);
            handled = 1;
        }
        AInputQueue_finishEvent(queue, event, handled);
    }
    return 1;
}

static void window_shown(ANativeActivity *activity, ANativeWindow *w) {
    (void)activity;
    window = w;
    draw();
}

static void window_gone(ANativeActivity *activity, ANativeWindow *w) {
    (void)activity;
    (void)w;
    window = NULL;
}

static void queue_created(ANativeActivity *activity, AInputQueue *queue) {
    (void)activity;
    AInputQueue_attachLooper(queue, ALooper_forThread(), ALOOPER_POLL_CALLBACK, drain, queue);
}

static void queue_destroyed(ANativeActivity *activity, AInputQueue *queue) {
    (void)activity;
    AInputQueue_detachLooper(queue);
}

static void destroyed(ANativeActivity *activity) {
    (void)activity;
    if (timer_fd >= 0) {
        ALooper_removeFd(ALooper_forThread(), timer_fd);
        close(timer_fd);
        timer_fd = -1;
    }
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *state, size_t size) {
    (void)state;
    (void)size;
    app = activity;
    window = NULL;
    current = 0;

    AConfiguration *config = AConfiguration_new();
    AConfiguration_fromAssetManager(config, activity->assetManager);
    int dpi = AConfiguration_getDensity(config);
    if (dpi > 0 && dpi < 1000) density = dpi / 160.0f;
    AConfiguration_delete(config);

    timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timer_fd >= 0)
        ALooper_addFd(ALooper_forThread(), timer_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, tick, NULL);
    arm();

    activity->callbacks->onNativeWindowCreated = window_shown;
    activity->callbacks->onNativeWindowResized = window_shown;
    activity->callbacks->onNativeWindowRedrawNeeded = window_shown;
    activity->callbacks->onNativeWindowDestroyed = window_gone;
    activity->callbacks->onInputQueueCreated = queue_created;
    activity->callbacks->onInputQueueDestroyed = queue_destroyed;
    activity->callbacks->onDestroy = destroyed;
}
