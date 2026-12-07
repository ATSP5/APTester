// Spis instrukcji CPU i test, czy naprawde dzialaja: kazda grupa jest wykonywana na kazdym
// watku, a wynik porownywany z obliczeniem referencyjnym w zwyklym kodzie x86.
// Ten sam plik kompiluje sie na x86-64 i na 32-bitowy x86 (wersja archeo): instrukcje, ktore
// w trybie 32-bitowym nie istnieja (operandy 64-bitowe, CMPXCHG16B), maja tam 32-bitowe odpowiedniki.
//   aptester-isa --list                 spis flag CPUID
//   aptester-isa                        kazdy watek po kolei (wskazuje uszkodzony rdzen)
//   aptester-isa --parallel --seconds N wszystkie watki naraz, pod obciazeniem i w temperaturze
//   aptester-isa --inject NAZWA:wrong|ill  symulacja usterki na ostatnim watku (do testow programu)
// Kod wyjscia: 0 = bez bledow, 1 = wykryto bledy, 2 = blad programu.
#define _GNU_SOURCE
#include <cpuid.h>
#include <errno.h>
#include <immintrin.h>
#include <x86intrin.h>
#if __has_include(<mm3dnow.h>)
#include <mm3dnow.h>
#define HAVE_3DNOW 1
#endif
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

typedef union {
    uint64_t q[8]; uint32_t d[16]; uint16_t w[32]; uint8_t b[64];
    int32_t sd[16]; int64_t sq[8]; int8_t sb[64];
    float f[16]; double pd[8];
} __attribute__((aligned(64))) V;

/* ---------- flagi CPUID ---------- */
enum { OS_NONE, OS_AVX, OS_AVX512 };
enum { EAX, EBX, ECX, EDX };
struct flag { const char *name; uint32_t leaf, sub; int reg, bit, os; };
static const struct flag FLAGS[] = {
    {"fpu",1,0,EDX,0,0},{"tsc",1,0,EDX,4,0},{"msr",1,0,EDX,5,0},{"cx8",1,0,EDX,8,0},{"sep",1,0,EDX,11,0},
    {"cmov",1,0,EDX,15,0},{"clflush",1,0,EDX,19,0},{"mmx",1,0,EDX,23,0},{"fxsr",1,0,EDX,24,0},
    {"sse",1,0,EDX,25,0},{"sse2",1,0,EDX,26,0},{"htt",1,0,EDX,28,0},
    {"sse3",1,0,ECX,0,0},{"pclmulqdq",1,0,ECX,1,0},{"monitor",1,0,ECX,3,0},{"vmx",1,0,ECX,5,0},{"smx",1,0,ECX,6,0},
    {"ssse3",1,0,ECX,9,0},{"fma",1,0,ECX,12,OS_AVX},{"cx16",1,0,ECX,13,0},{"sse4_1",1,0,ECX,19,0},{"sse4_2",1,0,ECX,20,0},
    {"x2apic",1,0,ECX,21,0},{"movbe",1,0,ECX,22,0},{"popcnt",1,0,ECX,23,0},{"aes",1,0,ECX,25,0},{"xsave",1,0,ECX,26,0},
    {"osxsave",1,0,ECX,27,0},{"avx",1,0,ECX,28,OS_AVX},{"f16c",1,0,ECX,29,OS_AVX},{"rdrand",1,0,ECX,30,0},{"hypervisor",1,0,ECX,31,0},
    {"fsgsbase",7,0,EBX,0,0},{"sgx",7,0,EBX,2,0},{"bmi1",7,0,EBX,3,0},{"hle",7,0,EBX,4,0},{"avx2",7,0,EBX,5,OS_AVX},
    {"bmi2",7,0,EBX,8,0},{"erms",7,0,EBX,9,0},{"invpcid",7,0,EBX,10,0},{"rtm",7,0,EBX,11,0},
    {"avx512f",7,0,EBX,16,OS_AVX512},{"avx512dq",7,0,EBX,17,OS_AVX512},{"rdseed",7,0,EBX,18,0},{"adx",7,0,EBX,19,0},{"smap",7,0,EBX,20,0},
    {"avx512ifma",7,0,EBX,21,OS_AVX512},{"clflushopt",7,0,EBX,23,0},{"clwb",7,0,EBX,24,0},{"avx512pf",7,0,EBX,26,OS_AVX512},
    {"avx512er",7,0,EBX,27,OS_AVX512},{"avx512cd",7,0,EBX,28,OS_AVX512},{"sha",7,0,EBX,29,0},{"avx512bw",7,0,EBX,30,OS_AVX512},{"avx512vl",7,0,EBX,31,OS_AVX512},
    {"avx512vbmi",7,0,ECX,1,OS_AVX512},{"umip",7,0,ECX,2,0},{"pku",7,0,ECX,3,0},{"waitpkg",7,0,ECX,5,0},{"avx512vbmi2",7,0,ECX,6,OS_AVX512},
    {"cet_ss",7,0,ECX,7,0},{"gfni",7,0,ECX,8,0},{"vaes",7,0,ECX,9,OS_AVX},{"vpclmulqdq",7,0,ECX,10,OS_AVX},{"avx512vnni",7,0,ECX,11,OS_AVX512},
    {"avx512bitalg",7,0,ECX,12,OS_AVX512},{"avx512vpopcntdq",7,0,ECX,14,OS_AVX512},{"rdpid",7,0,ECX,22,0},{"movdiri",7,0,ECX,27,0},{"movdir64b",7,0,ECX,28,0},
    {"fsrm",7,0,EDX,4,0},{"avx512_vp2intersect",7,0,EDX,8,OS_AVX512},{"serialize",7,0,EDX,14,0},{"hybrid",7,0,EDX,15,0},{"pconfig",7,0,EDX,18,0},
    {"amx_bf16",7,0,EDX,22,0},{"avx512_fp16",7,0,EDX,23,OS_AVX512},{"amx_tile",7,0,EDX,24,0},{"amx_int8",7,0,EDX,25,0},
    {"sha512",7,1,EAX,0,OS_AVX},{"sm3",7,1,EAX,1,OS_AVX},{"sm4",7,1,EAX,2,OS_AVX},{"avx_vnni",7,1,EAX,4,OS_AVX},{"avx512_bf16",7,1,EAX,5,OS_AVX512},
    {"cmpccxadd",7,1,EAX,7,0},{"avx_ifma",7,1,EAX,23,OS_AVX},
    {"xsaveopt",0xD,1,EAX,0,0},{"xsavec",0xD,1,EAX,1,0},{"xgetbv1",0xD,1,EAX,2,0},{"xsaves",0xD,1,EAX,3,0},
    {"lahf_lm",0x80000001,0,ECX,0,0},{"lzcnt",0x80000001,0,ECX,5,0},{"sse4a",0x80000001,0,ECX,6,0},{"misalignsse",0x80000001,0,ECX,7,0},
    {"3dnowprefetch",0x80000001,0,ECX,8,0},{"xop",0x80000001,0,ECX,11,OS_AVX},{"fma4",0x80000001,0,ECX,16,OS_AVX},{"tbm",0x80000001,0,ECX,21,0},
    {"syscall",0x80000001,0,EDX,11,0},{"nx",0x80000001,0,EDX,20,0},{"mmxext",0x80000001,0,EDX,22,0},{"pdpe1gb",0x80000001,0,EDX,26,0},
    {"rdtscp",0x80000001,0,EDX,27,0},{"lm",0x80000001,0,EDX,29,0},{"3dnowext",0x80000001,0,EDX,30,0},{"3dnow",0x80000001,0,EDX,31,0},
    {"clzero",0x80000008,0,EBX,0,0},{"wbnoinvd",0x80000008,0,EBX,9,0},
};
#define NFLAGS (sizeof FLAGS / sizeof FLAGS[0])

static int os_avx, os_avx512;

static __attribute__((target("xsave"))) uint64_t read_xcr0(void) { return _xgetbv(0); }

static void detect_os(void) {
    unsigned a, b, c, d;
    __cpuid(1, a, b, c, d);
    if (!(c & (1u << 27))) return;
    uint64_t xcr0 = read_xcr0();
    os_avx = (xcr0 & 6) == 6;
    os_avx512 = (xcr0 & 0xE6) == 0xE6;
}

static int claims(const struct flag *f) {
    unsigned r[4], maxl = __get_cpuid_max(f->leaf & 0x80000000u, NULL);
    if (maxl < f->leaf) return 0;
    __cpuid_count(f->leaf, f->sub, r[0], r[1], r[2], r[3]);
    return (r[f->reg] >> f->bit) & 1;
}

