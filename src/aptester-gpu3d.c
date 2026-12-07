/*
 * aptester-gpu3d: progresywny test GPU na monitorze.
 *
 * Scena rosnie z czasem: szescian, czajnik, czaszka, a potem coraz wiecej instancji tych obiektow,
 * az sredni FPS etapu spadnie do wartosci docelowej (domyslnie 1 FPS). Program mierzy FPS, czas
 * klatki na GPU, obciazenie GPU, VRAM, temperatury, moc i liczbe wierzcholkow, a na koniec zapisuje
 * wszystkie ustawienia i pomiary do pliku JSON oraz CSV.
 *
 * Renderowanie: OpenGL 3.3 (rasteryzacja, MSAA, SSAA, cienie, SSAO, swiatla), 4.0 (teselacja),
 * 4.3 (sledzenie promieni i sciezek w shaderach obliczeniowych, BVH dwupoziomowe). Sledzenie
 * promieni dziala na shaderach, wiec na kazdej karcie z OpenGL 4.3, bez rdzeni RT.
 *
 * Okno: SDL3 (w wersji archeo SDL2). Sterownik wideo wybiera zmienna SDL_VIDEO_DRIVER (kmsdrm, wayland). Gdy okna nie da sie
 * otworzyc (np. brak monitora), program renderuje poza ekranem i mierzy dalej.
 *
 * Komunikaty tylko ASCII, jak w pozostalych narzedziach APTester.
 *
 * Kod wyjscia: 0 osiagnieto docelowy FPS, 1 test skonczyl sie wczesniej (limit czasu lub obiektow),
 * 2 blad (OpenGL, shadery, pamiec), 3 przerwano (Esc, SIGTERM), 4 przegrzanie karty.
 */
