// Test RAM z dzialajacego Linuksa: oprocz wykrycia bledu podaje adres fizyczny, uszkodzone bity
// i watek, na ktorym blad wystapil. Interpretacje wynikow robi aptester-ram-test.
//   aptester-ramtest [--mb N] [--passes N] [--threads N] [--json PLIK] [--inject-bit B]
// W systemie 32-bitowym proces adresuje najwyzej ok. 3 GiB: wieksza pamiec aptester-ram-test dzieli
// na kilka procesow (kazdy z --mb i --threads), a ich wyniki laczy w jeden raport.
// Obszar dzielony jest miedzy watki, a podzial zmienia sie miedzy wzorcami, wiec ten sam adres
// jest czytany przez rozne rdzenie: pozwala to odroznic pamiec od rdzenia lub kontrolera.
// --inject-bit B przestawia bit B jednego slowa po kazdym zapisie (symulacja usterki, do testow programu).
// Kod wyjscia: 0 = bez bledow, 1 = wykryto bledy, 2 = blad programu.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define BLOCK (1024 * 1024 / 8)  /* slow w bloku: co tyle sprawdzamy przerwanie */
#define MAX_ADDRS (1u << 16)
#define MAX_PRINT 20

static uint64_t *mem;
static size_t words;
static int nthreads, pagemap_fd = -1;
static volatile sig_atomic_t stopping;
static long long inject_word = -1;
static uint64_t inject_mask;

struct addr { uint64_t phys, offset, count, xor_mask; uint32_t cpu_mask_lo; uint32_t persistent; };
static struct addr *addrs;
static uint32_t naddrs, addrs_dropped;
static uint64_t total_errors, persistent_errors, transient_errors;
static uint64_t bit_counts[64], *cpu_errors;
static int printed;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_barrier_t barrier;
static const char *current_test = "";
static int rotation;

static void on_term(int s) { (void)s; stopping = 1; }

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static uint64_t phys_of(const volatile uint64_t *p) {
    uint64_t entry = 0, va = (uint64_t)(uintptr_t)p;
    if (pagemap_fd < 0) return 0;
    if (pread(pagemap_fd, &entry, 8, (off_t)(va / 4096 * 8)) != 8) return 0;
    if (!(entry >> 63) || !(entry & ((1ull << 55) - 1))) return 0;
    return (entry & ((1ull << 55) - 1)) * 4096 + va % 4096;
}

/* CLFLUSH i MFENCE pojawily sie z SSE2 (Pentium 4). Starsze procesory (wersja archeo) ich nie maja:
 * ponowny odczyt idzie wtedy przez pamiec podreczna, wiec blad trwaly moze wygladac na chwilowy. */
static int have_clflush;
static __attribute__((target("sse2"))) void flush_line(const volatile void *p) {
    __builtin_ia32_clflush((const void *)p);
    __builtin_ia32_mfence();
}
static void detect_clflush(void) {
#ifdef __x86_64__
    have_clflush = 1;
#else
    unsigned a = 1, b, c, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    have_clflush = (d >> 19) & (d >> 26) & 1;  /* CLFSH i SSE2 */
#endif
}

static void report(size_t idx, uint64_t want, uint64_t got, int thread) {
    volatile uint64_t *p = &mem[idx];
    uint64_t diff = got ^ want;
    /* Ponowny odczyt z pominieciem pamieci podrecznej: czy blad siedzi w komorce, czy powstal przy odczycie. */
    int still = 0;
    for (int i = 0; i < 3; i++) {
        if (have_clflush) flush_line(p);
        if (*p != want) still++;
    }
    int cpu = sched_getcpu();
    uint64_t phys = phys_of(p);
    pthread_mutex_lock(&lock);
    total_errors++;
    if (still == 3) persistent_errors++; else transient_errors++;
    for (int b = 0; b < 64; b++) if ((diff >> b) & 1) bit_counts[b]++;
    if (cpu >= 0 && cpu < nthreads * 4) cpu_errors[cpu]++;
    uint64_t key = phys ? phys : idx * 8;
    uint32_t h = (uint32_t)((key >> 3) * 2654435761u) % MAX_ADDRS, tries = 0;
    while (tries < MAX_ADDRS && addrs[h].count && addrs[h].offset != idx * 8) { h = (h + 1) % MAX_ADDRS; tries++; }
    if (tries < MAX_ADDRS) {
        if (!addrs[h].count) { naddrs++; addrs[h].offset = idx * 8; addrs[h].phys = phys; }
        addrs[h].count++;
        addrs[h].xor_mask |= diff;
        addrs[h].persistent += still == 3;
        if (cpu >= 0 && cpu < 32) addrs[h].cpu_mask_lo |= 1u << cpu;
    } else addrs_dropped++;
    if (printed < MAX_PRINT) {
        printed++;
        printf("BLAD %s: adres fizyczny 0x%012llx, oczekiwano 0x%016llx, odczytano 0x%016llx, rozne bity 0x%016llx, CPU %d, %s\n",
               current_test, (unsigned long long)phys, (unsigned long long)want, (unsigned long long)got,
               (unsigned long long)diff, cpu, still == 3 ? "trwaly" : "chwilowy");
        if (printed == MAX_PRINT) printf("(kolejne bledy tylko w podsumowaniu)\n");
    }
    pthread_mutex_unlock(&lock);
    (void)thread;
}