static const struct flag *find_flag(const char *name) {
    for (size_t i = 0; i < NFLAGS; i++)
        if (!strcmp(FLAGS[i].name, name)) return &FLAGS[i];
    return NULL;
}

/* 0 = procesor nie ma, 1 = dostepna, 2 = procesor deklaruje, ale system nie wlaczyl stanu rejestrow */
static int availability(const struct flag *f) {
    if (!f || !claims(f)) return 0;
    if (f->os == OS_AVX && !os_avx) return 2;
    if (f->os == OS_AVX512 && !os_avx512) return 2;
    return 1;
}

/* ---------- dane wejsciowe ---------- */
static uint64_t rng_state;
static uint64_t rnd(void) {
    uint64_t x = rng_state;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    return rng_state = x;
}
enum { P_RAW, P_F32, P_F64, P_B3 };
static void prepare(V *v, int mode) {
    for (int i = 0; i < 8; i++) v->q[i] = rnd();
    if (mode == P_F32) for (int i = 0; i < 16; i++) v->f[i] = (float)(rnd() & 0xFFF);       /* iloczyny dokladne w 24 bitach */
    if (mode == P_F64) for (int i = 0; i < 8; i++) v->pd[i] = (double)(rnd() & 0x3FFFFFF);  /* iloczyny dokladne w 53 bitach */
    if (mode == P_B3) for (int i = 0; i < 64; i++) v->b[i] &= 3;
}

/* ---------- oprogramowanie referencyjne: AES, GF(2^8), mnozenie bezprzeniesieniowe ---------- */
static uint8_t SBOX[256], ISBOX[256];
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1) r ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1B : 0));
        b >>= 1;
    }
    return r;
}
static void init_sbox(void) {
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
#define ROL8(x, s) ((uint8_t)(((x) << (s)) | ((x) >> (8 - (s)))))
        uint8_t x = (uint8_t)(q ^ ROL8(q, 1) ^ ROL8(q, 2) ^ ROL8(q, 3) ^ ROL8(q, 4));
        SBOX[p] = x ^ 0x63;
    } while (p != 1);
    SBOX[0] = 0x63;
    for (int i = 0; i < 256; i++) ISBOX[SBOX[i]] = (uint8_t)i;
}
static void sw_shift_sub(const uint8_t *s, uint8_t *o) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) o[c * 4 + r] = SBOX[s[((c + r) % 4) * 4 + r]];
}
static void sw_ishift_sub(const uint8_t *s, uint8_t *o) {
    for (int c = 0; c < 4; c++) for (int r = 0; r < 4; r++) o[c * 4 + r] = ISBOX[s[((c - r + 4) % 4) * 4 + r]];
}
static void sw_mix(uint8_t *o) {
    for (int c = 0; c < 4; c++) {
        uint8_t *x = o + c * 4, a = x[0], b = x[1], d = x[2], e = x[3];
        x[0] = gmul(a, 2) ^ gmul(b, 3) ^ d ^ e;
        x[1] = a ^ gmul(b, 2) ^ gmul(d, 3) ^ e;
        x[2] = a ^ b ^ gmul(d, 2) ^ gmul(e, 3);
        x[3] = gmul(a, 3) ^ b ^ d ^ gmul(e, 2);
    }
}
static void sw_imix(uint8_t *o) {
    for (int c = 0; c < 4; c++) {
        uint8_t *x = o + c * 4, a = x[0], b = x[1], d = x[2], e = x[3];
        x[0] = gmul(a, 14) ^ gmul(b, 11) ^ gmul(d, 13) ^ gmul(e, 9);
        x[1] = gmul(a, 9) ^ gmul(b, 14) ^ gmul(d, 11) ^ gmul(e, 13);
        x[2] = gmul(a, 13) ^ gmul(b, 9) ^ gmul(d, 14) ^ gmul(e, 11);
        x[3] = gmul(a, 11) ^ gmul(b, 13) ^ gmul(d, 9) ^ gmul(e, 14);
    }
}
static void sw_aesenc(const uint8_t *s, const uint8_t *k, uint8_t *o) {
    sw_shift_sub(s, o); sw_mix(o);
    for (int i = 0; i < 16; i++) o[i] ^= k[i];
}
static void sw_aesdec(const uint8_t *s, const uint8_t *k, uint8_t *o) {
    sw_ishift_sub(s, o); sw_imix(o);
    for (int i = 0; i < 16; i++) o[i] ^= k[i];
}
static void sw_clmul(uint64_t a, uint64_t b, uint64_t *lo, uint64_t *hi) {
    uint64_t l = 0, h = 0;
    for (int i = 0; i < 64; i++)
        if ((b >> i) & 1) { l ^= a << i; if (i) h ^= a >> (64 - i); }
    *lo = l; *hi = h;
}
static uint32_t ror32(uint32_t x, int n) { n &= 31; return n ? (x >> n) | (x << (32 - n)) : x; }
static uint32_t rol32(uint32_t x, int n) { return ror32(x, 32 - (n & 31)); }
/* Iloczyn 64 x 64 -> 128 bitow z mnozen 32-bitowych: dziala tak samo w trybie 32- i 64-bitowym. */
static __attribute__((unused)) void sw_mul64(uint64_t a, uint64_t b, uint64_t *lo, uint64_t *hi) {
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    *lo = (mid << 32) | (uint32_t)p00;
    *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
}
static __attribute__((unused)) unsigned popcount32(uint32_t v) { unsigned c = 0; while (v) { v &= v - 1; c++; } return c; }

/* ---------- testy: x_* wykonuje badane instrukcje, r_* liczy to samo w zwyklym kodzie ---------- */
#define UNUSED __attribute__((unused))
#define X(name, tgt) static __attribute__((noinline, target(tgt))) void x_##name(const V *a UNUSED, const V *b UNUSED, V *r)
#define XB(name) static __attribute__((noinline)) void x_##name(const V *a UNUSED, const V *b UNUSED, V *r)
#define R(name) static __attribute__((noinline)) void r_##name(const V *a UNUSED, const V *b UNUSED, V *r)
#define L128(p) _mm_load_si128((const __m128i *)(p))
#define S128(p, v) _mm_store_si128((__m128i *)(p), v)
#define L256(p) _mm256_load_si256((const __m256i *)(p))
#define S256(p, v) _mm256_store_si256((__m256i *)(p), v)
#define L512(p) _mm512_load_si512((const void *)(p))
#define S512(p, v) _mm512_store_si512((void *)(p), v)
#define FOR(n) for (int i = 0; i < (n); i++)

XB(x87) {
    int64_t x = a->sd[0], y = b->sd[0], out, sq = (int64_t)(a->d[1] >> 1) * (int64_t)(a->d[1] >> 1), root;
    __asm__ volatile("fildll %1\n\tfildll %2\n\tfmulp\n\tfistpll %0" : "=m"(out) : "m"(x), "m"(y) : "st", "st(1)");
    __asm__ volatile("fildll %1\n\tfsqrt\n\tfistpll %0" : "=m"(root) : "m"(sq) : "st");
    r->sq[0] = out; r->sq[1] = root;
}
R(x87) { r->sq[0] = (int64_t)a->sd[0] * (int64_t)b->sd[0]; r->sq[1] = a->d[1] >> 1; }

/* CMOV (od Pentium Pro): maksimum bez skokow, bez znaku (CMOVB) i ze znakiem (CMOVL). */
XB(cmov) {
    FOR(4) {
        uint32_t x = a->d[i], y = b->d[i], o = x, so = x;
        __asm__ volatile("cmpl %2, %1\n\tcmovbl %2, %0" : "+r"(o) : "r"(x), "r"(y) : "cc");
        __asm__ volatile("cmpl %2, %1\n\tcmovll %2, %0" : "+r"(so) : "r"(x), "r"(y) : "cc");
        r->d[i] = o; r->d[4 + i] = so;
    }
    (void)b;
}
R(cmov) { FOR(4) { r->d[i] = a->d[i] < b->d[i] ? b->d[i] : a->d[i]; r->sd[4 + i] = a->sd[i] < b->sd[i] ? b->sd[i] : a->sd[i]; } }

#ifdef HAVE_3DNOW
/* 3DNow! (AMD K6-2, Athlon, Phenom): dodawanie, mnozenie i maksimum par liczb pojedynczej precyzji. */
X(amd3dnow, "3dnow") {
    __m64 x, y;
    memcpy(&x, a->f, 8); memcpy(&y, b->f, 8);
    __m64 s = _m_pfadd(x, y), m = _m_pfmul(x, y), mx = _m_pfmax(x, y);
    memcpy(&r->f[0], &s, 8); memcpy(&r->f[2], &m, 8); memcpy(&r->f[4], &mx, 8);
    _m_femms();
}
R(amd3dnow) { FOR(2) { int p = (int)a->f[i], q = (int)b->f[i]; r->f[i] = (float)(p + q); r->f[2 + i] = (float)(p * q); r->f[4 + i] = (float)(p > q ? p : q); } }
#endif

