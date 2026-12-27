# SSD1315 HIL Runbook

Use this runbook to produce repeatable serial logs, visual evidence and target
records for the [hardware ledger](SSD1315_HARDWARE_VALIDATION.md).

The shipped Arduino and ESP-IDF CLIs are bring-up diagnostics. A production
shared-bus qualification must additionally exercise the application's sole bus
owner, operation identity/deadline/cancellation path, and single-attempt
transport adapter.

## Operator Flow

1. Confirm the branch, commit hash, and clean worktree.
2. Copy the preflight record (Section 1) and the per-target evidence form
   (appendix) into the run notes and fill the pre-run target fields.
3. Build both supported targets.
4. Flash only the firmware target that matches the connected board.
5. Optionally open a serial monitor and run `version`, `help`, and `cfg`, then
   close the monitor so the runner can own the serial port.
6. Run `python tools/run_ssd1315_hil.py --dry-run --mode functional`.
7. Run the real HIL sequence with the target serial port. Use
   `--interactive-visual` when the operator can enter observations during the
   run.
8. Capture photos or video at the operator-check commands.
9. Add the dated setup, artifact identifiers, outcomes and limitations to the
   ledger. Keep raw logs, operator notes and media with the artifacts.

## 1. Preflight Record

Fill the pre-run fields before flashing or running commands. Use `unknown`
rather than guessing. Fill generated log, photo, and logic-analyzer paths after
the run.

| Field | Value |
| --- | --- |
| Operator |  |
| Date/time |  |
| Branch |  |
| Commit hash |  |
| Firmware framework | Arduino PlatformIO / ESP-IDF |
| Firmware build target |  |
| Platform/framework package versions |  |
| Serial port |  |
| Baud rate | 115200 |
| MCU board |  |
| Runtime MCU model/revision |  |
| Runtime flash / PSRAM bytes |  |
| Panel module model |  |
| Controller marking, if visible |  |
| Resolution |  |
| 7-bit I2C address | `0x3C` / `0x3D` / unknown |
| Supply voltage |  |
| Pull-up values |  |
| Reset pin connected | yes / no / unknown |
| Bus speed |  |
| Configured `maxWriteBytes` |  |
| Operation mode | cooperative owner API / blocking compatibility CLI |
| Charge-pump / VCC mode | internal / external / unknown |
| IREF mode | internal / external resistor / unknown |
| Configured panel profile |  |
| Log directory |  |
| Photo/video directory |  |
| Logic analyzer capture path |  |

Record the exact commit with:

```bash
git branch --show-current
git rev-parse HEAD
git status --short
```

The worktree should be clean before creating hardware evidence. If it is dirty,
record the diff or stop and rebuild from a clean commit.

## 2. Build And Flash

### Arduino PlatformIO

Build both supported Arduino targets before selecting the board to flash:

```powershell
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
```

For the current repository pin, record pioarduino `55.03.311`,
Arduino-ESP32 `3.3.11`, ESP-IDF libraries `5.5.5`, and the tool versions from
the build dependency graph. The `esp32s3dev` environment is the exact
`esp32-s3-devkitc1-n16r8` definition. Do not substitute a generic 4 MB S3
definition or manually copy flash/PSRAM flags from a different board.

Choose **one** upload command for the connected board. Replace
`<serial-port>` with the verified port before running it.

```powershell
.\scripts\pio.cmd run -e esp32s3dev --target upload --upload-port <serial-port>
.\scripts\pio.cmd run -e esp32s2dev --target upload --upload-port <serial-port>
```

Manual monitor command:

```powershell
.\scripts\pio.cmd device monitor --port <serial-port> --baud 115200
```

### ESP-IDF

Use an activated native ESP-IDF environment. CI covers ESP32-S2/S3 on IDF
v5.3.5 and v5.5.5; Arduino's bundled IDF libraries do not validate this example.
Build both targets, using clean build state when changing target or SDK:

