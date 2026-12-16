#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include "canvas_lib.h"
#include "vision_lib.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

/* ===========================================================================
 * Basics: images, colours, argument checking
 * ========================================================================= */
typedef struct { unsigned char *d; int w, h, c; int slot; } Canvas;
typedef struct { float r, g, b, a; } Col;          /* r,g,b in 0..255, a in 0..1 */

#define MAX_POINTS 8192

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

static int get_img(Interpreter *in, const char *fn, Value v, Canvas *cv) {
    if (v.type == VAL_MAP) {
        int slot = vision_internal_get_slot(v);
        if (slot >= 0) {
            cv->d = vision_internal_data(slot);
            cv->w = vision_internal_width(slot);
            cv->h = vision_internal_height(slot);
            cv->c = vision_internal_channels(slot);
            cv->slot = slot;
            if (cv->d && cv->w > 0 && cv->h > 0 && cv->c >= 1 && cv->c <= 4) return 1;
        }
    }
    char m[160]; snprintf(m, sizeof m, "%s(): argument 1 must be a valid image (from vision_new / vision_load)", fn);
    return bad(in, m);
}

static int get_img_n(Interpreter *in, const char *fn, int idx, Value v, Canvas *cv) {
    if (v.type == VAL_MAP) {
        int slot = vision_internal_get_slot(v);
        if (slot >= 0) {
            cv->d = vision_internal_data(slot);
            cv->w = vision_internal_width(slot);
            cv->h = vision_internal_height(slot);
            cv->c = vision_internal_channels(slot);
            cv->slot = slot;
            if (cv->d && cv->w > 0 && cv->h > 0 && cv->c >= 1 && cv->c <= 4) return 1;
        }
    }
    char m[160]; snprintf(m, sizeof m, "%s(): argument %d must be a valid image", fn, idx + 1);
    return bad(in, m);
}

static int num(Interpreter *in, const char *fn, Value *args, int i, double *out) {
    if (args[i].type != VAL_NUMBER || !isfinite(args[i].as.number)) {
        char m[160]; snprintf(m, sizeof m, "%s(): argument %d must be a finite number", fn, i + 1);
        return bad(in, m);
    }
    *out = args[i].as.number;
    return 1;
}

static float clamp255(double v) { return (float)(v < 0 ? 0 : (v > 255 ? 255 : v)); }
static float clamp01f(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* r, g, b at args[i..i+2], optional alpha at args[i+3] */
static int color(Interpreter *in, const char *fn, Value *args, int argc, int i, Col *c) {
    double r, g, b, a = 255;
    if (argc < i + 3) return bad(in, "missing colour arguments");
    if (!num(in, fn, args, i, &r) || !num(in, fn, args, i + 1, &g) || !num(in, fn, args, i + 2, &b)) return 0;
    if (argc > i + 3 && !num(in, fn, args, i + 3, &a)) return 0;
    c->r = clamp255(r); c->g = clamp255(g); c->b = clamp255(b); c->a = clamp255(a) / 255.0f;
    return 1;
}

/* colour given as an array [r, g, b] or [r, g, b, a] */
static int color_arr(Interpreter *in, const char *fn, Value v, Col *c) {
    if (v.type != VAL_ARRAY || AS_ARRAY_COUNT(v) < 3 || AS_ARRAY_COUNT(v) > 4) {
        char m[160]; snprintf(m, sizeof m, "%s(): a colour must be an array [r, g, b] or [r, g, b, a]", fn);
        return bad(in, m);
    }
    double t[4] = {0, 0, 0, 255};
    for (int i = 0; i < AS_ARRAY_COUNT(v); i++) {
        Value e = AS_ARRAY_ITEMS(v)[i];
        if (e.type != VAL_NUMBER || !isfinite(e.as.number)) {
            char m[160]; snprintf(m, sizeof m, "%s(): colour components must be numbers", fn);
            return bad(in, m);
        }
        t[i] = e.as.number;
    }
    c->r = clamp255(t[0]); c->g = clamp255(t[1]); c->b = clamp255(t[2]); c->a = clamp255(t[3]) / 255.0f;
    return 1;
}

/* points = [[x, y], ...] into a malloc'd x,y array; returns count or -1 (error already reported) */
static int get_points(Interpreter *in, const char *fn, Value v, double **out, int min_n) {
    if (v.type != VAL_ARRAY) { bad(in, "points must be an array of [x, y] pairs"); return -1; }
    int n = AS_ARRAY_COUNT(v);
    if (n < min_n || n > MAX_POINTS) {
        char m[160]; snprintf(m, sizeof m, "%s(): needs between %d and %d points", fn, min_n, MAX_POINTS);
        bad(in, m); return -1;
    }
    double *p = malloc(sizeof(double) * 2 * (size_t)n);
    if (!p) { bad(in, "out of memory"); return -1; }
    for (int i = 0; i < n; i++) {
        Value e = AS_ARRAY_ITEMS(v)[i];
        if (e.type != VAL_ARRAY || AS_ARRAY_COUNT(e) != 2 ||
            AS_ARRAY_ITEMS(e)[0].type != VAL_NUMBER || AS_ARRAY_ITEMS(e)[1].type != VAL_NUMBER ||
            !isfinite(AS_ARRAY_ITEMS(e)[0].as.number) || !isfinite(AS_ARRAY_ITEMS(e)[1].as.number)) {
            free(p); bad(in, "every point must be an [x, y] pair of finite numbers"); return -1;
        }
        p[2 * i] = AS_ARRAY_ITEMS(e)[0].as.number;
        p[2 * i + 1] = AS_ARRAY_ITEMS(e)[1].as.number;
    }
    *out = p;
    return n;
}

/* ===========================================================================
 * Compositing: "source over" of colour * (alpha * coverage) onto a pixel
 * ========================================================================= */
static inline unsigned char to_byte(float v) { return (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v + 0.5f)); }

