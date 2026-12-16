# Canvas: anti-aliased drawing, compositing and text (v0.024.0)

`canvas_*` draws on the same image handles as `vision_new`, `vision_load` and `vision_save`
(1 = gray, 2 = gray + alpha, 3 = RGB, 4 = RGBA). Implemented in `src/canvas_lib.c`; text uses the vendored
`stb_truetype.h`.

* **Coordinates are continuous.** Pixel `(x, y)` covers `[x, x+1) x [y, y+1)`, so `(0, 0)` is the top-left
  *corner* of the image and a 1-pixel line on an integer coordinate straddles two rows at 50 % each.
  (The older `vision_draw_*` functions use pixel centres and no anti-aliasing; both sets keep working.)
* **Colours** are `r, g, b` (0..255) with an optional alpha (0..255). Drawing is *source over*: on an RGBA
  image the alpha channel is composited properly, on RGB/gray images the colour is mixed in.
* Invalid arguments print `Runtime error: ...` and the call does nothing; huge or non-finite numbers are
  rejected or clipped, never looped over (`tests/fuzz/fuzz_canvas.kh` checks this under ASan/UBSan).

## Shapes (all anti-aliased)
| Call | Notes |
|---|---|
| `canvas_line(img, x0, y0, x1, y1, width, r, g, b [, a])` | round caps |
| `canvas_polyline(img, points, width, r, g, b [, a [, closed]])` | `points = [[x, y], ...]`, round joins, no double-blending at joints |
| `canvas_bezier(img, x0, y0, c1x, c1y, c2x, c2y, x1, y1, width, r, g, b [, a])` | cubic |
| `canvas_circle(img, cx, cy, radius, r, g, b [, a])`, `canvas_ring(img, cx, cy, radius, width, r, g, b [, a])` | |
| `canvas_ellipse(img, cx, cy, rx, ry, r, g, b [, a])` | axis-aligned |
| `canvas_rect(img, x, y, w, h, r, g, b [, a])` | fractional edges are anti-aliased |
| `canvas_rrect(img, x, y, w, h, radius, r, g, b [, a])` | rounded rectangle (`radius = h / 2` gives a pill) |
| `canvas_polygon(img, points, r, g, b [, a])` | filled, non-zero winding, concave and self-intersecting shapes work |

## Fills
* `canvas_clear(img, r, g, b [, a])` sets every pixel (no blending).
* `canvas_gradient(img, x, y, w, h, [r,g,b(,a)], [r,g,b(,a)], angle_deg)`: `0` = left to right, `90` = top to bottom.
* `canvas_radial(img, cx, cy, radius, inner, outer)`: colours are arrays; an outer alpha of `0` makes a glow.

## Images
* `canvas_blit(dst, src, x, y [, opacity])`: integer position, clipped, alpha aware.
* `canvas_draw_image(dst, src, x, y [, opts])`: `(x, y)` is where the pivot lands. Options: `scale`, `scale_x`,
  `scale_y`, `angle` (degrees, clockwise), `opacity`, `pivot_x`, `pivot_y` (source pixels, default centre),
  `flip_x`. Bilinear sampling with a crisp anti-aliased outline. Shrinking by more than ~2x aliases: pre-shrink.
* `canvas_copy(img)`, `canvas_copy_into(dst, src)` (same size and channels; use it to reuse a background each
  frame), `canvas_convert(img, channels)` (for example RGB to RGBA).

## Effects (in place)
* `canvas_blur(img, sigma)`: Gaussian approximation (3 box passes), alpha is premultiplied so RGBA edges stay clean.
* `canvas_grade(img, brightness, contrast, saturation [, gamma])`: `0, 1, 1, 1` is the identity.
* `canvas_grain(img, amount, seed)`: film grain, reproducible per seed (use the frame number).
* `canvas_vignette(img, strength [, power])`.

## Text
```
let font = canvas_font_load("C:/Windows/Fonts/segoeui.ttf")      # nil if the file is missing or not a font
canvas_text(img, font, x, y, "Héllo Ж €\nsecond line", 32, 255, 255, 255)   # y = baseline; returns the width
let w = canvas_text_width(font, "Héllo", 32)
let m = canvas_font_metrics(font, 32)     # {ascent, descent, line_height}
canvas_font_free(font)
```
UTF-8 input, `\n` line breaks, sub-pixel positioning and `kern`-table kerning. Up to 16 fonts at once.
**Not supported yet:** complex-script shaping. Arabic-script text (Urdu) is drawn letter by letter in isolated
forms, so it will look wrong until a shaping step is added; OpenType `GPOS` kerning is also ignored.

## Performance (1920x1080 RGBA, one core)
clear 12 ms, full-frame gradient 31 ms, 200 thick lines 41 ms, rotated 800x800 sprite 41 ms, 100 text lines
14 ms, blur (sigma 8) 165 ms, grade 13 ms, grain 21 ms, vignette 15 ms.