```bash
idf.py -C examples/espidf_basic set-target esp32s3
idf.py -C examples/espidf_basic build
idf.py -C examples/espidf_basic fullclean
idf.py -C examples/espidf_basic set-target esp32s2
idf.py -C examples/espidf_basic build
```

The sequence above leaves ESP32-S2 selected. Before flashing, select and build
the target matching the connected board (`esp32s2` or `esp32s3`), then flash it:

```bash
idf.py -C examples/espidf_basic set-target <target>
idf.py -C examples/espidf_basic build
idf.py -C examples/espidf_basic -p <serial-port> flash monitor
```

## 3. Serial Runner

Preview the command sequence without opening a serial port:

```bash
python tools/run_ssd1315_hil.py --dry-run --mode functional
```

Run a quick serial smoke test and capture logs:

```bash
python tools/run_ssd1315_hil.py --mode smoke --port <serial-port> --baud 115200 --out hil_logs --expect-address 0x3C --serial-only
```

Run the full functional sequence with operator visual prompts:

```bash
python tools/run_ssd1315_hil.py --mode functional --port <serial-port> --baud 115200 --out hil_logs --interactive-visual
```

Additional modes:

```bash
python tools/run_ssd1315_hil.py --mode retention --port <serial-port> --baud 115200 --out hil_logs --interactive-visual
python tools/run_ssd1315_hil.py --mode soak --port <serial-port> --baud 115200 --out hil_logs --soak-ops 1000
python tools/run_ssd1315_hil.py --mode soak --port <serial-port> --baud 115200 \
  --out hil_logs --soak-ops 500 --soak-duration-hours 1 \
  --soak-read-retries 4 --serial-only
python tools/run_ssd1315_hil.py --mode all --port <serial-port> --baud 115200 --out hil_logs --interactive-visual --soak-ops 1000
python tools/run_ssd1315_hil.py --mode arduino-extended --port <serial-port> --baud 115200 --out hil_logs --serial-only
python tools/run_ssd1315_hil.py --mode benchmark --port <serial-port> --baud 115200 --out hil_logs --soak-ops 1000 --serial-only
```

One-hour unattended Arduino serial soak with strict target metadata, after
recording the exact target in the preflight record:

```bash
python tools/run_ssd1315_hil.py --mode soak --port <serial-port> --baud 115200 \
  --out hil_logs --expect-address <0x3C-or-0x3D> --expect-width 128 \
  --expect-height 64 --expect-controller SSD1315 \
  --expect-panel-profile <configured-profile> --expect-commit <short-commit> \
  --expect-chip-model <chip> --expect-arduino-core <version> \
  --expect-esp-idf <version> --expect-flash-bytes <bytes> \
  --expect-psram-bytes <bytes> \
  --operator <operator> --board <exact-board> --panel <exact-panel> \
  --supply-voltage <measured-voltage> --pullups <values> \
  --reset-wired <yes-or-no> --bus-speed <speed> --strict --serial-only \
  --soak-ops 500 --soak-duration-hours 1 --soak-read-retries 4
```

`--strict` checks that the seven operator and setup fields in this command
are supplied for a live run. It does not validate their accuracy. If the
setup is unknown, record `unknown`, omit `--strict` and treat the run as
partial serial evidence.

Record the full source SHA separately. The PlatformIO build embeds
`git rev-parse --short HEAD`. Supply that value or a shorter prefix for
`--expect-commit`. The native IDF CMake example leaves the library's
commit metadata at `unknown` unless the build supplies it.

For the stock ESP-IDF CLI, omit `--expect-commit`, `--expect-arduino-core`, `--expect-chip-model`,
`--expect-flash-bytes`, and `--expect-psram-bytes`: that CLI does not emit those
identity fields. Record the physical board and memory configuration in the
preflight notes instead. `--expect-controller` checks the configured controller
profile printed by firmware; it cannot establish the physical controller's
identity.