static inline void blend(unsigned char *p, int ch, const Col *col, float cov) {
    float a = col->a * cov;
    if (a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    switch (ch) {
    case 1: {
        float g = 0.299f * col->r + 0.587f * col->g + 0.114f * col->b;
        p[0] = to_byte(p[0] + (g - p[0]) * a);
        break; }
    case 2: {
        float g = 0.299f * col->r + 0.587f * col->g + 0.114f * col->b;
        float da = p[1] / 255.0f, oa = a + da * (1.0f - a);
        if (oa <= 0.0f) { p[0] = 0; p[1] = 0; }
        else { p[0] = to_byte((g * a + p[0] * da * (1.0f - a)) / oa); p[1] = to_byte(oa * 255.0f); }
        break; }
    case 3:
        p[0] = to_byte(p[0] + (col->r - p[0]) * a);
        p[1] = to_byte(p[1] + (col->g - p[1]) * a);
        p[2] = to_byte(p[2] + (col->b - p[2]) * a);
        break;
    default: {
        float da = p[3] / 255.0f, oa = a + da * (1.0f - a);
        if (oa <= 0.0f) { p[0] = p[1] = p[2] = p[3] = 0; }
        else {
            float k = da * (1.0f - a);
            p[0] = to_byte((col->r * a + p[0] * k) / oa);
            p[1] = to_byte((col->g * a + p[1] * k) / oa);
            p[2] = to_byte((col->b * a + p[2] * k) / oa);
            p[3] = to_byte(oa * 255.0f);
        }
        break; }
    }
}

static inline unsigned char *px(const Canvas *cv, int x, int y) { return cv->d + ((size_t)y * cv->w + x) * cv->c; }

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

/* integer pixel range of a continuous interval, clipped to [0, lim) */
static int clip_lo(double v, int lim) { double f = floor(v); return f < 0 ? 0 : (f >= lim ? lim : (int)f); }
static int clip_hi(double v, int lim) { double f = ceil(v); return f < 0 ? -1 : (f >= lim ? lim - 1 : (int)f); }

/* ===========================================================================
 * Capsule (thick line with round caps). Writes either straight onto the canvas
 * (mask == NULL) or into a coverage mask (max-combined) for multi-segment strokes.
 * ========================================================================= */
static void capsule(Canvas *cv, const Col *col, float *mask, int mx0, int my0, int mw, int mh,
                    double x0, double y0, double x1, double y1, double hw) {
    int cx0 = 0, cy0 = 0, cx1 = cv->w, cy1 = cv->h;
    if (mask) { cx0 = mx0; cy0 = my0; cx1 = mx0 + mw; cy1 = my0 + mh; }
    double R = hw + 0.75;
    double dx = x1 - x0, dy = y1 - y0, L2 = dx * dx + dy * dy, L = sqrt(L2);
    double nx = 0, ny = 0;
    if (L > 1e-9) { nx = -dy / L; ny = dx / L; }
    int ra = imax(cy0, clip_lo(fmin(y0, y1) - R, cy1));
    int rb = imin(cy1 - 1, clip_hi(fmax(y0, y1) + R, cy1));
    double ex[4][4] = {
        { x0 + nx * R, y0 + ny * R, x1 + nx * R, y1 + ny * R },
        { x1 + nx * R, y1 + ny * R, x1 - nx * R, y1 - ny * R },
        { x1 - nx * R, y1 - ny * R, x0 - nx * R, y0 - ny * R },
        { x0 - nx * R, y0 - ny * R, x0 + nx * R, y0 + ny * R } };
    for (int y = ra; y <= rb; y++) {
        double yc = y + 0.5, xl = INFINITY, xr = -INFINITY;
        double t0 = yc - y0, t1 = yc - y1;
        if (fabs(t0) <= R) { double s = sqrt(R * R - t0 * t0); xl = fmin(xl, x0 - s); xr = fmax(xr, x0 + s); }
        if (fabs(t1) <= R) { double s = sqrt(R * R - t1 * t1); xl = fmin(xl, x1 - s); xr = fmax(xr, x1 + s); }
        if (L > 1e-9) {
            for (int e = 0; e < 4; e++) {
                double ax = ex[e][0], ay = ex[e][1], bx = ex[e][2], by = ex[e][3];
                if (ay == by) continue;
                if ((ay <= yc && yc <= by) || (by <= yc && yc <= ay)) {
                    double x = ax + (yc - ay) * (bx - ax) / (by - ay);
                    xl = fmin(xl, x); xr = fmax(xr, x);
                }
            }
        }
        if (xl > xr) continue;
        int xa = imax(cx0, clip_lo(xl, cx1) - 1), xb = imin(cx1 - 1, clip_hi(xr, cx1) + 1);
        for (int x = xa; x <= xb; x++) {
            double pxc = x + 0.5, t = 0;
            if (L2 > 1e-18) { t = ((pxc - x0) * dx + (yc - y0) * dy) / L2; t = t < 0 ? 0 : (t > 1 ? 1 : t); }
            double qx = pxc - (x0 + t * dx), qy = yc - (y0 + t * dy);
            float cov = clamp01f((float)(hw + 0.5 - sqrt(qx * qx + qy * qy)));
            if (cov <= 0.0f) continue;
            if (mask) { float *m = &mask[(size_t)(y - my0) * mw + (x - mx0)]; if (cov > *m) *m = cov; }
            else blend(px(cv, x, y), cv->c, col, cov);
        }
    }
}

static void stroke_path(Canvas *cv, const Col *col, const double *pts, int n, double width, int closed) {
    double hw = width * 0.5;
    if (hw <= 0) return;
    if (n == 1) { capsule(cv, col, NULL, 0, 0, 0, 0, pts[0], pts[1], pts[0], pts[1], hw); return; }
    if (n == 2 && !closed) { capsule(cv, col, NULL, 0, 0, 0, 0, pts[0], pts[1], pts[2], pts[3], hw); return; }
    double minx = pts[0], maxx = pts[0], miny = pts[1], maxy = pts[1];
    for (int i = 1; i < n; i++) {
        minx = fmin(minx, pts[2 * i]); maxx = fmax(maxx, pts[2 * i]);
        miny = fmin(miny, pts[2 * i + 1]); maxy = fmax(maxy, pts[2 * i + 1]);
    }
    double m = hw + 1.5;
    int bx0 = clip_lo(minx - m, cv->w), bx1 = clip_hi(maxx + m, cv->w);
    int by0 = clip_lo(miny - m, cv->h), by1 = clip_hi(maxy + m, cv->h);
    if (bx1 < bx0 || by1 < by0) return;
    int mw = bx1 - bx0 + 1, mh = by1 - by0 + 1;
    float *mask = calloc((size_t)mw * mh, sizeof(float));
    if (!mask) return;
    int segs = closed ? n : n - 1;
    for (int i = 0; i < segs; i++) {
        int j = (i + 1) % n;
        capsule(cv, col, mask, bx0, by0, mw, mh, pts[2 * i], pts[2 * i + 1], pts[2 * j], pts[2 * j + 1], hw);
    }
    for (int y = 0; y < mh; y++)
        for (int x = 0; x < mw; x++) {
            float c = mask[(size_t)y * mw + x];
            if (c > 0.0f) blend(px(cv, bx0 + x, by0 + y), cv->c, col, c);
        }
    free(mask);
}

/* ===========================================================================
 * Filled polygon: non-zero winding, 8 sub-scanlines with exact horizontal coverage
 * ========================================================================= */
#define POLY_SUB 8

static void add_span(float *cov, int w, double xs, double xe, float wgt) {
    if (xs < 0) xs = 0;
    if (xe > w) xe = w;
    if (xe <= xs) return;
    int is = (int)floor(xs), ie = (int)floor(xe);
    if (is == ie) { cov[is] += (float)(xe - xs) * wgt; return; }
    cov[is] += (float)(is + 1 - xs) * wgt;
    for (int i = is + 1; i < ie; i++) cov[i] += wgt;
    if (ie < w) cov[ie] += (float)(xe - ie) * wgt;
}

static void fill_polygon(Canvas *cv, const Col *col, const double *pts, int n) {
    double miny = pts[1], maxy = pts[1];
    for (int i = 1; i < n; i++) { miny = fmin(miny, pts[2 * i + 1]); maxy = fmax(maxy, pts[2 * i + 1]); }
    int ya = clip_lo(miny, cv->h), yb = clip_hi(maxy, cv->h);
    if (yb < ya) return;
    float *cov = malloc(sizeof(float) * (size_t)cv->w);
    double *xs = malloc(sizeof(double) * (size_t)n);
    int *ds = malloc(sizeof(int) * (size_t)n);
    if (!cov || !xs || !ds) { free(cov); free(xs); free(ds); return; }
    const float wgt = 1.0f / POLY_SUB;
    for (int y = ya; y <= yb; y++) {
        memset(cov, 0, sizeof(float) * (size_t)cv->w);
        int any = 0;
        for (int k = 0; k < POLY_SUB; k++) {
            double ys = y + (k + 0.5) / POLY_SUB;
            int nc = 0;
            for (int i = 0; i < n; i++) {
                int j = (i + 1) % n;
                double ay = pts[2 * i + 1], by = pts[2 * j + 1];
                if ((ay <= ys) == (by <= ys)) continue;
                double x = pts[2 * i] + (ys - ay) * (pts[2 * j] - pts[2 * i]) / (by - ay);
                int d = by > ay ? 1 : -1, q = nc++;
                while (q > 0 && xs[q - 1] > x) { xs[q] = xs[q - 1]; ds[q] = ds[q - 1]; q--; }
                xs[q] = x; ds[q] = d;
            }
            int wind = 0; double start = 0;
            for (int i = 0; i < nc; i++) {
                int prev = wind; wind += ds[i];
                if (prev == 0 && wind != 0) start = xs[i];
                else if (prev != 0 && wind == 0) { add_span(cov, cv->w, start, xs[i], wgt); any = 1; }
            }
        }
        if (!any) continue;
        for (int x = 0; x < cv->w; x++) if (cov[x] > 0.0f) blend(px(cv, x, y), cv->c, col, clamp01f(cov[x]));
    }
    free(cov); free(xs); free(ds);
}

/* ===========================================================================
 * Shape natives
 * ========================================================================= */
#define FN(name) static void name(Value *result, Interpreter *interp, int argc, Value *args)
#define BEGIN(fname) const char *FNAME = fname; (void)FNAME; *result = value_nil(); Canvas cv; \
    if (!get_img(interp, FNAME, argc > 0 ? args[0] : value_nil(), &cv)) return;

FN(fn_canvas_line) {
    BEGIN("canvas_line")
    double x0, y0, x1, y1, w; Col col;
    if (!chk_argc(interp, FNAME, argc, 9, 10) || !num(interp, FNAME, args, 1, &x0) || !num(interp, FNAME, args, 2, &y0) ||
        !num(interp, FNAME, args, 3, &x1) || !num(interp, FNAME, args, 4, &y1) || !num(interp, FNAME, args, 5, &w) ||
        !color(interp, FNAME, args, argc, 6, &col)) return;
    double p[4] = { x0, y0, x1, y1 };
    stroke_path(&cv, &col, p, 2, w, 0);
}

FN(fn_canvas_polyline) {
    BEGIN("canvas_polyline")
    double w; Col col; double *pts = NULL;
    if (!chk_argc(interp, FNAME, argc, 6, 8)) return;
    int n = get_points(interp, FNAME, args[1], &pts, 1);
    if (n < 0) return;
    if (!num(interp, FNAME, args, 2, &w) || !color(interp, FNAME, args, argc, 3, &col)) { free(pts); return; }
    int closed = (argc == 8 && args[7].type == VAL_BOOL && args[7].as.boolean);
    stroke_path(&cv, &col, pts, n, w, closed && n > 2);
    free(pts);
}

FN(fn_canvas_bezier) {
    BEGIN("canvas_bezier")
    double v[8], w; Col col;
    if (!chk_argc(interp, FNAME, argc, 13, 14)) return;
    for (int i = 0; i < 8; i++) if (!num(interp, FNAME, args, 1 + i, &v[i])) return;
    if (!num(interp, FNAME, args, 9, &w) || !color(interp, FNAME, args, argc, 10, &col)) return;
    double len = hypot(v[2] - v[0], v[3] - v[1]) + hypot(v[4] - v[2], v[5] - v[3]) + hypot(v[6] - v[4], v[7] - v[5]);
    int steps = (int)(len / 3.0); if (steps < 8) steps = 8; if (steps > 400) steps = 400;
    double *pts = malloc(sizeof(double) * 2 * (size_t)(steps + 1));
    if (!pts) return;
    for (int i = 0; i <= steps; i++) {
        double t = (double)i / steps, u = 1 - t;
        double b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
        pts[2 * i] = b0 * v[0] + b1 * v[2] + b2 * v[4] + b3 * v[6];
        pts[2 * i + 1] = b0 * v[1] + b1 * v[3] + b2 * v[5] + b3 * v[7];
    }
    stroke_path(&cv, &col, pts, steps + 1, w, 0);
    free(pts);
}

FN(fn_canvas_circle) {
    BEGIN("canvas_circle")
    double cx, cy, r; Col col;
    if (!chk_argc(interp, FNAME, argc, 7, 8) || !num(interp, FNAME, args, 1, &cx) || !num(interp, FNAME, args, 2, &cy) ||
        !num(interp, FNAME, args, 3, &r) || !color(interp, FNAME, args, argc, 4, &col)) return;
    if (r <= 0) return;
    int ya = clip_lo(cy - r - 1, cv.h), yb = clip_hi(cy + r + 1, cv.h);
    int xa = clip_lo(cx - r - 1, cv.w), xb = clip_hi(cx + r + 1, cv.w);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float cov = clamp01f((float)(r + 0.5 - hypot(x + 0.5 - cx, y + 0.5 - cy)));
            if (cov > 0.0f) blend(px(&cv, x, y), cv.c, &col, cov);
        }
}

