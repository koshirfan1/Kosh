#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "audio_lib.h"

#define MAX_AUDIO          256
#define MAX_BUF_SAMPLES    (48L * 1000 * 1000)       /* per buffer: ~9 min of 44.1 kHz stereo */
#define MAX_TOTAL_SAMPLES  (160L * 1000 * 1000)      /* all buffers together: 640 MB of floats */
#define MAX_WAV_BYTES      (256L * 1024 * 1024)
#define PI_D               3.14159265358979323846

typedef struct { int used; float *d; long frames; int channels, rate; } Audio;
static Audio g_audio[MAX_AUDIO];
static long g_total_samples;

/* ===========================================================================
 * Handles and argument checking
 * ========================================================================= */
static int bad(Interpreter *interp, const char *msg) {
    fprintf(stderr, "Runtime error: %s\n", msg);
    if (interp) interp->had_runtime_error = 1;
    return 0;
}

static int chk_argc(Interpreter *in, const char *fn, int argc, int lo, int hi) {
    if (argc < lo || argc > hi) {
        char m[160];
        if (lo == hi) snprintf(m, sizeof m, "%s() expects %d argument(s), got %d", fn, lo, argc);
        else snprintf(m, sizeof m, "%s() expects %d to %d arguments, got %d", fn, lo, hi, argc);
        return bad(in, m);
    }
    return 1;
}

static int num(Interpreter *in, const char *fn, Value *args, int i, double *out) {
    if (args[i].type != VAL_NUMBER || !isfinite(args[i].as.number)) {
        char m[160]; snprintf(m, sizeof m, "%s(): argument %d must be a finite number", fn, i + 1);
        return bad(in, m);
    }
    *out = args[i].as.number;
    return 1;
}

static Value make_handle(int id) {
    Value m = value_map_empty();
    map_set(&m, "__audio_id", value_number(id));
    map_set(&m, "rate", value_number(g_audio[id].rate));
    map_set(&m, "channels", value_number(g_audio[id].channels));
    map_set(&m, "frames", value_number((double)g_audio[id].frames));
    return m;
}

static int get_audio_n(Interpreter *in, const char *fn, int idx, Value v, Audio **out) {
    if (v.type == VAL_MAP) {
        Value *idv = map_get(&v, "__audio_id");
        if (idv && idv->type == VAL_NUMBER && idv->as.number >= 0 && idv->as.number < MAX_AUDIO) {
            int id = (int)idv->as.number;
            if (g_audio[id].used) { *out = &g_audio[id]; return 1; }
        }
    }
    char m[160]; snprintf(m, sizeof m, "%s(): argument %d must be an audio buffer (from audio_new / audio_load)", fn, idx + 1);
    return bad(in, m);
}

/* allocates a zeroed buffer; returns its slot or -1 */
static int alloc_audio(long frames, int channels, int rate) {
    if (frames < 1 || channels < 1 || channels > 2 || rate < 8000 || rate > 192000) return -1;
    long samples = frames * channels;
    if (samples > MAX_BUF_SAMPLES || g_total_samples + samples > MAX_TOTAL_SAMPLES) return -1;
    int id = -1;
    for (int i = 0; i < MAX_AUDIO; i++) if (!g_audio[i].used) { id = i; break; }
    if (id < 0) return -1;
    float *d = calloc((size_t)samples, sizeof(float));
    if (!d) return -1;
    g_audio[id].used = 1; g_audio[id].d = d; g_audio[id].frames = frames;
    g_audio[id].channels = channels; g_audio[id].rate = rate;
    g_total_samples += samples;
    return id;
}

static void free_audio(Audio *a) {
    g_total_samples -= a->frames * a->channels;
    free(a->d);
    memset(a, 0, sizeof *a);
}

/* seconds -> frame index, safely bounded */
static long to_frame(double s, int rate) {
    double f = s * rate;
    if (f > 1e12) f = 1e12;
    if (f < -1e12) f = -1e12;
    return (long)floor(f + 0.5);
}

static const char *opt_str(Value opts, const char *key) {
    if (opts.type != VAL_MAP) return NULL;
    Value *v = map_get(&opts, key);
    return (v && v->type == VAL_STRING) ? v->as.string : NULL;
}

static int opt_num(Interpreter *in, const char *fn, Value opts, const char *key, double dflt, double *out) {
    *out = dflt;
    if (opts.type != VAL_MAP) return 1;
    Value *v = map_get(&opts, key);
    if (!v || v->type == VAL_NIL) return 1;
    if (v->type != VAL_NUMBER || !isfinite(v->as.number)) {
        char m[160]; snprintf(m, sizeof m, "%s(): option '%s' must be a number", fn, key);
        return bad(in, m);
    }
    *out = v->as.number;
    return 1;
}

#define FN(name) static void name(Value *result, Interpreter *interp, int argc, Value *args)