Mode meanings:

- `smoke` checks version, telemetry, scan/probe, a clean initial configuration,
  selftest and a final configuration report. The last report permits pending
  updates from selftest.
- `functional`: the executable command sequence below.
- `retention`: clear/display-off/display-on prompts to distinguish live GDDRAM
  state from OLED image retention or panel aging.
- `soak`: bounded mixed stress using alternating content. Duration-based soak
  finishes the current cycle, including final `clear` and clean `cfg`, before
  exiting after the requested deadline. Its PASS verdict also requires measured
  soak elapsed time to meet the target and monotonic uptime/loop-heartbeat with
  no reset-reason transition in sampled telemetry. `--soak-read-retries N`
  permits at most `N` recorded same-handle retries of the idempotent `version`,
  `telemetry`, or `cfg` reads after missing or truncated host serial output. It
  does not close/reopen the active port or retry mutating/display commands,
  stress work, host serial exceptions, or explicit device/I2C failures, and the
  duration deadline is not renewed. `--soak-read-retry-delay-s` independently
  controls the bounded delay between those reads; it defaults to one second.
  Already observed unhealthy state, malformed/repeated critical fields,
  terminal errors and identity mismatches stay terminal even if the response
  tail timed out. A later healthy read cannot replace that failure evidence.
  Any reset remains a failing telemetry regression. Firmware identity and
  initial config run once; only the bounded `soakstep`/telemetry/clear body
  repeats, followed by final clean config. Each `soakstep` batch must emit one
  compact operation-count and driver-health record. A missing compact record,
  unhealthy driver delta/state, short duration, or missing final cleanup makes
  the runner exit nonzero. Any timeout that remains after the permitted
  read-only retry is terminal, even when partial text was received, because
  continuing would make a late response indistinguishable from the next
  transaction.
- `benchmark`: Arduino-only timed flush/draw throughput batches for comparing
  builds and bus settings. Scaled by `--soak-ops`; includes `flushstress` and
  `burst`, which the native ESP-IDF CLI does not implement.
- `all`: smoke, functional, retention, and soak in one logged run. It does
  NOT include `benchmark` or `arduino-extended`; run those separately when
  full command coverage is required.
- `arduino-extended`: Arduino-only diagnostics, display controls, graphics
  primitives, partial flush, page iteration, and
  software reset. It excludes raw controller `cmd*` passthrough and is not an
  ESP-IDF parity plan.

Runner options not shown in the examples above:

| Option | Default | Meaning |
| --- | --- | --- |
| `--timeout` (alias `--command-timeout-s`) | `8.0` | Base per-command timeout in seconds. |
| `--startup-wait` | `1.0` | Seconds to wait after opening the serial port before sending the first command. |
| `--require-startup` | off | Require the complete original example startup and healthy initialization before commands; use `--startup-wait 0` with externally coordinated reset/capture. |
| `--idle-gap` | `0.35` | Serial silence required after a complete command-specific response; silence alone cannot complete a partial response. |
| `--soak-duration-s` | `0` | Duration-soak deadline in seconds for `--mode soak` only; positive `--soak-duration-hours` overrides it. `all` runs one soak cycle. |
| `--soak-max-cycles` | `0` | Additional cap on duration-soak cycles; `0` means deadline only. |
| `--reconnect-attempts` | `0` | Bounded serial-open retry count before the run starts. |
| `--reconnect-delay-s` | `1.0` | Delay in seconds between serial-open retries. |
| `--continue-on-fail` | off | Continue collecting after FAIL, REVIEW or timeout; those results still prevent a passing verdict. Default behavior stops at the first unrecovered case. |
| `--no-risky-visuals` | off | Skip entries marked `[OLED-risky]` in the dry run. Other commands, including self-tests, may still change the display. |
| `--verbose` | off | Echo command responses to stdout while still writing the transcript. |
| `--parser-self-test` | off | Run the bounded parser/classifier self-tests and exit without opening a serial port. |