FN(fn_canvas_ring) {
    BEGIN("canvas_ring")
    double cx, cy, r, w; Col col;
    if (!chk_argc(interp, FNAME, argc, 8, 9) || !num(interp, FNAME, args, 1, &cx) || !num(interp, FNAME, args, 2, &cy) ||
        !num(interp, FNAME, args, 3, &r) || !num(interp, FNAME, args, 4, &w) || !color(interp, FNAME, args, argc, 5, &col)) return;
    if (r <= 0 || w <= 0) return;
    double ro = r + w * 0.5;
    int ya = clip_lo(cy - ro - 1, cv.h), yb = clip_hi(cy + ro + 1, cv.h);
    int xa = clip_lo(cx - ro - 1, cv.w), xb = clip_hi(cx + ro + 1, cv.w);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            double d = fabs(hypot(x + 0.5 - cx, y + 0.5 - cy) - r);
            float cov = clamp01f((float)(w * 0.5 + 0.5 - d));
            if (cov > 0.0f) blend(px(&cv, x, y), cv.c, &col, cov);
        }
}

FN(fn_canvas_ellipse) {
    BEGIN("canvas_ellipse")
    double cx, cy, rx, ry; Col col;
    if (!chk_argc(interp, FNAME, argc, 8, 9) || !num(interp, FNAME, args, 1, &cx) || !num(interp, FNAME, args, 2, &cy) ||
        !num(interp, FNAME, args, 3, &rx) || !num(interp, FNAME, args, 4, &ry) || !color(interp, FNAME, args, argc, 5, &col)) return;
    if (rx <= 0 || ry <= 0) return;
    int ya = clip_lo(cy - ry - 1, cv.h), yb = clip_hi(cy + ry + 1, cv.h);
    int xa = clip_lo(cx - rx - 1, cv.w), xb = clip_hi(cx + rx + 1, cv.w);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            double dx = x + 0.5 - cx, dy = y + 0.5 - cy;
            double f = sqrt((dx * dx) / (rx * rx) + (dy * dy) / (ry * ry));
            float cov;
            if (f < 1e-9) cov = 1.0f;
            else {
                double gx = dx / (rx * rx) / f, gy = dy / (ry * ry) / f, g = sqrt(gx * gx + gy * gy);
                cov = clamp01f((float)(0.5 - (f - 1.0) / g));
            }
            if (cov > 0.0f) blend(px(&cv, x, y), cv.c, &col, cov);
        }
}