/* ===========================================================================
 * Create / free / inspect
 * ========================================================================= */
FN(fn_audio_new) {
    *result = value_nil();
    double secs, rate = 44100, ch = 1;
    if (!chk_argc(interp, "audio_new", argc, 1, 3) || !num(interp, "audio_new", args, 0, &secs)) return;
    if (argc >= 2 && !num(interp, "audio_new", args, 1, &rate)) return;
    if (argc == 3 && !num(interp, "audio_new", args, 2, &ch)) return;
    if (rate < 8000 || rate > 192000 || rate != floor(rate)) { bad(interp, "audio_new(): rate must be a whole number from 8000 to 192000"); return; }
    if (ch != 1 && ch != 2) { bad(interp, "audio_new(): channels must be 1 or 2"); return; }
    if (secs <= 0 || secs > 3600) { bad(interp, "audio_new(): seconds must be between 0 and 3600"); return; }
    long frames = to_frame(secs, (int)rate);
    if (frames < 1) frames = 1;
    int id = alloc_audio(frames, (int)ch, (int)rate);
    if (id < 0) { bad(interp, "audio_new(): not enough audio memory (limits: 48M samples per buffer, 160M in total, 256 buffers)"); return; }
    *result = make_handle(id);
}

FN(fn_audio_free) {
    *result = value_nil();
    Audio *a;
    if (!chk_argc(interp, "audio_free", argc, 1, 1) || !get_audio_n(interp, "audio_free", 0, args[0], &a)) return;
    free_audio(a);
}

/* window [start, start+dur) in frames, clipped to the buffer; defaults to everything */
static int window(Interpreter *in, const char *fn, Audio *a, Value *args, int argc, int si, long *f0, long *f1) {
    *f0 = 0; *f1 = a->frames;
    if (argc > si) {
        double s, d = 1e9;
        if (!num(in, fn, args, si, &s)) return 0;
        if (argc > si + 1 && !num(in, fn, args, si + 1, &d)) return 0;
        long a0 = to_frame(s, a->rate), a1 = a0 + to_frame(d, a->rate);
        if (a0 < 0) a0 = 0;
        if (a1 > a->frames) a1 = a->frames;
        *f0 = a0; *f1 = a1 > a0 ? a1 : a0;
    }
    return 1;
}

static double peak_of(const Audio *a, long f0, long f1) {
    float pk = 0;
    for (long i = f0 * a->channels; i < f1 * a->channels; i++) { float v = fabsf(a->d[i]); if (v > pk) pk = v; }
    return pk;
}

FN(fn_audio_info) {
    *result = value_nil();
    Audio *a;
    if (!chk_argc(interp, "audio_info", argc, 1, 1) || !get_audio_n(interp, "audio_info", 0, args[0], &a)) return;
    Value m = value_map_empty();
    map_set(&m, "rate", value_number(a->rate));
    map_set(&m, "channels", value_number(a->channels));
    map_set(&m, "frames", value_number((double)a->frames));
    map_set(&m, "seconds", value_number((double)a->frames / a->rate));
    map_set(&m, "peak", value_number(peak_of(a, 0, a->frames)));
    *result = m;
}

FN(fn_audio_peak) {
    *result = value_nil();
    Audio *a; long f0, f1;
    if (!chk_argc(interp, "audio_peak", argc, 1, 3) || !get_audio_n(interp, "audio_peak", 0, args[0], &a) ||
        !window(interp, "audio_peak", a, args, argc, 1, &f0, &f1)) return;
    *result = value_number(peak_of(a, f0, f1));
}

FN(fn_audio_rms) {
    *result = value_nil();
    Audio *a; long f0, f1;
    if (!chk_argc(interp, "audio_rms", argc, 1, 3) || !get_audio_n(interp, "audio_rms", 0, args[0], &a) ||
        !window(interp, "audio_rms", a, args, argc, 1, &f0, &f1)) return;
    double sum = 0;
    for (long i = f0 * a->channels; i < f1 * a->channels; i++) sum += (double)a->d[i] * a->d[i];
    long n = (f1 - f0) * a->channels;
    *result = value_number(n > 0 ? sqrt(sum / (double)n) : 0.0);
}

FN(fn_audio_samples) {
    *result = value_nil();
    Audio *a; double s, c, ch = 0;
    if (!chk_argc(interp, "audio_samples", argc, 3, 4) || !get_audio_n(interp, "audio_samples", 0, args[0], &a) ||
        !num(interp, "audio_samples", args, 1, &s) || !num(interp, "audio_samples", args, 2, &c)) return;
    if (argc == 4 && !num(interp, "audio_samples", args, 3, &ch)) return;
    if (c < 0 || c > 1000000) { bad(interp, "audio_samples(): count must be between 0 and 1000000"); return; }
    if (ch < 0 || ch >= a->channels || ch != floor(ch)) { bad(interp, "audio_samples(): channel out of range"); return; }
    if (s < 0 || s > (double)a->frames) s = s < 0 ? 0 : (double)a->frames;
    long start = (long)s, n = (long)c;
    if (start + n > a->frames) n = a->frames - start;
    Value *items = malloc(sizeof(Value) * (size_t)(n > 0 ? n : 1));
    if (!items) return;
    for (long i = 0; i < n; i++) items[i] = value_number(a->d[(start + i) * a->channels + (int)ch]);
    *result = value_array(items, (int)n);
}

