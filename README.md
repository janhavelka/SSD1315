# SSD1315 I2C OLED Display Driver

[![PlatformIO](https://img.shields.io/badge/PlatformIO-ESP32-orange)](https://platformio.org)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

SSD1315 OLED display driver for ESP32-S2 and ESP32-S3. The framework-neutral
core works with Arduino/PlatformIO and ESP-IDF through an application-owned
I2C write callback.

This library is for the I2C interface. The SPI and parallel interfaces of the
chip are not supported.

The only supported controller profile is SSD1315. It sends the SSD1315-specific
`SET_IREF` command. An ACK from `probe()` cannot identify the controller or
establish SSD1306 compatibility.

Quick Start covers Arduino bring-up. For native integration, see the
[ESP-IDF guide](docs/IDF_PORT.md). Shared-bus owners can start with
Timing and Operation Model below.

## Features

- **Owner-budgeted operations** - one cooperative state machine for initialize,
  flush, sleep, wake, resync, and shutdown
- **Partial updates** - dirty tracking with column-level granularity
- **Page buffer mode** - u8g2-style iteration; a one-page 128x64 buffer uses
  128 bytes instead of a 1,024-byte full frame
- **Hardware scroll** - horizontal and vertical scroll of any page and column
  range, and content scroll by single columns
- **Command access** - supported SSD1315 write-command constants, helpers, and
  raw write passthrough for the driver-supported command surface
- **Deterministic memory option** - use a caller-supplied framebuffer for
  production ownership; internal allocation remains a bring-up convenience
- **Robust error handling** - stable `Status`/`Err` contracts on primary
  fallible operations and retained error state for legacy iteration
- **Transport abstraction** - no Wire dependency; inject your own I2C callback
- **ESP-IDF component support** - root CMake metadata and a native `i2c_master` example

## Quick Start

This Arduino bring-up example uses bounded blocking `begin()` followed by a
cooperative legacy flush. For a shared bus, use the explicit start/poll/result
owner flow described below.

```cpp
#include <Arduino.h>
#include <Wire.h>
#include "SSD1315.h"

// One terminal callback result; OK confirms one complete I2C transaction.
static SSD1315::TransportResult mapWireError(uint8_t result) {
  switch (result) {
    case 0: return SSD1315::TransportResult::Ok();
    case 2: return SSD1315::TransportResult::NackAddress(result);
    case 3: return SSD1315::TransportResult::NackData(result);
    case 5: return SSD1315::TransportResult::Timeout(result);
    default: return SSD1315::TransportResult::BusError(result);
  }
}

SSD1315::TransportResult myI2cWrite(uint8_t addr, const uint8_t* data,
                                   size_t len, uint32_t timeoutMs, void* user) {
  TwoWire* wire = static_cast<TwoWire*>(user);
  if (wire == nullptr) {
    return SSD1315::TransportResult::BusError(-1);
  }
  if (data == nullptr || len == 0 || len > 128) {
    return SSD1315::TransportResult::BusError(-2);
  }
#if defined(ARDUINO_ARCH_ESP32)
  wire->setTimeOut(static_cast<uint16_t>(timeoutMs > 65535U ? 65535U : timeoutMs));
#endif
  wire->beginTransmission(addr);
  size_t written = wire->write(data, len);
  if (written != len) {
    (void)wire->endTransmission(true); // Close the transaction and release Wire's lock
    return SSD1315::TransportResult::BusError(static_cast<int32_t>(written));
  }
  uint8_t result = wire->endTransmission(true);
  return mapWireError(result);
}

uint32_t myNowMs(void*) {
  return millis();
}

void myCooperativeYield(void*) {
  yield();
}

SSD1315::SSD1315 display;
bool flushPending = false;

void setup() {
  Serial.begin(115200);
  if (!Wire.begin(8, 9, 400000)) {  // SDA, SCL, frequency
    Serial.println("I2C initialization failed");
    return;
  }
  Wire.setTimeOut(25);

  SSD1315::Config cfg;
  cfg.width = 128;
  cfg.height = 64;
  cfg.i2cAddress = 0x3C;
  cfg.i2cWrite = myI2cWrite;
  cfg.i2cUser = &Wire;
  cfg.maxWriteBytes = 128;  // Actual Wire transaction capacity, control included
  cfg.nowMs = myNowMs;
  cfg.cooperativeYield = myCooperativeYield;
  cfg.i2cTimeoutMs = 25;
  cfg.pageBufferPages = 8;  // Full buffer mode

  SSD1315::Status st = display.begin(cfg);
  if (!st.ok()) {
    Serial.printf("Error: %s\n", st.msg);
    return;
  }

  display.clear();
  display.drawText(0, 0, "Hello World!");
  st = display.requestFlush();
  if (!st.ok()) {
    Serial.printf("Flush admission failed: %s\n", st.msg);
    return;
  }
  flushPending = true;
}

void loop() {
  if (!flushPending) return;
  display.tick(millis());  // At most one flush instruction
  if (!display.isFlushing()) {
    flushPending = false;
    const SSD1315::Status st = display.getFlushStatus().lastError;
    if (!st.ok()) Serial.printf("Flush failed: %s\n", st.msg);
    // A retry, if wanted, must be explicitly admitted by the application.
  }
}
```

## Configuration Reference

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `controllerProfile` | enum | SSD1315 | Controller profile. Only SSD1315 is currently supported; includes SSD1315 `SET_IREF` |
| `width` | uint8_t | 128 | Display width in pixels (`1..128`); GDDRAM columns start at zero, with no column-offset setting |
| `height` | uint8_t | 64 | Display height in pixels (`16..64`, every multiple of 8) |
| `i2cAddress` | uint8_t | 0x3C | SSD1315 7-bit I2C address (`0x3C` or `0x3D`; do not pass 8-bit forms `0x78`/`0x7A`) |
| `i2cWrite` | function | nullptr | **Required.** I2C write callback |
| `i2cUser` | void* | nullptr | User context for callback |
| `maxWriteBytes` | uint16_t | 65 | Total callback write capacity, including the control byte (`4..129`) |
| `nowMs` | function | `nullptr` | Monotonic millisecond clock for blocking waits and health timestamps; required by blocking lifecycle waits for the display-on guard when `displayOnDelayMs > 0`. Cooperative progress uses the timestamp supplied to `pollOperation()` |
| `clockStepMs` | uint32_t | 1 | Step of the millisecond clock, `1..100` ms. Use 10 for a FreeRTOS tick count with 100 Hz. Every wait for the panel is rounded up to whole steps and gets one step more |
| `cooperativeYield` | function | `nullptr` | Optional yield hook for bounded wait helpers |
| `timeUser` | void* | `nullptr` | User context for `nowMs` / `cooperativeYield` |
| `pageBufferPages` | uint8_t | 8 | Pages in RAM buffer (1 to height/8) |
| `byteBudgetPerTick` | uint16_t | 128 | Max data bytes for one `tick()` data instruction; must be greater than zero |
| `i2cTimeoutMs` | uint32_t | 25 | Positive total transport-callback timeout in ms, including adapter-owned lock waiting; an operation or `waitFlush()` deadline may reduce it |
| `flushTimeoutMs` | uint32_t | 1000 | Total flush timeout in ms, including time between polls; `0` disables this bound |
| `displayOnDelayMs` | uint32_t | 100 | Post-`DISPLAY_ON` guard, plus one `clockStepMs`; values below 100 ms waive conservative tAF |
| `clearOnBegin` | bool | true | With a full buffer, true selects resync and wake. Otherwise `begin()` initializes the panel off. |
| `clearOnRecover` | bool | true | Deprecated compatibility storage; `recover()` always performs full resync and requires full-buffer mode |
| `inactivitySleepMs` | uint32_t | 0 | Deprecated compatibility storage; core never admits sleep policy |
| `pageCycleMs` | uint32_t | 0 | Deprecated compatibility storage; core never admits page policy |
| `flipX` | bool | false | Flip horizontally (segment remap) |
| `flipY` | bool | false | Flip vertically (COM scan) |
| `invert` | bool | false | Invert display colors |
| `contrast` | uint8_t | 0x7F | Initial contrast (`1..255`; `0` is rejected) |
| `comPins` | enum | ALTERNATIVE_NO_REMAP | COM pin configuration |
| `chargePumpVoltage` | enum | V7_5 | Charge pump mode/voltage (`OFF`, `V7_5`, `V8_5`, `V9_0`) |
| `iref` | enum | INTERNAL_19UA | SSD1315 reference-current source; select for the module's IREF wiring |
| `vcomh` | enum | V_077_VCC | VCOMH deselect level |
| `clockDivide` | uint8_t | 1 | Display clock divide ratio (`1..16`) |
| `oscFrequency` | uint8_t | 8 | Oscillator frequency trim (`0..15`) |
| `prechargePhase1` | uint8_t | 2 | Phase 1 code `1..15`; code N encodes 2*N DCLKs |
| `prechargePhase2` | uint8_t | 2 | Phase 2 code `1..15`; code N encodes 2*N DCLKs |
| `displayOffset` | uint8_t | 0 | Vertical display offset (`0..63`, command `0xD3`); not a horizontal column offset |
| `startLine` | uint8_t | 0 | First visible RAM row. Use `0` below 64 rows. A 64-row panel accepts `0..63`. |
| `offlineThreshold` | uint8_t | 3 | Diagnostic threshold for `OFFLINE`; zero is clamped to 1 on attach. Never gates I2C admission |
| `externalBuffer` | uint8_t* | nullptr | External framebuffer (optional) |
| `externalBufferSizeBytes` | size_t | 0 | At least `width * pageBufferPages` for external storage. Must be zero for internal allocation. |

To select a 128x64 panel preset, call `SSD1315::applyPanelProfile(cfg, profile)`
and check the returned `Status` before `attach()` or `begin()`. The presets are
`GENERIC_128X64_INTERNAL_CHARGE_PUMP`,
`WISEVISION_X096_2864KSWPG01_H30_INTERNAL_DC_DC`, and
`WISEVISION_X096_2864KSWPG01_H30_EXTERNAL_VCC`. These are electrical/panel
presets, not SSD1306 compatibility profiles; transport, address, reset GPIO,
bus speed, and buffering remain application-owned.
The generic preset selects internal 19 uA IREF; both Wisevision presets select
external IREF. Match the populated module: internal reference requires IREF
left unconnected, while external reference requires the specified resistor.
The driver cannot detect that wiring over I2C.

## Memory Modes

By default, the driver allocates its framebuffer during `attach()`/`begin()`. That
convenience mode is acceptable for bring-up and simple applications, but
production firmware that requires deterministic memory ownership should provide
`externalBuffer` in `Config`. The external buffer must remain valid until
`detach()`, `end()`, destruction, or a successful rebind and must be at least
`width * pageBufferPages` bytes; set
`pageBufferPages` to `height / 8` for full-buffer mode.

Example full-buffer ownership for a 128x64 panel:

```cpp
namespace {
constexpr uint8_t OLED_WIDTH = 128;
constexpr uint8_t OLED_HEIGHT = 64;
constexpr uint8_t OLED_PAGES = OLED_HEIGHT / 8;
static uint8_t oledFramebuffer[static_cast<size_t>(OLED_WIDTH) * OLED_PAGES] = {};
}

SSD1315::Config cfg;
cfg.width = OLED_WIDTH;
cfg.height = OLED_HEIGHT;
cfg.pageBufferPages = OLED_PAGES;
cfg.externalBuffer = oledFramebuffer;
cfg.externalBufferSizeBytes = sizeof(oledFramebuffer);
```

The driver never takes ownership of `externalBuffer` and will not free it.
Successful `attach()` clears the selected framebuffer, including caller-owned
storage. Configuration rejection preserves the previous binding. A later
transport failure during `begin()` leaves the new binding in place.
Keep it in static storage or another region whose lifetime exceeds the display
binding. Alignment beyond normal `uint8_t` alignment is not required by the
driver. Internal RAM is the most predictable placement on ESP32; PSRAM can be
used when the application accepts its latency and availability policy.

### Full Buffer Mode

Set `pageBufferPages` equal to `height/8` (e.g., 8 for 128x64).

- RAM usage: width x height / 8 bytes (1024 bytes for 128x64)
- Draw anywhere in the buffer
- Dirty tracking enables efficient partial updates
- Best for dynamic content with random access

```cpp
cfg.pageBufferPages = 8;  // Full buffer for 128x64
```

### Page Buffer Mode

Use fewer than `height / 8` pages to enable page-buffer mode. For example, on a
128x64 display, one buffered page uses 128 bytes and two use 256 bytes.

- Use `firstPage()` and `nextPage()` to select each RAM window
- Initialization leaves the panel off; `startResync()` is unsupported
- The owner iterates and flushes every page while off, then explicitly wakes
- Drawing coordinates are always ABSOLUTE panel coordinates, in every window.
  Render the same scene each time; the driver clips it to the active RAM window
  and translates the row itself. Do NOT add `pageBufferYOffset()` to a drawing
  Y coordinate - that draws the scene once per window, stacked down the panel.
  `pageBufferYOffset()` reports the first absolute row of the active window; use
  it to skip work that cannot be visible, not to shift coordinates
- `firstPage()` and each advance mark the complete fresh RAM window dirty, so
  even a partial draw transfers every byte needed for a known first frame
- `startWake()` never flushes implicitly and rejects dirty/incomplete GDDRAM;
  every page window must complete successfully before first presentation
- The clean-baseline invariant is rechecked immediately before `DISPLAY_ON`;
  post-admission or in-flush mutation terminates without presenting stale data
- After a cooperative page flush succeeds, `nextPage()` advances the RAM window
  without I2C. If drawing changed that window during transfer, `nextPage()`
  keeps it selected for a retry. With a cooperative operation or result pending,
  `nextPage()` leaves the window in place. Calling it on a fresh window with no
  pending operation queues a legacy flush
- Changing `setFlipX()` or starting hardware scroll returns `BUSY` during
  iteration, including a completed window awaiting `nextPage()`. Finish the
  iteration before changing the remap, then restart and rewrite every window
- Panel invalidation, the first attempted initialization command, stopping an
  active scroll, or discarding pending dirty data ends the iteration. Earlier
  windows cannot certify a complete frame after those transitions
- clear()/fill() affect only the current buffer window. Iterate over all
  windows to clear or fill the whole panel.

```cpp
cfg.pageBufferPages = 1;  // Minimal RAM

SSD1315::Status st = display.begin(cfg); // Initializes page-buffer mode, panel off
if (st.ok()) st = display.firstPage();
uint32_t requestId = 1;
while (st.ok() && display.isPageIterating()) {
  display.clear();
  display.drawText(0, 0, "Title");   // absolute panel coordinates, every window
  display.drawText(0, 40, "Status"); // clipped automatically when out of window
  SSD1315::OperationOptions flush;
  flush.requestId = requestId++;
  st = display.startFlush(flush);    // zero-I2C admission
  if (!st.ok()) break;
  do {
    st = display.pollOperation(millis(), 1, 128);
    if (st.inProgress()) yield();
  } while (st.inProgress());
  SSD1315::OperationResult flushed;
  const SSD1315::Status take = display.takeOperationResult(flushed);
  st = take.ok() ? flushed.status : take;
  if (!st.ok()) break;
  (void)display.nextPage();          // memory-only advance, cannot fail after this success
}

if (st.ok()) {
  SSD1315::OperationOptions wake;
  wake.requestId = requestId++;
  st = display.startWake(wake);      // requires all windows successfully flushed
  if (st.ok()) {
    do {
      st = display.pollOperation(millis(), 1);
      if (st.inProgress()) yield();
    } while (st.inProgress());
    SSD1315::OperationResult wakeResult;
    const SSD1315::Status take = display.takeOperationResult(wakeResult);
    st = take.ok() ? wakeResult.status : take;
  }
}
// Report st: retain an earlier render/flush failure instead of masking it with wake.
```

## Timing And Operation Model

The v4 API has one fixed, allocation-free operation state machine. An external
owner admits work with `startInitialize()`, `startFlush()`, `startSleep()`,
`startWake()`, `startResync()`, `startShutdown()`, or the cooperative scroll
setup APIs, then calls
`pollOperation(nowMs, maxTransactions, byteBudget)`. Admission is zero-I2C.
`OperationOptions` carries a nonzero request ID that differs from the preceding
admitted ID, plus an optional absolute deadline at most `INT32_MAX` ms ahead.
The first poll makes a time limit of this deadline. A deadline that is not ahead
at the first poll ends the operation with `TIMEOUT` and no I2C. Do this first poll
less than 24.8 days (2^31 ms) after the deadline: later the same number means a
time that is still to come. Cancel an operation that you no longer want. The last
poll may come up to 49.6 days after the first one, and a clock that goes back by up
to one minute counts as a clock that stands still.
`OperationProgress` exposes phase, transport-outcome effect
certainty, command-confirmed modeled power, bytes, chunks, and callback count.
The deadline bounds transport attempts: after a confirmed `DISPLAY_ON`, the
final zero-I2C guard completes normally even if the deadline passes. Owners keep
polling that guard to completion or cancel it explicitly.
SSD1315 I2C has no controller-status or GDDRAM readback, so these values do not
prove controller identity, electrical state, or visible panel state. One terminal
`OperationResult` is retrieved exactly once with `takeOperationResult()`.
`cancelOperation()` performs no I2C and preserves unconfirmed dirty data.
Until that terminal result is consumed, the driver retains exclusive operation
provenance: direct commands and legacy flush paths return `BUSY` without I2C.

Typical external-owner flow:

```cpp
SSD1315::Status st = display.attach(cfg);  // zero I2C
bool admitted = false;
if (st.ok()) {
  SSD1315::OperationOptions op;
  op.requestId = requestId;                // nonzero, owner-issued identity
  op.useDeadline = true;
  op.deadlineMs = absoluteDeadlineMs;
  st = display.startResync(op);             // zero I2C admission
  admitted = st.ok();
}

// In the sole I2C owner's scheduled poll:
if (admitted && (st.ok() || st.inProgress())) {
  st = display.pollOperation(nowMs, 1, 128); // at most one callback
}

if (admitted && !st.inProgress()) {
  SSD1315::OperationResult result;
  const SSD1315::Status take = display.takeOperationResult(result);
  if (take.ok()) {
    admitted = false;                      // This result has been consumed once
    st = result.status;                   // Retain success/failure/cancel/timeout
    // Match result.requestId to the request and handle st before new admission.
  } else {
    st = take;                            // Report the owner-state error
  }
}
```

`pollOperation()` accepts 0–8 callback slots per call. Zero evaluates deadlines
and local phases without I2C. A shared-bus owner normally passes
`maxTransactions = 1`, guaranteeing at most one transport
callback and at most one physical bus transaction (with a `maxWriteBytes` below 16
see the NOP bytes in "Panel Control Dirty State"). An adapter may fail before bus
access (for example while taking its application-owned lock); OK alone
confirms a complete bus transaction. Deadline-bearing operations are limited
to one attempt per poll even if a larger maximum is supplied, so later attempts
cannot reuse stale caller time. A zero or omitted `byteBudget` selects
`Config::byteBudgetPerTick`. Each data transfer is limited by the remaining
poll budget and `maxWriteBytes - 1`. The control byte counts toward transport
capacity only.

For a 128x64 full buffer:

| Operation | Capacity / budget | Maximum transport callbacks |
| --- | --- | ---: |
| Initialize off | `maxWriteBytes>=9`, below it up to 3 more | 17 |
| Full resync | `maxWriteBytes=129`, payload budget 128 | 42: 17 init + 8 x (column, page, data) + display-on |
| Full resync | Default `maxWriteBytes=65` and payload budget 128 | 50 |
| Full resync | One transaction per poll, `P=min(effective budget,maxWriteBytes-1)`, `N=height/8` | `18 + N*(2 + ceil(width/P))` |
| Sleep | Any valid capacity | 1 |
| Wake | Clean, completely populated GDDRAM | 1 plus zero-I2C configured guard |
| Shutdown | Pump already OFF / internal pump | 1 / 2 |
| Horizontal scroll | `maxWriteBytes>=8` | 3 without a rewrite, up to `3 + (height/8)*(2 + 128)` with one |
| Vertical scroll | `maxWriteBytes>=9` | 3 without a rewrite, up to `3 + (height/8)*(2 + 128)` with one |
| Content scroll | `maxWriteBytes>=8` | 1 plus a wait of two frames without I2C |

The display-on timing interval is a zero-I2C phase after the final command. Its
cooperative timer is latched by the first owner poll after the synchronous
transport callback returns, so time spent inside that callback cannot consume
the post-command guard.
When a poll allows multiple transactions, its data budget is shared across
those transactions, so exact data chunking can depend on poll boundaries. The
safe full-resync bound is `18 + N*(2 + width)` callbacks.
Per-attempt timeout is clipped to an operation deadline. No callback is started
at or after that deadline; the final zero-I2C display-on guard is exempt. The
core performs no retry, bus recovery, lock acquisition, backoff, or bus
initialization.
At the supported 128x64 worst case `P=1`, full resync is 1,058 callbacks.
Blocking `begin(clearOnBegin=true)`/`recover()` are bounded by that callback
count times `i2cTimeoutMs`, plus `displayOnDelayMs` and bounded local overhead,
provided the application callback honors its timeout.

`begin()` and `recover()` remain bounded blocking compatibility facades over
this same state machine. Shared-bus owners should use passive `attach()` and
the cooperative start/poll/result API instead.

Blocking lifecycle waits for the display-on guard require `Config::nowMs` when
`displayOnDelayMs` is nonzero; otherwise they return `INVALID_CONFIG`. This
includes default full-buffer `begin()` and `recover()`. Inject a monotonic clock
and a bounded platform yield hook for these waits. Cooperative owners supply
time directly to `pollOperation()` and do not need the clock hook for progress.

### Poll And Byte Budgets

The `byteBudgetPerTick` setting controls the maximum data payload for the one
legacy flush instruction that `tick()` may issue. Command instructions do not
consume the byte budget. A data transfer is limited by the smaller of the
budget, remaining dirty bytes, and `maxWriteBytes - 1`.

| Setting | Behavior | Use Case |
|---------|----------|----------|
| Capacity 65, budget 64+ | Up to 64 payload bytes | Default, conservative adapter |
| Capacity 129, budget 128 | Up to 128 payload bytes | One full 128-column page data transfer |

`byteBudgetPerTick` must be greater than zero. Legacy `pollFlush()` requires a
nonzero `byteBudget` whenever `maxInstructions > 0`. A call to
`pollFlush(nowMs, 0, 0)` issues no I2C but can advance the power-on guard
or consume a completed legacy flush result. Use `getFlushStatus()` for a
read-only snapshot and `waitFlush()` for a bounded synchronous wait.

Cooperative progress bounds the number and size of attempts; each synchronous
transport callback may still block for its supplied timeout. `tick()` can also
advance an admitted cooperative operation by at most one callback, but never
consumes its result.

For latency-sensitive systems, keep `byteBudgetPerTick` small and prefer
`startFlush()` with owner-scheduled `pollOperation()` calls. Compatibility
callers can use `requestFlush()` with `tick()` or `pollFlush()` instead of
blocking in `waitFlush()`.

`flushTimeoutMs` runs from the first non-query flush poll and includes time
between subsequent polls, on both cooperative and compatibility paths. It is
independent of the per-callback `i2cTimeoutMs`, the optional operation deadline,
and a `waitFlush()` deadline. Choose it for the owner's scheduling cadence; setting
it to zero disables only this flush-wide bound. The core does not retry when
any of these bounds expires.

### Power-On Timing

The SSD1315 specifies an approximately 100 ms tAF interval after display ON.
Cooperative owners poll through the default `displayOnDelayMs=100` guard.
Blocking lifecycle calls that turn the display on wait through it.
During the configured interval, legacy flush work is deferred and cooperative flush
admission requires command-confirmed `OFF` or `ON`, excluding `STARTING`.
An active cooperative wake also retains operation ownership until its guard
completes and the caller consumes the result. These are current software
gates; the datasheet's SEG/COM output latency does not itself prohibit host
GDDRAM writes during that interval. A value below 100 ms,
including zero, is an explicit application-owned diagnostic or qualified timing
waiver. It only changes when modeled power becomes `ON` and cannot establish
physical panel readiness. Cooperative paths latch the first owner timestamp
after the successful `DISPLAY_ON` callback; delayed paths are safe when that
timestamp is `0`.

### Sleep And Page Policy

Auto-sleep and page-cycle configuration/accessors are deprecated compatibility
storage. Drawing, `touch()`, and `tick()` never admit hidden power or page work.
Application policy explicitly schedules `startSleep()`/`startWake()` and owns
UI page selection and cadence.

## Partial Updates

Drawing marks the affected columns dirty on each eight-row page. For an
initialized display using the legacy flush API, request a single job and
check admission before polling.

```cpp
display.fillRect(10, 20, 30, 15);
SSD1315::Status st = display.requestFlush();
if (!st.ok()) {
  Serial.printf("Flush admission failed: %s\n", st.msg);
  return;
}
// Continue with tick() and check getFlushStatus().lastError as in Quick Start.
```

After a direct framebuffer edit, `requestFlushRect(x, y, w, h)` can replace
`requestFlush()`. It clips the rectangle to the panel, marks the matching
columns on each affected page and includes any other pending dirty regions.
A rectangle that misses the panel starts no transfer. For cooperative
operation, use `markDirtyRect()` followed by `startFlush()`.

The driver uses one inclusive column range per dirty page. Changes to
separate columns on a page also transfer the bytes between them.

- Failed flushes preserve dirty state for unsent or partially sent pages. A
  later `requestFlush()` retries the affected bytes from the framebuffer.
  An ordinary flush failure, including an ambiguous transport timeout, does
  not itself invalidate cached panel controls or power. Cooperative callers
  consume the failed result before explicitly admitting a dirty retry.
- If a complete baseline is missing (for example after horizontal remap), a
  failed or timed-out full-buffer flush, or cooperative cancellation through
  `cancelOperation()`, marks the entire frame dirty again. An explicitly
  admitted full rewrite rebuilds that baseline. After a successful rewrite,
  mutations made during transfer remain dirty and must be flushed before wake.
  The core never retries itself.
- `invalidatePanelState()` also invalidates cached controls and power. When
  cancelling a legacy flush it preserves the existing dirty mask; full-buffer
  callers must resync/recover before normal flushing resumes.

Changing `setFlipX()` sends the remap command and marks the framebuffer dirty;
it does not start a transfer. Explicitly flush the full buffer, or restart and
flush every page window, to display the mirrored image and permit wake. The
command `flipx` of the example console sends the buffer again, or asks for a new
drawing if it has a page buffer.

## Hardware Scrolling

Hardware scroll moves pixels on the display without CPU involvement:

```cpp
SSD1315::OperationOptions scroll;
scroll.requestId = nextRequestId();
scroll.useDeadline = true;
scroll.deadlineMs = scrollDeadlineMs;

// Owner-safe zero-I2C admission; poll/result uses the common operation model.
SSD1315::Status st = display.startHorizontalScrollOperation(
    scroll, false, 0, 7, SSD1315::ScrollSpeed::FRAMES_5);

// Admission alone sends nothing. Poll admitted work, then consume its result.
if (st.ok()) {
  do {
    st = display.pollOperation(nowMs(), 1);
  } while (st.inProgress());
  SSD1315::OperationResult result;
  const SSD1315::Status take = display.takeOperationResult(result);
  st = take.ok() ? result.status : take;
}
// Report st before issuing further control commands.
```

An initial start without a pending rewrite sends three transfers even if RAM
is dirty or unwritten. While scrolling, a flush with dirty data returns
`STATE_ERROR`. Stopping an active scroll marks the buffer dirty. A complete
frame must then be written before another scroll can start. This also applies
when initialization stops the scroll. `clearDirty()` cannot satisfy this
requirement.

After an ambiguous `0x2F`, the driver treats the scroll as running until panel
controls are restored.

A driver object remembers a pending rewrite for one panel with unchanged width
and height across `begin()`, `attach()` and `detach()`. If the MCU resets, you
replace the driver object, or you bind it to another panel or with another
width or height in between, the driver cannot tell whether every RAM byte of
this panel was rewritten. In these cases, write a full frame after
`begin()` succeeds and before the first scroll. Use a full flush or a
complete page iteration. In full-buffer mode, `begin()` with
`clearOnBegin = true` already writes that frame.

If you move an object with a pending rewrite to another panel, the first
scroll on that panel may write one extra full frame or return `STATE_ERROR`
in page-buffer mode until you write every window.

- **Full buffer.** A replacement sends `0x2E`, rewrites the full frame, sends
  setup, then sends `0x2F`. A restart after `stopScroll()` follows the same
  sequence unless a full flush has already completed. The panel must be ON
  or OFF for a rewrite. A start during the power-on guard returns
  `PANEL_NOT_READY` before I2C if it needs a rewrite. An OFF panel stays off.
- **Page buffer.** Replacement returns `STATE_ERROR` and leaves the scroll
  running. Call `stopScroll()` and check its status. Start a new `firstPage()`
  iteration and render and flush every window through the final `nextPage()`.
  Scroll starts return `BUSY` during iteration.

The rewrite uses the operation's poll budgets and deadline. `flushTimeoutMs`
also applies. A transfer failure during the rewrite or a flush timeout leaves
scrolling stopped and all pages dirty. Consume the cooperative result before
requesting a new start. The next start rewrites the full frame. A failed
control command, cancellation after a transfer or deadline expiry after a
transfer requires resynchronizing panel controls. Drawing during the rewrite
can leave changes dirty for a later flush. If `clearDirty()` prevents full
coverage, the start fails with `STATE_ERROR` before setup.

`startHorizontalScroll()` and `startVerticalScroll()` and their cooperative forms
scroll all 128 columns and return `UNSUPPORTED` on a narrower panel.
`startScroll()` and `startScrollOperation()` take a `ScrollSetup` with every
setting of the chip: one column per step or none (only vertical), direction,
pages, speed, vertical offset and the first and last column. A narrower panel
scrolls with its own columns:

```cpp
SSD1315::ScrollSetup setup;
setup.left = true;
setup.endPage = 7;
setup.endColumn = cfg.width - 1;
SSD1315::Status st = display.startScroll(setup);
```

The data sheet says that the horizontal scroll is made for 128 columns. Look at
the panel when you use fewer. The vertical offset must be less than the rows of
the current vertical scroll area, see `setVerticalScrollArea()`.
Initialization/resync explicitly commands a full-height area and resets fade,
zoom, and hardware scroll. `setVerticalScrollArea()` rejects zero rows, an area
beyond panel height, and `startLine >= scrollRows` before I2C. The new row
count must also exceed the running scroll's vertical offset. A rejected
area leaves the cached row count unchanged.

The legacy `startHorizontalScroll()` and `startVerticalScroll()` helpers are
bounded blocking compatibility calls. Budget three callbacks without a
rewrite or up to `3 + (height/8)*(2 + 128)` with one (1,043 at 128×64).
Enforcing the elapsed `flushTimeoutMs` limit during a blocking rewrite requires
an advancing `Config::nowMs`. The limit is checked before each batch of up to
eight callbacks, so a call can overrun it by one batch. Without the clock, the
callback count and the `i2cTimeoutMs` limit per callback still bound the call,
but a blocking start directly after wake can end the display-on guard early.
Let the guard finish with `tick()` first. The driver supplies
the request ID internally. For caller-controlled IDs, deadlines and
cancellation, use the cooperative `...ScrollOperation()` APIs.

### Content Scroll

`scrollContent()` and `startContentScrollOperation()` move the content of some
pages by one column, once. The chip moves its own RAM, and the driver moves the
framebuffer with it. Only the new column must be sent, so a running chart needs
few bytes:

```cpp
// One new column at the right edge of pages 2 to 5
SSD1315::Status st = display.scrollContent(true, 2, 5);
if (st.ok()) {
  display.drawVLine(127, 47 - value, value + 1);
  st = display.requestFlush();
}
```

The new column is empty in the framebuffer and dirty. With `flipX` or with older
unsent changes the driver sends the whole pages, because the data sheet does not
say how the segment remap changes this scroll. After the command the chip needs
two frames before its RAM can be used again. The driver takes two frames of the
slowest oscillator, about 24 ms with the default. The data sheet gives this
number only for `oscFrequency` 8. For 0 to 7 the driver assumes at least half of
it, so look at the panel when you use them. The wait also holds the next flush
after `cancelOperation()`, `detach()` or `begin()` with the same object. After a restart
of the host nobody knows about it: wait two frames before `begin()` if that can happen.

A content scroll needs the full framebuffer, a panel that is on and no running
scroll. After `stopScroll()` flush the whole frame first, before that it returns
`STATE_ERROR`. `scrollContent()` needs `Config::nowMs`. So do the other blocking
calls that write the RAM while this wait is not over, for example `recover()`:
without a clock they return `INVALID_CONFIG`.

### Panel Control Dirty State

Panel-control operations change controller registers rather than framebuffer
RAM. If an I2C failure occurs during a multi-command control sequence, cached
settings may no longer match the physical controller. The driver sets
`controlStateDirty()` and stores `controlStateError()` for failures in init,
recover, scroll setup, display mode, orientation, contrast, fade, zoom, and
sleep/all-on controls.

The dirty control-state flag is cleared only after a complete successful
initialize/resync command sequence, which explicitly restores the modeled
scroll area, fade-off, and zoom-off controls. This is not hardware readback.
Initialization replays the current configured contrast, inversion and X/Y
remap, but resets all-pixels-on, fade/blink, zoom and active scrolling to off,
and the scroll area to the full panel height. Reapply those effects after
successful recovery if the application needs them; they are not retained
settings.
For a full-buffer external owner, use
`startResync()` and consume its terminal result.
`recover()` is the full-buffer blocking compatibility path:

```cpp
if (display.controlStateDirty()) {
  SSD1315::Status st = display.recover();
  // On success, init, full framebuffer transfer, display-on, and the timing
  // interval are already complete.
}
```

A bus error or a restart of the host can also cut a command, and nothing says that
a Stop ends it for the chip. The chip could then take the next command as an argument, and a
`DISPLAY_OFF` would be lost although every byte had its ACK. So the first command of each
initialization, and the next command after an error that is no address NACK, starts with
seven NOP bytes (`E3h`) in the same transfer. All other commands stay as they are. If
command and NOP bytes do not fit into `maxWriteBytes`, the NOP bytes go first in up to
three callbacks of their own, in the same poll. If one of them fails, its error is the
result and the command is not sent.

Call `invalidatePanelState()` after every pulse on `RES#`, after a loss of the
panel supply and after another program wrote to this panel. The driver cannot
see any of them over I2C: later writes would succeed on a dark panel.

`invalidatePanelState()` performs no I2C. It cancels an active cooperative
operation while retaining its consume-once result, or terminates an active
legacy flush with `CANCELLED` in `getFlushStatus()`/`lastError()` without
counting a transport failure. It also ends page iteration and retains the
current RAM window and dirty retry data. A completed legacy window's outcome
is still counted exactly once.

Page-buffer mode cannot perform full-buffer resync. Reinitialize off and
consume the result. If a failed/cancelled window remains, explicitly flush it
before `firstPage()`; that API protects pending retry data from being discarded.
Restart `firstPage()`, render and flush every page window, then explicitly wake.

## Command Passthrough

Use the typed controls when possible. For example, `setContrast()` updates
the cached configuration. A raw write invalidates the cache even when a typed
helper exists for that command.

```cpp
const uint8_t cmds[] = {SSD1315::cmd::SET_CONTRAST, 0xFF};
SSD1315::Status st = display.sendCommandList(cmds, sizeof(cmds));
// Check st and controlStateDirty() before deciding how to resynchronize.
```

`sendCommandList()` is a bounded blocking call. On an idle initialized display
a zero-length list succeeds without I2C or cache changes. A nonempty list
accepts up to 32 bytes including arguments. The entire list plus one control
byte must fit `maxWriteBytes`. The driver sends it in a single callback.

See [CommandTable.h](include/ssd1315/CommandTable.h) for supported write-command
definitions. Parallel-interface status/read commands are not available through
this write-only I2C driver.
Raw command APIs do not validate arbitrary command/argument patterns. Callers
must use documented SSD1315 command encodings and avoid unsupported bit
patterns. Every successful raw write invalidates the modeled panel controls,
power and complete GDDRAM baseline. Restore them with a full resync or the
page-buffer recovery procedure above.
Address NACK proves the raw command had no effect and retains the model. Data
NACK, timeout, or bus error is ambiguous and invalidates modeled control, power,
and the complete-GDDRAM baseline. Direct wake is rejected until resync.
Use `scrollContent()` for `SCROLL_RIGHT_ONE_COL` (`0x2C`) and
`SCROLL_LEFT_ONE_COL` (`0x2D`). After a raw write of them the driver does not wait
for the two frames and its framebuffer does not move. Before and after each raw
command the caller keeps the times that the chip needs, also after a typed content
scroll.

## Chip Functions

The commands of appendix IV of the SSD1315 data sheet Rev 1.1 and the calls for
them. The header table at the `SSD1315` class lists all calls that write.
`tools/check_driver_tables.py` compares both tables with the code.

| Command | Chip function | Calls |
| --- | --- | --- |
| 00h-0Fh, 10h-17h, B0h-B7h | Pointers of the page addressing mode | No call: the windows 21h and 22h reach every byte. |
| 20h | Memory addressing mode | No call: every initialization selects the horizontal mode, which needs the fewest commands. |
| 21h, 22h | Column and page window of a transfer | `startFlush()`, `requestFlush()`, `requestFlushRect()` |
| 23h | Fade out and blinking, 16 intervals | `setFadeMode()` |
| 26h, 27h | Horizontal scroll, 8 speeds, any range of pages and columns | `startScrollOperation()`, `startScroll()`, `startHorizontalScrollOperation()`, `startHorizontalScroll()` |
| 29h, 2Ah | Vertical scroll with or without horizontal scroll | `startScrollOperation()`, `startScroll()`, `startVerticalScrollOperation()`, `startVerticalScroll()` |
| 2Ch, 2Dh | Content scroll by one column | `startContentScrollOperation()`, `scrollContent()` |
| 2Eh, 2Fh | Stop and start of a scroll | `stopScroll()`, `startScrollOperation()`, `startScroll()` |
| 40h-7Fh | Display start line, `Config::startLine` | `begin()`, `startInitialize()` |
| 81h | Contrast, 255 steps | `setContrast()`, `setBrightness()` |
| 8Dh | Charge pump, 3 voltages or off, `Config::chargePumpVoltage` | `begin()`, `startInitialize()`, `startShutdown()` |
| A0h, A1h | Segment remap | `setFlipX()` |
| A3h | Vertical scroll area | `setVerticalScrollArea()` |
| A4h, A5h | All pixels on | `setAllPixelsOn()` |
| A6h, A7h | Inverse display | `setInvert()` |
| A8h | Multiplex ratio, `Config::height` in steps of 8 rows because a page has 8 rows | `begin()`, `startInitialize()` |
| ADh | Reference current: external, 19 uA or 30 uA, `Config::iref` | `begin()`, `startInitialize()`, `applyPanelProfile()` |
| AEh, AFh | Display off and on | `startSleep()`, `startWake()`, `setSleep()` |
| C0h, C8h | COM scan direction | `setFlipY()` |
| D3h | Display offset, `Config::displayOffset` | `begin()`, `startInitialize()` |
| D5h | Clock divider and oscillator, `Config::clockDivide` and `Config::oscFrequency` | `begin()`, `startInitialize()` |
| D6h | Zoom | `setZoom()` |
| D9h | Pre-charge phases, `Config::prechargePhase1` and `Config::prechargePhase2` | `begin()`, `startInitialize()` |
| DAh | COM pins, `Config::comPins` | `begin()`, `startInitialize()` |
| DBh | VCOMH level, `Config::vcomh` | `begin()`, `startInitialize()` |
| E3h | NOP | `probe()`, and before the first command of an initialization and after an error |
| Data | GDDRAM write | `getBuffer()`, `markDirtyRect()`, `startFlush()` |
| Address | 3Ch or 3Dh, `Config::i2cAddress` | `attach()`, `begin()` |
| RES# | Reset | No call: the pin belongs to the board. Call `invalidatePanelState()` after a pulse. |
| Read | Status and GDDRAM read | No call: the chip has them only on its parallel interface. |
| SPI, 6800, 8080 | The other interfaces | No call: this library is for I2C. |

## Error Handling

Primary fallible APIs return `Status`:

```cpp
SSD1315::Status st = display.begin(cfg);
if (!st.ok()) {
  Serial.printf("Error: %s (code=%d, detail=%ld)\n",
                st.msg, static_cast<int>(st.code), static_cast<long>(st.detail));
}
```

The legacy `nextPage()` compatibility iterator returns `bool`; `false` means
either completion or failure. To tell them apart call `clearLastError()` before
`nextPage()`. After `false`:

- `isPageIterating()` is true: the transfer failed, `getFlushStatus().lastError`
  holds the reason.
- Otherwise, `lastError()` holds an error: the window was refused before its first
  transfer.
- Otherwise the picture is complete.

`lastError()` keeps an old error until `clearLastError()`, also over a good retry.
Memory-only drawing helpers clip or ignore invalid
coordinates as documented in their Doxygen contracts.

Error codes:
- `OK` - Success
- `INVALID_CONFIG` - Bad configuration parameter
- `INVALID_DIMENSIONS` - Unsupported width/height combination
- `INVALID_PAGE_COUNT` - `pageBufferPages` is outside the valid range
- `NOT_INITIALIZED` - No attached binding, or controller initialization required
- `STATE_ERROR` - Operation not valid in the current state
- `BUSY` - Transient conflict such as an active flush/operation or an
  unconsumed cooperative result
- `PANEL_NOT_READY` - Cooperative flush admission requires modeled power ON/OFF
- `CANCELLED` - Active operation was explicitly cancelled
- `CONTROL_STATE_UNKNOWN` - Full resynchronization is required
- `RESULT_NOT_AVAILABLE` - No unconsumed terminal operation result exists
- `I2C_NACK_ADDR` - Address byte was not acknowledged
- `I2C_NACK_DATA` - Data byte was not acknowledged
- `I2C_TIMEOUT` - I2C timeout
- `I2C_BUS_ERROR` - Arbitration, stuck bus or other bus-level failure (`I2C_BUS` is an alias)
- `TIMEOUT` - Operation timeout
- `BUFFER_OVERFLOW` - Buffer or transfer size exceeded supported bounds
- `BUFFER_TOO_SMALL` - Caller-provided buffer is smaller than the documented size
- `UNSUPPORTED` - Requested operation is not supported in this mode/backend
- `INTERNAL_ERROR` - Internal invariant failure or framebuffer allocation failure
- `DEVICE_NOT_FOUND` - Definite address NACK from `probe()` after `attach()`
- `IN_PROGRESS` - Async operation in progress (not an error)
- `DRIVER_OFFLINE` - Legacy compatibility code; `OFFLINE` is diagnostic-only

## Health Tracking

The driver tracks communication health for diagnostics. It does not use health
state to admit, retry, or recover I2C work; the application bus owner owns that
policy.

### DriverState

```cpp
enum class DriverState : uint8_t {
  UNINIT,    // Controller lifecycle is uninitialized; counters may record init failure
  READY,     // Last counted operation/callback succeeded
  DEGRADED,  // 1 to (N-1) consecutive failures
  OFFLINE    // N+ consecutive failures (threshold reached)
};
```

`DriverState` reports communication health. A cooperative operation records
at most one health outcome when it finishes, including any nested flush.
Cancellation, expiry before the first callback, empty flushes and local
display-on invariant failures leave the counters unchanged.

- Once initialized, a counted success -> `READY`
- Once initialized, 1 to `offlineThreshold - 1` consecutive failures -> `DEGRADED`
- Once initialized, failures >= `offlineThreshold` -> `OFFLINE` (including the
  first failure when the threshold is 1)
- Successful shutdown, `detach()`, `end()` or a fresh binding -> `UNINIT`

A completed page-window outcome is accounted before a later tracked command
or operation takes ownership. An older success cannot erase a newer failure
when `nextPage()` eventually observes that window's result.

### Health API

```cpp
// Device presence check (diagnostic only, requires attach()/configured transport)
Status probe();

// Re-initialize after failure
Status recover();

// State queries
DriverState state() const;
bool isOnline() const;  // true if READY or DEGRADED

// Diagnostics
uint32_t lastOkMs() const;         // Timestamp of last success
uint32_t lastErrorMs() const;      // Timestamp of last error
Status lastError() const;          // Most recent error
uint8_t consecutiveFailures() const;
uint32_t totalFailures() const;
uint32_t totalSuccess() const;
```

### Configuration

```cpp
cfg.offlineThreshold = 3;  // Failures before OFFLINE (default: 3, min: 1)
```

### Owner Recovery Pattern

Use the `admitted` and `st` state from the owner flow above. Consume the failed
operation result first. The application sets `recoveryDue` only when its own
bounded retry/backoff policy permits one recovery attempt; `OFFLINE` alone
does not schedule work. Full resync requires full-buffer mode.

```cpp
if (recoveryDue && !admitted &&
    display.state() == SSD1315::DriverState::OFFLINE) {
  recoveryDue = false;                     // Consume one owner-policy decision
  SSD1315::OperationOptions options;
  options.requestId = nextRequestId();
  options.useDeadline = true;
  options.deadlineMs = recoveryDeadlineMs;
  st = display.startResync(options);
  admitted = st.ok();
  // On rejection, report st. On admission, use the same poll/result flow.
}
```

### Notes

- `probe()` sends a NOP without changing health counters or state. An address
  NACK maps to `DEVICE_NOT_FOUND`. Other transport failures retain their codes.
- `OFFLINE` is diagnostic-only and does not suppress an owner-admitted attempt.
- `recover()` requires an attached/begun binding and is a blocking compatibility
  facade over the cooperative resync state machine.
- `detach()`, `end()`, and the destructor perform zero I2C. Schedule and consume
  `startShutdown()` first when the physical panel must be shut down.
- Health counters reset when a binding is detached or replaced. Capture a
  settings/health snapshot before detach when post-mortem data is required.
- Parameter/configuration errors are rejected before I2C and do not update health
- Success/failure counters saturate at `UINT32_MAX` instead of wrapping

## Examples

| Example | Description |
|---------|-------------|
| [01_basic_bringup_cli](examples/01_basic_bringup_cli/) | The diagnostic console on Arduino |
| [espidf_basic](examples/espidf_basic/) | The same console on ESP-IDF |

`examples/README.md` says how to start them. The console is a
diagnostic tool, not a template for a shared bus: it owns the bus and waits inside
of its commands. Its limit of 50 ms for a transfer is what the framework gets. One
transfer of a page can take longer on a bad bus, up to 403 ms by the formula in
`examples/common/testkit/testkit_i2c.h`. Production firmware binds the driver to its own
bus owner and uses the cooperative operations.

### Console commands

The console reaches every call of the driver. Commands of the classes `load` and
`bus` run only with the last word `confirm`. A program can send the same commands as
requests with a checksum. The native test compares this list with the console.

<!-- commands -->
```text
[console]
  help [group|command]             - [cached] List commands or explain one
  version                          - [cached] Library, commit, framework, board
  status                           - [cached] Last known state of driver and job
  result                           - [cached] End of the last command that was not cached
  cancel                           - [cached] Stop the running job
  color <on|off>                   - [cached] Colour of the text for people
[chip]
  off                              - [setting] Panel and charge pump off, works in every state, then init
  init                             - [setting] Start the driver at the address of addr, empty picture
  init <pages:1..8>                - [setting] The same with so many pages in RAM, each command then draws a new picture
  cfg                              - [cached] Settings and picture that the driver has sent
  profile                          - [cached] Size, electrical settings and limits, see BoardConfig.h
  health                           - [cached] Counters and last errors of the driver
  recover                          - [setting] Send the settings and the picture again, zoom, fade, scroll and allon end
  shutdown                         - [setting] Panel and charge pump off by the driver, then init
  invalidate                       - [setting] Tell the driver that the panel lost its settings, then recover
  cmd <data:hex 1..32> confirm     - [load] Raw command bytes, then recover
[picture]
  clear                            - [setting] Empty picture
  fill                             - [setting] All pixels on, off after 10 s
  pattern <checker|columns|rows> <size:1..64> - [setting] Every second field, column or row
  testpic                          - [setting] Frame, TOP LEFT, disc below on the right, line below on the left
  testpic <flipx|flipy|invert|dim|zoom|blink|wake|left|up|both|move|parts> - [setting] As after init, with one change
  text <text:text 60>              - [setting] Only this text, 21 characters in a line
  textat <x:-128..255> <y:-64..127> <text:text 60> - [setting] Text into the picture
  textw <text:text 60>             - [cached] Width of a text
  char <x:-128..255> <y:-64..127> <code:0..255> <on|off> - [setting] One character
  pixel <x:-128..255> <y:-64..127> - [cached] Is this pixel on in RAM?
  pixel <x:-128..255> <y:-64..127> <on|off> - [setting] One pixel
  line <x:-128..255> <y:-64..127> <x2:-128..255> <y2:-64..127> <on|off> - [setting] Line
  hline <x:-128..255> <y:-64..127> <w:0..255> <on|off> - [setting] Horizontal line
  vline <x:-128..255> <y:-64..127> <h:0..127> <on|off> - [setting] Vertical line
  rect <x:-128..255> <y:-64..127> <w:0..255> <h:0..127> <on|off> - [setting] Frame
  fillrect <x:-128..255> <y:-64..127> <w:0..255> <h:0..127> <on|off> - [setting] Box
  circle <x:-128..255> <y:-64..127> <r:0..127> <on|off> - [setting] Circle
  fillcircle <x:-128..255> <y:-64..127> <r:0..127> <on|off> - [setting] Disc
  bitmap <x:-128..255> <y:-64..127> <w:1..64> <h:1..64> <data:hex 1..64> - [setting] Rows of pixels
  buffer <page:0..7>               - [cached] Bytes of a page in RAM
  flush                            - [setting] Send what is not sent yet
  flush all                        - [setting] Send the whole picture
  flushrect <x:-128..255> <y:-64..127> <w:0..255> <h:0..127> - [setting] Send this part
[panel]
  display <on|off>                 - [setting] Panel on or off, it keeps the picture
  contrast <1..255>                - [setting] Brightness
  invert <on|off>                  - [setting] Swap on and off, a dark picture is then off after 10 s
  allon <on|off>                   - [setting] All pixels on without a change of the picture, off after 10 s
  flipx <on|off>                   - [setting] Mirror left and right, sends the picture. With a page buffer draw it
  flipy <on|off>                   - [setting] Turn up and down
  zoom <on|off>                    - [setting] Upper half at double height
  fade off                         - [setting] No fading
  fade <out|blink> <step:0..15>    - [setting] Fade out or blink, each step takes 8 frames more
[motion]
  scrollh <left|right> <from:0..7> <to:0..7> <speed:0..7> - [setting] Pages move, speed 0..7: 6 32 64 128 3 4 5 2 frames
  scrollv <left|right> <from:0..7> <to:0..7> <speed:0..7> <rows:0..63> - [setting] Also up by rows
  scroll <left|right|up> <from:0..7> <to:0..7> <speed:0..7> <rows:0..63> <x:0..127> <x2:0..127> - [setting] Any scroll
  scroll stop                      - [setting] Stop, and send the picture again. With a page buffer draw it again
  scrollarea <top:0..63> <rows:1..64> - [setting] Fixed rows, and rows that go up
  move <left|right> <from:0..7> <to:0..7> <x:0..127> <x2:0..127> - [setting] The picture moves by one column, once
[bus]
  scan                             - [read] Look for devices
  probe                            - [read] Does the chip answer? It has no identity
  probe <addr:0x08..0x77>          - [read] Does a device answer at this address?
  addr                             - [cached] Selected address and the one in use
  addr <0x3c|0x3d>                 - [cached] Select the address for init and own attach
  busrecover confirm               - [bus] Free a stuck bus
[owner]
  own                              - [cached] State of the operations that own poll moves on
  own attach                       - [setting] Bind the driver to the address of addr, no transfer
  own init                         - [setting] Send all settings, the panel stays off
  own flush                        - [setting] Send what is not sent yet
  own wake                         - [setting] Panel on
  own sleep                        - [setting] Panel off
  own resync                       - [setting] Send settings and picture, then panel on
  own shutdown                     - [setting] Panel and charge pump off
  own scroll <left|up|both>        - [setting] Start a scroll of the whole picture
  own move <left|right>            - [setting] The picture moves by one column, once
  own poll <transfers:0..8>        - [setting] Move it on
  own detach                       - [setting] Forget the panel, no transfer
[tests]
  stress <count:1..100000>         - [setting] Whole pictures, one row for 100, then an empty one
  selftest                         - [setting] All kinds of calls, the counters of health start again
```

Second names: `ver`, `begin`, `settings`, `config`, `drv`, `counters`, `soak`.

### Test a board

`tools/run_ssd1315_hil.py` sends the commands of the console to a board, compares the
answers and all settings, and ends with one verdict. Its plan `normal` needs nobody. The
panel cannot be read over I2C, so the plan `picture` asks a person what it shows, with a
verdict of its own.

```powershell
python tools/run_ssd1315_hil.py --bench docs/hil/bench.example.json --dry-run --full
```

See [the HIL runbook](docs/SSD1315_HIL_RUNBOOK.md) for the wiring, the bench file and both
plans. CI runs them against the console with a model of the panel, and again with faults
that must not pass. That is no hardware evidence.

### Example Helpers (`examples/common/`)

Not part of the library:

| File | Purpose |
|------|---------|
| `BoardConfig.h` | Pins, address and panel of the examples |
| `Ssd1315Bus.h` | I2C callback of the driver on the shared bus, for Arduino and ESP-IDF |
| `Ssd1315Console.*` | The commands of the console |
| `testkit/` | Copy of the shared console and I2C bus, with a hash for each file |

## API Reference

The [driver header](include/ssd1315/SSD1315.h) documents ranges, timing,
side effects, return codes, ownership and threading. See
[Status.h](include/ssd1315/Status.h) for transport and diagnostic types,
[Config.h](include/ssd1315/Config.h) for callbacks and panel presets, and
[CommandTable.h](include/ssd1315/CommandTable.h) for commands, scroll speeds
and fade modes.

### Lifecycle

```cpp
Status attach(const Config& config); // Validate/bind/allocate; zero I2C
void detach() noexcept;              // Release local state; zero I2C
bool isAttached() const;
Status validateConfig(const Config& config) const;

Status startInitialize(const OperationOptions& options);
Status startFlush(const OperationOptions& options);
Status startSleep(const OperationOptions& options);
Status startWake(const OperationOptions& options);
Status startResync(const OperationOptions& options);
Status startShutdown(const OperationOptions& options);
Status startHorizontalScrollOperation(const OperationOptions& options,
                                      bool left, uint8_t startPage,
                                      uint8_t endPage, ScrollSpeed speed);
Status startVerticalScrollOperation(const OperationOptions& options,
                                    bool left, uint8_t startPage,
                                    uint8_t endPage, ScrollSpeed speed,
                                    uint8_t verticalOffset);
Status startScrollOperation(const OperationOptions& options,
                            const ScrollSetup& setup);
Status startContentScrollOperation(const OperationOptions& options, bool left,
                                   uint8_t startPage, uint8_t endPage,
                                   uint8_t startColumn = 0,
                                   uint8_t endColumn = 127);
Status pollOperation(uint32_t nowMs, uint8_t maxTransactions,
                     uint16_t byteBudget = 0);
Status cancelOperation();            // Zero I2C
OperationProgress getOperationProgress() const;
Status takeOperationResult(OperationResult& out); // Consume once
PanelPowerState panelPowerState() const;
void invalidatePanelState();         // Zero I2C

Status begin(const Config& config);  // Blocking compatibility facade
Status recover();                    // Blocking compatibility facade
void tick(uint32_t nowMs);           // At most one callback; does not consume results
void end();                          // detach() alias; zero I2C
bool isInitialized() const;
const Config& getConfig() const;
Status getSettings(SettingsSnapshot& out) const; // Cached config and runtime state (no I2C)
SettingsSnapshot getSettings() const;            // Convenience snapshot
Status probe();                      // Raw presence check, no health tracking
DriverState state() const;
DriverState driverState() const;     // Compatibility alias for state()
bool isOnline() const;
bool controlStateDirty() const;
Status controlStateError() const;
```

### Drawing

```cpp
void clear();
void fill();
void setPixel(int16_t x, int16_t y, bool on = true);
bool getPixel(int16_t x, int16_t y) const;
void drawHLine(int16_t x, int16_t y, int16_t w, bool on = true);
void drawVLine(int16_t x, int16_t y, int16_t h, bool on = true);
void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, bool on = true);
void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, bool on = true);
void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, bool on = true);
void drawCircle(int16_t cx, int16_t cy, int16_t r, bool on = true);
void fillCircle(int16_t cx, int16_t cy, int16_t r, bool on = true);
Status drawBitmap(int16_t x, int16_t y, const uint8_t* bmp, int16_t w, int16_t h, size_t bitmapSizeBytes, bool on = true);
void drawBitmap(int16_t x, int16_t y, const uint8_t* bmp, int16_t w, int16_t h, bool on = true);
void drawChar(int16_t x, int16_t y, char c, bool on = true);
int16_t drawText(int16_t x, int16_t y, const char* str, bool on = true);
int16_t drawTextN(int16_t x, int16_t y, const char* data, size_t length,
                  bool on = true);
static int16_t getTextWidth(const char* str);
static int16_t getTextWidthN(const char* data, size_t length);
void fillCheckerboard(uint8_t size = 1);
void fillVerticalStripes(uint8_t width = 1);
void fillHorizontalStripes(uint8_t height = 1);
```

### Display Control

```cpp
Status setContrast(uint8_t contrast);      // 1..255; 0 is invalid
Status setBrightness(uint8_t brightness);  // Alias for setContrast()
Status setInvert(bool invert);
Status setFlipX(bool flip);
Status setFlipY(bool flip);
Status setSleep(bool sleep);
bool isSleeping() const;
Status setAllPixelsOn(bool allOn);
Status startHorizontalScroll(bool left, uint8_t startPage, uint8_t endPage,
                             ScrollSpeed speed = ScrollSpeed::FRAMES_5);
Status startVerticalScroll(bool left, uint8_t startPage, uint8_t endPage,
                           ScrollSpeed speed, uint8_t verticalOffset);
Status startScroll(const ScrollSetup& setup);
Status scrollContent(bool left, uint8_t startPage, uint8_t endPage,
                     uint8_t startColumn = 0, uint8_t endColumn = 127);
Status stopScroll();
Status setVerticalScrollArea(uint8_t topFixedRows, uint8_t scrollRows);
Status setFadeMode(FadeMode mode, uint8_t interval = 0);
Status setZoom(bool enable);
```

The blocking scroll helpers are advanced compatibility calls. Shared-bus
owners use the cooperative scroll-operation admissions listed under Lifecycle.

### Raw Command Access

```cpp
Status sendCommand(uint8_t command);
Status sendCommand2(uint8_t command, uint8_t argument);
Status sendCommand3(uint8_t command, uint8_t argument1, uint8_t argument2);
Status sendCommandList(const uint8_t* commands, size_t length); // 0..32 bytes
```

Raw writes use at most one callback. See Command Passthrough for the effects
on modeled panel state.

### Deprecated Compatibility Storage And Helpers

```cpp
void setAutoSleep(uint32_t inactivityMs);
void touch();
void setUserPageCount(uint8_t count);
void setActiveUserPage(uint8_t page);
uint8_t getActiveUserPage() const;
uint8_t getUserPageCount() const;
void setPageCycleInterval(uint32_t intervalMs);
```

The timer/page methods remain for source compatibility, but they store values
only. They never cause drawing, `touch()`, or `tick()` to admit I2C work.

### Flush Control

```cpp
Status requestFlush();
Status requestFlushRect(int16_t x, int16_t y, int16_t w, int16_t h);
bool isFlushing() const;
Status pollFlush(uint32_t nowMs, uint8_t maxInstructions,
                 uint16_t byteBudget);
FlushStatus getFlushStatus() const;
Status lastError() const;
void clearLastError();
void clearError();                    // Compatibility alias
Status waitFlush(uint32_t nowMs, uint32_t timeoutMs = 0);
```

`waitFlush()` uses the supplied `nowMs` as its start, including zero.
A zero `timeoutMs` selects `Config::flushTimeoutMs`, falling back to 5,000 ms
if both are zero. Provide an advancing `Config::nowMs` on the same monotonic
timebase to enforce an elapsed-time deadline. The helper checks elapsed time
before each tick and clips each callback timeout to the remaining budget.
With a missing or stalled clock, transfers can still progress. A finite
guard returns `TIMEOUT` if neither time nor work advances. The helper yields
between polls only when a `cooperativeYield` hook is configured.

### Page Buffer Mode

```cpp
bool isPageBufferMode() const;
Status firstPage();
bool nextPage();
bool isPageIterating() const;
uint8_t currentPageIndex() const;
uint8_t totalPages() const;
int16_t pageBufferYOffset() const;
```

`currentPageIndex()` is a RAM-window index, not always a physical GDDRAM page.
The first physical page is `currentPageIndex() * pageBufferPages`, and
`pageBufferYOffset()` is that page's first absolute pixel row. Drawing calls take
absolute panel coordinates in every window; never add the offset to them.

### Framebuffer And Dirty Tracking

```cpp
uint8_t* getBuffer();
const uint8_t* getBuffer() const;
size_t getBufferSize() const;
void markDirty(uint8_t page, uint8_t minCol = 0, uint8_t maxCol = 255);
void markAllDirty();
void markDirtyRect(int16_t x, int16_t y, int16_t w, int16_t h);
void clearDirty();                    // Force-clear escape hatch
Status clearDirtyIfIdle();            // Preserves active/failed retry state
bool isDirty() const;
```

After a direct framebuffer edit, call a dirty-marking helper so the next flush
includes the affected bytes. Clearing dirty flags discards pending updates.
Use `clearDirtyIfIdle()` to protect active transfers and retained retry data.

## Threading Model

The driver is not internally thread-safe. Use one owner task, or externally
serialize every access to an instance. Public APIs are task-context only and
must not be called from ISRs. Transport callbacks must not re-enter the same
driver instance.

## Resource Ownership

- **I2C bus**: Application owns the bus; library uses callback only
- **Framebuffer**: Library may allocate once in `attach()`/`begin()`, or use a
  caller-owned external buffer; steady operation allocates nothing
- **Pins**: Application configures; library has no pin knowledge

## ESP-IDF Usage

The driver can be consumed as an ESP-IDF component. Applications own the
`i2c_master_bus_handle_t` and `i2c_master_dev_handle_t`, then provide callbacks
through `Config::i2cWrite`, `Config::nowMs`, and `Config::cooperativeYield`.
`examples/espidf_basic` is a native application with the diagnostic console, and
`examples/common/Ssd1315Bus.h` shows the write callback. `Config::i2cTimeoutMs` is
the limit of one callback, possibly reduced by an operation deadline. See
[docs/IDF_PORT.md](docs/IDF_PORT.md).

## Building

The two normal Arduino environments pin pioarduino `55.03.311`, which
provides Arduino-ESP32 3.3.11 and ESP-IDF libraries 5.5.5. The ESP32-S3
environment uses the exact `esp32-s3-devkitc1-n16r8` board definition (16 MB
flash, 8 MB octal PSRAM). The ESP-IDF component needs ESP-IDF 5.5.5 or newer;
CI builds the native example for S2/S3 with v5.5.5 and v6.1.
An Arduino build uses bundled ESP-IDF libraries; it does not validate the
native ESP-IDF example. That example needs its own `idf.py` build below.

On Windows, use `scripts/pio.cmd`. It resolves the current user's
VS Code-managed PlatformIO Core under `%USERPROFILE%` and never installs a
second Core. If that installation or one of its toolchains is incomplete, the
wrapper fails visibly; repair the global installation instead of adding a
compiler-path workaround to this library. On other operating systems, replace
`.\scripts\pio.cmd` below with an existing `pio` command.

```powershell
# Build default example
.\scripts\pio.cmd run

# Build specific environment
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev

# Run host tests of the driver, and of the shipped console with a model of the panel
.\scripts\pio.cmd test -e native -e native_console

# Generate public API documentation (Doxygen + Graphviz); warnings fail
doxygen Doxyfile

# In an activated ESP-IDF environment, build one selected target
idf.py -C examples/espidf_basic set-target esp32s3
idf.py -C examples/espidf_basic build

# Upload
.\scripts\pio.cmd run -t upload -e esp32s3dev
```

Use `esp32s2` instead of `esp32s3` for the other supported native target.
For the complete CI matrix, repeat in clean ESP-IDF v5.5.5 and v6.1
environments with separate build/configuration state for each SDK/target pair.
See [the IDF guide](docs/IDF_PORT.md).

## Validation

```powershell
python tools/check_core_timing_guard.py
python tools/check_driver_tables.py
python tools/check_cli_contract.py
python tools/check_idf_example_contract.py
python tools/testkit/check_copy.py
python scripts/generate_version.py check
python -B tools/test_generate_version.py
python tools/testkit/check_results.py
python -B tools/test_ssd1315_plan.py
python -B tools/test_package_contents.py
python tools/run_ssd1315_hil.py --bench docs/hil/bench.example.json --dry-run --full
python tools/run_ssd1315_hil.py --bench docs/hil/bench.example.json --dry-run --full --plan picture
.\scripts\pio.cmd test -e native -e native_console
.\scripts\pio.cmd run -e esp32s3dev
.\scripts\pio.cmd run -e esp32s2dev
.\scripts\pio.cmd pkg pack
python tools/check_package_contents.py
doxygen Doxyfile
$version = (Get-Content -Raw library.json | ConvertFrom-Json).version
tar -tf "SSD1315-$version.tar.gz"
```

Remove the generated package tarball after local validation unless you are
preparing a release artifact.

## Production Readiness Notes

- Core code is framework-neutral and transport-injected; Arduino `Wire`, ESP-IDF bus handles, reset GPIO, locks, and timeout policy belong to application adapters/examples.
- `attach()`, `detach()`, `end()`, and destruction are zero-I2C. Production bus
  owners schedule explicit initialize/flush/sleep/wake/resync/shutdown jobs and
  normally allow one transaction per poll. `begin()` and `recover()` are
  blocking compatibility facades over that same state machine.
- Each transport callback returns one terminal `TransportResult`, permits at
  most one physical transaction, and never retries. `OK` confirms the complete
  physical transaction. The core never locks. A callback may apply application-
  owned serialization within the supplied timeout, but must not recursively
  reacquire a lock already held by its caller; neither core nor callback may
  retry, recover, or replay an ambiguous OLED write.
- Controller command, timing, power-sequence, and module facts used by the
  driver are kept in
  [docs/SSD1315_CONTROLLER_REFERENCE.md](docs/SSD1315_CONTROLLER_REFERENCE.md).
- Hardware `RES#` sequencing is board-owned; `recover()` is software
  reinitialization only.
- Failed multi-command controls and successful raw passthrough invalidate cached
  panel state; use a full resync before relying on modeled controls/power.
- Failed framebuffer flushes preserve dirty GDDRAM data for retry.
- Driver instances are not thread-safe and public APIs are not ISR-safe. Shared-bus users must serialize access externally.
- OLED panels can retain static content or age unevenly. For production UI, avoid long-lived high-contrast static screens, dim inactive displays, and use sleep/blanking where the product allows it.

## Hardware Compatibility

The primary target is a 128x64 SSD1315 I2C panel with a matching electrical
profile. The following limits are part of the current API:

| Area | Supported scope and limitation |
| --- | --- |
| Controller | SSD1315 only. The default profile sends SSD1315-specific `SET_IREF`; no SSD1306 compatibility profile is implemented. |
| Geometry | Software accepts widths `1..128` and heights `16..64` in steps of 8. Flushes use GDDRAM columns `0..width-1`; modules requiring a nonzero column offset need a separate implementation and validation. Accepted geometry does not establish module compatibility. |
| Hardware scroll | The short calls require width 128 and return `UNSUPPORTED` on narrower panels. `startScroll()` takes the columns of the panel; the data sheet names 128 columns as the design case. |
| Page-buffer recovery | `startResync()` and `recover()` require a full framebuffer. With a page buffer, initialize off, render/flush every window, then explicitly wake. |
| Module wiring | Select power, COM pins, remap and IREF for the actual module. Profiles do not discover wiring or controller identity. |

Serial hardware-in-the-loop evidence for ESP32-S3 and ESP32-S2 is recorded in
[docs/SSD1315_HARDWARE_VALIDATION.md](docs/SSD1315_HARDWARE_VALIDATION.md).
Those dated runs come from an older runner and console. They record the completion of
commands for their exact source and setup, as the serial port showed it; they do not qualify later revisions, native
ESP-IDF hardware, or cooperative bus-owner scheduling. Panel identity, visual,
electrical, fault/recovery, reset-pin, and representative multi-unit soak results
remain open before field-grade qualification. Use
[docs/SSD1315_HIL_RUNBOOK.md](docs/SSD1315_HIL_RUNBOOK.md) to record them.

## Documentation

- [CHANGELOG.md](CHANGELOG.md) - release history
- [CONTRIBUTING.md](CONTRIBUTING.md) - contribution and validation requirements
- [SECURITY.md](SECURITY.md) - supported-release and security reporting policy
- `AGENTS.md` - repository engineering rules
- [docs/DOCUMENTATION.md](docs/DOCUMENTATION.md) - documentation map and evidence policy
- [docs/RELEASING.md](docs/RELEASING.md) - release procedure
- `examples/README.md` - the diagnostic console
- [docs/IDF_PORT.md](docs/IDF_PORT.md) - ESP-IDF component and example notes
- [docs/SSD1315_CONTROLLER_REFERENCE.md](docs/SSD1315_CONTROLLER_REFERENCE.md) - controller and module facts the driver relies on
- [docs/SSD1315_HIL_RUNBOOK.md](docs/SSD1315_HIL_RUNBOOK.md) - how to test a board
- [docs/SSD1315_HARDWARE_VALIDATION.md](docs/SSD1315_HARDWARE_VALIDATION.md) - hardware evidence ledger

## License

MIT License. See [LICENSE](LICENSE) for details.
