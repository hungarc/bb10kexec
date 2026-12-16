// BlackBerry 10 (OS 10.3.x) assistive bubble overlay: volume + brightness.
// Pure libscreen + software rasterizer. No Qt, no Cascades, no STL.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <limits.h>
#include <time.h>

#include <screen/screen.h>
#ifndef NO_AUDIO_MANAGER
#include <audio/audio_manager_volume.h>
#endif

#include "bubble_icon.h"

// ----------------------------------------------------------------- constants
// Default to the Passport's panel; detect_screen_size() overwrites this at
// startup so the same binary also runs on the square 720x720 Q10/Q20 panel.
static int SCREEN_W = 1440;
static int SCREEN_H = 1440;
static const int BUB = BUBBLE_ICON_SIZE;      // 116
static const int EDGE_MARGIN = 10;
static const int PANEL_W = 640;
static const int PANEL_H = 320;
static const int PANEL_MARGIN = 20;
static const int DRAG_THRESHOLD = 12;

// Panel layout (window-relative)
static const int BAR_X = 110;
static const int BAR_W = 420;
static const int VOL_Y0 = 40,  VOL_Y1 = 130, VOL_CY = 85;
static const int BRI_Y0 = 150, BRI_Y1 = 240, BRI_CY = 195;
static const int BTN_Y0 = 255, BTN_Y1 = 305;
static const int BTN_GAP = 20, BTN_W = 180;
static const int BTN_COLLAPSE_X0 = 30,  BTN_COLLAPSE_X1 = BTN_COLLAPSE_X0 + BTN_W;            // 30-210
static const int BTN_SHOT_X0     = BTN_COLLAPSE_X1 + BTN_GAP, BTN_SHOT_X1 = BTN_SHOT_X0 + BTN_W;   // 230-410
static const int BTN_QUIT_X0     = BTN_SHOT_X1 + BTN_GAP,     BTN_QUIT_X1 = BTN_QUIT_X0 + BTN_W;   // 430-610
static const int BRI_MIN = 5;

// ----------------------------------------------------------------- state
enum Mode { MODE_BUBBLE, MODE_PANEL };
enum Zone { Z_NONE, Z_VOL, Z_BRI, Z_BTN, Z_SHOT, Z_QUIT };

static volatile sig_atomic_t g_run = 1;
static screen_context_t g_ctx;
static screen_window_t g_win;
static screen_buffer_t g_bufs[2];
static int g_cur = 0;
static int g_ww = 0, g_wh = 0;          // current window size
static Mode g_mode = MODE_BUBBLE;
static int g_bx = 0, g_by = 0;          // bubble position (top-left)
static int g_vol = 50, g_bri = 50;      // percent

static void on_signal(int) { g_run = 0; }

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ----------------------------------------------------------------- Root v4 self-elevation
// On a Balika011-rooted BB10, the sandboxed launch runs as the unprivileged app user.
// PPS writes to /pps/services/display and /pps/services/audio need root on these devices,
// so an unprivileged instance re-launches itself through su and exits immediately: the
// launcher then has nothing left to show, so no black placeholder window appears.
static const char *PID_LOCK = "/tmp/bb10_assistive.pid";
static volatile sig_atomic_t g_wake = 0;
static void on_usr1(int) { g_wake = 1; }

// QNX gives the running executable's path as text read from /proc/self/exefile
// (unlike Linux's /proc/self/exe symlink, this is a plain file, not a link).
static bool read_self_exe(char *buf, size_t cap) {
    int fd = open("/proc/self/exefile", O_RDONLY);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) return false;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) n--;
    buf[n] = 0;
    return n > 0;
}

// Re-exec self as root via su, passing --daemon, then exit this (unprivileged) process.
// Never returns.
static void elevate_and_exit() {
    char exe[PATH_MAX];
    if (!read_self_exe(exe, sizeof exe)) _exit(1);

    static const char *su_paths[] = {"/bin/su", "/usr/bin/su", 0};
    for (int i = 0; su_paths[i]; i++) {
        if (access(su_paths[i], X_OK) != 0) continue;
        char cmd[PATH_MAX + 32];
        snprintf(cmd, sizeof cmd, "%s --daemon &", exe);
        pid_t pid = fork();
        if (pid == 0) {
            execl(su_paths[i], su_paths[i], "-c", cmd, (char *)NULL);
            _exit(127);
        } else if (pid > 0) {
            int status = 0;
            waitpid(pid, &status, 0);
        }
        break;
    }
    _exit(0);   // unprivileged launcher instance: exit now, no window ever posted.
}

