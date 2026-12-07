/*
 * aptester-gfx2d: test grafiki 2D, oddzielny od 3D. Dziala na kazdej karcie z obrazem: przez KMS
 * (sterownik karty, simpledrm z VESA/UEFI) albo przez zwykly bufor ramki /dev/fb* (stare karty, VESA).
 *
 *   aptester-gfx2d info                    karty, wyjscia, monitory (EDID), tryby, bufor ramki
 *   aptester-gfx2d patterns [--seconds N]  obrazy testowe na monitorze: pasy, pelne kolory (martwe
 *                                          piksele), gradienty (przejscia tonalne), szachownica 1 px
 *                                          (ostrosc, skalowanie), siatka i ramka (geometria, overscan),
 *                                          ruchomy pas (smugi, rozrywanie obrazu)
 *   aptester-gfx2d bench [--seconds N]     zapis, odczyt i kopiowanie w buforze ramki, wypelnianie,
 *                                          pelne przerysowanie ekranu, odswiezanie (vsync) i jego rownosc
 *   aptester-gfx2d vram [--mb N]           pamiec przez bufory ramki: wzorce, adresy i bity bledow
 *   opcje: --device /dev/dri/cardN | /dev/fbN, --tty /dev/ttyN (klawiatura: Esc konczy, spacja dalej)
 *          --inject-bit B  (vram: symulacja uszkodzonego bitu, do testow programu)
 *
 * Komunikaty ASCII, jak w pozostalych narzedziach APTester; napisy na monitorze przez czcionke TTF.
 * Kod wyjscia: 0 = bez bledow, 1 = wykryto blad, 2 = blad programu lub brak obrazu, 3 = przerwano.
 */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb/stb_truetype.h>

#ifndef FBIO_WAITFORVSYNC
#define FBIO_WAITFORVSYNC _IOW('F', 0x20, __u32)
#endif

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }
static int g_failed, g_warned;

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void fail(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("BLAD: "); vprintf(fmt, ap); printf("\n"); va_end(ap); g_failed = 1;
}
static void warn(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("UWAGA: "); vprintf(fmt, ap); printf("\n"); va_end(ap); g_warned = 1;
}
static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) { printf("BLAD: brak pamieci (%zu bajtow)\n", n); exit(2); }
    return p;
}

/* ------------------------------------------------------------------ wyswietlacz */

struct buffer { uint32_t handle, fb_id, pitch; uint64_t size; uint8_t *map; };

struct display {
    int kind;                 /* 1 = KMS, 2 = fbdev */
    int fd;
    char path[64], driver[64], output[64], monitor[64];
    int w, h, bpp, pitch;     /* bpp bufora na ekranie */
    double refresh;           /* Hz trybu */
    /* KMS */
    uint32_t crtc_id, conn_id;
    drmModeModeInfo mode;
    drmModeCrtc *saved;
    struct buffer buf[2];
    int front;
    int has_screen;           /* jest podlaczony monitor i ustawiony tryb */
    /* fbdev */
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    uint8_t *fbmem;
    size_t fblen;
};

static struct display D;
static uint32_t *g_canvas;    /* obraz w RAM, XRGB8888, potem kopiowany do bufora karty */
static int g_tty = -1, g_hide_text;
static struct termios g_tty_saved;

static const char *conn_type(uint32_t t) {
    switch (t) {
    case DRM_MODE_CONNECTOR_VGA: return "VGA";
    case DRM_MODE_CONNECTOR_DVII: return "DVI-I";
    case DRM_MODE_CONNECTOR_DVID: return "DVI-D";
    case DRM_MODE_CONNECTOR_DVIA: return "DVI-A";
    case DRM_MODE_CONNECTOR_Composite: return "Composite";
    case DRM_MODE_CONNECTOR_SVIDEO: return "S-Video";
    case DRM_MODE_CONNECTOR_LVDS: return "LVDS (matryca)";
    case DRM_MODE_CONNECTOR_Component: return "Component";
    case DRM_MODE_CONNECTOR_DisplayPort: return "DisplayPort";
    case DRM_MODE_CONNECTOR_HDMIA: return "HDMI";
    case DRM_MODE_CONNECTOR_HDMIB: return "HDMI-B";
    case DRM_MODE_CONNECTOR_TV: return "TV";
    case DRM_MODE_CONNECTOR_eDP: return "eDP (matryca)";
    case DRM_MODE_CONNECTOR_VIRTUAL: return "wirtualne";
    case DRM_MODE_CONNECTOR_DSI: return "DSI (matryca)";
    default: return "inne";
    }
}

/* Nazwa i producent monitora z EDID (deskryptor 0xFC). */
static void edid_name(int fd, uint32_t conn, char *out, size_t n) {
    out[0] = 0;
    drmModeObjectProperties *props = drmModeObjectGetProperties(fd, conn, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) return;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyRes *p = drmModeGetProperty(fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "EDID") && props->prop_values[i]) {
            drmModePropertyBlobRes *b = drmModeGetPropertyBlob(fd, (uint32_t)props->prop_values[i]);
            if (b && b->length >= 128) {
                const uint8_t *e = b->data;
                char vendor[4] = {(char)('@' + ((e[8] >> 2) & 31)), (char)('@' + (((e[8] & 3) << 3) | (e[9] >> 5))), (char)('@' + (e[9] & 31)), 0};
                char name[14] = "";
                for (int d = 54; d <= 108; d += 18)
                    if (!e[d] && !e[d + 1] && !e[d + 2] && e[d + 3] == 0xFC) {
                        int k = 0;
                        for (; k < 13 && e[d + 5 + k] != 0x0A; k++) name[k] = isprint(e[d + 5 + k]) ? (char)e[d + 5 + k] : '?';
                        name[k] = 0;
                    }
                snprintf(out, n, "%s %s", vendor, *name ? name : "(bez nazwy)");
            }
            if (b) drmModeFreePropertyBlob(b);
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

static int create_buffer(int fd, int w, int h, int bpp, struct buffer *b) {
    struct drm_mode_create_dumb c = {0};
    c.width = (uint32_t)w; c.height = (uint32_t)h; c.bpp = (uint32_t)bpp;
    if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) return -errno;
    b->handle = c.handle; b->pitch = c.pitch; b->size = c.size;
    struct drm_mode_map_dumb m = {0};
    m.handle = c.handle;
    if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &m)) return -errno;
    b->map = mmap(NULL, (size_t)b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)m.offset);
    if (b->map == MAP_FAILED) { b->map = NULL; return -errno; }
    return 0;
}

