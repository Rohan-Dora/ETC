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
#include <stdio.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

typedef struct { int size, bold; uint32_t color[3], back[3]; int round; } Look;
typedef struct {
    int kind, row;
    const char *label;
    Look look, active;
    int width, height, pad, top, group, selected, fill, cond;
    float scale, alpha;
    int slide, ms, delay, bounce;
} Item;
typedef struct { const char *chip, *album; int liked; } Filter;
typedef struct { Item *items; int count; uint32_t back; int pad_x, gap, center, wait_ms, next; } Screen;

#include "app.h"

enum { TEXT, IMAGE, BUTTON, INPUT, GRID };
typedef struct { float x, y, w, h; } Box;

static ANativeActivity *app;
static ANativeWindow *window;
static int current, timer_fd = -1;
static float density = 2, down_x, down_y;
static Box boxes[128];

#define MAX_PHOTOS 2000
#define CACHE 90
static jlong ids[MAX_PHOTOS];
static char albums[MAX_PHOTOS][32], failed_thumb[MAX_PHOTOS];
static jobject thumbs[MAX_PHOTOS];
static int ring[CACHE], ring_at, photo_count, shown[MAX_PHOTOS], shown_count;
static int asked, loaded, budget, busy, frame_fd = -1;
static float scroll, last_y, max_scroll;
static int64_t entered;

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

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

static void picture(JNIEnv *env, jobject canvas, jobject bitmap, jobject src, Box b, float r) {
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
        bitmap, src, rect, make(env, PAINT, "(I)V", 3));
    (*env)->CallVoidMethod(env, canvas, method(env, CANVAS, "restore", "()V"));
}

// A pending Java exception must be cleared before the next JNI call.
static int broke(JNIEnv *env) {
    if (!(*env)->ExceptionCheck(env)) return 0;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return 1;
}

static const char *permission(void) {
    return app->sdkVersion >= 33 ? "android.permission.READ_MEDIA_IMAGES"
                                 : "android.permission.READ_EXTERNAL_STORAGE";
}

static jobject resolver(JNIEnv *env) {
    return (*env)->CallObjectMethod(env, app->clazz, method(env, "android/app/Activity",
        "getContentResolver", "()Landroid/content/ContentResolver;"));
}

static jobject images_uri(JNIEnv *env) {
    jclass c = (*env)->FindClass(env, "android/provider/MediaStore$Images$Media");
    jfieldID f = (*env)->GetStaticFieldID(env, c, "EXTERNAL_CONTENT_URI", "Landroid/net/Uri;");
    return (*env)->GetStaticObjectField(env, c, f);
}

static void load_photos(JNIEnv *env) {
    jobjectArray columns = (*env)->NewObjectArray(env, 2, (*env)->FindClass(env, "java/lang/String"), NULL);
    (*env)->SetObjectArrayElement(env, columns, 0, (*env)->NewStringUTF(env, "_id"));
    (*env)->SetObjectArrayElement(env, columns, 1, (*env)->NewStringUTF(env, "bucket_display_name"));
    jobject cursor = (*env)->CallObjectMethod(env, resolver(env), method(env, "android/content/ContentResolver", "query",
        "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;"),
        images_uri(env), columns, NULL, NULL, (*env)->NewStringUTF(env, "date_added DESC"));
    if (broke(env) || !cursor) return;
    jmethodID next = method(env, "android/database/Cursor", "moveToNext", "()Z");
    jmethodID number = method(env, "android/database/Cursor", "getLong", "(I)J");
    jmethodID string = method(env, "android/database/Cursor", "getString", "(I)Ljava/lang/String;");
    photo_count = 0;
    while (photo_count < MAX_PHOTOS && (*env)->CallBooleanMethod(env, cursor, next)) {
        ids[photo_count] = (*env)->CallLongMethod(env, cursor, number, 0);
        jstring album = (*env)->CallObjectMethod(env, cursor, string, 1);
        albums[photo_count][0] = 0;
        if (album) {
            const char *chars = (*env)->GetStringUTFChars(env, album, NULL);
            snprintf(albums[photo_count], sizeof albums[0], "%s", chars);
            (*env)->ReleaseStringUTFChars(env, album, chars);
            (*env)->DeleteLocalRef(env, album);
        }
        photo_count++;
    }
    (*env)->CallVoidMethod(env, cursor, method(env, "android/database/Cursor", "close", "()V"));
    broke(env);
}

