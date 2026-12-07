/*
 * aptester-audio: test dzwieku przez ALSA, bez serwera dzwieku.
 *
 *   aptester-audio list [--json]
 *       karty, kodeki, urzadzenia odtwarzania i nagrywania, obslugiwane formaty, stan gniazd, monitory HDMI
 *   aptester-audio mixer --card N [--source auto|line|mic|internal]
 *       ustawia mikser do testu: wyjscia wlaczone na 0 dB, nagrywanie wlaczone, bez podbicia mikrofonu
 *       i bez przelotu wejsc na wyjscia (ten zamknalby petle kablem w sprzezenie zwrotne)
 *   aptester-audio play --device hw:C,D [--signal tone|sweep|noise] [--level DB] [--seconds S]
 *       sygnal kolejno na kazdym kanale (ton ma inna wysokosc dla kazdego kanalu); bledy, przerwy, zegar karty
 *   aptester-audio record --device hw:C,D [--seconds S]
 *       poziom, szum, skladowa stala, przydzwiek 50/60 Hz, przesterowanie, cyfrowa cisza, zablokowane bity
 *   aptester-audio loop --out hw:C,D --in hw:C,D [--level DB] [--acoustic] [--json PLIK]
 *       jakosc w petli wyjscie -> kabel (lub glosnik -> mikrofon) -> wejscie: THD, THD+N, SNR, pasmo,
 *       przesluch i zamiana kanalow, trzaski i przerwy, opoznienie, roznica zegarow kart
 *       --inject distortion|dropout|noise|swap  symulacja usterki w sygnale (do testow programu)
 *   aptester-audio beep
 *       glosniczek systemowy (PC speaker)
 *
 * Komunikaty tylko ASCII, jak w pozostalych narzedziach APTester. Kod wyjscia: 0 = bez bledow,
 * 1 = wykryto blad, 2 = blad programu lub uzycia.
 */
#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define MAX_CH 8
#define WAIT_MS 2000
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static volatile sig_atomic_t g_stop;
static void on_signal(int s) { (void)s; g_stop = 1; }
static int g_failed, g_warned;

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static double db(double x) { return x > 1e-12 ? 20.0 * log10(x) : -240.0; }
static void fail(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    printf("BLAD: "); vprintf(fmt, ap); printf("\n");
    va_end(ap); g_failed = 1;
}
static void warn(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    printf("UWAGA: "); vprintf(fmt, ap); printf("\n");
    va_end(ap); g_warned = 1;
}
static void *xcalloc(size_t n, size_t s) {
    void *p = calloc(n ? n : 1, s);
    if (!p) { printf("BLAD: brak pamieci\n"); exit(2); }
    return p;
}

/* ------------------------------------------------------------------ JSON */

static void json_str(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}
static void json_num(FILE *f, double v) {
    if (isfinite(v)) fprintf(f, "%.4g", v); else fputs("null", f);
}

/* ------------------------------------------------------------------ nazwy kanalow */

static const char *channel_name(snd_pcm_chmap_t *map, unsigned ch, unsigned count) {
    static const char *std2[] = {"lewy", "prawy"};
    static const char *std6[] = {"przedni lewy", "przedni prawy", "tylny lewy", "tylny prawy", "srodkowy", "subwoofer"};
    static const char *std8[] = {"przedni lewy", "przedni prawy", "tylny lewy", "tylny prawy", "srodkowy", "subwoofer", "boczny lewy", "boczny prawy"};
    if (map && ch < map->channels) {
        switch (map->pos[ch]) {
        case SND_CHMAP_MONO: return "mono";
        case SND_CHMAP_FL: return "przedni lewy";
        case SND_CHMAP_FR: return "przedni prawy";
        case SND_CHMAP_RL: return "tylny lewy";
        case SND_CHMAP_RR: return "tylny prawy";
        case SND_CHMAP_FC: return "srodkowy";
        case SND_CHMAP_LFE: return "subwoofer";
        case SND_CHMAP_SL: return "boczny lewy";
        case SND_CHMAP_SR: return "boczny prawy";
        case SND_CHMAP_RC: return "tylny srodkowy";
        default: break;
        }
    }
    if (count == 1) return "mono";
    if (count == 2 && ch < 2) return std2[ch];
    if (count <= 6 && ch < 6) return std6[ch];
    if (ch < 8) return std8[ch];
    return "kanal";
}

/* ------------------------------------------------------------------ mozliwosci urzadzenia */

struct caps {
    int ok, busy;
    char error[160];
    unsigned ch_min, ch_max, rate_min, rate_max;
    char formats[256], rates[256];
};

static void hw_caps(const char *dev, snd_pcm_stream_t st, struct caps *c) {
    memset(c, 0, sizeof *c);
    snd_pcm_t *pcm;
    int err = snd_pcm_open(&pcm, dev, st, SND_PCM_NONBLOCK);
    if (err < 0) {
        c->busy = err == -EBUSY;
        snprintf(c->error, sizeof c->error, "%s", err == -EBUSY ? "zajete przez inny program" : snd_strerror(err));
        return;
    }
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    if ((err = snd_pcm_hw_params_any(pcm, hw)) < 0) {
        snprintf(c->error, sizeof c->error, "%s", snd_strerror(err));
        snd_pcm_close(pcm);
        return;
    }
    snd_pcm_hw_params_get_channels_min(hw, &c->ch_min);
    snd_pcm_hw_params_get_channels_max(hw, &c->ch_max);
    snd_pcm_hw_params_get_rate_min(hw, &c->rate_min, NULL);
    snd_pcm_hw_params_get_rate_max(hw, &c->rate_max, NULL);
    static const snd_pcm_format_t fmts[] = {SND_PCM_FORMAT_U8, SND_PCM_FORMAT_S16_LE, SND_PCM_FORMAT_S24_LE,
                                            SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_FLOAT_LE,
                                            SND_PCM_FORMAT_IEC958_SUBFRAME_LE};
    for (size_t i = 0; i < sizeof fmts / sizeof *fmts; i++)
        if (snd_pcm_hw_params_test_format(pcm, hw, fmts[i]) == 0) {
            size_t n = strlen(c->formats);
            snprintf(c->formats + n, sizeof c->formats - n, "%s%s", n ? " " : "", snd_pcm_format_name(fmts[i]));
        }
    static const unsigned rates[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000, 384000};
    for (size_t i = 0; i < sizeof rates / sizeof *rates; i++)
        if (snd_pcm_hw_params_test_rate(pcm, hw, rates[i], 0) == 0) {
            size_t n = strlen(c->rates);
            snprintf(c->rates + n, sizeof c->rates - n, "%s%u", n ? " " : "", rates[i]);
        }
    c->ok = 1;
    snd_pcm_close(pcm);
}

/* Czestotliwosc do testu: 48 kHz, gdy karta ja ma, inaczej 44,1 kHz albo najwyzsza dostepna (np. stare karty ISA). */
static unsigned pick_rate(const struct caps *c) {
    if (!c->ok) return 48000;
    if (strstr(c->rates, "48000")) return 48000;
    if (strstr(c->rates, "44100")) return 44100;
    return c->rate_max > 48000 ? 48000 : c->rate_max;
}

static void plug_name(const char *dev, char *out, size_t n) {
    /* plughw dopasowuje format i liczbe kanalow; samo urzadzenie zostaje to samo */
    if (!strncmp(dev, "hw:", 3)) snprintf(out, n, "plug%s", dev);
    else snprintf(out, n, "%s", dev);
}

/* ------------------------------------------------------------------ list */

static void read_text(const char *path, char *buf, size_t n) {
    buf[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    size_t got = fread(buf, 1, n - 1, f);
    buf[got] = 0;
    fclose(f);
}

static const char *field(const char *text, const char *key, char *out, size_t n) {
    out[0] = 0;
    const char *p = text;
    size_t kl = strlen(key);
    while (p && *p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, key, kl)) {
            p += kl;
            while (*p == ' ' || *p == '\t' || *p == ':') p++;
            size_t i = 0;
            while (p[i] && p[i] != '\n' && i < n - 1) { out[i] = p[i]; i++; }
            out[i] = 0;
            return out;
        }
        p = strchr(p, '\n');
        if (p) p++;
    }
    return out;
}