static pid_t lock_read_pid() {
    FILE *f = fopen(PID_LOCK, "r");
    if (!f) return -1;
    long p = -1;
    if (fscanf(f, "%ld", &p) != 1) p = -1;
    fclose(f);
    return (pid_t)p;
}

static bool lock_pid_alive(pid_t pid) {
    return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM);
}

static void lock_write_self() {
    FILE *f = fopen(PID_LOCK, "w");
    if (!f) return;
    fprintf(f, "%ld\n", (long)getpid());
    fclose(f);
}

static void lock_remove_self() {
    if (lock_read_pid() == getpid()) unlink(PID_LOCK);
}

// ----------------------------------------------------------------- system: brightness / volume
static int write_pps(const char *path, const char *msg) {
    int fd = open(path, O_WRONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    ssize_t n = write(fd, msg, strlen(msg));
    close(fd);
    return n < 0 ? -1 : 0;
}

#ifndef NO_AUDIO_MANAGER
#ifndef BB_AUDIO_DEV
#define BB_AUDIO_DEV AUDIO_DEVICE_DEFAULT
#endif
// Templates accept either float or double signatures of the SDK.
template <typename T>
static int am_get(int (*fn)(audio_manager_device_t, T *), double *out) {
    T v = 0;
    int rc = fn(BB_AUDIO_DEV, &v);
    if (rc == 0) *out = (double)v;
    return rc;
}
template <typename T>
static int am_set(int (*fn)(audio_manager_device_t, T), double v) {
    return fn(BB_AUDIO_DEV, (T)v);
}
#endif

static void set_system_volume(int percent) {
    percent = clampi(percent, 0, 100);
#ifndef NO_AUDIO_MANAGER
    if (am_set(audio_manager_set_output_level, (double)percent) == 0) return;
#endif
    char msg[128];
    snprintf(msg, sizeof msg, "msg::set_output_level\nid::1\ndat::{\"level\":%d}\n", percent);
    write_pps("/pps/services/audio/control", msg);
}

static int get_system_volume() {
#ifndef NO_AUDIO_MANAGER
    double lv = 0;
    if (am_get(audio_manager_get_output_level, &lv) == 0) return clampi((int)(lv + 0.5), 0, 100);
#endif
    return 50;
}

static void set_system_brightness(int percent) {
    percent = clampi(percent, BRI_MIN, 100);
    char msg[64];
    snprintf(msg, sizeof msg, "brightness::%d\n", percent);
    if (write_pps("/pps/services/display/control", msg) != 0)
        write_pps("/pps/system/settings/display", msg);
}

static int get_system_brightness() {
    int fd = open("/pps/services/display/status", O_RDONLY | O_NONBLOCK);
    if (fd < 0) return 50;
    char buf[2048];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 50;
    buf[n] = 0;
    const char *p = strstr(buf, "brightness::");
    if (!p) return 50;
    return clampi(atoi(p + 12), BRI_MIN, 100);
}

// ----------------------------------------------------------------- display size & screenshot
static screen_display_t g_display = 0;

// Overwrites SCREEN_W/SCREEN_H with the real panel size (Passport 1440x1440,
// Q10/Q20 720x720) so one binary runs correctly on either. Falls back to the
// 1440 default above if the query fails.
static void detect_screen_size() {
    int ndisp = 0;
    if (screen_get_context_property_iv(g_ctx, SCREEN_PROPERTY_DISPLAY_COUNT, &ndisp) != 0 || ndisp <= 0) return;
    screen_display_t disp[1] = {0};
    if (screen_get_context_property_pv(g_ctx, SCREEN_PROPERTY_DISPLAYS, (void **)disp) != 0 || !disp[0]) return;
    int size[2] = {0, 0};
    if (screen_get_display_property_iv(disp[0], SCREEN_PROPERTY_SIZE, size) != 0) return;
    if (size[0] <= 0 || size[1] <= 0) return;
    g_display = disp[0];
    SCREEN_W = size[0];
    SCREEN_H = size[1];
}

#ifndef NO_SCREENSHOT
// Minimal uncompressed BMP writer (BGR, bottom-up, no external codec needed).
static bool write_bmp24(const char *path, const uint8_t *rgba, int w, int h) {
    int row = ((w * 3 + 3) / 4) * 4;
    uint32_t data_sz = (uint32_t)row * h, file_sz = 54 + data_sz;
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    memcpy(hdr + 2, &file_sz, 4);
    uint32_t off = 54; memcpy(hdr + 10, &off, 4);
    uint32_t ihsz = 40; memcpy(hdr + 14, &ihsz, 4);
    int32_t W = w, H = h; memcpy(hdr + 18, &W, 4); memcpy(hdr + 22, &H, 4);
    uint16_t planes = 1, bpp = 24; memcpy(hdr + 26, &planes, 2); memcpy(hdr + 28, &bpp, 2);
    memcpy(hdr + 34, &data_sz, 4);
    fwrite(hdr, 1, 54, f);
    uint8_t *line = (uint8_t *)malloc(row);
    memset(line, 0, row);
    for (int y = h - 1; y >= 0; y--) {          // BMP rows are bottom-up
        const uint8_t *src = rgba + (size_t)y * w * 4;
        for (int x = 0; x < w; x++) { line[x * 3] = src[x * 4 + 2]; line[x * 3 + 1] = src[x * 4 + 1]; line[x * 3 + 2] = src[x * 4]; }
        fwrite(line, 1, row, f);
    }
    free(line);
    fclose(f);
    return true;
}

// Root-only direct framebuffer read; requires the elevated (--daemon) process.
// screen_read_display's real signature (confirmed against the 10.3.1 NDK
// headers by a build failure, not guessed) is:
//   int screen_read_display(screen_display_t, screen_buffer_t, int stride, const int *rect, int flags)
// It writes into an existing screen_buffer_t's own memory, so an off-screen
// pixmap buffer has to be created first to hand it one.
static screen_pixmap_t g_shot_pixmap = 0;

static bool ensure_shot_pixmap() {
    if (g_shot_pixmap) return true;
    if (screen_create_pixmap(&g_shot_pixmap, g_ctx) != 0) return false;
    int fmt = SCREEN_FORMAT_RGBA8888;
    int size[2] = {SCREEN_W, SCREEN_H};
    screen_set_pixmap_property_iv(g_shot_pixmap, SCREEN_PROPERTY_FORMAT, &fmt);
    screen_set_pixmap_property_iv(g_shot_pixmap, SCREEN_PROPERTY_BUFFER_SIZE, size);
    if (screen_create_pixmap_buffer(g_shot_pixmap) != 0) { g_shot_pixmap = 0; return false; }
    return true;
}

static void take_screenshot() {
    if (!g_display || !ensure_shot_pixmap()) return;
    screen_buffer_t buf = 0;
    if (screen_get_pixmap_property_pv(g_shot_pixmap, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)&buf) != 0 || !buf) return;
    int rect[4] = {0, 0, SCREEN_W, SCREEN_H};
    if (screen_read_display(g_display, buf, SCREEN_W * 4, rect, 0) != 0) return;
    void *ptr = 0;
    if (screen_get_buffer_property_pv(buf, SCREEN_PROPERTY_POINTER, &ptr) != 0 || !ptr) return;
    char path[160];
    static const char *dirs[] = {"/accounts/1000/shared/photos", "/accounts/1000/shared/misc", "/tmp", 0};
    for (int i = 0; dirs[i]; i++) {
        snprintf(path, sizeof path, "%s/accessibility_shot_%ld.bmp", dirs[i], (long)time(0));
        if (write_bmp24(path, (const uint8_t *)ptr, SCREEN_W, SCREEN_H)) break;
    }
}
#endif