#define _GNU_SOURCE
#ifdef APTESTER_SDL2
/* Wersja archeo (Debian 12, 32 bity) ma tylko SDL2: ponizsze funkcje ukrywaja roznice miedzy SDL2 i SDL3. */
#include <SDL2/SDL.h>
#define GL_GLEXT_PROTOTYPES 1
#include <SDL2/SDL_opengl.h>
#define SDL_HINT_VIDEO_DRIVER SDL_HINT_VIDEODRIVER
#define SDL_EVENT_QUIT SDL_QUIT
#define SDL_EVENT_KEY_DOWN SDL_KEYDOWN
#define SDLK_Q SDLK_q
#define SDLK_H SDLK_h
#define EVENT_KEY(e) ((e).key.keysym.sym)
static int sdl_init_video(void) { return SDL_Init(SDL_INIT_VIDEO) == 0; }
static int sdl_desktop_size(int *w, int *h) {
  SDL_DisplayMode dm;
  if (SDL_GetDesktopDisplayMode(0, &dm) != 0 || dm.w <= 0 || dm.h <= 0) return 0;
  *w = dm.w; *h = dm.h;
  return 1;
}
static SDL_Window *sdl_create_window(const char *title, int w, int h, int fullscreen) {
  return SDL_CreateWindow(title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, w, h,
                          SDL_WINDOW_OPENGL | (fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
}
static void sdl_sync_window(SDL_Window *win) { (void)win; }
static void sdl_pixel_size(SDL_Window *win, int *w, int *h) { SDL_GL_GetDrawableSize(win, w, h); }
static void sdl_hide_cursor(void) { SDL_ShowCursor(SDL_DISABLE); }
static void sdl_gl_destroy(SDL_GLContext ctx) { SDL_GL_DeleteContext(ctx); }
static int sdl_resize_event(const SDL_Event *e) {
  return e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED;
}
#else
#include <SDL3/SDL.h>
#define GL_GLEXT_PROTOTYPES 1
#include <SDL3/SDL_opengl.h>
#define EVENT_KEY(e) ((e).key.key)
static int sdl_init_video(void) { return SDL_Init(SDL_INIT_VIDEO); }
static int sdl_desktop_size(int *w, int *h) {
  const SDL_DisplayMode *dm = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay());
  if (!dm || dm->w <= 0 || dm->h <= 0) return 0;
  *w = dm->w; *h = dm->h;
  return 1;
}
static SDL_Window *sdl_create_window(const char *title, int w, int h, int fullscreen) {
  return SDL_CreateWindow(title, w, h, SDL_WINDOW_OPENGL | (fullscreen ? SDL_WINDOW_FULLSCREEN : 0));
}
static void sdl_sync_window(SDL_Window *win) { SDL_SyncWindow(win); }
static void sdl_pixel_size(SDL_Window *win, int *w, int *h) { SDL_GetWindowSizeInPixels(win, w, h); }
static void sdl_hide_cursor(void) { SDL_HideCursor(); }
static void sdl_gl_destroy(SDL_GLContext ctx) { SDL_GL_DestroyContext(ctx); }
static int sdl_resize_event(const SDL_Event *e) { return e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED; }
#endif
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb/stb_truetype.h>

#define PROGRAM_VERSION "1.0"
#define MAX_LIGHTS 32
#define MAX_INSTANCES (1u << 22)
#define INST_FLOATS 12 /* posScale, rot(cos, sin, mesh, 0), color(rgb, roughness) */

/* ------------------------------------------------------------------ narzedzia */

static volatile sig_atomic_t g_stop;
static int g_overheat;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void die(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  fputs("BLAD: ", stdout);
  vprintf(fmt, ap);
  fputc('\n', stdout);
  va_end(ap);
  fflush(stdout);
  exit(2);
}

static void *xmalloc(size_t n) {
  void *p = malloc(n ? n : 1);
  if (!p) die("brak pamieci RAM (%zu B)", n);
  return p;
}
static void *xcalloc(size_t n, size_t s) {
  void *p = calloc(n ? n : 1, s ? s : 1);
  if (!p) die("brak pamieci RAM (%zu B)", n * s);
  return p;
}
static void *xrealloc(void *p, size_t n) {
  p = realloc(p, n ? n : 1);
  if (!p) die("brak pamieci RAM (%zu B)", n);
  return p;
}

static uint32_t hash32(uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
  return x;
}
static float hashf(uint32_t x) { return (hash32(x) & 0xffffff) / 16777216.0f; }

/* Liczba z odstepami tysiecy: 1 234 567. Bufor rotacyjny, wiec kilka wywolan w jednym printf. */
static const char *grp(double v) {
  static char bufs[8][40];
  static int k;
  char *out = bufs[k++ & 7], tmp[40];
  long long n = llround(v);
  int neg = n < 0;
  if (neg) n = -n;
  snprintf(tmp, sizeof tmp, "%lld", n);
  int len = (int)strlen(tmp), o = 0;
  if (neg) out[o++] = '-';
  for (int i = 0; i < len; i++) {
    if (i && (len - i) % 3 == 0) out[o++] = ' ';
    out[o++] = tmp[i];
  }
  out[o] = 0;
  return out;
}

/* ------------------------------------------------------------------ wektory i macierze */

typedef struct { float x, y, z; } v3;
static v3 V(float x, float y, float z) { return (v3){x, y, z}; }
static v3 add(v3 a, v3 b) { return V(a.x + b.x, a.y + b.y, a.z + b.z); }
static v3 sub(v3 a, v3 b) { return V(a.x - b.x, a.y - b.y, a.z - b.z); }
static v3 mul(v3 a, float s) { return V(a.x * s, a.y * s, a.z * s); }
static float dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 cross(v3 a, v3 b) { return V(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static float len(v3 a) { return sqrtf(dot(a, a)); }
static v3 norm(v3 a) { float l = len(a); return l > 0 ? mul(a, 1.0f / l) : a; }
static v3 vabs(v3 a) { return V(fabsf(a.x), fabsf(a.y), fabsf(a.z)); }
static v3 vmax(v3 a, float m) { return V(fmaxf(a.x, m), fmaxf(a.y, m), fmaxf(a.z, m)); }
static float clampf(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static float mixf(float a, float b, float t) { return a + (b - a) * t; }

typedef struct { float m[16]; } mat4; /* kolumnowo, jak w OpenGL */
static mat4 mat_mul(mat4 a, mat4 b) {
  mat4 r;
  for (int c = 0; c < 4; c++)
    for (int rr = 0; rr < 4; rr++) {
      float s = 0;
      for (int k = 0; k < 4; k++) s += a.m[k * 4 + rr] * b.m[c * 4 + k];
      r.m[c * 4 + rr] = s;
    }
  return r;
}
static mat4 mat_perspective(float fovy, float aspect, float n, float f) {
  mat4 r = {{0}};
  float t = 1.0f / tanf(fovy * 0.5f);
  r.m[0] = t / aspect; r.m[5] = t; r.m[10] = (f + n) / (n - f); r.m[11] = -1; r.m[14] = 2 * f * n / (n - f);
  return r;
}
static mat4 mat_ortho(float l, float r_, float b, float t, float n, float f) {
  mat4 r = {{0}};
  r.m[0] = 2 / (r_ - l); r.m[5] = 2 / (t - b); r.m[10] = -2 / (f - n);
  r.m[12] = -(r_ + l) / (r_ - l); r.m[13] = -(t + b) / (t - b); r.m[14] = -(f + n) / (f - n); r.m[15] = 1;
  return r;
}
static mat4 mat_lookat(v3 eye, v3 at, v3 up) {
  v3 f = norm(sub(at, eye)), s = norm(cross(f, up)), u = cross(s, f);
  mat4 r = {{s.x, u.x, -f.x, 0, s.y, u.y, -f.y, 0, s.z, u.z, -f.z, 0, -dot(s, eye), -dot(u, eye), dot(f, eye), 1}};
  return r;
}
static mat4 mat_inverse(mat4 in) {
  const float *m = in.m;
  float inv[16], det;
  inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
  inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
  inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
  inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
  inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
  inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
  inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
  inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
  inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
  inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
  inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
  inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
  inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
  inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
  inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
  inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
  det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  mat4 r;
  det = det != 0 ? 1.0f / det : 0;
  for (int i = 0; i < 16; i++) r.m[i] = inv[i] * det;
  return r;
}

/* ------------------------------------------------------------------ ustawienia */

typedef struct {
  int mode;            /* 0 rasteryzacja, 1 rasteryzacja + sledzenie promieni, 2 sledzenie sciezek */
  int msaa;            /* 0, 2, 4, 8, 16 */
  float scale;         /* skala rozdzielczosci renderowania; >1 to SSAA */
  int res_w, res_h;    /* 0 = rozdzielczosc ekranu */
  int tess;            /* poziom teselacji, 1 = wylaczona */
  float displace;      /* amplituda przemieszczenia przy teselacji */
  int shadow;          /* rozmiar mapy cieni, 0 = brak */
  int pcf;             /* promien filtrowania cieni */
  int ssao;            /* probki SSAO, 0 = brak */
  int lights;          /* swiatla punktowe */
  int rt_spp;          /* promienie (probki) na piksel */
  int rt_bounces;      /* odbicia */
  int rt_ao;           /* promienie AO na probke (tryb 1) */
  int rt_shadows;      /* cienie promieniami (tryb 1) */
  int rt_reflections;  /* odbicia promieniami (tryb 1) */
  int auto_spp;        /* zwiekszanie probek, gdy przybywanie obiektow nie obniza FPS */
  float detail;        /* mnoznik gestosci siatek */
  float step_seconds;
  float target_fps;
  float max_minutes;
  char out_dir[256];
  char screenshot[256]; /* tylko do testow programu: zrzut ostatniej klatki kazdego etapu (PPM) */
  int start_stage;      /* tylko do testow programu */
  int max_stages;       /* tylko do testow programu */
  int hud;
  float camera;         /* tylko do testow programu: staly kat kamery w stopniach, -1 = obrot */
  int debug_rt;         /* tylko do testow programu: 1 NaN, 2 AO, 3 odbicia */
} Settings;

static Settings S = {
  .mode = 0, .msaa = 4, .scale = 1.0f, .tess = 1, .displace = 0.02f, .shadow = 2048, .pcf = 1, .ssao = 16,
  .lights = 8, .rt_spp = 1, .rt_bounces = 2, .rt_ao = 2, .rt_shadows = 1, .rt_reflections = 1, .auto_spp = 1,
  .detail = 1.0f, .step_seconds = 8, .target_fps = 1, .max_minutes = 30, .out_dir = "/run/aptester/results",
  .hud = 1, .camera = -1,
};
static const char *MODE_NAME[] = {"rasteryzacja", "rasteryzacja + sledzenie promieni", "sledzenie sciezek"};
static const char *MODE_ID[] = {"raster", "rt", "pt"};
static char g_res_txt[32] = "native"; /* rozdzielczosc tak, jak ja podano */

static void usage(void) {
  puts("Uzycie: aptester-gpu3d [opcje]\n"
       "  --mode=raster|rt|pt      rasteryzacja / + sledzenie promieni / sledzenie sciezek\n"
       "  --msaa=0|2|4|8|16        wielopróbkowy antyaliasing\n"
       "  --scale=0.5..2           skala rozdzielczosci renderowania (powyzej 1: SSAA)\n"
       "  --resolution=native|WxH  rozdzielczosc renderowania\n"
       "  --tess=1..64             poziom teselacji (1 = wylaczona), --displace=A\n"
       "  --shadows=0|1024|2048|4096|8192, --pcf=0..3\n"
       "  --ssao=0|8|16|32|64      probki okluzji otoczenia (rasteryzacja)\n"
       "  --lights=0..32           swiatla punktowe\n"
       "  --rt-spp=1..64 --rt-bounces=1..8 --rt-ao=0..16 --rt-shadows=0|1 --rt-reflections=0|1\n"
       "  --auto-spp=0|1           wiecej probek, gdy przybywanie obiektow nie obniza FPS (rt, pt)\n"
       "  --detail=0.5..2          gestosc siatek obiektow\n"
       "  --step-seconds=S --target-fps=F --max-minutes=M --out-dir=DIR --hud=0|1");
}

static int parse_args(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    char *a = argv[i], *v = strchr(a, '=');
    if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(); exit(0); }
    if (strncmp(a, "--", 2) || !v) { printf("BLAD: nieznany argument: %s\n", a); return 0; }
    *v++ = 0;
    a += 2;
    if (!strcmp(a, "mode")) {
      if (!strcmp(v, "raster")) S.mode = 0;
      else if (!strcmp(v, "rt")) S.mode = 1;
      else if (!strcmp(v, "pt")) S.mode = 2;
      else { printf("BLAD: nieznany tryb: %s\n", v); return 0; }
    } else if (!strcmp(a, "msaa")) S.msaa = atoi(v);
    else if (!strcmp(a, "scale")) S.scale = clampf((float)atof(v), 0.25f, 4.0f);
    else if (!strcmp(a, "resolution")) {
      if (strcmp(v, "native") && sscanf(v, "%dx%d", &S.res_w, &S.res_h) != 2) { printf("BLAD: rozdzielczosc: %s\n", v); return 0; }
      snprintf(g_res_txt, sizeof g_res_txt, "%s", v);
    } else if (!strcmp(a, "tess")) S.tess = (int)clampf((float)atoi(v), 1, 64);
    else if (!strcmp(a, "displace")) S.displace = clampf((float)atof(v), 0, 0.2f);
    else if (!strcmp(a, "shadows")) S.shadow = atoi(v);
    else if (!strcmp(a, "pcf")) S.pcf = (int)clampf((float)atoi(v), 0, 3);
    else if (!strcmp(a, "ssao")) S.ssao = (int)clampf((float)atoi(v), 0, 128);
    else if (!strcmp(a, "lights")) S.lights = (int)clampf((float)atoi(v), 0, MAX_LIGHTS);
    else if (!strcmp(a, "rt-spp")) S.rt_spp = (int)clampf((float)atoi(v), 1, 64);
    else if (!strcmp(a, "rt-bounces")) S.rt_bounces = (int)clampf((float)atoi(v), 1, 8);
    else if (!strcmp(a, "rt-ao")) S.rt_ao = (int)clampf((float)atoi(v), 0, 16);
    else if (!strcmp(a, "rt-shadows")) S.rt_shadows = atoi(v) != 0;
    else if (!strcmp(a, "rt-reflections")) S.rt_reflections = atoi(v) != 0;
    else if (!strcmp(a, "auto-spp")) S.auto_spp = atoi(v) != 0;
    else if (!strcmp(a, "detail")) S.detail = clampf((float)atof(v), 0.3f, 2.5f);
    else if (!strcmp(a, "step-seconds")) S.step_seconds = clampf((float)atof(v), 0.5f, 600);
    else if (!strcmp(a, "target-fps")) S.target_fps = clampf((float)atof(v), 0.05f, 1000);
    else if (!strcmp(a, "max-minutes")) S.max_minutes = clampf((float)atof(v), 0.1f, 600);
    else if (!strcmp(a, "out-dir")) snprintf(S.out_dir, sizeof S.out_dir, "%s", v);
    else if (!strcmp(a, "screenshot")) snprintf(S.screenshot, sizeof S.screenshot, "%s", v);
    else if (!strcmp(a, "start-stage")) S.start_stage = atoi(v);
    else if (!strcmp(a, "max-stages")) S.max_stages = atoi(v);
    else if (!strcmp(a, "hud")) S.hud = atoi(v) != 0;
    else if (!strcmp(a, "camera")) S.camera = (float)atof(v);
    else if (!strcmp(a, "debug-rt")) S.debug_rt = atoi(v);
    else { printf("BLAD: nieznana opcja: --%s\n", a); return 0; }
  }
  if (S.msaa == 1 || S.msaa < 0) S.msaa = 0;
  if (S.shadow < 0) S.shadow = 0;
  return 1;
}

/* ------------------------------------------------------------------ siatki */

typedef struct {
  const char *name, *id;
  float *vtx;       /* pozycja xyz, normalna xyz */
  uint32_t *idx;
  int nv, nt;
  float radius;     /* promien otaczajacej sfery wokol (0,0,0) */
  float bottom;     /* najnizsze y */
} Mesh;

enum { MESH_CUBE, MESH_TEAPOT, MESH_SKULL, MESH_GROUND, MESH_COUNT };
static Mesh g_mesh[MESH_COUNT];

static void mesh_finish(Mesh *m, float extent) {
  /* srodek prostopadloscianu otaczajacego w (0,0,0), najwiekszy wymiar = extent */
  v3 mn = V(1e30f, 1e30f, 1e30f), mx = V(-1e30f, -1e30f, -1e30f);
  for (int i = 0; i < m->nv; i++) {
    float *p = m->vtx + i * 6;
    mn = V(fminf(mn.x, p[0]), fminf(mn.y, p[1]), fminf(mn.z, p[2]));
    mx = V(fmaxf(mx.x, p[0]), fmaxf(mx.y, p[1]), fmaxf(mx.z, p[2]));
  }
  v3 c = mul(add(mn, mx), 0.5f), e = sub(mx, mn);
  float s = extent / fmaxf(e.x, fmaxf(e.y, e.z));
  m->radius = 0;
  m->bottom = 1e30f;
  for (int i = 0; i < m->nv; i++) {
    float *p = m->vtx + i * 6;
    for (int k = 0; k < 3; k++) p[k] = (p[k] - (&c.x)[k]) * s;
    m->radius = fmaxf(m->radius, sqrtf(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]));
    m->bottom = fminf(m->bottom, p[1]);
  }
}

static void make_cube(Mesh *m) {
  static const float n[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
  m->name = "szescian"; m->id = "cube";
  m->nv = 24; m->nt = 12;
  m->vtx = xmalloc(sizeof(float) * 6 * 24);
  m->idx = xmalloc(sizeof(uint32_t) * 36);
  for (int f = 0; f < 6; f++) {
    v3 N = V(n[f][0], n[f][1], n[f][2]);
    v3 a = fabsf(N.y) > 0.5f ? V(1, 0, 0) : V(0, 1, 0);
    v3 u = cross(a, N), w = cross(N, u);
    for (int k = 0; k < 4; k++) {
      float su = (k == 1 || k == 2) ? 1 : -1, sw = (k >= 2) ? 1 : -1;
      v3 p = add(N, add(mul(u, su), mul(w, sw)));
      float *o = m->vtx + (f * 4 + k) * 6;
      o[0] = p.x * 0.5f; o[1] = p.y * 0.5f; o[2] = p.z * 0.5f; o[3] = N.x; o[4] = N.y; o[5] = N.z;
    }
    uint32_t b = f * 4, *t = m->idx + f * 6;
    t[0] = b; t[1] = b + 1; t[2] = b + 2; t[3] = b; t[4] = b + 2; t[5] = b + 3;
    /* kierunek obiegu na zewnatrz */
    float *p0 = m->vtx + b * 6, *p1 = p0 + 6, *p2 = p0 + 12;
    v3 tn = cross(sub(V(p1[0], p1[1], p1[2]), V(p0[0], p0[1], p0[2])), sub(V(p2[0], p2[1], p2[2]), V(p0[0], p0[1], p0[2])));
    if (dot(tn, N) < 0) { t[1] = b + 2; t[2] = b + 1; t[4] = b + 3; t[5] = b + 2; }
  }
  mesh_finish(m, 0.8f);
}

static void make_ground(Mesh *m) {
  static const float v[4][6] = {{-1, 0, -1, 0, 1, 0}, {1, 0, -1, 0, 1, 0}, {1, 0, 1, 0, 1, 0}, {-1, 0, 1, 0, 1, 0}};
  static const uint32_t i[6] = {0, 2, 1, 0, 3, 2};
  m->name = "podloze"; m->id = "ground";
  m->nv = 4; m->nt = 2;
  m->vtx = xmalloc(sizeof v);
  m->idx = xmalloc(sizeof i);
  memcpy(m->vtx, v, sizeof v);
  memcpy(m->idx, i, sizeof i);
  m->radius = 1.5f;
  m->bottom = 0;
}

/* Funkcje odleglosci (SDF): ujemne wewnatrz bryly. */
static float sd_sphere(v3 p, float r) { return len(p) - r; }
static float sd_ellipsoid(v3 p, v3 r) {
  float k0 = len(V(p.x / r.x, p.y / r.y, p.z / r.z));
  float k1 = len(V(p.x / (r.x * r.x), p.y / (r.y * r.y), p.z / (r.z * r.z)));
  return k1 > 0 ? k0 * (k0 - 1.0f) / k1 : -fminf(r.x, fminf(r.y, r.z));
}
static float sd_capsule(v3 p, v3 a, v3 b, float ra, float rb) {
  v3 pa = sub(p, a), ba = sub(b, a);
  float h = clampf(dot(pa, ba) / dot(ba, ba), 0, 1);
  return len(sub(pa, mul(ba, h))) - mixf(ra, rb, h);
}
static float sd_torus_xy(v3 p, float R, float r) { /* pierscien w plaszczyznie xy */
  float q = sqrtf(p.x * p.x + p.y * p.y) - R;
  return sqrtf(q * q + p.z * p.z) - r;
}
static float sd_torus_xz(v3 p, float R, float r) {
  float q = sqrtf(p.x * p.x + p.z * p.z) - R;
  return sqrtf(q * q + p.y * p.y) - r;
}
static float sd_rbox(v3 p, v3 b, float r) {
  v3 q = sub(vabs(p), b);
  return len(vmax(q, 0)) + fminf(fmaxf(q.x, fmaxf(q.y, q.z)), 0.0f) - r;
}
static float smin(float a, float b, float k) {
  float h = clampf(0.5f + 0.5f * (b - a) / k, 0, 1);
  return mixf(b, a, h) - k * h * (1 - h);
}
static float smax(float a, float b, float k) { return -smin(-a, -b, k); }

static float sdf_teapot(v3 p) {
  float body = sd_ellipsoid(sub(p, V(0, 0, 0)), V(1.0f, 0.74f, 1.0f));
  body = smax(body, -0.56f - p.y, 0.06f);                      /* plaskie dno */
  float d = smin(body, sd_torus_xz(sub(p, V(0, -0.5f, 0)), 0.74f, 0.05f), 0.04f);
  d = smin(d, sd_torus_xz(sub(p, V(0, 0.48f, 0)), 0.68f, 0.045f), 0.03f); /* krawedz pokrywki */
  float lid = sd_ellipsoid(sub(p, V(0, 0.52f, 0)), V(0.64f, 0.24f, 0.64f));
  d = smin(d, lid, 0.03f);
  float knob = smin(sd_sphere(sub(p, V(0, 0.88f, 0)), 0.14f), sd_capsule(p, V(0, 0.7f, 0), V(0, 0.8f, 0), 0.06f, 0.06f), 0.04f);
  d = smin(d, knob, 0.04f);
  /* dziobek: trzy segmenty, coraz ciensze */
  float spout = sd_capsule(p, V(0.7f, -0.25f, 0), V(1.25f, 0.15f, 0), 0.21f, 0.13f);
  spout = smin(spout, sd_capsule(p, V(1.25f, 0.15f, 0), V(1.52f, 0.56f, 0), 0.13f, 0.09f), 0.06f);
  spout = smin(spout, sd_capsule(p, V(1.52f, 0.56f, 0), V(1.68f, 0.68f, 0), 0.09f, 0.11f), 0.03f);
  spout = smax(spout, -sd_sphere(sub(p, V(1.73f, 0.72f, 0)), 0.075f), 0.02f); /* otwor */
  d = smin(d, spout, 0.12f);
  float handle = sd_torus_xy(sub(p, V(-1.02f, 0.08f, 0)), 0.44f, 0.085f);
  d = smin(d, handle, 0.06f);
  return d;
}

static float sdf_skull(v3 p) {
  v3 m = V(fabsf(p.x), p.y, p.z); /* symetria lewo-prawo, twarz w strone +z */
  float d = sd_ellipsoid(sub(p, V(0, 0.2f, -0.1f)), V(0.72f, 0.75f, 0.9f));                        /* puszka mozgowa */
  d = smin(d, sd_ellipsoid(sub(p, V(0, -0.18f, 0.36f)), V(0.54f, 0.5f, 0.52f)), 0.2f);              /* twarz */
  d = smin(d, sd_capsule(m, V(0, 0.1f, 0.8f), V(0.4f, 0.1f, 0.64f), 0.09f, 0.08f), 0.08f);          /* luki brwiowe */
  d = smin(d, sd_ellipsoid(sub(m, V(0.42f, -0.26f, 0.52f)), V(0.18f, 0.13f, 0.22f)), 0.08f);        /* kosci policzkowe */
  d = smin(d, sd_capsule(m, V(0.5f, -0.24f, 0.42f), V(0.66f, -0.2f, -0.02f), 0.06f, 0.05f), 0.05f); /* luki jarzmowe */
  d = smax(d, -sd_ellipsoid(sub(m, V(0.82f, -0.12f, 0.12f)), V(0.2f, 0.3f, 0.34f)), 0.12f);        /* skronie */
  d = smax(d, -sd_ellipsoid(sub(m, V(0.62f, -0.64f, 0.3f)), V(0.25f, 0.26f, 0.42f)), 0.1f);         /* zwezenie dolu twarzy */
  d = smin(d, sd_ellipsoid(sub(p, V(0, -0.52f, 0.42f)), V(0.3f, 0.14f, 0.3f)), 0.1f);               /* szczeka */
  d = smax(d, -sd_ellipsoid(sub(m, V(0.24f, -0.04f, 0.82f)), V(0.17f, 0.16f, 0.3f)), 0.04f);        /* oczodoly */
  v3 pn = sub(p, V(0, -0.33f, 0.86f));
  d = smax(d, -sd_ellipsoid(pn, V(0.04f + fmaxf(0, -pn.y) * 0.4f, 0.12f, 0.24f)), 0.03f);          /* jama nosowa */
  d = smax(d, -sd_ellipsoid(sub(p, V(0, -0.665f, 0.56f)), V(0.3f, 0.045f, 0.3f)), 0.015f);          /* szpara ust */
  /* zuchwa: przedni luk, galezie do skroni, broda */
  v3 pj = sub(p, V(0, -0.74f, 0.16f));
  float jaw = smax(sd_torus_xz(pj, 0.36f, 0.1f), -pj.z - 0.02f, 0.05f);
  jaw = smin(jaw, sd_capsule(m, V(0.36f, -0.74f, 0.16f), V(0.5f, -0.3f, -0.1f), 0.09f, 0.07f), 0.06f);
  jaw = smin(jaw, sd_ellipsoid(sub(p, V(0, -0.8f, 0.5f)), V(0.14f, 0.1f, 0.08f)), 0.06f);
  d = smin(d, jaw, 0.03f);
  /* zeby: dwa rzedy na luku (powtorzenie katowe, jedna bryla na punkt) */
  v3 pt = sub(p, V(0, 0, 0.22f));
  float step = 0.17f, k = clampf(roundf(atan2f(pt.x, pt.z) / step), -5, 5);
  float ca = cosf(k * step), sa = sinf(k * step);
  v3 q = V(ca * pt.x - sa * pt.z, pt.y, sa * pt.x + ca * pt.z);
  float teeth = fminf(sd_rbox(sub(q, V(0, -0.615f, 0.36f)), V(0.026f, 0.045f, 0.03f), 0.012f),
                      sd_rbox(sub(q, V(0, -0.715f, 0.35f)), V(0.024f, 0.04f, 0.028f), 0.012f));
  return fminf(d, teeth);
}

typedef float (*SdfFn)(v3);

/* Siatka powierzchni metoda "surface nets": jeden wierzcholek na komorke przecieta powierzchnia,
 * czworokat na kazda krawedz siatki ze zmiana znaku. Normalne z gradientu SDF. */
static void make_sdf_mesh(Mesh *m, SdfFn f, v3 lo, v3 hi, int cells) {
  v3 e = sub(hi, lo);
  float h = fmaxf(e.x, fmaxf(e.y, e.z)) / cells;
  int nx = (int)ceilf(e.x / h), ny = (int)ceilf(e.y / h), nz = (int)ceilf(e.z / h);
  int px = nx + 1, py = ny + 1, pz = nz + 1;
  float *val = xmalloc(sizeof(float) * (size_t)px * py * pz);
#define VAL(i, j, k) val[((size_t)(k) * py + (j)) * px + (i)]
  for (int k = 0; k < pz; k++)
    for (int j = 0; j < py; j++)
      for (int i = 0; i < px; i++) VAL(i, j, k) = f(V(lo.x + i * h, lo.y + j * h, lo.z + k * h));
  int32_t *cell = xmalloc(sizeof(int32_t) * (size_t)nx * ny * nz);
#define CELL(i, j, k) cell[((size_t)(k) * ny + (j)) * nx + (i)]
  size_t vcap = 1 << 16, nv = 0;
  float *vtx = xmalloc(vcap * 6 * sizeof(float));
  static const int E[12][2] = {{0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}};
  for (int k = 0; k < nz; k++)
    for (int j = 0; j < ny; j++)
      for (int i = 0; i < nx; i++) {
        float c[8];
        int mask = 0;
        for (int b = 0; b < 8; b++) {
          c[b] = VAL(i + (b & 1), j + ((b >> 1) & 1), k + ((b >> 2) & 1));
          if (c[b] < 0) mask |= 1 << b;
        }
        if (mask == 0 || mask == 255) { CELL(i, j, k) = -1; continue; }
        v3 acc = V(0, 0, 0);
        int cnt = 0;
        for (int q = 0; q < 12; q++) {
          int a = E[q][0], b = E[q][1];
          if (((mask >> a) & 1) == ((mask >> b) & 1)) continue;
          float t = c[a] / (c[a] - c[b]);
          v3 pa = V((float)(a & 1), (float)((a >> 1) & 1), (float)((a >> 2) & 1));
          v3 pb = V((float)(b & 1), (float)((b >> 1) & 1), (float)((b >> 2) & 1));
          acc = add(acc, add(pa, mul(sub(pb, pa), t)));
          cnt++;
        }
        acc = mul(acc, 1.0f / cnt);
        if (nv == vcap) { vcap *= 2; vtx = xrealloc(vtx, vcap * 6 * sizeof(float)); }
        v3 p = V(lo.x + (i + acc.x) * h, lo.y + (j + acc.y) * h, lo.z + (k + acc.z) * h);
        float g = h * 0.5f;
        v3 n = norm(V(f(V(p.x + g, p.y, p.z)) - f(V(p.x - g, p.y, p.z)),
                      f(V(p.x, p.y + g, p.z)) - f(V(p.x, p.y - g, p.z)),
                      f(V(p.x, p.y, p.z + g)) - f(V(p.x, p.y, p.z - g))));
        float *o = vtx + nv * 6;
        o[0] = p.x; o[1] = p.y; o[2] = p.z; o[3] = n.x; o[4] = n.y; o[5] = n.z;
        CELL(i, j, k) = (int32_t)nv++;
      }
  size_t icap = 1 << 17, ni = 0;
  uint32_t *idx = xmalloc(icap * sizeof(uint32_t));
  for (int k = 1; k < pz - 1; k++)
    for (int j = 1; j < py - 1; j++)
      for (int i = 1; i < px - 1; i++)
        for (int axis = 0; axis < 3; axis++) {
          int i2 = i + (axis == 0), j2 = j + (axis == 1), k2 = k + (axis == 2);
          if (i2 >= px || j2 >= py || k2 >= pz) continue;
          if ((VAL(i, j, k) < 0) == (VAL(i2, j2, k2) < 0)) continue;
          /* cztery komorki wokol krawedzi */
          int32_t q[4];
          if (axis == 0) {
            if (i >= nx) continue;
            q[0] = CELL(i, j - 1, k - 1); q[1] = CELL(i, j, k - 1); q[2] = CELL(i, j, k); q[3] = CELL(i, j - 1, k);
          } else if (axis == 1) {
            if (j >= ny) continue;
            q[0] = CELL(i - 1, j, k - 1); q[1] = CELL(i, j, k - 1); q[2] = CELL(i, j, k); q[3] = CELL(i - 1, j, k);
          } else {
            if (k >= nz) continue;
            q[0] = CELL(i - 1, j - 1, k); q[1] = CELL(i, j - 1, k); q[2] = CELL(i, j, k); q[3] = CELL(i - 1, j, k);
          }
          if (q[0] < 0 || q[1] < 0 || q[2] < 0 || q[3] < 0) continue;
          if (ni + 6 > icap) { icap *= 2; idx = xrealloc(idx, icap * sizeof(uint32_t)); }
          int32_t tri[2][3] = {{q[0], q[1], q[2]}, {q[0], q[2], q[3]}};
          for (int t = 0; t < 2; t++) {
            float *a = vtx + tri[t][0] * 6, *b = vtx + tri[t][1] * 6, *c = vtx + tri[t][2] * 6;
            v3 fn = cross(sub(V(b[0], b[1], b[2]), V(a[0], a[1], a[2])), sub(V(c[0], c[1], c[2]), V(a[0], a[1], a[2])));
            v3 vn = V(a[3] + b[3] + c[3], a[4] + b[4] + c[4], a[5] + b[5] + c[5]);
            if (dot(fn, vn) < 0) { int32_t s = tri[t][1]; tri[t][1] = tri[t][2]; tri[t][2] = s; }
            idx[ni++] = tri[t][0]; idx[ni++] = tri[t][1]; idx[ni++] = tri[t][2];
          }
        }
#undef VAL
#undef CELL
  free(val);
  free(cell);
  m->vtx = vtx;
  m->idx = idx;
  m->nv = (int)nv;
  m->nt = (int)(ni / 3);
  mesh_finish(m, 1.0f);
}

static void make_meshes(void) {
  make_cube(&g_mesh[MESH_CUBE]);
  g_mesh[MESH_TEAPOT].name = "czajnik"; g_mesh[MESH_TEAPOT].id = "teapot";
  make_sdf_mesh(&g_mesh[MESH_TEAPOT], sdf_teapot, V(-1.6f, -0.72f, -1.12f), V(1.9f, 1.1f, 1.12f), (int)(170 * S.detail));
  g_mesh[MESH_SKULL].name = "czaszka"; g_mesh[MESH_SKULL].id = "skull";
  make_sdf_mesh(&g_mesh[MESH_SKULL], sdf_skull, V(-0.9f, -1.02f, -1.12f), V(0.9f, 1.05f, 1.0f), (int)(190 * S.detail));
  make_ground(&g_mesh[MESH_GROUND]);
}

/* ------------------------------------------------------------------ BVH (dla sledzenia promieni) */

typedef struct { float a[4], b[4]; } GNode; /* a: min + pierwszy (bity), b: max + liczba (bity) */
typedef struct {
  const float *bmin, *bmax, *cen; /* po 3 na element */
  uint32_t *idx;
  GNode *nodes;
  size_t count, cap;
  int leaf;
} Bvh;

static float fbits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static size_t bvh_alloc(Bvh *b, size_t n) {
  if (b->count + n > b->cap) {
    b->cap = (b->count + n) * 2;
    b->nodes = xrealloc(b->nodes, b->cap * sizeof(GNode));
  }
  size_t r = b->count;
  b->count += n;
  return r;
}

static void bvh_select(Bvh *b, size_t lo, size_t hi, size_t kth, int axis) { /* quickselect, [lo, hi) */
  uint32_t *ix = b->idx;
  while (hi - lo > 1) {
    float pivot = b->cen[ix[lo + (hi - lo) / 2] * 3 + axis];
    size_t i = lo, j = hi - 1;
    while (i <= j) {
      while (b->cen[ix[i] * 3 + axis] < pivot) i++;
      while (b->cen[ix[j] * 3 + axis] > pivot) j--;
      if (i <= j) {
        uint32_t t = ix[i]; ix[i] = ix[j]; ix[j] = t;
        i++;
        if (j == 0) break;
        j--;
      }
    }
    if (kth <= j) hi = j + 1;
    else if (kth >= i) lo = i;
    else return;
  }
}

static void bvh_build_node(Bvh *b, size_t node, size_t first, size_t n, int depth) {
  float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
  float cmn[3] = {1e30f, 1e30f, 1e30f}, cmx[3] = {-1e30f, -1e30f, -1e30f};
  for (size_t i = first; i < first + n; i++) {
    uint32_t e = b->idx[i];
    for (int k = 0; k < 3; k++) {
      mn[k] = fminf(mn[k], b->bmin[e * 3 + k]);
      mx[k] = fmaxf(mx[k], b->bmax[e * 3 + k]);
      cmn[k] = fminf(cmn[k], b->cen[e * 3 + k]);
      cmx[k] = fmaxf(cmx[k], b->cen[e * 3 + k]);
    }
  }
  GNode *nd = &b->nodes[node];
  memcpy(nd->a, mn, 12);
  memcpy(nd->b, mx, 12);
  int axis = 0;
  float ext = cmx[0] - cmn[0];
  for (int k = 1; k < 3; k++)
    if (cmx[k] - cmn[k] > ext) { ext = cmx[k] - cmn[k]; axis = k; }
  if ((int)n <= b->leaf || depth > 60) {
    nd->a[3] = fbits((uint32_t)first);
    nd->b[3] = fbits((uint32_t)n);
    return;
  }
  size_t mid = first + n / 2;
  if (ext > 0) bvh_select(b, first, first + n, mid, axis);
  size_t child = bvh_alloc(b, 2);
  nd = &b->nodes[node]; /* tablica mogla sie przeniesc */
  nd->a[3] = fbits((uint32_t)child);
  nd->b[3] = fbits(0);
  bvh_build_node(b, child, first, mid - first, depth + 1);
  bvh_build_node(b, child + 1, mid, first + n - mid, depth + 1);
}

static GNode *bvh_build(const float *bmin, const float *bmax, const float *cen, uint32_t *idx, size_t n, int leaf, size_t *out_count) {
  Bvh b = {bmin, bmax, cen, idx, NULL, 0, 0, leaf};
  for (size_t i = 0; i < n; i++) idx[i] = (uint32_t)i;
  bvh_alloc(&b, 1);
  bvh_build_node(&b, 0, 0, n, 0);
  *out_count = b.count;
  return b.nodes;
}

/* ------------------------------------------------------------------ czujniki */

typedef struct {
  char path[160];   /* /sys/class/drm/cardN/device */
  char name[32];    /* cardN */
  char driver[32];
  unsigned vendor;
} Card;

typedef struct {
  double t;
  int busy;            /* % lub -1 */
  double vram_used, vram_total; /* MiB, -1 gdy brak */
  double temp;         /* najwyzsza temperatura karty, C */
  double temp_edge, temp_hot, temp_mem;
  double power;        /* W */
  double sclk;         /* MHz */
  double fan;          /* obr/min */
  double cpu_temp;
  char temps[256];     /* opis wszystkich czujnikow temperatury karty */
} Sensors;

static Card g_cards[8];
static int g_ncards, g_card = -1;
static Sensors g_sens;
static pthread_mutex_t g_sens_lock = PTHREAD_MUTEX_INITIALIZER;

static int read_text(const char *path, char *buf, size_t n) {
  FILE *f = fopen(path, "r");
  if (!f) return 0;
  size_t r = fread(buf, 1, n - 1, f);
  fclose(f);
  buf[r] = 0;
  while (r && (buf[r - 1] == '\n' || buf[r - 1] == ' ')) buf[--r] = 0;
  return 1;
}
static int read_num(const char *path, double *out) {
  char b[64];
  if (!read_text(path, b, sizeof b)) return 0;
  char *end;
  double v = strtod(b, &end);
  if (end == b) return 0;
  *out = v;
  return 1;
}

static void find_cards(void) {
  DIR *d = opendir("/sys/class/drm");
  if (!d) return;
  struct dirent *e;
  while ((e = readdir(d)) && g_ncards < 8) {
    if (strncmp(e->d_name, "card", 4) || strchr(e->d_name, '-')) continue;
    Card *c = &g_cards[g_ncards];
    snprintf(c->name, sizeof c->name, "%s", e->d_name);
    snprintf(c->path, sizeof c->path, "/sys/class/drm/%s/device", e->d_name);
    char p[256], link[256];
    double v;
    snprintf(p, sizeof p, "%s/vendor", c->path);
    c->vendor = read_num(p, &v) ? (unsigned)v : 0;
    snprintf(p, sizeof p, "%s/driver", c->path);
    ssize_t r = readlink(p, link, sizeof link - 1);
    if (r > 0) {
      link[r] = 0;
      snprintf(c->driver, sizeof c->driver, "%s", strrchr(link, '/') ? strrchr(link, '/') + 1 : link);
    }
    g_ncards++;
  }
  closedir(d);
}

static void choose_card(const char *gl_vendor, const char *gl_renderer) {
  unsigned want = 0;
  char low[256];
  snprintf(low, sizeof low, "%s %s", gl_vendor ? gl_vendor : "", gl_renderer ? gl_renderer : "");
  for (char *c = low; *c; c++) *c = (char)tolower((unsigned char)*c);
  if (strstr(low, "amd") || strstr(low, "radeon") || strstr(low, "ati ")) want = 0x1002;
  else if (strstr(low, "intel")) want = 0x8086;
  else if (strstr(low, "nvidia") || strstr(low, "nouveau") || strstr(low, "nvk")) want = 0x10de;
  for (int i = 0; i < g_ncards; i++)
    if (want && g_cards[i].vendor == want) { g_card = i; return; }
  for (int i = 0; i < g_ncards; i++) /* pierwsza karta z czujnikami */
    if (strcmp(g_cards[i].driver, "simpledrm")) { g_card = i; return; }
  g_card = g_ncards ? 0 : -1;
}

static double cpu_temperature(void) {
  DIR *d = opendir("/sys/class/hwmon");
  if (!d) return -1;
  struct dirent *e;
  double best = -1;
  while ((e = readdir(d))) {
    if (e->d_name[0] == '.') continue;
    char p[512], name[64];
    snprintf(p, sizeof p, "/sys/class/hwmon/%s/name", e->d_name);
    if (!read_text(p, name, sizeof name)) continue;
    if (strcmp(name, "coretemp") && strcmp(name, "k10temp") && strcmp(name, "zenpower")) continue;
    for (int i = 1; i < 64; i++) {
      double v;
      snprintf(p, sizeof p, "/sys/class/hwmon/%s/temp%d_input", e->d_name, i);
      if (read_num(p, &v)) best = fmax(best, v / 1000.0);
    }
  }
  closedir(d);
  return best;
}

static void read_sensors(Sensors *s) {
  memset(s, 0, sizeof *s);
  s->busy = -1;
  s->vram_used = s->vram_total = s->temp = s->temp_edge = s->temp_hot = s->temp_mem = -1;
  s->power = s->sclk = s->fan = -1;
  s->cpu_temp = cpu_temperature();
  if (g_card < 0) return;
  Card *c = &g_cards[g_card];
  char p[512];
  double v;
  snprintf(p, sizeof p, "%s/gpu_busy_percent", c->path);
  if (read_num(p, &v)) s->busy = (int)v;
  snprintf(p, sizeof p, "%s/mem_info_vram_used", c->path);
  if (read_num(p, &v)) s->vram_used = v / 1048576.0;
  snprintf(p, sizeof p, "%s/mem_info_vram_total", c->path);
  if (read_num(p, &v)) s->vram_total = v / 1048576.0;
  /* taktowanie: Intel i915 (gt_act_freq_mhz), AMD (pp_dpm_sclk, linia z gwiazdka) */
  snprintf(p, sizeof p, "/sys/class/drm/%s/gt_act_freq_mhz", c->name);
  if (read_num(p, &v)) s->sclk = v;
  else {
    char buf[1024];
    snprintf(p, sizeof p, "%s/pp_dpm_sclk", c->path);
    if (read_text(p, buf, sizeof buf)) {
      for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n"))
        if (strchr(line, '*')) {
          char *colon = strchr(line, ':');
          if (colon) s->sclk = atof(colon + 1);
        }
    }
  }
  char hwdir[512];
  snprintf(hwdir, sizeof hwdir, "%s/hwmon", c->path);
  DIR *d = opendir(hwdir);
  if (!d) return;
  struct dirent *e;
  int tl = 0;
  while ((e = readdir(d))) {
    if (strncmp(e->d_name, "hwmon", 5)) continue;
    for (int i = 1; i < 16; i++) {
      snprintf(p, sizeof p, "%s/%s/temp%d_input", hwdir, e->d_name, i);
      if (!read_num(p, &v)) continue;
      v /= 1000.0;
      char label[64] = "";
      snprintf(p, sizeof p, "%s/%s/temp%d_label", hwdir, e->d_name, i);
      if (!read_text(p, label, sizeof label)) snprintf(label, sizeof label, "temp%d", i);
      s->temp = fmax(s->temp, v);
      if (!strcmp(label, "edge") || (i == 1 && s->temp_edge < 0)) s->temp_edge = v;
      if (!strcmp(label, "junction") || !strcmp(label, "hotspot")) s->temp_hot = v;
      if (!strcmp(label, "mem") || !strcmp(label, "vram")) s->temp_mem = v;
      if (tl < (int)sizeof s->temps - 40)
        tl += snprintf(s->temps + tl, sizeof s->temps - tl, "%s%s %.0f C", tl ? ", " : "", label, v);
    }
    snprintf(p, sizeof p, "%s/%s/power1_average", hwdir, e->d_name);
    if (read_num(p, &v) || (snprintf(p, sizeof p, "%s/%s/power1_input", hwdir, e->d_name), read_num(p, &v)))
      s->power = v / 1e6;
    snprintf(p, sizeof p, "%s/%s/fan1_input", hwdir, e->d_name);
    if (read_num(p, &v)) s->fan = v;
  }
  closedir(d);
}

static void *sensor_thread(void *arg) {
  (void)arg;
  while (!g_stop) {
    Sensors s;
    read_sensors(&s);
    s.t = now_s();
    pthread_mutex_lock(&g_sens_lock);
    g_sens = s;
    pthread_mutex_unlock(&g_sens_lock);
    usleep(500000);
  }
  return NULL;
}

/* ------------------------------------------------------------------ shadery */

static const char *SH_COMMON =
  "vec3 rotY(vec3 p, vec2 cs) { return vec3(cs.x * p.x + cs.y * p.z, p.y, -cs.y * p.x + cs.x * p.z); }\n"
  "vec3 aces(vec3 x) { return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0); }\n"
  "uniform vec3 uSunDir; uniform vec3 uSunCol;\n"
  "vec3 sky(vec3 d) {\n"
  "  float t = clamp(d.y * 0.5 + 0.5, 0.0, 1.0);\n"
  "  vec3 c = mix(vec3(0.62, 0.66, 0.72), vec3(0.18, 0.36, 0.78), t);\n"
  "  return c + uSunCol * pow(max(dot(d, uSunDir), 0.0), 600.0) * 6.0;\n"
  "}\n"
  "layout(std140) uniform Lights { vec4 lPos[32]; vec4 lCol[32]; };\n"
  "uniform int uLightCount;\n"
  "vec3 brdf(vec3 n, vec3 v, vec3 l, vec3 col, vec3 alb, float rough) {\n"
  "  float ndl = max(dot(n, l), 0.0);\n"
  "  vec3 h = l + v; h *= inversesqrt(max(dot(h, h), 1e-12));\n"
  "  float sp = pow(max(dot(n, h), 0.0), mix(400.0, 6.0, rough)) * (1.0 - rough) * 1.5;\n"
  "  return col * ndl * (alb + vec3(sp));\n"
  "}\n"
  "vec3 groundAlbedo(vec3 p, float freq) {\n"
  "  vec2 c = floor(p.xz * freq);\n"
  "  return mix(vec3(0.20), vec3(0.30), mod(c.x + c.y, 2.0));\n"
  "}\n";

static const char *SH_VS =
  "layout(location = 0) in vec3 aPos;\n"
  "layout(location = 1) in vec3 aNrm;\n"
  "layout(location = 2) in vec4 iPS;\n"
  "layout(location = 3) in vec4 iRot;\n"
  "layout(location = 4) in vec4 iCol;\n"
  "uniform mat4 uViewProj;\n"
  "out vec3 vPos; out vec3 vNrm; FLAT out vec4 vCol;\n"
  "void main() {\n"
  "  vPos = rotY(aPos, iRot.xy) * iPS.w + iPS.xyz;\n"
  "  vNrm = rotY(aNrm, iRot.xy);\n"
  "  vCol = iCol;\n"
  "  gl_Position = uViewProj * vec4(vPos, 1.0);\n"
  "}\n";

static const char *SH_TCS =
  "layout(vertices = 3) out;\n"
  "in vec3 vPos[]; in vec3 vNrm[]; in vec4 vCol[];\n"
  "out vec3 tPos[]; out vec3 tNrm[]; out vec4 tCol[];\n"
  "uniform float uTess;\n"
  "void main() {\n"
  "  tPos[gl_InvocationID] = vPos[gl_InvocationID];\n"
  "  tNrm[gl_InvocationID] = vNrm[gl_InvocationID];\n"
  "  tCol[gl_InvocationID] = vCol[gl_InvocationID];\n"
  "  if (gl_InvocationID == 0) {\n"
  "    gl_TessLevelOuter[0] = uTess; gl_TessLevelOuter[1] = uTess; gl_TessLevelOuter[2] = uTess;\n"
  "    gl_TessLevelInner[0] = uTess;\n"
  "  }\n"
  "}\n";

/* Trojkaty PN (krzywe Beziera z pozycji i normalnych) i przemieszczenie szumem wzdluz normalnej. */
static const char *SH_TES =
  "layout(triangles, equal_spacing, ccw) in;\n"
  "in vec3 tPos[]; in vec3 tNrm[]; in vec4 tCol[];\n"
  "uniform mat4 uViewProj; uniform float uDisplace;\n"
  "out vec3 vPos; out vec3 vNrm; flat out vec4 vCol;\n"
  "float hash3(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }\n"
  "float noise3(vec3 x) {\n"
  "  vec3 i = floor(x), f = fract(x); f = f * f * (3.0 - 2.0 * f);\n"
  "  return mix(mix(mix(hash3(i), hash3(i + vec3(1,0,0)), f.x), mix(hash3(i + vec3(0,1,0)), hash3(i + vec3(1,1,0)), f.x), f.y),\n"
  "             mix(mix(hash3(i + vec3(0,0,1)), hash3(i + vec3(1,0,1)), f.x), mix(hash3(i + vec3(0,1,1)), hash3(i + vec3(1,1,1)), f.x), f.y), f.z);\n"
  "}\n"
  "void main() {\n"
  "  vec3 p1 = tPos[0], p2 = tPos[1], p3 = tPos[2];\n"
  "  vec3 n1 = normalize(tNrm[0]), n2 = normalize(tNrm[1]), n3 = normalize(tNrm[2]);\n"
  "  float a = gl_TessCoord.x, b = gl_TessCoord.y, c = gl_TessCoord.z;\n"
  "  vec3 b210 = (2.0 * p1 + p2 - dot(p2 - p1, n1) * n1) / 3.0;\n"
  "  vec3 b120 = (2.0 * p2 + p1 - dot(p1 - p2, n2) * n2) / 3.0;\n"
  "  vec3 b021 = (2.0 * p2 + p3 - dot(p3 - p2, n2) * n2) / 3.0;\n"
  "  vec3 b012 = (2.0 * p3 + p2 - dot(p2 - p3, n3) * n3) / 3.0;\n"
  "  vec3 b102 = (2.0 * p3 + p1 - dot(p1 - p3, n3) * n3) / 3.0;\n"
  "  vec3 b201 = (2.0 * p1 + p3 - dot(p3 - p1, n1) * n1) / 3.0;\n"
  "  vec3 E = (b210 + b120 + b021 + b012 + b102 + b201) / 6.0;\n"
  "  vec3 b111 = E + (E - (p1 + p2 + p3) / 3.0) * 0.5;\n"
  "  vec3 p = p1 * a * a * a + p2 * b * b * b + p3 * c * c * c\n"
  "         + b210 * 3.0 * a * a * b + b120 * 3.0 * a * b * b + b201 * 3.0 * a * a * c\n"
  "         + b021 * 3.0 * b * b * c + b102 * 3.0 * a * c * c + b012 * 3.0 * b * c * c + b111 * 6.0 * a * b * c;\n"
  "  vec3 n = normalize(n1 * a + n2 * b + n3 * c);\n"
  "  float s = tCol[0].a < 0.0 ? 0.0 : uDisplace;\n"
  "  p += n * s * (noise3(p * 18.0) - 0.5);\n"
  "  vPos = p; vNrm = n; vCol = tCol[0];\n"
  "  gl_Position = uViewProj * vec4(p, 1.0);\n"
  "}\n";

static const char *SH_FS_MAIN =
  "in vec3 vPos; in vec3 vNrm; flat in vec4 vCol;\n"
  "layout(location = 0) out vec4 oLit;\n"
  "layout(location = 1) out vec4 oAlb;\n"
  "layout(location = 2) out vec4 oNrm;\n"
  "uniform vec3 uCamPos; uniform int uLit; uniform float uGroundFreq;\n"
  "uniform sampler2DShadow uShadow; uniform mat4 uLightVP; uniform int uShadowOn; uniform int uPcf; uniform float uShadowTexel; uniform float uShadowBias;\n"
  "void main() {\n"
  "  vec3 n = normalize(vNrm);\n"
  "  if (!gl_FrontFacing) n = -n;\n"
  "  vec3 alb = vCol.rgb; float rough = vCol.a;\n"
  "  if (rough < 0.0) { alb = groundAlbedo(vPos, uGroundFreq); rough = 0.7; }\n"
  "  vec3 lit = vec3(0.0);\n"
  "  if (uLit != 0) {\n"
  "    vec3 v = normalize(uCamPos - vPos);\n"
  "    float sh = 1.0;\n"
  "    if (uShadowOn != 0) {\n"
  "      vec4 lp = uLightVP * vec4(vPos + n * uShadowBias, 1.0);\n"
  "      vec3 sp = lp.xyz / lp.w * 0.5 + 0.5;\n"
  "      if (all(greaterThan(sp, vec3(0.0))) && all(lessThan(sp, vec3(1.0)))) {\n"
  "        float s = 0.0; int r = uPcf;\n"
  "        for (int x = -r; x <= r; x++) for (int y = -r; y <= r; y++)\n"
  "          s += texture(uShadow, vec3(sp.xy + vec2(x, y) * uShadowTexel, sp.z - 0.0008));\n"
  "        sh = s / float((2 * r + 1) * (2 * r + 1));\n"
  "      }\n"
  "    }\n"
  "    lit += brdf(n, v, uSunDir, uSunCol, alb, rough) * sh;\n"
  "    for (int i = 0; i < uLightCount; i++) {\n"
  "      vec3 L = lPos[i].xyz - vPos; float d2 = dot(L, L); L *= inversesqrt(d2);\n"
  "      lit += brdf(n, v, L, lCol[i].rgb, alb, rough) / (1.0 + d2 * lPos[i].w);\n"
  "    }\n"
  "  }\n"
  "  oLit = vec4(lit, 1.0); oAlb = vec4(alb, 1.0); oNrm = vec4(n, rough);\n"
  "}\n";

static const char *SH_FS_SHADOW = "void main() {}\n";

static const char *SH_VS_FULL =
  "out vec2 vUV;\n"
  "void main() { vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2)); vUV = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

static const char *SH_FS_SSAO =
  "in vec2 vUV; layout(location = 0) out float oAO;\n"
  "uniform sampler2D uDepth; uniform sampler2D uNrm; uniform mat4 uViewProj; uniform mat4 uInvViewProj;\n"
  "uniform int uSamples; uniform float uRadius;\n"
  "vec3 wpos(vec2 uv, float d) { vec4 p = uInvViewProj * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0); return p.xyz / p.w; }\n"
  "float h12(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
  "void main() {\n"
  "  float d = texture(uDepth, vUV).r;\n"
  "  if (d >= 1.0) { oAO = 1.0; return; }\n"
  "  vec3 P = wpos(vUV, d); vec3 N = normalize(texture(uNrm, vUV).xyz);\n"
  "  vec3 t = normalize(cross(N, abs(N.y) < 0.99 ? vec3(0, 1, 0) : vec3(1, 0, 0))); vec3 b = cross(N, t);\n"
  "  float a = h12(gl_FragCoord.xy) * 6.2831853; vec3 t2 = t * cos(a) + b * sin(a); vec3 b2 = cross(N, t2);\n"
  "  float occ = 0.0, jit = h12(gl_FragCoord.yx + 7.0);\n"
  "  for (int i = 0; i < uSamples; i++) {\n"
  "    float fi = float(i) + 0.5, r = sqrt(fi / float(uSamples)), phi = fi * 2.3999632;\n"
  "    vec3 dir = t2 * (r * cos(phi)) + b2 * (r * sin(phi)) + N * sqrt(max(0.0, 1.0 - r * r));\n"
  "    float sc = fract(fi * 0.618034 + jit); sc = mix(0.15, 1.0, sc * sc);\n"
  "    vec3 S = P + dir * uRadius * sc;\n"
  "    vec4 cs = uViewProj * vec4(S, 1.0); vec3 ndc = cs.xyz / cs.w; vec2 suv = ndc.xy * 0.5 + 0.5;\n"
  "    if (any(lessThan(suv, vec2(0.0))) || any(greaterThan(suv, vec2(1.0)))) continue;\n"
  "    float sd = texture(uDepth, suv).r;\n"
  "    if (sd < ndc.z * 0.5 + 0.5 - 0.00002) {\n"
  "      float dist = length(wpos(suv, sd) - P);\n"
  "      occ += smoothstep(0.0, 1.0, uRadius * 1.5 / max(dist, 1e-4) - 0.5);\n"
  "    }\n"
  "  }\n"
  "  oAO = clamp(1.0 - occ / float(max(uSamples, 1)), 0.0, 1.0);\n"
  "}\n";

static const char *SH_FS_COMPOSITE =
  "in vec2 vUV; layout(location = 0) out vec4 oColor;\n"
  "uniform sampler2D uLitT; uniform sampler2D uAlbT; uniform sampler2D uDepth; uniform sampler2D uAO; uniform sampler2D uRT;\n"
  "uniform int uMode; uniform int uAOOn; uniform vec3 uAmbient; uniform mat4 uInvViewProj; uniform vec3 uCamPos;\n"
  "void main() {\n"
  "  vec3 col;\n"
  "  if (uMode == 2) col = texture(uRT, vUV).rgb;\n"
  "  else {\n"
  "    float d = texture(uDepth, vUV).r;\n"
  "    if (d >= 1.0) { vec4 p = uInvViewProj * vec4(vUV * 2.0 - 1.0, 1.0, 1.0); col = sky(normalize(p.xyz / p.w - uCamPos)); }\n"
  "    else if (uMode == 1) col = texture(uRT, vUV).rgb;\n"
  "    else {\n"
  "      float ao = 1.0;\n"
  "      if (uAOOn != 0) {\n"
  "        ivec2 c = ivec2(gl_FragCoord.xy); ivec2 sz = textureSize(uAO, 0) - 1; float s = 0.0;\n"
  "        for (int x = -1; x <= 2; x++) for (int y = -1; y <= 2; y++) s += texelFetch(uAO, clamp(c + ivec2(x, y), ivec2(0), sz), 0).r;\n"
  "        ao = s / 16.0;\n"
  "      }\n"
  "      col = texture(uLitT, vUV).rgb + texture(uAlbT, vUV).rgb * uAmbient * ao;\n"
  "    }\n"
  "  }\n"
  "  oColor = vec4(pow(aces(col * 0.75), vec3(1.0 / 2.2)), 1.0);\n"
  "}\n";

static const char *SH_FS_PRESENT =
  "in vec2 vUV; layout(location = 0) out vec4 oColor;\n"
  "uniform sampler2D uTex; uniform int uTaps; uniform vec2 uTexel;\n"
  "void main() {\n"
  "  if (uTaps <= 1) { oColor = texture(uTex, vUV); return; }\n"
  "  vec3 s = vec3(0.0);\n"
  "  for (int i = 0; i < uTaps; i++) for (int j = 0; j < uTaps; j++)\n"
  "    s += texture(uTex, vUV + (vec2(i, j) - float(uTaps - 1) * 0.5) * uTexel).rgb;\n"
  "  oColor = vec4(s / float(uTaps * uTaps), 1.0);\n"
  "}\n";

static const char *SH_VS_HUD =
  "layout(location = 0) in vec4 aPosUV; layout(location = 1) in vec4 aCol;\n"
  "uniform vec2 uScreen; out vec2 vUV; out vec4 vCol;\n"
  "void main() { vUV = aPosUV.zw; vCol = aCol; gl_Position = vec4(aPosUV.x / uScreen.x * 2.0 - 1.0, 1.0 - aPosUV.y / uScreen.y * 2.0, 0.0, 1.0); }\n";
static const char *SH_FS_HUD =
  "in vec2 vUV; in vec4 vCol; layout(location = 0) out vec4 oColor; uniform sampler2D uFont;\n"
  "void main() { oColor = vec4(vCol.rgb, vCol.a * texture(uFont, vUV).r); }\n";

/* Sledzenie promieni: BVH dwupoziomowe (instancje -> trojkaty siatki), podloze analitycznie. */
static const char *SH_CS_RT =
  "layout(local_size_x = 8, local_size_y = 8) in;\n"
  "layout(rgba16f, binding = 0) uniform writeonly image2D uOut;\n"
  "struct Node { vec4 a; vec4 b; };\n"
  "layout(std430, binding = 1) readonly buffer BlasN { Node bn[]; };\n"
  "layout(std430, binding = 2) readonly buffer Tri { vec4 tri[]; };\n"
  "layout(std430, binding = 3) readonly buffer TriN { vec4 trn[]; };\n"
  "layout(std430, binding = 4) readonly buffer TlasN { Node tn[]; };\n"
  "layout(std430, binding = 5) readonly buffer Inst { vec4 ins[]; };\n"
  "layout(std430, binding = 6) readonly buffer TIdx { uint tidx[]; };\n"
  "layout(std430, binding = 7) readonly buffer MRoot { uint mroot[]; };\n"
  "uniform sampler2D uDepth; uniform sampler2D uAlbT; uniform sampler2D uNrm;\n"
  "uniform ivec2 uSize; uniform ivec2 uTileOff; uniform int uMode; uniform mat4 uInvViewProj; uniform vec3 uCamPos;\n"
  "uniform int uSpp; uniform int uBounces; uniform int uAoRays; uniform int uRtShadows; uniform int uRefl; uniform uint uFrame;\n"
  "uniform float uGroundY; uniform float uGroundFreq; uniform float uAoRadius; uniform vec3 uAmbient; uniform int uInstCount; uniform int uDebug;\n"
  "uint rs;\n"
  "uint pcg() { rs = rs * 747796405u + 2891336453u; uint w = ((rs >> ((rs >> 28u) + 4u)) ^ rs) * 277803737u; return (w >> 22u) ^ w; }\n"
  "float rnd() { return float(pcg()) * (1.0 / 4294967296.0); }\n"
  "vec3 cosDir(vec3 n) {\n"
  "  float u = rnd(), v = rnd(), r = sqrt(u), phi = 6.2831853 * v;\n"
  "  vec3 t = normalize(abs(n.x) > 0.5 ? cross(n, vec3(0, 1, 0)) : cross(n, vec3(1, 0, 0))); vec3 b = cross(n, t);\n"
  "  return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(0.0, 1.0 - u)));\n"
  "}\n"
  "vec3 sphereRnd() { float z = rnd() * 2.0 - 1.0, a = rnd() * 6.2831853, r = sqrt(max(0.0, 1.0 - z * z)); return vec3(r * cos(a), r * sin(a), z); }\n"
  "bool slab(vec3 o, vec3 inv, vec3 mn, vec3 mx, float tmax, out float tn) {\n"
  "  vec3 t0 = (mn - o) * inv, t1 = (mx - o) * inv; vec3 a = min(t0, t1), b = max(t0, t1);\n"
  "  tn = max(max(a.x, a.y), max(a.z, 0.0)); float tf = min(min(b.x, b.y), min(b.z, tmax)); return tn <= tf;\n"
  "}\n"
  "vec3 safeInv(vec3 d) { return 1.0 / vec3(abs(d.x) > 1e-12 ? d.x : 1e-12, abs(d.y) > 1e-12 ? d.y : 1e-12, abs(d.z) > 1e-12 ? d.z : 1e-12); }\n"
  "float hT; int hInst; uint hTri; vec2 hBC;\n"
  "bool blas(uint root, vec3 o, vec3 d, int inst, bool anyHit) {\n"
  "  vec3 inv = safeInv(d); uint stack[40]; int sp = 0; uint node = root; bool found = false;\n"
  "  while (true) {\n"
  "    Node nd = bn[node]; uint cnt = floatBitsToUint(nd.b.w); uint first = floatBitsToUint(nd.a.w);\n"
  "    if (cnt > 0u) {\n"
  "      for (uint i = 0u; i < cnt; i++) {\n"
  "        uint t = first + i; vec3 v0 = tri[t * 3u].xyz, e1 = tri[t * 3u + 1u].xyz, e2 = tri[t * 3u + 2u].xyz;\n"
  "        vec3 pv = cross(d, e2); float det = dot(e1, pv);\n"
  "        if (abs(det) < 1e-12) continue;\n"
  "        float id = 1.0 / det; vec3 tv = o - v0; float u = dot(tv, pv) * id;\n"
  "        if (u < 0.0 || u > 1.0) continue;\n"
  "        vec3 qv = cross(tv, e1); float v = dot(d, qv) * id;\n"
  "        if (v < 0.0 || u + v > 1.0) continue;\n"
  "        float tt = dot(e2, qv) * id;\n"
  "        if (tt > 1e-5 && tt < hT) { hT = tt; hInst = inst; hTri = t; hBC = vec2(u, v); found = true; if (anyHit) break; }\n"
  "      }\n"
  "      if (found && anyHit) break;\n"
  "    } else {\n"
  "      float tl, tr; bool l = slab(o, inv, bn[first].a.xyz, bn[first].b.xyz, hT, tl); bool r = slab(o, inv, bn[first + 1u].a.xyz, bn[first + 1u].b.xyz, hT, tr);\n"
  "      if (l && r) { if (tl <= tr) { stack[sp++] = first + 1u; node = first; } else { stack[sp++] = first; node = first + 1u; } continue; }\n"
  "      if (l) { node = first; continue; }\n"
  "      if (r) { node = first + 1u; continue; }\n"
  "    }\n"
  "    if (sp == 0) break; node = stack[--sp];\n"
  "  }\n"
  "  return found;\n"
  "}\n"
  "bool trace(vec3 o, vec3 d, float tmax, bool anyHit) {\n"
  "  hT = tmax; hInst = -1; bool found = false;\n"
  "  if (uInstCount > 0) {\n"
  "    vec3 inv = safeInv(d); uint stack[48]; int sp = 0; uint node = 0u; float t0;\n"
  "    if (slab(o, inv, tn[0].a.xyz, tn[0].b.xyz, hT, t0)) while (true) {\n"
  "      Node nd = tn[node]; uint cnt = floatBitsToUint(nd.b.w); uint first = floatBitsToUint(nd.a.w);\n"
  "      if (cnt > 0u) {\n"
  "        for (uint i = 0u; i < cnt; i++) {\n"
  "          int k = int(tidx[first + i]); vec4 ps = ins[k * 3], rt = ins[k * 3 + 1];\n"
  "          vec2 csi = vec2(rt.x, -rt.y); float is = 1.0 / ps.w;\n"
  "          vec3 lo = rotY(o - ps.xyz, csi) * is, ld = rotY(d, csi) * is;\n"
  "          if (blas(mroot[uint(rt.z + 0.5)], lo, ld, k, anyHit)) { found = true; if (anyHit) break; }\n"
  "        }\n"
  "        if (found && anyHit) break;\n"
  "      } else {\n"
  "        float tl, tr; bool l = slab(o, inv, tn[first].a.xyz, tn[first].b.xyz, hT, tl); bool r = slab(o, inv, tn[first + 1u].a.xyz, tn[first + 1u].b.xyz, hT, tr);\n"
  "        if (l && r) { if (tl <= tr) { stack[sp++] = first + 1u; node = first; } else { stack[sp++] = first; node = first + 1u; } continue; }\n"
  "        if (l) { node = first; continue; }\n"
  "        if (r) { node = first + 1u; continue; }\n"
  "      }\n"
  "      if (sp == 0) break; node = stack[--sp];\n"
  "    }\n"
  "  }\n"
  "  if (!(found && anyHit) && d.y < -1e-6) { float t = (uGroundY - o.y) / d.y; if (t > 1e-4 && t < hT) { hT = t; hInst = -2; found = true; } }\n"
  "  return found;\n"
  "}\n"
  "void hitInfo(vec3 o, vec3 d, out vec3 P, out vec3 N, out vec3 alb, out float rough) {\n"
  "  P = o + d * hT;\n"
  "  if (hInst == -2) { N = vec3(0, 1, 0); alb = groundAlbedo(P, uGroundFreq); rough = 0.7; return; }\n"
  "  vec3 n = trn[hTri * 3u].xyz * (1.0 - hBC.x - hBC.y) + trn[hTri * 3u + 1u].xyz * hBC.x + trn[hTri * 3u + 2u].xyz * hBC.y;\n"
  "  vec4 rt = ins[hInst * 3 + 1], col = ins[hInst * 3 + 2];\n"
  "  n = rotY(n, rt.xy); N = dot(n, n) > 1e-12 ? normalize(n) : vec3(0, 1, 0); alb = col.rgb; rough = col.a;\n"
  "}\n"
  "float eps(vec3 P) { return 1e-3 + 2e-4 * length(P - uCamPos); }\n"
  "vec3 direct(vec3 P, vec3 N, vec3 V, vec3 alb, float rough, bool shadows) {\n"
  "  vec3 c = vec3(0.0); vec3 o = P + N * eps(P);\n"
  "  if (dot(N, uSunDir) > 0.0 && (!shadows || !trace(o, uSunDir, 1e30, true))) c += brdf(N, V, uSunDir, uSunCol, alb, rough);\n"
  "  for (int i = 0; i < uLightCount; i++) {\n"
  "    vec3 L = lPos[i].xyz - P; float d2 = dot(L, L), dl = sqrt(d2); L /= dl;\n"
  "    if (dot(N, L) <= 0.0) continue;\n"
  "    if (shadows && trace(o, L, dl, true)) continue;\n"
  "    c += brdf(N, V, L, lCol[i].rgb, alb, rough) / (1.0 + d2 * lPos[i].w);\n"
  "  }\n"
  "  return c;\n"
  "}\n"
  "vec3 hybrid(ivec2 px) {\n"
  "  float d = texelFetch(uDepth, px, 0).r;\n"
  "  vec2 uv = (vec2(px) + 0.5) / vec2(uSize);\n"
  "  vec4 hp = uInvViewProj * vec4(uv * 2.0 - 1.0, d * 2.0 - 1.0, 1.0); vec3 P = hp.xyz / hp.w;\n"
  "  if (d >= 1.0) return vec3(0.0);\n"
  "  vec4 nr = texelFetch(uNrm, px, 0); if (dot(nr.xyz, nr.xyz) < 1e-8) return vec3(0.0); vec3 N = normalize(nr.xyz); float rough = nr.w; vec3 alb = texelFetch(uAlbT, px, 0).rgb;\n"
  "  vec3 V0 = normalize(uCamPos - P);\n"
  "  vec3 total = vec3(0.0), dbgRefl = vec3(0.0); float dbgAO = 0.0;\n"
  "  for (int s = 0; s < uSpp; s++) {\n"
  "    vec3 col = direct(P, N, V0, alb, rough, uRtShadows != 0);\n"
  "    float ao = 1.0;\n"
  "    if (uAoRays > 0) { int occ = 0; for (int i = 0; i < uAoRays; i++) if (trace(P + N * eps(P), cosDir(N), uAoRadius, true)) occ++; ao = 1.0 - 0.85 * float(occ) / float(uAoRays); }\n"
  "    col += alb * uAmbient * (ao * 0.85 + 0.15);\n"
  "    if (uRefl != 0) {\n"
  "      vec3 p = P, n = N, v = V0, a = alb; float r = rough; vec3 w = vec3(1.0);\n"
  "      for (int b = 0; b < uBounces; b++) {\n"
  "        float f = 0.04 + 0.96 * pow(1.0 - max(dot(n, v), 0.0), 5.0);\n"
  "        w *= mix(vec3(0.04), a, 0.3) + f; w *= (1.0 - r);\n"
  "        if (max(w.x, max(w.y, w.z)) < 0.01) break;\n"
  "        vec3 rd = normalize(reflect(-v, n) + sphereRnd() * r * 0.5);\n"
  "        if (dot(rd, n) <= 0.0) break;\n"
  "        vec3 ro = p + n * eps(p);\n"
  "        if (!trace(ro, rd, 1e30, false)) { col += w * sky(rd); break; }\n"
  "        vec3 hp2, hn, ha; float hr; hitInfo(ro, rd, hp2, hn, ha, hr);\n"
  "        if (dot(hn, rd) > 0.0) hn = -hn;\n"
  "        vec3 rc = w * (direct(hp2, hn, -rd, ha, hr, uRtShadows != 0) + ha * uAmbient);\n"
  "        col += rc; dbgRefl += rc;\n"
  "        p = hp2; n = hn; v = -rd; a = ha; r = hr;\n"
  "      }\n"
  "    }\n"
  "    total += col; dbgAO += ao;\n"
  "  }\n"
  "  total /= float(uSpp);\n"
  "  if (uDebug == 1) return any(isnan(total)) || any(isinf(total)) ? vec3(30.0, 0.0, 30.0) : any(lessThan(total, vec3(0.0))) ? vec3(0.0, 30.0, 0.0) : total;\n"
  "  if (uDebug == 2) return vec3(dbgAO / float(uSpp));\n"
  "  if (uDebug == 3) return any(isnan(dbgRefl)) ? vec3(30.0, 0.0, 30.0) : any(lessThan(dbgRefl, vec3(0.0))) ? vec3(0.0, 30.0, 0.0) : dbgRefl * 4.0;\n"
  "  return total;\n"
  "}\n"
  "vec3 pathTrace(ivec2 px) {\n"
  "  vec3 total = vec3(0.0);\n"
  "  for (int s = 0; s < uSpp; s++) {\n"
  "    vec2 uv = (vec2(px) + vec2(rnd(), rnd())) / vec2(uSize);\n"
  "    vec4 fp = uInvViewProj * vec4(uv * 2.0 - 1.0, 1.0, 1.0);\n"
  "    vec3 o = uCamPos, d = normalize(fp.xyz / fp.w - uCamPos), thr = vec3(1.0), L = vec3(0.0);\n"
  "    for (int b = 0; b <= uBounces; b++) {\n"
  "      if (!trace(o, d, 1e30, false)) { L += thr * sky(d); break; }\n"
  "      vec3 P, N, alb; float rough; hitInfo(o, d, P, N, alb, rough);\n"
  "      if (dot(N, d) > 0.0) N = -N;\n"
  "      vec3 op = P + N * eps(P);\n"
  "      if (dot(N, uSunDir) > 0.0 && !trace(op, uSunDir, 1e30, true)) L += thr * brdf(N, -d, uSunDir, uSunCol, alb, rough);\n"
  "      if (uLightCount > 0) {\n"
  "        int i = min(int(rnd() * float(uLightCount)), uLightCount - 1);\n"
  "        vec3 Ld = lPos[i].xyz - P; float d2 = dot(Ld, Ld), dl = sqrt(d2); Ld /= dl;\n"
  "        if (dot(N, Ld) > 0.0 && !trace(op, Ld, dl, true)) L += thr * brdf(N, -d, Ld, lCol[i].rgb, alb, rough) * float(uLightCount) / (1.0 + d2 * lPos[i].w);\n"
  "      }\n"
  "      float ps = (1.0 - rough) * 0.5;\n"
  "      if (rnd() < ps) { d = normalize(reflect(d, N) + sphereRnd() * rough * 0.5); thr *= vec3(0.9); if (dot(d, N) <= 0.0) break; }\n"
  "      else { d = cosDir(N); thr *= alb; }\n"
  "      o = op;\n"
  "      if (b >= 2) { float q = max(thr.x, max(thr.y, thr.z)); if (rnd() > q) break; thr /= q; }\n"
  "    }\n"
  "    total += L;\n"
  "  }\n"
  "  return total / float(uSpp);\n"
  "}\n"
  "void main() {\n"
  "  ivec2 px = ivec2(gl_GlobalInvocationID.xy) + uTileOff;\n"
  "  if (px.x >= uSize.x || px.y >= uSize.y) return;\n"
  "  rs = uint(px.x) * 1973u + uint(px.y) * 9277u + uFrame * 26699u + 1u; pcg();\n"
  "  vec3 c = uMode == 2 ? pathTrace(px) : hybrid(px);\n"
  "  imageStore(uOut, px, vec4(min(c, vec3(64.0)), 1.0));\n"
  "}\n";

static GLuint compile_shader(GLenum type, const char *version, const char *defines, int common, const char *src) {
  const char *parts[5] = {version, "\n", defines ? defines : "", common ? SH_COMMON : "", src};
  GLuint s = glCreateShader(type);
  glShaderSource(s, 5, parts, NULL);
  glCompileShader(s);
  GLint ok = 0;
  glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[4096];
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    printf("Blad kompilacji shadera (typ 0x%x):\n%s\n", type, log);
    glDeleteShader(s);
    return 0;
  }
  return s;
}

static GLuint link_program(GLuint *sh, int n) {
  GLuint p = glCreateProgram();
  for (int i = 0; i < n; i++) {
    if (!sh[i]) { glDeleteProgram(p); return 0; }
    glAttachShader(p, sh[i]);
  }
  glLinkProgram(p);
  for (int i = 0; i < n; i++) glDeleteShader(sh[i]);
  GLint ok = 0;
  glGetProgramiv(p, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[4096];
    glGetProgramInfoLog(p, sizeof log, NULL, log);
    printf("Blad laczenia programu shaderow:\n%s\n", log);
    glDeleteProgram(p);
    return 0;
  }
  GLuint block = glGetUniformBlockIndex(p, "Lights");
  if (block != GL_INVALID_INDEX) glUniformBlockBinding(p, block, 0);
  return p;
}

static GLuint make_prog(const char *ver, const char *vs, const char *fs, int common) {
  GLuint s[2] = {compile_shader(GL_VERTEX_SHADER, ver, "#define FLAT flat\n", common, vs),
                 compile_shader(GL_FRAGMENT_SHADER, ver, NULL, common, fs)};
  return link_program(s, 2);
}

/* ------------------------------------------------------------------ stan renderera */

typedef struct {
  int gl_major, gl_minor;
  int has_tess, has_compute;
  int max_samples, max_tex;
  int nvx_mem;
  char renderer[256], vendor[256], version[256], glsl[64];
} GLInfo;
static GLInfo G;

typedef struct {
  GLuint vao, vbo, ibo, inst_vbo, empty_vao, light_ubo;
  GLuint prog_main, prog_shadow, prog_main_tess, prog_shadow_tess, prog_ssao, prog_comp, prog_present, prog_hud, prog_rt;
  GLuint fbo_ms, rb_ms[4];             /* MSAA: lit, alb, nrm, glebia */
  GLuint fbo_g, tex_lit, tex_alb, tex_nrm, tex_depth;
  GLuint fbo_ao, tex_ao;
  GLuint fbo_final, tex_final;
  GLuint tex_rt;
  GLuint fbo_shadow, tex_shadow;
  GLuint ssbo[8];
  GLuint font_tex, hud_vao, hud_vbo;
  GLuint q_time[8], q_prims;
  int q_busy[8];
  GLsync fence[3];
  int rw, rh;                           /* rozdzielczosc renderowania */
  int ww, wh;                           /* okno */
  int samples;
  size_t vbase[MESH_COUNT], ibase[MESH_COUNT];
  size_t bytes;                         /* pamiec przydzielona przez test (szacunek) */
} Renderer;
static Renderer R;

/* Scena */
typedef struct {
  uint32_t n;                 /* instancje obiektow (bez podloza) */
  uint32_t count[MESH_COUNT]; /* instancje kazdej siatki */
  uint32_t first[MESH_COUNT]; /* pierwszy indeks w buforze instancji */
  v3 center;
  float radius, ground_y, spacing;
  double vertices, triangles; /* w scenie, bez podloza i bez teselacji */
} Scene;
static Scene SC;

static GLuint make_tex(GLenum ifmt, GLenum fmt, GLenum type, int w, int h, GLenum filter, size_t bpp) {
  GLuint t;
  glGenTextures(1, &t);
  glBindTexture(GL_TEXTURE_2D, t);
  glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, type, NULL);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  R.bytes += (size_t)w * h * bpp;
  return t;
}