// Asks for the permission once, then loads the list as soon as it is granted.
static void photos(void) {
    int grid = 0;
    for (int i = 0; i < screens[current].count; i++) grid |= screens[current].items[i].kind == GRID;
    if (!grid || loaded) return;
    JNIEnv *env = app->env;
    if ((*env)->PushLocalFrame(env, 64) != 0) return;
    jstring name = (*env)->NewStringUTF(env, permission());
    int state = (*env)->CallIntMethod(env, app->clazz,
        method(env, "android/app/Activity", "checkSelfPermission", "(Ljava/lang/String;)I"), name);
    if (state == 0) {
        load_photos(env);
        loaded = 1;
    } else if (!asked) {
        asked = 1;
        jobjectArray list = (*env)->NewObjectArray(env, 1, (*env)->FindClass(env, "java/lang/String"), name);
        CALL_VOID(app->clazz, "android/app/Activity", "requestPermissions", "([Ljava/lang/String;I)V", list, 1);
    }
    broke(env);
    (*env)->PopLocalFrame(env, NULL);
}

static void filter_photos(const Screen *s) {
    const Filter *rule = NULL;
    for (int i = 0; i < s->count; i++)
        if (s->items[i].group && s->items[i].selected)
            for (const Filter *f = filters; f->chip; f++)
                if (!strcmp(f->chip, s->items[i].label)) rule = f;
    shown_count = 0;
    for (int i = 0; i < photo_count; i++)
        if (!rule || (!rule->liked && !strcmp(albums[i], rule->album))) shown[shown_count++] = i;
}

// At most a few thumbnails are decoded per frame so scrolling stays usable.
static jobject thumbnail(JNIEnv *env, int i) {
    if (thumbs[i] || failed_thumb[i]) return thumbs[i];
    if (budget <= 0) {
        busy = 1;
        return NULL;
    }
    budget--;
    jobject bitmap = NULL;
    if (app->sdkVersion >= 29) {
        jclass uris = (*env)->FindClass(env, "android/content/ContentUris");
        jmethodID add = (*env)->GetStaticMethodID(env, uris, "withAppendedId", "(Landroid/net/Uri;J)Landroid/net/Uri;");
        jobject uri = (*env)->CallStaticObjectMethod(env, uris, add, images_uri(env), ids[i]);
        jobject size = make(env, "android/util/Size", "(II)V", 256, 256);
        bitmap = (*env)->CallObjectMethod(env, resolver(env), method(env, "android/content/ContentResolver",
            "loadThumbnail", "(Landroid/net/Uri;Landroid/util/Size;Landroid/os/CancellationSignal;)Landroid/graphics/Bitmap;"),
            uri, size, NULL);
    } else {
        jclass t = (*env)->FindClass(env, "android/provider/MediaStore$Images$Thumbnails");
        jmethodID get = (*env)->GetStaticMethodID(env, t, "getThumbnail",
            "(Landroid/content/ContentResolver;JILandroid/graphics/BitmapFactory$Options;)Landroid/graphics/Bitmap;");
        bitmap = (*env)->CallStaticObjectMethod(env, t, get, resolver(env), ids[i], 1, NULL);
    }
    if (broke(env) || !bitmap) {
        failed_thumb[i] = 1;
        return NULL;
    }
    int old = ring[ring_at] - 1;
    if (old >= 0 && thumbs[old]) {
        (*env)->DeleteGlobalRef(env, thumbs[old]);
        thumbs[old] = NULL;
    }
    ring[ring_at] = i + 1;
    ring_at = (ring_at + 1) % CACHE;
    return thumbs[i] = (*env)->NewGlobalRef(env, bitmap);
}