FN(fn_audio_copy) {
    *result = value_nil();
    Audio *a; long f0, f1;
    if (!chk_argc(interp, "audio_copy", argc, 1, 3) || !get_audio_n(interp, "audio_copy", 0, args[0], &a) ||
        !window(interp, "audio_copy", a, args, argc, 1, &f0, &f1)) return;
    if (f1 <= f0) { bad(interp, "audio_copy(): the selected window is empty"); return; }
    int id = alloc_audio(f1 - f0, a->channels, a->rate);
    if (id < 0) { bad(interp, "audio_copy(): not enough audio memory"); return; }
    memcpy(g_audio[id].d, a->d + f0 * a->channels, (size_t)(f1 - f0) * a->channels * sizeof(float));
    *result = make_handle(id);
}

/* ===========================================================================
 * Synthesis
 * ========================================================================= */
/* Balance law: centre = unity on both channels (same level as the mono source), panning only
   attenuates the far side, so a pan never makes a sound louder than its centred version. */
static inline void pan_gains(int channels, double pan, float *gl, float *gr) {
    if (channels == 1) { *gl = *gr = 1.0f; return; }
    if (pan < -1) pan = -1;
    if (pan > 1) pan = 1;
    *gl = pan > 0 ? (float)(1.0 - pan) : 1.0f;
    *gr = pan < 0 ? (float)(1.0 + pan) : 1.0f;
}

static inline void add_frame(Audio *a, long i, float v, float gl, float gr) {
    if (a->channels == 1) a->d[i] += v;
    else { a->d[2 * i] += v * gl; a->d[2 * i + 1] += v * gr; }
}

static float env_at(long k, long n, long att, long rel) {
    float e = 1.0f;
    if (att > 0 && k < att) e = (float)k / (float)att;
    if (rel > 0 && k >= n - rel) { float r = (float)(n - k) / (float)rel; if (r < e) e = r; }
    return e;
}

FN(fn_audio_tone) {
    *result = value_nil();
    Audio *a; double start, dur, f0, vol;
    if (!chk_argc(interp, "audio_tone", argc, 5, 6) || !get_audio_n(interp, "audio_tone", 0, args[0], &a) ||
        !num(interp, "audio_tone", args, 1, &start) || !num(interp, "audio_tone", args, 2, &dur) ||
        !num(interp, "audio_tone", args, 3, &f0) || !num(interp, "audio_tone", args, 4, &vol)) return;
    Value opts = argc == 6 ? args[5] : value_nil();
    if (argc == 6 && opts.type != VAL_MAP && opts.type != VAL_NIL) { bad(interp, "audio_tone(): options must be a map"); return; }
    double att, rel, f1, pan;
    if (!opt_num(interp, "audio_tone", opts, "attack", 0.005, &att) || !opt_num(interp, "audio_tone", opts, "release", 0.03, &rel) ||
        !opt_num(interp, "audio_tone", opts, "freq_end", f0, &f1) || !opt_num(interp, "audio_tone", opts, "pan", 0.0, &pan)) return;
    const char *w = opt_str(opts, "wave");
    int wave = 0;
    if (w) {
        if (!strcmp(w, "sine")) wave = 0; else if (!strcmp(w, "square")) wave = 1;
        else if (!strcmp(w, "saw")) wave = 2; else if (!strcmp(w, "triangle")) wave = 3;
        else { bad(interp, "audio_tone(): wave must be \"sine\", \"square\", \"saw\" or \"triangle\""); return; }
    }
    double nyq = a->rate / 2.0;
    if (f0 < 1 || f0 > nyq || f1 < 1 || f1 > nyq) { bad(interp, "audio_tone(): frequency must be between 1 Hz and half the sample rate"); return; }
    if (dur <= 0) return;
    if (dur > 3600) dur = 3600;
    long s0 = to_frame(start, a->rate), n = to_frame(dur, a->rate);
    if (n < 1) return;
    long att_n = to_frame(att < 0 ? 0 : att, a->rate), rel_n = to_frame(rel < 0 ? 0 : rel, a->rate);
    if (att_n + rel_n > n) { att_n = n / 2; rel_n = n - att_n; }
    float gl, gr; pan_gains(a->channels, pan, &gl, &gr);
    double phase = 0, ratio = f1 / f0;
    for (long k = 0; k < n; k++) {
        long i = s0 + k;
        double fr = (f1 == f0) ? f0 : f0 * pow(ratio, (double)k / (double)n);
        double ph = phase;
        phase += 2.0 * PI_D * fr / a->rate;
        if (phase > 2.0 * PI_D) phase -= 2.0 * PI_D;
        if (i < 0 || i >= a->frames) continue;
        double x;
        switch (wave) {
        case 1: x = sin(ph) >= 0 ? 1.0 : -1.0; break;
        case 2: x = ph / PI_D - 1.0; break;
        case 3: x = ph < PI_D ? (2.0 * ph / PI_D - 1.0) : (3.0 - 2.0 * ph / PI_D); break;
        default: x = sin(ph); break;
        }
        add_frame(a, i, (float)(x * vol) * env_at(k, n, att_n, rel_n), gl, gr);
    }
}