static void destroy_buffer(int fd, struct buffer *b) {
    if (b->map) munmap(b->map, (size_t)b->size);
    if (b->fb_id) drmModeRmFB(fd, b->fb_id);
    if (b->handle) { struct drm_mode_destroy_dumb d = {b->handle}; drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d); }
    memset(b, 0, sizeof *b);
}

/* Karta KMS z podlaczonym monitorem; gdy monitora brak, karta bez obrazu (wyniki bez ekranu). */
static int open_kms(const char *want, int need_screen) {
    char paths[16][64];
    int np = 0;
    if (want) snprintf(paths[np++], 64, "%s", want);
    else for (int i = 0; i < 16; i++) { snprintf(paths[np], 64, "/dev/dri/card%d", i); if (!access(paths[np], F_OK)) np++; }
    int fallback = -1;
    char fallback_path[64] = "";
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < np; i++) {
        int fd = open(paths[i], O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        drmModeRes *res = drmModeGetResources(fd);
        if (!res) { close(fd); continue; }
        uint64_t dumb = 0;
        drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb);
        int connected = -1;
        for (int c = 0; c < res->count_connectors && connected < 0; c++) {
            drmModeConnector *cn = drmModeGetConnector(fd, res->connectors[c]);
            if (cn && cn->connection == DRM_MODE_CONNECTED && cn->count_modes > 0) connected = c;
            if (cn) drmModeFreeConnector(cn);
        }
        if (dumb && connected >= 0) {
            memset(&D, 0, sizeof D);
            D.kind = 1; D.fd = fd;
            snprintf(D.path, sizeof D.path, "%s", paths[i]);
            drmVersionPtr v = drmGetVersion(fd);
            if (v) { snprintf(D.driver, sizeof D.driver, "%s", v->name); drmFreeVersion(v); }
            drmModeConnector *cn = drmModeGetConnector(fd, res->connectors[connected]);
            D.conn_id = cn->connector_id;
            snprintf(D.output, sizeof D.output, "%s-%u", conn_type(cn->connector_type), cn->connector_type_id);
            edid_name(fd, cn->connector_id, D.monitor, sizeof D.monitor);
            D.mode = cn->modes[0];
            for (int m = 0; m < cn->count_modes; m++) if (cn->modes[m].type & DRM_MODE_TYPE_PREFERRED) { D.mode = cn->modes[m]; break; }
            /* CRTC: obecny enkodera albo pierwszy pasujacy */
            uint32_t crtc = 0;
            if (cn->encoder_id) { drmModeEncoder *e = drmModeGetEncoder(fd, cn->encoder_id); if (e) { crtc = e->crtc_id; drmModeFreeEncoder(e); } }
            for (int e = 0; e < cn->count_encoders && !crtc; e++) {
                drmModeEncoder *en = drmModeGetEncoder(fd, cn->encoders[e]);
                if (!en) continue;
                for (int k = 0; k < res->count_crtcs; k++) if (en->possible_crtcs & (1u << k)) { crtc = res->crtcs[k]; break; }
                drmModeFreeEncoder(en);
            }
            drmModeFreeConnector(cn);
            drmModeFreeResources(res);
            if (!crtc) { close(fd); continue; }
            D.crtc_id = crtc;
            D.w = D.mode.hdisplay; D.h = D.mode.vdisplay;
            D.refresh = D.mode.vrefresh ? D.mode.vrefresh : (double)D.mode.clock * 1000.0 / ((double)D.mode.htotal * D.mode.vtotal);
            drmSetMaster(fd);
            return 1;
        }
        if (dumb && fallback < 0 && pass == 0) { fallback = fd; snprintf(fallback_path, sizeof fallback_path, "%s", paths[i]); drmModeFreeResources(res); continue; }
        drmModeFreeResources(res);
        close(fd);
    }
    if (fallback >= 0 && !need_screen) {
        memset(&D, 0, sizeof D);
        D.kind = 1; D.fd = fallback;
        snprintf(D.path, sizeof D.path, "%s", fallback_path);
        drmVersionPtr v = drmGetVersion(fallback);
        if (v) { snprintf(D.driver, sizeof D.driver, "%s", v->name); drmFreeVersion(v); }
        D.w = 1024; D.h = 768;
        return 1;
    }
    if (fallback >= 0) close(fallback);
    return 0;
}