static int cmd_list(int as_json) {
    int card = -1, count = 0;
    FILE *j = as_json ? stdout : NULL;
    if (j) fprintf(j, "{\"cards\":[");
    while (snd_card_next(&card) == 0 && card >= 0) {
        char name[32];
        snprintf(name, sizeof name, "hw:%d", card);
        snd_ctl_t *ctl;
        if (snd_ctl_open(&ctl, name, 0) < 0) continue;
        snd_ctl_card_info_t *info;
        snd_ctl_card_info_alloca(&info);
        snd_ctl_card_info(ctl, info);
        if (j) {
            fprintf(j, "%s{\"index\":%d,\"id\":", count ? "," : "", card); json_str(j, snd_ctl_card_info_get_id(info));
            fprintf(j, ",\"name\":"); json_str(j, snd_ctl_card_info_get_name(info));
            fprintf(j, ",\"longname\":"); json_str(j, snd_ctl_card_info_get_longname(info));
            fprintf(j, ",\"driver\":"); json_str(j, snd_ctl_card_info_get_driver(info));
            fprintf(j, ",\"mixer\":"); json_str(j, snd_ctl_card_info_get_mixername(info));
        } else {
            printf("== Karta %d: %s\n", card, snd_ctl_card_info_get_longname(info));
            printf("   sterownik: %s, kodek/mikser: %s\n", snd_ctl_card_info_get_driver(info),
                   *snd_ctl_card_info_get_mixername(info) ? snd_ctl_card_info_get_mixername(info) : "-");
        }
        count++;

        /* gniazda: kontrolki "... Jack" mowia, czy cos jest podlaczone */
        snd_ctl_elem_list_t *list;
        snd_ctl_elem_list_alloca(&list);
        snd_ctl_elem_list(ctl, list);
        unsigned n = snd_ctl_elem_list_get_count(list);
        snd_ctl_elem_list_alloc_space(list, n);
        snd_ctl_elem_list(ctl, list);
        int jacks = 0;
        if (j) fprintf(j, ",\"jacks\":[");
        for (unsigned i = 0; i < n; i++) {
            const char *en = snd_ctl_elem_list_get_name(list, i);
            size_t l = strlen(en);
            if (l < 5 || strcmp(en + l - 5, " Jack")) continue;
            snd_ctl_elem_value_t *val;
            snd_ctl_elem_value_alloca(&val);
            snd_ctl_elem_id_t *id;
            snd_ctl_elem_id_alloca(&id);
            snd_ctl_elem_list_get_id(list, i, id);
            snd_ctl_elem_value_set_id(val, id);
            int plugged = -1;
            if (snd_ctl_elem_read(ctl, val) == 0) plugged = snd_ctl_elem_value_get_boolean(val, 0);
            if (j) { fprintf(j, "%s{\"name\":", jacks ? "," : ""); json_str(j, en); fprintf(j, ",\"plugged\":%s}", plugged < 0 ? "null" : plugged ? "true" : "false"); }
            else printf("   gniazdo: %-36s %s\n", en, plugged < 0 ? "?" : plugged ? "PODLACZONE" : "puste");
            jacks++;
        }
        if (j) fprintf(j, "]");
        snd_ctl_elem_list_free_space(list);

        /* HDMI / DisplayPort: dane ELD od monitora (czy ma glosniki, jakie formaty) */
        char path[128], text[4096], v1[128], v2[128], v3[128];
        if (j) fprintf(j, ",\"monitors\":[");
        int mons = 0;
        DIR *d = opendir((snprintf(path, sizeof path, "/proc/asound/card%d", card), path));
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (strncmp(e->d_name, "eld#", 4)) continue;
                char p2[400];
                snprintf(p2, sizeof p2, "%s/%s", path, e->d_name);
                read_text(p2, text, sizeof text);
                field(text, "monitor_present", v1, sizeof v1);
                field(text, "eld_valid", v2, sizeof v2);
                field(text, "monitor_name", v3, sizeof v3);
                int present = atoi(v1), valid = atoi(v2);
                if (j) {
                    fprintf(j, "%s{\"eld\":", mons ? "," : ""); json_str(j, e->d_name);
                    fprintf(j, ",\"present\":%s,\"valid\":%s,\"name\":", present ? "true" : "false", valid ? "true" : "false");
                    json_str(j, v3); fprintf(j, "}");
                } else if (present) {
                    printf("   HDMI/DP %s: monitor %s%s\n", e->d_name, *v3 ? v3 : "(bez nazwy)", valid ? ", przekazuje dane audio (ELD)" : ", bez danych ELD");
                } else {
                    printf("   HDMI/DP %s: nic nie podlaczono\n", e->d_name);
                }
                mons++;
            }
            closedir(d);
        }
        if (j) fprintf(j, "]");

        /* urzadzenia PCM */
        if (j) fprintf(j, ",\"pcms\":[");
        int dev = -1, pcms = 0;
        while (snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
            for (int s = 0; s < 2; s++) {
                snd_pcm_stream_t st = s ? SND_PCM_STREAM_CAPTURE : SND_PCM_STREAM_PLAYBACK;
                snd_pcm_info_t *pi;
                snd_pcm_info_alloca(&pi);
                snd_pcm_info_set_device(pi, (unsigned)dev);
                snd_pcm_info_set_subdevice(pi, 0);
                snd_pcm_info_set_stream(pi, st);
                if (snd_ctl_pcm_info(ctl, pi) < 0) continue;
                char hw[32];
                snprintf(hw, sizeof hw, "hw:%d,%d", card, dev);
                struct caps c;
                hw_caps(hw, st, &c);
                if (j) {
                    fprintf(j, "%s{\"device\":", pcms ? "," : ""); json_str(j, hw);
                    fprintf(j, ",\"stream\":\"%s\",\"name\":", s ? "capture" : "playback"); json_str(j, snd_pcm_info_get_name(pi));
                    fprintf(j, ",\"ok\":%s,\"busy\":%s,\"error\":", c.ok ? "true" : "false", c.busy ? "true" : "false"); json_str(j, c.error);
                    fprintf(j, ",\"channels_min\":%u,\"channels_max\":%u,\"rate_min\":%u,\"rate_max\":%u,\"formats\":", c.ch_min, c.ch_max, c.rate_min, c.rate_max);
                    json_str(j, c.formats); fprintf(j, ",\"rates\":"); json_str(j, c.rates); fprintf(j, "}");
                } else {
                    printf("   %s %-9s %-28s ", hw, s ? "nagrywanie" : "odtwarz.", snd_pcm_info_get_name(pi));
                    if (c.ok) printf("kanaly %u-%u, %u-%u Hz, formaty: %s\n", c.ch_min, c.ch_max, c.rate_min, c.rate_max, c.formats);
                    else printf("NIE DZIALA: %s\n", c.error);
                    if (c.ok && *c.rates) printf("   %*s czestotliwosci: %s\n", (int)strlen(hw), "", c.rates);
                }
                pcms++;
            }
        }
        if (j) fprintf(j, "]}");
        else if (!pcms) printf("   brak urzadzen PCM\n");
        snd_ctl_close(ctl);
    }
    if (j) fprintf(j, "]}\n");
    else if (!count) printf("Nie wykryto karty dzwiekowej (ALSA).\n");
    return 0;
}

/* ------------------------------------------------------------------ mikser */

static int name_has(const char *name, const char *const *words) {
    for (; *words; words++) if (strcasestr(name, *words)) return 1;
    return 0;
}