static int check_fbo(const char *what) {
  GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (st != GL_FRAMEBUFFER_COMPLETE) { printf("BLAD: bufor ramki %s niekompletny (0x%x)\n", what, st); return 0; }
  return 1;
}

static int create_targets(void) {
  int w = R.rw, h = R.rh;
  R.tex_lit = make_tex(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, w, h, GL_LINEAR, 8);
  R.tex_alb = make_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, GL_LINEAR, 4);
  R.tex_nrm = make_tex(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, w, h, GL_NEAREST, 8);
  R.tex_depth = make_tex(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, w, h, GL_NEAREST, 4);
  glGenFramebuffers(1, &R.fbo_g);
  glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_g);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, R.tex_lit, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, R.tex_alb, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, R.tex_nrm, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, R.tex_depth, 0);
  static const GLenum bufs[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
  glDrawBuffers(3, bufs);
  if (!check_fbo("G")) return 0;

  if (R.samples > 1) {
    static const GLenum fmt[4] = {GL_RGBA16F, GL_RGBA8, GL_RGBA16F, GL_DEPTH_COMPONENT32F};
    static const size_t bpp[4] = {8, 4, 8, 4};
    glGenRenderbuffers(4, R.rb_ms);
    glGenFramebuffers(1, &R.fbo_ms);
    glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_ms);
    for (int i = 0; i < 4; i++) {
      glBindRenderbuffer(GL_RENDERBUFFER, R.rb_ms[i]);
      glRenderbufferStorageMultisample(GL_RENDERBUFFER, R.samples, fmt[i], w, h);
      glFramebufferRenderbuffer(GL_FRAMEBUFFER, i < 3 ? GL_COLOR_ATTACHMENT0 + i : GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, R.rb_ms[i]);
      R.bytes += (size_t)w * h * bpp[i] * R.samples;
    }
    glDrawBuffers(3, bufs);
    if (!check_fbo("MSAA")) return 0;
  }

  R.tex_ao = make_tex(GL_R8, GL_RED, GL_UNSIGNED_BYTE, w, h, GL_LINEAR, 1);
  glGenFramebuffers(1, &R.fbo_ao);
  glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_ao);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, R.tex_ao, 0);
  if (!check_fbo("AO")) return 0;

  R.tex_final = make_tex(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, w, h, GL_LINEAR, 4);
  glGenFramebuffers(1, &R.fbo_final);
  glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_final);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, R.tex_final, 0);
  if (!check_fbo("koncowy")) return 0;

  if (G.has_compute) R.tex_rt = make_tex(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, w, h, GL_LINEAR, 8);

  if (S.shadow > 0) {
    R.tex_shadow = make_tex(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, S.shadow, S.shadow, GL_LINEAR, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    glGenFramebuffers(1, &R.fbo_shadow);
    glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_shadow);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, R.tex_shadow, 0);
    glDrawBuffer(GL_NONE);
    glReadBuffer(GL_NONE);
    if (!check_fbo("cieni")) return 0;
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return 1;
}