FN(fn_canvas_rect) {
    BEGIN("canvas_rect")
    double x, y, w, h; Col col;
    if (!chk_argc(interp, FNAME, argc, 8, 9) || !num(interp, FNAME, args, 1, &x) || !num(interp, FNAME, args, 2, &y) ||
        !num(interp, FNAME, args, 3, &w) || !num(interp, FNAME, args, 4, &h) || !color(interp, FNAME, args, argc, 5, &col)) return;
    if (w <= 0 || h <= 0) return;
    int ya = clip_lo(y, cv.h), yb = clip_hi(y + h, cv.h), xa = clip_lo(x, cv.w), xb = clip_hi(x + w, cv.w);
    for (int py = ya; py <= yb; py++) {
        double cy = fmin(y + h, py + 1.0) - fmax(y, (double)py);
        if (cy <= 0) continue;
        for (int pxx = xa; pxx <= xb; pxx++) {
            double cx = fmin(x + w, pxx + 1.0) - fmax(x, (double)pxx);
            if (cx <= 0) continue;
            blend(px(&cv, pxx, py), cv.c, &col, (float)(cx * cy));
        }
    }
}

FN(fn_canvas_rrect) {
    BEGIN("canvas_rrect")
    double x, y, w, h, r; Col col;
    if (!chk_argc(interp, FNAME, argc, 9, 10) || !num(interp, FNAME, args, 1, &x) || !num(interp, FNAME, args, 2, &y) ||
        !num(interp, FNAME, args, 3, &w) || !num(interp, FNAME, args, 4, &h) || !num(interp, FNAME, args, 5, &r) ||
        !color(interp, FNAME, args, argc, 6, &col)) return;
    if (w <= 0 || h <= 0) return;
    if (r < 0) r = 0;
    if (r > fmin(w, h) * 0.5) r = fmin(w, h) * 0.5;
    double hx = w * 0.5, hy = h * 0.5, mx = x + hx, my = y + hy;
    int ya = clip_lo(y - 1, cv.h), yb = clip_hi(y + h + 1, cv.h), xa = clip_lo(x - 1, cv.w), xb = clip_hi(x + w + 1, cv.w);
    for (int py = ya; py <= yb; py++)
        for (int pxx = xa; pxx <= xb; pxx++) {
            double qx = fabs(pxx + 0.5 - mx) - (hx - r), qy = fabs(py + 0.5 - my) - (hy - r);
            double d = hypot(fmax(qx, 0), fmax(qy, 0)) + fmin(fmax(qx, qy), 0) - r;
            float cov = clamp01f((float)(0.5 - d));
            if (cov > 0.0f) blend(px(&cv, pxx, py), cv.c, &col, cov);
        }
}

FN(fn_canvas_polygon) {
    BEGIN("canvas_polygon")
    Col col; double *pts = NULL;
    if (!chk_argc(interp, FNAME, argc, 5, 6)) return;
    int n = get_points(interp, FNAME, args[1], &pts, 3);
    if (n < 0) return;
    if (!color(interp, FNAME, args, argc, 2, &col)) { free(pts); return; }
    fill_polygon(&cv, &col, pts, n);
    free(pts);
}

/* ===========================================================================
 * Fills: clear, gradients
 * ========================================================================= */
static void set_px(unsigned char *p, int ch, const Col *c) {
    float g = 0.299f * c->r + 0.587f * c->g + 0.114f * c->b;
    switch (ch) {
    case 1: p[0] = to_byte(g); break;
    case 2: p[0] = to_byte(g); p[1] = to_byte(c->a * 255.0f); break;
    case 3: p[0] = to_byte(c->r); p[1] = to_byte(c->g); p[2] = to_byte(c->b); break;
    default: p[0] = to_byte(c->r); p[1] = to_byte(c->g); p[2] = to_byte(c->b); p[3] = to_byte(c->a * 255.0f); break;
    }
}

FN(fn_canvas_clear) {
    BEGIN("canvas_clear")
    Col col;
    if (!chk_argc(interp, FNAME, argc, 4, 5) || !color(interp, FNAME, args, argc, 1, &col)) return;
    for (int y = 0; y < cv.h; y++) for (int x = 0; x < cv.w; x++) set_px(px(&cv, x, y), cv.c, &col);
}

FN(fn_canvas_gradient) {
    BEGIN("canvas_gradient")
    double x, y, w, h, ang; Col c1, c2;
    if (!chk_argc(interp, FNAME, argc, 8, 8) || !num(interp, FNAME, args, 1, &x) || !num(interp, FNAME, args, 2, &y) ||
        !num(interp, FNAME, args, 3, &w) || !num(interp, FNAME, args, 4, &h) || !color_arr(interp, FNAME, args[5], &c1) ||
        !color_arr(interp, FNAME, args[6], &c2) || !num(interp, FNAME, args, 7, &ang)) return;
    if (w <= 0 || h <= 0) return;
    double rad = ang * 3.14159265358979323846 / 180.0, dx = cos(rad), dy = sin(rad);
    double ext = fabs(w * dx) + fabs(h * dy), cx = x + w * 0.5, cy = y + h * 0.5;
    if (ext < 1e-9) ext = 1;
    int ya = clip_lo(y, cv.h), yb = clip_hi(y + h - 1e-9, cv.h), xa = clip_lo(x, cv.w), xb = clip_hi(x + w - 1e-9, cv.w);
    for (int py = ya; py <= yb; py++)
        for (int pxx = xa; pxx <= xb; pxx++) {
            double t = ((pxx + 0.5 - cx) * dx + (py + 0.5 - cy) * dy) / ext + 0.5;
            float tf = clamp01f((float)t);
            Col c = { c1.r + (c2.r - c1.r) * tf, c1.g + (c2.g - c1.g) * tf, c1.b + (c2.b - c1.b) * tf, c1.a + (c2.a - c1.a) * tf };
            blend(px(&cv, pxx, py), cv.c, &c, 1.0f);
        }
}