static int cmd_mixer(int card, const char *source) {
    char name[32];
    snprintf(name, sizeof name, "hw:%d", card);
    snd_mixer_t *mx;
    if (snd_mixer_open(&mx, 0) < 0 || snd_mixer_attach(mx, name) < 0 || snd_mixer_selem_register(mx, NULL, NULL) < 0 ||
        snd_mixer_load(mx) < 0) {
        printf("Mikser karty %d niedostepny.\n", card);
        return 1;
    }
    /* Wejscia z przelotem na wyjscie (analogowy mikser kodeka) zamknelyby petle kablem w sprzezenie. */
    static const char *const inputs[] = {"Mic", "Line", "CD", "Aux", "Video", "Phone", "Input", "Beep", "PC Speaker", "Loopback", NULL};
    static const char *const boosts[] = {"Boost", NULL};
    printf("Mikser karty %d:\n", card);
    for (snd_mixer_elem_t *e = snd_mixer_first_elem(mx); e; e = snd_mixer_elem_next(e)) {
        if (!snd_mixer_selem_is_active(e)) continue;
        const char *en = snd_mixer_selem_get_name(e);
        int is_input = name_has(en, inputs) && !strcasestr(en, "Out"), is_boost = name_has(en, boosts);
        char done[200] = "";
        if (snd_mixer_selem_has_playback_switch(e)) {
            snd_mixer_selem_set_playback_switch_all(e, !is_input);
            strcat(done, is_input ? " przelot wylaczony" : " wlaczone");
        }
        if (snd_mixer_selem_has_playback_volume(e)) {
            long lo, hi;
            snd_mixer_selem_get_playback_volume_range(e, &lo, &hi);
            if (is_input || is_boost) { snd_mixer_selem_set_playback_volume_all(e, lo); strcat(done, " glosnosc min."); }
            else if (snd_mixer_selem_set_playback_dB_all(e, 0, -1) == 0) strcat(done, " 0 dB");
            else { snd_mixer_selem_set_playback_volume_all(e, lo + (hi - lo) * 3 / 4); strcat(done, " 75%"); }
        }
        if (snd_mixer_selem_has_capture_switch(e) && !snd_mixer_selem_has_capture_switch_exclusive(e)) {
            snd_mixer_selem_set_capture_switch_all(e, 1);
            strcat(done, " nagrywanie wlaczone");
        }
        if (snd_mixer_selem_has_capture_volume(e)) {
            long lo, hi;
            snd_mixer_selem_get_capture_volume_range(e, &lo, &hi);
            if (is_boost) { snd_mixer_selem_set_capture_volume_all(e, lo); strcat(done, " podbicie min."); }
            else if (snd_mixer_selem_set_capture_dB_all(e, 0, -1) == 0) strcat(done, " nagrywanie 0 dB");
            else { snd_mixer_selem_set_capture_volume_all(e, lo + (hi - lo) * 3 / 4); strcat(done, " nagrywanie 75%"); }
        }
        if (snd_mixer_selem_is_enumerated(e) && strcasestr(en, "Loopback")) {
            /* analogowa petla kodeka: wlaczona sklada wejscie z wyjsciem */
            int items = snd_mixer_selem_get_enum_items(e);
            for (int i = 0; i < items; i++) {
                char item[64];
                snd_mixer_selem_get_enum_item_name(e, (unsigned)i, sizeof item, item);
                if (strcasestr(item, "Disable")) { snd_mixer_selem_set_enum_item(e, SND_MIXER_SCHN_MONO, (unsigned)i); strcat(done, " wylaczone"); break; }
            }
        }
        if (snd_mixer_selem_is_enumerated(e) && source && strcmp(source, "auto") && strcasestr(en, "Source")) {
            int items = snd_mixer_selem_get_enum_items(e);
            const char *want = !strcmp(source, "line") ? "Line" : !strcmp(source, "mic") ? "Mic" : "Internal";
            for (int i = 0; i < items; i++) {
                char item[64];
                snd_mixer_selem_get_enum_item_name(e, (unsigned)i, sizeof item, item);
                int match = strcasestr(item, want) != NULL;
                if (!strcmp(source, "mic") && strcasestr(item, "Internal")) match = 0;
                if (match) {
                    snd_mixer_selem_set_enum_item(e, SND_MIXER_SCHN_MONO, (unsigned)i);
                    snprintf(done + strlen(done), sizeof done - strlen(done), " zrodlo: %s", item);
                    break;
                }
            }
        }
        if (*done) printf("  %-28s%s\n", en, done);
    }
    snd_mixer_close(mx);
    return 0;
}

/* ------------------------------------------------------------------ strumienie */

struct stream {
    snd_pcm_t *pcm;
    unsigned rate, channels;
    snd_pcm_uframes_t period;
    snd_pcm_chmap_t *map;
    unsigned xruns;
    int error;            /* <0: blad ALSA, 1: urzadzenie przestalo odpowiadac */
    char dev[64];
};

static int stream_open(struct stream *s, const char *dev, snd_pcm_stream_t st, unsigned rate, unsigned channels) {
    memset(s, 0, sizeof *s);
    snprintf(s->dev, sizeof s->dev, "%s", dev);
    char plug[80];
    plug_name(dev, plug, sizeof plug);
    int err = snd_pcm_open(&s->pcm, plug, st, SND_PCM_NONBLOCK);
    if (err < 0) { printf("BLAD: %s: nie mozna otworzyc (%s)\n", dev, err == -EBUSY ? "zajete przez inny program" : snd_strerror(err)); g_failed = 1; return 0; }
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(s->pcm, hw);
    snd_pcm_hw_params_set_access(s->pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(s->pcm, hw, SND_PCM_FORMAT_S32_LE);
    s->channels = channels;
    if ((err = snd_pcm_hw_params_set_channels_near(s->pcm, hw, &s->channels)) < 0) goto bad;
    s->rate = rate;
    if ((err = snd_pcm_hw_params_set_rate_near(s->pcm, hw, &s->rate, NULL)) < 0) goto bad;
    s->period = s->rate / 50;
    snd_pcm_hw_params_set_period_size_near(s->pcm, hw, &s->period, NULL);
    snd_pcm_uframes_t buf = s->period * 6;
    snd_pcm_hw_params_set_buffer_size_near(s->pcm, hw, &buf);
    if ((err = snd_pcm_hw_params(s->pcm, hw)) < 0) goto bad;
    snd_pcm_hw_params_get_period_size(hw, &s->period, NULL);
    s->map = snd_pcm_get_chmap(s->pcm);
    return 1;
bad:
    printf("BLAD: %s: nie mozna ustawic parametrow (%s)\n", dev, snd_strerror(err));
    g_failed = 1;
    snd_pcm_close(s->pcm);
    s->pcm = NULL;
    return 0;
}

/* Koniec odtwarzania: czekamy, az zagra reszta bufora. Bez blokujacego drain, ktory na
 * uszkodzonej karcie moglby czekac w nieskonczonosc. */
static void stream_finish(struct stream *s) {
    snd_pcm_sframes_t d = 0;
    if (snd_pcm_delay(s->pcm, &d) == 0 && d > 0 && d < (snd_pcm_sframes_t)s->rate * 5)
        usleep((useconds_t)((double)d / s->rate * 1e6) + 30000);
    snd_pcm_drop(s->pcm);
}

static void stream_close(struct stream *s) {
    if (s->map) free(s->map);
    if (s->pcm) snd_pcm_close(s->pcm);
    s->pcm = NULL; s->map = NULL;
}

/* Przesyla dane w obie strony. Uszkodzona karta (np. zle przerwanie karty ISA) nie odbiera danych:
 * wtedy po WAIT_MS konczymy z bledem, zamiast czekac w nieskonczonosc. */
static long stream_io(struct stream *s, int32_t *buf, snd_pcm_uframes_t frames, int capture) {
    snd_pcm_uframes_t done = 0;
    while (done < frames && !g_stop) {
        int w = snd_pcm_wait(s->pcm, WAIT_MS);
        if (w == 0) {
            if (snd_pcm_state(s->pcm) == SND_PCM_STATE_PREPARED && !capture) { /* bufor jeszcze nie pelny */ }
            else { s->error = 1; return (long)done; }
        } else if (w < 0) {
            if (snd_pcm_recover(s->pcm, w, 1) < 0) { s->error = w; return (long)done; }
            s->xruns++;
            if (capture) snd_pcm_start(s->pcm);
            continue;
        }
        snd_pcm_uframes_t chunk = frames - done < s->period ? frames - done : s->period;
        snd_pcm_sframes_t r = capture ? snd_pcm_readi(s->pcm, buf + done * s->channels, chunk)
                                      : snd_pcm_writei(s->pcm, buf + done * s->channels, chunk);
        if (r == -EAGAIN) continue;
        if (r < 0) {
            if (r == -EPIPE || r == -ESTRPIPE) {
                s->xruns++;
                if (snd_pcm_recover(s->pcm, (int)r, 1) < 0) { s->error = (int)r; return (long)done; }
                if (capture) snd_pcm_start(s->pcm);
                continue;
            }
            s->error = (int)r;
            return (long)done;
        }
        done += (snd_pcm_uframes_t)r;
    }
    return (long)done;
}

static void report_stream_error(const struct stream *s, const char *what) {
    if (s->error == 1) fail("%s: urzadzenie przestalo przyjmowac dane (brak przerwan od karty: uszkodzenie, zle IRQ/DMA albo zawieszony kodek)", what);
    else if (s->error < 0) fail("%s: blad ALSA: %s", what, snd_strerror(s->error));
}

/* ------------------------------------------------------------------ sygnaly */

static void gen_tone(int32_t *buf, size_t frames, unsigned channels, int ch, double f, double rate, double amp, size_t t0) {
    for (size_t i = 0; i < frames; i++) {
        double v = amp * sin(2 * M_PI * f * (double)(t0 + i) / rate);
        /* lagodne wejscie i wyjscie: bez trzasku na poczatku i koncu tonu */
        double edge = rate * 0.005;
        if ((double)i < edge) v *= (double)i / edge;
        if ((double)(frames - i) < edge) v *= (double)(frames - i) / edge;
        for (unsigned c = 0; c < channels; c++)
            buf[i * channels + c] = (ch < 0 || (int)c == ch) ? (int32_t)(v * 2147483647.0) : 0;
    }
}

static uint32_t g_rng = 0x12345678u;
static double rnd_uniform(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5; return (double)g_rng / 4294967296.0 * 2.0 - 1.0; }

/* ------------------------------------------------------------------ play */

static int cmd_play(const char *dev, const char *signal_kind, double level, double seconds) {
    struct caps c;
    hw_caps(dev, SND_PCM_STREAM_PLAYBACK, &c);
    if (!c.ok) { fail("%s: %s", dev, c.error); return 1; }
    unsigned channels = c.ch_max > MAX_CH ? MAX_CH : c.ch_max ? c.ch_max : 2;
    struct stream s;
    if (!stream_open(&s, dev, SND_PCM_STREAM_PLAYBACK, pick_rate(&c), channels)) return 1;
    double amp = pow(10.0, level / 20.0);
    printf("Urzadzenie %s: %u kanalow, %u Hz, formaty karty: %s, sygnal %s, %.0f dBFS\n", dev, s.channels, s.rate, c.formats, signal_kind, level);
    size_t per = (size_t)(seconds * s.rate);
    int32_t *buf = xcalloc(per * s.channels, sizeof *buf);
    snd_pcm_prepare(s.pcm);
    double t_mid = 0, t_end = 0;
    snd_pcm_sframes_t f_mid = 0, f_end = 0;
    long total = 0;
    for (unsigned ch = 0; ch < s.channels && !g_stop && !s.error; ch++) {
        /* kazdy kanal inna wysokoscia: po samym dzwieku slychac, ktory gra */
        double f = 440.0 * pow(2.0, ch / 4.0);
        if (!strcmp(signal_kind, "sweep")) {
            for (size_t i = 0; i < per; i++) {
                double t = (double)i / s.rate, T = seconds, k = log(20000.0 / 20.0);
                double v = amp * sin(2 * M_PI * 20.0 * T / k * (exp(t / T * k) - 1.0));
                for (unsigned cc = 0; cc < s.channels; cc++) buf[i * s.channels + cc] = cc == ch ? (int32_t)(v * 2147483647.0) : 0;
            }
            printf("  kanal %u (%s): przemiatanie 20 Hz - 20 kHz, %.0f s\n", ch + 1, channel_name(s.map, ch, s.channels), seconds);
        } else if (!strcmp(signal_kind, "noise")) {
            double b0 = 0, b1 = 0, b2 = 0;
            for (size_t i = 0; i < per; i++) {
                double w = rnd_uniform();  /* szum rozowy: filtr Paula Kelleta (wersja ekonomiczna) */
                b0 = 0.99765 * b0 + w * 0.0990460; b1 = 0.96300 * b1 + w * 0.2965164; b2 = 0.57000 * b2 + w * 1.0526913;
                double v = amp * 0.25 * (b0 + b1 + b2 + w * 0.1848);
                if (v > 1) v = 1;
                if (v < -1) v = -1;
                for (unsigned cc = 0; cc < s.channels; cc++) buf[i * s.channels + cc] = cc == ch ? (int32_t)(v * 2147483647.0) : 0;
            }
            printf("  kanal %u (%s): szum rozowy, %.0f s\n", ch + 1, channel_name(s.map, ch, s.channels), seconds);
        } else {
            gen_tone(buf, per, s.channels, (int)ch, f, s.rate, amp, 0);
            printf("  kanal %u (%s): ton %.0f Hz, %.0f s\n", ch + 1, channel_name(s.map, ch, s.channels), f, seconds);
        }
        long n = stream_io(&s, buf, per, 0);
        total += n;
        /* zegar karty: ramki faktycznie odtworzone (wyslane minus opoznienie bufora) w czasie systemowym */
        snd_pcm_sframes_t delay = 0;
        if (snd_pcm_delay(s.pcm, &delay) < 0) delay = 0;
        if (ch == 0) { t_mid = now_s(); f_mid = total - delay; }
        else { t_end = now_s(); f_end = total - delay; }
    }
    if (!s.error && !g_stop) stream_finish(&s);
    report_stream_error(&s, dev);
    if (s.xruns) warn("%s: przerwy w strumieniu (xrun): %u", dev, s.xruns);
    if (t_end > t_mid + 1.0 && f_end > f_mid) {
        double measured = (double)(f_end - f_mid) / (t_end - t_mid), ppm = (measured / s.rate - 1.0) * 1e6;
        printf("Zegar karty: %u Hz nominalnie, zmierzono %.0f Hz (%+.0f ppm)\n", s.rate, measured, ppm);
        if (fabs(ppm) > 5000) warn("zegar karty odbiega o %.1f%%: dzwiek bedzie za wysoki lub za niski (w maszynie wirtualnej to normalne)", ppm / 1e4);
    }
    free(buf);
    stream_close(&s);
    return g_failed;
}

/* ------------------------------------------------------------------ FFT i analiza */

static void fft(double *re, double *im, size_t n) {
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double a = -2 * M_PI / (double)len, wr = cos(a), wi = sin(a);
        for (size_t i = 0; i < n; i += len) {
            double cr = 1, ci = 0;
            for (size_t k = 0; k < len / 2; k++) {
                size_t p = i + k, q = p + len / 2;
                double tr = re[q] * cr - im[q] * ci, ti = re[q] * ci + im[q] * cr;
                re[q] = re[p] - tr; im[q] = im[p] - ti;
                re[p] += tr; im[p] += ti;
                double nr = cr * wr - ci * wi; ci = cr * wi + ci * wr; cr = nr;
            }
        }
    }
}