static int open_fbdev(const char *want) {
    char path[64];
    for (int i = 0; i < 8; i++) {
        if (want) snprintf(path, sizeof path, "%s", want); else snprintf(path, sizeof path, "/dev/fb%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd >= 0) {
            memset(&D, 0, sizeof D);
            if (ioctl(fd, FBIOGET_FSCREENINFO, &D.fix) || ioctl(fd, FBIOGET_VSCREENINFO, &D.var)) { close(fd); if (want) break; continue; }
            D.kind = 2; D.fd = fd;
            snprintf(D.path, sizeof D.path, "%s", path);
            snprintf(D.driver, sizeof D.driver, "%.16s", D.fix.id);
            snprintf(D.output, sizeof D.output, "bufor ramki");
            D.w = (int)D.var.xres; D.h = (int)D.var.yres; D.bpp = (int)D.var.bits_per_pixel; D.pitch = (int)D.fix.line_length;
            if (D.var.pixclock) {
                double htotal = D.var.xres + D.var.left_margin + D.var.right_margin + D.var.hsync_len;
                double vtotal = D.var.yres + D.var.upper_margin + D.var.lower_margin + D.var.vsync_len;
                D.refresh = 1e12 / D.var.pixclock / htotal / vtotal;
            }
            D.fblen = D.fix.smem_len;
            D.fbmem = mmap(NULL, D.fblen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (D.fbmem == MAP_FAILED) { close(fd); D.fbmem = NULL; return 0; }
            if (D.bpp == 8) {  /* paleta 3-3-2: barwy z obrazu RGB w trybie 256 kolorow */
                uint16_t r[256], g[256], b[256];
                for (int c = 0; c < 256; c++) { r[c] = (uint16_t)(((c >> 5) & 7) * 0xFFFF / 7); g[c] = (uint16_t)(((c >> 2) & 7) * 0xFFFF / 7); b[c] = (uint16_t)((c & 3) * 0xFFFF / 3); }
                struct fb_cmap cmap = {0, 256, r, g, b, NULL};
                ioctl(fd, FBIOPUTCMAP, &cmap);
            }
            D.var.xoffset = D.var.yoffset = 0;
            ioctl(fd, FBIOPAN_DISPLAY, &D.var);
            D.has_screen = 1;
            return 1;
        }
        if (want) break;
    }
    return 0;
}

static int set_screen(void) {
    if (D.kind != 1 || !D.crtc_id) return D.kind == 2;
    for (int bpp = 32; bpp >= 16; bpp -= 16) {
        int ok = 1;
        for (int i = 0; i < 2 && ok; i++) {
            if (create_buffer(D.fd, D.w, D.h, bpp, &D.buf[i])) ok = 0;
            else if (drmModeAddFB(D.fd, (uint32_t)D.w, (uint32_t)D.h, bpp == 32 ? 24 : 16, (uint8_t)bpp, D.buf[i].pitch, D.buf[i].handle, &D.buf[i].fb_id)) ok = 0;
            if (ok) memset(D.buf[i].map, 0, (size_t)D.buf[i].size);
        }
        if (ok) { D.bpp = bpp; D.pitch = (int)D.buf[0].pitch; break; }
        for (int i = 0; i < 2; i++) destroy_buffer(D.fd, &D.buf[i]);
    }
    if (!D.bpp) { fail("%s: nie mozna utworzyc bufora ramki %dx%d", D.path, D.w, D.h); return 0; }
    D.saved = drmModeGetCrtc(D.fd, D.crtc_id);
    if (drmModeSetCrtc(D.fd, D.crtc_id, D.buf[0].fb_id, 0, 0, &D.conn_id, 1, &D.mode)) {
        fail("%s: nie mozna ustawic trybu %dx%d (%s): %s", D.path, D.w, D.h, D.output, strerror(errno));
        return 0;
    }
    D.front = 0;
    D.has_screen = 1;
    return 1;
}

/* Ekran zajety przez inny program (panel na monitorze: cage albo Xorg): przejscie na wolna konsole
 * tekstowa odbiera mu ekran (logind cofa mu DRM master), a po tescie wraca poprzednia konsola.
 * Panel robi to sam (--tty /dev/tty8); tu dla wywolan bez --tty, np. z aptester-bench albo z powloki. */
static int g_vt_prev;

static int vt_switch_free(char *path, size_t n) {
    int fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    struct vt_stat st;
    int vt = 0, ok = !ioctl(fd, VT_GETSTATE, &st) && !ioctl(fd, VT_OPENQRY, &vt) && vt > 0
                     && !ioctl(fd, VT_ACTIVATE, vt) && !ioctl(fd, VT_WAITACTIVE, vt);
    close(fd);
    if (!ok) return 0;
    g_vt_prev = st.v_active;
    snprintf(path, n, "/dev/tty%d", vt);
    usleep(500000);  /* logind zabiera ekran poprzedniemu programowi */
    return 1;
}

static void vt_restore(void) {
    if (!g_vt_prev) return;
    int fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        ioctl(fd, VT_ACTIVATE, g_vt_prev);
        ioctl(fd, VT_WAITACTIVE, g_vt_prev);
        close(fd);
    }
    g_vt_prev = 0;
}

static void close_display(void) {
    if (D.kind == 1) {
        if (D.saved) {
            drmModeSetCrtc(D.fd, D.saved->crtc_id, D.saved->buffer_id, D.saved->x, D.saved->y, &D.conn_id, 1, &D.saved->mode);
            drmModeFreeCrtc(D.saved);
        }
        for (int i = 0; i < 2; i++) destroy_buffer(D.fd, &D.buf[i]);
        drmDropMaster(D.fd);
        close(D.fd);
    } else if (D.kind == 2) {
        if (D.fbmem) munmap(D.fbmem, D.fblen);
        close(D.fd);
    }
    D.kind = 0;
}

/* Wskaznik i dlugosc pamieci, ktora wlasnie widac na ekranie (albo bufora bez ekranu). */
static uint8_t *screen_mem(int back) {
    if (D.kind == 2) return D.fbmem;
    return D.buf[back ? !D.front : D.front].map;
}

static void dirty(int idx) {
    if (D.kind == 1 && D.buf[idx].fb_id) drmModeDirtyFB(D.fd, D.buf[idx].fb_id, NULL, 0);
}

/* Kopia obrazu z RAM do bufora karty z zamiana formatu (32, 24, 16, 15 i 8 bitow). */
static void upload(uint8_t *dst) {
    for (int y = 0; y < D.h; y++) {
        const uint32_t *s = g_canvas + (size_t)y * D.w;
        uint8_t *d = dst + (size_t)y * D.pitch;
        if (D.bpp == 32 && (D.kind == 1 || (D.var.red.offset == 16 && D.var.green.offset == 8 && D.var.blue.offset == 0))) {
            memcpy(d, s, (size_t)D.w * 4);
            continue;
        }
        for (int x = 0; x < D.w; x++) {
            uint32_t p = s[x], r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
            if (D.kind == 1) { ((uint16_t *)d)[x] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); continue; }
            if (D.bpp == 8) { d[x] = (uint8_t)((r >> 5) << 5 | (g >> 5) << 2 | (b >> 6)); continue; }
            uint32_t v = ((r >> (8 - D.var.red.length)) << D.var.red.offset) | ((g >> (8 - D.var.green.length)) << D.var.green.offset) |
                         ((b >> (8 - D.var.blue.length)) << D.var.blue.offset);
            if (D.bpp == 16 || D.bpp == 15) ((uint16_t *)d)[x] = (uint16_t)v;
            else if (D.bpp == 24) { d[3 * x] = (uint8_t)v; d[3 * x + 1] = (uint8_t)(v >> 8); d[3 * x + 2] = (uint8_t)(v >> 16); }
            else ((uint32_t *)d)[x] = v;
        }
    }
}

static int g_flip_pending;
static double g_flip_time;
static void flip_handler(int fd, unsigned seq, unsigned sec, unsigned usec, void *data) {
    (void)fd; (void)seq; (void)data;
    g_flip_pending = 0;
    g_flip_time = sec + usec / 1e6;
}

/* Czeka na zakonczona zamiane buforow; 0 gdy karta nie zglosila vblank w ciagu sekundy. */
static int wait_flip(void) {
    drmEventContext ev = {0};
    ev.version = 2;
    ev.page_flip_handler = flip_handler;
    double until = now_s() + 1.0;
    while (g_flip_pending && now_s() < until) {
        struct pollfd p = {D.fd, POLLIN, 0};
        if (poll(&p, 1, 100) > 0) drmHandleEvent(D.fd, &ev);
    }
    return !g_flip_pending;
}

static int g_flip_broken;
/* Pokazuje obraz z g_canvas: KMS przez zamiane buforow w vblank, fbdev wprost w pamieci ekranu. */
static void present(void) {
    if (D.kind == 2) { upload(D.fbmem); return; }
    int back = !D.front;
    upload(D.buf[back].map);
    dirty(back);
    if (!g_flip_broken && drmModePageFlip(D.fd, D.crtc_id, D.buf[back].fb_id, DRM_MODE_PAGE_FLIP_EVENT, NULL) == 0) {
        g_flip_pending = 1;
        if (!wait_flip()) { g_flip_broken = 1; warn("karta nie potwierdza zamiany buforow (brak przerwan vblank): obraz bez synchronizacji"); }
    } else {
        drmModeSetCrtc(D.fd, D.crtc_id, D.buf[back].fb_id, 0, 0, &D.conn_id, 1, &D.mode);
    }
    D.front = back;
}