typedef struct { uint32_t s; } Rng;
static inline float rng_next(Rng *r) {                 /* uniform in [-1, 1) */
    r->s ^= r->s << 13; r->s ^= r->s >> 17; r->s ^= r->s << 5;
    return (float)(r->s & 0xFFFFFF) / 8388608.0f - 1.0f;
}

FN(fn_audio_noise) {
    *result = value_nil();
    Audio *a; double start, dur, vol;
    if (!chk_argc(interp, "audio_noise", argc, 4, 5) || !get_audio_n(interp, "audio_noise", 0, args[0], &a) ||
        !num(interp, "audio_noise", args, 1, &start) || !num(interp, "audio_noise", args, 2, &dur) ||
        !num(interp, "audio_noise", args, 3, &vol)) return;
    Value opts = argc == 5 ? args[4] : value_nil();
    if (argc == 5 && opts.type != VAL_MAP && opts.type != VAL_NIL) { bad(interp, "audio_noise(): options must be a map"); return; }
    double att, rel, lp0, lp1, hp, pan, seed;
    if (!opt_num(interp, "audio_noise", opts, "attack", 0.003, &att) || !opt_num(interp, "audio_noise", opts, "release", 0.02, &rel) ||
        !opt_num(interp, "audio_noise", opts, "lowpass", 0.0, &lp0) || !opt_num(interp, "audio_noise", opts, "highpass", 0.0, &hp) ||
        !opt_num(interp, "audio_noise", opts, "pan", 0.0, &pan) || !opt_num(interp, "audio_noise", opts, "seed", 1.0, &seed)) return;
    if (!opt_num(interp, "audio_noise", opts, "lowpass_end", lp0, &lp1)) return;
    const char *c = opt_str(opts, "color");
    int color = 0;
    if (c) {
        if (!strcmp(c, "white")) color = 0; else if (!strcmp(c, "pink")) color = 1; else if (!strcmp(c, "brown")) color = 2;
        else { bad(interp, "audio_noise(): color must be \"white\", \"pink\" or \"brown\""); return; }
    }
    if (dur <= 0) return;
    if (dur > 3600) dur = 3600;
    long s0 = to_frame(start, a->rate), n = to_frame(dur, a->rate);
    if (n < 1) return;
    long att_n = to_frame(att < 0 ? 0 : att, a->rate), rel_n = to_frame(rel < 0 ? 0 : rel, a->rate);
    if (att_n + rel_n > n) { att_n = n / 2; rel_n = n - att_n; }
    float gl, gr; pan_gains(a->channels, pan, &gl, &gr);
    if (seed > 1e12) seed = 1e12;
    if (seed < -1e12) seed = -1e12;
    Rng rng = { (uint32_t)((uint64_t)(int64_t)seed * 2654435761u) ^ 0x9E3779B9u };
    if (!rng.s) rng.s = 1;
    double nyq = a->rate / 2.0;
    if (lp0 > nyq) lp0 = nyq;
    if (lp1 > nyq) lp1 = nyq;
    double b0 = 0, b1 = 0, b2 = 0, brown = 0, lp = 0, hpx = 0, hpy = 0;
    double hpa = 0;
    if (hp > 0) { if (hp > nyq) hp = nyq; hpa = exp(-2.0 * PI_D * hp / a->rate); }
    for (long k = 0; k < n; k++) {
        float w = rng_next(&rng);
        double x = w;
        if (color == 1) {                                        /* Paul Kellet's economy pink filter */
            b0 = 0.99765 * b0 + w * 0.0990460; b1 = 0.96300 * b1 + w * 0.2965164; b2 = 0.57000 * b2 + w * 1.0526913;
            x = (b0 + b1 + b2 + w * 0.1848) * 0.25;
        } else if (color == 2) { brown = (brown + 0.02 * w) / 1.02; x = brown * 3.5; }
        if (lp0 > 0 || lp1 > 0) {
            double fc = lp0 > 0 && lp1 > 0 ? lp0 * pow(lp1 / lp0, (double)k / (double)n) : (lp0 > 0 ? lp0 : lp1);
            double al = 1.0 - exp(-2.0 * PI_D * fc / a->rate);
            lp += al * (x - lp);
            x = lp;
        }
        if (hp > 0) { double y = hpa * (hpy + x - hpx); hpx = x; hpy = y; x = y; }
        long i = s0 + k;
        if (i < 0 || i >= a->frames) continue;
        add_frame(a, i, (float)(x * vol) * env_at(k, n, att_n, rel_n), gl, gr);
    }
}

