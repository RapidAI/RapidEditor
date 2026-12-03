/* SDL2 backend: Wayland, X11, Windows, macOS, and everything else SDL runs
 * on. Select it with -DCUI_PLATFORM=sdl2. */
#include "cui_platform.h"
#include <SDL.h>
#ifdef __ANDROID__
#include <SDL_system.h>
#include <jni.h>
#include <android/log.h>
#endif

typedef struct {
    SDL_Window *win;
    SDL_GLContext gl;
    SDL_Cursor *cursors[CUI_CURSOR_COUNT];
    cui_cursor cursor;
    SDL_Surface *surface;
    float px_scale;   /* Android: device pixels per logical point (CUI_SCALE) */
    /* touch scroll: active finger ids and their last normalized pos */
    int ntouch;
    Uint32 tid[12];
    float tpx[12], tpy[12];
    bool tscroll;     /* a two-finger scroll is in progress */
    /* single-finger wheel-flick: emulators (MuMu, AVD) map each mouse-wheel
     * notch to one fast vertical touch drag with a constant x, which the
     * touch->mouse synthesis otherwise turns into a drag text selection */
    bool tmaybe;      /* gesture pending classification */
    bool twheel;      /* classified as wheel flick: scroll instead of drag */
    bool pending_up;  /* deferred release after collapsing a drag selection */
    Uint32 tdown_ms;
    float tdown_x, tdown_y;   /* first finger down pos, logical pts */
    bool ime_seen;    /* a focused text field asked for IME this frame */
    /* Left-edge back swipe: touch-only pads have no system back gesture, so a
     * quick swipe in from the left edge is delivered as CUI_KEY_BACK. */
    bool edge_armed;
    float edge_x, edge_y;
    Uint32 edge_ms, last_back_ms;
} cui__sdl;

/* Back swipe thresholds in logical points.  The edge zone is deliberately
 * narrow (a 2x-density pad sees 28pts as 56 raw px) so text selection and
 * sidebar drags are never hijacked. */
#define CUI__BACK_EDGE_PT  28.0f
#define CUI__BACK_TRAVEL_PT 56.0f
#define CUI__BACK_SLOP_PT  80.0f
#define CUI__BACK_MAX_MS   800U
#define CUI__BACK_DEBOUNCE_MS 400U

static cui__sdl *cui__s(cui_app *app) { return app->plat; }

double cui__plat_now(void) { return (double)SDL_GetPerformanceCounter() / (double)SDL_GetPerformanceFrequency(); }
const char *cui__plat_name(void) { return "sdl2"; }
int cui__plat_system_dark(void) { return -1; }

#ifdef __ANDROID__
/* SDL_SetCursor cannot change the pointer the emulator / DeX draws - Android
 * has no global cursor API, the shape is per-view via PointerIcon.  Mirror
 * every cursor change into the activity's decor view (API 24+, minSdk 26). */
static void cui__android_pointer_icon(cui_cursor c) {
    /* PointerIcon system style ids (android.view.PointerIcon) for the
     * CUI_CURSOR_* enum order: ARROW, HAND, IBEAM, SIZEWE, SIZENS, SIZEALL, NO */
    static const int styles[CUI_CURSOR_COUNT] = { 1000, 1002, 1008, 1014, 1017, 1013, 1012 };
    JNIEnv *env = (JNIEnv *)SDL_AndroidGetJNIEnv();
    if (!env) return;
    jclass cls = (*env)->FindClass(env, "com/rapidaire/rapideditor/MainActivity");
    if (!cls) { (*env)->ExceptionClear(env); return; }
    jmethodID mid = (*env)->GetStaticMethodID(env, cls, "setPointerIconFromNative", "(I)V");
    if (mid) (*env)->CallStaticVoidMethod(env, cls, mid, (jint)styles[c]);
    else (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, cls);
}
#endif

static void cui__sdl_set_cursor(void *user, cui_cursor c) {
    cui__sdl *s = cui__s(user);
    if (c == s->cursor || (int)c < 0 || c >= CUI_CURSOR_COUNT) return;
    s->cursor = c;
    if (s->cursors[c]) SDL_SetCursor(s->cursors[c]);
#ifdef __ANDROID__
    cui__android_pointer_icon(c);
#endif
}
static void cui__sdl_set_clip(void *user, const char *utf8) { (void)user; SDL_SetClipboardText(utf8); }
static const char *cui__sdl_get_clip(void *user) {
    cui_app *app = user;
    char *t = SDL_GetClipboardText();
    if (!t) return NULL;
    cui__app_set_clipboard_cache(app, t);
    SDL_free(t);
    return app->clipboard;
}