// ----------------------------------------------------------------- pixel helpers
// Buffers are premultiplied RGBA8888 words (A in the top byte).
static uint32_t *g_px = 0;
static int g_stride = 0;      // in pixels
static int g_pw = 0, g_ph = 0;

static inline void blend(int x, int y, int r, int g, int b, int a, float cov) {
    if (x < 0 || y < 0 || x >= g_pw || y >= g_ph) return;
    float sa = (a / 255.0f) * cov;
    if (sa <= 0.0f) return;
    uint32_t d = g_px[y * g_stride + x];
    float da = (float)(d >> 24), db = (float)((d >> 16) & 255), dg = (float)((d >> 8) & 255), dr = (float)(d & 255);
    float inv = 1.0f - sa;
    int oa = (int)(255.0f * sa + da * inv + 0.5f);
    int ob = (int)(b * sa + db * inv + 0.5f);
    int og = (int)(g * sa + dg * inv + 0.5f);
    int orr = (int)(r * sa + dr * inv + 0.5f);
    g_px[y * g_stride + x] = ((uint32_t)clampi(oa, 0, 255) << 24) | ((uint32_t)clampi(ob, 0, 255) << 16) |
                             ((uint32_t)clampi(og, 0, 255) << 8) | (uint32_t)clampi(orr, 0, 255);
}