/* ===========================================================================
 * Mixing and shaping
 * ========================================================================= */
FN(fn_audio_mix) {
    *result = value_nil();
    Audio *d, *s; double at, gain = 1.0, pan = 0.0;
    if (!chk_argc(interp, "audio_mix", argc, 3, 5) || !get_audio_n(interp, "audio_mix", 0, args[0], &d) ||
        !get_audio_n(interp, "audio_mix", 1, args[1], &s) || !num(interp, "audio_mix", args, 2, &at)) return;
    if (argc >= 4 && !num(interp, "audio_mix", args, 3, &gain)) return;
    if (argc == 5 && !num(interp, "audio_mix", args, 4, &pan)) return;
    if (d == s) { bad(interp, "audio_mix(): destination and source must be different buffers (use audio_copy)"); return; }
    if (d->rate != s->rate) { bad(interp, "audio_mix(): sample rates differ; call audio_resample first"); return; }
    long off = to_frame(at, d->rate);
    long k0 = off < 0 ? -off : 0;
    long k1 = s->frames;
    if (off + k1 > d->frames) k1 = d->frames - off;
    float gl, gr; pan_gains(d->channels, pan, &gl, &gr);
    for (long k = k0; k < k1; k++) {
        long i = off + k;
        if (s->channels == 1) {
            float v = s->d[k] * (float)gain;
            if (d->channels == 1) d->d[i] += v; else { d->d[2 * i] += v * gl; d->d[2 * i + 1] += v * gr; }
        } else {
            float l = s->d[2 * k] * (float)gain, r = s->d[2 * k + 1] * (float)gain;
            if (d->channels == 1) d->d[i] += 0.5f * (l + r); else { d->d[2 * i] += l; d->d[2 * i + 1] += r; }
        }
    }
}

FN(fn_audio_gain) {
    *result = value_nil();
    Audio *a; double g; long f0, f1;
    if (!chk_argc(interp, "audio_gain", argc, 2, 4) || !get_audio_n(interp, "audio_gain", 0, args[0], &a) ||
        !num(interp, "audio_gain", args, 1, &g) || !window(interp, "audio_gain", a, args, argc, 2, &f0, &f1)) return;
    for (long i = f0 * a->channels; i < f1 * a->channels; i++) a->d[i] *= (float)g;
}

FN(fn_audio_fade) {
    *result = value_nil();
    Audio *a; double fi, fo;
    if (!chk_argc(interp, "audio_fade", argc, 3, 3) || !get_audio_n(interp, "audio_fade", 0, args[0], &a) ||
        !num(interp, "audio_fade", args, 1, &fi) || !num(interp, "audio_fade", args, 2, &fo)) return;
    long in_n = to_frame(fi < 0 ? 0 : fi, a->rate), out_n = to_frame(fo < 0 ? 0 : fo, a->rate);
    if (in_n > a->frames) in_n = a->frames;
    if (out_n > a->frames) out_n = a->frames;
    for (long k = 0; k < in_n; k++) for (int c = 0; c < a->channels; c++) a->d[k * a->channels + c] *= (float)k / (float)in_n;
    for (long k = 0; k < out_n; k++) {
        long i = a->frames - 1 - k;
        for (int c = 0; c < a->channels; c++) a->d[i * a->channels + c] *= (float)k / (float)out_n;
    }
}