#if !defined(_WIN32)
/* Sets an environment variable for SDL_Init to read, unless the user set it.
 * True when it was set here, so it can be removed again. */
static bool cui__sdl_env_set(const char *name, const char *value) {
    return value && !getenv(name) && setenv(name, value, 1) == 0;
}
#endif

/* IME candidate window: CUI calls this every frame a text field has focus, with
 * the caret rectangle in window points, top-left origin, so the candidate list
 * opens at the caret instead of at a stale position. */
static void cui__sdl_text_input_rect(void *user, cui_rect caret) {
    (void)user;
    SDL_Rect r;
    r.x = (int)(caret.x + 0.5f);
    r.y = (int)(caret.y + 0.5f);
    r.w = (int)(caret.w + 0.5f);
    r.h = (int)(caret.h + 0.5f);
    if (r.w < 1) r.w = 1;
    if (r.h < 1) r.h = 1;
    SDL_SetTextInputRect(&r);
#ifdef __ANDROID__
    /* Only a focused text field calls this (cui_textedit gates it on focus).
     * Mark the frame so the end-of-frame sync keeps the IME alive; when no
     * field is focused the sync hides the soft keyboard instead. */
    cui__sdl *s = cui__s((cui_app *)user);
    if (s) s->ime_seen = true;
#endif
    if (!SDL_IsTextInputActive()) SDL_StartTextInput();
}

/* Desktop leaves text input on for type-ahead outside text fields. On Android
 * that pins the soft keyboard open forever, so end each frame by disabling it
 * unless a focused field actually requested it. */
static void cui__sdl_ime_sync(cui_app *app) {
#ifdef __ANDROID__
    cui__sdl *s = cui__s(app);
    if (s && !s->ime_seen && SDL_IsTextInputActive()) SDL_StopTextInput();
    if (s) s->ime_seen = false;
#else
    (void)app;
#endif
}