static void fill_rect(int x0, int y0, int x1, int y1, int r, int g, int b, int a) {
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) blend(x, y, r, g, b, a, 1.0f);
}

static void fill_circle(float cx, float cy, float rad, int r, int g, int b, int a) {
    int x0 = (int)floorf(cx - rad - 1), x1 = (int)ceilf(cx + rad + 1);
    int y0 = (int)floorf(cy - rad - 1), y1 = (int)ceilf(cy + rad + 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
            float cov = clampi((int)((rad + 0.5f - d) * 256), 0, 256) / 256.0f;
            if (cov > 0) blend(x, y, r, g, b, a, cov);
        }
}

static void ring(float cx, float cy, float rad, float th, int r, int g, int b, int a, float ang0, float ang1) {
    int x0 = (int)floorf(cx - rad - th), x1 = (int)ceilf(cx + rad + th);
    int y0 = (int)floorf(cy - rad - th), y1 = (int)ceilf(cy + rad + th);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            float ang = atan2f(dy, dx);
            if (ang < ang0 || ang > ang1) continue;
            float d = fabsf(sqrtf(dx * dx + dy * dy) - rad);
            float cov = clampi((int)((th * 0.5f + 0.5f - d) * 256), 0, 256) / 256.0f;
            if (cov > 0) blend(x, y, r, g, b, a, cov);
        }
}

static void line(float x0, float y0, float x1, float y1, float th, int r, int g, int b, int a) {
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int ax = (int)floorf(fminf(x0, x1) - th), bx = (int)ceilf(fmaxf(x0, x1) + th);
    int ay = (int)floorf(fminf(y0, y1) - th), by = (int)ceilf(fmaxf(y0, y1) + th);
    for (int y = ay; y <= by; y++)
        for (int x = ax; x <= bx; x++) {
            float px = x + 0.5f - x0, py = y + 0.5f - y0;
            float t = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            float ex = px - t * dx, ey = py - t * dy;
            float d = sqrtf(ex * ex + ey * ey);
            float cov = clampi((int)((th * 0.5f + 0.5f - d) * 256), 0, 256) / 256.0f;
            if (cov > 0) blend(x, y, r, g, b, a, cov);
        }
}

// signed distance to rounded rect centred in (w,h), radius rad
static inline float sd_round_rect(float px, float py, float w, float h, float rad) {
    float qx = fabsf(px - w * 0.5f) - (w * 0.5f - rad);
    float qy = fabsf(py - h * 0.5f) - (h * 0.5f - rad);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float inside = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (inside < 0 ? inside : 0) - rad;
}

static void round_rect_stroke_fill(int w, int h, float rad) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            bool corner = (x < (int)rad + 2 || x >= w - (int)rad - 2) && (y < (int)rad + 2 || y >= h - (int)rad - 2);
            bool border = x < 3 || y < 3 || x >= w - 3 || y >= h - 3;
            if (!corner && !border) { blend(x, y, 30, 30, 30, 235, 1.0f); continue; }
            float d = sd_round_rect(x + 0.5f, y + 0.5f, (float)w, (float)h, rad);
            float cov = clampi((int)((0.5f - d) * 256), 0, 256) / 256.0f;     // shape coverage
            if (cov <= 0) continue;
            float b = clampi((int)((2.0f - (-d)) * 256), 0, 256) / 256.0f;    // border weight (2px)
            if (d > -2.0f) {
                float k = b > 1 ? 1 : b;
                int rr = (int)(30 + (120 - 30) * k), gg = rr, bb = rr, aa = (int)(235 + (255 - 235) * k);
                blend(x, y, rr, gg, bb, aa, cov);
            } else blend(x, y, 30, 30, 30, 235, cov);
        }
    }
}

