#ifndef KOSH_CANVAS_LIB_H
#define KOSH_CANVAS_LIB_H
/*
 * canvas_lib — anti-aliased 2D drawing, alpha compositing, image transforms,
 * post effects and TrueType text, on top of vision_* images.
 *
 * Works on the same image handles as vision_new / vision_load / vision_save, with
 * 1 (gray), 2 (gray+alpha), 3 (RGB) or 4 (RGBA) channels. Coordinates are
 * continuous: pixel (x, y) covers [x, x+1) x [y, y+1), so (0, 0) is the top-left
 * CORNER of the image. Colours are r, g, b (0..255) plus an optional alpha (0..255).
 * Drawing is "source over": on RGBA images the alpha channel is composited properly.
 *
 * Shapes (all anti-aliased)
 *   canvas_line(img, x0, y0, x1, y1, width, r, g, b [, a])
 *   canvas_polyline(img, points, width, r, g, b [, a [, closed]])       points = [[x, y], ...]
 *   canvas_bezier(img, x0, y0, c1x, c1y, c2x, c2y, x1, y1, width, r, g, b [, a])
 *   canvas_circle(img, cx, cy, radius, r, g, b [, a])                  filled
 *   canvas_ring(img, cx, cy, radius, width, r, g, b [, a])
 *   canvas_ellipse(img, cx, cy, rx, ry, r, g, b [, a])                 filled
 *   canvas_rect(img, x, y, w, h, r, g, b [, a])                        fractional edges are anti-aliased
 *   canvas_rrect(img, x, y, w, h, radius, r, g, b [, a])               rounded rectangle
 *   canvas_polygon(img, points, r, g, b [, a])                         filled, non-zero winding
 * Fills
 *   canvas_clear(img, r, g, b [, a])                                   set every pixel (no blending)
 *   canvas_gradient(img, x, y, w, h, [r,g,b(,a)], [r,g,b(,a)], angle_deg)   0 = left->right, 90 = top->bottom
 *   canvas_radial(img, cx, cy, radius, [inner colour], [outer colour])
 * Images
 *   canvas_blit(dst, src, x, y [, opacity])                            integer position, alpha aware
 *   canvas_draw_image(dst, src, x, y [, {scale, scale_x, scale_y, angle, opacity, pivot_x, pivot_y, flip_x}])
 *   canvas_copy(img) -> new image          canvas_copy_into(dst, src) -> bool (same size and channels)
 *   canvas_convert(img, channels) -> new image (e.g. RGB -> RGBA)
 * Effects (in place)
 *   canvas_blur(img, sigma)   canvas_grade(img, brightness, contrast, saturation [, gamma])
 *   canvas_grain(img, amount, seed)   canvas_vignette(img, strength [, power])
 * Text (TrueType / OpenType-CFF via stb_truetype; no complex-script shaping yet)
 *   canvas_font_load(path) -> font or nil     canvas_font_free(font)
 *   canvas_text(img, font, x, y, text, size, r, g, b [, a]) -> width   (y = baseline, UTF-8, "\n" supported)
 *   canvas_text_width(font, text, size)       canvas_font_metrics(font, size) -> {ascent, descent, line_height}
 */
#include "interpreter.h"
#include "vm.h"

void canvas_register_all_vm(VM *vm);

#endif