FN(fn_audio_envelope) {
    *result = value_nil();
    Audio *a;
    if (!chk_argc(interp, "audio_envelope", argc, 2, 2) || !get_audio_n(interp, "audio_envelope", 0, args[0], &a)) return;
    if (args[1].type != VAL_ARRAY || AS_ARRAY_COUNT(args[1]) < 1 || AS_ARRAY_COUNT(args[1]) > 4096) {
        bad(interp, "audio_envelope(): points must be an array of 1 to 4096 [time, gain] pairs"); return;
    }
    int n = AS_ARRAY_COUNT(args[1]);
    double *t = malloc(sizeof(double) * 2 * (size_t)n);
    if (!t) return;
    for (int i = 0; i < n; i++) {
        Value e = AS_ARRAY_ITEMS(args[1])[i];
        if (e.type != VAL_ARRAY || AS_ARRAY_COUNT(e) != 2 || AS_ARRAY_ITEMS(e)[0].type != VAL_NUMBER || AS_ARRAY_ITEMS(e)[1].type != VAL_NUMBER ||
            !isfinite(AS_ARRAY_ITEMS(e)[0].as.number) || !isfinite(AS_ARRAY_ITEMS(e)[1].as.number)) {
            free(t); bad(interp, "audio_envelope(): every point must be a [time, gain] pair of numbers"); return;
        }
        t[2 * i] = AS_ARRAY_ITEMS(e)[0].as.number; t[2 * i + 1] = AS_ARRAY_ITEMS(e)[1].as.number;
        if (i > 0 && t[2 * i] < t[2 * (i - 1)]) { free(t); bad(interp, "audio_envelope(): times must be in ascending order"); return; }
    }
    int seg = 0;
    for (long k = 0; k < a->frames; k++) {
        double ts = (double)k / a->rate, g;
        while (seg < n - 1 && ts >= t[2 * (seg + 1)]) seg++;
        if (ts <= t[0]) g = t[1];
        else if (seg >= n - 1) g = t[2 * (n - 1) + 1];
        else {
            double t0 = t[2 * seg], t1 = t[2 * (seg + 1)], g0 = t[2 * seg + 1], g1 = t[2 * (seg + 1) + 1];
            g = t1 > t0 ? g0 + (g1 - g0) * (ts - t0) / (t1 - t0) : g1;
        }
        for (int c = 0; c < a->channels; c++) a->d[k * a->channels + c] *= (float)g;
    }
    free(t);
}

FN(fn_audio_normalize) {
    *result = value_nil();
    Audio *a; double target = 0.97;
    if (!chk_argc(interp, "audio_normalize", argc, 1, 2) || !get_audio_n(interp, "audio_normalize", 0, args[0], &a)) return;
    if (argc == 2 && !num(interp, "audio_normalize", args, 1, &target)) return;
    if (target <= 0 || target > 4) { bad(interp, "audio_normalize(): peak must be between 0 and 4"); return; }
    double pk = peak_of(a, 0, a->frames);
    if (pk < 1e-9) { *result = value_number(1.0); return; }
    float g = (float)(target / pk);
    for (long i = 0; i < a->frames * a->channels; i++) a->d[i] *= g;
    *result = value_number(g);
}

static void one_pole(Audio *a, double hz, int high) {
    double nyq = a->rate / 2.0;
    if (hz > nyq) hz = nyq;
    double al = 1.0 - exp(-2.0 * PI_D * hz / a->rate);
    for (int c = 0; c < a->channels; c++) {
        double y = 0;
        for (long k = 0; k < a->frames; k++) {
            float *p = &a->d[k * a->channels + c];
            y += al * (*p - y);
            *p = high ? (float)(*p - y) : (float)y;
        }
    }
}

FN(fn_audio_lowpass) {
    *result = value_nil();
    Audio *a; double hz;
    if (!chk_argc(interp, "audio_lowpass", argc, 2, 2) || !get_audio_n(interp, "audio_lowpass", 0, args[0], &a) || !num(interp, "audio_lowpass", args, 1, &hz)) return;
    if (hz < 1) { bad(interp, "audio_lowpass(): cutoff must be at least 1 Hz"); return; }
    one_pole(a, hz, 0);
}

FN(fn_audio_highpass) {
    *result = value_nil();
    Audio *a; double hz;
    if (!chk_argc(interp, "audio_highpass", argc, 2, 2) || !get_audio_n(interp, "audio_highpass", 0, args[0], &a) || !num(interp, "audio_highpass", args, 1, &hz)) return;
    if (hz < 1) { bad(interp, "audio_highpass(): cutoff must be at least 1 Hz"); return; }
    one_pole(a, hz, 1);
}

FN(fn_audio_echo) {
    *result = value_nil();
    Audio *a; double delay, fb, mix;
    if (!chk_argc(interp, "audio_echo", argc, 4, 4) || !get_audio_n(interp, "audio_echo", 0, args[0], &a) ||
        !num(interp, "audio_echo", args, 1, &delay) || !num(interp, "audio_echo", args, 2, &fb) || !num(interp, "audio_echo", args, 3, &mix)) return;
    if (delay < 0.001 || delay > 2.0) { bad(interp, "audio_echo(): delay must be between 0.001 and 2 seconds"); return; }
    if (fb < 0 || fb > 0.95) { bad(interp, "audio_echo(): feedback must be between 0 and 0.95"); return; }
    long D = to_frame(delay, a->rate);
    if (D < 1 || D >= a->frames) return;
    float *wet = calloc((size_t)a->frames * a->channels, sizeof(float));
    if (!wet) return;
    for (long k = D; k < a->frames; k++)
        for (int c = 0; c < a->channels; c++)
            wet[k * a->channels + c] = a->d[(k - D) * a->channels + c] + (float)fb * wet[(k - D) * a->channels + c];
    for (long i = 0; i < a->frames * a->channels; i++) a->d[i] += (float)mix * wet[i];
    free(wet);
}