FN(fn_canvas_radial) {
    BEGIN("canvas_radial")
    double cx, cy, r; Col c1, c2;
    if (!chk_argc(interp, FNAME, argc, 6, 6) || !num(interp, FNAME, args, 1, &cx) || !num(interp, FNAME, args, 2, &cy) ||
        !num(interp, FNAME, args, 3, &r) || !color_arr(interp, FNAME, args[4], &c1) || !color_arr(interp, FNAME, args[5], &c2)) return;
    if (r <= 0) return;
    int ya = clip_lo(cy - r - 1, cv.h), yb = clip_hi(cy + r + 1, cv.h), xa = clip_lo(cx - r - 1, cv.w), xb = clip_hi(cx + r + 1, cv.w);
    for (int py = ya; py <= yb; py++)
        for (int pxx = xa; pxx <= xb; pxx++) {
            double d = hypot(pxx + 0.5 - cx, py + 0.5 - cy);
            float cov = clamp01f((float)(r + 0.5 - d));
            if (cov <= 0.0f) continue;
            float tf = clamp01f((float)(d / r));
            Col c = { c1.r + (c2.r - c1.r) * tf, c1.g + (c2.g - c1.g) * tf, c1.b + (c2.b - c1.b) * tf, c1.a + (c2.a - c1.a) * tf };
            blend(px(&cv, pxx, py), cv.c, &c, cov);
        }
}

/* ===========================================================================
 * Images: copy / convert / blit / transformed draw
 * ========================================================================= */
static void src_color(const unsigned char *s, int ch, Col *c) {
    switch (ch) {
    case 1: c->r = c->g = c->b = s[0]; c->a = 1.0f; break;
    case 2: c->r = c->g = c->b = s[0]; c->a = s[1] / 255.0f; break;
    case 3: c->r = s[0]; c->g = s[1]; c->b = s[2]; c->a = 1.0f; break;
    default: c->r = s[0]; c->g = s[1]; c->b = s[2]; c->a = s[3] / 255.0f; break;
    }
}

FN(fn_canvas_copy) {
    BEGIN("canvas_copy")
    if (!chk_argc(interp, FNAME, argc, 1, 1)) return;
    size_t n = (size_t)cv.w * cv.h * cv.c;
    unsigned char *d = malloc(n);
    if (!d) return;
    memcpy(d, cv.d, n);
    *result = vision_internal_wrap(d, cv.w, cv.h, cv.c);
}

FN(fn_canvas_copy_into) {
    BEGIN("canvas_copy_into")
    Canvas src;
    if (!chk_argc(interp, FNAME, argc, 2, 2) || !get_img_n(interp, FNAME, 1, args[1], &src)) return;
    if (src.w != cv.w || src.h != cv.h || src.c != cv.c) { *result = value_bool(0); return; }
    if (src.d != cv.d) memcpy(cv.d, src.d, (size_t)cv.w * cv.h * cv.c);
    *result = value_bool(1);
}

FN(fn_canvas_convert) {
    BEGIN("canvas_convert")
    double chd;
    if (!chk_argc(interp, FNAME, argc, 2, 2) || !num(interp, FNAME, args, 1, &chd)) return;
    if (chd < 1 || chd > 4 || chd != floor(chd)) { bad(interp, "canvas_convert(): channels must be 1, 2, 3 or 4"); return; }
    int nc = (int)chd;
    unsigned char *d = malloc((size_t)cv.w * cv.h * nc);
    if (!d) return;
    for (int y = 0; y < cv.h; y++)
        for (int x = 0; x < cv.w; x++) {
            Col c; src_color(px(&cv, x, y), cv.c, &c);
            set_px(d + ((size_t)y * cv.w + x) * nc, nc, &c);
        }
    *result = vision_internal_wrap(d, cv.w, cv.h, nc);
}