X(mmx, "mmx") {
    __m64 v = _mm_add_pi16(*(const __m64 *)a, *(const __m64 *)b);
    v = _mm_xor_si64(v, *(const __m64 *)&a->q[1]);
    memcpy(&r->q[0], &v, 8);
    _mm_empty();
}
R(mmx) { FOR(4) r->w[i] = (uint16_t)((a->w[i] + b->w[i]) ^ a->w[i + 4]); }

X(sse, "sse") {
    __m128 x = _mm_load_ps(a->f), y = _mm_load_ps(b->f);
    _mm_store_ps(r->f, _mm_add_ps(x, y));
    _mm_store_ps(r->f + 4, _mm_mul_ps(x, y));
    _mm_store_ps(r->f + 8, _mm_sqrt_ps(_mm_mul_ps(x, x)));
}
R(sse) { FOR(4) { int p = (int)a->f[i], q = (int)b->f[i]; r->f[i] = (float)(p + q); r->f[i + 4] = (float)(p * q); r->f[i + 8] = (float)p; } }

X(sse2, "sse2") {
    __m128i x = L128(a), y = L128(b);
    S128(&r->q[0], _mm_add_epi64(x, y));
    S128(&r->q[2], _mm_mul_epu32(x, y));
    S128(&r->q[4], _mm_sub_epi8(x, y));
}
R(sse2) {
    FOR(2) { r->q[i] = a->q[i] + b->q[i]; r->q[i + 2] = (uint64_t)a->d[i * 2] * b->d[i * 2]; }
    FOR(16) r->b[32 + i] = (uint8_t)(a->b[i] - b->b[i]);
}

X(sse2d, "sse2") {
    __m128d x = _mm_load_pd(a->pd), y = _mm_load_pd(b->pd);
    _mm_store_pd(r->pd, _mm_mul_pd(x, y));
    _mm_store_pd(r->pd + 2, _mm_add_pd(x, y));
    __m128d y1 = _mm_add_pd(y, _mm_set1_pd(1));  /* nigdy zero */
    _mm_store_pd(r->pd + 4, _mm_div_pd(_mm_mul_pd(x, y1), y1));
}
R(sse2d) {
    FOR(2) {
        int64_t p = (int64_t)a->pd[i], q = (int64_t)b->pd[i];
        r->pd[i] = (double)(p * q); r->pd[i + 2] = (double)(p + q);
        r->pd[i + 4] = (double)p;
    }
}

X(sse3, "sse3") {
    _mm_store_ps(r->f, _mm_hadd_ps(_mm_load_ps(a->f), _mm_load_ps(b->f)));
    S128(&r->q[2], _mm_lddqu_si128((const __m128i *)&a->b[3]));
}
R(sse3) {
    r->f[0] = (float)((int)a->f[0] + (int)a->f[1]); r->f[1] = (float)((int)a->f[2] + (int)a->f[3]);
    r->f[2] = (float)((int)b->f[0] + (int)b->f[1]); r->f[3] = (float)((int)b->f[2] + (int)b->f[3]);
    FOR(16) r->b[16 + i] = a->b[3 + i];
}

X(ssse3, "ssse3") {
    S128(&r->q[0], _mm_shuffle_epi8(L128(a), L128(b)));
    S128(&r->q[2], _mm_alignr_epi8(L128(a), L128(b), 5));
    S128(&r->q[4], _mm_abs_epi16(L128(a)));
}
R(ssse3) {
    FOR(16) r->b[i] = (b->b[i] & 0x80) ? 0 : a->b[b->b[i] & 15];
    FOR(16) r->b[16 + i] = i < 11 ? b->b[i + 5] : a->b[i - 11];
    FOR(8) { int16_t v = (int16_t)a->w[i]; r->w[16 + i] = (uint16_t)(v < 0 ? -v : v); }
}

X(sse41, "sse4.1") {
    S128(&r->q[0], _mm_mullo_epi32(L128(a), L128(b)));
    S128(&r->q[2], _mm_min_epi32(L128(a), L128(b)));
    S128(&r->q[4], _mm_blendv_epi8(L128(a), L128(b), L128(&a->q[2])));
    r->d[12] = (uint32_t)_mm_testz_si128(L128(a), L128(b));
}
R(sse41) {
    FOR(4) { r->d[i] = a->d[i] * b->d[i]; r->sd[4 + i] = a->sd[i] < b->sd[i] ? a->sd[i] : b->sd[i]; }
    FOR(16) r->b[32 + i] = (a->b[16 + i] & 0x80) ? b->b[i] : a->b[i];
    r->d[12] = !((a->q[0] & b->q[0]) | (a->q[1] & b->q[1]));
}

X(sse42, "sse4.2") {
#ifdef __x86_64__
    r->q[0] = _mm_crc32_u64(a->q[0], b->q[0]);
#else
    r->q[0] = _mm_crc32_u32(_mm_crc32_u32((uint32_t)a->q[0], (uint32_t)b->q[0]), (uint32_t)(b->q[0] >> 32));
#endif
    r->q[1] = _mm_crc32_u8((uint32_t)a->d[2], b->b[9]);
    S128(&r->q[2], _mm_cmpgt_epi64(L128(a), L128(b)));
}
static uint32_t sw_crc(uint32_t crc, uint64_t v, int bytes) {
    FOR(bytes) {
        crc ^= (uint8_t)(v >> (8 * i));
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1)));
    }
    return crc;
}
R(sse42) {
    r->q[0] = sw_crc((uint32_t)a->q[0], b->q[0], 8);
    r->q[1] = sw_crc(a->d[2], b->b[9], 1);
    FOR(2) r->q[2 + i] = a->sq[i] > b->sq[i] ? ~0ull : 0;
}

X(pcmp, "sse4.2") {
    r->d[0] = (uint32_t)_mm_cmpestri(L128(a), 16, L128(b), 16, _SIDD_UBYTE_OPS | _SIDD_CMP_EQUAL_EACH | _SIDD_LEAST_SIGNIFICANT);
}
R(pcmp) { int f = 16; for (int i = 15; i >= 0; i--) if (a->b[i] == b->b[i]) f = i; r->d[0] = (uint32_t)f; }

#ifdef __x86_64__
X(popcnt, "popcnt") { r->q[0] = (uint64_t)_mm_popcnt_u64(a->q[0]); }
R(popcnt) { uint64_t c = 0, v = a->q[0]; while (v) { v &= v - 1; c++; } r->q[0] = c; }

X(lzcnt, "lzcnt") { r->q[0] = _lzcnt_u64(a->q[0] >> (b->b[0] & 63)); r->q[1] = _lzcnt_u64(0); }
R(lzcnt) {
    uint64_t v = a->q[0] >> (b->b[0] & 63), c = 0;
    for (int i = 63; i >= 0 && !((v >> i) & 1); i--) c++;
    r->q[0] = c; r->q[1] = 64;
}

X(bmi1, "bmi") {
    r->q[0] = _andn_u64(a->q[0], b->q[0]);
    r->q[1] = _blsi_u64(a->q[0]);
    r->q[2] = _blsr_u64(a->q[0]);
    r->q[3] = _blsmsk_u64(a->q[0]);
    r->q[4] = _tzcnt_u64(a->q[0] << (b->b[0] & 63));
    r->q[5] = _bextr_u64(a->q[0], b->b[1] & 63, b->b[2] & 31);
}
R(bmi1) {
    uint64_t v = a->q[0];
    r->q[0] = ~v & b->q[0];
    r->q[1] = v & (0 - v);
    r->q[2] = v & (v - 1);
    r->q[3] = v ^ (v - 1);
    uint64_t s = v << (b->b[0] & 63), c = 0;
    while (c < 64 && !((s >> c) & 1)) c++;
    r->q[4] = c;
    int len = b->b[2] & 31;
    r->q[5] = (v >> (b->b[1] & 63)) & ((1ull << len) - 1);
}