bool cui__plat_init(cui_app *app) {
    /* The app ID becomes WM_CLASS (X11) and the app_id (Wayland). SDL2 reads it
     * from these variables in SDL_Init, Wayland falling back to the X11 one;
     * SDL3 under sdl2-compat reads the SDL_APP_ID hint, which SDL_Quit clears.
     * Variables the user set win. The ones set here are removed once SDL_Init
     * has read them, so neither a later app in this process nor a child
     * process inherits this app's ID. */
    if (app->desc.app_id) SDL_SetHint("SDL_APP_ID", app->desc.app_id);
#if !defined(_WIN32)
    bool set_x11 = cui__sdl_env_set("SDL_VIDEO_X11_WMCLASS", app->desc.app_id);
    bool set_wayland = cui__sdl_env_set("SDL_VIDEO_WAYLAND_WMCLASS", app->desc.app_id);
#endif
#ifdef SDL_HINT_IME_SHOW_UI   /* SDL 2.0.20 */
    /* the OS draws the candidate list; SDL hides it unless this hint is set */
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
#endif
    int init = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
#if !defined(_WIN32)
    if (set_x11) unsetenv("SDL_VIDEO_X11_WMCLASS");
    if (set_wayland) unsetenv("SDL_VIDEO_WAYLAND_WMCLASS");
#endif
    if (init != 0) return false;
    cui__sdl *s = calloc(1, sizeof *s);
    if (!s) return false;
    app->plat = s;
    Uint32 flags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN;
    if (!app->desc.fixed_size) flags |= SDL_WINDOW_RESIZABLE;
#ifdef __ANDROID__
    /* Immersive fullscreen: hides the system status/navigation bars.  Without
     * it the top screen edge stays under the notification-shade gesture zone,
     * and on emulators (MuMu) mouse clicks there never reach the app - the
     * whole menu bar row is unclickable. */
    flags |= SDL_WINDOW_FULLSCREEN;
    /* Phones and tablets run the editor in landscape.  Without this hint SDL
     * resolves the orientation to SCREEN_ORIENTATION_FULL_USER at runtime,
     * which obeys the system auto-rotate lock - on phones with rotation
     * locked the app would stay portrait and drop below the 620px min width.
     * SENSOR_LANDSCAPE follows the sensor to either landscape side. */
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
    const char *env = getenv("CUI_RENDERER");
    if (app->desc.renderer != CUI_RENDERER_SOFTWARE && !(env && strcmp(env, "software") == 0)) {
        flags |= SDL_WINDOW_OPENGL;
#ifdef __ANDROID__
        /* Android only offers OpenGL ES; the renderer detects "OpenGL ES" in
         * GL_VERSION at runtime and switches to the ES 3.00 shader source. */
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    }
    s->win = SDL_CreateWindow(app->title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, app->desc.width, app->desc.height, flags);
    if (!s->win && (flags & SDL_WINDOW_OPENGL)) {
        flags &= ~(Uint32)SDL_WINDOW_OPENGL;
        s->win = SDL_CreateWindow(app->title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, app->desc.width, app->desc.height, flags);
    }
    if (!s->win) { free(s); app->plat = NULL; return false; }
    SDL_SetWindowMinimumSize(s->win, app->desc.min_width, app->desc.min_height);
    SDL_SystemCursor ids[CUI_CURSOR_COUNT] = { SDL_SYSTEM_CURSOR_ARROW, SDL_SYSTEM_CURSOR_HAND, SDL_SYSTEM_CURSOR_IBEAM,
                                              SDL_SYSTEM_CURSOR_SIZEWE, SDL_SYSTEM_CURSOR_SIZENS, SDL_SYSTEM_CURSOR_SIZEALL, SDL_SYSTEM_CURSOR_NO };
    for (int i = 0; i < CUI_CURSOR_COUNT; i++) s->cursors[i] = SDL_CreateSystemCursor(ids[i]);
    /* Text input stays on while the window is open, not only while a text field has
     * focus: type-ahead in lists, trees and the file browser, the one-time code input,
     * the hex editor and the shortcut recorder read typed characters without being a
     * text field, and SDL delivers no SDL_TEXTINPUT while text input is off.
     * Android is the exception: a permanently active IME pins the soft keyboard
     * open, so there cui__sdl_ime_sync ties it to text-field focus instead. */
#ifndef __ANDROID__
    SDL_StartTextInput();
#endif
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    pi.set_cursor = cui__sdl_set_cursor;
    pi.set_clipboard = cui__sdl_set_clip;
    pi.get_clipboard = cui__sdl_get_clip;
    pi.set_text_input_rect = cui__sdl_text_input_rect;
    cui_set_platform(app->ui, &pi);
    return true;
}

void cui__plat_show(cui_app *app) { SDL_ShowWindow(cui__s(app)->win); }

void cui__plat_shutdown(cui_app *app) {
    cui__sdl *s = cui__s(app);
    if (!s) return;
    for (int i = 0; i < CUI_CURSOR_COUNT; i++) if (s->cursors[i]) SDL_FreeCursor(s->cursors[i]);
    if (s->gl) SDL_GL_DeleteContext(s->gl);
    SDL_DestroyWindow(s->win);
    free(s);
    app->plat = NULL;
    SDL_Quit();
}

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    cui__sdl *s = cui__s(app);
    if (!(SDL_GetWindowFlags(s->win) & SDL_WINDOW_OPENGL)) return false;
    s->gl = SDL_GL_CreateContext(s->win);
    if (!s->gl) {
        /* Recreate the window without the GL flag: SDL_GetWindowSurface, used
         * by the software fallback, refuses a window created with
         * SDL_WINDOW_OPENGL. */
        SDL_DestroyWindow(s->win);
        Uint32 flags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN;
        if (!app->desc.fixed_size) flags |= SDL_WINDOW_RESIZABLE;
        s->win = SDL_CreateWindow(app->desc.title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  app->desc.width, app->desc.height, flags);
        if (s->win) {
            SDL_SetWindowMinimumSize(s->win, app->desc.min_width, app->desc.min_height);
#ifndef __ANDROID__
            SDL_StartTextInput();
#endif
            SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
        }
        return false;
    }
    SDL_GL_MakeCurrent(s->win, s->gl);
    SDL_GL_SetSwapInterval(vsync ? 1 : 0);
    return true;
}