/* Amplituda (szczytowa) skladowej o czestotliwosci f metoda najmniejszych kwadratow. */
static double tone_amp(const double *x, size_t n, double f, double rate, double *phase) {
    double sc = 0, cc = 0, w = 2 * M_PI * f / rate;
    double c1 = cos(w), s1 = sin(w), cr = 1, ci = 0;
    for (size_t i = 0; i < n; i++) {
        sc += x[i] * ci; cc += x[i] * cr;
        double nr = cr * c1 - ci * s1; ci = cr * s1 + ci * c1; cr = nr;
        if ((i & 1023) == 1023) { double m = sqrt(cr * cr + ci * ci); cr /= m; ci /= m; }
    }
    if (phase) *phase = atan2(cc, sc);
    return 2.0 * sqrt(sc * sc + cc * cc) / (double)n;
}

/* Rzeczywista czestotliwosc tonu: zegary dwoch kart roznia sie, wiec 1000 Hz z wyjscia to np. 1000,08 Hz na wejsciu. */
static double refine_freq(const double *x, size_t n, double f, double rate) {
    double best = f, step = 0.5, span = 4.0;
    for (int level = 0; level < 4; level++) {
        double centre = best, best_a = -1;
        for (double g = centre - span; g <= centre + span + 1e-9; g += step) {
            double a = tone_amp(x, n, g, rate, NULL);
            if (a > best_a) { best_a = a; best = g; }
        }
        span = step; step /= 8;
    }
    return best;
}