X(bmi2, "bmi2") {
    unsigned long long hi;
    r->q[0] = _pdep_u64(a->q[0], b->q[0]);
    r->q[1] = _pext_u64(a->q[0], b->q[0]);
    r->q[2] = _bzhi_u64(a->q[0], b->b[0] & 63);
    r->q[3] = _mulx_u64(a->q[1], b->q[1], &hi);
    r->q[4] = hi;
    uint64_t cnt3 = b->b[3] & 63, cnt4 = b->b[4] & 63, o;
    __asm__ volatile("rorxq $17, %1, %0" : "=r"(o) : "r"(a->q[2]));
    r->q[5] = o;
    __asm__ volatile("shlxq %2, %1, %0" : "=r"(o) : "r"(a->q[3]), "r"(cnt3));
    r->q[6] = o;
    __asm__ volatile("sarxq %2, %1, %0" : "=r"(o) : "r"(a->q[4]), "r"(cnt4));
    r->q[7] = o;
}
R(bmi2) {
    uint64_t v = a->q[0], m = b->q[0], dep = 0, ext = 0; int k = 0;
    FOR(64) if ((m >> i) & 1) { if ((v >> k) & 1) dep |= 1ull << i; k++; }
    k = 0;
    FOR(64) if ((m >> i) & 1) { if ((v >> i) & 1) ext |= 1ull << k; k++; }
    r->q[0] = dep; r->q[1] = ext;
    r->q[2] = v & ((1ull << (b->b[0] & 63)) - 1);
    sw_mul64(a->q[1], b->q[1], &r->q[3], &r->q[4]);
    r->q[5] = (a->q[2] >> 17) | (a->q[2] << 47);
    r->q[6] = a->q[3] << (b->b[3] & 63);
    r->sq[7] = a->sq[4] >> (b->b[4] & 63);
}

X(adx, "adx") {
    unsigned long long o;
    unsigned char c = _addcarryx_u64(0, a->q[0], b->q[0], &o);
    r->q[0] = o;
    c = _addcarryx_u64(c, a->q[1], b->q[1], &o);
    r->q[1] = o; r->q[2] = c;
}
R(adx) {
    uint64_t s0 = a->q[0] + b->q[0], c0 = s0 < a->q[0];
    uint64_t s1 = a->q[1] + b->q[1], c1 = s1 < a->q[1];
    uint64_t s2 = s1 + c0;
    c1 |= s2 < s1;
    r->q[0] = s0; r->q[1] = s2; r->q[2] = c1;
}

XB(movbe) { uint64_t o; __asm__ volatile("movbeq %1, %0" : "=r"(o) : "m"(a->q[0])); r->q[0] = o; (void)b; }
R(movbe) { uint64_t o = 0; FOR(8) o |= (uint64_t)a->b[i] << (56 - 8 * i); r->q[0] = o; }

#else
/* Tryb 32-bitowy: te same instrukcje z operandami 32-bitowymi (wersji 64-bitowych tu nie ma). */
X(popcnt, "popcnt") { r->q[0] = (uint64_t)_mm_popcnt_u32(a->d[0]) + _mm_popcnt_u32(a->d[1]); }
R(popcnt) { r->q[0] = popcount32(a->d[0]) + popcount32(a->d[1]); }

X(lzcnt, "lzcnt") { FOR(2) r->d[i] = _lzcnt_u32(a->d[i] >> (b->b[i] & 31)); r->d[2] = _lzcnt_u32(0); }
R(lzcnt) {
    FOR(2) { uint32_t v = a->d[i] >> (b->b[i] & 31), c = 0; for (int k = 31; k >= 0 && !((v >> k) & 1); k--) c++; r->d[i] = c; }
    r->d[2] = 32;
}

X(bmi1, "bmi") {
    FOR(2) {
        uint32_t v = a->d[i];
        r->d[6 * i + 0] = _andn_u32(v, b->d[i]);
        r->d[6 * i + 1] = _blsi_u32(v);
        r->d[6 * i + 2] = _blsr_u32(v);
        r->d[6 * i + 3] = _blsmsk_u32(v);
        r->d[6 * i + 4] = _tzcnt_u32(v << (b->b[i] & 31));
        r->d[6 * i + 5] = _bextr_u32(v, b->b[2 + i] & 31, b->b[4 + i] & 15);
    }
}
R(bmi1) {
    FOR(2) {
        uint32_t v = a->d[i], s = v << (b->b[i] & 31), c = 0;
        r->d[6 * i + 0] = ~v & b->d[i];
        r->d[6 * i + 1] = v & (0 - v);
        r->d[6 * i + 2] = v & (v - 1);
        r->d[6 * i + 3] = v ^ (v - 1);
        while (c < 32 && !((s >> c) & 1)) c++;
        r->d[6 * i + 4] = c;
        r->d[6 * i + 5] = (v >> (b->b[2 + i] & 31)) & ((1u << (b->b[4 + i] & 15)) - 1);
    }
}

X(bmi2, "bmi2") {
    unsigned hi;
    r->d[0] = _pdep_u32(a->d[0], b->d[0]);
    r->d[1] = _pext_u32(a->d[0], b->d[0]);
    r->d[2] = _bzhi_u32(a->d[0], b->b[0] & 31);
    r->d[3] = _mulx_u32(a->d[1], b->d[1], &hi);
    r->d[4] = hi;
    uint32_t cnt3 = b->b[3] & 31, cnt4 = b->b[4] & 31, o;
    __asm__ volatile("rorxl $17, %1, %0" : "=r"(o) : "r"(a->d[2]));
    r->d[5] = o;
    __asm__ volatile("shlxl %2, %1, %0" : "=r"(o) : "r"(a->d[3]), "r"(cnt3));
    r->d[6] = o;
    __asm__ volatile("sarxl %2, %1, %0" : "=r"(o) : "r"(a->d[4]), "r"(cnt4));
    r->d[7] = o;
}
R(bmi2) {
    uint32_t v = a->d[0], m = b->d[0], dep = 0, ext = 0; int k = 0;
    FOR(32) if ((m >> i) & 1) { if ((v >> k) & 1) dep |= 1u << i; k++; }
    k = 0;
    FOR(32) if ((m >> i) & 1) { if ((v >> i) & 1) ext |= 1u << k; k++; }
    r->d[0] = dep; r->d[1] = ext;
    r->d[2] = v & (uint32_t)((1ull << (b->b[0] & 31)) - 1);
    uint64_t p = (uint64_t)a->d[1] * b->d[1];
    r->d[3] = (uint32_t)p; r->d[4] = (uint32_t)(p >> 32);
    r->d[5] = (a->d[2] >> 17) | (a->d[2] << 15);
    r->d[6] = a->d[3] << (b->b[3] & 31);
    r->sd[7] = a->sd[4] >> (b->b[4] & 31);
}

X(adx, "adx") {
    unsigned o;
    unsigned char c = 0;
    FOR(4) { c = _addcarryx_u32(c, a->d[i], b->d[i], &o); r->d[i] = o; }
    r->d[4] = c;
}
R(adx) {
    uint64_t c = 0;
    FOR(4) { uint64_t s = (uint64_t)a->d[i] + b->d[i] + c; r->d[i] = (uint32_t)s; c = s >> 32; }
    r->d[4] = (uint32_t)c;
}

XB(movbe) {
    uint32_t o0, o1;
    __asm__ volatile("movbel %1, %0" : "=r"(o0) : "m"(a->d[0]));
    __asm__ volatile("movbel %1, %0" : "=r"(o1) : "m"(a->d[1]));
    r->d[0] = o0; r->d[1] = o1; (void)b;
}
R(movbe) {
    FOR(2) r->d[i] = (uint32_t)a->b[4 * i] << 24 | (uint32_t)a->b[4 * i + 1] << 16 | (uint32_t)a->b[4 * i + 2] << 8 | a->b[4 * i + 3];
}

#endif

X(f16c, "f16c") {
    /* Polowa precyzji ma 11 bitow mantysy: wartosci ponizej 2048 przechodza bez zaokraglen. */
    __m128 x = _mm_cvtepi32_ps(_mm_and_si128(_mm_cvttps_epi32(_mm_load_ps(a->f)), _mm_set1_epi32(0x7FF)));
    _mm_store_ps(r->f, _mm_cvtph_ps(_mm_cvtps_ph(x, _MM_FROUND_TO_NEAREST_INT)));
}
R(f16c) { FOR(4) r->f[i] = (float)((int)a->f[i] & 0x7FF); }

X(fma, "fma") {
    _mm256_store_pd(r->pd, _mm256_fmadd_pd(_mm256_load_pd(a->pd), _mm256_load_pd(b->pd), _mm256_load_pd(a->pd + 4)));
    _mm_store_pd(r->pd + 4, _mm_fmsub_pd(_mm_load_pd(a->pd), _mm_load_pd(b->pd), _mm_load_pd(a->pd + 4)));
}
R(fma) {
    FOR(4) r->pd[i] = (double)((int64_t)a->pd[i] * (int64_t)b->pd[i] + (int64_t)a->pd[i + 4]);
    FOR(2) r->pd[4 + i] = (double)((int64_t)a->pd[i] * (int64_t)b->pd[i] - (int64_t)a->pd[i + 4]);
}