On normal completion, the runner creates a timestamped directory such as
`hil_logs/ssd1315_YYYYMMDD_HHMMSS/` containing:

- `serial_transcript.txt`: serial chunks written and flushed as received, so
  interrupted runs retain the captured prefix.
- `summary.md`: command summary, host branch/commit metadata, and verdicts.
- `results.json`: machine-readable command results and parsed fields, including
  uptime, loop heartbeat, reset reason, free heap, and minimum free heap when
  the target firmware supports the `telemetry` command.
- `results.csv`: spreadsheet-friendly command table.
- `metadata.json`: host, operator, target, and command-line metadata.
- `operator_visual_checklist.md`: visual checkpoints and operator notes.
- `hardware_matrix_fragment.md`: rows that can be pasted into the validation
  matrix.
- `parsed_version.json`, `parsed_cfg_initial.json`, `parsed_cfg_final.json`,
  `health_delta.json` (initial/final telemetry, deltas, and trend findings),
  `failure_analysis.md`, `command_plan.json`, and `run_stats.json` (run
  timing plus read-retry and serial-interruption statistics).

`metadata.json` and `run_stats.json` also record the read-retry attempt count
and each serial interruption, including cycle, command, wait reason, elapsed
time, and the partial clean excerpt. A retry attempt is visible evidence even
when the eventual command result fails.

An initial serial-open failure or abnormal host-process termination may leave
only a partial directory/transcript. Record it as a failed attempt; it is not
finalized evidence. A rerun uses a new directory and never overwrites it.

The runner never flashes firmware and never overwrites an existing log
directory. If `pyserial` is missing, install it with:

```bash
python -m pip install pyserial
```

The runner deasserts DTR/RTS before opening the port and does not reset or flash
the target. To capture startup, arrange the board reset externally while the
runner is listening. Arduino readiness is printed only after initialization
and the initial framebuffer flush succeed; a failed initial flush leaves the
diagnostic CLI available but fails startup validation.

Each response needs command-specific completion followed by the quiet interval.
A stale prompt or silence cannot complete a partial response. Unknown commands,
crashes, serial exceptions and the 256 KiB response-capture limit are failures.
Expected scan addresses are accepted only from scanner grid rows, not the
human-readable common-address footer. This is
intentional because the ESP-IDF CLI prints a `>` prompt while the Arduino CLI
logs command responses without a prompt.

Both `cfg` and `settings` must explicitly report valid, unrepeated values for
`initialized`, `dirty`, `flush` (or `flushing`), `controlDirty`, and `scrollActive`.
Missing, malformed, or repeated state fields fail the run. A clean-state check
requires initialization, no dirty pages, no active flush, known control state,
and inactive scroll. Intermediate checks may allow those states to be dirty,
but still require all five fields.

Stress results require explicit success and failure counters; successful work
must match the requested count. Incomplete counters require review. A terminal
command error, including `TIMEOUT`, fails even if an earlier status was OK;
timeout settings and historical `Last error: TIMEOUT` are not terminal statuses.
Arduino probe/recover also require their complete before/after health records;
native IDF uses its single `Status: OK` record. Telemetry and identity reads
require their full supported output, while malformed or repeated diagnostic
records prevent PASS. `--continue-on-fail` collects more evidence without
changing the verdict of a failed or incomplete response.
Status codes and counter values must finish arriving before establishing
completion.

The runner's exit code reflects serial checks and, for `soak` and `all`,
soak completion. A failed visual observation can still accompany exit code
zero. Check `visual_pass` in `results.json` and review the operator notes.
`visual_complete` and `retention_isolation_complete` report whether the
observations were recorded, including failures. Visual rows default to
`OPERATOR_REQUIRED`. With `--serial-only` they are `SKIPPED_SERIAL_ONLY`,
even if `--interactive-visual` is also present.
The runner always reports `field_ready_claim_allowed: false`; even a complete
serial/visual run does not establish qualification. Review the hardware ledger's
serial, visual, fault/recovery, reset, cooperative-owner and soak evidence before
making a broader hardware claim. Q1 remains open until that evidence is complete.