static double rms_of(const double *x, size_t n) {
    double s = 0, m = 0;
    for (size_t i = 0; i < n; i++) m += x[i];
    m /= (double)(n ? n : 1);
    for (size_t i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
    return sqrt(s / (double)(n ? n : 1));
}

struct spectrum_info { double peak_f, peak_db, floor_db, hum50, hum60; };

static void spectrum(const double *x, size_t n, double rate, struct spectrum_info *si) {
    const size_t N = 8192;
    memset(si, 0, sizeof *si);
    si->peak_db = si->floor_db = si->hum50 = si->hum60 = -240;
    if (n < N) return;
    double *re = xcalloc(N, sizeof *re), *im = xcalloc(N, sizeof *im), *pw = xcalloc(N / 2, sizeof *pw);
    size_t blocks = 0;
    double wsum = 0;
    for (size_t k = 0; k < N; k++) { double w = 0.5 - 0.5 * cos(2 * M_PI * (double)k / (double)(N - 1)); wsum += w; }
    for (size_t off = 0; off + N <= n; off += N / 2, blocks++) {
        for (size_t k = 0; k < N; k++) { double w = 0.5 - 0.5 * cos(2 * M_PI * (double)k / (double)(N - 1)); re[k] = x[off + k] * w; im[k] = 0; }
        fft(re, im, N);
        for (size_t k = 0; k < N / 2; k++) pw[k] += re[k] * re[k] + im[k] * im[k];
    }
    double binhz = rate / (double)N;
    /* poziom w dBFS (amplituda szczytowa sinusoidy w danym prazku) */
#define BIN_DB(k) db(2.0 * sqrt(pw[k] / (double)blocks) / wsum)
    double best = -1; size_t bk = 0;
    for (size_t k = (size_t)(20 / binhz) + 1; k < N / 2 - 1; k++) if (pw[k] > best) { best = pw[k]; bk = k; }
    si->peak_f = (double)bk * binhz;
    si->peak_db = BIN_DB(bk);
    /* tlo szumu: mediana prazkow 100 Hz - 15 kHz */
    size_t lo = (size_t)(100 / binhz), hi = (size_t)(15000 / binhz);
    if (hi >= N / 2) hi = N / 2 - 1;
    size_t cnt = hi > lo ? hi - lo : 1;
    double *tmp = xcalloc(cnt, sizeof *tmp);
    for (size_t k = lo; k < hi; k++) tmp[k - lo] = pw[k];
    for (size_t a = 1; a < cnt; a++) { double v = tmp[a]; size_t b = a; while (b && tmp[b - 1] > v) { tmp[b] = tmp[b - 1]; b--; } tmp[b] = v; }
    si->floor_db = db(2.0 * sqrt(tmp[cnt / 2] / (double)blocks) / wsum);
    free(tmp);
#undef BIN_DB
    free(re); free(im); free(pw);
    /* przydzwiek z sieci: 50/60 Hz i harmoniczne, dokladnie metoda najmniejszych kwadratow */
    double h50 = 0, h60 = 0;
    for (int h = 1; h <= 3; h++) { double a = tone_amp(x, n, 50.0 * h, rate, NULL); h50 += a * a; a = tone_amp(x, n, 60.0 * h, rate, NULL); h60 += a * a; }
    si->hum50 = db(sqrt(h50)); si->hum60 = db(sqrt(h60));
}

/* Zablokowane bity: bit, ktory nigdy sie nie zmienia, choc zmieniaja sie bity nizsze i wyzsze. */
static void stuck_bits(const int32_t *raw, size_t frames, unsigned channels, unsigned ch, int *lsb, char *out, size_t outn) {
    uint32_t any1 = 0, any0 = 0;
    for (size_t i = 0; i < frames; i++) { uint32_t v = (uint32_t)raw[i * channels + ch]; any1 |= v; any0 |= ~v; }
    uint32_t toggles = any1 & any0;
    out[0] = 0;
    *lsb = -1;
    if (!toggles) return;
    int low = __builtin_ctz(toggles), high = 31 - __builtin_clz(toggles);
    *lsb = low;
    for (int b = low + 1; b < high; b++) {
        if (!((toggles >> b) & 1)) {
            size_t l = strlen(out);
            snprintf(out + l, outn - l, "%sbit %d (stale %d)", l ? ", " : "", b - low, (any1 >> b) & 1);
        }
    }
}

/* ------------------------------------------------------------------ record */

static int cmd_record(const char *dev, double seconds, const char *json_path) {
    struct caps c;
    hw_caps(dev, SND_PCM_STREAM_CAPTURE, &c);
    if (!c.ok) { fail("%s: %s", dev, c.error); return 1; }
    unsigned channels = c.ch_max > MAX_CH ? MAX_CH : c.ch_max ? c.ch_max : 2;
    struct stream s;
    if (!stream_open(&s, dev, SND_PCM_STREAM_CAPTURE, pick_rate(&c), channels)) return 1;
    printf("Urzadzenie %s: %u kanalow, %u Hz, formaty karty: %s, nagrywanie %.0f s\n", dev, s.channels, s.rate, c.formats, seconds);
    size_t frames = (size_t)(seconds * s.rate);
    int32_t *raw = xcalloc(frames * s.channels, sizeof *raw);
    snd_pcm_prepare(s.pcm);
    snd_pcm_start(s.pcm);
    double t0 = now_s();
    long got = stream_io(&s, raw, frames, 1);
    double t1 = now_s();
    report_stream_error(&s, dev);
    if (s.xruns) warn("%s: przerwy w strumieniu (xrun): %u", dev, s.xruns);
    if (got < (long)s.rate) { if (!s.error) fail("%s: za malo danych (%ld ramek)", dev, got); free(raw); stream_close(&s); return 1; }
    /* pierwsze 0,2 s pomijamy: kodek po wlaczeniu czesto daje stan nieustalony */
    size_t skip = s.rate / 5, n = (size_t)got - skip;
    if (t1 - t0 > 2.0) {
        double measured = (double)got / (t1 - t0), ppm = (measured / s.rate - 1.0) * 1e6;
        printf("Zegar karty: %u Hz nominalnie, zmierzono ok. %.0f Hz (%+.0f ppm)\n", s.rate, measured, ppm);
        if (fabs(ppm) > 5000) warn("zegar karty odbiega o %.1f%% (w maszynie wirtualnej to normalne)", ppm / 1e4);
    }
    FILE *j = json_path ? fopen(json_path, "w") : NULL;
    if (j) { fprintf(j, "{\"device\":"); json_str(j, dev); fprintf(j, ",\"rate\":%u,\"channels\":[", s.rate); }
    double *x = xcalloc(n, sizeof *x);
    for (unsigned ch = 0; ch < s.channels; ch++) {
        long zeros = 0, clipped = 0;
        double peak = 0, mean = 0;
        for (size_t i = 0; i < n; i++) {
            int32_t v = raw[(skip + i) * s.channels + ch];
            x[i] = (double)v / 2147483648.0;
            if (v == 0) zeros++;
            if (v >= 2147000000 || v <= -2147000000) clipped++;
            if (fabs(x[i]) > peak) peak = fabs(x[i]);
            mean += x[i];
        }
        mean /= (double)n;
        double rms = rms_of(x, n);
        struct spectrum_info si;
        spectrum(x, n, s.rate, &si);
        int lsb;
        char stuck[200];
        stuck_bits(raw + skip * s.channels, n, s.channels, ch, &lsb, stuck, sizeof stuck);
        printf("  kanal %u (%s): szczyt %.1f dBFS, szum RMS %.1f dBFS, stala %.3f%%, przydzwiek 50 Hz %.0f dBFS / 60 Hz %.0f dBFS\n",
               ch + 1, channel_name(s.map, ch, s.channels), db(peak), db(rms), mean * 100, si.hum50, si.hum60);
        printf("             tlo widma %.0f dBFS, najsilniejszy ton %.0f Hz (%.0f dBFS), rozdzielczosc %d bit\n",
               si.floor_db, si.peak_f, si.peak_db, lsb >= 0 ? 32 - lsb : 0);
        int silent = zeros == (long)n;
        if (silent) warn("kanal %u: cyfrowa cisza (same zera). Wejscie wyciszone w mikserze, nie wybrane jako zrodlo albo kodek nie dziala.", ch + 1);
        else {
            if (*stuck) fail("kanal %u: zablokowane bity probek: %s. Wskazuje to uszkodzenie przetwornika lub jego polaczenia.", ch + 1, stuck);
            if (clipped > (long)n / 1000) warn("kanal %u: przesterowanie (%ld probek na granicy zakresu): za glosny sygnal albo usterka wejscia", ch + 1, clipped);
            if (fabs(mean) > 0.05) warn("kanal %u: duza skladowa stala (%.1f%% zakresu): mozliwa usterka toru wejsciowego", ch + 1, mean * 100);
            double hum = si.hum50 > si.hum60 ? si.hum50 : si.hum60;
            if (hum > -50) warn("kanal %u: silny przydzwiek sieci (%.0f dBFS): petla mas, ekran kabla albo zasilacz", ch + 1, hum);
        }
        if (j) {
            fprintf(j, "%s{\"channel\":%u,\"name\":", ch ? "," : "", ch + 1); json_str(j, channel_name(s.map, ch, s.channels));
            fprintf(j, ",\"peak_dbfs\":"); json_num(j, db(peak));
            fprintf(j, ",\"rms_dbfs\":"); json_num(j, db(rms));
            fprintf(j, ",\"dc_percent\":"); json_num(j, mean * 100);
            fprintf(j, ",\"hum50_dbfs\":"); json_num(j, si.hum50);
            fprintf(j, ",\"hum60_dbfs\":"); json_num(j, si.hum60);
            fprintf(j, ",\"floor_dbfs\":"); json_num(j, si.floor_db);
            fprintf(j, ",\"peak_hz\":"); json_num(j, si.peak_f);
            fprintf(j, ",\"bits\":%d,\"digital_silence\":%s,\"clipped\":%ld,\"stuck\":", lsb >= 0 ? 32 - lsb : 0, silent ? "true" : "false", clipped);
            json_str(j, stuck); fprintf(j, "}");
        }
    }
    if (j) { fprintf(j, "],\"xruns\":%u}\n", s.xruns); fclose(j); }
    free(x); free(raw);
    stream_close(&s);
    return g_failed;
}

/* ------------------------------------------------------------------ loop */

struct seg { const char *kind; double f; int ch; double sec; size_t start, len; };
#define MAX_SEG 40

struct capture_job { struct stream *s; int32_t *buf; size_t frames; long got; volatile int started; };
static void *capture_thread(void *arg) {
    struct capture_job *c = arg;
    snd_pcm_prepare(c->s->pcm);
    snd_pcm_start(c->s->pcm);
    c->started = 1;
    c->got = stream_io(c->s, c->buf, c->frames, 1);
    return NULL;
}

static int cmd_loop(const char *out_dev, const char *in_dev, double level, int acoustic, const char *json_path, const char *inject) {
    struct caps co, ci;
    hw_caps(out_dev, SND_PCM_STREAM_PLAYBACK, &co);
    hw_caps(in_dev, SND_PCM_STREAM_CAPTURE, &ci);
    if (!co.ok) { fail("%s: %s", out_dev, co.error); return 1; }
    if (!ci.ok) { fail("%s: %s", in_dev, ci.error); return 1; }
    unsigned rate = pick_rate(&co);
    if (!strstr(ci.rates, rate == 48000 ? "48000" : "44100")) rate = pick_rate(&ci);
    unsigned och = co.ch_max >= 2 ? 2 : 1, ich = ci.ch_max >= 2 ? 2 : 1;

    printf("Petla: wyjscie %s -> %s -> wejscie %s, %u Hz\n", out_dev, acoustic ? "glosnik i mikrofon (akustycznie)" : "kabel", in_dev, rate);
    double freqs[] = {20, 40, 63, 100, 200, 500, 1000, 2000, 5000, 10000, 15000, 20000};
    int nf = 0;
    while (nf < (int)(sizeof freqs / sizeof *freqs) && freqs[nf] < rate * 0.45) nf++;

    FILE *j = NULL;
    for (int attempt = 0; attempt < 4; attempt++) {
        /* plan sygnalu */
        struct seg seg[MAX_SEG];
        int ns = 0;
        seg[ns++] = (struct seg){"cisza", 0, -1, 0.6, 0, 0};
        seg[ns++] = (struct seg){"start", 1000, -1, 0.5, 0, 0};
        seg[ns++] = (struct seg){"przerwa", 0, -1, 0.3, 0, 0};
        for (unsigned c = 0; c < och; c++) seg[ns++] = (struct seg){"kanal", 1000, (int)c, 0.7, 0, 0};
        seg[ns++] = (struct seg){"thd", 1000, -1, 2.5, 0, 0};
        for (int k = 0; k < nf; k++) seg[ns++] = (struct seg){"pasmo", freqs[k], -1, freqs[k] < 100 ? 0.6 : 0.3, 0, 0};
        seg[ns++] = (struct seg){"koniec", 0, -1, 0.5, 0, 0};
        size_t total = 0;
        for (int k = 0; k < ns; k++) { seg[k].start = total; seg[k].len = (size_t)(seg[k].sec * rate); total += seg[k].len; }

        double amp = pow(10.0, level / 20.0);
        int32_t *play = xcalloc(total * och, sizeof *play);
        for (int k = 0; k < ns; k++) if (seg[k].f > 0) {
            int32_t *tmp = xcalloc(seg[k].len * och, sizeof *tmp);
            gen_tone(tmp, seg[k].len, och, seg[k].ch, seg[k].f, rate, amp, 0);
            memcpy(play + seg[k].start * och, tmp, seg[k].len * och * sizeof *tmp);
            free(tmp);
        }
        /* symulowane usterki: sprawdzaja, czy analiza je wykrywa */
        if (inject && !strcmp(inject, "distortion"))
            for (size_t i = 0; i < total * och; i++) { double v = play[i] / 2147483648.0, lim = amp * 0.3; if (v > lim) v = lim; if (v < -lim) v = -lim; play[i] = (int32_t)(v * 2147483647.0); }
        if (inject && !strcmp(inject, "dropout"))
            for (int k = 0; k < ns; k++) if (!strcmp(seg[k].kind, "thd"))
                for (size_t p = seg[k].start + rate / 2; p + rate / 100 < seg[k].start + seg[k].len; p += rate / 2)
                    memset(play + p * och, 0, (rate / 100) * och * sizeof *play);
        if (inject && !strcmp(inject, "noise"))
            for (size_t i = 0; i < total * och; i++) { double v = play[i] / 2147483648.0 + 0.03 * rnd_uniform(); play[i] = (int32_t)(v * 2147483647.0); }
        if (inject && !strcmp(inject, "swap") && och == 2)
            for (size_t i = 0; i < total; i++) { int32_t t = play[2 * i]; play[2 * i] = play[2 * i + 1]; play[2 * i + 1] = t; }

        struct stream so, si;
        if (!stream_open(&si, in_dev, SND_PCM_STREAM_CAPTURE, rate, ich)) { free(play); return 1; }
        if (!stream_open(&so, out_dev, SND_PCM_STREAM_PLAYBACK, rate, och)) { stream_close(&si); free(play); return 1; }
        if (si.rate != rate || so.rate != rate) printf("UWAGA: czestotliwosci: wyjscie %u Hz, wejscie %u Hz\n", so.rate, si.rate);
        size_t cap_frames = total + rate * 1;  /* zapas na opoznienie */
        struct capture_job cj = {&si, xcalloc(cap_frames * si.channels, sizeof(int32_t)), cap_frames, 0, 0};
        pthread_t th;
        pthread_create(&th, NULL, capture_thread, &cj);
        while (!cj.started) usleep(1000);
        usleep(50000);
        snd_pcm_prepare(so.pcm);
        long played = stream_io(&so, play, total, 0);
        if (!so.error && !g_stop) stream_finish(&so);
        pthread_join(th, NULL);
        if (attempt == 0) printf("Odtworzono %.1f s, nagrano %.1f s\n", (double)played / rate, (double)cj.got / si.rate);
        report_stream_error(&so, out_dev);
        report_stream_error(&si, in_dev);
        if (so.xruns || si.xruns) warn("przerwy w strumieniach (xrun): wyjscie %u, wejscie %u", so.xruns, si.xruns);
        if (g_failed || g_stop || cj.got < (long)total) {
            if (!g_failed && !g_stop) fail("nagranie krotsze niz sygnal (%ld z %zu ramek)", cj.got, total);
            free(cj.buf); free(play); stream_close(&so); stream_close(&si);
            return g_stop ? 3 : 1;
        }

        /* kanaly wejscia osobno, jako liczby -1..1 */
        size_t n = (size_t)cj.got;
        double *in[MAX_CH];
        for (unsigned c = 0; c < si.channels; c++) {
            in[c] = xcalloc(n, sizeof(double));
            for (size_t i = 0; i < n; i++) in[c][i] = cj.buf[i * si.channels + c] / 2147483648.0;
        }
        free(cj.buf);

        /* poczatek sygnalu: pierwsze okno 2 ms z poziomem wyraznie ponad tlem */
        size_t win = rate / 500;
        double base = 0;
        for (unsigned c = 0; c < si.channels; c++) { double r = rms_of(in[c], seg[0].len / 2); if (r > base) base = r; }
        double thr = base * 10 > 0.002 ? base * 10 : 0.002;
        long onset = -1;
        for (size_t p = 0; p + win < n && onset < 0; p += win / 2)
            for (unsigned c = 0; c < si.channels; c++) if (rms_of(in[c] + p, win) > thr && p > seg[0].len / 4) { onset = (long)p; break; }
        /* okno moze zaczynac sie tuz przed tonem: dokladny poczatek to pierwsza probka ponad progiem */
        if (onset >= 0) {
            size_t first = (size_t)onset + win;
            for (unsigned c = 0; c < si.channels; c++)
                for (size_t i = (size_t)onset; i < (size_t)onset + win && i < first; i++) if (fabs(in[c][i]) > thr) { first = i; break; }
            onset = (long)first;
        }
        long shift = onset < 0 ? 0 : onset - (long)seg[1].start;
        if (shift < 0 && shift > -(long)(rate / 100)) shift = 0;  /* lagodne wejscie tonu: start rozmyty o ulamek ms */
        if (onset < 0 || shift < 0 || shift > (long)rate) {
            double peak = 0;
            for (unsigned c = 0; c < si.channels; c++) for (size_t i = 0; i < n; i++) if (fabs(in[c][i]) > peak) peak = fabs(in[c][i]);
            fail("brak sygnalu z wyjscia na wejsciu (najwyzszy poziom %.0f dBFS, tlo %.0f dBFS).", db(peak), db(base));
            printf("Sprawdz: kabel z gniazda wyjscia do gniazda wejscia, wybrane zrodlo nagrywania (Line/Mic), wyciszenie w mikserze (alsamixer).\n");
            for (unsigned c = 0; c < si.channels; c++) free(in[c]);
            free(play); stream_close(&so); stream_close(&si);
            return 1;
        }
        double latency_ms = 1000.0 * (double)shift / rate;

        /* fragment segmentu bez brzegow (wejscie i wyjscie tonu, niedokladnosc wyrownania) */
#define SEG_PART(k, ptr, len) size_t len = seg[k].len > rate / 10 ? seg[k].len - rate / 10 : seg[k].len / 2; \
        size_t ptr##_off = seg[k].start + (size_t)shift + rate / 20
        int kt = -1;
        for (int k = 0; k < ns; k++) if (!strcmp(seg[k].kind, "thd")) kt = k;

        /* poziom: przester na wejsciu -> nizszy poziom wyjscia i powtorka */
        double inpeak = 0;
        {
            SEG_PART(kt, t, len);
            for (unsigned c = 0; c < si.channels; c++) for (size_t i = 0; i < len; i++) if (fabs(in[c][t_off + i]) > inpeak) inpeak = fabs(in[c][t_off + i]);
        }
        if (inpeak > 0.98 && attempt < 3 && level > -50) {
            printf("Przester na wejsciu przy %.0f dBFS: proba z poziomem nizszym o 10 dB\n", level);
            level -= 10;
            for (unsigned c = 0; c < si.channels; c++) free(in[c]);
            free(play); stream_close(&so); stream_close(&si);
            continue;
        }

        printf("Opoznienie (wyjscie -> wejscie, w przyblizeniu): %.0f ms\n", latency_ms);
        if (json_path) {
            j = fopen(json_path, "w");
            if (j) {
                fprintf(j, "{\"program\":\"aptester-audio\",\"output\":"); json_str(j, out_dev); fprintf(j, ",\"input\":"); json_str(j, in_dev);
                fprintf(j, ",\"path\":\"%s\",\"rate\":%u,\"level_dbfs\":", acoustic ? "acoustic" : "cable", rate); json_num(j, level);
                fprintf(j, ",\"inject\":"); json_str(j, inject ? inject : ""); fprintf(j, ",\"latency_ms\":"); json_num(j, latency_ms);
                fprintf(j, ",\"xruns\":{\"output\":%u,\"input\":%u}", so.xruns, si.xruns);
            }
        }

        /* tlo szumu przy dzialajacym wyjsciu (cisza) */
        double noise[MAX_CH];
        { SEG_PART(2, z, len); for (unsigned c = 0; c < si.channels; c++) noise[c] = rms_of(in[c] + z_off, len); }

        /* mapowanie kanalow i przesluch */
        int map[MAX_CH];
        double xtalk[MAX_CH];
        printf("\n== Kanaly\n");
        if (j) fprintf(j, ",\"channels\":[");
        int ks = 0;
        for (int k = 0; k < ns; k++) if (!strcmp(seg[k].kind, "kanal")) {
            SEG_PART(k, q, len);
            double a[MAX_CH], best = 0;
            int bi = 0;
            for (unsigned c = 0; c < si.channels; c++) { a[c] = tone_amp(in[c] + q_off, len, 1000, rate, NULL); if (a[c] > best) { best = a[c]; bi = (int)c; } }
            int oc = seg[k].ch;
            map[oc] = best > thr ? bi : -1;
            double other = 0;
            for (unsigned c = 0; c < si.channels; c++) if ((int)c != bi && a[c] > other) other = a[c];
            xtalk[oc] = si.channels > 1 && best > 0 ? db(other / best) : -240;
            if (map[oc] < 0) printf("  wyjscie %d (%s): nie slychac na wejsciu\n", oc + 1, channel_name(so.map, (unsigned)oc, so.channels));
            else printf("  wyjscie %d (%s) -> wejscie %d (%s), poziom %.1f dBFS%s\n", oc + 1, channel_name(so.map, (unsigned)oc, so.channels),
                        bi + 1, channel_name(si.map, (unsigned)bi, si.channels), db(best),
                        si.channels > 1 ? "" : " (wejscie mono)");
            if (xtalk[oc] < -150) xtalk[oc] = -150;  /* sygnal cyfrowy bez przesluchu: wartosc umowna */
            if (si.channels > 1 && map[oc] >= 0) {
                if (xtalk[oc] <= -120) printf("      przesluch na drugi kanal: ponizej -120 dB\n");
                else printf("      przesluch na drugi kanal: %.0f dB\n", xtalk[oc]);
            }
            if (j) { fprintf(j, "%s{\"output\":%d,\"input\":%d,\"level_dbfs\":", ks++ ? "," : "", oc + 1, map[oc] + 1); json_num(j, db(best)); fprintf(j, ",\"crosstalk_db\":"); json_num(j, xtalk[oc]); fprintf(j, "}"); }
        }
        if (j) fprintf(j, "]");
        if (och == 2 && si.channels == 2) {
            if (map[0] < 0 || map[1] < 0) {
                if (acoustic) printf("Jeden kanal nieslyszalny akustycznie: przy mikrofonie mono to normalne.\n");
                else fail("jeden z kanalow wyjscia nie dociera do wejscia: przerwany kanal, zly kabel (mono) albo uszkodzone gniazdo");
            } else if (map[0] == map[1]) {
                if (!acoustic) warn("oba kanaly wyjscia trafiaja na ten sam kanal wejscia: kabel mono albo wejscie mono");
            } else if (map[0] == 1 && map[1] == 0) {
                warn("kanaly zamienione: lewy wyjscia trafia na prawy wejscia (kabel albo okablowanie gniazda)");
            }
            if (!acoustic) for (int c = 0; c < 2; c++) if (map[c] >= 0 && map[0] != map[1] && xtalk[c] > -30)
                warn("wyjscie %d: przesluch %.0f dB (norma ponizej -40 dB): wspolna masa, uszkodzony kabel lub gniazdo", c + 1, xtalk[c]);
        }

        /* THD, THD+N, SNR, trzaski na kanalach wejscia, ktore dostaja sygnal */
        printf("\n== Znieksztalcenia i szum (ton 1 kHz, %.0f dBFS na wyjsciu)\n", level);
        if (j) fprintf(j, ",\"quality\":[");
        int kq = 0;
        double ref_amp[MAX_CH] = {0};
        for (unsigned c = 0; c < si.channels; c++) {
            SEG_PART(kt, t, len);
            const double *x = in[c] + t_off;
            double f = refine_freq(x, len, 1000, rate), ph;
            double a1 = tone_amp(x, len, f, rate, &ph);
            if (a1 < thr) continue;
            ref_amp[c] = a1;
            double harm = 0;
            for (int h = 2; h <= 9 && f * h < rate * 0.48; h++) { double ah = tone_amp(x, len, f * h, rate, NULL); harm += ah * ah; }
            double thd = sqrt(harm) / a1;
            /* reszta po odjeciu dopasowanej sinusoidy: znieksztalcenia + szum + trzaski */
            double *res = xcalloc(len, sizeof *res), mean = 0;
            for (size_t i = 0; i < len; i++) mean += x[i];
            mean /= (double)len;
            double w = 2 * M_PI * f / rate;
            for (size_t i = 0; i < len; i++) res[i] = x[i] - mean - a1 * sin(w * (double)i + ph);
            double thdn = rms_of(res, len) / (a1 / sqrt(2.0));
            double snr = noise[c] > 0 ? db((a1 / sqrt(2.0)) / noise[c]) : 150;
            if (snr > 150) snr = 150;  /* sygnal cyfrowy bez szumu: wartosc umowna */
            /* trzaski i przerwy: okna 1 ms z reszta wielokrotnie wieksza niz typowa */
            size_t w1 = rate / 1000, nw = len / w1;
            double *wr = xcalloc(nw, sizeof *wr), *srt = xcalloc(nw, sizeof *srt);
            for (size_t k = 0; k < nw; k++) { double s2 = 0; for (size_t i = 0; i < w1; i++) s2 += res[k * w1 + i] * res[k * w1 + i]; wr[k] = srt[k] = sqrt(s2 / (double)w1); }
            for (size_t a = 1; a < nw; a++) { double v = srt[a]; size_t b = a; while (b && srt[b - 1] > v) { srt[b] = srt[b - 1]; b--; } srt[b] = v; }
            double med = srt[nw / 2], lim = med * 8 > a1 * 0.03 ? med * 8 : a1 * 0.03;
            int clicks = 0;
            for (size_t k = 0; k < nw; k++) if (wr[k] > lim) { clicks++; while (k + 1 < nw && wr[k + 1] > lim) k++; }
            free(wr); free(srt); free(res);
            double ppm = (f / 1000.0 - 1.0) * 1e6;
            printf("  wejscie %u (%s): poziom %.1f dBFS, THD %.3f%% (%.0f dB), THD+N %.3f%% (%.0f dB), SNR %.0f dB, tlo %.0f dBFS\n",
                   c + 1, channel_name(si.map, c, si.channels), db(a1), thd * 100, db(thd), thdn * 100, db(thdn), snr, db(noise[c] * sqrt(2.0)));
            printf("      trzaski/przerwy: %d, czestotliwosc %.3f Hz (zegary kart roznia sie o %+.0f ppm)\n", clicks, f, ppm);
            if (j) {
                fprintf(j, "%s{\"input\":%u,\"level_dbfs\":", kq++ ? "," : "", c + 1); json_num(j, db(a1));
                fprintf(j, ",\"thd_percent\":"); json_num(j, thd * 100); fprintf(j, ",\"thdn_percent\":"); json_num(j, thdn * 100);
                fprintf(j, ",\"snr_db\":"); json_num(j, snr); fprintf(j, ",\"noise_dbfs\":"); json_num(j, db(noise[c] * sqrt(2.0)));
                fprintf(j, ",\"clicks\":%d,\"frequency_hz\":", clicks); json_num(j, f); fprintf(j, ",\"clock_ppm\":"); json_num(j, ppm); fprintf(j, "}");
            }
            if (acoustic) continue;
            if (thdn > 0.1) fail("wejscie %u: znieksztalcenia THD+N %.1f%%: uszkodzony wzmacniacz, przetwornik albo zly kabel/gniazdo", c + 1, thdn * 100);
            else if (thdn > 0.01) warn("wejscie %u: THD+N %.2f%% (dobra karta: ponizej 0,01%%). Przy wejsciu mikrofonowym to czesto normalne.", c + 1, thdn * 100);
            if (snr < 40) fail("wejscie %u: SNR %.0f dB: bardzo duzy szum (zakloconia, uszkodzony tor)", c + 1, snr);
            else if (snr < 60) warn("wejscie %u: SNR %.0f dB (dobra karta: ponad 80 dB)", c + 1, snr);
            if (clicks > 0) fail("wejscie %u: trzaski lub przerwy w dzwieku: %d. Mozliwy luzny styk, zaklocenia albo gubienie danych (przerwania, DMA).", c + 1, clicks);
        }
        if (j) fprintf(j, "]");

        /* pasmo przenoszenia wzgledem 1 kHz */
        printf("\n== Pasmo przenoszenia (wzgledem 1 kHz)\n");
        if (j) fprintf(j, ",\"response\":[");
        double dev_max = 0, f_lo = 0, f_hi = 0;
        int kr = 0, have_ref = 0;
        for (unsigned c = 0; c < si.channels; c++) have_ref |= ref_amp[c] > 0;
        for (int k = 0; k < ns && have_ref; k++) if (!strcmp(seg[k].kind, "pasmo")) {
            SEG_PART(k, b, len);
            printf("  %6.0f Hz:", seg[k].f);
            if (j) fprintf(j, "%s{\"hz\":", kr++ ? "," : ""), json_num(j, seg[k].f), fprintf(j, ",\"db\":[");
            int kc = 0;
            for (unsigned c = 0; c < si.channels; c++) {
                if (ref_amp[c] <= 0) continue;
                double f = refine_freq(in[c] + b_off, len, seg[k].f, rate);
                double rel = db(tone_amp(in[c] + b_off, len, f, rate, NULL) / ref_amp[c]);
                printf(" %+6.1f dB", rel);
                if (j) { fprintf(j, "%s", kc++ ? "," : ""); json_num(j, rel); }
                if (seg[k].f >= 100 && seg[k].f <= 10000 && fabs(rel) > dev_max) dev_max = fabs(rel);
                if (rel > -3 && (f_lo == 0 || seg[k].f < f_lo)) f_lo = seg[k].f;
                if (rel > -3 && seg[k].f > f_hi) f_hi = seg[k].f;
            }
            printf("\n");
            if (j) fprintf(j, "]}");
        }
        if (j) fprintf(j, "]");
        if (have_ref) {
            printf("Pasmo -3 dB: %.0f Hz - %.0f Hz, najwieksze odchylenie 100 Hz - 10 kHz: %.1f dB\n", f_lo, f_hi, dev_max);
            if (j) { fprintf(j, ",\"band_low_hz\":"); json_num(j, f_lo); fprintf(j, ",\"band_high_hz\":"); json_num(j, f_hi); fprintf(j, ",\"deviation_db\":"); json_num(j, dev_max); }
            if (!acoustic && dev_max > 6) fail("nierowne pasmo: odchylenie %.1f dB w zakresie 100 Hz - 10 kHz (uszkodzony kondensator sprzegajacy, wzmacniacz albo kabel)", dev_max);
            else if (!acoustic && dev_max > 3) warn("pasmo: odchylenie %.1f dB w zakresie 100 Hz - 10 kHz", dev_max);
        }
        if (acoustic) printf("Petla akustyczna (glosnik -> mikrofon): liczby zaleza od glosnikow, mikrofonu i pomieszczenia, wiec test ocenia tylko, czy dzwiek dociera.\n");
        if (j) { fprintf(j, ",\"failed\":%s,\"warnings\":%s}\n", g_failed ? "true" : "false", g_warned ? "true" : "false"); fclose(j); }
        for (unsigned c = 0; c < si.channels; c++) free(in[c]);
        free(play);
        stream_close(&so);
        stream_close(&si);
        return g_failed;
    }
    fail("nie udalo sie dobrac poziomu bez przesterowania wejscia: zmniejsz czulosc wejscia w mikserze");
    return 1;
}

/* ------------------------------------------------------------------ PC speaker */

static int cmd_beep(void) {
    DIR *d = opendir("/dev/input");
    if (!d) { fail("brak /dev/input"); return 1; }
    struct dirent *e;
    int fd = -1;
    char found[300] = "";
    while ((e = readdir(d)) && fd < 0) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int f = open(path, O_WRONLY);
        if (f < 0) continue;
        unsigned long bits = 0;
        if (ioctl(f, EVIOCGBIT(EV_SND, sizeof bits), &bits) > 0 && (bits & (1ul << SND_TONE))) {
            char name[128] = "";
            ioctl(f, EVIOCGNAME(sizeof name), name);
            snprintf(found, sizeof found, "%s (%s)", path, name);
            fd = f;
        } else close(f);
    }
    closedir(d);
    if (fd < 0) { fail("nie znaleziono glosniczka systemowego (modul pcspkr nie wykryl urzadzenia: komputer go nie ma albo jest wylaczony w BIOS)"); return 1; }
    printf("Glosniczek systemowy: %s\n", found);
    static const int tones[] = {440, 660, 880, 1320, 1760, 0};
    for (int i = 0; tones[i] && !g_stop; i++) {
        struct input_event ev = {0};
        ev.type = EV_SND; ev.code = SND_TONE; ev.value = tones[i];
        if (write(fd, &ev, sizeof ev) != (ssize_t)sizeof ev) { fail("zapis do urzadzenia nie powiodl sie"); break; }
        printf("  ton %d Hz\n", tones[i]);
        usleep(400000);
    }
    struct input_event ev = {0};
    ev.type = EV_SND; ev.code = SND_TONE; ev.value = 0;
    if (write(fd, &ev, sizeof ev) < 0) { /* bez znaczenia */ }
    close(fd);
    printf("Program nie slyszy glosniczka: sprawdz sluchem, czy zagralo 5 coraz wyzszych tonow.\n");
    return g_failed;
}