static int create_programs(void) {
  const char *v33 = "#version 330 core", *v40 = "#version 400 core", *v43 = "#version 430 core";
  R.prog_main = make_prog(v33, SH_VS, SH_FS_MAIN, 1);
  R.prog_shadow = make_prog(v33, SH_VS, SH_FS_SHADOW, 1);
  R.prog_ssao = make_prog(v33, SH_VS_FULL, SH_FS_SSAO, 0);
  R.prog_comp = make_prog(v33, SH_VS_FULL, SH_FS_COMPOSITE, 1);
  R.prog_present = make_prog(v33, SH_VS_FULL, SH_FS_PRESENT, 0);
  R.prog_hud = make_prog(v33, SH_VS_HUD, SH_FS_HUD, 0);
  if (!R.prog_main || !R.prog_shadow || !R.prog_ssao || !R.prog_comp || !R.prog_present || !R.prog_hud) return 0;
  if (G.has_tess) {
    for (int pass = 0; pass < 2; pass++) {
      GLuint s[4] = {compile_shader(GL_VERTEX_SHADER, v40, "#define FLAT\n", 1, SH_VS),
                     compile_shader(GL_TESS_CONTROL_SHADER, v40, NULL, 0, SH_TCS),
                     compile_shader(GL_TESS_EVALUATION_SHADER, v40, NULL, 0, SH_TES),
                     compile_shader(GL_FRAGMENT_SHADER, v40, NULL, 1, pass ? SH_FS_SHADOW : SH_FS_MAIN)};
      GLuint p = link_program(s, 4);
      if (!p) { printf("UWAGA: teselacja niedostepna (blad shaderow)\n"); G.has_tess = 0; break; }
      if (pass) R.prog_shadow_tess = p; else R.prog_main_tess = p;
    }
  }
  if (G.has_compute) {
    GLuint s[1] = {compile_shader(GL_COMPUTE_SHADER, v43, NULL, 1, SH_CS_RT)};
    R.prog_rt = link_program(s, 1);
    if (!R.prog_rt) { printf("UWAGA: shader sledzenia promieni nie skompilowal sie\n"); G.has_compute = 0; }
  }
  return 1;
}