FN(fn_canvas_blit) {
    BEGIN("canvas_blit")
    Canvas src; double x, y, op = 1.0;
    if (!chk_argc(interp, FNAME, argc, 4, 5) || !get_img_n(interp, FNAME, 1, args[1], &src) ||
        !num(interp, FNAME, args, 2, &x) || !num(interp, FNAME, args, 3, &y)) return;
    if (argc == 5 && !num(interp, FNAME, args, 4, &op)) return;
    if (src.d == cv.d) { bad(interp, "canvas_blit(): source and destination must be different images (use canvas_copy first)"); return; }
    if (op < 0) op = 0;
    if (op > 1) op = 1;
    if (x < -1e9) x = -1e9;
    if (x > 1e9) x = 1e9;
    if (y < -1e9) y = -1e9;
    if (y > 1e9) y = 1e9;
    int ox = (int)floor(x + 0.5), oy = (int)floor(y + 0.5);
    int sx0 = imax(0, -ox), sy0 = imax(0, -oy), sx1 = imin(src.w, cv.w - ox), sy1 = imin(src.h, cv.h - oy);
    if (sx1 <= sx0 || sy1 <= sy0) return;
    int fast = (op >= 1.0 && src.c == cv.c && (src.c == 1 || src.c == 3));
    for (int sy = sy0; sy < sy1; sy++) {
        if (fast) { memcpy(px(&cv, ox + sx0, oy + sy), px(&src, sx0, sy), (size_t)(sx1 - sx0) * src.c); continue; }
        for (int sx = sx0; sx < sx1; sx++) {
            Col c; src_color(px(&src, sx, sy), src.c, &c);
            c.a *= (float)op;
            blend(px(&cv, ox + sx, oy + sy), cv.c, &c, 1.0f);
        }
    }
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

FN(fn_canvas_draw_image) {
    BEGIN("canvas_draw_image")
    Canvas src; double X, Y;
    if (!chk_argc(interp, FNAME, argc, 4, 5) || !get_img_n(interp, FNAME, 1, args[1], &src) ||
        !num(interp, FNAME, args, 2, &X) || !num(interp, FNAME, args, 3, &Y)) return;
    if (src.d == cv.d) { bad(interp, "canvas_draw_image(): source and destination must be different images"); return; }
    Value opts = argc == 5 ? args[4] : value_nil();
    if (argc == 5 && opts.type != VAL_MAP && opts.type != VAL_NIL) { bad(interp, "canvas_draw_image(): options must be a map"); return; }
    double sc, scx, scy, ang, op, pvx, pvy, flip;
    if (!opt_num(interp, FNAME, opts, "scale", 1.0, &sc)) return;
    if (!opt_num(interp, FNAME, opts, "scale_x", sc, &scx) || !opt_num(interp, FNAME, opts, "scale_y", sc, &scy) ||
        !opt_num(interp, FNAME, opts, "angle", 0.0, &ang) || !opt_num(interp, FNAME, opts, "opacity", 1.0, &op) ||
        !opt_num(interp, FNAME, opts, "pivot_x", src.w * 0.5, &pvx) || !opt_num(interp, FNAME, opts, "pivot_y", src.h * 0.5, &pvy)) return;
    flip = 1.0;
    if (opts.type == VAL_MAP) { Value *f = map_get(&opts, "flip_x"); if (f && f->type == VAL_BOOL && f->as.boolean) flip = -1.0; }
    if (scx <= 0 || scy <= 0) { bad(interp, "canvas_draw_image(): scale must be positive"); return; }
    if (op < 0) op = 0;
    if (op > 1) op = 1;
    double rad = ang * 3.14159265358979323846 / 180.0, cs = cos(rad), sn = sin(rad);
    /* destination bounding box from the 4 transformed corners */
    double cxs[4] = { 0, (double)src.w, (double)src.w, 0 }, cys[4] = { 0, 0, (double)src.h, (double)src.h };
    double minx = INFINITY, maxx = -INFINITY, miny = INFINITY, maxy = -INFINITY;
    for (int i = 0; i < 4; i++) {
        double lx = (cxs[i] - pvx) * scx * flip, ly = (cys[i] - pvy) * scy;
        double wx = X + lx * cs - ly * sn, wy = Y + lx * sn + ly * cs;
        minx = fmin(minx, wx); maxx = fmax(maxx, wx); miny = fmin(miny, wy); maxy = fmax(maxy, wy);
    }
    int ya = clip_lo(miny - 1, cv.h), yb = clip_hi(maxy + 1, cv.h), xa = clip_lo(minx - 1, cv.w), xb = clip_hi(maxx + 1, cv.w);
    for (int py = ya; py <= yb; py++)
        for (int pxx = xa; pxx <= xb; pxx++) {
            double wx = pxx + 0.5 - X, wy = py + 0.5 - Y;
            double lx = wx * cs + wy * sn, ly = -wx * sn + wy * cs;           /* inverse rotation */
            double uc = lx / (scx * flip) + pvx, vc = ly / scy + pvy;          /* continuous source position */
            /* signed distance (destination pixels, positive inside) to the sprite's outline gives an exact
               1-pixel anti-aliased edge no matter how much the sprite is scaled */
            double dmin = fmin(fmin(uc * scx, (src.w - uc) * scx), fmin(vc * scy, (src.h - vc) * scy));
            if (dmin < -0.5) continue;
            float edge = clamp01f((float)(0.5 + dmin));
            double u = uc - 0.5, v = vc - 0.5;
            int i0 = (int)floor(u), j0 = (int)floor(v);
            float tx = (float)(u - i0), ty = (float)(v - j0);
            float ar = 0, ag = 0, ab = 0, aa = 0;
            for (int q = 0; q < 4; q++) {                                      /* bilinear, edge texels replicated */
                int ii = clampi(i0 + (q & 1), 0, src.w - 1), jj = clampi(j0 + (q >> 1), 0, src.h - 1);
                float wgt = ((q & 1) ? tx : 1 - tx) * ((q >> 1) ? ty : 1 - ty);
                Col c; src_color(px(&src, ii, jj), src.c, &c);
                float wa = wgt * c.a;
                ar += c.r * wa; ag += c.g * wa; ab += c.b * wa; aa += wa;
            }
            if (aa < 0.002f) continue;
            Col out = { ar / aa, ag / aa, ab / aa, aa * edge * (float)op };
            blend(px(&cv, pxx, py), cv.c, &out, 1.0f);
        }
}

/* ===========================================================================
 * Effects (in place)
 * ========================================================================= */
FN(fn_canvas_blur) {
    BEGIN("canvas_blur")
    double sigma;
    if (!chk_argc(interp, FNAME, argc, 2, 2) || !num(interp, FNAME, args, 1, &sigma)) return;
    if (sigma < 0.3) return;
    if (sigma > 100) sigma = 100;
    /* three box blurs approximate a Gaussian (Kovesi / Ivan Kutskir) */
    double wi = sqrt(12.0 * sigma * sigma / 3 + 1);
    int wl = (int)floor(wi); if (wl % 2 == 0) wl--;
    if (wl < 1) wl = 1;
    int wu = wl + 2;
    double mi = (12.0 * sigma * sigma - 3.0 * wl * wl - 12.0 * wl - 9.0) / (-4.0 * wl - 4.0);
    int m = (int)floor(mi + 0.5);
    size_t n = (size_t)cv.w * cv.h * cv.c;
    float *a = malloc(n * sizeof(float)), *b = malloc(n * sizeof(float));
    if (!a || !b) { free(a); free(b); return; }
    for (size_t i = 0; i < (size_t)cv.w * cv.h; i++) {                   /* premultiply alpha */
        const unsigned char *p = cv.d + i * cv.c;
        if (cv.c == 4) { float al = p[3]; a[i * 4] = p[0] * al / 255.0f; a[i * 4 + 1] = p[1] * al / 255.0f; a[i * 4 + 2] = p[2] * al / 255.0f; a[i * 4 + 3] = al; }
        else if (cv.c == 2) { a[i * 2] = p[0] * (float)p[1] / 255.0f; a[i * 2 + 1] = p[1]; }
        else for (int k = 0; k < cv.c; k++) a[i * cv.c + k] = p[k];
    }
    for (int pass = 0; pass < 3; pass++) {
        int size = pass < m ? wl : wu, r = (size - 1) / 2;
        if (r < 1) continue;
        for (int ch = 0; ch < cv.c; ch++) {                                /* horizontal */
            for (int y = 0; y < cv.h; y++) {
                const float *s = a + ((size_t)y * cv.w) * cv.c + ch; float *d = b + ((size_t)y * cv.w) * cv.c + ch;
                float inv = 1.0f / (2 * r + 1), sum = 0;
                for (int k = -r; k <= r; k++) sum += s[(size_t)clampi(k, 0, cv.w - 1) * cv.c];
                for (int x = 0; x < cv.w; x++) {
                    d[(size_t)x * cv.c] = sum * inv;
                    sum += s[(size_t)clampi(x + r + 1, 0, cv.w - 1) * cv.c] - s[(size_t)clampi(x - r, 0, cv.w - 1) * cv.c];
                }
            }
        }
        {                                                                   /* vertical: row-wise running sums (cache friendly) */
            size_t rowlen = (size_t)cv.w * cv.c;
            float *sum = calloc(rowlen, sizeof(float));
            if (!sum) { free(a); free(b); return; }
            float inv = 1.0f / (2 * r + 1);
            for (int k = -r; k <= r; k++) {
                const float *row = b + (size_t)clampi(k, 0, cv.h - 1) * rowlen;
                for (size_t i = 0; i < rowlen; i++) sum[i] += row[i];
            }
            for (int y = 0; y < cv.h; y++) {
                float *drow = a + (size_t)y * rowlen;
                const float *add = b + (size_t)clampi(y + r + 1, 0, cv.h - 1) * rowlen;
                const float *sub = b + (size_t)clampi(y - r, 0, cv.h - 1) * rowlen;
                for (size_t i = 0; i < rowlen; i++) { drow[i] = sum[i] * inv; sum[i] += add[i] - sub[i]; }
            }
            free(sum);
        }
    }
    for (size_t i = 0; i < (size_t)cv.w * cv.h; i++) {                   /* un-premultiply */
        unsigned char *p = cv.d + i * cv.c;
        if (cv.c == 4) {
            float al = a[i * 4 + 3];
            if (al < 0.5f) { p[0] = p[1] = p[2] = p[3] = 0; }
            else { p[0] = to_byte(a[i * 4] * 255.0f / al); p[1] = to_byte(a[i * 4 + 1] * 255.0f / al); p[2] = to_byte(a[i * 4 + 2] * 255.0f / al); p[3] = to_byte(al); }
        } else if (cv.c == 2) {
            float al = a[i * 2 + 1];
            if (al < 0.5f) { p[0] = 0; p[1] = 0; } else { p[0] = to_byte(a[i * 2] * 255.0f / al); p[1] = to_byte(al); }
        } else for (int k = 0; k < cv.c; k++) p[k] = to_byte(a[i * cv.c + k]);
    }
    free(a); free(b);
}

FN(fn_canvas_grade) {
    BEGIN("canvas_grade")
    double br, co, sa, ga = 1.0;
    if (!chk_argc(interp, FNAME, argc, 4, 5) || !num(interp, FNAME, args, 1, &br) || !num(interp, FNAME, args, 2, &co) ||
        !num(interp, FNAME, args, 3, &sa)) return;
    if (argc == 5 && !num(interp, FNAME, args, 4, &ga)) return;
    if (ga <= 0.01) { bad(interp, "canvas_grade(): gamma must be greater than 0.01"); return; }
    unsigned char lut[256];
    for (int v = 0; v < 256; v++) {
        double x = (v / 255.0 - 0.5) * co + 0.5 + br;
        x = x < 0 ? 0 : (x > 1 ? 1 : x);
        if (ga != 1.0) x = pow(x, 1.0 / ga);
        lut[v] = to_byte((float)(x * 255.0));
    }
    int color_ch = cv.c >= 3 ? 3 : 1;
    for (size_t i = 0; i < (size_t)cv.w * cv.h; i++) {
        unsigned char *p = cv.d + i * cv.c;
        if (color_ch == 3 && sa != 1.0) {
            float l = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
            for (int k = 0; k < 3; k++) p[k] = to_byte(l + (p[k] - l) * (float)sa);
        }
        for (int k = 0; k < color_ch; k++) p[k] = lut[p[k]];
    }
}

FN(fn_canvas_grain) {
    BEGIN("canvas_grain")
    double amount, seed;
    if (!chk_argc(interp, FNAME, argc, 3, 3) || !num(interp, FNAME, args, 1, &amount) || !num(interp, FNAME, args, 2, &seed)) return;
    if (amount <= 0) return;
    if (amount > 1) amount = 1;
    if (seed > 1e12) seed = 1e12;
    if (seed < -1e12) seed = -1e12;
    uint32_t s = (uint32_t)((uint64_t)(int64_t)seed * 2654435761u) ^ 0x9E3779B9u;
    if (s == 0) s = 1;
    float amp = (float)amount * 80.0f;
    int color_ch = cv.c >= 3 ? 3 : 1;
    for (size_t i = 0; i < (size_t)cv.w * cv.h; i++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        float n = ((float)(s & 0xFFFF) / 32767.5f - 1.0f) * amp;
        unsigned char *p = cv.d + i * cv.c;
        for (int k = 0; k < color_ch; k++) p[k] = to_byte(p[k] + n);
    }
}

FN(fn_canvas_vignette) {
    BEGIN("canvas_vignette")
    double st, pw = 2.0;
    if (!chk_argc(interp, FNAME, argc, 2, 3) || !num(interp, FNAME, args, 1, &st)) return;
    if (argc == 3 && !num(interp, FNAME, args, 2, &pw)) return;
    if (st <= 0) return;
    if (st > 1) st = 1;
    if (pw < 0.5) pw = 0.5;
    int color_ch = cv.c >= 3 ? 3 : 1;
    double hx = cv.w * 0.5, hy = cv.h * 0.5;
    for (int y = 0; y < cv.h; y++) {
        double ny = (y + 0.5 - hy) / hy;
        for (int x = 0; x < cv.w; x++) {
            double nx = (x + 0.5 - hx) / hx, d2 = (nx * nx + ny * ny) * 0.5;
            double d = pw == 2.0 ? d2 : pow(d2, pw * 0.5);
            float f = (float)(1.0 - st * (d > 1 ? 1 : d));
            unsigned char *p = px(&cv, x, y);
            for (int k = 0; k < color_ch; k++) p[k] = to_byte(p[k] * f);
        }
    }
}

/* ===========================================================================
 * Text (stb_truetype)
 * ========================================================================= */
#define MAX_FONTS 16
typedef struct { int used; unsigned char *buf; stbtt_fontinfo info; } FontSlot;
static FontSlot g_fonts[MAX_FONTS];

static int get_font(Interpreter *in, const char *fn, Value v, FontSlot **out) {
    if (v.type == VAL_NUMBER && v.as.number >= 0 && v.as.number < MAX_FONTS && v.as.number == (double)(int)v.as.number) {
        int id = (int)v.as.number;
        if (g_fonts[id].used) { *out = &g_fonts[id]; return 1; }
    }
    char m[160]; snprintf(m, sizeof m, "%s(): invalid font handle (use canvas_font_load)", fn);
    return bad(in, m);
}

FN(fn_canvas_font_load) {
    *result = value_nil();
    if (!chk_argc(interp, "canvas_font_load", argc, 1, 1)) return;
    if (args[0].type != VAL_STRING) { bad(interp, "canvas_font_load(): path must be a string"); return; }
    int id = -1;
    for (int i = 0; i < MAX_FONTS; i++) if (!g_fonts[i].used) { id = i; break; }
    if (id < 0) { bad(interp, "canvas_font_load(): too many fonts loaded (max 16); call canvas_font_free"); return; }
    FILE *f = fopen(args[0].as.string, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size <= 0 || size > 64L * 1024 * 1024) { fclose(f); return; }
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc((size_t)size);
    if (!buf) { fclose(f); return; }
    if (fread(buf, 1, (size_t)size, f) != (size_t)size) { free(buf); fclose(f); return; }
    fclose(f);
    int off = stbtt_GetFontOffsetForIndex(buf, 0);
    if (off < 0 || !stbtt_InitFont(&g_fonts[id].info, buf, off)) { free(buf); return; }
    g_fonts[id].buf = buf;
    g_fonts[id].used = 1;
    *result = value_number(id);
}

FN(fn_canvas_font_free) {
    *result = value_nil();
    if (!chk_argc(interp, "canvas_font_free", argc, 1, 1)) return;
    FontSlot *f;
    if (!get_font(interp, "canvas_font_free", args[0], &f)) return;
    free(f->buf);
    memset(f, 0, sizeof *f);
}

static int utf8_next(const unsigned char **ps) {
    const unsigned char *s = *ps;
    int c = s[0], n = 1, cp;
    if (c < 0x80) cp = c;
    else if (c >= 0xC2 && c <= 0xDF && (s[1] & 0xC0) == 0x80) { cp = ((c & 0x1F) << 6) | (s[1] & 0x3F); n = 2; }
    else if (c >= 0xE0 && c <= 0xEF && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) { cp = ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F); n = 3; }
    else if (c >= 0xF0 && c <= 0xF4 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        cp = ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F); n = 4; }
    else cp = 0xFFFD;
    *ps = s + n;
    return cp;
}