X(fma4, "fma4") { _mm_store_pd(r->pd, _mm_macc_pd(_mm_load_pd(a->pd), _mm_load_pd(b->pd), _mm_load_pd(a->pd + 4))); }
R(fma4) { FOR(2) r->pd[i] = (double)((int64_t)a->pd[i] * (int64_t)b->pd[i] + (int64_t)a->pd[i + 4]); }

X(xop, "xop") { S128(&r->q[0], _mm_roti_epi32(L128(a), 7)); }
R(xop) { FOR(4) r->d[i] = rol32(a->d[i], 7); }

X(sse4a, "sse4a") { S128(&r->q[0], _mm_extracti_si64(L128(a), 16, 8)); }
R(sse4a) { r->q[0] = (a->q[0] >> 8) & 0xFFFF; }  /* gorne 64 bity wyniku sa nieokreslone */

X(avx, "avx") {
    __m256d x = _mm256_load_pd(a->pd), y = _mm256_load_pd(b->pd);
    _mm256_store_pd(r->pd, _mm256_mul_pd(x, y));
    _mm256_store_pd(r->pd + 4, _mm256_permute2f128_pd(_mm256_add_pd(x, y), x, 0x21));
}
R(avx) {
    FOR(4) r->pd[i] = (double)((int64_t)a->pd[i] * (int64_t)b->pd[i]);
    r->pd[4] = (double)((int64_t)a->pd[2] + (int64_t)b->pd[2]);
    r->pd[5] = (double)((int64_t)a->pd[3] + (int64_t)b->pd[3]);
    r->pd[6] = a->pd[0]; r->pd[7] = a->pd[1];
}

X(avx2, "avx2") {
    __m256i x = L256(a), y = L256(b);
    S256(&r->q[0], _mm256_add_epi32(x, y));
    S256(&r->q[4], _mm256_mullo_epi32(x, y));
}
R(avx2) { FOR(8) { r->d[i] = a->d[i] + b->d[i]; r->d[8 + i] = a->d[i] * b->d[i]; } }

X(avx2p, "avx2") {
    __m256i x = L256(a), y = L256(b), idx = _mm256_and_si256(x, _mm256_set1_epi32(15));
    S256(&r->q[0], _mm256_permutevar8x32_epi32(x, y));
    S256(&r->q[4], _mm256_i32gather_epi32((const int *)b->d, idx, 4));
}
R(avx2p) { FOR(8) { r->d[i] = a->d[b->d[i] & 7]; r->d[8 + i] = b->d[a->d[i] & 15]; } }

X(avx2s, "avx2") {
    __m256i x = L256(a), y = L256(b), c = _mm256_and_si256(y, _mm256_set1_epi32(31));
    S256(&r->q[0], _mm256_sllv_epi32(x, c));
    S256(&r->q[4], _mm256_shuffle_epi8(x, y));
}
R(avx2s) {
    FOR(8) r->d[i] = a->d[i] << (b->d[i] & 31);
    FOR(32) { int lane = i & ~15; r->b[32 + i] = (b->b[i] & 0x80) ? 0 : a->b[lane + (b->b[i] & 15)]; }
}

X(aes, "aes") {
    S128(&r->q[0], _mm_aesenc_si128(L128(a), L128(b)));
    S128(&r->q[2], _mm_aesenclast_si128(L128(a), L128(b)));
    S128(&r->q[4], _mm_aesdec_si128(L128(a), L128(b)));
    S128(&r->q[6], _mm_aesdeclast_si128(L128(a), L128(b)));
}
R(aes) {
    sw_aesenc(a->b, b->b, r->b);
    sw_shift_sub(a->b, r->b + 16); FOR(16) r->b[16 + i] ^= b->b[i];
    sw_aesdec(a->b, b->b, r->b + 32);
    sw_ishift_sub(a->b, r->b + 48); FOR(16) r->b[48 + i] ^= b->b[i];
}

X(vaes, "vaes,avx2") {
    S256(&r->q[0], _mm256_aesenc_epi128(L256(a), L256(b)));
    S256(&r->q[4], _mm256_aesdec_epi128(L256(a), L256(b)));
}
R(vaes) {
    sw_aesenc(a->b, b->b, r->b); sw_aesenc(a->b + 16, b->b + 16, r->b + 16);
    sw_aesdec(a->b, b->b, r->b + 32); sw_aesdec(a->b + 16, b->b + 16, r->b + 48);
}

X(pclmul, "pclmul") {
    S128(&r->q[0], _mm_clmulepi64_si128(L128(a), L128(b), 0x00));
    S128(&r->q[2], _mm_clmulepi64_si128(L128(a), L128(b), 0x11));
}
R(pclmul) { sw_clmul(a->q[0], b->q[0], &r->q[0], &r->q[1]); sw_clmul(a->q[1], b->q[1], &r->q[2], &r->q[3]); }

X(vpclmul, "vpclmulqdq,avx2") { S256(&r->q[0], _mm256_clmulepi64_epi128(L256(a), L256(b), 0x00)); }
R(vpclmul) { sw_clmul(a->q[0], b->q[0], &r->q[0], &r->q[1]); sw_clmul(a->q[2], b->q[2], &r->q[2], &r->q[3]); }

X(gfni, "gfni,sse2") { S128(&r->q[0], _mm_gf2p8mul_epi8(L128(a), L128(b))); }
R(gfni) { FOR(16) r->b[i] = gmul(a->b[i], b->b[i]); }

/* SHA-256: definicje z Intel SDM, opis SHA256RNDS2 / SHA256MSG1 / SHA256MSG2. */
X(sha, "sha,sse4.1") {
    S128(&r->q[0], _mm_sha256rnds2_epu32(L128(a), L128(&a->q[2]), L128(b)));
    S128(&r->q[2], _mm_sha256msg1_epu32(L128(a), L128(b)));
    S128(&r->q[4], _mm_sha256msg2_epu32(L128(a), L128(b)));
}
static uint32_t s0(uint32_t x) { return ror32(x, 7) ^ ror32(x, 18) ^ (x >> 3); }
static uint32_t s1(uint32_t x) { return ror32(x, 17) ^ ror32(x, 19) ^ (x >> 10); }
R(sha) {
    uint32_t A = a->d[7], B = a->d[6], C = a->d[3], D = a->d[2], E = a->d[5], F = a->d[4], G = a->d[1], H = a->d[0];
    FOR(2) {
        uint32_t ch = (E & F) ^ (~E & G), ma = (A & B) ^ (A & C) ^ (B & C);
        uint32_t S1 = ror32(E, 6) ^ ror32(E, 11) ^ ror32(E, 25), S0 = ror32(A, 2) ^ ror32(A, 13) ^ ror32(A, 22);
        uint32_t t = ch + S1 + b->d[i] + H, na = t + ma + S0, ne = t + D;
        H = G; G = F; F = E; E = ne; D = C; C = B; B = A; A = na;
    }
    r->d[3] = A; r->d[2] = B; r->d[1] = E; r->d[0] = F;
    r->d[7] = a->d[3] + s0(b->d[0]); r->d[6] = a->d[2] + s0(a->d[3]);
    r->d[5] = a->d[1] + s0(a->d[2]); r->d[4] = a->d[0] + s0(a->d[1]);
    uint32_t w16 = a->d[0] + s1(b->d[2]), w17 = a->d[1] + s1(b->d[3]);
    r->d[8] = w16; r->d[9] = w17; r->d[10] = a->d[2] + s1(w16); r->d[11] = a->d[3] + s1(w17);
}

/* AVX-512: celowo proste operacje na kazdym pasie, zeby falszywy alarm byl nieprawdopodobny. */
X(avx512f, "avx512f") {
    __m512i x = L512(a), y = L512(b);
    S512(r, _mm512_add_epi32(x, y));
}
R(avx512f) { FOR(16) r->d[i] = a->d[i] + b->d[i]; }

X(avx512fm, "avx512f") {
    __m512i x = L512(a), y = L512(b);
    S512(r, _mm512_mask_mullo_epi32(x, (__mmask16)b->w[0], x, y));
}
R(avx512fm) { FOR(16) r->d[i] = ((b->w[0] >> i) & 1) ? a->d[i] * b->d[i] : a->d[i]; }