/* ------------------------------------------------------------------ main */

static void usage(void) {
    printf("uzycie:\n"
           "  aptester-audio list [--json]\n"
           "  aptester-audio mixer --card N [--source auto|line|mic|internal]\n"
           "  aptester-audio play --device hw:C,D [--signal tone|sweep|noise] [--level DB] [--seconds S]\n"
           "  aptester-audio record --device hw:C,D [--seconds S] [--json PLIK]\n"
           "  aptester-audio loop --out hw:C,D --in hw:C,D [--level DB] [--acoustic] [--json PLIK] [--inject RODZAJ]\n"
           "  aptester-audio beep\n");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) { usage(); return 2; }
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    const char *cmd = argv[1], *dev = NULL, *in = NULL, *out = NULL, *sig = "tone", *json = NULL, *inject = NULL, *source = "auto";
    double level = -12, seconds = 2;
    int card = -1, as_json = 0, acoustic = 0, level_set = 0;
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--json") && !strcmp(cmd, "list")) as_json = 1;
        else if (!strcmp(a, "--acoustic")) acoustic = 1;
        else if (!v) { usage(); return 2; }
        else if (!strcmp(a, "--device")) dev = v, i++;
        else if (!strcmp(a, "--in")) in = v, i++;
        else if (!strcmp(a, "--out")) out = v, i++;
        else if (!strcmp(a, "--signal")) sig = v, i++;
        else if (!strcmp(a, "--level")) level = atof(v), level_set = 1, i++;
        else if (!strcmp(a, "--seconds")) seconds = atof(v), i++;
        else if (!strcmp(a, "--card")) card = atoi(v), i++;
        else if (!strcmp(a, "--json")) json = v, i++;
        else if (!strcmp(a, "--inject")) inject = v, i++;
        else if (!strcmp(a, "--source")) source = v, i++;
        else { usage(); return 2; }
    }
    if (seconds < 0.5) seconds = 0.5;
    if (seconds > 600) seconds = 600;
    if (level > 0) level = 0;
    if (!strcmp(cmd, "list")) return cmd_list(as_json);
    if (!strcmp(cmd, "mixer") && card >= 0) return cmd_mixer(card, source);
    if (!strcmp(cmd, "play") && dev) return cmd_play(dev, sig, level, seconds);
    if (!strcmp(cmd, "record") && dev) return cmd_record(dev, seconds, json);
    if (!strcmp(cmd, "loop") && in && out) return cmd_loop(out, in, level_set ? level : (acoustic ? -6 : -10), acoustic, json, inject);
    if (!strcmp(cmd, "beep")) return cmd_beep();
    usage();
    return 2;
}