FN(fn_audio_resample) {
    *result = value_nil();
    Audio *a; double nr;
    if (!chk_argc(interp, "audio_resample", argc, 2, 2) || !get_audio_n(interp, "audio_resample", 0, args[0], &a) || !num(interp, "audio_resample", args, 1, &nr)) return;
    if (nr < 8000 || nr > 192000 || nr != floor(nr)) { bad(interp, "audio_resample(): rate must be a whole number from 8000 to 192000"); return; }
    if ((int)nr == a->rate) { Value v = args[0]; fn_audio_copy(result, interp, 1, &v); return; }
    double ratio = (double)a->rate / nr;
    long nf = (long)floor((double)a->frames / ratio);
    if (nf < 1) nf = 1;
    int id = alloc_audio(nf, a->channels, (int)nr);
    if (id < 0) { bad(interp, "audio_resample(): not enough audio memory"); return; }
    Audio *o = &g_audio[id];
    double box = ratio > 1.0 ? ratio : 1.0;                     /* average over the source span when shrinking */
    for (long k = 0; k < nf; k++) {
        double pos = k * ratio;
        for (int c = 0; c < a->channels; c++) {
            double acc;
            if (box > 1.0) {
                long i0 = (long)floor(pos), i1 = (long)floor(pos + box);
                if (i1 >= a->frames) i1 = a->frames - 1;
                if (i0 > i1) i0 = i1;
                double s = 0; for (long i = i0; i <= i1; i++) s += a->d[i * a->channels + c];
                acc = s / (double)(i1 - i0 + 1);
            } else {
                long i0 = (long)floor(pos); double fr = pos - i0;
                long i1 = i0 + 1 < a->frames ? i0 + 1 : i0;
                acc = a->d[i0 * a->channels + c] * (1 - fr) + a->d[i1 * a->channels + c] * fr;
            }
            o->d[k * a->channels + c] = (float)acc;
        }
    }
    *result = make_handle(id);
}

/* ===========================================================================
 * WAV files
 * ========================================================================= */
static uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

FN(fn_audio_load) {
    *result = value_nil();
    if (!chk_argc(interp, "audio_load", argc, 1, 1)) return;
    if (args[0].type != VAL_STRING) { bad(interp, "audio_load(): path must be a string"); return; }
    FILE *f = fopen(args[0].as.string, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size < 44 || size > MAX_WAV_BYTES) { fclose(f); return; }
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)size);
    if (!b) { fclose(f); return; }
    if (fread(b, 1, (size_t)size, f) != (size_t)size) { free(b); fclose(f); return; }
    fclose(f);
    if (memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) { free(b); return; }
    long pos = 12, data_off = -1, data_len = 0;
    int fmt_tag = 0, ch = 0, bits = 0; long rate = 0; int have_fmt = 0;
    while (pos + 8 <= size) {
        uint32_t clen = rd32(b + pos + 4);
        long body = pos + 8;
        if (!memcmp(b + pos, "fmt ", 4) && clen >= 16 && body + 16 <= size) {
            fmt_tag = rd16(b + body); ch = rd16(b + body + 2); rate = (long)rd32(b + body + 4); bits = rd16(b + body + 14);
            if (fmt_tag == 0xFFFE && clen >= 26 && body + 26 <= size) fmt_tag = rd16(b + body + 24);
            have_fmt = 1;
        } else if (!memcmp(b + pos, "data", 4)) {
            data_off = body;
            data_len = (long)clen;
            if (data_len > size - body || clen == 0xFFFFFFFFu) data_len = size - body;
            break;
        }
        if (clen > (uint32_t)(size - body)) break;
        pos = body + (long)clen + (long)(clen & 1);
    }
    int ok = have_fmt && data_off >= 0 && (ch == 1 || ch == 2) && rate >= 8000 && rate <= 192000 &&
             ((fmt_tag == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32)) || (fmt_tag == 3 && (bits == 32 || bits == 64)));
    if (!ok) { free(b); return; }
    long bps = bits / 8;
    long frames = data_len / (bps * ch);
    if (frames < 1) { free(b); return; }
    int id = alloc_audio(frames, ch, (int)rate);
    if (id < 0) { free(b); return; }
    float *o = g_audio[id].d;
    const unsigned char *p = b + data_off;
    for (long i = 0; i < frames * ch; i++, p += bps) {
        float v;
        if (fmt_tag == 3) { if (bits == 32) { float t; memcpy(&t, p, 4); v = t; } else { double t; memcpy(&t, p, 8); v = (float)t; } }
        else if (bits == 8) v = ((int)p[0] - 128) / 128.0f;
        else if (bits == 16) v = (int16_t)rd16(p) / 32768.0f;
        else if (bits == 24) { int32_t t = (int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) >> 8; v = t / 8388608.0f; }
        else v = (int32_t)rd32(p) / 2147483648.0f;
        if (!isfinite(v)) v = 0;
        o[i] = v;
    }
    free(b);
    *result = make_handle(id);
}

