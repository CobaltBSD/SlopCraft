/* platform_win32.c - Win32 + WGL implementation of platform.h.
 * Legacy (compatibility) OpenGL context, raw-input mouse look, LWJGL2 key codes. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"
#include "assets.h"
#include "util.h"

#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif
#ifndef MAPVK_VK_TO_VSC
#define MAPVK_VK_TO_VSC 0
#endif
#ifndef HID_USAGE_PAGE_GENERIC
#define HID_USAGE_PAGE_GENERIC ((USHORT)0x01)
#endif
#ifndef HID_USAGE_GENERIC_MOUSE
#define HID_USAGE_GENERIC_MOUSE ((USHORT)0x02)
#endif

#define EVQ_SIZE 1024

static struct {
    HINSTANCE inst;
    HWND hwnd;
    HDC hdc;
    HGLRC glrc;
    int width, height;
    int focused;
    int close_requested;

    Event queue[EVQ_SIZE];
    int q_head, q_count;
    int pumped;

    unsigned char keys[KEY_COUNT];
    unsigned char buttons[MOUSE_BUTTONS];
    int mouse_x, mouse_y;
    int wheel_accum;
    WCHAR high_surrogate;
    int captured_buttons;

    int grabbed;
    int clip_active;
    long raw_dx, raw_dy;
    int abs_device;         /* the last raw mouse packet carried an absolute position, not a delta */
    int have_abs;
    long last_abs_x, last_abs_y;

    int (WINAPI *swap_interval)(int);
    int vsync_known;

    int fullscreen;
    WINDOWPLACEMENT saved_placement;
    LONG saved_style, saved_exstyle;

    int timer_period_set;

    char *clip_buf;
    size_t clip_cap;

    HICON icon_big, icon_small;   /* owned: destroyed in plat_shutdown */
} W;

static const WCHAR CLASS_NAME[] = L"SlopCraftWindowClass";
static LARGE_INTEGER qpc_freq, qpc_start;   /* outside W: survives plat_init reset */

/* This backend is the windowed one; src/platform_headless.c is the build that answers 1 (see platform.h). */
int plat_is_headless(void) { return 0; }

/* --no-show: a real WGL window and a real hardware GL context, with nothing on the user's screen.
 *
 * The headless build (make headless) has no GL at all and the terminal build (make tty) goes through Mesa's EGL
 * into a pbuffer, so neither can measure what the machine's own driver does with a frame - and on Windows a WGL
 * context needs a window to be made current against. A window created without WS_VISIBLE, given WS_EX_TOOLWINDOW
 * so it cannot appear in the task bar or the Alt+Tab list, never shown and never given the foreground, satisfies
 * WGL without taking the screen or the keyboard from whoever is using the machine. The mouse is never grabbed and
 * the cursor is never clipped, for the same reason.
 *
 * This is for benchmarking and for automated runs only, and is off unless --no-show is passed. A window that is
 * not on screen cannot be interacted with, so a run that uses it wants --script and --frames. */
static int W_no_show;
void plat_set_no_show(int on) { W_no_show = on ? 1 : 0; }
static int plat_no_show(void) { return W_no_show; }

/* ------------------------------------------------------------------ events */

static void push_event(const Event *e) {
    if (W.q_count == EVQ_SIZE) {           /* overflow: drop the oldest */
        W.q_head = (W.q_head + 1) % EVQ_SIZE;
        W.q_count--;
    }
    W.queue[(W.q_head + W.q_count) % EVQ_SIZE] = *e;
    W.q_count++;
}

static void emit_key(int code, int down, int repeat) {
    Event e;
    if (code <= 0 || code >= KEY_COUNT) return;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_KEY_DOWN : EV_KEY_UP;
    e.key = code;
    e.repeat = repeat;
    e.x = W.mouse_x; e.y = W.mouse_y;
    e.focused = W.focused;
    W.keys[code] = (unsigned char)(down ? 1 : 0);
    push_event(&e);
}

static void emit_button(int button, int down) {
    Event e;
    if (button < 0 || button >= MOUSE_BUTTONS) return;
    memset(&e, 0, sizeof e);
    e.type = down ? EV_MOUSE_DOWN : EV_MOUSE_UP;
    e.key = button;
    e.x = W.mouse_x; e.y = W.mouse_y;
    e.focused = W.focused;
    W.buttons[button] = (unsigned char)(down ? 1 : 0);
    push_event(&e);

    /* keep receiving button-up events when the pointer leaves the window */
    if (down) {
        if (W.captured_buttons++ == 0) SetCapture(W.hwnd);
    } else if (W.captured_buttons > 0) {
        if (--W.captured_buttons == 0) ReleaseCapture();
    }
}

static void emit_char(uint32_t cp) {
    Event e;
    if (cp < 32 || cp == 127) return;   /* control characters are reported as key events */
    memset(&e, 0, sizeof e);
    e.type = EV_CHAR;
    e.chr = cp;
    e.focused = W.focused;
    push_event(&e);
}

