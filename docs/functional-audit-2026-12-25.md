# SSD1315 functional bug audit

2026-12-25 · [`main` at `a3c32c2afab1`](https://github.com/janhavelka/SSD1315/commit/a3c32c2afab163018847fbd9cdd2f2d8248a9796)

**1 open finding** · 1 low

Rechecked 2026-12-26 against `07f889d`. A fresh C++17 host probe drew unclipped circles centered at (30,30). The left cardinal pixel was clear for radii 1 through 3. Both horizontal extremes were set for every radius from 4 through 16.

## Original review and evidence

Framebuffer drawing and clipped geometry, dirty-page tracking, page-buffer iteration, transport adapters, cooperative and blocking lifecycle, flush budgets, control-state invalidation, and scroll transitions.

Reviewed source, public contracts, controller reference, workflow and native test coverage. Compiled a C++17 probe with the unmodified SSD1315.cpp and a terminal success transport callback. fillCircle(10,10,1) reported left=0, right=1, center=1, top=1, bottom=1. The radius-4 control reported all five points set. Physical display behavior was not measured.

The native Unity test binary passed all 157 tests with none ignored. It was built directly from the driver and test sources with MinGW GCC 15.1 on Windows. The first run outside the checkout could not find two repository files. Running the same binary from the project root resolved both file checks.

[`src/SSD1315.cpp:658-795`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L658-L795) · [`src/SSD1315.cpp:819-1077`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L819-L1077) · [`src/SSD1315.cpp:1128-1509`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L1128-L1509) · [`src/SSD1315.cpp:1530-1699`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L1530-L1699) · [`src/SSD1315.cpp:1828-1948`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L1828-L1948) · [`src/SSD1315.cpp:2018-2357`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L2018-L2357) · [`src/SSD1315.cpp:2427-2527`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L2427-L2527) · [`src/SSD1315.cpp:2606-2832`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L2606-L2832) · [`src/SSD1315.cpp:2888-3423`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L2888-L3423) · [`src/SSD1315.cpp:3477-3618`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L3477-L3618) · [`examples/common/I2cTransport.h:50-90`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/examples/common/I2cTransport.h#L50-L90) · [`examples/common/IdfI2cTransport.cpp:113-159`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/examples/common/IdfI2cTransport.cpp#L113-L159)

## 1. Filled circles with radii 1 to 3 omit their leftmost pixel

**Low** · The missing pixel affects the symmetry of small shapes in the framebuffer.

[`src/SSD1315.cpp:3188-3205`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/src/SSD1315.cpp#L3188-L3205) · [`include/ssd1315/SSD1315.h:1057-1066`](https://github.com/janhavelka/SSD1315/blob/a3c32c2afab163018847fbd9cdd2f2d8248a9796/include/ssd1315/SSD1315.h#L1057-L1066)

**Reproduction** Attach a default framebuffer, clear it, call fillCircle(10,10,1,true), then read pixels at (9,10) and (11,10).

**Observed behavior** The left cardinal pixel stays clear while the right cardinal pixel is set, producing an asymmetric filled circle. At y=0 the code skips both reflected spans, although cx-x is a distinct column. For radii 1 through 3 the first update decrements `x`, so later iterations cannot fill the omitted extreme.

**Recommended fix** Always emit the distinct span at cx-x. Deduplicate only coincident coordinates, such as the two central spans when y=0.

**Regression test** Add literal framebuffer assertions for all four cardinal pixels and the center of filled circles with radii 1 through 4, plus symmetry checks for both drawing and erasing.
