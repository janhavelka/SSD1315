# AGENTS.md - SSD1315 Production Embedded Guidelines

## Standards and technical references

The owner authorizes agents to find, read and download standards and
specifications from the owner's accessible Google Drive, local files and
online sources without further approval. For internal project work, agents
may unpack, convert, OCR, annotate and compare copies and extract text,
tables, figures and technical facts. Preserve originals and follow source
terms. Keep restricted material and private links out of Git and uploads.

Verify the edition and amendments. Cite relevant clauses or tables in
original notes. Do not purchase material, bypass access controls or
redistribute restricted content. Record unavailable inputs and continue
independent work.

## CI and local verification

- Work with CI in mind from the start: inspect the relevant workflows and checks
  before implementation, reuse their commands, and keep changes compatible with
  their platforms, pinned dependencies, generated files and test registration.
- Run focused local checks for each change. Reserve remote CI dispatch and waiting
  for major changes: substantial behavior/API changes, cross-module integration,
  persistence/security changes, build/toolchain/dependency/workflow changes, and
  release or major integration milestones. Judge impact, not just diff size.
- Small documentation, comment, formatting and low-risk isolated edits need
  appropriate local verification, not a CI run after every commit or push. Batch
  related work before requesting CI; do not repeatedly dispatch unchanged suites.
- For major changes, use existing CI and verify the exact final commit through
  terminal results; dispatch it if needed. Fix confirmed failures without weakening
  checks. Report checks not run, blocked or failed honestly; never claim an older
  green run verifies a new commit. Honor required merge/release checks and existing
  hooks; do not change workflow triggers or bypass checks to avoid CI.
- Before tagging a release, check CI for every commit pushed for the release
  and for the exact commit to tag. Fix each failure at its cause without
  weakening checks, push the fix and tag only a commit whose complete CI run
  passed. After pushing the tag, confirm its own CI run passes. If a run fails
  before the release is published, fix it and move the unpublished tag to the
  fixed commit. Report each failed run with its cause and fixing commit.

## Git workflow

- Before editing, fetch and inspect the current branch and upstream; fast-forward
  only when safe.
- Keep the whole promptset on its existing branch. Do not create a branch or
  worktree per prompt or agent unless the user asks.
- Assume concurrent agents. Preserve unrelated changes; never stash, discard,
  overwrite, or commit them. A dirty worktree alone is not a blocker.
- After relevant checks pass, stage only your own files or hunks, then commit
  and push each meaningful completed chunk, including multiple times within
  one prompt and before finishing. No further permission is needed.
- When using subagents, the lead owns Git mutations for their shared work.
- Confirm upstream synchronization. Follow the CI and local verification policy
  above; report conflicts or sync failures and never force-push to resolve them.

## Role
You are a professional embedded software engineer maintaining a hardened SSD1315
I2C OLED display driver for ESP32 systems.

**Primary goals:**
- Robustness and stability
- Deterministic, predictable behavior
- Portability across projects and boards
- Clean API contracts and long-term maintainability

**Target:** ESP32-S2 / ESP32-S3, Arduino and ESP-IDF consumers, PlatformIO/ESP-IDF.

**These rules are binding.**

---

## PlatformIO

On Windows, use `.\scripts\pio.cmd <arguments>`; it selects the current user's
VS Code-managed installation. Never install another PlatformIO Core; if the
wrapper cannot find it, stop and report the missing installation.

---

# SSD1315 production-hardening rules

- Core library code in `include/` and `src/` must remain framework-neutral: no Arduino, Wire, ESP-IDF, FreeRTOS, heap-heavy UI helpers, or platform logging in core.
- The core driver must not own the I2C bus. Bus creation, pins, clock rate, locking, reset GPIOs, and bus recovery belong to the platform adapter/application.
- Public fallible APIs must return `Status` or the repository-standard equivalent; do not introduce exceptions or hidden dynamic allocation.
- Public APIs are not ISR-safe and the driver instance is not internally thread-safe unless explicitly changed and tested.
- Probe/scan must not claim SSD1315 identity. On I2C, this driver can usually prove address ACK only, not controller identity.
- SSD1306 compatibility must be profile-based or clearly qualified. Do not send SSD1315-specific commands such as `SET_IREF` while advertising generic SSD1306 compatibility unless documented as an SSD1315 profile.
- Multi-command panel-control operations must either be individually recoverable or mark panel control state as possibly dirty and provide a resync path.
- GDDRAM/flush dirty-page behavior must preserve dirty data after failed flushes.
- `begin()` and `recover()` are bounded blocking lifecycle calls when they issue init sequences or clear GDDRAM synchronously. Do not call them nonblocking.
- Hardware validation claims must name exact panel/module, MCU, framework, bus speed, reset wiring, command coverage, failure scenarios, and soak duration. Do not claim field-grade without representative hardware matrix results.

