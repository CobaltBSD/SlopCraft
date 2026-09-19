/* test_platform.c - interactive smoke test for the platform layer.
 * Spinning triangle; prints events; G toggles mouse grab, F11 fullscreen, V vsync; Escape/close exits.
 * --frames N exits automatically after N frames (for unattended runs). */
#ifdef _WIN32
#include <windows.h>
#endif
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"

static const char *ev_name(EventType t) {
    switch (t) {
    case EV_KEY_DOWN: return "KEY_DOWN";
    case EV_KEY_UP: return "KEY_UP";
    case EV_CHAR: return "CHAR";
    case EV_MOUSE_DOWN: return "MOUSE_DOWN";
    case EV_MOUSE_UP: return "MOUSE_UP";
    case EV_MOUSE_WHEEL: return "WHEEL";
    case EV_RESIZE: return "RESIZE";
    case EV_FOCUS: return "FOCUS";
    case EV_CLOSE: return "CLOSE";
    default: return "NONE";
    }
}

static const char *gl_str(GLenum e) {
    const GLubyte *s = glGetString(e);
    return s ? (const char *)s : "(null)";
}

int main(int argc, char **argv) {
    long max_frames = -1;
    long frame = 0;
    int running = 1, grab = 0, fullscreen = 0, vsync = 1;
    int i, w, h;
    double t0, last_report;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = strtol(argv[++i], NULL, 10);
    }

    if (!plat_init("SlopCraft platform test", 854, 480)) {
        fprintf(stderr, "plat_init failed\n");
        return 1;
    }
    printf("GL_VENDOR:   %s\n", gl_str(GL_VENDOR));
    printf("GL_RENDERER: %s\n", gl_str(GL_RENDERER));
    printf("GL_VERSION:  %s\n", gl_str(GL_VERSION));
    plat_get_size(&w, &h);
    printf("window size: %dx%d\n", w, h);
    fflush(stdout);
    plat_set_vsync(vsync);

    t0 = plat_time();
    last_report = t0;
    while (running) {
        Event ev;
        int dx, dy, mx, my;
        double t;

        while (plat_poll_event(&ev)) {
            switch (ev.type) {
            case EV_KEY_DOWN: case EV_KEY_UP:
                printf("%s key=%d repeat=%d\n", ev_name(ev.type), ev.key, ev.repeat);
                if (ev.type == EV_KEY_DOWN && !ev.repeat) {
                    if (ev.key == KEY_ESCAPE) running = 0;
                    else if (ev.key == KEY_G) { grab = !grab; plat_grab_mouse(grab); printf("grab=%d\n", grab); }
                    else if (ev.key == KEY_F11) { fullscreen = !fullscreen; plat_set_fullscreen(fullscreen); printf("fullscreen=%d\n", fullscreen); }
                    else if (ev.key == KEY_V) { vsync = !vsync; plat_set_vsync(vsync); printf("vsync=%d\n", vsync); }
                }
                break;
            case EV_CHAR:
                printf("CHAR U+%04X\n", (unsigned)ev.chr);
                break;
            case EV_MOUSE_DOWN: case EV_MOUSE_UP:
                printf("%s button=%d at %d,%d\n", ev_name(ev.type), ev.key, ev.x, ev.y);
                break;
            case EV_MOUSE_WHEEL:
                printf("WHEEL %d\n", ev.wheel);
                break;
            case EV_RESIZE:
                printf("RESIZE %dx%d\n", ev.x, ev.y);
                break;
            case EV_FOCUS:
                printf("FOCUS %d\n", ev.focused);
                break;
            case EV_CLOSE:
                printf("CLOSE\n");
                running = 0;
                break;
            default:
                break;
            }
        }
        plat_mouse_delta(&dx, &dy);
        if (dx || dy) printf("delta %d,%d\n", dx, dy);
        fflush(stdout);

        t = plat_time();
        plat_get_size(&w, &h);
        glViewport(0, 0, w > 0 ? w : 1, h > 0 ? h : 1);
        glClearColor(0.1f, 0.12f, 0.18f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        if (w > 0 && h > 0) glOrtho(-(double)w / h, (double)w / h, -1, 1, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glRotatef((float)((t - t0) * 90.0), 0, 0, 1);
        glBegin(GL_TRIANGLES);
        glColor3f(1, 0, 0); glVertex2f(0.0f, 0.8f);
        glColor3f(0, 1, 0); glVertex2f(-0.7f, -0.5f);
        glColor3f(0, 0, 1); glVertex2f(0.7f, -0.5f);
        glEnd();

        /* mouse cursor marker when not grabbed */
        if (!grab && w > 0 && h > 0) {
            plat_get_mouse(&mx, &my);
            glLoadIdentity();
            glMatrixMode(GL_PROJECTION);
            glLoadIdentity();
            glOrtho(0, w, h, 0, -1, 1);
            glPointSize(6.0f);
            glBegin(GL_POINTS);
            glColor3f(1, 1, (float)plat_mouse_down(MOUSE_LEFT));
            glVertex2i(mx, my);
            glEnd();
        }
        plat_swap_buffers();

        frame++;
        if (t - last_report >= 1.0) {
            last_report = t;
            printf("frame %ld, t=%.2f\n", frame, t - t0);
        }
        if (max_frames >= 0 && frame >= max_frames) running = 0;
        if (!vsync) plat_sleep_ms(1);
    }
    printf("exiting after %ld frames, %.2fs\n", frame, plat_time() - t0);
    plat_shutdown();
    return 0;
}