/* Lays out (and, when cv != NULL, draws) `text`; returns the width of the widest line. y = baseline. */
static double text_run(Canvas *cv, FontSlot *f, double x, double y, const char *text, double size, const Col *col) {
    stbtt_fontinfo *info = &f->info;
    float scale = stbtt_ScaleForPixelHeight(info, (float)size);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(info, &asc, &desc, &gap);
    double line_h = (asc - desc + gap) * scale, widest = 0, pen = x, base = y;
    int prev = 0;
    const unsigned char *s = (const unsigned char *)text;
    while (*s) {
        int cp = utf8_next(&s);
        if (cp == '\r') continue;
        if (cp == '\n') { if (pen - x > widest) widest = pen - x; pen = x; base += line_h; prev = 0; continue; }
        int gi = stbtt_FindGlyphIndex(info, cp);
        if (prev && gi) pen += stbtt_GetGlyphKernAdvance(info, prev, gi) * scale;
        int adv, lsb;
        stbtt_GetGlyphHMetrics(info, gi, &adv, &lsb);
        if (cv) {
            double ip = floor(pen), shift = pen - ip;
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBoxSubpixel(info, gi, scale, scale, (float)shift, 0, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0 && (long)gw * gh <= 4000000L) {
                unsigned char *bm = calloc((size_t)gw * gh, 1);
                if (bm) {
                    stbtt_MakeGlyphBitmapSubpixel(info, bm, gw, gh, gw, scale, scale, (float)shift, 0, gi);
                    int ox = (int)ip + x0, oy = (int)floor(base + 0.5) + y0;
                    for (int gy = 0; gy < gh; gy++) {
                        int Y = oy + gy; if (Y < 0 || Y >= cv->h) continue;
                        for (int gx = 0; gx < gw; gx++) {
                            int X = ox + gx; if (X < 0 || X >= cv->w) continue;
                            unsigned char a = bm[(size_t)gy * gw + gx];
                            if (a) blend(px(cv, X, Y), cv->c, col, a / 255.0f);
                        }
                    }
                    free(bm);
                }
            }
        }
        pen += adv * scale;
        prev = gi;
    }
    if (pen - x > widest) widest = pen - x;
    return widest;
}