## 4. HIL Command Sequence

The runner and per-command result form use this executable sequence:

```text
version
telemetry
scan
probe
cfg
selftest
pattern checker
clear
fill
invert 1
invert 0
contrast 1
contrast 127
contrast 255
contrast 127
clear
rect 4 8 20 12
line 4 8 42 30
flipx 1
cfg
flipx 0
cfg
flipy 1
flipy 0
scrollh right 0 7
scrollv left 0 7 1
scroll stop
flush
display off
display on
recover
stress 100
stress_mix 100
monitor 1000
monitor 0
telemetry
contrast 127
clear
cfg
```

Do not use `contrast 0`; the driver rejects it by contract. `probe` is ACK-only
and does not identify SSD1315 silicon. `recover` is software-only and does not
toggle `RES#`.

`selftest` provides serial/software evidence only. It may alter the display
state, but its PASS output does not prove visual correctness.

The rectangle and diagonal line form an asymmetric orientation reference. Both
CLIs wait for the framebuffer rewrite before reporting a successful `flipx`;
record the mirrored image only after that status. The immediately following
`cfg` must show no dirty pages or active flush. Verify both axes against the
original reference, exercise scrolling, then stop and explicitly flush to
restore the GDDRAM baseline before display off/on. Confirm that wake preserves
the restored reference. Recover follows wake so the runner does not
admit a new scroll operation during the display-on guard.
Full-on content cannot demonstrate mirroring.

Pass the versions printed by the firmware. The runner ignores an initial
`v` in version strings but compares the rest, including any SDK suffix.
For example, the July 31 Arduino run reported the following values.

```text
--expect-chip-model ESP32-S3 --expect-arduino-core 3.3.11
--expect-esp-idf 5.5.5+sha.b774170ff46 --expect-flash-bytes 16777216
--expect-psram-bytes 8388608
```

The parser checks identity responses for both `version` and Arduino's `ver`
alias. A missing or mismatched requested identity field fails serial
classification; supply only expectations that the selected firmware emits.

## 5. Per-Command Result Table

Complete this table in the run notes for each HIL run, alongside the appendix
evidence form.

