# 01 — Fix the missing left pixel in filled circles

Implement [functional audit finding 1](../functional-audit-2026-12-25.md)
in one pass. Deliver the driver correction, registered regression tests,
verification and documentation. Work from the current checkout. The reviewed
baseline is `f7b28362d859b8cae07cf7b6a8e6d1a343ead7fb` on `main`.

The only confirmed software defect in this review is in `fillCircle()`.
Keep archived findings closed unless fresh evidence contradicts them. Report
unrelated discoveries separately. Leave [Q1 hardware qualification](../SSD1315_HARDWARE_VALIDATION.md#remaining-qualification-gates)
open. This job requires no device access, upload, release or version change.

## Coordinate the work

1. Read the checkout's `AGENTS.md`, `CONTRIBUTING.md`, `docs/DOCUMENTATION.md`,
   the audit and `.github/workflows/ci.yml`. Before editing, fetch the remote,
   inspect `git status --short --branch`, the current commit and upstream
   divergence. Fast-forward only when safe. Stay on the existing branch and
   preserve unrelated changes. Do not stash, reset or create worktrees.
2. **Spawn two subagents** and give each the repository rules and scope.
   The test author owns only the relevant hunks in `test/native/test_basic.cpp`.
   The independent reviewer is read-only. Ask the reviewer to derive the
   expected raster and clipping behavior from the contract, check the proposed
   fix for side effects, then review the actual final diff. Have both report
   specific evidence and remaining doubts. If delegation is unavailable,
   disclose that and perform both checks yourself.
3. As lead, own all Git mutations, builds and test runs, the core edit and
   documentation. Coordinate the shared checkout so the test author finishes
   before you run the failing tests. Do not run competing PlatformIO builds.
   Verify each subagent's conclusions against the source yourself.

Run commands from the repository root. On Windows use only
`.\scripts\pio.cmd` for PlatformIO. If the wrapper cannot find the managed
installation, stop and report it. Never install another Core. On other
systems substitute the existing `pio` command.

## Reproduce before changing the driver

Inspect `include/ssd1315/SSD1315.h` for the public contract and
`src/SSD1315.cpp` for `fillCircle()`, `drawVLine()`, `_bufferRow()` and
`markDirty()`. Verify the live code still has the reported omission. If a
newer change already fixes it, establish that with the same tests and address
only remaining coverage or documentation gaps. Never reintroduce a bug to
produce a failing run.

Add focused Unity cases near `test_extreme_circle_coordinates_do_not_wrap_into_panel`
and register each with `RUN_TEST` in the same file. Leave the collection shim
`test/test_basic.cpp` alone. Reuse `FakeBus`, `makeConfig(bus)` and
`display.attach(cfg)`. Assert successful attachment and zero `bus.writeCalls`
throughout these drawing tests. No initialization sequence or flush is needed.

For each direction, establish a fresh background using `clear()` before
drawing with `true` and `fill()` before erasing with `false`. Call
`clearDirty()` after setting up the idle fixture so background initialization
cannot satisfy dirty-state assertions. Exercise these cases in both directions.

| Case | Required assertions |
| --- | --- |
| Full 128×64 buffer, center (10, 10), radii 1, 2, 3 and 4 | Check the center and all four cardinal pixels directly against the requested state. Compare left/right and top/bottom reflections throughout the bounding square. Radius 4 is the unaffected control. |
| Radius 1 at (10, 10) | Read the raw page-1 bytes at indices 137, 138 and 139. Expect `04 0E 04` in hex after drawing, and `FB F1 FB` after erasing. These literals catch a symmetric but incorrect result. |
| First window with `cfg.pageBufferPages = 1`, center (10, 3), radii 1–3 | Check the same cardinal points and symmetry using absolute coordinates in rows 0–7. Expect `getFlushStatus().dirtyPages == 0x01`. |
| Clipped full buffer, center (128, 10), radius 1 | Only (127, 10) is visible. Byte 255 must be `0x04` or `0xFB` respectively. All other bytes retain the background. Expect `getFlushStatus().dirtyPages == 0x02`. |
| Radius 0 and a negative radius at a visible center | Zero changes only the center. A negative radius leaves the entire buffer and clean dirty mask unchanged. Keep existing extreme-coordinate and guard tests intact. |

Use fixed-size fixtures and literal expectations. Do not duplicate the midpoint
algorithm as the test oracle. Run `.\scripts\pio.cmd test -e native` from the
repository root with only the new tests applied. Record the actual failure
and location. On the reviewed driver the radius-1 left byte stays `0x00`
when drawing and `0xFF` when erasing. Investigate unexpected failures before
editing production code. Do not commit a failing intermediate state.

## Correct the span guard

At the start of the loop, `x = r` and `y = 0`. The two expressions
`cx + y` and `cx - y` select the same center column. The span at `cx - x`
is distinct. The first update makes `err = 3` and immediately decrements
`x` for radii 1–3, so later iterations cannot repair the skipped pixel.

In `SSD1315::fillCircle()`, keep the `cx - y` span inside `if (y != 0)`.
Move the existing `cx - x` call just outside that guard, still inside
`while (x >= y)` and before `y++`. Preserve its widened coordinates,
`cy - y` origin and `2 * y + 1` height. Correct the misleading comment.
Use the existing clipped span helper and its normal dirty-page path.

Preserve radius handling, bounding-box rejection, midpoint updates, O(r)
cost, page-window mapping and `drawCircle()` behavior. Avoid special-casing
small radii, writing directly into framebuffer storage, adding allocations,
changing public headers or touching transport, flush or lifecycle logic.

## Verify and self-audit

Run the timing guard and native suite after the fix. Once the tests pass,
update the documentation as described below, then run the remaining checks
on the final diff. Have the reviewer include those edits in the final review.

```powershell
python tools/check_core_timing_guard.py
.\scripts\pio.cmd test -e native
python scripts/generate_version.py check
doxygen Doxyfile
git diff --check
```

Confirm every new case appears in the Unity output and the existing suite
still passes. The reviewed baseline had 157 tests. Use the actual current
count. Ask the independent reviewer to check the final patch, test registration,
raw byte expectations and whether a false positive could survive. Personally
trace the first two iterations at radii 3 and 4, the single visible clipped
pixel and the erase path. Check for narrowing before clipping, unintended
dirty pages, I²C calls, or unrelated edits. Resolve substantiated concerns,
rerun affected checks and review the staged diff yourself.

## Close the finding and deliver

- Add a concise user-facing entry under `[Unreleased]` → `Fixed` in
  `CHANGELOG.md` describing the draw and erase correction. Preserve the
  historical reproduction and actual verification evidence when closing
  finding 1. Follow the documentation map for retiring completed prompts
  and audits to Git history once their useful evidence is preserved.
  Remove no unrelated work and leave no broken links or stale open count.
- Keep the fix and tests together. After the relevant checks pass, stage
  only your own hunks, run `git diff --cached --check`, inspect
  `git diff --cached`, commit and push each completed chunk. Confirm
  synchronization with the upstream. Never force-push or bypass hooks.
  Follow the repository's attribution and CI rules. Reuse existing CI,
  verify the exact final commit when required and report unavailable checks.
- Return the cause, changed files, failing and passing test evidence,
  subagent findings and your own review, commit IDs, push status, and
  any remaining limitations. Distinguish host framebuffer verification
  from physical display validation. Do not claim a hardware pass.