// ----------------------------------------------------------------- 8x8 font (bit7 = left pixel)
struct Glyph { char c; uint8_t r[8]; };
static const Glyph FONT[] = {
    {'0', {0x3C,0x66,0x6E,0x76,0x66,0x66,0x3C,0x00}}, {'1', {0x18,0x38,0x18,0x18,0x18,0x18,0x7E,0x00}},
    {'2', {0x3C,0x66,0x06,0x0C,0x18,0x30,0x7E,0x00}}, {'3', {0x3C,0x66,0x06,0x1C,0x06,0x66,0x3C,0x00}},
    {'4', {0x0C,0x1C,0x3C,0x6C,0x7E,0x0C,0x0C,0x00}}, {'5', {0x7E,0x60,0x7C,0x06,0x06,0x66,0x3C,0x00}},
    {'6', {0x1C,0x30,0x60,0x7C,0x66,0x66,0x3C,0x00}}, {'7', {0x7E,0x06,0x0C,0x18,0x30,0x30,0x30,0x00}},
    {'8', {0x3C,0x66,0x66,0x3C,0x66,0x66,0x3C,0x00}}, {'9', {0x3C,0x66,0x66,0x3E,0x06,0x0C,0x38,0x00}},
    {'%', {0x62,0x66,0x0C,0x18,0x30,0x66,0x46,0x00}}, {'[', {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}},
    {']', {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}}, {'V', {0x66,0x66,0x66,0x66,0x66,0x3C,0x18,0x00}},
    {'O', {0x3C,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}}, {'L', {0x60,0x60,0x60,0x60,0x60,0x60,0x7E,0x00}},
    {'B', {0x7C,0x66,0x66,0x7C,0x66,0x66,0x7C,0x00}}, {'R', {0x7C,0x66,0x66,0x7C,0x78,0x6C,0x66,0x00}},
    {'I', {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}}, {'T', {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}},
    {'H', {0x66,0x66,0x66,0x7E,0x66,0x66,0x66,0x00}}, {'U', {0x66,0x66,0x66,0x66,0x66,0x66,0x3C,0x00}},
    {'G', {0x3C,0x66,0x60,0x6E,0x66,0x66,0x3C,0x00}}, {'N', {0x66,0x76,0x7E,0x7E,0x6E,0x66,0x66,0x00}},
    {'C', {0x3C,0x66,0x60,0x60,0x60,0x66,0x3C,0x00}}, {'P', {0x7C,0x66,0x66,0x7C,0x60,0x60,0x60,0x00}},
    {'A', {0x18,0x3C,0x66,0x66,0x7E,0x66,0x66,0x00}},
};

static void draw_text(int x, int y, const char *s, int scale, int r, int g, int b, int a) {
    for (; *s; s++, x += 8 * scale) {
        const Glyph *gl = 0;
        for (unsigned i = 0; i < sizeof FONT / sizeof FONT[0]; i++)
            if (FONT[i].c == *s) { gl = &FONT[i]; break; }
        if (!gl) continue;   // space or unknown
        for (int row = 0; row < 8; row++)
            for (int col = 0; col < 8; col++)
                if (gl->r[row] & (0x80 >> col))
                    fill_rect(x + col * scale, y + row * scale, x + (col + 1) * scale, y + (row + 1) * scale, r, g, b, a);
    }
}

// ----------------------------------------------------------------- icons & widgets
static void icon_speaker(int cx, int cy) {
    fill_rect(cx - 22, cy - 9, cx - 10, cy + 9, 230, 230, 230, 255);
    // cone: half-height flares linearly from 9 (x = cx-10) to 22 (x = cx+6)
    for (int x = cx - 10; x <= cx + 6; x++) {
        int lim = (int)(9.0f + 13.0f * (float)(x - (cx - 10)) / 16.0f);
        for (int y = -lim; y <= lim; y++) blend(x, cy + y, 230, 230, 230, 255, 1.0f);
    }
    ring((float)cx + 8, (float)cy, 14, 3, 230, 230, 230, 255, -0.9f, 0.9f);
    ring((float)cx + 8, (float)cy, 25, 3, 230, 230, 230, 255, -0.9f, 0.9f);
}

static void icon_sun(int cx, int cy) {
    fill_circle((float)cx, (float)cy, 10, 230, 230, 230, 255);
    for (int i = 0; i < 8; i++) {
        float a = i * 0.7853982f;
        line(cx + cosf(a) * 16, cy + sinf(a) * 16, cx + cosf(a) * 25, cy + sinf(a) * 25, 3.5f, 230, 230, 230, 255);
    }
}

static void slider(int cy, int pct, int minpct) {
    (void)minpct;
    int x0 = BAR_X, x1 = BAR_X + BAR_W;
    // track (rounded via circles)
    fill_rect(x0, cy - 6, x1, cy + 6, 90, 90, 90, 255);
    fill_circle((float)x0, (float)cy, 6, 90, 90, 90, 255);
    fill_circle((float)x1, (float)cy, 6, 90, 90, 90, 255);
    int kx = x0 + (BAR_W * pct) / 100;
    fill_rect(x0, cy - 6, kx, cy + 6, 235, 235, 235, 255);
    fill_circle((float)x0, (float)cy, 6, 235, 235, 235, 255);
    fill_circle((float)kx, (float)cy, 17, 20, 20, 20, 120);   // knob shadow
    fill_circle((float)kx, (float)cy, 15, 245, 245, 245, 255);
}