| Command | Expected serial result | Observed serial result | Expected visual result | Observed visual result | Pass/Fail | Evidence ID | Notes |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `version` | Build/version/config context prints |  | N/A | N/A |  |  |  |
| `telemetry` | Uptime, loop heartbeat, reset reason, free heap, and minimum free heap print |  | N/A | N/A |  |  |  |
| `scan` | Expected address visible |  | N/A | N/A |  |  |  |
| `probe` | NOP write acknowledged, identity unknown |  | N/A | N/A |  |  |  |
| `cfg` | Address/profile/dirty/flush state prints |  | N/A | N/A |  |  |  |
| `selftest` | Serial checks complete without failure |  | N/A; software/serial evidence only | N/A |  |  |  |
| `pattern checker` | Command reports OK or no error |  | Checkerboard visible and aligned |  |  |  |  |
| `clear` | Command reports OK or no error |  | Panel fully blank |  |  |  |  |
| `fill` | Command reports OK or no error |  | Panel fully lit briefly |  |  |  |  |
| `invert 1` | Command reports OK |  | Inversion enabled |  |  |  |  |
| `invert 0` | Command reports OK |  | Inversion disabled |  |  |  |  |
| `contrast 1` | Command reports OK |  | Panel visibly dims |  |  |  |  |
| `contrast 127` | Command reports OK |  | Mid-level brightness restored |  |  |  |  |
| `contrast 255` | Command reports OK |  | Panel visibly brightens briefly |  |  |  |  |
| `rect 4 8 20 12` | Draw and flush report OK |  | Rectangle near upper left |  |  |  |  |
| `line 4 8 42 30` | Draw and flush report OK |  | Diagonal extends from the rectangle toward the lower right |  |  |  |  |
| `flipx 1` | Rewrite reports OK; following cfg is clean |  | Asymmetric reference mirrors horizontally |  |  |  |  |
| `flipx 0` | Rewrite reports OK; following cfg is clean |  | Asymmetric reference returns to its original orientation |  |  |  |  |
| `flipy 1` | Command reports OK |  | Vertical orientation changes |  |  |  |  |
| `flipy 0` | Command reports OK |  | Vertical orientation restores |  |  |  |  |
| `scrollh right 0 7` | Command reports OK |  | Content scrolls right over pages 0..7 |  |  |  |  |
| `scrollv left 0 7 1` | Command reports OK |  | Content scrolls left with vertical offset |  |  |  |  |
| `scroll stop` | Command reports OK |  | Motion stops |  |  |  |  |
| `flush` | Full rewrite reports OK |  | Asymmetric reference restored after scroll |  |  |  |  |
| `display off` | Command reports OK |  | Panel turns off |  |  |  |  |
| `display on` | Command reports OK without STATE_ERROR |  | Asymmetric reference reappears unchanged |  |  |  |  |
| `recover` | Command succeeds, record any error as a failure |  | Display usable after redraw/flush |  |  |  |  |
| `stress 100` | Bounded stress completes |  | No stuck all-on static image |  |  |  |  |
| `stress_mix 100` | Bounded mixed stress completes |  | No tearing or stale-page artifacts |  |  |  |  |
| `monitor 1000` | Monitor enables at bounded interval |  | N/A | N/A |  |  |  |
| `monitor 0` | Monitor disables |  | N/A | N/A |  |  |  |
| post-monitor `telemetry` | Uptime, loop heartbeat, reset reason, free heap, and minimum free heap print |  | N/A | N/A |  |  |  |
| final `contrast 127` | Command reports OK |  | Mid-level brightness restored |  |  |  |  |
| final `clear` | Command reports OK |  | Panel fully blank |  |  |  |  |
| final `cfg` | Initialized, clean framebuffer and controls, no active flush or scroll |  | N/A | N/A |  |  |  |

## 6. Visual Acceptance Criteria

- Checkerboard is visible, aligned to the active columns/pages, and not shifted.
- Clear is fully blank.
- Fill is fully lit but not left static longer than needed.
- Invert toggles the visible pixels without modifying framebuffer content.
- Contrast visibly changes at `1`, `127`, and `255`; `0` is not sent.
- `flipx` and `flipy` change orientation as expected and restore at `0`.
- Scroll direction and bounds match command names.
- After `scroll stop`, redraw/flush before judging framebuffer alignment.
- `recover` returns the display to a usable state after redraw/flush.
- There is no obvious torn page addressing, column offset, mirrored surprise, or
  partially stale data.

## 7. Fault And Recovery Criteria

Run these only when safe for the board and panel.

- Missing display: power down or disconnect only if safe, then run `probe` and
  `selftest`. Expected result is a precise failure status, not a false pass or
  hang.
- Unplug/replug: avoid hotplug unless the fixture is designed for it. Record
  whether `recover` restores the display after replug and redraw/flush.
- Reset pin: run only if `RES#` is wired to application-owned fixture code.
  Record pulse timing, then run `recover` or `begin`, redraw, and flush.
- Forced failure: if transport fault injection is available, record whether
  `controlStateDirty()` is exposed by `cfg` after the failure and cleared only
  by successful recover/resync.
- Soak: use moving or alternating content. Prefer the duration runner in
  Section 3; it uses the compact `soakstep` result contract. For a bounded
  manual spot check, use:

```text
stress 1000
stress_mix 500
contrast 127
clear
cfg
```

Record duration, I2C errors, visual artifacts, reset/reconnect events, final
dirty/control state, and whether high-contrast static images were avoided.