/* ------------------------------------------------------------------ klawiatura */

static void tty_open(const char *path) {
    if (!path) return;
    g_tty = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (g_tty < 0) return;
    if (tcgetattr(g_tty, &g_tty_saved) == 0) {
        struct termios t = g_tty_saved;
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        tcsetattr(g_tty, TCSANOW, &t);
    }
    if (D.kind == 2) ioctl(g_tty, KDSETMODE, KD_GRAPHICS);  /* konsola nie pisze po obrazie */
}
static void tty_close(void) {
    if (g_tty < 0) return;
    if (D.kind == 2) ioctl(g_tty, KDSETMODE, KD_TEXT);
    tcsetattr(g_tty, TCSANOW, &g_tty_saved);
    close(g_tty);
    g_tty = -1;
}
/* 0 nic, 1 dalej, 2 koniec */
static int key(void) {
    if (g_tty < 0) return 0;
    unsigned char c[8];
    ssize_t n = read(g_tty, c, sizeof c);
    for (ssize_t i = 0; i < n; i++) {
        if (c[i] == 27 && n == 1) return 2;
        if (c[i] == 'q' || c[i] == 'Q') return 2;
        if (c[i] == 'h' || c[i] == 'H') { g_hide_text = !g_hide_text; return 0; }
        if (c[i] == ' ' || c[i] == 'n' || c[i] == '\n') return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ rysowanie */

static stbtt_fontinfo g_font;
static int g_font_ok;
static unsigned char *g_ttf;

static void font_init(void) {
    static const char *paths[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"};
    for (size_t i = 0; i < 2 && !g_font_ok; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        g_ttf = xmalloc((size_t)n);
        if (fread(g_ttf, 1, (size_t)n, f) == (size_t)n && stbtt_InitFont(&g_font, g_ttf, 0)) g_font_ok = 1;
        fclose(f);
    }
}

static void fill(int x0, int y0, int w, int h, uint32_t c) {
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > D.w) w = D.w - x0;
    if (y0 + h > D.h) h = D.h - y0;
    for (int y = y0; y < y0 + h; y++) for (int x = x0; x < x0 + w; x++) g_canvas[(size_t)y * D.w + x] = c;
}

static uint32_t utf8_next(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p++;
    if (c >= 0xC0 && c < 0xE0 && *p) c = ((c & 0x1F) << 6) | (*p++ & 0x3F);
    else if (c >= 0xE0 && c < 0xF0 && p[0] && p[1]) { c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F); p += 2; }
    *s = (const char *)p;
    return c;
}

/* Tekst z tlem, zeby byl czytelny na kazdym wzorze. */
static void text(int x, int y, int px, uint32_t color, const char *s) {
    if (!g_font_ok || g_hide_text) return;
    float scale = stbtt_ScaleForPixelHeight(&g_font, (float)px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&g_font, &asc, &desc, &gap);
    int base = (int)(asc * scale);
    /* szerokosc do tla */
    int width = 0;
    for (const char *p = s; *p;) { uint32_t c = utf8_next(&p); int adv, lsb; stbtt_GetCodepointHMetrics(&g_font, (int)c, &adv, &lsb); width += (int)(adv * scale); }
    fill(x - px / 3, y - px / 6, width + 2 * px / 3, px + px / 3, 0x000000);
    int pen = x;
    for (const char *p = s; *p;) {
        uint32_t c = utf8_next(&p);
        int adv, lsb, gw = 0, gh = 0, gx = 0, gy = 0;
        stbtt_GetCodepointHMetrics(&g_font, (int)c, &adv, &lsb);
        unsigned char *bmp = stbtt_GetCodepointBitmap(&g_font, 0, scale, (int)c, &gw, &gh, &gx, &gy);
        for (int yy = 0; yy < gh; yy++) for (int xx = 0; xx < gw; xx++) {
            int X = pen + gx + xx, Y = y + base + gy + yy;
            if (X < 0 || Y < 0 || X >= D.w || Y >= D.h) continue;
            unsigned a = bmp[yy * gw + xx];
            if (!a) continue;
            uint32_t *d = &g_canvas[(size_t)Y * D.w + X], o = *d, r = 0;
            for (int sh = 0; sh < 24; sh += 8) r |= ((((color >> sh) & 255) * a + ((o >> sh) & 255) * (255 - a)) / 255) << sh;
            *d = r;
        }
        stbtt_FreeBitmap(bmp, NULL);
        pen += (int)(adv * scale);
    }
}

static int font_px(void) { return D.h >= 1400 ? 30 : D.h >= 900 ? 24 : D.h >= 600 ? 18 : 14; }

static void label(const char *title, const char *hint) {
    char line[256];
    int px = font_px();
    text(px, px, px, 0xFFFFFF, title);
    snprintf(line, sizeof line, "%s  |  %dx%d, %.0f Hz, %d bit, %s %s  |  spacja: dalej, Esc: koniec, H: bez napisow",
             hint, D.w, D.h, D.refresh, D.bpp, D.driver, D.output);
    text(px, D.h - 2 * px, px * 3 / 4, 0xC0C0C0, line);
}

/* ------------------------------------------------------------------ wzory */

static void pat_bars(void) {
    static const uint32_t c[8] = {0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF, 0x000000};
    for (int i = 0; i < 8; i++) fill(D.w * i / 8, 0, D.w * (i + 1) / 8 - D.w * i / 8, D.h * 3 / 4, c[i]);
    for (int x = 0; x < D.w; x++) { uint32_t v = (uint32_t)(x * 255 / (D.w - 1)); fill(x, D.h * 3 / 4, 1, D.h / 4 + 1, v * 0x010101); }
}
static void pat_solid(uint32_t c) { fill(0, 0, D.w, D.h, c); }
static void pat_gradients(void) {
    static const uint32_t m[4] = {0x010101, 0x010000, 0x000100, 0x000001};
    for (int band = 0; band < 4; band++)
        for (int x = 0; x < D.w; x++) fill(x, D.h * band / 4, 1, D.h / 4 + 1, (uint32_t)(x * 255 / (D.w - 1)) * m[band]);
}
static void pat_checker(void) {
    for (int y = 0; y < D.h; y++) for (int x = 0; x < D.w; x++) {
        int third = x * 3 / D.w, s = third == 0 ? 1 : third == 1 ? 2 : 4;
        g_canvas[(size_t)y * D.w + x] = ((x / s + y / s) & 1) ? 0xFFFFFF : 0x000000;
    }
}
static void pat_grid(void) {
    fill(0, 0, D.w, D.h, 0x000000);
    int step = D.h / 12 > 16 ? D.h / 12 : 16;
    for (int x = 0; x < D.w; x += step) fill(x, 0, 1, D.h, 0x808080);
    for (int y = 0; y < D.h; y += step) fill(0, y, D.w, 1, 0x808080);
    fill(0, 0, D.w, 1, 0xFF0000); fill(0, D.h - 1, D.w, 1, 0xFF0000);
    fill(0, 0, 1, D.h, 0xFF0000); fill(D.w - 1, 0, 1, D.h, 0xFF0000);
    int r = D.h * 4 / 10, cx = D.w / 2, cy = D.h / 2;
    for (int a = 0; a < 3600; a++) {
        double t = a * M_PI / 1800;
        int x = cx + (int)lround(r * cos(t)), y = cy + (int)lround(r * sin(t));
        fill(x - 1, y - 1, 3, 3, 0xFFFFFF);
    }
    fill(cx - 1, 0, 3, D.h, 0x00FF00); fill(0, cy - 1, D.w, 3, 0x00FF00);
}

static double run_pattern(const char *title, const char *hint, void (*draw)(void), uint32_t solid, double seconds) {
    if (draw) draw(); else pat_solid(solid);
    label(title, hint);
    present();
    double end = now_s() + seconds, shown = now_s();
    int labelled = 1;
    while (now_s() < end && !g_stop) {
        int k = key();
        if (k == 2) { g_stop = 1; break; }
        if (k == 1) break;
        /* pelne kolory: napis znika po 2 s, zeby nie zaslanial pikseli */
        if (!draw && labelled && now_s() - shown > 2.0) { pat_solid(solid); present(); labelled = 0; }
        usleep(20000);
    }
    return 0;
}

/* Ruchomy pas: smugi i rozrywanie obrazu; przy okazji rzeczywista czestotliwosc odswiezania. */
static void run_motion(double seconds) {
    double end = now_s() + seconds, start = now_s();
    int frames = 0, bar = D.w / 16 > 8 ? D.w / 16 : 8;
    char line[160];
    while (now_s() < end && !g_stop) {
        int k = key();
        if (k == 2) { g_stop = 1; break; }
        if (k == 1) break;
        fill(0, 0, D.w, D.h, 0x202020);
        int x = (int)((frames * 8L) % (D.w + bar)) - bar;
        fill(x, 0, bar, D.h, 0xFFFFFF);
        int y = (int)((frames * 4L) % (D.h + bar)) - bar;
        fill(0, y, D.w, bar / 2, 0x4080FF);
        double el = now_s() - start;
        snprintf(line, sizeof line, "Ruchomy pas: smugi, duchy, rozrywanie obrazu. Klatek/s: %.1f", el > 0.5 ? frames / el : 0.0);
        label(line, "pas ma byc ostry i rowny");
        present();
        frames++;
        if (D.kind == 2) { __u32 crt = 0; if (ioctl(D.fd, FBIO_WAITFORVSYNC, &crt)) usleep(16000); }
    }
    double el = now_s() - start;
    if (el > 0.5) printf("  ruchomy pas: %.1f klatek/s\n", frames / el);
}

static int cmd_patterns(double seconds) {
    struct { const char *title, *hint; void (*draw)(void); uint32_t solid; } P[] = {
        {"Pasy kolorów i skala szarości", "kolory czyste, przejście szarości płynne", pat_bars, 0},
        {"Biały", "martwe (ciemne) piksele, równomierność podświetlenia", NULL, 0xFFFFFF},
        {"Czarny", "świecące piksele, prześwity podświetlenia", NULL, 0x000000},
        {"Czerwony", "piksele bez czerwieni", NULL, 0xFF0000},
        {"Zielony", "piksele bez zieleni", NULL, 0x00FF00},
        {"Niebieski", "piksele bez niebieskiego", NULL, 0x0000FF},
        {"Gradienty: szary, czerwony, zielony, niebieski", "pasy (schodki) = mało bitów koloru lub tryb 16-bit", pat_gradients, 0},
        {"Szachownica 1, 2 i 4 piksele", "1 px ma być ostry: rozmycie = zła rozdzielczość lub skalowanie", pat_checker, 0},
        {"Siatka, okrąg i czerwona ramka", "ramka cała widoczna (overscan), okrąg okrągły (geometria)", pat_grid, 0},
    };
    printf("Obrazy testowe: %zu wzorow po %.0f s, potem ruchomy pas. Na monitorze: spacja = dalej, Esc = koniec.\n", sizeof P / sizeof *P, seconds);
    for (size_t i = 0; i < sizeof P / sizeof *P && !g_stop; i++) {
        printf("  %zu. %s\n", i + 1, P[i].title);
        run_pattern(P[i].title, P[i].hint, P[i].draw, P[i].solid, seconds);
    }
    if (!g_stop) { printf("  %zu. Ruchomy pas\n", sizeof P / sizeof *P + 1); run_motion(seconds * 1.5); }
    printf("Ocena obrazu nalezy do Ciebie: program pokazuje wzory, ale nie widzi monitora.\n");
    return g_stop ? 3 : 0;
}

/* ------------------------------------------------------------------ wydajnosc */

static double mbps(size_t bytes, double sec) { return sec > 0 ? (double)bytes / sec / 1e6 : 0; }

static int cmd_bench(double seconds) {
    uint8_t *mem = screen_mem(0);
    size_t len = (size_t)D.pitch * (size_t)D.h;
    if (!mem || !len) { fail("brak bufora ramki"); return 2; }
    uint8_t *ram = xmalloc(len);
    memset(ram, 0x5A, len);
    double t, el;
    size_t done;
    printf("Bufor ramki: %dx%d, %d bit, %.1f MiB, %s (%s)\n", D.w, D.h, D.bpp, len / 1048576.0, D.driver, D.kind == 1 ? "KMS" : "fbdev");
    struct { const char *name; double v; const char *unit; } R[16];
    int nr = 0;
#define MEASURE(LBL, UNIT, expr, bytes) do { \
        done = 0; t = now_s(); \
        do { expr; done += (bytes); } while ((el = now_s() - t) < seconds && !g_stop); \
        R[nr].name = LBL; R[nr].v = mbps(done, el); R[nr].unit = UNIT; \
        printf("  %-44s %10.1f %s\n", LBL, R[nr].v, UNIT); nr++; } while (0)

    MEASURE("Zapis do bufora ramki (memset)", "MB/s", memset(mem, (int)(done & 0xFF), len), len);
    if (D.kind == 1) dirty(D.front);
    MEASURE("Kopiowanie RAM -> bufor ramki (memcpy)", "MB/s", memcpy(mem, ram, len), len);
    /* weryfikacja: dane w buforze maja byc tymi, ktore zapisano */
    size_t bad = 0;
    for (size_t i = 0; i < len; i += 4093) if (mem[i] != ram[i]) bad++;
    if (bad) fail("dane odczytane z bufora ramki roznia sie od zapisanych (%zu probek): uszkodzona pamiec karty albo magistrala", bad);
    double old = seconds;
    seconds = seconds > 1 ? 1 : seconds;  /* odczyt z pamieci karty bywa bardzo wolny */
    MEASURE("Odczyt bufora ramki -> RAM", "MB/s", memcpy(ram, mem, len), len);
    MEASURE("Kopiowanie w buforze ramki (polowa na polowe)", "MB/s", memmove(mem, mem + len / 2, len / 2), len / 2);
    seconds = old;

    /* wypelnianie prostokatow wprost w pamieci karty */
    if (D.bpp == 32) {
        uint32_t seed = 1;
        size_t pixels = 0;
        t = now_s();
        while ((el = now_s() - t) < seconds && !g_stop) {
            seed = seed * 1103515245u + 12345u;
            int w = 16 + (int)(seed >> 8) % 240, h = 16 + (int)(seed >> 16) % 240;
            int x = (int)(seed % (unsigned)(D.w - w > 0 ? D.w - w : 1)), y = (int)((seed >> 4) % (unsigned)(D.h - h > 0 ? D.h - h : 1));
            for (int yy = y; yy < y + h && yy < D.h; yy++) {
                uint32_t *row = (uint32_t *)(mem + (size_t)yy * D.pitch) + x;
                for (int xx = 0; xx < w && x + xx < D.w; xx++) row[xx] = seed;
            }
            pixels += (size_t)w * (size_t)h;
        }
        R[nr].name = "Wypelnianie prostokatow"; R[nr].v = pixels / el / 1e6; R[nr].unit = "Mpix/s";
        printf("  %-44s %10.1f %s\n", R[nr].name, R[nr].v, R[nr].unit); nr++;
        if (D.kind == 1) dirty(D.front);
    }

    /* pelne przerysowanie ekranu: obraz w RAM + kopia do karty, bez czekania na odswiezanie */
    int frames = 0;
    t = now_s();
    while ((el = now_s() - t) < seconds && !g_stop) {
        for (int y = 0; y < D.h; y++) for (int x = 0; x < D.w; x++) g_canvas[(size_t)y * D.w + x] = (uint32_t)((x + frames * 4) & 255) * 0x010101;
        upload(mem);
        if (D.kind == 1) dirty(D.front);
        frames++;
    }
    R[nr].name = "Pelne przerysowanie ekranu (bez vsync)"; R[nr].v = frames / el; R[nr].unit = "kl./s";
    printf("  %-44s %10.1f %s\n", R[nr].name, R[nr].v, R[nr].unit); nr++;

    /* odswiezanie: zamiany buforow w vblank, rowne odstepy = plynny obraz */
    if (D.has_screen && D.kind == 1) {
        enum { MAXI = 2048 };
        static double iv[MAXI];
        int n = 0;
        double prev = 0;
        double end = now_s() + (seconds > 3 ? seconds : 3);
        while (now_s() < end && !g_stop && !g_flip_broken && n < MAXI) {
            int back = !D.front;
            g_flip_pending = 1;
            if (drmModePageFlip(D.fd, D.crtc_id, D.buf[back].fb_id, DRM_MODE_PAGE_FLIP_EVENT, NULL)) { g_flip_pending = 0; break; }
            if (!wait_flip()) { fail("karta nie zglasza vblank (zamiana buforow nie konczy sie): przerwania karty nie dzialaja"); break; }
            D.front = back;
            if (n) iv[n - 1] = g_flip_time - prev;
            prev = g_flip_time;
            n++;
        }
        if (n > 10) {
            /* srednia z mediany: pojedyncze opuszczone klatki nie zmieniaja wyniku, tylko sa liczone osobno */
            int m = n - 1, late = 0;
            double sum = 0, sum2 = 0;
            for (int i = 0; i < m; i++) { sum += iv[i]; sum2 += iv[i] * iv[i]; }
            double mean = sum / m, sd = sqrt(fmax(0, sum2 / m - mean * mean));
            for (int i = 0; i < m; i++) if (iv[i] > mean * 1.5) late++;
            double hz = 1.0 / mean;
            if (D.refresh > 0 && hz > D.refresh * 2) {
                /* zamiana buforow potwierdzona od razu: sterownik bez prawdziwego vblank (karta wirtualna, simpledrm) */
                printf("  Odswiezanie: sterownik %s nie czeka na vblank (%.0f zamian/s przy trybie %.0f Hz): pomiar odswiezania niemozliwy\n",
                       D.driver, hz, D.refresh);
                goto refresh_done;
            }
            R[nr].name = "Odswiezanie zmierzone (vsync)"; R[nr].v = hz; R[nr].unit = "Hz";
            printf("  %-44s %10.2f Hz (tryb: %.2f Hz), rozrzut odstepow %.2f ms, opuszczone klatki: %d z %d\n",
                   R[nr].name, hz, D.refresh, sd * 1000, late, m); nr++;
            if (D.refresh > 0 && fabs(hz / D.refresh - 1) > 0.05) warn("odswiezanie %.1f Hz zamiast %.1f Hz: monitor lub karta pracuja w innym trybie niz zgloszony", hz, D.refresh);
            if (late > m / 20) warn("opuszczone klatki: %d z %d (przerwania vblank przychodza nieregularnie)", late, m);
        } else if (!g_failed && !g_flip_broken) {
            printf("  Odswiezanie: sterownik nie obsluguje zamiany buforow, pominieto\n");
        }
    refresh_done:;
    } else if (D.kind == 2) {
        __u32 crt = 0;
        int n = 0;
        double t0 = now_s();
        while (n < 60 && ioctl(D.fd, FBIO_WAITFORVSYNC, &crt) == 0) n++;
        if (n == 60) { double hz = n / (now_s() - t0); printf("  %-44s %10.2f Hz\n", "Odswiezanie zmierzone (FBIO_WAITFORVSYNC)", hz); }
        else printf("  Odswiezanie: bufor ramki nie podaje vsync, pominieto\n");
    }
    printf("\n== Wyniki\n");
    for (int i = 0; i < nr; i++) printf("%-46s %10.1f %s\n", R[i].name, R[i].v, R[i].unit);
    printf("Grafika 2D tu to praca procesora i magistrali z pamiecia obrazu karty (tak dziala konsola, VESA i wiekszosc\n"
           "prostych sterownikow). Przyspieszenie 2D starych kart (blitter) uzywaja tylko sterowniki X11 i nie jest mierzone.\n");
    free(ram);
    return g_failed;
#undef MEASURE
}