static inline uint64_t xs(uint64_t x) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; return x; }

/* Wartosc oczekiwana dla slowa: kazdy wzorzec liczy ja wylacznie z numeru slowa, wiec nie trzeba jej przechowywac. */
enum kind { K_SOLID, K_WALK, K_ADDR, K_RANDOM };
struct pattern { enum kind kind; uint64_t value; };

static __attribute__((noinline)) void fill(size_t from, size_t to, struct pattern p) {
    uint64_t *m = mem;
    switch (p.kind) {
    case K_SOLID: for (size_t i = from; i < to; i++) m[i] = p.value; break;
    case K_WALK: for (size_t i = from; i < to; i++) { unsigned s = i % 64; m[i] = p.value ^ (1ull << s); } break;
    case K_ADDR: for (size_t i = from; i < to; i++) m[i] = p.value ^ (uint64_t)(uintptr_t)&m[i]; break;
    case K_RANDOM: {
        uint64_t x = (from * 0x9E3779B97F4A7C15ull) ^ p.value; if (!x) x = 1;
        for (size_t i = from; i < to; i++) { x = xs(x); m[i] = x; }
    } break;
    }
    __asm__ volatile("" : : : "memory");
}

static __attribute__((noinline)) void verify(size_t from, size_t to, struct pattern p, int t) {
    const uint64_t *m = mem;
    uint64_t x = (from * 0x9E3779B97F4A7C15ull) ^ p.value; if (!x) x = 1;
    for (size_t i = from; i < to; i++) {
        uint64_t want;
        switch (p.kind) {
        case K_SOLID: want = p.value; break;
        case K_WALK: want = p.value ^ (1ull << (i % 64)); break;
        case K_ADDR: want = p.value ^ (uint64_t)(uintptr_t)&m[i]; break;
        default: x = xs(x); want = x; break;
        }
        uint64_t got = m[i];
        if (__builtin_expect(got != want, 0)) report(i, want, got, t);
    }
}

struct job { int id; };
static struct pattern shared_pattern;
static int phase;       /* 0 zapis, 1 odczyt, 2 koniec */

static void range_of(int t, size_t *from, size_t *to) {
    /* Przy kazdym wzorcu watek dostaje inny kawalek: ten sam adres sprawdza inny rdzen. */
    int part = (t + rotation) % nthreads;
    size_t start = words / (size_t)nthreads * (size_t)part;
    size_t end = part == nthreads - 1 ? words : start + words / (size_t)nthreads;
    /* Granica na wielokrotnosci bloku, zeby wzorzec losowy dalo sie odtworzyc. */
    *from = start / BLOCK * BLOCK;
    *to = part == nthreads - 1 ? words : end / BLOCK * BLOCK;
}

static void *thread_main(void *arg) {
    int t = ((struct job *)arg)->id;
    cpu_set_t set;
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    CPU_ZERO(&set);
    CPU_SET(t % ncpu, &set);
    sched_setaffinity(0, sizeof set, &set);
    for (;;) {
        pthread_barrier_wait(&barrier);
        if (phase == 2) return NULL;
        size_t from, to;
        range_of(t, &from, &to);
        for (size_t s = from; s < to && !stopping; s += BLOCK) {
            size_t e = s + BLOCK < to ? s + BLOCK : to;
            if (phase == 0) {
                fill(s, e, shared_pattern);
                if (inject_word >= 0 && (size_t)inject_word >= s && (size_t)inject_word < e) mem[inject_word] ^= inject_mask;
            } else {
                verify(s, e, shared_pattern, t);
            }
        }
        pthread_barrier_wait(&barrier);
    }
}