X(avx512fd, "avx512f") { _mm512_store_pd(r->pd, _mm512_fmadd_pd(_mm512_load_pd(a->pd), _mm512_load_pd(b->pd), _mm512_load_pd(b->pd))); }
R(avx512fd) { FOR(8) r->pd[i] = (double)(((int64_t)a->pd[i] + 1) * (int64_t)b->pd[i]); }

X(avx512fg, "avx512f") {
    __m512i idx = _mm512_and_si512(L512(a), _mm512_set1_epi32(15));
    S512(r, _mm512_i32gather_epi32(idx, b->d, 4));
}
R(avx512fg) { FOR(16) r->d[i] = b->d[a->d[i] & 15]; }

X(avx512bw, "avx512bw") {
    S512(r, _mm512_add_epi8(L512(a), L512(b)));
}
R(avx512bw) { FOR(64) r->b[i] = (uint8_t)(a->b[i] + b->b[i]); }

X(avx512dq, "avx512dq") { S512(r, _mm512_mullo_epi64(L512(a), L512(b))); }
R(avx512dq) { FOR(8) r->q[i] = a->q[i] * b->q[i]; }

X(avx512vl, "avx512vl,avx512f") {
    S256(r, _mm256_mask_add_epi32(L256(a), (__mmask8)b->b[0], L256(a), L256(b)));
}
R(avx512vl) { FOR(8) r->d[i] = ((b->b[0] >> i) & 1) ? a->d[i] + b->d[i] : a->d[i]; }

X(avx512cd, "avx512cd") { S512(r, _mm512_lzcnt_epi32(L512(a))); }
R(avx512cd) { FOR(16) { uint32_t v = a->d[i], c = 0; for (int k = 31; k >= 0 && !((v >> k) & 1); k--) c++; r->d[i] = c; } }

X(avx512ifma, "avx512ifma,avx512f") { S512(r, _mm512_madd52lo_epu64(L512(a), L512(b), L512(a))); }
R(avx512ifma) {
    const uint64_t M = (1ull << 52) - 1;
    FOR(8) r->q[i] = a->q[i] + (((b->q[i] & M) * (a->q[i] & M)) & M);  /* nizsze 52 bity iloczynu */
}

X(avx512vbmi, "avx512vbmi,avx512f") { S512(r, _mm512_permutexvar_epi8(L512(a), L512(b))); }
R(avx512vbmi) { FOR(64) r->b[i] = b->b[a->b[i] & 63]; }

X(avx512vbmi2, "avx512vbmi2,avx512f") { S512(r, _mm512_shldv_epi32(L512(a), L512(b), L512(a))); }
R(avx512vbmi2) { FOR(16) { uint64_t c = ((uint64_t)a->d[i] << 32) | b->d[i]; r->d[i] = (uint32_t)((c << (a->d[i] & 31)) >> 32); } }

static uint32_t vnni_lane(uint32_t s, const uint8_t *u, const int8_t *v) {
    int32_t t = 0;
    for (int k = 0; k < 4; k++) t += (int32_t)u[k] * (int32_t)v[k];
    return s + (uint32_t)t;
}
X(avx512vnni, "avx512vnni,avx512f") { S512(r, _mm512_dpbusd_epi32(L512(a), L512(a), L512(b))); }
R(avx512vnni) { FOR(16) r->d[i] = vnni_lane(a->d[i], a->b + 4 * i, b->sb + 4 * i); }

X(avxvnni, "avxvnni") { S256(r, _mm256_dpbusd_avx_epi32(L256(a), L256(a), L256(b))); }
R(avxvnni) { FOR(8) r->d[i] = vnni_lane(a->d[i], a->b + 4 * i, b->sb + 4 * i); }

X(avx512bitalg, "avx512bitalg,avx512bw,avx512f") { S512(r, _mm512_popcnt_epi8(L512(a))); }
R(avx512bitalg) { FOR(64) r->b[i] = (uint8_t)__builtin_popcount(a->b[i]); }

X(avx512vpopcntdq, "avx512vpopcntdq,avx512f") { S512(r, _mm512_popcnt_epi64(L512(a))); }
R(avx512vpopcntdq) { FOR(8) { uint64_t c = 0, v = a->q[i]; while (v) { v &= v - 1; c++; } r->q[i] = c; } }

/* Testy bez prostego odpowiednika w zwyklym kodzie: wynik 0 = dobrze, inaczej blad. */
static uint64_t c_got, c_want;

#ifdef __x86_64__
#define RAND_STEP _rdrand64_step
#define SEED_STEP _rdseed64_step
typedef unsigned long long rand_t;
#else
#define RAND_STEP _rdrand32_step
#define SEED_STEP _rdseed32_step
typedef unsigned rand_t;
#endif
static __attribute__((target("rdrnd"))) int c_rdrand(void) {
    rand_t v[4];
    FOR(4) { int tries = 0; while (!RAND_STEP(&v[i])) if (++tries > 1000) { c_got = 0; c_want = 1; return 1; } }
    /* Znana usterka AMD: RDRAND zglasza sukces, ale zwraca same jedynki. */
    if (v[0] == v[1] && v[1] == v[2] && v[2] == v[3]) { c_got = v[0]; c_want = ~v[0]; return 1; }
    return 0;
}
static __attribute__((target("rdseed"))) int c_rdseed(void) {
    rand_t v[4];
    FOR(4) { int tries = 0; while (!SEED_STEP(&v[i])) { if (++tries > 100000) { c_got = 0; c_want = 1; return 1; } _mm_pause(); } }
    if (v[0] == v[1] && v[1] == v[2] && v[2] == v[3]) { c_got = v[0]; c_want = ~v[0]; return 1; }
    return 0;
}
#ifdef __x86_64__
static int c_cx16(void) {
    static __thread union { uint64_t q[2]; unsigned __int128 o; } mem __attribute__((aligned(16)));
    uint64_t x = rnd(), y = rnd(), nx = rnd(), ny = rnd();
    mem.q[0] = x; mem.q[1] = y;
    uint64_t ax = x, dx = y; unsigned char ok;
    __asm__ volatile("lock cmpxchg16b %1\n\tsete %0" : "=q"(ok), "+m"(mem.o), "+a"(ax), "+d"(dx) : "b"(nx), "c"(ny) : "cc");
    if (!ok || mem.q[0] != nx || mem.q[1] != ny) { c_got = mem.q[0]; c_want = nx; return 1; }
    return 0;
}
#define CX_NAME "CMPXCHG16B"
#define CX_FLAG "cx16"
#else
/* Tryb 32-bitowy: CMPXCHG8B (od Pentium), 64-bitowa zamiana EDX:EAX z pamiecia, nowa wartosc w ECX:EBX. */
static int c_cx16(void) {
    static __thread union { uint32_t d[2]; uint64_t q; } mem __attribute__((aligned(8)));
    uint64_t x = rnd(), nx = rnd();
    mem.q = x;
    uint32_t ax = (uint32_t)x, dx = (uint32_t)(x >> 32); unsigned char ok;
    __asm__ volatile("lock cmpxchg8b %1\n\tsete %0" : "=q"(ok), "+m"(mem.q), "+a"(ax), "+d"(dx)
                     : "b"((uint32_t)nx), "c"((uint32_t)(nx >> 32)) : "cc");
    if (!ok || mem.q != nx) { c_got = mem.q; c_want = nx; return 1; }
    /* Porownanie nieudane: pamiec ma zostac bez zmian, a EDX:EAX dostac jej zawartosc. */
    uint32_t bx = ax ^ 1, bd = dx;
    __asm__ volatile("lock cmpxchg8b %1\n\tsete %0" : "=q"(ok), "+m"(mem.q), "+a"(bx), "+d"(bd)
                     : "b"(0u), "c"(0u) : "cc");
    if (ok || mem.q != nx || bx != (uint32_t)nx || bd != (uint32_t)(nx >> 32)) { c_got = mem.q; c_want = nx; return 1; }
    return 0;
}
#define CX_NAME "CMPXCHG8B"
#define CX_FLAG "cx8"
#endif
static int c_rdtscp(void) {
    unsigned aux; uint64_t t1 = __rdtscp(&aux), t2 = __rdtscp(&aux);
    if (t2 < t1) { c_got = t2; c_want = t1; return 1; }
    return 0;
}