/* ------------------------------------------------------------------ pamiec przez bufory ramki */

static const char *vram_drivers[] = {"amdgpu", "radeon", "nouveau", "mgag200", "ast", "bochs-drm", "bochs", "vboxvideo", "vmwgfx", "qxl", NULL};

static int cmd_vram(int mb, int inject_bit) {
    int real_vram = 0;
    if (D.kind == 2) real_vram = !strstr(D.driver, "drmfb");
    else for (int i = 0; vram_drivers[i]; i++) if (!strcmp(D.driver, vram_drivers[i])) real_vram = 1;
    struct region { uint8_t *p; size_t len; struct buffer b; } reg[512];
    int nreg = 0;
    size_t total = 0, limit = (size_t)mb << 20;
    if (D.kind == 2) {
        reg[nreg].p = D.fbmem; reg[nreg].len = D.fblen; total = D.fblen; nreg++;
        printf("Pamiec: bufor ramki %s (%s), %.1f MiB widoczne dla systemu\n", D.path, D.driver, D.fblen / 1048576.0);
    } else {
        /* bufory po 4 MiB, az sterownik odmowi albo do limitu */
        while (total < limit && nreg < 512) {
            struct buffer b = {0};
            if (create_buffer(D.fd, 1024, 1024, 32, &b)) { destroy_buffer(D.fd, &b); break; }
            reg[nreg].p = b.map; reg[nreg].len = (size_t)b.size; reg[nreg].b = b;
            total += (size_t)b.size; nreg++;
        }
        printf("Pamiec: %d buforow sterownika %s, razem %.0f MiB (limit %d MiB)\n", nreg, D.driver, total / 1048576.0, mb);
    }
    if (!total) { fail("sterownik nie przydzielil zadnego bufora"); return 2; }
    if (!real_vram)
        printf("UWAGA: sterownik %s trzyma bufory w RAM systemowym (karta zintegrowana albo kopia obrazu, np. simpledrm):\n"
               "       test sprawdza wtedy te bufory i droge do nich, a nie pamiec karty. Prawdziwa VRAM: radeon, amdgpu, nouveau,\n"
               "       mgag200, ast albo bufor ramki VESA (pozycja menu 'grafika VESA').\n", D.driver);
    static const struct { const char *name; uint32_t v; int kind; } T[] = {
        {"same zera", 0, 0}, {"same jedynki", 0xFFFFFFFFu, 0}, {"szachownica 0x55", 0x55555555u, 0}, {"szachownica 0xAA", 0xAAAAAAAAu, 0},
        {"wedrujaca jedynka", 0, 1}, {"wlasny adres", 0, 2}, {"losowy", 0x9E3779B9u, 3}};
    uint64_t errors = 0, bitc[32] = {0};
    int printed = 0;
    size_t lo = (size_t)-1, hi = 0;
    double start = now_s();
    for (size_t t = 0; t < sizeof T / sizeof *T && !g_stop; t++) {
        double t0 = now_s();
        uint64_t terr = 0;
        for (int pass = 0; pass < 2; pass++) {  /* 0 zapis, 1 odczyt */
            size_t base = 0;
            uint32_t x = T[t].v ^ 0x12345u;
            for (int r = 0; r < nreg && !g_stop; r++) {
                volatile uint32_t *m = (volatile uint32_t *)reg[r].p;
                size_t words = reg[r].len / 4;
                for (size_t i = 0; i < words; i++) {
                    uint32_t want;
                    switch (T[t].kind) {
                    case 1: want = 1u << ((base / 4 + i) & 31); break;
                    case 2: want = (uint32_t)(base + i * 4); break;
                    case 3: x ^= x << 13; x ^= x >> 17; x ^= x << 5; want = x; break;
                    default: want = T[t].v;
                    }
                    if (!pass) { m[i] = want; continue; }
                    uint32_t got = m[i];
                    if (inject_bit >= 0 && r == nreg / 2 && i == words / 2) got ^= 1u << (inject_bit & 31);
                    if (got != want) {
                        uint32_t diff = got ^ want;
                        errors++; terr++;
                        for (int b = 0; b < 32; b++) if ((diff >> b) & 1) bitc[b]++;
                        size_t off = base + i * 4;
                        if (off < lo) lo = off;
                        if (off > hi) hi = off;
                        if (printed < 20) {
                            printf("BLAD %s: przesuniecie 0x%08zx (%.2f MiB), oczekiwano 0x%08x, odczytano 0x%08x, bity 0x%08x\n",
                                   T[t].name, off, off / 1048576.0, want, got, diff);
                            printed++;
                        }
                    }
                }
                if (D.kind == 1 && reg[r].b.fb_id) dirty(0);
                base += reg[r].len;
            }
        }
        double el = now_s() - t0;
        printf("  %-20s %6.1f s, %.0f MB/s, bledow: %llu\n", T[t].name, el, el > 0 ? 2.0 * total / el / 1e6 : 0.0, (unsigned long long)terr);
    }
    printf("\nPodsumowanie: %.0f MiB, czas %.0f s, bledow: %llu\n", total / 1048576.0, now_s() - start, (unsigned long long)errors);
    if (errors) {
        printf("Zakres przesuniec z bledami: 0x%08zx - 0x%08zx\n", lo, hi);
        printf("Bity z bledami (w slowie 32-bitowym):");
        for (int b = 0; b < 32; b++) if (bitc[b]) printf(" %d", b);
        printf("\n");
        int nb = 0;
        for (int b = 0; b < 32; b++) nb += bitc[b] != 0;
        if (nb <= 8) printf("Bledy w kilku bitach pod stalymi adresami: typowe uszkodzenie jednego ukladu pamieci lub jego polaczenia.\n");
        else printf("Bledy w wielu bitach: raczej przegrzanie, podkrecanie, zasilanie albo magistrala.\n");
        fail("wykryto bledy pamieci bufora ramki");
    } else if (!g_stop) {
        printf("Nie wykryto bledow w sprawdzonej pamieci.\n");
    }
    for (int r = 0; r < nreg; r++) if (D.kind == 1) destroy_buffer(D.fd, &reg[r].b);
    return g_stop ? 3 : g_failed;
}