static void upload_meshes(void) {
  size_t vtotal = 0, itotal = 0;
  for (int m = 0; m < MESH_COUNT; m++) {
    R.vbase[m] = vtotal;
    R.ibase[m] = itotal;
    vtotal += g_mesh[m].nv;
    itotal += (size_t)g_mesh[m].nt * 3;
  }
  glGenVertexArrays(1, &R.vao);
  glBindVertexArray(R.vao);
  glGenBuffers(1, &R.vbo);
  glBindBuffer(GL_ARRAY_BUFFER, R.vbo);
  glBufferData(GL_ARRAY_BUFFER, vtotal * 24, NULL, GL_STATIC_DRAW);
  glGenBuffers(1, &R.ibo);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, R.ibo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, itotal * 4, NULL, GL_STATIC_DRAW);
  for (int m = 0; m < MESH_COUNT; m++) {
    glBufferSubData(GL_ARRAY_BUFFER, R.vbase[m] * 24, (size_t)g_mesh[m].nv * 24, g_mesh[m].vtx);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, R.ibase[m] * 4, (size_t)g_mesh[m].nt * 12, g_mesh[m].idx);
  }
  R.bytes += vtotal * 24 + itotal * 4;
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void *)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 24, (void *)12);
  glGenBuffers(1, &R.inst_vbo);
  for (int a = 2; a <= 4; a++) {
    glEnableVertexAttribArray(a);
    glVertexAttribDivisor(a, 1);
  }
  glGenVertexArrays(1, &R.empty_vao);
  glGenBuffers(1, &R.light_ubo);
  glBindBuffer(GL_UNIFORM_BUFFER, R.light_ubo);
  glBufferData(GL_UNIFORM_BUFFER, MAX_LIGHTS * 32, NULL, GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, R.light_ubo);
}

/* Dane BLAS dla wszystkich siatek: wezly, trojkaty (v0, e1, e2), normalne wierzcholkow. */
static size_t g_blas_bytes;
static void upload_blas(void) {
  size_t nodes_total = 0, tris_total = 0;
  GNode *all_nodes = NULL;
  float *tri = NULL, *trn = NULL;
  uint32_t roots[MESH_COUNT] = {0};
  for (int m = 0; m < MESH_GROUND; m++) {
    Mesh *me = &g_mesh[m];
    size_t nt = me->nt, nn;
    float *bmin = xmalloc(nt * 12), *bmax = xmalloc(nt * 12), *cen = xmalloc(nt * 12);
    uint32_t *idx = xmalloc(nt * 4);
    for (size_t t = 0; t < nt; t++)
      for (int k = 0; k < 3; k++) {
        float a = me->vtx[me->idx[t * 3] * 6 + k], b = me->vtx[me->idx[t * 3 + 1] * 6 + k], c = me->vtx[me->idx[t * 3 + 2] * 6 + k];
        bmin[t * 3 + k] = fminf(a, fminf(b, c)) - 1e-6f;
        bmax[t * 3 + k] = fmaxf(a, fmaxf(b, c)) + 1e-6f;
        cen[t * 3 + k] = (a + b + c) / 3.0f;
      }
    GNode *nodes = bvh_build(bmin, bmax, cen, idx, nt, 4, &nn);
    roots[m] = (uint32_t)nodes_total;
    for (size_t i = 0; i < nn; i++) {
      uint32_t first, cnt;
      memcpy(&first, &nodes[i].a[3], 4);
      memcpy(&cnt, &nodes[i].b[3], 4);
      first += (uint32_t)(cnt ? tris_total : nodes_total);
      nodes[i].a[3] = fbits(first);
    }
    all_nodes = xrealloc(all_nodes, (nodes_total + nn) * sizeof(GNode));
    memcpy(all_nodes + nodes_total, nodes, nn * sizeof(GNode));
    tri = xrealloc(tri, (tris_total + nt) * 48);
    trn = xrealloc(trn, (tris_total + nt) * 48);
    for (size_t i = 0; i < nt; i++) {
      uint32_t t = idx[i];
      float *o = tri + (tris_total + i) * 12, *on = trn + (tris_total + i) * 12;
      float *v0 = me->vtx + me->idx[t * 3] * 6, *v1 = me->vtx + me->idx[t * 3 + 1] * 6, *v2 = me->vtx + me->idx[t * 3 + 2] * 6;
      for (int k = 0; k < 3; k++) {
        o[k] = v0[k]; o[4 + k] = v1[k] - v0[k]; o[8 + k] = v2[k] - v0[k];
        on[k] = v0[3 + k]; on[4 + k] = v1[3 + k]; on[8 + k] = v2[3 + k];
      }
      o[3] = o[7] = o[11] = on[3] = on[7] = on[11] = 0;
    }
    nodes_total += nn;
    tris_total += nt;
    free(nodes); free(bmin); free(bmax); free(cen); free(idx);
  }
  glGenBuffers(8, R.ssbo);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[1]);
  glBufferData(GL_SHADER_STORAGE_BUFFER, nodes_total * sizeof(GNode), all_nodes, GL_STATIC_DRAW);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[2]);
  glBufferData(GL_SHADER_STORAGE_BUFFER, tris_total * 48, tri, GL_STATIC_DRAW);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[3]);
  glBufferData(GL_SHADER_STORAGE_BUFFER, tris_total * 48, trn, GL_STATIC_DRAW);
  glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[7]);
  glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof roots, roots, GL_STATIC_DRAW);
  g_blas_bytes = nodes_total * sizeof(GNode) + tris_total * 96;
  R.bytes += g_blas_bytes;
  free(all_nodes); free(tri); free(trn);
}

/* ------------------------------------------------------------------ etapy sceny */

static const float PALETTE[][3] = {
  {0.72f, 0.68f, 0.58f}, {0.80f, 0.30f, 0.25f}, {0.25f, 0.50f, 0.85f}, {0.90f, 0.70f, 0.25f},
  {0.35f, 0.70f, 0.40f}, {0.75f, 0.75f, 0.80f}, {0.60f, 0.40f, 0.75f}, {0.95f, 0.55f, 0.35f},
};

static uint32_t stage_instances(int stage) { return stage < 3 ? 1 : 1u << (stage - 2); }

static void stage_name(int stage, char *buf, size_t n) {
  if (stage < 3) snprintf(buf, n, "%s", g_mesh[stage].name);
  else snprintf(buf, n, "%u obiektow (czaszka %u, czajnik %u, szescian %u)", SC.n, SC.count[MESH_SKULL], SC.count[MESH_TEAPOT], SC.count[MESH_CUBE]);
}

static size_t g_tlas_bytes, g_inst_bytes;

static void build_stage(int stage) {
  uint32_t n = stage_instances(stage);
  memset(&SC, 0, sizeof SC);
  SC.n = n;
  uint8_t *kind = xmalloc(n);
  for (uint32_t i = 0; i < n; i++) {
    if (stage < 3) kind[i] = (uint8_t)stage;
    else {
      uint32_t h = hash32(i * 2654435761u + 17) % 10;
      kind[i] = h < 6 ? MESH_SKULL : h < 9 ? MESH_TEAPOT : MESH_CUBE;
    }
    SC.count[kind[i]]++;
  }
  SC.count[MESH_GROUND] = 1;
  uint32_t off = 0;
  for (int m = 0; m < MESH_COUNT; m++) { SC.first[m] = off; off += SC.count[m]; }
  float *inst = xcalloc((size_t)(n + 1) * INST_FLOATS, sizeof(float));
  uint32_t fill[MESH_COUNT];
  memcpy(fill, SC.first, sizeof fill);
  int m3 = (int)ceil(cbrt((double)n));
  int layers = (int)((n + (uint32_t)(m3 * m3) - 1) / (uint32_t)(m3 * m3));
  float s = 1.45f;
  SC.spacing = s;
  for (uint32_t i = 0; i < n; i++) {
    int k = kind[i];
    float *o = inst + (size_t)fill[k]++ * INST_FLOATS;
    float x = 0, y = 0, z = 0, yaw = 0.7f, sc = 1.0f;
    if (stage >= 3) {
      int ix = (int)(i % (uint32_t)m3), iz = (int)((i / (uint32_t)m3) % (uint32_t)m3), iy = (int)(i / (uint32_t)(m3 * m3));
      x = (ix - (m3 - 1) * 0.5f) * s + (hashf(i * 3 + 1) - 0.5f) * 0.2f;
      z = (iz - (m3 - 1) * 0.5f) * s + (hashf(i * 3 + 2) - 0.5f) * 0.2f;
      y = iy * s;
      yaw = hashf(i * 7 + 3) * 6.2831853f;
      sc = 0.8f + 0.2f * hashf(i * 5 + 4);
    }
    const float *col = PALETTE[stage < 3 ? (stage == 2 ? 0 : stage == 1 ? 2 : 1) : hash32(i + 99) % 8];
    o[0] = x; o[1] = y; o[2] = z; o[3] = sc;
    o[4] = cosf(yaw); o[5] = sinf(yaw); o[6] = (float)k; o[7] = 0;
    o[8] = col[0]; o[9] = col[1]; o[10] = col[2];
    o[11] = k == MESH_CUBE ? 0.25f : k == MESH_TEAPOT ? 0.12f + 0.2f * hashf(i + 5) : 0.55f;
    if (stage < 3) o[11] = stage == 0 ? 0.3f : stage == 1 ? 0.15f : 0.55f;
  }
  float half = stage >= 3 ? (m3 - 1) * 0.5f * s + 0.6f : 0.6f;
  float top = stage >= 3 ? (layers - 1) * s : 0;
  SC.center = V(0, top * 0.5f, 0);
  SC.radius = sqrtf(2 * half * half + (top * 0.5f + 0.6f) * (top * 0.5f + 0.6f));
  SC.ground_y = 0;
  for (int m = 0; m < MESH_GROUND; m++)
    if (SC.count[m]) SC.ground_y = fminf(SC.ground_y, g_mesh[m].bottom);
  SC.ground_y -= 0.01f;
  /* podloze */
  float *g = inst + (size_t)SC.first[MESH_GROUND] * INST_FLOATS;
  g[0] = 0; g[1] = SC.ground_y; g[2] = 0; g[3] = fmaxf(SC.radius * 6.0f, 8.0f);
  g[4] = 1; g[5] = 0; g[6] = MESH_GROUND; g[7] = 0;
  g[8] = g[9] = g[10] = 0.4f; g[11] = -1.0f;
  for (int m = 0; m < MESH_GROUND; m++) {
    SC.vertices += (double)SC.count[m] * g_mesh[m].nv;
    SC.triangles += (double)SC.count[m] * g_mesh[m].nt;
  }
  glBindBuffer(GL_ARRAY_BUFFER, R.inst_vbo);
  g_inst_bytes = (size_t)(n + 1) * INST_FLOATS * 4;
  glBufferData(GL_ARRAY_BUFFER, g_inst_bytes, inst, GL_STATIC_DRAW);

  if (S.mode > 0 && G.has_compute) {
    /* TLAS: instancje bez podloza */
    float *bmin = xmalloc((size_t)n * 12), *bmax = xmalloc((size_t)n * 12), *cen = xmalloc((size_t)n * 12);
    uint32_t *idx = xmalloc((size_t)n * 4);
    for (uint32_t i = 0; i < n; i++) {
      float *o = inst + (size_t)i * INST_FLOATS;
      float r = g_mesh[(int)o[6]].radius * o[3];
      for (int k = 0; k < 3; k++) {
        bmin[i * 3 + k] = o[k] - r;
        bmax[i * 3 + k] = o[k] + r;
        cen[i * 3 + k] = o[k];
      }
    }
    size_t nn;
    GNode *nodes = bvh_build(bmin, bmax, cen, idx, n, 2, &nn);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[4]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, nn * sizeof(GNode), nodes, GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[5]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, g_inst_bytes, inst, GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, R.ssbo[6]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (size_t)n * 4, idx, GL_STATIC_DRAW);
    g_tlas_bytes = nn * sizeof(GNode) + g_inst_bytes + (size_t)n * 4;
    free(nodes); free(bmin); free(bmax); free(cen); free(idx);
  }
  free(inst);
  free(kind);
}

/* ------------------------------------------------------------------ rysowanie */

typedef struct {
  mat4 view_proj, inv_view_proj, light_vp;
  v3 cam, sun, sun_col, ambient;
  float lights[MAX_LIGHTS * 8];
} Frame;

static void setup_frame(Frame *f, double t) {
  float ang = S.camera >= 0 ? S.camera * 0.0174533f : (float)t * 0.25f + 0.6f;
  float dist = fmaxf(2.0f, SC.radius * 2.3f);
  float elev = 0.38f;
  v3 target = SC.center;
  f->cam = add(target, V(sinf(ang) * cosf(elev) * dist, sinf(elev) * dist + 0.1f, cosf(ang) * cosf(elev) * dist));
  float aspect = (float)R.rw / R.rh;
  mat4 view = mat_lookat(f->cam, target, V(0, 1, 0));
  float nearp = fmaxf(0.05f, dist - SC.radius * 1.5f - 2.0f);
  nearp = fminf(nearp, dist * 0.3f);
  float farp = dist + SC.radius * 8.0f + 10.0f;
  f->view_proj = mat_mul(mat_perspective(0.85f, aspect, nearp, farp), view);
  f->inv_view_proj = mat_inverse(f->view_proj);
  float sa = (float)t * 0.07f + 0.9f;
  f->sun = norm(V(cosf(sa) * 0.6f, 0.75f, sinf(sa) * 0.6f));
  f->sun_col = V(1.9f, 1.8f, 1.6f);
  f->ambient = V(0.24f, 0.27f, 0.32f);
  float rs = SC.radius + 0.5f;
  mat4 lview = mat_lookat(add(SC.center, mul(f->sun, rs * 2.0f)), SC.center, fabsf(f->sun.y) > 0.99f ? V(1, 0, 0) : V(0, 1, 0));
  f->light_vp = mat_mul(mat_ortho(-rs, rs, -rs, rs, 0.01f, rs * 4.0f), lview);
  int nl = S.lights;
  float inten = 1.6f / sqrtf((float)(nl > 0 ? nl : 1));
  for (int i = 0; i < nl; i++) {
    float a = (float)t * (0.3f + 0.05f * (i % 5)) + i * 6.2831853f / nl;
    float r = SC.radius * (0.7f + 0.3f * hashf(i + 11));
    float *l = f->lights + i * 4;
    l[0] = SC.center.x + cosf(a) * r;
    l[1] = SC.center.y + SC.radius * (0.2f + 0.5f * hashf(i + 31));
    l[2] = SC.center.z + sinf(a) * r;
    l[3] = 6.0f / (SC.radius * SC.radius);
    const float *c = PALETTE[(i + 1) % 8];
    float *lc = f->lights + MAX_LIGHTS * 4 + i * 4;
    lc[0] = c[0] * inten; lc[1] = c[1] * inten; lc[2] = c[2] * inten; lc[3] = 0;
  }
}