static void run_phase(int p) {
    phase = p;
    pthread_barrier_wait(&barrier);  /* start */
    pthread_barrier_wait(&barrier);  /* koniec */
}

static void run_pattern(const char *name, struct pattern pat) {
    if (stopping) return;
    current_test = name;
    shared_pattern = pat;
    double t0 = now();
    uint64_t before = total_errors;
    run_phase(0);
    if (stopping) return;
    rotation = (rotation + 1) % nthreads;
    run_phase(1);
    printf("  %-28s %6.1f s, bledow: %llu\n", name, now() - t0, (unsigned long long)(total_errors - before));
}

static uint64_t meminfo(const char *key) {
    FILE *f = fopen("/proc/meminfo", "r");
    char line[256]; uint64_t v = 0;
    if (!f) return 0;
    size_t n = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, n) && line[n] == ':') { v = strtoull(line + n + 1, NULL, 10) * 1024; break; }
    fclose(f);
    return v;
}

static int cmp_count(const void *a, const void *b) {
    uint64_t x = ((const struct addr *)a)->count, y = ((const struct addr *)b)->count;
    return x < y ? 1 : x > y ? -1 : 0;
}

int main(int argc, char **argv) {
    size_t want_mb = 0;
    int passes = 1, inject_bit = -1, want_threads = 0;
    const char *json_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mb") && i + 1 < argc) want_mb = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--passes") && i + 1 < argc) passes = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--json") && i + 1 < argc) json_path = argv[++i];
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) want_threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--inject-bit") && i + 1 < argc) inject_bit = atoi(argv[++i]);
        else { fprintf(stderr, "uzycie: aptester-ramtest [--mb N] [--passes N] [--threads N] [--json PLIK] [--inject-bit B]\n"); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    detect_clflush();
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);

    /* Brak swapu: przy braku pamieci jadro ma zabic ten test, a nie panel czy SSH. */
    int fd = open("/proc/self/oom_score_adj", O_WRONLY);
    if (fd >= 0) { if (write(fd, "1000", 4) < 0) { /* bez znaczenia */ } close(fd); }

    uint64_t total = meminfo("MemTotal"), avail = meminfo("MemAvailable");
    uint64_t reserve = total / 20 > 256ull << 20 ? total / 20 : 256ull << 20;
    uint64_t size = want_mb ? (uint64_t)want_mb << 20 : (avail > reserve ? avail - reserve : 0);
    if (size < 16ull << 20) { printf("BLAD: za malo wolnej pamieci do testu (dostepne %llu MiB)\n", (unsigned long long)(avail >> 20)); return 2; }

    for (;;) {
        mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (mem != MAP_FAILED) {
            madvise(mem, size, MADV_HUGEPAGE);
            if (mlock(mem, size) == 0) break;
            munmap(mem, size);
        }
        if (size <= 64ull << 20) { perror("mlock"); return 2; }
        size -= size > 1ull << 30 ? 256ull << 20 : 64ull << 20;
    }
    words = size / 8;

    pagemap_fd = open("/proc/self/pagemap", O_RDONLY);
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    nthreads = want_threads > 0 && want_threads < online ? want_threads : (int)online;
    if ((size_t)nthreads * BLOCK * 2 > words) nthreads = 1;
    cpu_errors = calloc((size_t)nthreads * 4 + 64, sizeof *cpu_errors);
    addrs = calloc(MAX_ADDRS, sizeof *addrs);
    if (!cpu_errors || !addrs) { perror("calloc"); return 2; }
    if (inject_bit >= 0) { inject_word = (long long)(words / 2 + 3); inject_mask = 1ull << (inject_bit & 63); }

    uint64_t probe = phys_of(&mem[0]);
    printf("Obszar testu: %.2f GiB z %.2f GiB pamieci widocznej dla systemu (%.0f%%), watki: %d, przebiegi: %d\n",
           (double)size / 1073741824.0, (double)total / 1073741824.0, 100.0 * (double)size / (double)total, nthreads, passes);
    printf("Adresy fizyczne: %s\n", probe ? "dostepne" : "NIEDOSTEPNE (wymagany root)");
    if (!have_clflush) printf("Procesor bez CLFLUSH (sprzed SSE2): ponowny odczyt bledu idzie przez pamiec podreczna.\n");

    pthread_barrier_init(&barrier, NULL, (unsigned)nthreads + 1);
    pthread_t *ids = calloc((size_t)nthreads, sizeof *ids);
    struct job *jobs = calloc((size_t)nthreads, sizeof *jobs);
    for (int t = 0; t < nthreads; t++) {
        jobs[t].id = t;
        if (pthread_create(&ids[t], NULL, thread_main, &jobs[t])) { perror("pthread_create"); return 2; }
    }

    double start = now();
    int done = 0;
    for (int pass = 0; pass < passes && !stopping; pass++) {
        printf("Przebieg %d z %d\n", pass + 1, passes);
        run_pattern("same zera", (struct pattern){K_SOLID, 0});
        run_pattern("same jedynki", (struct pattern){K_SOLID, ~0ull});
        run_pattern("szachownica 0x55", (struct pattern){K_SOLID, 0x5555555555555555ull});
        run_pattern("szachownica 0xAA", (struct pattern){K_SOLID, 0xAAAAAAAAAAAAAAAAull});
        run_pattern("wedrujaca jedynka", (struct pattern){K_WALK, 0});
        run_pattern("wedrujace zero", (struct pattern){K_WALK, ~0ull});
        run_pattern("wlasny adres", (struct pattern){K_ADDR, 0});
        run_pattern("wlasny adres, negacja", (struct pattern){K_ADDR, ~0ull});
        run_pattern("losowy 1", (struct pattern){K_RANDOM, 0x123456789ABCDEFull ^ (uint64_t)pass});
        run_pattern("losowy 2", (struct pattern){K_RANDOM, 0xFEDCBA987654321ull ^ (uint64_t)pass});
        if (!stopping) done++;
    }
    phase = 2;
    pthread_barrier_wait(&barrier);
    for (int t = 0; t < nthreads; t++) pthread_join(ids[t], NULL);

    /* Podsumowanie */
    struct addr *list = calloc(naddrs + 1, sizeof *list);
    uint32_t n = 0;
    for (uint32_t i = 0; i < MAX_ADDRS; i++) if (addrs[i].count) list[n++] = addrs[i];
    qsort(list, n, sizeof *list, cmp_count);
    uint64_t lo = ~0ull, hi = 0;
    for (uint32_t i = 0; i < n; i++) if (list[i].phys) {
        if (list[i].phys < lo) lo = list[i].phys;
        if (list[i].phys > hi) hi = list[i].phys;
    }
    printf("\nPodsumowanie: czas %.0f s, ukonczone przebiegi %d z %d%s\n", now() - start, done, passes, stopping ? " (przerwano)" : "");
    printf("Bledy: %llu (trwale: %llu, chwilowe: %llu), roznych adresow: %u%s\n", (unsigned long long)total_errors,
           (unsigned long long)persistent_errors, (unsigned long long)transient_errors, naddrs, addrs_dropped ? " lub wiecej" : "");

    if (json_path) {
        FILE *j = fopen(json_path, "w");
        if (j) {
            fprintf(j, "{\"tested_bytes\":%llu,\"total_bytes\":%llu,\"passes_done\":%d,\"passes\":%d,\"stopped\":%s,\"errors\":%llu,\"persistent\":%llu,\"transient\":%llu,\"addresses\":%u,\"phys_available\":%s,\"phys_lo\":%llu,\"phys_hi\":%llu,\"bits\":[",
                    (unsigned long long)size, (unsigned long long)total, done, passes, stopping ? "true" : "false",
                    (unsigned long long)total_errors, (unsigned long long)persistent_errors, (unsigned long long)transient_errors, naddrs,
                    probe ? "true" : "false", (unsigned long long)(n ? lo : 0), (unsigned long long)hi);
            for (int b = 0; b < 64; b++) fprintf(j, "%s%llu", b ? "," : "", (unsigned long long)bit_counts[b]);
            fprintf(j, "],\"cpu_errors\":{");
            int first = 1;
            for (int c = 0; c < nthreads * 4; c++) if (cpu_errors[c]) { fprintf(j, "%s\"%d\":%llu", first ? "" : ",", c, (unsigned long long)cpu_errors[c]); first = 0; }
            fprintf(j, "},\"top\":[");
            for (uint32_t i = 0; i < n && i < 32; i++)
                fprintf(j, "%s{\"phys\":%llu,\"count\":%llu,\"xor\":%llu,\"persistent\":%u,\"cpu_mask\":%u}", i ? "," : "",
                        (unsigned long long)list[i].phys, (unsigned long long)list[i].count, (unsigned long long)list[i].xor_mask,
                        list[i].persistent, list[i].cpu_mask_lo);
            fprintf(j, "]}\n");
            fclose(j);
        }
    }
    return total_errors ? 1 : 0;
}