static void grid(JNIEnv *env, jobject canvas, const Item *it, Box b, float height) {
    int cols = it->width ? it->width : 3;
    float gap = it->height * density, cell = (b.w - gap * (cols - 1)) / cols;
    uint32_t dim[3] = {0xff17172au, 0xff17172au, 0xff17172au};
    for (int n = 0; n < shown_count; n++) {
        Box c = {b.x + (n % cols) * (cell + gap), b.y + (n / cols) * (cell + gap), cell, cell};
        if (c.y + cell < 0 || c.y > height) continue;
        (*env)->PushLocalFrame(env, 32);
        float r = it->look.round * density;
        jobject bitmap = thumbnail(env, shown[n]);
        if (!bitmap) {
            rounded(env, canvas, c, r, paint_for(env, dim, c, 12, 0));
        } else {
            int w = (*env)->CallIntMethod(env, bitmap, method(env, "android/graphics/Bitmap", "getWidth", "()I"));
            int h = (*env)->CallIntMethod(env, bitmap, method(env, "android/graphics/Bitmap", "getHeight", "()I"));
            int side = w < h ? w : h;
            jobject src = make(env, "android/graphics/Rect", "(IIII)V",
                (w - side) / 2, (h - side) / 2, (w + side) / 2, (h + side) / 2);
            picture(env, canvas, bitmap, src, c, r);
        }
        (*env)->PopLocalFrame(env, NULL);
    }
}

static jobject logo;
static const char *logo_path;