void *cui__plat_gl_proc(const char *name) { return SDL_GL_GetProcAddress(name); }
void cui__plat_gl_swap(cui_app *app) { SDL_GL_SwapWindow(cui__s(app)->win); cui__sdl_ime_sync(app); }

void cui__plat_present(cui_app *app, const void *bgra, int w, int h, int stride) {
    cui__sdl *s = cui__s(app);
    cui__sdl_ime_sync(app);
    SDL_Surface *dst = SDL_GetWindowSurface(s->win);
    if (!dst) return;
    SDL_Surface *src = SDL_CreateRGBSurfaceWithFormatFrom((void *)bgra, w, h, 32, stride, SDL_PIXELFORMAT_ARGB8888);
    if (src) {
        SDL_BlitSurface(src, NULL, dst, NULL);
        SDL_FreeSurface(src);
    }
    SDL_UpdateWindowSurface(s->win);
}

void cui__plat_metrics(cui_app *app, float *w, float *h, float *scale, int *fb_w, int *fb_h) {
    cui__sdl *s = cui__s(app);
    int ww, wh, dw, dh;
    SDL_GetWindowSize(s->win, &ww, &wh);
    if (s->gl) SDL_GL_GetDrawableSize(s->win, &dw, &dh);
    else { dw = ww; dh = wh; }
#ifdef __ANDROID__
    /* Android has no HiDPI reporting: SDL gives raw pixels for both window and
     * drawable, so CUI_SCALE maps pixels to logical points for either renderer
     * (the software path must not double-apply it via the desktop fallback). */
    float sc = 1.0f;
    const char *env = getenv("CUI_SCALE");
    if (env) { float e = (float)atof(env); if (e > 0.25f && e < 8) sc = e; }
    *scale = sc;
    s->px_scale = sc;
    *fb_w = ww;
    *fb_h = wh;
    *w = (float)ww / sc;
    *h = (float)wh / sc;
#else
    float sc = ww > 0 ? (float)dw / (float)ww : 1.0f;
    const char *env = getenv("CUI_SCALE");
    if (env && sc == 1.0f) { float e = (float)atof(env); if (e > 0.25f && e < 8) { sc = e; } }
    *scale = sc;
    *fb_w = (int)(ww * sc + 0.5f);
    *fb_h = (int)(wh * sc + 0.5f);
    *w = (float)ww;
    *h = (float)wh;
    if (!s->gl) { *w = (float)ww / sc; *h = (float)wh / sc; *fb_w = ww; *fb_h = wh; }
#endif
}

void cui__plat_set_title(cui_app *app, const char *title) { SDL_SetWindowTitle(cui__s(app)->win, title); }
void cui__plat_set_size(cui_app *app, int w, int h) { SDL_SetWindowSize(cui__s(app)->win, w, h); }
void *cui__plat_native(cui_app *app) { return cui__s(app)->win; }

static cui_key cui__sdl_key(SDL_Keycode k) {
    if (k >= SDLK_a && k <= SDLK_z) return (cui_key)(CUI_KEY_A + (k - SDLK_a));
    if (k >= SDLK_0 && k <= SDLK_9) return (cui_key)(CUI_KEY_0 + (k - SDLK_0));
    if (k >= SDLK_F1 && k <= SDLK_F12) return (cui_key)(CUI_KEY_F1 + (k - SDLK_F1));
    switch (k) {
    case SDLK_TAB: return CUI_KEY_TAB;
    case SDLK_RETURN: case SDLK_KP_ENTER: return CUI_KEY_ENTER;
    case SDLK_ESCAPE: return CUI_KEY_ESCAPE;
    case SDLK_BACKSPACE: return CUI_KEY_BACKSPACE;
    case SDLK_DELETE: return CUI_KEY_DELETE;
    case SDLK_SPACE: return CUI_KEY_SPACE;
    case SDLK_LEFT: return CUI_KEY_LEFT;
    case SDLK_RIGHT: return CUI_KEY_RIGHT;
    case SDLK_UP: return CUI_KEY_UP;
    case SDLK_DOWN: return CUI_KEY_DOWN;
    case SDLK_HOME: return CUI_KEY_HOME;
    case SDLK_END: return CUI_KEY_END;
    case SDLK_PAGEUP: return CUI_KEY_PAGE_UP;
    case SDLK_PAGEDOWN: return CUI_KEY_PAGE_DOWN;
    case SDLK_MINUS: return CUI_KEY_MINUS;
    case SDLK_EQUALS: return CUI_KEY_EQUAL;
    case SDLK_COMMA: return CUI_KEY_COMMA;
    case SDLK_PERIOD: return CUI_KEY_PERIOD;
    case SDLK_SLASH: return CUI_KEY_SLASH;
    case SDLK_BACKSLASH: return CUI_KEY_BACKSLASH;
    case SDLK_AC_BACK: return CUI_KEY_BACK;
    default: return CUI_KEY_NONE;
    }
}