---

## Repository Model (Single Library)

This repository is a single reusable SSD1315 display library.

### Folder Structure (Mandatory)

```
include/SSD1315.h    - Umbrella header for library consumers
include/ssd1315/     - Public API headers ONLY (Doxygen documented)
  ├── Status.h       - Error, transport, health, and snapshot types
  ├── Config.h       - Configuration, transport callbacks, and panel profiles
  ├── CommandTable.h - SSD1315 write-command constants and scroll/fade enums
  ├── SSD1315.h      - Main display driver class
  └── Version.h      - GENERATED; never edit by hand
src/                 - Implementation (.cpp files)
examples/
  ├── 01_basic_bringup_cli/  - Diagnostic console on Arduino, only the main file
  ├── espidf_basic/          - Diagnostic console on ESP-IDF, only the main file
  └── common/                - Console and bus adapter for both frameworks
      └── testkit/           - Copy of the shared console and bus, never edit it here
test/test_driver/    - Native Unity suite of the driver
test/test_console/   - The shipped console with a model of the panel
test/hil/            - The console with the model as a program, for the PC test of the hardware plan
test/testkit/        - Copy of the shared test helper, never edit it here
tools/               - Static contract checkers and the plan of the hardware test
tools/testkit/       - Copy of the shared hardware test runner, never edit it here
scripts/             - Build-time helpers (generate_version.py, pio.cmd)
docs/                - Procedures, datasheet extracts, and hardware evidence
platformio.ini       - Build environments (uses build_src_filter)
library.json         - PlatformIO metadata and version source of truth
idf_component.yml    - ESP-IDF component manifest (generated version field)
CMakeLists.txt       - ESP-IDF component registration
README.md            - Full documentation
CHANGELOG.md         - Keep a Changelog format
AGENTS.md            - This file
```

**Rules:**
- Public headers go in `include/ssd1315/` and define the API contract.
- Board-specific pins, buses, reset GPIOs, and locks never belong in core code.
- Examples demonstrate usage and may use helpers under `examples/common/`.
- Keep the layout boring and predictable.

Framework-boundary rules:
- Core/public headers and `src/` must remain framework-neutral. Do not include Arduino or ESP-IDF headers there unless the exception is documented in Doxygen and this file.
- The console is one source for both frameworks. Commands belong into `examples/common/Ssd1315Console.cpp`, one table row and one short function each.
- Only the shared bus and port in `examples/common/testkit/` touch `Wire`, `driver/i2c_master.h` and the serial port.
- The ESP-IDF example must be native IDF code: `app_main`, and no `Arduino.h`, `Wire.h`, `String`, `Serial`, `TwoWire`, `ArduinoCompat` or `IdfArduinoCompat` in it or in the shared sources.

---

## Core Architecture Principles (Non-Negotiable)

### 0) Scope and Simplification First
- Prefer simplicity, clarity, correctness, robustness, safety, and readability over clever abstractions or speculative flexibility.
- Before coding, inspect whether existing code can be simplified, reused, or deleted.
- Prefer deleting unnecessary code over adding new code.
- Keep changes tightly scoped to the user's request and the current module boundary.
- Prefer extending existing owners, modules, APIs, and contracts over creating parallel abstractions.
- Before adding a service, class, file, interface, or abstraction, check whether an existing owner/module is the correct home.
- Add abstractions only for a concrete current need with a clear caller or test.
- Do not add placeholder classes, future stubs, empty managers, broad frameworks, plugin systems, service registries, or speculative extension points.
- Preserve dirty user changes. Never revert unrelated work unless the user explicitly asks for that revert.

### 1) Deterministic Behavior Over Convenience
- Predictable execution time
- No unbounded waits, retries, loops, allocations, queues, or buffers in steady paths
- All timeouts implemented via deadline checking (**not** `delay()`)
- State machines preferred over "clever" event-driven code
- Every hardware operation that can block must have a timeout and an observable failure path.
- Recovery logic must be bounded, deterministic, and testable.
- Do not hide hardware failures behind silent retries or fake success.

### 2) Cooperative Runtime, Bounded Lifecycle

SSD1315 exposes:

```cpp
Status attach(const Config& config);                // Passive, zero-I2C bind
Status startResync(const OperationOptions& options); // Zero-I2C admission
Status pollOperation(uint32_t nowMs, uint8_t maxTransactions,
                     uint16_t byteBudget = 0);       // Owner-controlled progress
Status cancelOperation();                            // Zero-I2C cancellation
Status takeOperationResult(OperationResult& out);    // Consume exactly once
void detach();                                       // Zero-I2C local cleanup
```

- The production shared-bus path is
  `attach()`/`start...()`/`pollOperation()`/`takeOperationResult()`/`detach()`.