static void image(JNIEnv *env, jobject canvas, const char *path, Box b, float r) {
    if (!logo || logo_path != path) {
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
    if (logo) (*env)->DeleteGlobalRef(env, logo);
    logo = (*env)->NewGlobalRef(env, bitmap);
    logo_path = path;
    }
    picture(env, canvas, logo, NULL, b, r);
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
// Entry animation; returns 0 when the item needs no saved canvas state.
static int animate(JNIEnv *env, jobject canvas, const Item *it, Box b) {
    int ms = it->ms, delay = it->delay, slide = it->slide;
    float from_scale = it->scale, from_alpha = it->alpha, distance = 90;
    if (!ms && current > 0 && it->kind != GRID) ms = 320, slide = 1, from_alpha = 0, from_scale = 1, distance = 24;
    if (!ms) return 0;
    float t = (float)(now_ms() - entered - delay) / ms;
    if (t >= 1) return 0;
    busy = 1;
    if (t < 0) t = 0;
    float u = t - 1, e = it->bounce ? 1 + 2.7f * u * u * u + 1.7f * u * u : 1 + u * u * u;
    float scale = from_scale + (1 - from_scale) * e;
    jobject bounds = make(env, "android/graphics/RectF", "(FFFF)V", b.x, b.y, b.x + b.w, b.y + b.h);
    int save = (*env)->CallIntMethod(env, canvas, method(env, CANVAS, "save", "()I"));
    if (slide) CALL_VOID(canvas, CANVAS, "translate", "(FF)V", 0.0f, (1 - e) * distance * density);
    CALL_VOID(canvas, CANVAS, "scale", "(FF)V", 1.0f, 1.0f);
    CALL_VOID(canvas, CANVAS, "translate", "(FF)V", b.x + b.w / 2, b.y + b.h / 2);
    CALL_VOID(canvas, CANVAS, "scale", "(FF)V", scale, scale);
    CALL_VOID(canvas, CANVAS, "translate", "(FF)V", -(b.x + b.w / 2), -(b.y + b.h / 2));
    (*env)->CallIntMethod(env, canvas, method(env, CANVAS, "saveLayerAlpha", "(Landroid/graphics/RectF;I)I"),
        bounds, (int)(255 * (from_alpha + (1 - from_alpha) * t)));
    return save;
}

static float layout(JNIEnv *env, jobject canvas, const Screen *s, float width, float y, int fill_only) {
    float pad = s->pad_x * density, gap = s->gap * density, x = pad, row_height = 0;
    int row = 0;
    for (int i = 0; i < s->count && i < 128; i++) {
        const Item *it = &s->items[i];
        if (it->fill != fill_only || (it->cond && shown_count)) continue;
        if (it->kind == GRID && !shown_count) continue;
        const Look *look = it->selected ? &it->active : &it->look;
        (*env)->PushLocalFrame(env, 64);
        // "\1" in a label stands for the number of photos.
        Item copy = *it;
        char label[128];
        const char *mark = strchr(it->label, 1);
        if (mark) {
            snprintf(label, sizeof label, "%.*s%d%s", (int)(mark - it->label), it->label, photo_count, mark + 1);
            copy.label = label;
        }
        Box b = {0, 0, width - 2 * pad, 0};
        if (it->kind == GRID) {
            int cols = it->width ? it->width : 3, rows = (shown_count + cols - 1) / cols;
            float g = it->height * density;
            b.h = rows * ((b.w - g * (cols - 1)) / cols + g);
        } else {
            b = measure(env, &copy, look, width - 2 * pad);
        }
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
        if (canvas) {
            if (it->kind == GRID) {
                grid(env, canvas, it, b, ANativeWindow_getHeight(window));
            } else {
                int save = animate(env, canvas, it, b);
                item(env, canvas, &copy, look, b);
                if (save) CALL_VOID(canvas, CANVAS, "restoreToCount", "(I)V", save);
            }
        }
        (*env)->PopLocalFrame(env, NULL);
    }
    return y + row_height;
}

static void draw(void) {
    if (!window) return;
    busy = 0;
    budget = 3;
    filter_photos(&screens[current]);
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
        float end = layout(env, canvas, s, width, top - scroll, 0);
        max_scroll = end + scroll + 24 * density - height;
        if (max_scroll < 0) max_scroll = 0;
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
    // Ask for one more frame while something is animating or still loading.
    if (busy && frame_fd >= 0) {
        struct itimerspec next = {{0, 0}, {0, 16000000L}};
        timerfd_settime(frame_fd, 0, &next, NULL);
    }
}

static int frame(int fd, int events, void *data) {
    (void)events;
    (void)data;
    uint64_t count;
    if (read(fd, &count, sizeof count) == sizeof count) draw();
    return 1;
}

static void focus(ANativeActivity *activity, int focused) {
    (void)activity;
    if (!focused) return;
    photos();
    draw();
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
    entered = now_ms();
    scroll = 0;
    arm();
    photos();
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
        scroll = 0;
        draw();
        return;
    }
    // Tapping elsewhere asks again if photo access was refused.
    if (!loaded) {
        asked = 0;
        photos();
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
            if (action == AMOTION_EVENT_ACTION_DOWN) down_x = x, down_y = last_y = y;
            if (action == AMOTION_EVENT_ACTION_MOVE && max_scroll > 0) {
                scroll += last_y - y;
                last_y = y;
                if (scroll < 0) scroll = 0;
                if (scroll > max_scroll) scroll = max_scroll;
                busy = 1;
                struct itimerspec next = {{0, 0}, {0, 1000000L}};
                timerfd_settime(frame_fd, 0, &next, NULL);
            }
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
    if (current == 0) entered = now_ms();
    photos();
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
    if (frame_fd >= 0) {
        ALooper_removeFd(ALooper_forThread(), frame_fd);
        close(frame_fd);
        frame_fd = -1;
    }
    JNIEnv *env = activity->env;
    for (int i = 0; i < MAX_PHOTOS; i++)
        if (thumbs[i]) (*env)->DeleteGlobalRef(env, thumbs[i]), thumbs[i] = NULL;
    if (logo) (*env)->DeleteGlobalRef(env, logo), logo = NULL;
}

__attribute__((visibility("default")))
void ANativeActivity_onCreate(ANativeActivity *activity, void *state, size_t size) {
    (void)state;
    (void)size;
    app = activity;
    window = NULL;
    current = 0;
    asked = loaded = photo_count = shown_count = ring_at = 0;
    scroll = max_scroll = 0;
    entered = now_ms();
    memset(ring, 0, sizeof ring);
    memset(failed_thumb, 0, sizeof failed_thumb);
    frame_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (frame_fd >= 0)
        ALooper_addFd(ALooper_forThread(), frame_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, frame, NULL);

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
    activity->callbacks->onWindowFocusChanged = focus;
}