static void release_all_input(void) {
    int i;
    for (i = 0; i < KEY_COUNT; i++)
        if (W.keys[i]) emit_key(i, 0, 0);
    for (i = 0; i < MOUSE_BUTTONS; i++)
        if (W.buttons[i]) emit_button(i, 0);
    if (W.captured_buttons) { W.captured_buttons = 0; ReleaseCapture(); }
    W.high_surrogate = 0;
}

/* ------------------------------------------------------------- mouse grab */

static int plat_no_show(void);

static void apply_clip(void) {
    RECT r;
    POINT tl, br;
    if (!W.hwnd || plat_no_show()) return;   /* --no-show never confines the cursor */
    if (W.grabbed && W.focused) {
        GetClientRect(W.hwnd, &r);
        tl.x = r.left; tl.y = r.top;
        br.x = r.right; br.y = r.bottom;
        ClientToScreen(W.hwnd, &tl);
        ClientToScreen(W.hwnd, &br);
        r.left = tl.x; r.top = tl.y; r.right = br.x; r.bottom = br.y;
        ClipCursor(&r);
        W.clip_active = 1;
    } else if (W.clip_active) {
        ClipCursor(NULL);
        W.clip_active = 0;
    }
}

static void recenter_cursor(void) {
    POINT p, c;
    if (!W.grabbed || !W.focused) return;
    c.x = W.width / 2; c.y = W.height / 2;
    W.mouse_x = c.x; W.mouse_y = c.y;
    ClientToScreen(W.hwnd, &c);
    if (GetCursorPos(&p) && (p.x != c.x || p.y != c.y))
        SetCursorPos(c.x, c.y);
}

static void set_focus(int f) {
    Event e;
    f = f ? 1 : 0;
    if (f == W.focused) return;
    W.focused = f;
    if (!f) release_all_input();
    W.raw_dx = W.raw_dy = 0;
    W.have_abs = 0;
    apply_clip();
    if (f && W.grabbed) { SetCursor(NULL); recenter_cursor(); }
    memset(&e, 0, sizeof e);
    e.type = EV_FOCUS;
    e.focused = f;
    push_event(&e);
}

/* -------------------------------------------------------------- keyboard */

static int translate_key(WPARAM vk, LPARAM lp) {
    int sc = (int)((lp >> 16) & 0xFF);
    int ext = (int)((lp >> 24) & 1);
    if (sc == 0) sc = (int)MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC) & 0xFF;
    if (sc == 0) return 0;
    /* NumLock arrives as extended 0x45, Pause as plain 0x45 (LWJGL: NUMLOCK 69, PAUSE 197). */
    if (sc == 0x45) return ext ? 0x45 : 0xC5;
    if (vk == VK_PAUSE) return 0xC5;
    return ext ? (0x80 | sc) : sc;
}