static void draw_percent(int cy, int pct) {
    char t[8];
    snprintf(t, sizeof t, "%d%%", pct);
    draw_text(BAR_X + BAR_W + 22, cy - 12, t, 3, 235, 235, 235, 255);
}

static void draw_button(int x0, int x1, const char *label, int br, int bg, int bb) {
    int w = x1 - x0;
    for (int y = BTN_Y0; y < BTN_Y1; y++)
        for (int x = x0; x < x1; x++) {
            float d = sd_round_rect(x - x0 + 0.5f, y - BTN_Y0 + 0.5f, (float)w, (float)(BTN_Y1 - BTN_Y0), 12.0f);
            float cov = clampi((int)((0.5f - d) * 256), 0, 256) / 256.0f;
            if (cov <= 0) continue;
            if (d > -2.0f) blend(x, y, br, bg, bb, 255, cov);
            else blend(x, y, br / 3, bg / 3, bb / 3, 255, cov);
        }
    int tw = (int)strlen(label) * 16;
    draw_text(x0 + (w - tw) / 2, BTN_Y0 + 17, label, 2, 235, 235, 235, 255);
}

static void render_panel() {
    memset(g_px, 0, (size_t)g_stride * g_ph * 4);
    round_rect_stroke_fill(PANEL_W, PANEL_H, 24.0f);
    draw_text(20, VOL_CY + 34, "VOL", 1, 150, 150, 150, 255);
    draw_text(20, BRI_CY + 34, "BRI", 1, 150, 150, 150, 255);
    icon_speaker(52, VOL_CY);
    slider(VOL_CY, g_vol, 0);
    draw_percent(VOL_CY, g_vol);
    icon_sun(52, BRI_CY);
    slider(BRI_CY, g_bri, BRI_MIN);
    draw_percent(BRI_CY, g_bri);
    draw_button(BTN_COLLAPSE_X0, BTN_COLLAPSE_X1, "THU GON", 150, 150, 150);
    draw_button(BTN_SHOT_X0, BTN_SHOT_X1, "CHUP", 150, 150, 150);
    draw_button(BTN_QUIT_X0, BTN_QUIT_X1, "TAT", 190, 70, 70);
}

static void render_bubble() {
    memset(g_px, 0, (size_t)g_stride * g_ph * 4);
    for (int y = 0; y < BUB; y++)
        for (int x = 0; x < BUB; x++) g_px[y * g_stride + x] = BUBBLE_ICON_DATA[y * BUB + x];
}

// ----------------------------------------------------------------- window management
static bool acquire_buffer() {
    screen_buffer_t bufs[2];
    if (screen_get_window_property_pv(g_win, SCREEN_PROPERTY_RENDER_BUFFERS, (void **)bufs) != 0) return false;
    g_cur ^= 1;
    screen_buffer_t b = bufs[g_cur];
    void *ptr = 0;
    int stride = 0;
    if (screen_get_buffer_property_pv(b, SCREEN_PROPERTY_POINTER, &ptr) != 0 || !ptr) return false;
    if (screen_get_buffer_property_iv(b, SCREEN_PROPERTY_STRIDE, &stride) != 0) return false;
    g_bufs[0] = bufs[0];
    g_bufs[1] = bufs[1];
    g_px = (uint32_t *)ptr;
    g_stride = stride / 4;
    g_pw = g_ww;
    g_ph = g_wh;
    return true;
}

static void present() {
    if (!acquire_buffer()) return;
    if (g_mode == MODE_BUBBLE) render_bubble(); else render_panel();
    int dirty[4] = {0, 0, g_ww, g_wh};
    screen_post_window(g_win, g_bufs[g_cur], 1, dirty, 0);
}

static void set_window_pos(int x, int y) {
    int pos[2] = {x, y};
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_POSITION, pos);
}

// Resize: buffers must be destroyed and recreated for a new size.
static bool resize_window(int w, int h, int x, int y) {
    screen_destroy_window_buffers(g_win);
    int size[2] = {w, h};
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_SIZE, size);
    set_window_pos(x, y);
    if (screen_create_window_buffers(g_win, 2) != 0) return false;
    g_ww = w;
    g_wh = h;
    return true;
}