## 8. Clear/Ghosting Isolation

Use this sequence if `clear` appears to leave stale content, `fill` followed by
`clear` does not look blank, or a demo shows old content underneath. Capture
photos or video before and after `display off`.

Preferred runner form:

```bash
python tools/run_ssd1315_hil.py --mode retention --port <serial-port> --baud 115200 --out hil_logs --interactive-visual
```

```text
version
cfg
recover
scroll stop
invert 0
allon 0
clear
fill
clear
pattern checker
clear
demo 1
clear
cfg
clear
contrast 1
clear
contrast 127
clear
fill
clear
display off
display on
recover
clear
cfg
```

Interpretation:

- If an image persists after `display off`, record the appearance and
  lighting. Verify the panel actually turned off before attributing the
  image to retention or damage. Serial success alone cannot establish that.
- If old content disappears while `display off` is active but returns after
  `display on` before any new draw/flush, power-cycle safely and record whether
  the artifact persists before drawing.
- If a second panel clears correctly with the same firmware, the original panel
  is suspect.
- If multiple panels show the same stale pixels, capture the transcript,
  photos and bus trace. Check shared wiring, panel settings, address windows
  and flush payloads before assigning a cause.

Do not use this isolation sequence as proof of hardware validation by itself.
It is a diagnostic step for separating panel artifacts from GDDRAM or flush
behavior.

## 9. Evidence Capture

Required:

- `serial_transcript.txt`.
- `summary.md`.
- Photo or video of checkerboard, clear, fill, contrast levels, flip states, and
  scroll behavior.
- Completed per-command result table.
- Completed preflight record (Section 1) and appendix evidence form.

Recommended:

- Logic analyzer capture showing 7-bit address, I2C control bytes `0x00` and
  `0x40`, page/column addressing, and data payload shape.
- Photo of wiring and reset-pin connection.
- Notes for any skipped fault tests and why they were unsafe or unavailable.

## Appendix: Per-Target Evidence Form

Copy this form into the run notes for each physical target before running HIL.
Filling it does not by itself constitute hardware validation. Target identity
fields are the Section 1 preflight record; build, flash, and runner commands
are in Sections 2 and 3; the generated artifact list is in Section 3. Use
`unknown` for fields that are not known.

### Photo / Video Checklist

- [ ] Wiring overview, including power, SDA, SCL, and reset if connected.
- [ ] `pattern checker`: checkerboard visible and aligned.
- [ ] `clear`: panel fully blank.
- [ ] `fill`: panel fully lit briefly, not left static.
- [ ] `invert 1` and `invert 0`: inversion toggles and restores.
- [ ] `contrast 1`, `contrast 127`, `contrast 255`: brightness changes.
- [ ] `flipx 1` and `flipx 0`: horizontal orientation changes and restores.
- [ ] `flipy 1` and `flipy 0`: vertical orientation changes and restores.
- [ ] `scrollh right 0 7`: content scrolls right.
- [ ] `scrollv left 0 7 1`: content scrolls left with vertical offset.
- [ ] `scroll stop`: motion stops.
- [ ] `recover`: display usable after redraw/flush.

### Logic Analyzer Checklist

Use when available. Leave unchecked if not captured.

- [ ] 7-bit address is `0x3C` or `0x3D`.
- [ ] Command control byte `0x00` appears on command streams.
- [ ] Data control byte `0x40` appears on GDDRAM data streams.
- [ ] Page and column address commands match expected 128x64 layout.
- [ ] Full-frame or representative partial flush payload is visible.
- [ ] Scroll setup command sequence is captured.
- [ ] NACK/missing-display behavior is captured, if safely tested.

### Evidence Paths

| Evidence | Path / ID |
| --- | --- |
| HIL log directory (contains the Section 3 artifacts) |  |
| Photos/video |  |
| Logic analyzer capture |  |
| Operator notes |  |