typedef void (*xfn)(const V *, const V *, V *);
struct test { const char *name, *need; xfn x, ref; int len, prep; int (*custom)(void); };
#define T(n, need, tname, len, prep) {n, need, x_##tname, r_##tname, len, prep, NULL}
#define C(n, need, fn) {n, need, NULL, NULL, 0, 0, fn}
static const struct test TESTS[] = {
    T("x87", "fpu", x87, 16, P_RAW),
    T("CMOV", "cmov", cmov, 32, P_RAW),
    T("MMX", "mmx", mmx, 8, P_RAW),
#ifdef HAVE_3DNOW
    T("3DNow!", "3dnow", amd3dnow, 24, P_F32),
#endif
    T("SSE", "sse", sse, 48, P_F32),
    T("SSE2 (calkowite)", "sse2", sse2, 48, P_RAW),
    T("SSE2 (zmiennoprzecinkowe)", "sse2", sse2d, 16 + 16 + 16, P_F64),
    T("SSE3", "sse3", sse3, 32, P_F32),
    T("SSSE3", "ssse3", ssse3, 48, P_RAW),
    T("SSE4.1", "sse4_1", sse41, 52, P_RAW),
    T("SSE4.2 (CRC32, PCMPGTQ)", "sse4_2", sse42, 32, P_RAW),
    T("SSE4.2 (PCMPESTRI)", "sse4_2", pcmp, 4, P_B3),
    T("SSE4a", "sse4a", sse4a, 8, P_RAW),
    T("POPCNT", "popcnt", popcnt, 8, P_RAW),
    T("LZCNT", "lzcnt", lzcnt, 16, P_RAW),
    T("BMI1", "bmi1", bmi1, 48, P_RAW),
    T("BMI2", "bmi2", bmi2, 64, P_RAW),
    T("ADX", "adx", adx, 24, P_RAW),
    T("MOVBE", "movbe", movbe, 8, P_RAW),
    T("F16C", "f16c", f16c, 16, P_F32),
    T("FMA3", "fma", fma, 48, P_F64),
    T("FMA4", "fma4", fma4, 16, P_F64),
    T("XOP", "xop", xop, 16, P_RAW),
    T("AVX", "avx", avx, 64, P_F64),
    T("AVX2 (arytmetyka)", "avx2", avx2, 64, P_RAW),
    T("AVX2 (permutacje, gather)", "avx2", avx2p, 64, P_RAW),
    T("AVX2 (przesuniecia, tasowanie)", "avx2", avx2s, 64, P_RAW),
    T("AES-NI", "aes", aes, 64, P_RAW),
    T("VAES", "vaes", vaes, 64, P_RAW),
    T("PCLMULQDQ", "pclmulqdq", pclmul, 32, P_RAW),
    T("VPCLMULQDQ", "vpclmulqdq", vpclmul, 32, P_RAW),
    T("GFNI", "gfni", gfni, 16, P_RAW),
    T("SHA-NI", "sha", sha, 48, P_RAW),
    T("AVX-VNNI", "avx_vnni", avxvnni, 32, P_RAW),
    T("AVX-512F (arytmetyka)", "avx512f", avx512f, 64, P_RAW),
    T("AVX-512F (maski)", "avx512f", avx512fm, 64, P_RAW),
    T("AVX-512F (FMA)", "avx512f", avx512fd, 64, P_F64),
    T("AVX-512F (gather)", "avx512f", avx512fg, 64, P_RAW),
    T("AVX-512BW", "avx512bw", avx512bw, 64, P_RAW),
    T("AVX-512DQ", "avx512dq", avx512dq, 64, P_RAW),
    T("AVX-512VL", "avx512vl", avx512vl, 32, P_RAW),
    T("AVX-512CD", "avx512cd", avx512cd, 64, P_RAW),
    T("AVX-512 IFMA", "avx512ifma", avx512ifma, 64, P_RAW),
    T("AVX-512 VBMI", "avx512vbmi", avx512vbmi, 64, P_RAW),
    T("AVX-512 VBMI2", "avx512vbmi2", avx512vbmi2, 64, P_RAW),
    T("AVX-512 VNNI", "avx512vnni", avx512vnni, 64, P_RAW),
    T("AVX-512 BITALG", "avx512bitalg", avx512bitalg, 64, P_RAW),
    T("AVX-512 VPOPCNTDQ", "avx512vpopcntdq", avx512vpopcntdq, 64, P_RAW),
    C("RDRAND", "rdrand", c_rdrand),
    C("RDSEED", "rdseed", c_rdseed),
    C(CX_NAME, CX_FLAG, c_cx16),
    C("RDTSCP", "rdtscp", c_rdtscp),
};
#define NTESTS (sizeof TESTS / sizeof TESTS[0])

/* ---------- wyniki wspolne dla procesow ---------- */
struct res { uint64_t runs, wrong, sigs; int last_sig; uint64_t got, want; int offset; };
static struct res *results;  /* [ncpu * NTESTS] */
static int *cpus, ncpu;
static volatile int *dead;   /* proces watku zginal */
#define RES(c, t) (&results[(size_t)(c) * NTESTS + (t)])

static sigjmp_buf jump;
static volatile sig_atomic_t in_test;
static void on_fault(int sig) {
    if (in_test) siglongjmp(jump, sig);
    _exit(3);
}

static int inject_test = -1, inject_ill;
static int inject_active;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* Jedno wykonanie testu. Zwraca 0 gdy dobrze. */
static int run_once(const struct test *t, int idx, struct res *r) {
    static __thread V a, b, got, want;
    int sig = sigsetjmp(jump, 1);
    if (sig) {
        in_test = 0;
        alarm(0);
        r->sigs++; r->last_sig = sig;
        return 1;
    }
    in_test = 1;
    alarm(10);
    int bad = 0;
    if (inject_active && idx == inject_test && inject_ill) __asm__ volatile("ud2");
    if (t->custom) {
        bad = t->custom();
        if (bad) { r->got = c_got; r->want = c_want; r->offset = 0; }
    } else {
        for (int n = 0; n < 16 && !bad; n++) {
            prepare(&a, t->prep);
            prepare(&b, t->prep);
            memset(&got, 0, sizeof got);
            memset(&want, 0, sizeof want);
            t->x(&a, &b, &got);
            t->ref(&a, &b, &want);
            if (inject_active && idx == inject_test) got.b[0] ^= 1;
            if (memcmp(&got, &want, (size_t)t->len)) {
                bad = 1;
                for (int i = 0; i < t->len; i++)
                    if (got.b[i] != want.b[i]) { r->offset = i & ~7; break; }
                r->got = got.q[r->offset / 8];
                r->want = want.q[r->offset / 8];
            }
        }
    }
    alarm(0);
    in_test = 0;
    if (bad) r->wrong++;
    return bad;
}

static void worker(int c, const char *usable, double slice, double until) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpus[c], &set);
    if (sched_setaffinity(0, sizeof set, &set)) _exit(4);
    rng_state = 0x9E3779B97F4A7C15ull ^ ((uint64_t)(c + 1) * 0xBF58476D1CE4E5B9ull) ^ __rdtsc();
    if (!rng_state) rng_state = 1;
    inject_active = (c == ncpu - 1);
    struct sigaction sa = {0};
    sa.sa_handler = on_fault;
    sa.sa_flags = SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGILL, &sa, NULL); sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL); sigaction(SIGALRM, &sa, NULL);
    do {
        for (size_t i = 0; i < NTESTS; i++) {
            if (!usable[i]) continue;
            struct res *r = RES(c, i);
            double end = now() + slice;
            do { run_once(&TESTS[i], (int)i, r); r->runs++; } while (now() < end);
        }
    } while (now() < until);
    _exit(0);
}

static int sysfs_int(int cpu, const char *name) {
    char path[128]; int v = -1;
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/%s", cpu, name);
    FILE *f = fopen(path, "r");
    if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
    return v;
}

/* Tych grup nie dalo sie sprawdzic na procesorze ani w emulatorze podczas tworzenia programu.
   Identyczny zly wynik na wszystkich watkach moze wiec oznaczac blad samego testu. */
static int unverified(const struct test *t) {
    return !strncmp(t->need, "avx512", 6) || !strcmp(t->need, "gfni") || !strcmp(t->need, "vpclmulqdq") || !strcmp(t->need, "avx_vnni");
}

static const char *sig_name(int s) {
    return s == SIGILL ? "SIGILL: procesor odrzucil instrukcje mimo deklaracji w CPUID" :
           s == SIGSEGV ? "SIGSEGV" : s == SIGBUS ? "SIGBUS" : s == SIGFPE ? "SIGFPE" :
           s == SIGALRM ? "instrukcja nie zakonczyla sie w 10 s" : "sygnal";
}