/* --------------------------------------------------------------- wndproc */

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE: {
        Event e;
        memset(&e, 0, sizeof e);
        e.type = EV_CLOSE;
        push_event(&e);
        W.close_requested = 1;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;

    case WM_SETFOCUS:  set_focus(1); return 0;
    case WM_KILLFOCUS: set_focus(0); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) set_focus(0);
        break;

    case WM_SYSCOMMAND:
        /* suppress the Alt / F10 menu mode which would stall the main loop */
        if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
        if (((wp & 0xFFF0) == SC_SCREENSAVE || (wp & 0xFFF0) == SC_MONITORPOWER) && W.fullscreen) return 0;
        break;

    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        if (wp != SIZE_MINIMIZED && w > 0 && h > 0 && (w != W.width || h != W.height)) {
            Event e;
            W.width = w; W.height = h;
            memset(&e, 0, sizeof e);
            e.type = EV_RESIZE;
            e.x = w; e.y = h;
            e.focused = W.focused;
            push_event(&e);
        }
        apply_clip();
        return 0;
    }
    case WM_MOVE:
        apply_clip();
        break;

    case WM_SETCURSOR:
        if (W.grabbed && W.focused && LOWORD(lp) == HTCLIENT) {
            SetCursor(NULL);
            return TRUE;
        }
        break;

    case WM_KEYDOWN: case WM_SYSKEYDOWN:
    case WM_KEYUP:   case WM_SYSKEYUP: {
        int down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
        int code = translate_key(wp, lp);
        if (code > 0 && code < KEY_COUNT) {
            if (down) {
                int repeat = ((lp >> 30) & 1) || W.keys[code];
                emit_key(code, 1, repeat);
            } else {
                /* Print Screen only delivers key-up: synthesize the press. */
                if (!W.keys[code] && wp == VK_SNAPSHOT) emit_key(code, 1, 0);
                emit_key(code, 0, 0);
            }
        }
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) break;   /* keep Alt+F4 working */
        return 0;
    }

    case WM_CHAR: case WM_SYSCHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xD800 && c <= 0xDBFF) {
            W.high_surrogate = c;
        } else if (c >= 0xDC00 && c <= 0xDFFF) {
            if (W.high_surrogate)
                emit_char(0x10000u + (((uint32_t)W.high_surrogate - 0xD800u) << 10) + ((uint32_t)c - 0xDC00u));
            W.high_surrogate = 0;
        } else {
            W.high_surrogate = 0;
            emit_char((uint32_t)c);
        }
        if (msg == WM_SYSCHAR) break;
        return 0;
    }
    case WM_UNICHAR:
        if (wp == UNICODE_NOCHAR) return TRUE;
        emit_char((uint32_t)wp);
        return 0;

    case WM_MOUSEMOVE:
        if (!W.grabbed) {
            W.mouse_x = (int)(short)LOWORD(lp);
            W.mouse_y = (int)(short)HIWORD(lp);
        }
        return 0;

    case WM_LBUTTONDOWN: emit_button(MOUSE_LEFT, 1);   return 0;
    case WM_LBUTTONUP:   emit_button(MOUSE_LEFT, 0);   return 0;
    case WM_RBUTTONDOWN: emit_button(MOUSE_RIGHT, 1);  return 0;
    case WM_RBUTTONUP:   emit_button(MOUSE_RIGHT, 0);  return 0;
    case WM_MBUTTONDOWN: emit_button(MOUSE_MIDDLE, 1); return 0;
    case WM_MBUTTONUP:   emit_button(MOUSE_MIDDLE, 0); return 0;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: {
        int b = (GET_XBUTTON_WPARAM(wp) == XBUTTON1) ? 3 : 4;
        emit_button(b, msg == WM_XBUTTONDOWN);
        return TRUE;
    }

    case WM_MOUSEWHEEL: {
        int notches;
        W.wheel_accum += GET_WHEEL_DELTA_WPARAM(wp);
        notches = W.wheel_accum / WHEEL_DELTA;
        if (notches != 0) {
            Event e;
            W.wheel_accum -= notches * WHEEL_DELTA;
            memset(&e, 0, sizeof e);
            e.type = EV_MOUSE_WHEEL;
            e.wheel = notches;
            e.x = W.mouse_x; e.y = W.mouse_y;
            e.focused = W.focused;
            push_event(&e);
        }
        return 0;
    }

    case WM_INPUT: {
        RAWINPUT raw;
        UINT size = sizeof raw;
        if (W.grabbed && W.focused &&
            GetRawInputData((HRAWINPUT)lp, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            raw.header.dwType == RIM_TYPEMOUSE) {
            if (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) {
                /* Remote desktop, virtual machines and tablets report where the pointer is rather than how far it
                 * moved, so the delta is the difference between consecutive reports. plat_mouse_delta pulls the
                 * cursor back to the middle of the window before it reaches an edge, which keeps the pointer from
                 * running out of screen part way through a turn; that warp shows up here as one large jump, so
                 * steps bigger than a quarter of the screen re-baseline instead of turning the view. */
                int vd = (raw.data.mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
                int sw = GetSystemMetrics(vd ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
                int sh = GetSystemMetrics(vd ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
                long ax = (long)((double)raw.data.mouse.lLastX / 65535.0 * sw);
                long ay = (long)((double)raw.data.mouse.lLastY / 65535.0 * sh);
                if (W.have_abs) {
                    long dx = ax - W.last_abs_x, dy = ay - W.last_abs_y;
                    if (labs(dx) < sw / 4 && labs(dy) < sh / 4) { W.raw_dx += dx; W.raw_dy += dy; }
                }
                W.last_abs_x = ax;
                W.last_abs_y = ay;
                W.have_abs = 1;
                W.abs_device = 1;
            } else {
                W.abs_device = 0;
                W.raw_dx += raw.data.mouse.lLastX;
                W.raw_dy += raw.data.mouse.lLastY;
            }
        }
        break;   /* DefWindowProc performs cleanup for WM_INPUT */
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------- init */

static WCHAR *utf8_to_wide(const char *s) {
    int n;
    WCHAR *w;
    if (!s) s = "";
    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) { w = xmalloc(sizeof(WCHAR)); w[0] = 0; return w; }
    w = xmalloc((size_t)n * sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

typedef const char *(WINAPI *WglExtStringARB)(HDC);
typedef const char *(WINAPI *WglExtStringEXT)(void);

static int has_ext(const char *list, const char *name) {
    size_t n = strlen(name);
    const char *p = list;
    if (!list) return 0;
    while ((p = strstr(p, name)) != NULL) {
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0)) return 1;
        p += n;
    }
    return 0;
}

static int valid_proc(PROC p) {
    intptr_t v = (intptr_t)p;
    return !(v == 0 || v == 1 || v == 2 || v == 3 || v == -1);
}

static void lookup_swap_interval(void) {
    const char *exts = NULL;
    PROC p = wglGetProcAddress("wglGetExtensionsStringARB");
    int ext_known = 0;
    if (valid_proc(p)) {
        exts = ((WglExtStringARB)(void *)p)(W.hdc);
    } else {
        p = wglGetProcAddress("wglGetExtensionsStringEXT");
        if (valid_proc(p)) exts = ((WglExtStringEXT)(void *)p)();
    }
    if (exts) ext_known = 1;
    if (!ext_known || has_ext(exts, "WGL_EXT_swap_control")) {
        p = wglGetProcAddress("wglSwapIntervalEXT");
        if (valid_proc(p)) W.swap_interval = (int (WINAPI *)(int))(void *)p;
    }
    if (!W.swap_interval) log_warn("platform: WGL_EXT_swap_control unavailable, vsync cannot be changed");
}

/* ---- window icon ---- */

/* A 32-bit icon from straight RGBA8 rows, top row first. The AND mask is all zero: with an alpha channel Windows
 * composites by alpha and ignores it, but it must exist. */
static HICON icon_from_rgba(const uint8_t *px, int w, int h) {
    BITMAPV5HEADER bi;
    ICONINFO ii;
    HBITMAP color, mask;
    HICON icon;
    void *bits = NULL;
    uint8_t *dst, *zero;
    HDC dc;
    int i, mask_stride = ((w + 15) / 16) * 2;

    memset(&bi, 0, sizeof bi);
    bi.bV5Size = sizeof bi;
    bi.bV5Width = w;
    bi.bV5Height = -h;                      /* top-down, like the PNG */
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    dc = GetDC(NULL);
    color = CreateDIBSection(dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!color || !bits) return NULL;
    dst = (uint8_t *)bits;
    for (i = 0; i < w * h; i++) {            /* RGBA -> BGRA */
        dst[i * 4 + 0] = px[i * 4 + 2];
        dst[i * 4 + 1] = px[i * 4 + 1];
        dst[i * 4 + 2] = px[i * 4 + 0];
        dst[i * 4 + 3] = px[i * 4 + 3];
    }
    zero = (uint8_t *)calloc((size_t)mask_stride * h, 1);
    mask = zero ? CreateBitmap(w, h, 1, 1, zero) : NULL;
    free(zero);
    if (!mask) { DeleteObject(color); return NULL; }
    memset(&ii, 0, sizeof ii);
    ii.fIcon = TRUE;
    ii.hbmMask = mask;
    ii.hbmColor = color;
    icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

/* One of vanilla's window icons, decoded from the asset index; NULL when it is missing or not size x size. */
static HICON icon_from_asset(const char *key, int size) {
    size_t len = 0;
    int w = 0, h = 0;
    HICON icon = NULL;
    uint8_t *data = assets_load_index_object(key, &len);
    uint8_t *px = data ? png_decode(data, len, &w, &h) : NULL;
    if (px && w == size && h == size) icon = icon_from_rgba(px, w, h);
    free(px);
    free(data);
    return icon;
}

/* Minecraft.setWindowIcon: Display.setIcon with icons/icon_16x16.png and icons/icon_32x32.png from the default
 * resource pack's asset index, which LWJGL hands to Windows as the small (title bar) and big (taskbar, Alt+Tab)
 * icons. Vanilla leaves the default icon when either file is missing; here the executable's own icon resource (id 1,
 * src/slopcraft.rc, made from the same PNGs at build time) comes first, then the stock application icon. */
static void load_window_icons(void) {
    HICON big = icon_from_asset("icons/icon_32x32.png", 32);
    HICON small = icon_from_asset("icons/icon_16x16.png", 16);
    if (!big || !small) {
        if (big) DestroyIcon(big);
        if (small) DestroyIcon(small);
        big = (HICON)LoadImageW(W.inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
        small = (HICON)LoadImageW(W.inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
        if (!big || !small) {
            if (big) DestroyIcon(big);
            if (small) DestroyIcon(small);
            big = small = NULL;
            log_info("platform: no window icon (icons/icon_16x16.png and icon_32x32.png are not in the asset index)");
        }
    }
    W.icon_big = big;
    W.icon_small = small;
}

static void free_window_icons(void) {
    if (W.icon_big) { DestroyIcon(W.icon_big); W.icon_big = NULL; }
    if (W.icon_small) { DestroyIcon(W.icon_small); W.icon_small = NULL; }
}

int plat_init(const char *title, int width, int height) {
    WNDCLASSEXW wc;
    PIXELFORMATDESCRIPTOR pfd;
    RECT r;
    DWORD style = W_no_show ? (WS_OVERLAPPEDWINDOW & ~WS_VISIBLE) : WS_OVERLAPPEDWINDOW;
    DWORD exstyle = W_no_show ? (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE) : WS_EX_APPWINDOW;
    WCHAR *wtitle;
    int fmt, x, y, ww, wh;
    RAWINPUTDEVICE rid;

    memset(&W, 0, sizeof W);
    if (width <= 0) width = 854;
    if (height <= 0) height = 480;

    SetProcessDPIAware();
    if (timeBeginPeriod(1) == TIMERR_NOERROR) W.timer_period_set = 1;
    plat_time();   /* establish the time base */

    W.inst = GetModuleHandleW(NULL);
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = W.inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    load_window_icons();
    wc.hIcon = W.icon_big ? W.icon_big : LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hIconSm = W.icon_small;
    wc.lpszClassName = CLASS_NAME;
    if (!RegisterClassExW(&wc)) {
        log_warn("platform: RegisterClassEx failed (%lu)", (unsigned long)GetLastError());
        free_window_icons();
        return 0;
    }

    r.left = 0; r.top = 0; r.right = width; r.bottom = height;
    AdjustWindowRectEx(&r, style, FALSE, exstyle);
    ww = r.right - r.left;
    wh = r.bottom - r.top;
    x = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    y = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;

    wtitle = utf8_to_wide(title);
    W.hwnd = CreateWindowExW(exstyle, CLASS_NAME, wtitle, style, x, y, ww, wh, NULL, NULL, W.inst, NULL);
    free(wtitle);
    if (!W.hwnd) {
        log_warn("platform: CreateWindowEx failed (%lu)", (unsigned long)GetLastError());
        UnregisterClassW(CLASS_NAME, W.inst);
        free_window_icons();
        return 0;
    }
    W.hdc = GetDC(W.hwnd);
    if (W.icon_big) {                       /* the class icons cover this too; WM_SETICON is what LWJGL sends */
        SendMessageW(W.hwnd, WM_SETICON, ICON_BIG, (LPARAM)W.icon_big);
        SendMessageW(W.hwnd, WM_SETICON, ICON_SMALL, (LPARAM)W.icon_small);
    }

    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.cDepthBits = 24;
    pfd.cStencilBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    fmt = ChoosePixelFormat(W.hdc, &pfd);
    if (!fmt || !SetPixelFormat(W.hdc, fmt, &pfd)) {
        log_warn("platform: pixel format selection failed (%lu)", (unsigned long)GetLastError());
        plat_shutdown();
        return 0;
    }
    DescribePixelFormat(W.hdc, fmt, sizeof pfd, &pfd);
    W.glrc = wglCreateContext(W.hdc);
    if (!W.glrc || !wglMakeCurrent(W.hdc, W.glrc)) {
        log_warn("platform: failed to create OpenGL context (%lu)", (unsigned long)GetLastError());
        plat_shutdown();
        return 0;
    }
    log_info("platform: pixel format %d: color %d, alpha %d, depth %d, stencil %d",
             fmt, pfd.cColorBits, pfd.cAlphaBits, pfd.cDepthBits, pfd.cStencilBits);
    if (pfd.dwFlags & PFD_GENERIC_FORMAT)
        log_warn("platform: using the generic (software) OpenGL implementation");

    lookup_swap_interval();

    /* raw mouse input for grabbed mouse look; --no-show never grabs, so it never asks for it either */
    if (!W_no_show) {
        rid.usUsagePage = HID_USAGE_PAGE_GENERIC;
        rid.usUsage = HID_USAGE_GENERIC_MOUSE;
        rid.dwFlags = 0;
        rid.hwndTarget = W.hwnd;
        if (!RegisterRawInputDevices(&rid, 1, sizeof rid))
            log_warn("platform: RegisterRawInputDevices failed (%lu)", (unsigned long)GetLastError());
    }

    GetClientRect(W.hwnd, &r);
    W.width = r.right - r.left;
    W.height = r.bottom - r.top;

    if (W_no_show) {
        /* Never shown, never fronted, never focused. The client still believes it has focus so that a scripted
         * run behaves exactly as an on-screen one does - it is the window manager that is being kept out of it,
         * not the game. */
        log_info("platform: --no-show: the window is created but never displayed or focused");
        set_focus(1);
        return 1;
    }
    ShowWindow(W.hwnd, SW_SHOW);
    UpdateWindow(W.hwnd);
    SetForegroundWindow(W.hwnd);
    SetFocus(W.hwnd);
    if (GetFocus() == W.hwnd && !W.focused) set_focus(1);
    return 1;
}

void plat_shutdown(void) {
    if (W.clip_active) { ClipCursor(NULL); W.clip_active = 0; }
    if (W.hwnd) {
        RAWINPUTDEVICE rid;
        rid.usUsagePage = HID_USAGE_PAGE_GENERIC;
        rid.usUsage = HID_USAGE_GENERIC_MOUSE;
        rid.dwFlags = RIDEV_REMOVE;
        rid.hwndTarget = NULL;
        RegisterRawInputDevices(&rid, 1, sizeof rid);
    }
    if (W.glrc) {
        wglMakeCurrent(NULL, NULL);
        wglDeleteContext(W.glrc);
        W.glrc = NULL;
    }
    if (W.hdc && W.hwnd) { ReleaseDC(W.hwnd, W.hdc); W.hdc = NULL; }
    if (W.hwnd) { DestroyWindow(W.hwnd); W.hwnd = NULL; }
    if (W.inst) { UnregisterClassW(CLASS_NAME, W.inst); W.inst = NULL; }
    free_window_icons();
    if (W.timer_period_set) { timeEndPeriod(1); W.timer_period_set = 0; }
    free(W.clip_buf);
    W.clip_buf = NULL;
    W.clip_cap = 0;
}

/* ----------------------------------------------------------------- events */

static void pump_messages(void) {
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            Event e;
            memset(&e, 0, sizeof e);
            e.type = EV_CLOSE;
            push_event(&e);
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (W.focused) {
        /* With both Shift keys held, releasing one produces no event: poll the real state. */
        if (W.keys[KEY_LSHIFT] && !(GetAsyncKeyState(VK_LSHIFT) & 0x8000)) emit_key(KEY_LSHIFT, 0, 0);
        if (W.keys[KEY_RSHIFT] && !(GetAsyncKeyState(VK_RSHIFT) & 0x8000)) emit_key(KEY_RSHIFT, 0, 0);
        recenter_cursor();
    }
}

/* Injected input belongs to the headless build (platform_headless.c). Here there is a real keyboard and a real
 * pointer to read, and mixing synthetic events into their state would only make the two disagree. */
void plat_inject_event(const Event *e) { (void)e; }
void plat_inject_mouse(int x, int y, int dx, int dy) { (void)x; (void)y; (void)dx; (void)dy; }

int plat_poll_event(Event *ev) {
    if (W.q_count == 0 && !W.pumped) {
        pump_messages();
        W.pumped = 1;
    }
    if (W.q_count == 0) {
        W.pumped = 0;   /* next poll cycle pumps again */
        return 0;
    }
    *ev = W.queue[W.q_head];
    W.q_head = (W.q_head + 1) % EVQ_SIZE;
    W.q_count--;
    return 1;
}

void plat_swap_buffers(void) {
    if (W.hdc) SwapBuffers(W.hdc);
}

void plat_get_size(int *w, int *h) {
    if (w) *w = W.width;
    if (h) *h = W.height;
}

void plat_set_vsync(int on) {
    if (W.swap_interval) W.swap_interval(on ? 1 : 0);
}

/* An OpenGL entry point above 1.1. wglGetProcAddress only resolves extension functions, so fall back to the
 * opengl32 export table for anything that is actually part of the 1.1 DLL. */
void *plat_gl_proc(const char *name) {
    PROC p = wglGetProcAddress(name);
    if (valid_proc(p)) return (void *)p;
    HMODULE m = GetModuleHandleA("opengl32.dll");
    return m ? (void *)GetProcAddress(m, name) : NULL;
}

void plat_set_fullscreen(int on) {
    on = on ? 1 : 0;
    if (!W.hwnd || on == W.fullscreen) return;
    if (on) {
        MONITORINFO mi;
        HMONITOR mon = MonitorFromWindow(W.hwnd, MONITOR_DEFAULTTONEAREST);
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        W.saved_placement.length = sizeof W.saved_placement;
        if (!GetWindowPlacement(W.hwnd, &W.saved_placement) || !GetMonitorInfoW(mon, &mi)) return;
        W.saved_style = GetWindowLongW(W.hwnd, GWL_STYLE);
        W.saved_exstyle = GetWindowLongW(W.hwnd, GWL_EXSTYLE);
        SetWindowLongW(W.hwnd, GWL_STYLE, (W.saved_style & ~(LONG)WS_OVERLAPPEDWINDOW) | (LONG)WS_POPUP);
        SetWindowPos(W.hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        W.fullscreen = 1;
    } else {
        SetWindowLongW(W.hwnd, GWL_STYLE, W.saved_style);
        SetWindowLongW(W.hwnd, GWL_EXSTYLE, W.saved_exstyle);
        SetWindowPlacement(W.hwnd, &W.saved_placement);
        SetWindowPos(W.hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        W.fullscreen = 0;
    }
    apply_clip();
    recenter_cursor();
}

int plat_key_down(int key) {
    return (key > 0 && key < KEY_COUNT) ? W.keys[key] : 0;
}

int plat_mouse_down(int button) {
    return (button >= 0 && button < MOUSE_BUTTONS) ? W.buttons[button] : 0;
}

void plat_get_mouse(int *x, int *y) {
    if (x) *x = W.mouse_x;
    if (y) *y = W.mouse_y;
}

void plat_set_mouse(int x, int y) {   /* [fgmisc] Mouse.setCursorPosition (platform.h) */
    W.mouse_x = x;
    W.mouse_y = y;
    if (W_no_show || !W.hwnd || W.grabbed) return;
    POINT p = {x, y};
    ClientToScreen(W.hwnd, &p);
    SetCursorPos(p.x, p.y);
}

void plat_grab_mouse(int grab) {
    grab = grab ? 1 : 0;
    if (W_no_show) return;      /* an off-screen window must not take the cursor away from the desktop */
    if (!W.hwnd || grab == W.grabbed) return;
    W.grabbed = grab;
    W.raw_dx = W.raw_dy = 0;
    W.have_abs = 0;
    if (grab) {
        if (W.focused) SetCursor(NULL);
        recenter_cursor();
    } else {
        POINT p;
        SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
        if (GetCursorPos(&p) && ScreenToClient(W.hwnd, &p)) { W.mouse_x = p.x; W.mouse_y = p.y; }
    }
    apply_clip();
}

void plat_mouse_delta(int *dx, int *dy) {
    if (W.grabbed && W.focused) {
        /* An absolute-position device (remote desktop, a VM, a tablet) can only travel as far as the screen, so a
         * long turn runs out of room: the view stops part way and will not tilt all the way up. Pull the cursor
         * back to the middle of the window once it leaves the central half, well before the clip rectangle stops
         * it, so there is always at least a quarter of the window of travel left in every direction. The deltas
         * themselves still come from the raw stream in WM_INPUT, which ignores the resulting jump. */
        if (W.abs_device) {
            POINT p;
            int mx = W.width / 4, my = W.height / 4;
            if (GetCursorPos(&p) && ScreenToClient(W.hwnd, &p) &&
                (p.x < mx || p.x > W.width - mx || p.y < my || p.y > W.height - my))
                recenter_cursor();
        }
        if (dx) *dx = (int)W.raw_dx;
        if (dy) *dy = (int)W.raw_dy;
    } else {
        if (dx) *dx = 0;
        if (dy) *dy = 0;
    }
    W.raw_dx = W.raw_dy = 0;
}

double plat_time(void) {
    LARGE_INTEGER now;
    if (qpc_freq.QuadPart == 0) {
        QueryPerformanceFrequency(&qpc_freq);
        QueryPerformanceCounter(&qpc_start);
    }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - qpc_start.QuadPart) / (double)qpc_freq.QuadPart;
}

void plat_sleep_ms(int ms) {
    Sleep(ms > 0 ? (DWORD)ms : 0);
}

/* -------------------------------------------------------------- a GL thread of its own (platform.h) */

struct PlatGLThread {
    HANDLE thread;
    HGLRC rc;
    CRITICAL_SECTION lock;
    void (*fn)(PlatGLThread *t, void *arg);
    void *arg;
    HDC dc;               /* the window's DC as the thread got it (CS_OWNDC: the same one) */
};

static DWORD WINAPI gl_thread_main(LPVOID p) {
    PlatGLThread *t = (PlatGLThread *)p;
    t->dc = GetDC(W.hwnd);
    if (t->dc && wglMakeCurrent(t->dc, t->rc)) {
        t->fn(t, t->arg);
        wglMakeCurrent(NULL, NULL);       /* flushes what it drew */
    } else {
        log_warn("platform: the GL thread could not make its context current (%lu)", (unsigned long)GetLastError());
    }
    if (t->dc) ReleaseDC(W.hwnd, t->dc);
    return 0;
}

PlatGLThread *plat_gl_thread_start(void (*fn)(PlatGLThread *t, void *arg), void *arg) {
    if (!W.hwnd || !W.hdc || !fn) return NULL;
    /* the window's pixel format is set once, so a context made against its DC is one the thread can use there */
    HGLRC rc = wglCreateContext(W.hdc);
    if (!rc) {
        log_warn("platform: no second GL context for the window (%lu)", (unsigned long)GetLastError());
        return NULL;
    }
    PlatGLThread *t = (PlatGLThread *)xcalloc(1, sizeof *t);
    t->rc = rc;
    t->fn = fn;
    t->arg = arg;
    InitializeCriticalSection(&t->lock);
    t->thread = CreateThread(NULL, 0, gl_thread_main, t, 0, NULL);
    if (!t->thread) {
        DeleteCriticalSection(&t->lock);
        wglDeleteContext(rc);
        free(t);
        return NULL;
    }
    return t;
}

void plat_gl_thread_size(PlatGLThread *t, int *w, int *h) {
    RECT r;
    (void)t;
    if (W.hwnd && GetClientRect(W.hwnd, &r)) {
        *w = r.right - r.left;
        *h = r.bottom - r.top;
    } else {
        *w = W.width;
        *h = W.height;
    }
}

void plat_gl_thread_swap(PlatGLThread *t) { if (t && t->dc) SwapBuffers(t->dc); }
void plat_gl_thread_lock(PlatGLThread *t) { if (t) EnterCriticalSection(&t->lock); }
void plat_gl_thread_unlock(PlatGLThread *t) { if (t) LeaveCriticalSection(&t->lock); }

void plat_gl_thread_join(PlatGLThread *t) {
    if (!t) return;
    WaitForSingleObject(t->thread, INFINITE);
    CloseHandle(t->thread);
    wglDeleteContext(t->rc);
    DeleteCriticalSection(&t->lock);
    free(t);
}

/* -------------------------------------------------------------- clipboard */

static int open_clipboard(void) {
    int i;
    for (i = 0; i < 10; i++) {
        if (OpenClipboard(W.hwnd)) return 1;
        Sleep(2);
    }
    return 0;
}

const char *plat_clipboard_get(void) {
    HANDLE h;
    const WCHAR *ws;
    int n;
    if (!W.clip_buf) { W.clip_cap = 1; W.clip_buf = xmalloc(1); }
    W.clip_buf[0] = 0;
    if (!open_clipboard()) return W.clip_buf;
    h = GetClipboardData(CF_UNICODETEXT);
    if (h && (ws = (const WCHAR *)GlobalLock(h)) != NULL) {
        n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
        if (n > 0) {
            char *src, *dst;
            if ((size_t)n > W.clip_cap) {
                W.clip_buf = xrealloc(W.clip_buf, (size_t)n);
                W.clip_cap = (size_t)n;
            }
            WideCharToMultiByte(CP_UTF8, 0, ws, -1, W.clip_buf, n, NULL, NULL);
            /* CRLF -> LF */
            for (src = dst = W.clip_buf; *src; src++)
                if (!(src[0] == '\r' && src[1] == '\n')) *dst++ = *src;
            *dst = 0;
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
    return W.clip_buf;
}

void plat_clipboard_set(const char *utf8) {
    WCHAR *wide, *out;
    HGLOBAL mem;
    size_t len, lf = 0, i, j;
    if (!utf8) utf8 = "";
    wide = utf8_to_wide(utf8);
    len = wcslen(wide);
    for (i = 0; i < len; i++)
        if (wide[i] == L'\n' && (i == 0 || wide[i - 1] != L'\r')) lf++;
    mem = GlobalAlloc(GMEM_MOVEABLE, (len + lf + 1) * sizeof(WCHAR));
    if (!mem) { free(wide); return; }
    out = (WCHAR *)GlobalLock(mem);
    if (!out) { GlobalFree(mem); free(wide); return; }
    for (i = j = 0; i < len; i++) {           /* LF -> CRLF */
        if (wide[i] == L'\n' && (i == 0 || wide[i - 1] != L'\r')) out[j++] = L'\r';
        out[j++] = wide[i];
    }
    out[j] = 0;
    GlobalUnlock(mem);
    free(wide);
    if (!open_clipboard()) { GlobalFree(mem); return; }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    CloseClipboard();
}

/* "scheme:" in the RFC 3986 sense, and at least two characters so a drive letter ("C:\...") is not one */
static int has_url_scheme(const char *s) {
    const char *p = s;
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) return 0;
    for (p++; (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '+' || *p == '.' || *p == '-'; p++) {}
    return *p == ':' && p - s > 1;
}

/* OpenGlHelper.openFile ("cmd.exe /C start") / Desktop.browse: ShellExecuteA with the "open" verb. shell32 is loaded on
 * first use, so neither the game nor the tests have to link it. */
int plat_open_url(const char *target) {
    typedef HINSTANCE (WINAPI *ShellExecuteAFn)(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT);
    static ShellExecuteAFn shell_execute;
    char full[MAX_PATH * 2];
    if (!target || !*target) return 0;
    /* OpenGlHelper.openFile starts from file.getAbsolutePath(). The callers hand us paths like
     * "./1.12.2/resourcepacks", and the shell opens neither a relative nor a forward-slashed one: make it absolute
     * and native first. Anything carrying a URL scheme (http:, https:, mailto:) goes through untouched. */
    if (!has_url_scheme(target) && _fullpath(full, target, sizeof full)) {
        for (char *q = full; *q; q++) if (*q == '/') *q = '\\';
        target = full;
    }
    if (!shell_execute) {
        HMODULE m = LoadLibraryA("shell32.dll");
        FARPROC p = m ? GetProcAddress(m, "ShellExecuteA") : NULL;
        if (p) shell_execute = (ShellExecuteAFn)(void *)p;
    }
    if (!shell_execute) { log_warn("platform: ShellExecuteA unavailable, cannot open %s", target); return 0; }
    INT_PTR r = (INT_PTR)shell_execute(NULL, "open", target, NULL, NULL, SW_SHOWNORMAL);
    if (r <= 32) { log_warn("platform: could not open %s (error %d)", target, (int)r); return 0; }
    return 1;
}