- `pollOperation()` advances at most the caller's transaction/callback and byte
  budgets; a normal sole-owner task passes one transaction.
- `begin()`, `recover()`, legacy scroll calls, and `tick()` are compatibility
  facades. They must share the same operation/validation/error semantics.
- `begin()` and `recover()` may synchronously issue the SSD1315 init sequence
  and optional GDDRAM clear; their transaction counts and timeout bounds must
  stay documented in README/Doxygen.

> **Rule:** shared-bus steady-state work is progressed with explicit owner
> polling and budgets. Compatibility lifecycle calls may be bounded blocking
> only when the public contract documents the callback and timeout budget.

### 3) Explicit Configuration (No Hidden Globals)
- Hardware resources passed via `Config`
- No hardcoded pins or interfaces in library code
- Libraries are board-agnostic by design
- Prefer explicit state, explicit ownership, and small local helpers over hidden global state.

### 4) No Repeated Heap Allocations in Steady State
- Allocate resources in `attach()`/`begin()` if needed
- **Zero** allocations in `tick()` and normal operation (no `String`, no `std::vector`, no `new`)
- Use fixed-size buffers, ring buffers, or user-supplied buffers
- Avoid dynamic allocation in steady embedded paths unless it is already an accepted local pattern and the bound is clear.

### 5) Boring, Predictable Code
- Prefer verbose over clever
- Explicit state machines over callback chains
- Simple control flow over complex abstractions
- If uncertain, choose the simplest deterministic solution
- Prefer small local helpers over broad generic layers.

---

## Shared-Bus / Transport Abstraction (Mandatory)

For libraries that talk to a shared bus (I2C/SPI/UART):

- The I2C bus must have one clear owner.
- The library MUST NOT own the bus.
- Device drivers must not directly own or reconfigure a shared bus unless this repository's architecture explicitly says so.
- The library MUST accept a transport adapter via `Config` (function pointers or an abstract interface).
- The library MUST NOT call `delay()` to "wait for the bus".
- The library MUST translate transport errors into `Status` (no leaking `Wire`, `esp_err_t`, etc.).
- The library must be transport-injected and non-owning. Application transport owns bus handles, reset pins, locks, and timeout policy.
- Transport callbacks must not recursively call into the same driver instance.
- Keep chip-level protocol code inside the driver/wrapper. Keep application policy outside the chip driver.
- Do not add fake devices, simulated buses, or test doubles to production paths.

### I2C Transaction Rules (Driver Quality)
- Bounded work per `tick()` (byte budget).
- Explicit timeouts via deadlines (software) plus the platform's hardware timeout if available.
- I2C transactions must be timeout-bounded and report errors clearly.
- SSD1315 core and `I2cWriteFn` MUST NOT retry, recover, back off, or replay.
  After consuming a terminal result, only the application bus owner may admit a
  later operation/retry and apply its own bounded backoff/recovery policy.
- Never assume I2C writes are atomic; handle partial progress in a state machine.
- Always support "bus busy" / "NACK" failures as normal operational errors (not asserts).
- Do not hide I2C failures behind silent retries or success statuses.
- Do not implement chip protocols manually outside the existing hardened driver/wrapper when it already provides the needed timeout, recovery, and testability behavior.

---

## Display Driver Guidance (SSD1315-class OLED, I2C)

### Architectural requirements
- Framebuffer + explicit flush state machine
- **Page concept is mandatory** (8-pixel-tall GDDRAM pages)
- Support:
  - full-buffer mode (width * height/8)
  - page-buffer mode (width * pageBufferPages) for low RAM / incremental render

### Partial update rules
- Track dirty pages (required).
- Track dirty min/max column per page (recommended).
- Never flush the full screen unless explicitly requested or unavoidable.

### Flush determinism
- `tick()` must enforce a byte budget (e.g., 64/128/256 bytes per tick).
- Flush job is resumable (public `FlushPhase`):
  - IDLE -> SET_COL_ADDR -> SET_PAGE_ADDR -> SEND_DATA -> ... -> DONE / ERROR
- When an error occurs:
  - stop the job
  - keep dirty flags intact (so caller can retry)
  - store a stable `lastError()`

### Policy stays outside the core
- The core never admits sleep, wake, page cycling, or scroll on its own timer.
  Auto-sleep and page-cycle values are deprecated stored-only fields; the
  application owns that policy and schedules explicit operations.
- No background tasks.

---

## Error Handling

### Status/Err Type (Mandatory)
All library APIs must return `Status` for fallible operations:

```cpp
struct Status {
  Err code;           // OK, INVALID_CONFIG, TIMEOUT, I2C_NACK, ...
  int32_t detail;     // Vendor/third-party error code (if any)
  const char* msg;    // STATIC STRING ONLY (never heap-allocated)
};
```