static GLint U(GLuint p, const char *name) { return glGetUniformLocation(p, name); }

static void set_common(GLuint p, const Frame *f, int lights) {
  glUniform3f(U(p, "uSunDir"), f->sun.x, f->sun.y, f->sun.z);
  glUniform3f(U(p, "uSunCol"), f->sun_col.x, f->sun_col.y, f->sun_col.z);
  glUniform1i(U(p, "uLightCount"), lights);
}

/* Trojkaty z jednego trojkata po teselacji przy rownym podziale i parzystym poziomie L: 1,5 * L^2
 * (np. L = 2: 6, L = 16: 384), zgodnie z licznikiem GL_PRIMITIVES_GENERATED. */
static double tess_factor(int tess) { return tess > 1 ? 1.5 * tess * tess : 1.0; }

static double g_submitted_tris; /* trojkaty wyslane w ostatniej klatce, wszystkie przebiegi */

/* Rysuje wszystkie instancje porcjami: dlugie polecenia moga zostac uznane przez sterownik za zawieszenie GPU. */
static void draw_scene(int tess, int with_ground) {
  const double chunk_tris = 4e6;
  double flushed = 0;
  glBindVertexArray(R.vao);
  glBindBuffer(GL_ARRAY_BUFFER, R.inst_vbo);
  for (int m = 0; m < MESH_COUNT; m++) {
    if (!SC.count[m] || (m == MESH_GROUND && !with_ground)) continue;
    Mesh *me = &g_mesh[m];
    double tris = (double)me->nt * tess_factor(tess);
    uint32_t per = (uint32_t)fmax(1, fmin(65536, chunk_tris / tris));
    for (uint32_t s = 0; s < SC.count[m]; s += per) {
      uint32_t cnt = SC.count[m] - s < per ? SC.count[m] - s : per;
      size_t base = (size_t)(SC.first[m] + s) * INST_FLOATS * 4;
      glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, INST_FLOATS * 4, (void *)base);
      glVertexAttribPointer(3, 4, GL_FLOAT, GL_FALSE, INST_FLOATS * 4, (void *)(base + 16));
      glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, INST_FLOATS * 4, (void *)(base + 32));
      glDrawElementsInstancedBaseVertex(tess > 1 ? GL_PATCHES : GL_TRIANGLES, me->nt * 3, GL_UNSIGNED_INT,
                                        (void *)(R.ibase[m] * 4), (GLsizei)cnt, (GLint)R.vbase[m]);
      g_submitted_tris += tris * cnt;
      flushed += tris * cnt;
      if (flushed > 64e6) { glFlush(); flushed = 0; }
    }
  }
}

static int g_frame_index;
static double g_last_frame_ms;

static void render_frame(const Frame *f, int count_prims) {
  g_submitted_tris = 0;
  int raster = S.mode != 2 || !G.has_compute;
  int mode = G.has_compute ? S.mode : 0;
  int tess = G.has_tess && S.tess > 1 ? S.tess : 1;
  glBindBuffer(GL_UNIFORM_BUFFER, R.light_ubo);
  glBufferSubData(GL_UNIFORM_BUFFER, 0, MAX_LIGHTS * 32, f->lights);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, R.light_ubo);
  if (tess > 1) glPatchParameteri(GL_PATCH_VERTICES, 3);

  if (raster) {
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    /* mapa cieni */
    int shadows = S.shadow > 0 && mode == 0;
    if (shadows) {
      GLuint p = tess > 1 ? R.prog_shadow_tess : R.prog_shadow;
      glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_shadow);
      glViewport(0, 0, S.shadow, S.shadow);
      glClear(GL_DEPTH_BUFFER_BIT);
      glEnable(GL_POLYGON_OFFSET_FILL);
      glPolygonOffset(1.5f, 2.0f);
      glUseProgram(p);
      glUniformMatrix4fv(U(p, "uViewProj"), 1, GL_FALSE, f->light_vp.m);
      if (tess > 1) { glUniform1f(U(p, "uTess"), (float)tess); glUniform1f(U(p, "uDisplace"), S.displace); }
      draw_scene(tess, 0);
      glDisable(GL_POLYGON_OFFSET_FILL);
    }
    /* przebieg glowny: oswietlenie (rasteryzacja), albedo, normalne, glebia */
    GLuint p = tess > 1 ? R.prog_main_tess : R.prog_main;
    glBindFramebuffer(GL_FRAMEBUFFER, R.samples > 1 ? R.fbo_ms : R.fbo_g);
    glViewport(0, 0, R.rw, R.rh);
    static const float zero[4] = {0, 0, 0, 0};
    glClearBufferfv(GL_COLOR, 0, zero);
    glClearBufferfv(GL_COLOR, 1, zero);
    glClearBufferfv(GL_COLOR, 2, zero);
    glClear(GL_DEPTH_BUFFER_BIT);
    glUseProgram(p);
    set_common(p, f, mode == 0 ? S.lights : 0);
    glUniformMatrix4fv(U(p, "uViewProj"), 1, GL_FALSE, f->view_proj.m);
    glUniform3f(U(p, "uCamPos"), f->cam.x, f->cam.y, f->cam.z);
    glUniform1i(U(p, "uLit"), mode == 0);
    glUniform1f(U(p, "uGroundFreq"), 1.0f / SC.spacing * 2.0f);
    glUniform1i(U(p, "uShadowOn"), shadows);
    if (tess > 1) { glUniform1f(U(p, "uTess"), (float)tess); glUniform1f(U(p, "uDisplace"), S.displace); }
    if (shadows) {
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, R.tex_shadow);
      glUniform1i(U(p, "uShadow"), 0);
      glUniformMatrix4fv(U(p, "uLightVP"), 1, GL_FALSE, f->light_vp.m);
      glUniform1i(U(p, "uPcf"), S.pcf);
      glUniform1f(U(p, "uShadowTexel"), 1.0f / S.shadow);
      glUniform1f(U(p, "uShadowBias"), SC.radius * 2.0f / S.shadow * 1.5f);
    }
    if (count_prims) glBeginQuery(GL_PRIMITIVES_GENERATED, R.q_prims);
    draw_scene(tess, 1);
    if (count_prims) glEndQuery(GL_PRIMITIVES_GENERATED);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    if (R.samples > 1) { /* rozwiazanie MSAA: kazdy zalacznik osobno */
      glBindFramebuffer(GL_READ_FRAMEBUFFER, R.fbo_ms);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, R.fbo_g);
      for (int i = 0; i < 3; i++) {
        GLenum b[3] = {GL_NONE, GL_NONE, GL_NONE};
        b[i] = GL_COLOR_ATTACHMENT0 + i;
        glReadBuffer(GL_COLOR_ATTACHMENT0 + i);
        glDrawBuffers(3, b);
        glBlitFramebuffer(0, 0, R.rw, R.rh, 0, 0, R.rw, R.rh, GL_COLOR_BUFFER_BIT, i == 2 ? GL_NEAREST : GL_LINEAR);
      }
      glBlitFramebuffer(0, 0, R.rw, R.rh, 0, 0, R.rw, R.rh, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
      static const GLenum all[3] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2};
      glDrawBuffers(3, all);
      glReadBuffer(GL_COLOR_ATTACHMENT0);
    }
  }
  glBindVertexArray(R.empty_vao);
  int ao = mode == 0 && S.ssao > 0;
  if (ao) {
    GLuint p = R.prog_ssao;
    glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_ao);
    glViewport(0, 0, R.rw, R.rh);
    glUseProgram(p);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, R.tex_depth); glUniform1i(U(p, "uDepth"), 0);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, R.tex_nrm); glUniform1i(U(p, "uNrm"), 1);
    glUniformMatrix4fv(U(p, "uViewProj"), 1, GL_FALSE, f->view_proj.m);
    glUniformMatrix4fv(U(p, "uInvViewProj"), 1, GL_FALSE, f->inv_view_proj.m);
    glUniform1i(U(p, "uSamples"), S.ssao);
    glUniform1f(U(p, "uRadius"), 0.35f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  if (mode > 0) {
    GLuint p = R.prog_rt;
    glUseProgram(p);
    set_common(p, f, S.lights);
    for (int i = 1; i < 8; i++) glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, R.ssbo[i]);
    glBindImageTexture(0, R.tex_rt, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, R.tex_depth); glUniform1i(U(p, "uDepth"), 0);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, R.tex_alb); glUniform1i(U(p, "uAlbT"), 1);
    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, R.tex_nrm); glUniform1i(U(p, "uNrm"), 2);
    glUniform2i(U(p, "uSize"), R.rw, R.rh);
    glUniform1i(U(p, "uMode"), mode);
    glUniformMatrix4fv(U(p, "uInvViewProj"), 1, GL_FALSE, f->inv_view_proj.m);
    glUniform3f(U(p, "uCamPos"), f->cam.x, f->cam.y, f->cam.z);
    glUniform1i(U(p, "uSpp"), S.rt_spp);
    glUniform1i(U(p, "uBounces"), S.rt_bounces);
    glUniform1i(U(p, "uAoRays"), S.rt_ao);
    glUniform1i(U(p, "uRtShadows"), S.rt_shadows);
    glUniform1i(U(p, "uRefl"), S.rt_reflections);
    glUniform1ui(U(p, "uFrame"), (GLuint)g_frame_index);
    glUniform1f(U(p, "uGroundY"), SC.ground_y);
    glUniform1f(U(p, "uGroundFreq"), 1.0f / SC.spacing * 2.0f);
    glUniform1f(U(p, "uAoRadius"), 0.3f);
    glUniform3f(U(p, "uAmbient"), f->ambient.x, f->ambient.y, f->ambient.z);
    glUniform1i(U(p, "uInstCount"), (int)SC.n);
    glUniform1i(U(p, "uDebug"), S.debug_rt);
    /* Ciezkie klatki w kafelkach: jedno dlugie wywolanie moze przekroczyc limit czasu sterownika. */
    int tile = g_last_frame_ms > 40 ? 256 : 1 << 14;
    for (int ty = 0; ty < R.rh; ty += tile)
      for (int tx = 0; tx < R.rw; tx += tile) {
        int w = R.rw - tx < tile ? R.rw - tx : tile, h = R.rh - ty < tile ? R.rh - ty : tile;
        glUniform2i(U(p, "uTileOff"), tx, ty);
        glDispatchCompute((w + 7) / 8, (h + 7) / 8, 1);
        if (tile < R.rw) glFlush();
      }
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  }
  /* skladanie i mapowanie tonow */
  GLuint p = R.prog_comp;
  glBindFramebuffer(GL_FRAMEBUFFER, R.fbo_final);
  glViewport(0, 0, R.rw, R.rh);
  glUseProgram(p);
  set_common(p, f, 0);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, R.tex_lit); glUniform1i(U(p, "uLitT"), 0);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, R.tex_alb); glUniform1i(U(p, "uAlbT"), 1);
  glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, R.tex_depth); glUniform1i(U(p, "uDepth"), 2);
  glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, R.tex_ao); glUniform1i(U(p, "uAO"), 3);
  glActiveTexture(GL_TEXTURE4); glBindTexture(GL_TEXTURE_2D, R.tex_rt ? R.tex_rt : R.tex_lit); glUniform1i(U(p, "uRT"), 4);
  glUniform1i(U(p, "uMode"), mode);
  glUniform1i(U(p, "uAOOn"), ao);
  glUniform3f(U(p, "uAmbient"), f->ambient.x, f->ambient.y, f->ambient.z);
  glUniformMatrix4fv(U(p, "uInvViewProj"), 1, GL_FALSE, f->inv_view_proj.m);
  glUniform3f(U(p, "uCamPos"), f->cam.x, f->cam.y, f->cam.z);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glActiveTexture(GL_TEXTURE0);
}

/* ------------------------------------------------------------------ tekst na ekranie */

static stbtt_bakedchar g_glyph[96];
static int g_font_ok, g_font_px = 18;
#define ATLAS 512

static void font_init(void) {
  static const char *paths[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
                                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"};
  FILE *f = NULL;
  for (size_t i = 0; i < sizeof paths / sizeof *paths && !f; i++) f = fopen(paths[i], "rb");
  if (!f) { printf("UWAGA: brak czcionki, napisy na ekranie wylaczone\n"); return; }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  unsigned char *ttf = xmalloc((size_t)n);
  if (fread(ttf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(ttf); return; }
  fclose(f);
  unsigned char *bmp = xcalloc(ATLAS * ATLAS, 1);
  g_font_px = R.wh >= 1400 ? 26 : R.wh >= 900 ? 20 : 16;
  if (stbtt_BakeFontBitmap(ttf, 0, (float)g_font_px, bmp, ATLAS, ATLAS - 4, 32, 96, g_glyph) <= 0) {
    free(ttf); free(bmp);
    return;
  }
  for (int y = ATLAS - 3; y < ATLAS; y++)
    for (int x = ATLAS - 3; x < ATLAS; x++) bmp[y * ATLAS + x] = 255; /* bialy piksel do prostokatow */
  glGenTextures(1, &R.font_tex);
  glBindTexture(GL_TEXTURE_2D, R.font_tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, ATLAS, ATLAS, 0, GL_RED, GL_UNSIGNED_BYTE, bmp);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glGenVertexArrays(1, &R.hud_vao);
  glBindVertexArray(R.hud_vao);
  glGenBuffers(1, &R.hud_vbo);
  glBindBuffer(GL_ARRAY_BUFFER, R.hud_vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, (void *)0);
  glEnableVertexAttribArray(1);
  glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (void *)16);
  free(ttf);
  free(bmp);
  g_font_ok = 1;
}

static float *g_hud;
static size_t g_hud_n, g_hud_cap;

static void hud_quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, const float *c) {
  if (g_hud_n + 6 > g_hud_cap) {
    g_hud_cap = g_hud_cap ? g_hud_cap * 2 : 4096;
    g_hud = xrealloc(g_hud, g_hud_cap * 32);
  }
  float q[6][4] = {{x0, y0, u0, v0}, {x1, y0, u1, v0}, {x1, y1, u1, v1}, {x0, y0, u0, v0}, {x1, y1, u1, v1}, {x0, y1, u0, v1}};
  for (int i = 0; i < 6; i++) {
    float *o = g_hud + (g_hud_n++) * 8;
    memcpy(o, q[i], 16);
    memcpy(o + 4, c, 16);
  }
}
static float hud_text(float x, float y, const char *s, const float *c) {
  for (; *s; s++) {
    int ch = (unsigned char)*s;
    if (ch < 32 || ch >= 128) ch = '?';
    stbtt_aligned_quad q;
    stbtt_GetBakedQuad(g_glyph, ATLAS, ATLAS, ch - 32, &x, &y, &q, 1);
    if (ch != ' ') hud_quad(q.x0, q.y0, q.x1, q.y1, q.s0, q.t0, q.s1, q.t1, c);
  }
  return x;
}
static void hud_box(float x0, float y0, float x1, float y1, const float *c) {
  float u = (ATLAS - 1.5f) / ATLAS;
  hud_quad(x0, y0, x1, y1, u, u, u, u, c);
}
static void hud_flush(void) {
  if (!g_hud_n) return;
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glUseProgram(R.prog_hud);
  glUniform2f(U(R.prog_hud, "uScreen"), (float)R.ww, (float)R.wh);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, R.font_tex);
  glUniform1i(U(R.prog_hud, "uFont"), 0);
  glBindVertexArray(R.hud_vao);
  glBindBuffer(GL_ARRAY_BUFFER, R.hud_vbo);
  glBufferData(GL_ARRAY_BUFFER, g_hud_n * 32, g_hud, GL_STREAM_DRAW);
  glDrawArrays(GL_TRIANGLES, 0, (GLsizei)g_hud_n);
  glDisable(GL_BLEND);
  g_hud_n = 0;
}

/* ------------------------------------------------------------------ pomiary */

typedef struct {
  int stage;
  char name[160];
  uint32_t instances, count[MESH_COUNT];
  double vertices, triangles, triangles_frame, prims_measured;
  int spp;
  double seconds, frames, fps, fps_min, fps_max, frame_ms, frame_ms_max, gpu_ms;
  double busy, busy_est, vram_used, vram_total, temp, temp_hot, temp_mem, power, sclk, fan, cpu_temp;
  char temps[256];
} StepResult;

typedef struct {
  double t, fps, frame_ms, gpu_ms;
  int stage;
  uint32_t instances;
  Sensors s;
  double gl_vram_used;
  double busy_est;
} Sample;

static StepResult *g_steps;
static int g_nsteps;
static Sample *g_samples;
static size_t g_nsamples, g_samples_cap;

/* VRAM z rozszerzenia OpenGL, gdy sterownik nie podaje go w sysfs (np. czesc kart Intel i NVIDIA). */
static double gl_vram_used(double *total) {
  *total = -1;
  if (G.nvx_mem) {
    GLint tot = 0, avail = 0;
    glGetIntegerv(0x9048, &tot);   /* GPU_MEMORY_INFO_TOTAL_AVAILABLE_MEMORY_NVX, KiB */
    glGetIntegerv(0x9049, &avail); /* GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX, KiB */
    if (tot > 0 && avail >= 0 && avail <= tot) { *total = tot / 1024.0; return (tot - avail) / 1024.0; }
  }
  return -1;
}

/* ------------------------------------------------------------------ zapis wynikow */

static void json_str(FILE *f, const char *s) {
  fputc('"', f);
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') { fputc('\\', f); fputc(*s, f); }
    else if ((unsigned char)*s < 32) fprintf(f, "\\u%04x", *s);
    else fputc(*s, f);
  }
  fputc('"', f);
}
static void json_num(FILE *f, double v) {
  if (v < 0 || isnan(v) || isinf(v)) fputs("null", f);
  else if (v == floor(v) && v < 1e15) fprintf(f, "%.0f", v);
  else fprintf(f, "%.3f", v);
}

typedef struct {
  char started[32], finished[32], reason[160], video[32], file_base[200];
  int display_w, display_h, ok;
  double duration;
} RunInfo;
static RunInfo RI;