static void print_cpu_id(void) {
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[512];
    int printed = 0;
    if (!f) return;
    while (fgets(line, sizeof line, f) && printed < 5) {
        if (!strncmp(line, "model name", 10) || !strncmp(line, "vendor_id", 9) || !strncmp(line, "cpu family", 10) ||
            !strncmp(line, "stepping", 8) || !strncmp(line, "microcode", 9)) { fputs(line, stdout); printed++; }
    }
    fclose(f);
}

static void list_flags(void) {
    print_cpu_id();
    int counts[3] = {0};
    for (int state = 1; state >= 0; state -= 1) {
        printf("\n%s:\n", state ? "Obslugiwane (CPUID)" : "Nieobslugiwane przez ten procesor");
        int col = 0;
        for (size_t i = 0; i < NFLAGS; i++) {
            int a = availability(&FLAGS[i]);
            if ((state && a == 0) || (!state && a != 0)) continue;
            printf("  %-20s%s", FLAGS[i].name, a == 2 ? "*" : " ");
            counts[a]++;
            if (++col % 4 == 0) putchar('\n');
        }
        if (col % 4) putchar('\n');
    }
    if (counts[2]) printf("\n* procesor deklaruje, ale system nie wlaczyl obslugi rejestrow (XCR0), wiec instrukcje sa niedostepne.\n");
    printf("\nFlagi jadra i obejscia bledow: zobacz lscpu (sekcja Vulnerabilities) i /proc/cpuinfo (bugs).\n");
    printf("Testy dzialania: %zu grup instrukcji, polecenie aptester-isa.\n", NTESTS);
}

int main(int argc, char **argv) {
    int parallel = 0, list = 0;
    double seconds = 0, slice = 0.03;
    char inject_name[64] = "";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--list")) list = 1;
        else if (!strcmp(argv[i], "--parallel")) parallel = 1;
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--inject") && i + 1 < argc) {
            char *arg = argv[++i], *colon = strrchr(arg, ':');
            if (!colon) { fprintf(stderr, "--inject NAZWA:wrong|ill\n"); return 2; }
            inject_ill = !strcmp(colon + 1, "ill");
            snprintf(inject_name, sizeof inject_name, "%.*s", (int)(colon - arg), arg);
        } else { fprintf(stderr, "uzycie: aptester-isa [--list] [--parallel] [--seconds N] [--inject NAZWA:wrong|ill]\n"); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    detect_os();
    init_sbox();
    if (list) { list_flags(); return 0; }

    char usable[NTESTS];
    int n_usable = 0, n_disabled = 0;
    for (size_t i = 0; i < NTESTS; i++) {
        int a = availability(find_flag(TESTS[i].need));
        usable[i] = a == 1;
        n_usable += a == 1;
        n_disabled += a == 2;
        if (inject_name[0] && !strcmp(TESTS[i].name, inject_name)) inject_test = (int)i;
    }
    if (inject_name[0] && inject_test < 0) { fprintf(stderr, "nieznany test: %s\n", inject_name); return 2; }

    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof allowed, &allowed)) { perror("sched_getaffinity"); return 2; }
    ncpu = CPU_COUNT(&allowed);
    cpus = calloc((size_t)ncpu, sizeof *cpus);
    for (int i = 0, c = 0; i < CPU_SETSIZE && c < ncpu; i++) if (CPU_ISSET(i, &allowed)) cpus[c++] = i;

    results = mmap(NULL, sizeof(struct res) * NTESTS * (size_t)ncpu, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    dead = mmap(NULL, sizeof(int) * (size_t)ncpu, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (results == MAP_FAILED || dead == MAP_FAILED) { perror("mmap"); return 2; }

    print_cpu_id();
    printf("Watki: %d, grupy instrukcji do sprawdzenia: %d z %zu, tryb: %s\n\n", ncpu, n_usable, NTESTS,
           parallel ? "wszystkie watki naraz" : "kazdy watek po kolei");

    /* Dziecko na watek: uszkodzona instrukcja moze zabic proces, ale nie caly test. */
    if (parallel) {
        double until = now() + (seconds > 0 ? seconds : 60);
        for (int c = 0; c < ncpu; c++) {
            pid_t p = fork();
            if (p == 0) worker(c, usable, 0.02, until);
            if (p < 0) { perror("fork"); return 2; }
        }
        int st; pid_t p;
        while ((p = wait(&st)) > 0) if (!WIFEXITED(st) || WEXITSTATUS(st)) dead[0]++;
    } else {
        for (int c = 0; c < ncpu; c++) {
            pid_t p = fork();
            if (p == 0) worker(c, usable, slice, 0);
            if (p < 0) { perror("fork"); return 2; }
            int st = 0;
            waitpid(p, &st, 0);
            if (!WIFEXITED(st) || WEXITSTATUS(st)) { dead[c] = 1; printf("BLAD: proces testowy na CPU %d zakonczyl sie nieprawidlowo\n", cpus[c]); }
        }
    }

    int failed = 0, uncertain = 0;
    int *cpu_fail = calloc((size_t)ncpu, sizeof *cpu_fail);
    for (size_t i = 0; i < NTESTS; i++) {
        const struct flag *f = find_flag(TESTS[i].need);
        int a = availability(f);
        if (a == 0) { printf("  brak       %s\n", TESTS[i].name); continue; }
        if (a == 2) { printf("  wylaczone  %s (CPUID tak, system nie wlaczyl rejestrow)\n", TESTS[i].name); continue; }
        int bad = 0, sigs = 0; uint64_t runs = 0;
        for (int c = 0; c < ncpu; c++) {
            struct res *r = RES(c, i);
            runs += r->runs;
            bad += r->wrong || r->sigs;
            sigs += r->sigs > 0;
        }
        if (!bad) { printf("  OK         %-32s %d/%d watkow, %llu wykonan\n", TESTS[i].name, ncpu, ncpu, (unsigned long long)runs); continue; }
        if (ncpu > 1 && bad == ncpu && !sigs && unverified(&TESTS[i])) {
            uncertain++;
            printf("  NIEPEWNE   %-32s zly wynik na wszystkich watkach; ten test nie byl sprawdzony na takim procesorze,\n"
                   "             wiec moze to byc blad programu, a nie procesora\n", TESTS[i].name);
            continue;
        }
        failed++;
        for (int c = 0; c < ncpu; c++) { struct res *r = RES(c, i); if (r->wrong || r->sigs) cpu_fail[c]++; }
        printf("  BLAD       %-32s na %d z %d watkow\n", TESTS[i].name, bad, ncpu);
        for (int c = 0; c < ncpu; c++) {
            struct res *r = RES(c, i);
            if (!r->wrong && !r->sigs) continue;
            printf("             CPU %d (rdzen %d, gniazdo %d): zle wyniki %llu z %llu", cpus[c], sysfs_int(cpus[c], "core_id"),
                   sysfs_int(cpus[c], "physical_package_id"), (unsigned long long)r->wrong, (unsigned long long)r->runs);
            if (r->wrong) printf(", ostatni: 0x%016llx zamiast 0x%016llx (bajt %d)", (unsigned long long)r->got, (unsigned long long)r->want, r->offset);
            if (r->sigs) printf(", wyjatki %llu: %s", (unsigned long long)r->sigs, sig_name(r->last_sig));
            putchar('\n');
        }
    }
    int ndead = 0;
    for (int c = 0; c < ncpu; c++) ndead += dead[c];

    printf("\n");
    if (n_disabled) printf("Grupy wylaczone przez system: %d. To nie jest usterka procesora.\n", n_disabled);
    if (claims(find_flag("hypervisor"))) printf("UWAGA: maszyna wirtualna: lista instrukcji zalezy od ustawien hiperwizora.\n");
    if (failed || ndead) {
        int suspects = 0;
        for (int c = 0; c < ncpu; c++) suspects += cpu_fail[c] > 0;
        if (suspects && suspects < ncpu) {
            printf("Podejrzane watki:");
            for (int c = 0; c < ncpu; c++) if (cpu_fail[c]) printf(" CPU %d (rdzen %d)", cpus[c], sysfs_int(cpus[c], "core_id"));
            printf("\nBledy tylko na czesci rdzeni wskazuja na usterke tych rdzeni albo zbyt niskie napiecie lub podkrecanie.\n");
        } else if (suspects) {
            printf("Bledy na wszystkich watkach wskazuja na blad wspolny: mikrokod, podkrecanie, zasilanie albo sam procesor.\n");
        }
        printf("WYNIK: BLAD (grup z bledami: %d)\n", failed);
        return 1;
    }
    if (uncertain) printf("Grupy niepewne: %d. Nie wliczaja sie do wyniku.\n", uncertain);
    printf("WYNIK: OK (sprawdzone grupy: %d, watki: %d)\n", n_usable - uncertain, ncpu);
    return 0;
}