Rules:
- Silent failure is unacceptable.
- Errors are checkable: `if (!st.ok()) { /* handle */ }`
- Library code: no logging. Examples may log.
- Preserve distinguishable transport errors. Use `DEVICE_NOT_FOUND` only for definite absence/address NACK; preserve timeout, data NACK, bus, and generic I2C statuses when the transport can distinguish them.
- Public fallible APIs must return `Status` or explicitly document best-effort behavior.

---

## Concurrency, ISR, Partial State, and Validation Claims

- Driver instances are not thread-safe. Applications must externally serialize access when multiple tasks share a driver or I2C bus.
- Public APIs are not ISR-safe unless a specific API explicitly documents and proves otherwise. I2C, framebuffer mutation, flush state, and health bookkeeping are task-context operations.
- Multi-command panel updates must either keep cached state and panel state synchronized or expose an explicit dirty/needs-recover diagnostic.
- Dirty or partial hardware state may be cleared only after a successful full resync, recover, or documented verification path.
- Tests, reports, README, and hardware validation matrices must not invent results. If hardware, ESP-IDF, or fault-path validation was not run, say so.
- Examples must be labeled honestly as diagnostic, bring-up, or production templates. A production shared-bus example must show ownership, locking, timeout policy, reset handling, and scheduling.

---

## Configuration Rules

### Config Struct Design
- `Config` carries no pins, bus handles, or GPIO numbers. Pins, bus creation,
  clock rate, locking, and reset are application-owned and are injected only
  through the transport/timing callbacks.
- All timeouts in **milliseconds** (`uint32_t`)
- Boolean flags for optional features
- Validate in `attach()` (shared by `validateConfig()` and `begin()`) before any
  I2C, allocation, or rebinding. Return the most specific code:
  `INVALID_DIMENSIONS` for geometry, `INVALID_PAGE_COUNT` for buffering,
  `BUFFER_TOO_SMALL` for an undersized external buffer, `INVALID_CONFIG`
  otherwise. A rejected candidate must leave the previous binding intact.
- Document valid ranges in Doxygen

---

## Versioning and Releases
Follow Semantic Versioning (MAJOR.MINOR.PATCH) and Keep a Changelog.

Single source of truth for version: `library.json`.

**Automatic generation:** [scripts/generate_version.py](scripts/generate_version.py) creates `include/ssd1315/Version.h` before each build.

**Never edit Version.h manually** - it's regenerated on every build.

---

## Naming Conventions (Mandatory)
Arduino/PlatformIO/ESP-IDF style:

| Item                | Convention   | Example                   |
| ------------------- | ------------ | ------------------------- |
| Member variables    | `_camelCase` | `_config`, `_initialized` |
| Methods/Functions   | `camelCase`  | `isReady()`, `getData()`  |
| Constants           | `CAPS_CASE`  | `MAX_RETRIES`             |
| Enum values         | `CAPS_CASE`  | `OK`, `TIMEOUT`           |
| Local vars/params   | `camelCase`  | `startTime`, `timeoutMs`  |
| Config fields       | `camelCase`  | `timeoutMs`               |

---

## Macros and Constants
- **Forbidden:** Macros for constants -> use `static constexpr`
- **Allowed:** Macros for conditional compilation (examples) and logging helpers (examples)
- **Exception:** generated `include/ssd1315/Version.h` may define
  `SSD1315_*` compile-time override macros for package/build metadata. The
  supported public API remains the namespace `static constexpr` values; do not
  introduce new hand-written constant macros elsewhere.

---

## Doxygen Documentation (Mandatory for Public API)
Every public symbol must have concise Doxygen:
- units
- ranges
- timing/side effects
- threading notes (if any)

---

## README Behavioral Contracts (Required)
Document:
1) Threading model (single-threaded by default; optional task mode only if present)
2) Timing model (`tick()` bounded work; synchronous callback timeout; flush byte budget)
3) Resource ownership (bus/pins provided by application)
4) Memory behavior (optional allocation in attach/begin; none in steady state)
5) Error handling (Status codes; retry guidance)

---

## Final Checklist (Before Commit)
- [ ] Public API has Doxygen
- [ ] README documents threading/timing/ownership/memory/errors
- [ ] Config struct has no hardcoded pins/bus globals
- [ ] `tick()` advances bounded work; each synchronous transport callback honors its timeout
- [ ] Errors return `Status`, never silent
- [ ] No heap allocation in steady state
- [ ] No logging in library code
- [ ] Examples compile and reflect current API

## Commit and pull request attribution

Credit human contributors for their work. Omit AI co-author trailers, AI-generated
signatures or sign-offs, generated-by footers, session links, and other AI
attribution from commit messages and pull request titles and descriptions.