/* ------------------------------------------------------------------ info */

static int cmd_info(void) {
    int any = 0;
    for (int i = 0; i < 16; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/dri/card%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        any = 1;
        drmVersionPtr v = drmGetVersion(fd);
        printf("== %s: sterownik %s (%s)\n", path, v ? v->name : "?", v ? v->desc : "?");
        if (v) drmFreeVersion(v);
        drmModeRes *res = drmModeGetResources(fd);
        if (!res) { printf("   bez wyjsc obrazu (karta tylko do obliczen albo sterownik bez KMS)\n"); close(fd); continue; }
        uint64_t dumb = 0, prefer = 0;
        drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &dumb);
        drmGetCap(fd, DRM_CAP_DUMB_PREFERRED_DEPTH, &prefer);
        printf("   wyjscia: %d, kontrolery obrazu (CRTC): %d, bufory 2D: %s, zalecana glebia: %llu bit\n", res->count_connectors, res->count_crtcs,
               dumb ? "tak" : "nie", (unsigned long long)prefer);
        for (int c = 0; c < res->count_connectors; c++) {
            drmModeConnector *cn = drmModeGetConnector(fd, res->connectors[c]);
            if (!cn) continue;
            char mon[64];
            edid_name(fd, cn->connector_id, mon, sizeof mon);
            printf("   %s-%u: %s", conn_type(cn->connector_type), cn->connector_type_id,
                   cn->connection == DRM_MODE_CONNECTED ? "PODLACZONY" : cn->connection == DRM_MODE_DISCONNECTED ? "nic nie podlaczono" : "stan nieznany");
            if (cn->connection == DRM_MODE_CONNECTED) {
                printf(", monitor %s", *mon ? mon : "bez EDID");
                if (cn->mmWidth) printf(", %ux%u mm", cn->mmWidth, cn->mmHeight);
                printf("\n      tryby:");
                for (int m = 0; m < cn->count_modes && m < 12; m++)
                    printf(" %dx%d@%u%s", cn->modes[m].hdisplay, cn->modes[m].vdisplay, cn->modes[m].vrefresh,
                           cn->modes[m].type & DRM_MODE_TYPE_PREFERRED ? "*" : "");
                if (cn->count_modes > 12) printf(" (+%d)", cn->count_modes - 12);
                if (!*mon && cn->connector_type != DRM_MODE_CONNECTOR_VIRTUAL) printf("\n      brak EDID: monitor nie przekazuje danych (kabel bez linii DDC, przejsciowka, uszkodzony port)");
            }
            printf("\n");
            drmModeFreeConnector(cn);
        }
        drmModeFreeResources(res);
        close(fd);
    }
    for (int i = 0; i < 8; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/fb%d", i);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        struct fb_fix_screeninfo fix;
        struct fb_var_screeninfo var;
        if (!ioctl(fd, FBIOGET_FSCREENINFO, &fix) && !ioctl(fd, FBIOGET_VSCREENINFO, &var)) {
            any = 1;
            printf("== %s: %.16s, %ux%u, %u bit, pamiec %.1f MiB\n", path, fix.id, var.xres, var.yres, var.bits_per_pixel, fix.smem_len / 1048576.0);
        }
        close(fd);
    }
    if (!any) { fail("brak urzadzenia obrazu (DRM ani bufora ramki): sterownik karty nie dziala albo start w trybie tekstowym bez VESA"); return 1; }
    return 0;
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) goto usage;
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    const char *cmd = argv[1], *dev = NULL, *tty = NULL;
    double seconds = 0;
    int mb = 256, inject = -1;
    for (int i = 2; i < argc; i++) {
        if (i + 1 >= argc) goto usage;
        if (!strcmp(argv[i], "--device")) dev = argv[++i];
        else if (!strcmp(argv[i], "--tty")) tty = argv[++i];
        else if (!strcmp(argv[i], "--seconds")) seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--mb")) mb = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--inject-bit")) inject = atoi(argv[++i]);
        else goto usage;
    }
    if (!strcmp(cmd, "info")) return cmd_info();
    int need_screen = !strcmp(cmd, "patterns");
    if (strcmp(cmd, "patterns") && strcmp(cmd, "bench") && strcmp(cmd, "vram")) goto usage;
    int opened = 0;
    if (!dev || !strncmp(dev, "/dev/dri/", 9)) opened = open_kms(dev, need_screen);
    if (!opened && (!dev || !strncmp(dev, "/dev/fb", 7))) opened = open_fbdev(dev && !strncmp(dev, "/dev/fb", 7) ? dev : NULL);
    if (!opened) {
        printf("BLAD: brak obrazu do testu: nie ma karty KMS z podlaczonym monitorem ani bufora ramki /dev/fb.\n"
               "Sprawdz kabel i monitor, a dla starych kart bez sterownika uzyj pozycji menu 'grafika VESA'.\n");
        return 2;
    }
    printf("Obraz: %s, sterownik %s, %s%s%s, %dx%d", D.path, D.driver, D.output, *D.monitor ? ", monitor " : "", D.monitor, D.w, D.h);
    if (D.refresh > 0) printf(" @ %.2f Hz", D.refresh);
    printf("\n");
    char vtpath[32];
    if (D.kind == 1 && D.crtc_id && !tty && drmIsMaster(D.fd) != 1 && vt_switch_free(vtpath, sizeof vtpath)) {
        drmSetMaster(D.fd);
        tty = vtpath;
        printf("Ekran byl zajety (panel na monitorze): test na wolnej konsoli %s, potem powrot.\n", vtpath);
    }
    if (D.kind == 1 && D.crtc_id && !set_screen()) { close_display(); vt_restore(); return 2; }
    if (D.kind == 1 && !D.crtc_id) {
        printf("Brak podlaczonego monitora: test bez obrazu, w buforze w pamieci karty.\n");
        if (create_buffer(D.fd, D.w, D.h, 32, &D.buf[0])) { fail("nie mozna utworzyc bufora"); close_display(); return 2; }
        D.bpp = 32; D.pitch = (int)D.buf[0].pitch;
    }
    g_canvas = xmalloc((size_t)D.w * D.h * 4);
    memset(g_canvas, 0, (size_t)D.w * D.h * 4);
    font_init();
    tty_open(tty);
    int rc;
    if (!strcmp(cmd, "patterns")) rc = cmd_patterns(seconds > 0 ? seconds : 6);
    else if (!strcmp(cmd, "bench")) rc = cmd_bench(seconds > 0 ? seconds : 2);
    else rc = cmd_vram(mb, inject);
    tty_close();
    close_display();
    vt_restore();
    if (g_stop && rc == 0) rc = 3;
    return rc;
usage:
    printf("uzycie: aptester-gfx2d info | patterns [--seconds N] | bench [--seconds N] | vram [--mb N] [--inject-bit B]\n"
           "        [--device /dev/dri/cardN|/dev/fbN] [--tty /dev/ttyN]\n");
    return 2;
}