static void enter_panel() {
    // Keep the whole 640x320 frame on screen; stay anchored to the bubble's side.
    int bcx = g_bx + BUB / 2;
    int px = (bcx < SCREEN_W / 2) ? g_bx : g_bx + BUB - PANEL_W;
    int py = g_by + BUB / 2 - PANEL_H / 2;
    px = clampi(px, PANEL_MARGIN, SCREEN_W - PANEL_W - PANEL_MARGIN);
    py = clampi(py, PANEL_MARGIN, SCREEN_H - PANEL_H - PANEL_MARGIN);
    g_vol = get_system_volume();
    g_bri = get_system_brightness();
    g_mode = MODE_PANEL;
    if (!resize_window(PANEL_W, PANEL_H, px, py)) g_run = 0;
    present();
}

static void enter_bubble() {
    g_mode = MODE_BUBBLE;
    if (!resize_window(BUB, BUB, g_bx, g_by)) g_run = 0;
    present();
}

static void snap_to_edge() {
    int target = (g_bx + BUB / 2 < SCREEN_W / 2) ? EDGE_MARGIN : SCREEN_W - BUB - EDGE_MARGIN;
    int from = g_bx;
    for (int i = 1; i <= 8; i++) {
        int x = from + (target - from) * i / 8;
        set_window_pos(x, g_by);
        screen_flush_context(g_ctx, 0);
        usleep(10000);
    }
    g_bx = target;
    set_window_pos(g_bx, g_by);
    screen_flush_context(g_ctx, 0);
}

// ----------------------------------------------------------------- touch handling
static bool g_touch_active = false;
static int g_touch_id = 0;
static int g_sx = 0, g_sy = 0;        // start (screen-absolute)
static int g_wx0 = 0, g_wy0 = 0;      // window pos at touch start
static bool g_dragging = false;
static Zone g_zone = Z_NONE;

static Zone zone_at(int x, int y) {
    if (y >= VOL_Y0 && y < VOL_Y1) return Z_VOL;
    if (y >= BRI_Y0 && y < BRI_Y1) return Z_BRI;
    if (y >= BTN_Y0 && y < BTN_Y1) {
        if (x >= BTN_COLLAPSE_X0 && x < BTN_COLLAPSE_X1) return Z_BTN;
        if (x >= BTN_SHOT_X0 && x < BTN_SHOT_X1) return Z_SHOT;
        if (x >= BTN_QUIT_X0 && x < BTN_QUIT_X1) return Z_QUIT;
    }
    return Z_NONE;
}

static void apply_slider(Zone z, int x) {
    int pct = ((x - BAR_X) * 100 + BAR_W / 2) / BAR_W;
    pct = clampi(pct, 0, 100);
    if (z == Z_VOL) {
        if (pct != g_vol) { g_vol = pct; set_system_volume(g_vol); present(); }
    } else if (z == Z_BRI) {
        pct = clampi(pct, BRI_MIN, 100);
        if (pct != g_bri) { g_bri = pct; set_system_brightness(g_bri); present(); }
    }
}

static void handle_touch(screen_event_t ev, int type) {
    int tid = 0, pos[2] = {0, 0}, spos[2] = {0, 0}, wpos[2] = {0, 0};
    screen_get_event_property_iv(ev, SCREEN_PROPERTY_TOUCH_ID, &tid);
    screen_get_event_property_iv(ev, SCREEN_PROPERTY_POSITION, pos);          // window-relative
    screen_get_event_property_iv(ev, SCREEN_PROPERTY_SOURCE_POSITION, spos);  // screen-absolute
    screen_get_window_property_iv(g_win, SCREEN_PROPERTY_POSITION, wpos);
    int ax = spos[0], ay = spos[1];
    if (ax == 0 && ay == 0) { ax = pos[0] + wpos[0]; ay = pos[1] + wpos[1]; }

    if (type == SCREEN_EVENT_MTOUCH_TOUCH) {
        if (g_touch_active) return;                 // ignore extra fingers
        g_touch_active = true;
        g_touch_id = tid;
        g_sx = ax; g_sy = ay;
        g_wx0 = wpos[0]; g_wy0 = wpos[1];
        g_dragging = false;
        g_zone = Z_NONE;
        if (g_mode == MODE_PANEL) {
            g_zone = zone_at(pos[0], pos[1]);
            if (g_zone == Z_VOL || g_zone == Z_BRI) apply_slider(g_zone, pos[0]);
        }
        return;
    }
    if (!g_touch_active || tid != g_touch_id) return;

    if (type == SCREEN_EVENT_MTOUCH_MOVE) {
        if (g_mode == MODE_BUBBLE) {
            int dx = ax - g_sx, dy = ay - g_sy;
            if (!g_dragging && dx * dx + dy * dy > DRAG_THRESHOLD * DRAG_THRESHOLD) g_dragging = true;
            if (g_dragging) {
                g_bx = clampi(g_wx0 + dx, 0, SCREEN_W - BUB);
                g_by = clampi(g_wy0 + dy, 0, SCREEN_H - BUB);
                set_window_pos(g_bx, g_by);
                screen_flush_context(g_ctx, 0);
            }
        } else if (g_zone == Z_VOL || g_zone == Z_BRI) {
            apply_slider(g_zone, pos[0]);
        }
    } else if (type == SCREEN_EVENT_MTOUCH_RELEASE) {
        g_touch_active = false;
        if (g_mode == MODE_BUBBLE) {
            if (g_dragging) snap_to_edge();
            else enter_panel();
        } else if (g_zone != Z_NONE && zone_at(pos[0], pos[1]) == g_zone) {
            if (g_zone == Z_BTN) enter_bubble();
#ifndef NO_SCREENSHOT
            else if (g_zone == Z_SHOT) take_screenshot();
#endif
            else if (g_zone == Z_QUIT) g_run = 0;
        }
        g_dragging = false;
        g_zone = Z_NONE;
    }
}