static void wr32(unsigned char *p, uint32_t v) { p[0] = v & 255; p[1] = (v >> 8) & 255; p[2] = (v >> 16) & 255; p[3] = (v >> 24) & 255; }
static void wr16(unsigned char *p, uint16_t v) { p[0] = v & 255; p[1] = (v >> 8) & 255; }

FN(fn_audio_save) {
    *result = value_nil();
    Audio *a; double bits = 16;
    if (!chk_argc(interp, "audio_save", argc, 2, 3) || !get_audio_n(interp, "audio_save", 0, args[0], &a)) return;
    if (args[1].type != VAL_STRING) { bad(interp, "audio_save(): path must be a string"); return; }
    if (argc == 3 && !num(interp, "audio_save", args, 2, &bits)) return;
    if (bits != 16 && bits != 32) { bad(interp, "audio_save(): bits must be 16 (PCM) or 32 (float)"); return; }
    int bps = (int)bits / 8;
    uint64_t data_len = (uint64_t)a->frames * a->channels * bps;
    if (data_len > 0xFFFFFFF0u - 64) { *result = value_bool(0); return; }
    FILE *f = fopen(args[1].as.string, "wb");
    if (!f) { *result = value_bool(0); return; }
    unsigned char h[44];
    memcpy(h, "RIFF", 4); wr32(h + 4, (uint32_t)(36 + data_len)); memcpy(h + 8, "WAVEfmt ", 8); wr32(h + 16, 16);
    wr16(h + 20, bits == 32 ? 3 : 1); wr16(h + 22, (uint16_t)a->channels); wr32(h + 24, (uint32_t)a->rate);
    wr32(h + 28, (uint32_t)(a->rate * a->channels * bps)); wr16(h + 32, (uint16_t)(a->channels * bps)); wr16(h + 34, (uint16_t)bits);
    memcpy(h + 36, "data", 4); wr32(h + 40, (uint32_t)data_len);
    int ok = fwrite(h, 1, 44, f) == 44;
    unsigned char chunk[8192];
    long total = a->frames * a->channels, i = 0;
    while (ok && i < total) {
        long m = total - i; if (m > (long)(sizeof chunk / bps)) m = (long)(sizeof chunk / bps);
        for (long k = 0; k < m; k++) {
            float v = a->d[i + k];
            if (bits == 32) { memcpy(chunk + k * 4, &v, 4); }
            else {
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                long q = (long)lrintf(v * 32767.0f);
                wr16(chunk + k * 2, (uint16_t)(int16_t)q);
            }
        }
        ok = fwrite(chunk, 1, (size_t)(m * bps), f) == (size_t)(m * bps);
        i += m;
    }
    if (fclose(f) != 0) ok = 0;
    *result = value_bool(ok);
}

/* ===========================================================================
 * Registration
 * ========================================================================= */
void audio_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "audio_new",       fn_audio_new);
    vm_global_set_native(vm, "audio_free",      fn_audio_free);
    vm_global_set_native(vm, "audio_copy",      fn_audio_copy);
    vm_global_set_native(vm, "audio_info",      fn_audio_info);
    vm_global_set_native(vm, "audio_peak",      fn_audio_peak);
    vm_global_set_native(vm, "audio_rms",       fn_audio_rms);
    vm_global_set_native(vm, "audio_samples",   fn_audio_samples);
    vm_global_set_native(vm, "audio_tone",      fn_audio_tone);
    vm_global_set_native(vm, "audio_noise",     fn_audio_noise);
    vm_global_set_native(vm, "audio_mix",       fn_audio_mix);
    vm_global_set_native(vm, "audio_gain",      fn_audio_gain);
    vm_global_set_native(vm, "audio_fade",      fn_audio_fade);
    vm_global_set_native(vm, "audio_envelope",  fn_audio_envelope);
    vm_global_set_native(vm, "audio_normalize", fn_audio_normalize);
    vm_global_set_native(vm, "audio_lowpass",   fn_audio_lowpass);
    vm_global_set_native(vm, "audio_highpass",  fn_audio_highpass);
    vm_global_set_native(vm, "audio_echo",      fn_audio_echo);
    vm_global_set_native(vm, "audio_resample",  fn_audio_resample);
    vm_global_set_native(vm, "audio_load",      fn_audio_load);
    vm_global_set_native(vm, "audio_save",      fn_audio_save);
}