static void write_results(void) {
  mkdir(S.out_dir, 0755);
  char path[512];
  snprintf(path, sizeof path, "%s/%s.json", S.out_dir, RI.file_base);
  FILE *f = fopen(path, "w");
  if (!f) { printf("UWAGA: nie mozna zapisac %s: %s\n", path, strerror(errno)); return; }
  fprintf(f, "{\n  \"program\": \"aptester-gpu3d\", \"program_version\": \"%s\",\n", PROGRAM_VERSION);
  fputs("  \"started\": ", f); json_str(f, RI.started);
  fputs(", \"finished\": ", f); json_str(f, RI.finished);
  fprintf(f, ", \"duration_s\": %.1f,\n  \"result\": ", RI.duration); json_str(f, RI.reason);
  fprintf(f, ", \"target_reached\": %s,\n", RI.ok ? "true" : "false");
  fputs("  \"gpu\": {\"renderer\": ", f); json_str(f, G.renderer);
  fputs(", \"vendor\": ", f); json_str(f, G.vendor);
  fputs(", \"gl_version\": ", f); json_str(f, G.version);
  fputs(", \"glsl\": ", f); json_str(f, G.glsl);
  fprintf(f, ", \"tessellation\": %s, \"compute\": %s, \"max_samples\": %d", G.has_tess ? "true" : "false",
          G.has_compute ? "true" : "false", G.max_samples);
  if (g_card >= 0) {
    fputs(", \"drm_card\": ", f); json_str(f, g_cards[g_card].name);
    fputs(", \"driver\": ", f); json_str(f, g_cards[g_card].driver);
    fprintf(f, ", \"pci_vendor\": \"0x%04x\"", g_cards[g_card].vendor);
  }
  fputs("},\n  \"display\": {\"video_driver\": ", f); json_str(f, RI.video);
  fprintf(f, ", \"window\": \"%dx%d\", \"render\": \"%dx%d\", \"msaa_effective\": %d},\n", R.ww, R.wh, R.rw, R.rh, R.samples > 1 ? R.samples : 0);
  fprintf(f, "  \"settings\": {\"mode\": \"%s\", \"mode_name\": \"%s\", \"msaa\": %d, \"render_scale\": %.2f, \"resolution\": \"%s\", "
             "\"tessellation\": %d, \"displacement\": %.3f, \"shadow_map\": %d, \"shadow_pcf\": %d, \"ssao_samples\": %d, "
             "\"point_lights\": %d, \"rt_spp\": %d, \"rt_bounces\": %d, \"rt_ao_rays\": %d, \"rt_shadows\": %s, "
             "\"rt_reflections\": %s, \"auto_spp\": %s, \"mesh_detail\": %.2f, \"step_seconds\": %.1f, "
             "\"target_fps\": %.2f, \"max_minutes\": %.1f},\n",
          MODE_ID[S.mode], MODE_NAME[S.mode], S.msaa, S.scale, g_res_txt, S.tess, S.displace,
          S.shadow, S.pcf, S.ssao, S.lights, S.rt_spp, S.rt_bounces, S.rt_ao, S.rt_shadows ? "true" : "false",
          S.rt_reflections ? "true" : "false", S.auto_spp ? "true" : "false", S.detail, S.step_seconds, S.target_fps, S.max_minutes);
  fputs("  \"meshes\": [", f);
  for (int m = 0; m < MESH_GROUND; m++)
    fprintf(f, "%s{\"id\": \"%s\", \"name\": \"%s\", \"vertices\": %d, \"triangles\": %d}", m ? ", " : "", g_mesh[m].id, g_mesh[m].name, g_mesh[m].nv, g_mesh[m].nt);
  fprintf(f, "],\n  \"memory_allocated_by_test_mib\": %.1f,\n", (R.bytes + g_inst_bytes + g_tlas_bytes) / 1048576.0);
  double peak_t = -1, peak_p = -1, peak_v = -1, peak_b = -1, peak_th = -1, peak_tm = -1, peak_c = -1;
  for (size_t i = 0; i < g_nsamples; i++) {
    Sample *s = &g_samples[i];
    peak_t = fmax(peak_t, s->s.temp); peak_p = fmax(peak_p, s->s.power); peak_v = fmax(peak_v, s->s.vram_used >= 0 ? s->s.vram_used : s->gl_vram_used);
    peak_b = fmax(peak_b, s->s.busy >= 0 ? s->s.busy : s->busy_est); peak_th = fmax(peak_th, s->s.temp_hot);
    peak_tm = fmax(peak_tm, s->s.temp_mem); peak_c = fmax(peak_c, s->s.cpu_temp);
  }
  fputs("  \"peaks\": {\"gpu_temp_c\": ", f); json_num(f, peak_t);
  fputs(", \"gpu_hotspot_c\": ", f); json_num(f, peak_th);
  fputs(", \"vram_temp_c\": ", f); json_num(f, peak_tm);
  fputs(", \"cpu_temp_c\": ", f); json_num(f, peak_c);
  fputs(", \"power_w\": ", f); json_num(f, peak_p);
  fputs(", \"vram_used_mib\": ", f); json_num(f, peak_v);
  fputs(", \"gpu_busy_percent\": ", f); json_num(f, peak_b);
  fputs("},\n  \"steps\": [\n", f);
  for (int i = 0; i < g_nsteps; i++) {
    StepResult *s = &g_steps[i];
    fprintf(f, "    {\"stage\": %d, \"name\": ", s->stage); json_str(f, s->name);
    fprintf(f, ", \"instances\": %u, \"cubes\": %u, \"teapots\": %u, \"skulls\": %u, \"vertices\": %.0f, \"triangles\": %.0f, "
               "\"triangles_per_frame_all_passes\": %.0f, \"primitives_measured\": ",
            s->instances, s->count[MESH_CUBE], s->count[MESH_TEAPOT], s->count[MESH_SKULL], s->vertices, s->triangles, s->triangles_frame);
    json_num(f, s->prims_measured);
    fprintf(f, ", \"rt_spp\": %d, \"seconds\": %.2f, \"frames\": %.0f, \"fps\": %.3f, \"fps_min\": %.3f, \"fps_max\": %.3f, "
               "\"frame_ms\": %.3f, \"frame_ms_max\": %.3f, \"gpu_ms\": ",
            s->spp, s->seconds, s->frames, s->fps, s->fps_min, s->fps_max, s->frame_ms, s->frame_ms_max);
    json_num(f, s->gpu_ms);
    fputs(", \"gpu_busy_percent\": ", f); json_num(f, s->busy);
    fputs(", \"gpu_busy_estimated_percent\": ", f); json_num(f, s->busy_est);
    fputs(", \"vram_used_mib\": ", f); json_num(f, s->vram_used);
    fputs(", \"vram_total_mib\": ", f); json_num(f, s->vram_total);
    fputs(", \"gpu_temp_c\": ", f); json_num(f, s->temp);
    fputs(", \"gpu_hotspot_c\": ", f); json_num(f, s->temp_hot);
    fputs(", \"vram_temp_c\": ", f); json_num(f, s->temp_mem);
    fputs(", \"power_w\": ", f); json_num(f, s->power);
    fputs(", \"gpu_clock_mhz\": ", f); json_num(f, s->sclk);
    fputs(", \"fan_rpm\": ", f); json_num(f, s->fan);
    fputs(", \"cpu_temp_c\": ", f); json_num(f, s->cpu_temp);
    fputs(", \"temperatures\": ", f); json_str(f, s->temps);
    fprintf(f, "}%s\n", i + 1 < g_nsteps ? "," : "");
  }
  fputs("  ],\n  \"samples_columns\": [\"t_s\", \"stage\", \"instances\", \"fps\", \"frame_ms\", \"gpu_ms\", \"gpu_busy_percent\", "
        "\"gpu_busy_estimated_percent\", \"vram_used_mib\", \"vram_total_mib\", \"gpu_temp_c\", \"gpu_hotspot_c\", \"vram_temp_c\", "
        "\"power_w\", \"gpu_clock_mhz\", \"fan_rpm\", \"cpu_temp_c\"],\n  \"samples\": [\n", f);
  for (size_t i = 0; i < g_nsamples; i++) {
    Sample *s = &g_samples[i];
    double vals[] = {s->fps, s->frame_ms, s->gpu_ms, s->s.busy, s->busy_est, s->s.vram_used >= 0 ? s->s.vram_used : s->gl_vram_used,
                     s->s.vram_total, s->s.temp, s->s.temp_hot, s->s.temp_mem, s->s.power, s->s.sclk, s->s.fan, s->s.cpu_temp};
    fprintf(f, "    [%.2f, %d, %u", s->t, s->stage, s->instances);
    for (size_t k = 0; k < sizeof vals / sizeof *vals; k++) { fputs(", ", f); json_num(f, vals[k]); }
    fprintf(f, "]%s\n", i + 1 < g_nsamples ? "," : "");
  }
  fputs("  ]\n}\n", f);
  fclose(f);
  printf("Plik wynikow: %s\n", path);

  snprintf(path, sizeof path, "%s/%s.csv", S.out_dir, RI.file_base);
  f = fopen(path, "w");
  if (f) {
    /* separator ";" i pusta komorka przy braku czujnika: plik otwiera sie wprost w arkuszu */
    fputs("t_s;etap;instancje;fps;klatka_ms;gpu_ms;gpu_proc;gpu_proc_szac;vram_mib;vram_calk_mib;temp_c;hotspot_c;temp_vram_c;moc_w;zegar_mhz;wentylator;cpu_temp_c\n", f);
    for (size_t i = 0; i < g_nsamples; i++) {
      Sample *s = &g_samples[i];
      double vals[] = {s->fps, s->frame_ms, s->gpu_ms, s->s.busy, s->busy_est, s->s.vram_used >= 0 ? s->s.vram_used : s->gl_vram_used,
                       s->s.vram_total, s->s.temp, s->s.temp_hot, s->s.temp_mem, s->s.power, s->s.sclk, s->s.fan, s->s.cpu_temp};
      fprintf(f, "%.2f;%d;%u", s->t, s->stage + 1, s->instances);
      for (size_t k = 0; k < sizeof vals / sizeof *vals; k++) {
        if (vals[k] >= 0) fprintf(f, ";%.2f", vals[k]);
        else fputs(";", f);
      }
      fputc('\n', f);
    }
    fclose(f);
    printf("Plik CSV z probkami: %s\n", path);
  }
}

static void save_ppm(const char *path) {
  unsigned char *px = xmalloc((size_t)R.rw * R.rh * 3);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, R.fbo_final);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, R.rw, R.rh, GL_RGB, GL_UNSIGNED_BYTE, px);
  FILE *f = fopen(path, "wb");
  if (f) {
    fprintf(f, "P6\n%d %d\n255\n", R.rw, R.rh);
    for (int y = R.rh - 1; y >= 0; y--) fwrite(px + (size_t)y * R.rw * 3, 1, (size_t)R.rw * 3, f);
    fclose(f);
  }
  free(px);
}

/* ------------------------------------------------------------------ okno */

static SDL_Window *g_win;
static SDL_GLContext g_ctx;
static char g_capture[320];

static int open_window(const char *driver) {
  if (driver) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, driver);
  if (!sdl_init_video()) {
    printf("Sterownik wideo %s: %s\n", driver ? driver : "domyslny", SDL_GetError());
    return 0;
  }
  static const int versions[][2] = {{4, 6}, {4, 3}, {4, 0}, {3, 3}};
  int offscreen = driver && !strcmp(driver, "offscreen");
  for (size_t v = 0; v < sizeof versions / sizeof *versions; v++) {
    SDL_GL_ResetAttributes();
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, versions[v][0]);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, versions[v][1]);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
    /* okno na ekranie: rozmiar pulpitu; poza ekranem: rozdzielczosc renderowania */
    int w = S.res_w ? S.res_w : 1920, h = S.res_h ? S.res_h : 1080;
    if (!offscreen) sdl_desktop_size(&w, &h);
    g_win = sdl_create_window("APTester GPU 3D", w, h, !offscreen);
    if (!g_win) { printf("Okno (%s): %s\n", driver ? driver : "domyslny", SDL_GetError()); break; }
    g_ctx = SDL_GL_CreateContext(g_win);
    if (g_ctx) break;
    SDL_DestroyWindow(g_win);
    g_win = NULL;
  }
  if (!g_win || !g_ctx) {
    if (g_win) SDL_DestroyWindow(g_win);
    g_win = NULL;
    printf("Kontekst OpenGL 3.3+ (%s): %s\n", driver ? driver : "domyslny", SDL_GetError());
    SDL_Quit();
    return 0;
  }
  snprintf(RI.video, sizeof RI.video, "%s", SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
  SDL_GL_SetSwapInterval(0); /* bez synchronizacji z odswiezaniem: FPS nie moze byc ograniczony monitorem */
  sdl_sync_window(g_win); /* Wayland: rozmiar pelnego ekranu przychodzi od kompozytora */
  SDL_PumpEvents();
  sdl_pixel_size(g_win, &R.ww, &R.wh);
  if (R.ww <= 0 || R.wh <= 0) { R.ww = 1920; R.wh = 1080; }
  sdl_hide_cursor();
  return 1;
}

/* ------------------------------------------------------------------ glowna petla */

static void format_time(double s, char *buf, size_t n) {
  int t = (int)s;
  snprintf(buf, n, "%02d:%02d", t / 60, t % 60);
}

static void draw_hud(int stage, double fps_now, double fps_step, double frame_ms, double gpu_ms, double busy_est,
                     double vram_gl, double elapsed, const char *status) {
  if (!g_font_ok || !S.hud) return;
  Sensors s;
  pthread_mutex_lock(&g_sens_lock);
  s = g_sens;
  pthread_mutex_unlock(&g_sens_lock);
  char lines[10][256], name[160], t[16];
  int n = 0;
  stage_name(stage, name, sizeof name);
  format_time(elapsed, t, sizeof t);
  snprintf(lines[n++], 256, "APTester GPU 3D  |  %s", G.renderer);
  snprintf(lines[n++], 256, "Etap %d: %s", stage + 1, name);
  int tess = G.has_tess && S.tess > 1 ? S.tess : 1;
  snprintf(lines[n++], 256, "Wierzcholki: %s   Trojkaty: %s%s", grp(SC.vertices), grp(SC.triangles * tess_factor(tess)), tess > 1 ? " (po teselacji)" : "");
  if (gpu_ms > 0)
    snprintf(lines[n++], 256, "FPS: %.1f   sredni etapu: %.1f   klatka %.2f ms   GPU %.2f ms", fps_now, fps_step, frame_ms, gpu_ms);
  else
    snprintf(lines[n++], 256, "FPS: %.1f   sredni etapu: %.1f   klatka %.2f ms", fps_now, fps_step, frame_ms);
  char l4[256] = "", tmp[96];
  int o = 0;
  if (s.busy >= 0) o += snprintf(l4 + o, sizeof l4 - o, "GPU: %d%%", s.busy);
  else if (busy_est >= 0) o += snprintf(l4 + o, sizeof l4 - o, "GPU: ~%.0f%% (szac.)", busy_est);
  if (s.vram_used >= 0) o += snprintf(l4 + o, sizeof l4 - o, "   VRAM %.0f/%.0f MiB", s.vram_used, s.vram_total);
  else if (vram_gl > 0) o += snprintf(l4 + o, sizeof l4 - o, "   VRAM %.0f MiB (OpenGL)", vram_gl);
  if (s.power >= 0) o += snprintf(l4 + o, sizeof l4 - o, "   %.0f W", s.power);
  if (s.sclk >= 0) o += snprintf(l4 + o, sizeof l4 - o, "   %.0f MHz", s.sclk);
  if (s.fan >= 0) o += snprintf(l4 + o, sizeof l4 - o, "   wentylator %.0f", s.fan);
  snprintf(lines[n++], 256, "%s", o ? l4 : "GPU: brak czujnikow obciazenia");
  snprintf(lines[n++], 256, "Temperatury: %s%s", s.temps[0] ? s.temps : "brak czujnika karty",
           s.cpu_temp >= 0 ? (snprintf(tmp, sizeof tmp, "   CPU %.0f C", s.cpu_temp), tmp) : "");
  if (S.mode == 0)
    snprintf(lines[n++], 256, "Tryb: %s | MSAA %s | skala %.2f | teselacja %d | cienie %d | SSAO %d | swiatla %d",
             MODE_NAME[S.mode], R.samples > 1 ? (snprintf(tmp, sizeof tmp, "%dx", R.samples), tmp) : "wyl.", S.scale, tess,
             S.shadow, S.ssao, S.lights);
  else
    snprintf(lines[n++], 256, "Tryb: %s | probki %d | odbicia %d | AO %d | skala %.2f | swiatla %d%s",
             MODE_NAME[S.mode], S.rt_spp, S.rt_bounces, S.mode == 1 ? S.rt_ao : 0, S.scale, S.lights,
             S.mode == 1 && R.samples > 1 ? (snprintf(tmp, sizeof tmp, " | MSAA %dx", R.samples), tmp) : "");
  snprintf(lines[n++], 256, "Render %dx%d | czas %s | cel %.1f FPS | %s | Esc: przerwij", R.rw, R.rh, t, S.target_fps, status);
  float lh = g_font_px * 1.25f, pad = g_font_px * 0.6f;
  float w = 0;
  for (int i = 0; i < n; i++) {
    float x = 0, y = 0;
    for (const char *c = lines[i]; *c; c++) {
      int ch = (unsigned char)*c;
      if (ch < 32 || ch >= 128) ch = '?';
      stbtt_aligned_quad q;
      stbtt_GetBakedQuad(g_glyph, ATLAS, ATLAS, ch - 32, &x, &y, &q, 1);
    }
    w = fmaxf(w, x);
  }
  static const float bg[4] = {0, 0, 0, 0.55f}, white[4] = {1, 1, 1, 1}, yellow[4] = {1, 0.85f, 0.3f, 1};
  hud_box(8, 8, 8 + w + pad * 2, 8 + n * lh + pad * 1.2f, bg);
  for (int i = 0; i < n; i++) hud_text(8 + pad, 8 + pad * 0.6f + (i + 0.8f) * lh, lines[i], i == 3 ? yellow : white);
  hud_flush();
}

static void present(int stage, double fps_now, double fps_step, double frame_ms, double gpu_ms, double busy_est,
                    double vram_gl, double elapsed, const char *status) {
  if (!g_win) return;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(0, 0, R.ww, R.wh);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  /* obraz w proporcjach renderowania, wysrodkowany */
  float sx = (float)R.ww / R.rw, sy = (float)R.wh / R.rh, s = fminf(sx, sy);
  int vw = (int)(R.rw * s), vh = (int)(R.rh * s);
  glViewport((R.ww - vw) / 2, (R.wh - vh) / 2, vw, vh);
  glBindVertexArray(R.empty_vao);
  glUseProgram(R.prog_present);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, R.tex_final);
  glUniform1i(U(R.prog_present, "uTex"), 0);
  int taps = s < 0.99f ? (int)ceilf(1.0f / s) : 1;
  if (taps > 4) taps = 4;
  glUniform1i(U(R.prog_present, "uTaps"), taps);
  glUniform2f(U(R.prog_present, "uTexel"), 1.0f / R.rw, 1.0f / R.rh);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glViewport(0, 0, R.ww, R.wh);
  draw_hud(stage, fps_now, fps_step, frame_ms, gpu_ms, busy_est, vram_gl, elapsed, status);
  if (g_capture[0]) { /* tylko do testow programu: obraz okna z napisami */
    unsigned char *px = xmalloc((size_t)R.ww * R.wh * 3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, R.ww, R.wh, GL_RGB, GL_UNSIGNED_BYTE, px);
    FILE *f = fopen(g_capture, "wb");
    if (f) {
      fprintf(f, "P6\n%d %d\n255\n", R.ww, R.wh);
      for (int y = R.wh - 1; y >= 0; y--) fwrite(px + (size_t)y * R.ww * 3, 1, (size_t)R.ww * 3, f);
      fclose(f);
    }
    free(px);
  }
  SDL_GL_SwapWindow(g_win);
}

static void handle_events(void) {
  SDL_Event e;
  while (SDL_PollEvent(&e)) {
    if (e.type == SDL_EVENT_QUIT) g_stop = 1;
    else if (sdl_resize_event(&e) && e.window.data1 > 0 && e.window.data2 > 0) {
      R.ww = e.window.data1; /* kompozytor zmienil rozmiar okna (np. pelny ekran w Wayland) */
      R.wh = e.window.data2;
    }
    else if (e.type == SDL_EVENT_KEY_DOWN) {
      if (EVENT_KEY(e) == SDLK_ESCAPE || EVENT_KEY(e) == SDLK_Q) g_stop = 1;
      else if (EVENT_KEY(e) == SDLK_H) S.hud = !S.hud;
    }
  }
}

static void add_sample(Sample *s) {
  if (g_nsamples == g_samples_cap) {
    g_samples_cap = g_samples_cap ? g_samples_cap * 2 : 1024;
    g_samples = xrealloc(g_samples, g_samples_cap * sizeof(Sample));
  }
  g_samples[g_nsamples++] = *s;
}