#define TEXT_MAX 100000

FN(fn_canvas_text) {
    BEGIN("canvas_text")
    FontSlot *f; double x, y, size; Col col;
    if (!chk_argc(interp, FNAME, argc, 9, 10) || !get_font(interp, FNAME, args[1], &f) || !num(interp, FNAME, args, 2, &x) ||
        !num(interp, FNAME, args, 3, &y) || !num(interp, FNAME, args, 5, &size) || !color(interp, FNAME, args, argc, 6, &col)) return;
    if (args[4].type != VAL_STRING) { bad(interp, "canvas_text(): text must be a string"); return; }
    if (strlen(args[4].as.string) > TEXT_MAX) { bad(interp, "canvas_text(): text is longer than 100000 bytes"); return; }
    if (size < 1 || size > 2000) { bad(interp, "canvas_text(): size must be between 1 and 2000 pixels"); return; }
    if (x < -1e7) x = -1e7;
    if (x > 1e7) x = 1e7;
    if (y < -1e7) y = -1e7;
    if (y > 1e7) y = 1e7;
    *result = value_number(text_run(&cv, f, x, y, args[4].as.string, size, &col));
}

FN(fn_canvas_text_width) {
    *result = value_nil();
    FontSlot *f; double size;
    if (!chk_argc(interp, "canvas_text_width", argc, 3, 3) || !get_font(interp, "canvas_text_width", args[0], &f) ||
        !num(interp, "canvas_text_width", args, 2, &size)) return;
    if (args[1].type != VAL_STRING) { bad(interp, "canvas_text_width(): text must be a string"); return; }
    if (strlen(args[1].as.string) > TEXT_MAX) { bad(interp, "canvas_text_width(): text is longer than 100000 bytes"); return; }
    if (size < 1 || size > 2000) { bad(interp, "canvas_text_width(): size must be between 1 and 2000 pixels"); return; }
    *result = value_number(text_run(NULL, f, 0, 0, args[1].as.string, size, NULL));
}

FN(fn_canvas_font_metrics) {
    *result = value_nil();
    FontSlot *f; double size;
    if (!chk_argc(interp, "canvas_font_metrics", argc, 2, 2) || !get_font(interp, "canvas_font_metrics", args[0], &f) ||
        !num(interp, "canvas_font_metrics", args, 1, &size)) return;
    if (size < 1 || size > 2000) { bad(interp, "canvas_font_metrics(): size must be between 1 and 2000 pixels"); return; }
    float scale = stbtt_ScaleForPixelHeight(&f->info, (float)size);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    Value m = value_map_empty();
    map_set(&m, "ascent", value_number(asc * scale));
    map_set(&m, "descent", value_number(desc * scale));
    map_set(&m, "line_height", value_number((asc - desc + gap) * scale));
    *result = m;
}

/* ===========================================================================
 * Registration
 * ========================================================================= */
void canvas_register_all_vm(VM *vm) {
    vm_global_set_native(vm, "canvas_line",         fn_canvas_line);
    vm_global_set_native(vm, "canvas_polyline",     fn_canvas_polyline);
    vm_global_set_native(vm, "canvas_bezier",       fn_canvas_bezier);
    vm_global_set_native(vm, "canvas_circle",       fn_canvas_circle);
    vm_global_set_native(vm, "canvas_ring",         fn_canvas_ring);
    vm_global_set_native(vm, "canvas_ellipse",      fn_canvas_ellipse);
    vm_global_set_native(vm, "canvas_rect",         fn_canvas_rect);
    vm_global_set_native(vm, "canvas_rrect",        fn_canvas_rrect);
    vm_global_set_native(vm, "canvas_polygon",      fn_canvas_polygon);
    vm_global_set_native(vm, "canvas_clear",        fn_canvas_clear);
    vm_global_set_native(vm, "canvas_gradient",     fn_canvas_gradient);
    vm_global_set_native(vm, "canvas_radial",       fn_canvas_radial);
    vm_global_set_native(vm, "canvas_blit",         fn_canvas_blit);
    vm_global_set_native(vm, "canvas_draw_image",   fn_canvas_draw_image);
    vm_global_set_native(vm, "canvas_copy",         fn_canvas_copy);
    vm_global_set_native(vm, "canvas_copy_into",    fn_canvas_copy_into);
    vm_global_set_native(vm, "canvas_convert",      fn_canvas_convert);
    vm_global_set_native(vm, "canvas_blur",         fn_canvas_blur);
    vm_global_set_native(vm, "canvas_grade",        fn_canvas_grade);
    vm_global_set_native(vm, "canvas_grain",        fn_canvas_grain);
    vm_global_set_native(vm, "canvas_vignette",     fn_canvas_vignette);
    vm_global_set_native(vm, "canvas_font_load",    fn_canvas_font_load);
    vm_global_set_native(vm, "canvas_font_free",    fn_canvas_font_free);
    vm_global_set_native(vm, "canvas_text",         fn_canvas_text);
    vm_global_set_native(vm, "canvas_text_width",   fn_canvas_text_width);
    vm_global_set_native(vm, "canvas_font_metrics", fn_canvas_font_metrics);
}