static int cui__sdl_mods(Uint16 m) {
    int r = 0;
    if (m & KMOD_SHIFT) r |= CUI_MOD_SHIFT;
    if (m & KMOD_CTRL) r |= CUI_MOD_CTRL;
    if (m & KMOD_ALT) r |= CUI_MOD_ALT;
    if (m & KMOD_GUI) r |= CUI_MOD_SUPER;
    return r;
}

static int cui__touch_slot(cui__sdl *s, Uint32 id, bool add) {
    for (int i = 0; i < s->ntouch && i < 12; i++)
        if (s->tid[i] == id) return i;
    if (!add || s->ntouch >= 12) return -1;
    s->tid[s->ntouch] = id;
    s->ntouch++;
    return s->ntouch - 1;
}

/* Finger coords are normalized (0..1); convert to logical points. */
static void cui__finger_pts(cui__sdl *s, float x, float y, float *px, float *py) {
    int ww, wh;
    SDL_GetWindowSize(s->win, &ww, &wh);
#ifdef __ANDROID__
    float pts = s->px_scale > 0 ? s->px_scale : 1.0f;
#else
    float pts = 1.0f;
#endif
    *px = (x * ww) / pts;
    *py = (y * wh) / pts;
}

/* Collapse the drag-selection started by the emulated mouse press: move the
 * pointer back to the press point while the button is still down, so the
 * editor (on the next frame) drags its caret back there too.  The actual
 * release is deferred (pending_up) to the next event - releasing in the same
 * frame would settle the selection at the last drag position instead. */
static void cui__touch_drop_drag(cui_app *app, cui__sdl *s) {
    cui_input_mouse_move(app->ui, s->tdown_x, s->tdown_y);
    s->pending_up = true;
}

/* Touch panning: a single fast vertical flick (the emulators' mouse-wheel
 * mapping) or a two-finger drag (the standard tablet scroll) converts touch
 * motion into scrolling. */
static void cui__touch_scroll(cui_app *app, cui__sdl *s, Uint32 id, float x, float y) {
    cui_ctx *ui = app->ui;
    int i = cui__touch_slot(s, id, true);
    if (i < 0) return;
    float dx = x - s->tpx[i], dy = y - s->tpy[i];
    s->tpx[i] = x;
    s->tpy[i] = y;
    /* While the collapsed drag is still being held (pending release) any
     * scrolling would drag the selection caret along with the content. */
    if (s->pending_up) return;
    bool pan = s->twheel || s->tscroll;
    if (!pan && s->ntouch >= 2) {
        s->tscroll = true;
        cui__touch_drop_drag(app, s);   /* drop the drag-selection */
    }
    if (!pan) return;
    int ww, wh;
    SDL_GetWindowSize(s->win, &ww, &wh);
#ifdef __ANDROID__
    float pts = s->px_scale > 0 ? s->px_scale : 1.0f;
#else
    float pts = 1.0f;
#endif
    float dypx = (dy * wh) / pts, dxpx = (dx * ww) / pts;
    if (dypx != 0 || dxpx != 0) cui_input_scroll(ui, -dxpx / 24.0f, dypx / 24.0f);
}