static void timestamp(char *buf, size_t n, const char *fmt) {
  time_t t = time(NULL);
  struct tm tm;
  localtime_r(&t, &tm);
  strftime(buf, n, fmt, &tm);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  if (!parse_args(argc, argv)) { usage(); return 2; }
  struct sigaction sa = {0};
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGHUP, &sa, NULL);

  timestamp(RI.started, sizeof RI.started, "%Y-%m-%dT%H:%M:%S%z");
  timestamp(RI.file_base, sizeof RI.file_base, "gpu3d-%Y%m%d-%H%M%S");

  /* okno: sterownik z SDL_VIDEO_DRIVER, a gdy sie nie uda - renderowanie poza ekranem */
  const char *want = getenv("SDL_VIDEO_DRIVER");
  int opened = open_window(want && *want ? want : NULL);
  if (!opened && !(want && !strcmp(want, "offscreen"))) {
    printf("UWAGA: nie udalo sie otworzyc okna na monitorze. Test dziala dalej poza ekranem (bez obrazu).\n");
    opened = open_window("offscreen");
  }
  if (!opened) die("nie udalo sie utworzyc kontekstu OpenGL 3.3 (sterownik nie obsluguje OpenGL 3.3 lub nie dziala)");

  snprintf(G.renderer, sizeof G.renderer, "%s", (const char *)glGetString(GL_RENDERER));
  snprintf(G.vendor, sizeof G.vendor, "%s", (const char *)glGetString(GL_VENDOR));
  snprintf(G.version, sizeof G.version, "%s", (const char *)glGetString(GL_VERSION));
  const char *glsl = (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION);
  snprintf(G.glsl, sizeof G.glsl, "%s", glsl ? glsl : "?");
  glGetIntegerv(GL_MAJOR_VERSION, &G.gl_major);
  glGetIntegerv(GL_MINOR_VERSION, &G.gl_minor);
  int glver = G.gl_major * 10 + G.gl_minor;
  G.has_tess = glver >= 40;
  G.has_compute = glver >= 43;
  glGetIntegerv(GL_MAX_SAMPLES, &G.max_samples);
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &G.max_tex);
  GLint next = 0;
  glGetIntegerv(GL_NUM_EXTENSIONS, &next);
  for (GLint i = 0; i < next; i++) {
    const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
    if (!e) continue;
    if (!strcmp(e, "GL_NVX_gpu_memory_info")) G.nvx_mem = 1;
  }
  printf("== Karta: %s (%s)\n", G.renderer, G.vendor);
  printf("OpenGL %s, GLSL %s, okno: %s %dx%d\n", G.version, G.glsl, RI.video, R.ww, R.wh);
  if (!strcmp(RI.video, "offscreen")) printf("UWAGA: obraz nie jest wyswietlany (renderowanie poza ekranem)\n");
  if (!G.has_tess && S.tess > 1) printf("UWAGA: teselacja wymaga OpenGL 4.0, wylaczona\n");
  if (!G.has_compute && S.mode > 0) {
    printf("UWAGA: sledzenie promieni i sciezek wymaga OpenGL 4.3, test przechodzi na rasteryzacje\n");
    S.mode = 0;
  }

  find_cards();
  choose_card(G.vendor, G.renderer);
  if (g_card >= 0)
    printf("Czujniki: %s (sterownik %s, PCI %04x)\n", g_cards[g_card].name, g_cards[g_card].driver, g_cards[g_card].vendor);
  else
    printf("Czujniki: nie znaleziono karty w /sys/class/drm\n");
  read_sensors(&g_sens);
  pthread_t sens_thr;
  pthread_create(&sens_thr, NULL, sensor_thread, NULL);

  /* rozdzielczosc renderowania */
  int bw = S.res_w ? S.res_w : R.ww, bh = S.res_h ? S.res_h : R.wh;
  R.rw = (int)lroundf(bw * S.scale);
  R.rh = (int)lroundf(bh * S.scale);
  int lim = G.max_tex > 0 ? G.max_tex : 8192;
  if (R.rw > lim || R.rh > lim) {
    float k = fminf((float)lim / R.rw, (float)lim / R.rh);
    R.rw = (int)(R.rw * k); R.rh = (int)(R.rh * k);
    printf("UWAGA: rozdzielczosc renderowania ograniczona do %dx%d (limit karty)\n", R.rw, R.rh);
  }
  if (S.shadow > lim) S.shadow = lim;
  R.samples = S.msaa > 1 ? (S.msaa > G.max_samples ? G.max_samples : S.msaa) : 0;
  if (S.msaa > 1 && R.samples != S.msaa) printf("UWAGA: MSAA %dx niedostepne, uzyte %dx\n", S.msaa, R.samples);
  if (S.mode == 2) R.samples = 0; /* sledzenie sciezek: antyaliasing przez losowe probki w pikselu */

  double t0 = now_s();
  printf("Tworzenie siatek (gestosc %.2f)...\n", S.detail);
  make_meshes();
  for (int m = 0; m < MESH_GROUND; m++)
    printf("  %-9s wierzcholki %9s  trojkaty %9s\n", g_mesh[m].name, grp(g_mesh[m].nv), grp(g_mesh[m].nt));
  if (!create_programs()) die("nie udalo sie skompilowac shaderow");
  if (!create_targets()) die("nie udalo sie utworzyc buforow renderowania");
  upload_meshes();
  if (G.has_compute) upload_blas();
  glGenQueries(8, R.q_time);
  glGenQueries(1, &R.q_prims);
  font_init();
  GLenum err = glGetError();
  if (err != GL_NO_ERROR) printf("UWAGA: blad OpenGL podczas przygotowania: 0x%x\n", err);
  printf("Przygotowanie: %.1f s, pamiec bufora: %.0f MiB\n", now_s() - t0, R.bytes / 1048576.0);

  char msaa_txt[16];
  if (R.samples > 1) snprintf(msaa_txt, sizeof msaa_txt, "%dx", R.samples);
  else snprintf(msaa_txt, sizeof msaa_txt, "wyl.");
  printf("\n== Tryb: %s, render %dx%d (skala %.2f), MSAA %s, teselacja %d, cienie %d, SSAO %d, swiatla %d\n",
         MODE_NAME[S.mode], R.rw, R.rh, S.scale, msaa_txt, G.has_tess ? S.tess : 1,
         S.mode == 0 ? S.shadow : 0, S.mode == 0 ? S.ssao : 0, S.lights);
  if (S.mode > 0)
    printf("   Promienie: probki %d, odbicia %d, AO %d, cienie %s, odbicia lustrzane %s\n", S.rt_spp, S.rt_bounces, S.rt_ao,
           S.rt_shadows ? "tak" : "nie", S.rt_reflections ? "tak" : "nie");
  printf("Etap trwa %.0f s, test konczy sie, gdy sredni FPS etapu spadnie do %.1f.\n\n", S.step_seconds, S.target_fps);

  g_steps = xcalloc(64, sizeof(StepResult));
  double test_start = now_s(), last_present = 0, last_sample = test_start;
  const char *reason = NULL;
  int ok = 0;
  double prev_fps = -1;
  int stage = S.start_stage;
  for (;; stage++) {
    if (g_stop) break;
    if (S.max_stages && stage - S.start_stage >= S.max_stages) { reason = "osiagnieto limit etapow (test programu)"; break; }
    if (stage_instances(stage) > MAX_INSTANCES) { reason = "osiagnieto limit liczby obiektow przed spadkiem FPS"; break; }
    build_stage(stage);
    char name[160];
    stage_name(stage, name, sizeof name);
    int tess = G.has_tess && S.tess > 1 ? S.tess : 1;
    glFinish();
    /* rozgrzewka: pierwsze klatki etapu zawieraja kompilacje i przesylanie danych */
    double ws = now_s();
    int wf = 0;
    while (!g_stop && (wf < 2 || now_s() - ws < fmin(1.0, S.step_seconds * 0.15))) {
      Frame fr;
      setup_frame(&fr, now_s() - test_start);
      double fs = now_s();
      render_frame(&fr, 0);
      glFinish();
      g_last_frame_ms = (now_s() - fs) * 1000;
      wf++;
      g_frame_index++;
      if (now_s() - last_present > 1.0 / 30) {
        present(stage, 1000 / fmax(g_last_frame_ms, 1e-3), 0, g_last_frame_ms, 0, -1, -1, now_s() - test_start, "rozgrzewka");
        last_present = now_s();
        handle_events();
      }
      if (now_s() - ws > S.step_seconds * 3) break;
    }
    if (g_stop) break;

    StepResult *st = &g_steps[g_nsteps];
    memset(st, 0, sizeof *st);
    st->stage = stage;
    snprintf(st->name, sizeof st->name, "%s", name);
    st->instances = SC.n;
    memcpy(st->count, SC.count, sizeof st->count);
    st->vertices = SC.vertices;
    st->triangles = SC.triangles * tess_factor(tess);
    st->spp = S.rt_spp;
    st->fps_min = 1e30;
    st->prims_measured = -1;

    double ms = now_s(), win_start = ms, sum_gpu = 0, frame_max = 0;
    long frames = 0, win_frames = 0, gpu_n = 0, win_gpu_n = 0;
    double win_gpu = 0, fps_now = 0, frame_ms_now = 0, gpu_ms_now = 0, busy_est = -1, vram_gl = -1, vram_gl_total;
    double sum_busy = 0, sum_vram = 0, sum_vram_t = 0, sum_temp = 0, sum_hot = 0, sum_mem = 0, sum_pow = 0, sum_clk = 0, sum_fan = 0, sum_cpu = 0;
    int n_busy = 0, n_vram = 0, n_temp = 0, n_hot = 0, n_mem = 0, n_pow = 0, n_clk = 0, n_fan = 0, n_cpu = 0, n_est = 0;
    double sum_est = 0;
    int prims_pending = 0, prims_done = 0;
    int qi = 0;
    memset(R.q_busy, 0, sizeof R.q_busy);
    char last_temps[256] = "";
    for (;;) {
      double now = now_s();
      if (g_stop) break;
      if (now - ms >= S.step_seconds && frames >= 3) break;
      if (now - ms >= S.step_seconds * 4 && frames >= 1) break;
      Frame fr;
      setup_frame(&fr, now - test_start);
      /* najwyzej 2 klatki w kolejce: inaczej FPS mierzylby wysylanie polecen, a nie prace GPU */
      int fi = (int)(frames % 3);
      if (R.fence[fi]) {
        glClientWaitSync(R.fence[fi], GL_SYNC_FLUSH_COMMANDS_BIT, 60ull * 1000000000ull);
        glDeleteSync(R.fence[fi]);
        R.fence[fi] = 0;
      }
      int use_q = !R.q_busy[qi];
      if (use_q) glBeginQuery(GL_TIME_ELAPSED, R.q_time[qi]);
      int count_prims = !prims_pending && !prims_done && frames >= 1;
      double fs = now_s();
      render_frame(&fr, count_prims);
      if (count_prims) prims_pending = 1;
      if (use_q) { glEndQuery(GL_TIME_ELAPSED); R.q_busy[qi] = 1; qi = (qi + 1) % 8; }
      R.fence[fi] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      glFlush();
      frames++;
      win_frames++;
      g_frame_index++;
      double fe = now_s();
      double fms = (fe - fs) * 1000;
      /* czasy GPU z gotowych zapytan */
      for (int k = 0; k < 8; k++) {
        if (!R.q_busy[k]) continue;
        GLuint avail = 0;
        glGetQueryObjectuiv(R.q_time[k], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (!avail) continue;
        GLuint64 ns = 0;
        glGetQueryObjectui64v(R.q_time[k], GL_QUERY_RESULT, &ns);
        R.q_busy[k] = 0;
        sum_gpu += ns / 1e6;
        gpu_n++;
        win_gpu += ns / 1e6;
        win_gpu_n++;
      }
      if (prims_pending) {
        GLuint avail = 0;
        glGetQueryObjectuiv(R.q_prims, GL_QUERY_RESULT_AVAILABLE, &avail);
        if (avail) {
          GLuint64 v = 0;
          glGetQueryObjectui64v(R.q_prims, GL_QUERY_RESULT, &v);
          st->prims_measured = (double)v;
          prims_pending = 0;
          prims_done = 1;
        }
      }
      st->triangles_frame = g_submitted_tris;
      double wdt = fe - win_start;
      if (wdt >= 0.5 || (frames <= 3 && wdt > 0)) {
        fps_now = win_frames / wdt;
        frame_ms_now = wdt * 1000 / win_frames;
        gpu_ms_now = win_gpu_n ? win_gpu / win_gpu_n : 0;
        busy_est = win_gpu_n ? fmin(100, 100 * gpu_ms_now * fps_now / 1000) : -1;
        if (wdt >= 0.5) {
          st->fps_min = fmin(st->fps_min, fps_now);
          st->fps_max = fmax(st->fps_max, fps_now);
          win_start = fe; win_frames = 0; win_gpu = 0; win_gpu_n = 0;
        }
      }
      g_last_frame_ms = fms > frame_ms_now ? fms : frame_ms_now;
      frame_max = fmax(frame_max, fe - fs);
      if (fe - last_sample >= 0.5) {
        Sensors s;
        pthread_mutex_lock(&g_sens_lock);
        s = g_sens;
        pthread_mutex_unlock(&g_sens_lock);
        vram_gl = gl_vram_used(&vram_gl_total);
        Sample sm = {fe - test_start, fps_now, frame_ms_now, gpu_ms_now, stage, SC.n, s, vram_gl, busy_est};
        add_sample(&sm);
        last_sample = fe;
        if (s.busy >= 0) { sum_busy += s.busy; n_busy++; }
        if (busy_est >= 0) { sum_est += busy_est; n_est++; }
        double vu = s.vram_used >= 0 ? s.vram_used : vram_gl;
        if (vu >= 0) { sum_vram += vu; n_vram++; }
        if (s.vram_total >= 0) sum_vram_t = s.vram_total; else if (vram_gl_total > 0) sum_vram_t = vram_gl_total;
        if (s.temp >= 0) { sum_temp = fmax(sum_temp, s.temp); n_temp++; }
        if (s.temp_hot >= 0) { sum_hot = fmax(sum_hot, s.temp_hot); n_hot++; }
        if (s.temp_mem >= 0) { sum_mem = fmax(sum_mem, s.temp_mem); n_mem++; }
        if (s.power >= 0) { sum_pow += s.power; n_pow++; }
        if (s.sclk >= 0) { sum_clk += s.sclk; n_clk++; }
        if (s.fan >= 0) { sum_fan = fmax(sum_fan, s.fan); n_fan++; }
        if (s.cpu_temp >= 0) { sum_cpu = fmax(sum_cpu, s.cpu_temp); n_cpu++; }
        if (s.temps[0]) snprintf(last_temps, sizeof last_temps, "%s", s.temps);
        /* bezpieczenstwo: przegrzana karta konczy test */
        if (s.temp >= 105) {
          printf("BLAD: temperatura karty %.0f C - test przerwany, sprawdz chlodzenie\n", s.temp);
          reason = "przegrzanie: temperatura karty powyzej 105 C";
          g_overheat = 1;
          g_stop = 1;
        }
      }
      if (fe - last_present >= 1.0 / 30 || fms > 30) {
        char status[64];
        snprintf(status, sizeof status, "etap %.0f/%.0f s", fe - ms, S.step_seconds);
        present(stage, fps_now, frames / fmax(fe - ms, 1e-6), frame_ms_now, gpu_ms_now, busy_est, vram_gl, fe - test_start, status);
        last_present = now_s();
        handle_events();
      }
      if ((fe - test_start) / 60 > S.max_minutes) { reason = "osiagnieto limit czasu testu"; break; }
    }
    for (int k = 0; k < 3; k++)
      if (R.fence[k]) { glClientWaitSync(R.fence[k], GL_SYNC_FLUSH_COMMANDS_BIT, 60ull * 1000000000ull); glDeleteSync(R.fence[k]); R.fence[k] = 0; }
    glFinish();
    if (prims_pending) { /* ostatnia klatka skonczona: wynik licznika jest juz dostepny */
      GLuint64 v = 0;
      glGetQueryObjectui64v(R.q_prims, GL_QUERY_RESULT, &v);
      st->prims_measured = (double)v;
    }
    double secs = now_s() - ms;
    if (frames == 0 || secs <= 0) break;
    st->seconds = secs;
    st->frames = (double)frames;
    st->fps = frames / secs;
    st->frame_ms = secs * 1000 / frames;
    st->frame_ms_max = frame_max * 1000;
    if (st->fps_min > 1e29) st->fps_min = st->fps;
    if (st->fps_max <= 0) st->fps_max = st->fps;
    st->gpu_ms = gpu_n ? sum_gpu / gpu_n : -1;
    st->busy = n_busy ? sum_busy / n_busy : -1;
    st->busy_est = n_est ? sum_est / n_est : -1;
    st->vram_used = n_vram ? sum_vram / n_vram : -1;
    st->vram_total = sum_vram_t > 0 ? sum_vram_t : -1;
    st->temp = n_temp ? sum_temp : -1;
    st->temp_hot = n_hot ? sum_hot : -1;
    st->temp_mem = n_mem ? sum_mem : -1;
    st->power = n_pow ? sum_pow / n_pow : -1;
    st->sclk = n_clk ? sum_clk / n_clk : -1;
    st->fan = n_fan ? sum_fan : -1;
    st->cpu_temp = n_cpu ? sum_cpu : -1;
    snprintf(st->temps, sizeof st->temps, "%s", last_temps);
    g_nsteps++;
    if (g_nsteps % 64 == 0) g_steps = xrealloc(g_steps, (g_nsteps + 64) * sizeof(StepResult));

    char gpu[48] = "", temp[32] = "", vram[48] = "", pw[24] = "";
    if (st->busy >= 0) snprintf(gpu, sizeof gpu, " | GPU %3.0f%%", st->busy);
    else if (st->busy_est >= 0) snprintf(gpu, sizeof gpu, " | GPU ~%3.0f%%", st->busy_est);
    if (st->temp >= 0) snprintf(temp, sizeof temp, " | %.0f C", st->temp);
    if (st->vram_used >= 0) snprintf(vram, sizeof vram, " | VRAM %.0f MiB", st->vram_used);
    if (st->power >= 0) snprintf(pw, sizeof pw, " | %.0f W", st->power);
    printf("Etap %2d: %-9s x%-8u wierzch. %13s  trojk. %13s | %9.2f FPS (min %.2f) | klatka %8.2f ms%s%s%s%s%s\n",
           stage + 1, stage < 3 ? g_mesh[stage].name : "mieszane", SC.n, grp(st->vertices), grp(st->triangles), st->fps,
           st->fps_min, st->frame_ms, gpu, vram, temp, pw, S.mode > 0 ? (snprintf(name, sizeof name, " | probki %d", st->spp), name) : "");
    if (S.screenshot[0]) {
      char p[300];
      snprintf(p, sizeof p, "%s-%02d.ppm", S.screenshot, stage + 1);
      save_ppm(p);
      snprintf(g_capture, sizeof g_capture, "%s-%02d-ekran.ppm", S.screenshot, stage + 1);
      present(stage, st->fps, st->fps, st->frame_ms, st->gpu_ms, st->busy_est, -1, now_s() - test_start, "zrzut");
      g_capture[0] = 0;
    }
    if (g_stop) break;
    if (st->fps <= S.target_fps) {
      reason = "osiagnieto docelowy FPS";
      ok = 1;
      break;
    }
    if (reason) break;
    /* Sledzenie promieni: koszt rosnie z liczba obiektow logarytmicznie, wiec czasem rosnie tez liczba probek. */
    if (S.mode > 0 && S.auto_spp && stage >= 8 && prev_fps > 0 && st->fps > prev_fps * 0.7 && S.rt_spp < 1024) {
      S.rt_spp *= 2;
      printf("         FPS spadl o mniej niz 30%%: kolejne etapy z %d probkami na piksel\n", S.rt_spp);
    }
    prev_fps = st->fps;
  }
  if (!reason) reason = g_stop ? "przerwano" : "zakonczono";
  if (g_stop && !ok && !g_overheat && strncmp(reason, "przerwano", 9)) reason = "przerwano";

  RI.duration = now_s() - test_start;
  RI.ok = ok;
  snprintf(RI.reason, sizeof RI.reason, "%s", reason);
  timestamp(RI.finished, sizeof RI.finished, "%Y-%m-%dT%H:%M:%S%z");
  g_stop = 1;
  pthread_join(sens_thr, NULL);

  printf("\n== Podsumowanie\n");
  printf("Wynik: %s po %.0f s, etapow: %d\n", reason, RI.duration, g_nsteps);
  if (g_nsteps) {
    StepResult *first = &g_steps[0], *last = &g_steps[g_nsteps - 1];
    printf("FPS: od %.1f (%s) do %.2f (%s, %s trojkatow)\n", first->fps, first->name, last->fps, last->name, grp(last->triangles));
    double pt = -1, pp = -1, pv = -1, pb = -1;
    for (int i = 0; i < g_nsteps; i++) {
      pt = fmax(pt, g_steps[i].temp); pp = fmax(pp, g_steps[i].power); pv = fmax(pv, g_steps[i].vram_used);
      pb = fmax(pb, g_steps[i].busy >= 0 ? g_steps[i].busy : g_steps[i].busy_est);
    }
    if (pt >= 0) printf("Najwyzsza temperatura karty: %.0f C\n", pt);
    if (pp >= 0) printf("Najwyzsza srednia moc etapu: %.0f W\n", pp);
    if (pv >= 0) printf("Najwieksze zuzycie VRAM: %.0f MiB\n", pv);
    if (pb >= 0) printf("Najwyzsze obciazenie GPU: %.0f%%\n", pb);
  }
  write_results();
  if (g_win) {
    sdl_gl_destroy(g_ctx);
    SDL_DestroyWindow(g_win);
  }
  SDL_Quit();
  if (ok) return 0;
  if (g_overheat) return 4;
  return strncmp(reason, "przerwano", 9) ? 1 : 3;
}