// ----------------------------------------------------------------- main
int main(int argc, char **argv) {
    bool is_daemon = false;
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], "--daemon") == 0) is_daemon = true;

    if (geteuid() != 0 && !is_daemon) elevate_and_exit();   // never returns

    // Single-instance guard: a second launch wakes the running daemon instead of
    // opening a duplicate bubble.
    pid_t existing = lock_read_pid();
    if (existing != getpid() && lock_pid_alive(existing)) {
        kill(existing, SIGUSR1);
        return 0;
    }
    lock_write_self();

    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_usr1);

    if (screen_create_context(&g_ctx, SCREEN_APPLICATION_CONTEXT) != 0) { lock_remove_self(); return 1; }
    if (screen_create_window(&g_win, g_ctx) != 0) { screen_destroy_context(g_ctx); lock_remove_self(); return 1; }
    detect_screen_size();   // Passport 1440x1440 default, overwritten for Q10/Q20 720x720

    int fmt = SCREEN_FORMAT_RGBA8888;
    int usage = SCREEN_USAGE_NATIVE | SCREEN_USAGE_WRITE;
    int transp = SCREEN_TRANSPARENCY_SOURCE_OVER;
    int zorder = 100;
    int sens = SCREEN_SENSITIVITY_ALWAYS;
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_FORMAT, &fmt);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_USAGE, &usage);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_TRANSPARENCY, &transp);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_ZORDER, &zorder);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_SENSITIVITY, &sens);

    g_bx = SCREEN_W - BUB - EDGE_MARGIN;
    g_by = 662;
    int size[2] = {BUB, BUB};
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_BUFFER_SIZE, size);
    screen_set_window_property_iv(g_win, SCREEN_PROPERTY_SIZE, size);
    set_window_pos(g_bx, g_by);
    if (screen_create_window_buffers(g_win, 2) != 0) {
        screen_destroy_window(g_win);
        screen_destroy_context(g_ctx);
        lock_remove_self();
        return 1;
    }
    g_ww = g_wh = BUB;
    g_mode = MODE_BUBBLE;
    present();

    screen_event_t ev;
    if (screen_create_event(&ev) != 0) g_run = 0;
    while (g_run) {
        if (screen_get_event(g_ctx, ev, -1) != 0) {
            if (errno == EINTR) {
                if (g_wake) { g_wake = 0; if (g_mode == MODE_BUBBLE) set_window_pos(g_bx, g_by); present(); }
                continue;
            }
            break;
        }
        int type = 0;
        screen_get_event_property_iv(ev, SCREEN_PROPERTY_TYPE, &type);
        if (type == SCREEN_EVENT_CLOSE) break;
        if (type == SCREEN_EVENT_MTOUCH_TOUCH || type == SCREEN_EVENT_MTOUCH_MOVE || type == SCREEN_EVENT_MTOUCH_RELEASE)
            handle_touch(ev, type);
        if (g_wake) {               // a second launch asked us to come back to front
            g_wake = 0;
            if (g_mode == MODE_BUBBLE) set_window_pos(g_bx, g_by);
            present();
        }
    }

    screen_destroy_event(ev);
    screen_destroy_window(g_win);
    screen_destroy_context(g_ctx);
    lock_remove_self();
    return 0;
}