static void cui__sdl_event(cui_app *app, SDL_Event *e) {
    cui_ctx *ui = app->ui;
    cui__sdl *s = cui__s(app);
    /* Deferred drag-collapse release (see cui__touch_drop_drag): the editor
     * has had a frame to drag its caret back to the press point, now end it. */
    if (s && s->pending_up) {
        s->pending_up = false;
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    }
#ifdef __ANDROID__
    /* SDL reports pointer positions in raw device pixels, but the UI is laid
     * out in logical points (pixels / CUI_SCALE).  Desktop SDL already hands
     * us window coordinates, which are logical there - only Android needs the
     * division.  Without it every click lands twice as far down as aimed,
     * silently hitting the editor instead of the toolbar/menus. */
    float pts = cui__s(app)->px_scale > 0 ? cui__s(app)->px_scale : 1.0f;
#else
    float pts = 1.0f;
#endif
    switch (e->type) {
    case SDL_QUIT: app->running = false; break;
    case SDL_WINDOWEVENT:
        if (e->window.event == SDL_WINDOWEVENT_CLOSE) app->running = false;
        else if (e->window.event == SDL_WINDOWEVENT_LEAVE) cui_input_mouse_leave(ui);
        else if (e->window.event == SDL_WINDOWEVENT_FOCUS_GAINED) cui_input_focus(ui, true);
        else if (e->window.event == SDL_WINDOWEVENT_FOCUS_LOST) cui_input_focus(ui, false);
        cui_request_redraw(ui);
        break;
    case SDL_MOUSEMOTION: cui_input_mouse_move(ui, (float)e->motion.x / pts, (float)e->motion.y / pts); break;
    case SDL_MOUSEBUTTONDOWN: case SDL_MOUSEBUTTONUP: {
        cui_mouse_button b = e->button.button == SDL_BUTTON_LEFT ? CUI_MOUSE_LEFT : e->button.button == SDL_BUTTON_RIGHT ? CUI_MOUSE_RIGHT : CUI_MOUSE_MIDDLE;
        cui_input_mouse_move(ui, (float)e->button.x / pts, (float)e->button.y / pts);
        cui_input_mouse_button(ui, b, e->type == SDL_MOUSEBUTTONDOWN);
        break;
    }
    case SDL_MOUSEWHEEL: {
        float dx = (float)e->wheel.x, dy = (float)e->wheel.y;
#if SDL_VERSION_ATLEAST(2, 0, 18)
        dx = e->wheel.preciseX; dy = e->wheel.preciseY;
#endif
        cui_input_scroll(ui, -dx, dy);
        break;
    }
    case SDL_FINGERDOWN: case SDL_FINGERMOTION: case SDL_FINGERUP: {
        cui__sdl *s = cui__s(app);
        if (e->type == SDL_FINGERDOWN) {
            if (s->ntouch == 0) {
                /* first finger of a gesture: candidate for the wheel flick */
                s->tmaybe = true;
                s->twheel = false;
                s->tdown_ms = SDL_GetTicks();
                cui__finger_pts(s, e->tfinger.x, e->tfinger.y, &s->tdown_x, &s->tdown_y);
                /* A press in the left edge strip may become a back swipe. */
                s->edge_armed = s->tdown_x <= CUI__BACK_EDGE_PT;
                s->edge_x = s->tdown_x;
                s->edge_y = s->tdown_y;
                s->edge_ms = s->tdown_ms;
            } else {
                s->tmaybe = false;   /* second finger: two-finger pan takes over */
                s->edge_armed = false;
            }
        }
        if (e->type == SDL_FINGERUP) {
            int i = cui__touch_slot(s, e->tfinger.fingerId, false);
            if (i >= 0) { s->tid[i] = s->tid[--s->ntouch]; s->tpx[i] = s->tpx[s->ntouch]; s->tpy[i] = s->tpy[s->ntouch]; }
            if (s->ntouch < 2) s->tscroll = false;
            if (s->ntouch == 0) { s->tmaybe = false; s->twheel = false; s->edge_armed = false; }
        } else {
            if (s->edge_armed && s->ntouch == 1 && e->type == SDL_FINGERMOTION) {
                float fx, fy;
                cui__finger_pts(s, e->tfinger.x, e->tfinger.y, &fx, &fy);
                float dx = fx - s->edge_x, dy = fy - s->edge_y;
                Uint32 dt = SDL_GetTicks() - s->edge_ms;
                if (dy < 0) dy = -dy;
                if (dx > CUI__BACK_TRAVEL_PT && dy < CUI__BACK_SLOP_PT && dt <= CUI__BACK_MAX_MS) {
                    s->edge_armed = false;
                    s->tmaybe = false;
                    s->last_back_ms = SDL_GetTicks();
                    cui__touch_drop_drag(app, s);   /* no drag-selection on the way out */
                    cui_input_key(ui, CUI_KEY_BACK, true, 0);
                    cui_input_key(ui, CUI_KEY_BACK, false, 0);
                } else if (dx < -CUI__BACK_EDGE_PT || dy > CUI__BACK_SLOP_PT || dt > CUI__BACK_MAX_MS) {
                    s->edge_armed = false;          /* ordinary drag / scroll */
                }
            }
            /* classify a single-finger gesture: a fast, near-vertical flick
             * with a fixed x is the emulators' mouse-wheel mapping, not a
             * drag selection.  Thresholds in logical points, measured from
             * the press point; a slow or sideways move keeps mouse semantics. */
            if (s->tmaybe && s->ntouch == 1 && e->type == SDL_FINGERMOTION) {
                float fx, fy;
                cui__finger_pts(s, e->tfinger.x, e->tfinger.y, &fx, &fy);
                float adx = fx - s->tdown_x, ady = fy - s->tdown_y;
                if (adx < 0) adx = -adx;
                if (ady < 0) ady = -ady;
                Uint32 dt = SDL_GetTicks() - s->tdown_ms;
                if (adx > 6) s->tmaybe = false;            /* moved sideways */
                else if (dt > 260) s->tmaybe = false;      /* slow drag = select */
                else if (ady > 34) {
                    s->tmaybe = false;
                    s->twheel = true;
                    cui__touch_drop_drag(app, s);          /* collapse the synthetic drag */
                }
            }
            cui__touch_scroll(app, s, e->tfinger.fingerId, e->tfinger.x, e->tfinger.y);
        }
        break;
    }
    case SDL_KEYDOWN: case SDL_KEYUP: {
        cui_key k = cui__sdl_key(e->key.keysym.sym);
        /* A touch swipe and the system's own back key can arrive for the same
         * physical gesture.  One back action per short window is enough. */
        if (e->type == SDL_KEYDOWN && k == CUI_KEY_BACK) {
            Uint32 now = SDL_GetTicks();
            if (s->last_back_ms && now - s->last_back_ms < CUI__BACK_DEBOUNCE_MS) break;
            s->last_back_ms = now;
        }
        cui_input_key(ui, k, e->type == SDL_KEYDOWN, cui__sdl_mods(e->key.keysym.mod));
        break;
    }
    case SDL_TEXTINPUT: cui_input_text(ui, e->text.text); break;
    case SDL_DROPFILE: {
        /* SDL reports no position for drops: use the pointer */
        int mx = 0, my = 0;
        SDL_GetMouseState(&mx, &my);
        const char *paths[1] = { e->drop.file };
        if (e->drop.file) cui_input_file_drop(ui, paths, 1, (float)mx, (float)my);
        SDL_free(e->drop.file);
        break;
    }
    default: break;
    }
}

void cui__plat_wait(cui_app *app, double timeout) {
    SDL_Event e;
    if (timeout != 0) {
        int ms = timeout < 0 ? -1 : (int)(timeout * 1000.0 + 0.5);
        if (ms < 0 ? SDL_WaitEvent(&e) : SDL_WaitEventTimeout(&e, ms)) cui__sdl_event(app, &e);
    }
    while (SDL_PollEvent(&e)) cui__sdl_event(app, &e);
}

bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int x, int y, int pw, int ph) {
    (void)app; (void)bgra; (void)w; (void)h; (void)stride; (void)x; (void)y; (void)pw; (void)ph;
    return false;   /* the whole buffer is shown each time */
}
double cui__plat_refresh_hz(cui_app *app) {
    SDL_DisplayMode m;
    return SDL_GetWindowDisplayMode(cui__s(app)->win, &m) == 0 ? m.refresh_rate : 0;
}

void cui__plat_gl_release(cui_app *app) { (void)app; }   /* not used: these keep OpenGL */

void cui__plat_maximize(cui_app *app) {
    cui__sdl *s = cui__s(app);
    if (s && s->win) SDL_MaximizeWindow(s->win);
}
