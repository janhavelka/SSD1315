# SSD1315 functional bug audit

2026-12-25 · [`main` at `a3c32c2afab1`](https://github.com/janhavelka/SSD1315/commit/a3c32c2afab163018847fbd9cdd2f2d8248a9796)

**1 finding reviewed · 1 confirmed (low) · 0 rejected**

## 1. Filled circles with radii 1–3 leave the leftmost pixel unchanged

**Open · Low** — Reproduced on 2026-12-27 at [`6a65af6`](https://github.com/janhavelka/SSD1315/commit/6a65af640cd366374d1c5d2a47781e02ef20b764).
When the point `(cx - r, cy)` is in the active framebuffer, drawing on a
clear background leaves a one-pixel gap and erasing on a filled background
leaves one pixel set. The host probe made zero transport calls. Physical
display behavior was not measured.

### Reproduction

Set `Config::i2cWrite` to a callback returning `TransportResult::Ok()` and
check that `attach()` succeeds with the default 128×64 geometry. For each
radius, call `clear()` then `fillCircle(10, 10, r, true)`. Repeat with
`fill()` then `fillCircle(10, 10, r, false)`. Read the left and right
pixels at `(10 - r, 10)` and `(10 + r, 10)` with `getPixel()`.
Both pixels should match the requested state.

| Radius | Draw, left / right | Erase, left / right | Verdict |
| --- | --- | --- | --- |
| 1 | 0 / 1 | 1 / 0 | Left unchanged |
| 2 | 0 / 1 | 1 / 0 | Left unchanged |
| 3 | 0 / 1 | 1 / 0 | Left unchanged |
| 4 | 1 / 1 | 0 / 0 | Control passed |

The C++17 host probe also compared raw framebuffer bits with `getPixel()`
and checked both axes of symmetry at (64, 32) for radii 0–31 and at (10, 3)
in the first one-page window for radii 0–3. Only the left/right pair on the
center row differed at radii 1–3. The center, top, bottom and right pixels
matched the requested state. The separate `drawCircle()` outline passed
all four cardinal checks.

### Cause and recommended fix

In [`fillCircle()`](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/src/SSD1315.cpp#L3188-L3205),
the first iteration has `x = r` and `y = 0`. The guard skips both reflected
spans. Only `cx - y` duplicates the center column. The skipped `cx - x`
span is the leftmost pixel. The first update sets `err = 3`, so
`2 * (err - x) + 1 > 0` decrements `x` immediately for radii 1–3.
For larger radii the next iteration still has `x = r` and covers that pixel.
Radius zero uses [a separate path](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/src/SSD1315.cpp#L3153-L3158).

Move the `cx - x` span outside the `y != 0` guard. Keep the guard on
`cx - y` and correct the comment about duplicate columns.

**Regression coverage** — All 157 native tests passed on `6a65af6`.
The [extreme-coordinate test](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/test/native/test_basic.cpp#L2720-L2745)
and [buffer guard test](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/test/native/test_basic.cpp#L2789-L2871)
do not check this symmetry. A regression test should assert the center and
all four cardinal pixels for drawing and erasing at radii 1–4, then compare
mirrored pixel pairs.

## Original review and evidence

The [original audit and source links](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/docs/functional-audit-2026-12-25.md#original-review-and-evidence)
cover framebuffer geometry, dirty pages, page iteration, transport adapters,
lifecycle, flush budgets, control invalidation and scrolling. The December 25
probe reproduced the gap at radius 1. The December 26 recheck at `07f889d`
narrowed the affected range to radii 1–3. The [public contract](https://github.com/janhavelka/SSD1315/blob/6a65af640cd366374d1c5d2a47781e02ef20b764/include/ssd1315/SSD1315.h#L1057-L1066)
and driver source were unchanged across all three checks.
