/**
 * @file SSD1315.h
 * @brief Main SSD1315 OLED display driver class.
 *
 * Hardened I2C driver for SSD1315 OLED displays.
 * Supports partial updates, page-buffer mode, and deterministic tick-based flushing.
 *
 * ## Features
 * - Full buffer or page-buffer memory modes
 * - Dirty tracking with partial flush support
 * - Cooperative panel operations with caller-controlled transaction budgets
 * - Hardware scroll and display effects
 * - Test patterns for manufacturing
 *
 * ## Threading model
 * Single-threaded only. Call all methods from the same task (typically loop()).
 * Public APIs are not ISR-safe.
 *
 * ## Memory model
 * Allocation is limited to attach()/begin(). Zero heap allocations occur in
 * polling, drawing, control, and steady-state paths.
 *
 * ## Controller contract
 * This library targets SSD1315 I2C OLED controllers. `probe()` is ACK-only and
 * does not prove controller identity. Hardware reset, bus locking, pins, and
 * timeout policy are owned by the application or platform adapter.
 *
 * @see Config.h for configuration options
 * @see CommandTable.h for raw command access
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ssd1315/CommandTable.h"
#include "ssd1315/Config.h"
#include "ssd1315/Status.h"
#include "ssd1315/Version.h"

namespace SSD1315 {

/** @brief Kind of the single active cooperative panel operation. */
enum class OperationKind : uint8_t {
  NONE = 0,   ///< No cooperative operation.
  INITIALIZE, ///< Configure the controller and leave the panel off.
  FLUSH,      ///< Transfer dirty framebuffer ranges.
  SLEEP,      ///< Send DISPLAY_OFF.
  WAKE,       ///< Send DISPLAY_ON and observe the configured non-I2C delay.
  RESYNC,     ///< Initialize off, transfer a full frame, then display it.
  SHUTDOWN,   ///< Display off and disable the configured internal charge pump.
  HORIZONTAL_SCROLL, ///< Deactivate, rewrite if needed, configure and activate horizontal scroll.
  VERTICAL_SCROLL,   ///< Deactivate, rewrite if needed, configure and activate vertical scroll.
  CONTENT_SCROLL     ///< Move a part of the GDDRAM by one column, then wait two frames.
};

/** @brief Observable phase within a cooperative panel operation. */
enum class OperationPhase : uint8_t {
  IDLE = 0,          ///< No active work.
  INITIALIZE_COMMAND,///< Sending one fixed SSD1315 initialization command.
  SET_COL_ADDR,      ///< Setting the next dirty column address range.
  SET_PAGE_ADDR,     ///< Setting the next dirty page address range.
  SEND_DATA,         ///< Sending one bounded framebuffer data transaction.
  DISPLAY_OFF,       ///< Sending DISPLAY_OFF.
  DISPLAY_ON,        ///< Sending DISPLAY_ON.
  DISPLAY_ON_DELAY,  ///< Waiting without I2C for the panel-on interval.
  CHARGE_PUMP_OFF,   ///< Disabling the internal charge pump during shutdown.
  SCROLL_DEACTIVATE, ///< Deactivating hardware scroll before reconfiguration.
  SCROLL_CONFIGURE,  ///< Sending one complete hardware-scroll setup command.
  SCROLL_ACTIVATE,   ///< Activating the configured hardware scroll.
  COMPLETE,          ///< Terminal snapshot phase.
  CONTENT_SCROLL,    ///< Sending the command that moves the content by one column.
  CONTENT_SCROLL_DELAY ///< Waiting without I2C until the GDDRAM may be used again.
};

/** @brief Lifecycle state of a cooperative operation. */
enum class OperationState : uint8_t {
  IDLE = 0,  ///< No active or terminal result is present.
  ACTIVE,    ///< More polling is required.
  SUCCEEDED, ///< Operation completed successfully.
  FAILED,    ///< Operation failed with a terminal error.
  CANCELLED, ///< Caller cancelled the operation without I2C.
  TIMED_OUT  ///< Caller-supplied deadline expired before another transaction.
};

/**
 * @brief Certainty inferred from terminal write-transport outcomes.
 *
 * @note SSD1315 I2C is write-only. These values do not prove controller
 *       identity, register contents, electrical state, or visible panel state.
 * @note Effect certainty and controlStateDirty() are independent diagnostics:
 *       an address NACK can prove no effect for one attempt without restoring
 *       confidence in panel state made uncertain by earlier work.
 */
enum class EffectState : uint8_t {
  NONE = 0,     ///< No transport attempt succeeded; address NACK proves no effect.
  CONFIRMED,    ///< Every requested write returned terminal transport success.
  PARTIAL,      ///< A successful write prefix exists; the full sequence failed.
  INDETERMINATE ///< An ambiguous failed attempt may have affected controller state.
};

/**
 * @brief Admission metadata for a cooperative operation.
 * @note Deadlines limit transport attempts, including time between owner polls.
 *       They do not end the final zero-I2C DISPLAY_ON guard. Config::flushTimeoutMs
 *       independently bounds the framebuffer-transfer phase when nonzero.
 */
struct OperationOptions {
  uint32_t requestId = 0; ///< Nonzero caller identity; adjacent requests must differ.
  bool useDeadline = false; ///< true when deadlineMs bounds transport-attempt phases.
  uint32_t deadlineMs = 0; ///< Absolute monotonic deadline. The first poll makes a time limit of it: at most
                           ///< INT32_MAX ms ahead of that poll, a deadline that is not ahead sends nothing.
};

/** @brief Stable, allocation-free operation progress snapshot. */
struct OperationProgress {
  uint32_t requestId = 0; ///< Caller identity supplied at admission.
  OperationKind kind = OperationKind::NONE; ///< Admitted operation kind.
  OperationPhase phase = OperationPhase::IDLE; ///< Current fixed controller phase.
  OperationState state = OperationState::IDLE; ///< Active or terminal state.
  EffectState effect = EffectState::NONE; ///< Certainty from transport outcomes.
  PanelPowerState power = PanelPowerState::UNKNOWN; ///< Modeled command state.
  uint8_t currentPage = 0; ///< Current physical GDDRAM page, range [0..7].
  uint16_t currentColumn = 0; ///< Next data column, range [0..128].
  uint32_t bytesCompleted = 0; ///< Confirmed framebuffer payload bytes transferred.
  uint16_t dataChunkCount = 0; ///< Confirmed framebuffer data transactions.
  uint16_t transactionCount = 0; ///< Callback invocations; at most one bus transaction each.
  Status status = Status::Ok(); ///< Current terminal/error status or IN_PROGRESS.
};

/**
 * @brief Consume-once terminal result for one cooperative operation.
 * @note The caller owns retrieval through takeOperationResult(). Progress
 *       polling, tick(), and cancelOperation() do not consume this result.
 */
using OperationResult = OperationProgress;

/**
 * @brief Settings of a continuous hardware scroll, see SSD1315::startScroll().
 *
 * The rows of a horizontal scroll are the pages startPage..endPage. The rows of
 * a vertical scroll are those of SSD1315::setVerticalScrollArea().
 */
struct ScrollSetup {
  bool horizontal = true;    ///< One column per step. false: only vertical scrolling.
  bool left = false;         ///< Direction of the horizontal scroll.
  uint8_t startPage = 0;     ///< First page, range [0..(height/8)-1].
  uint8_t endPage = 0;       ///< Last page, range [startPage..(height/8)-1].
  ScrollSpeed speed = ScrollSpeed::FRAMES_5; ///< Frames between two steps.
  uint8_t verticalOffset = 0; ///< Rows per step, less than the rows of the scroll area. 0: only horizontal.
  uint8_t startColumn = 0;   ///< First column that scrolls.
  uint8_t endColumn = 127;   ///< Last column that scrolls, range [startColumn..width-1].
};

/** @brief Convert an operation kind to a library-owned static string. @param kind Value. @return Static string. */
const char* toString(OperationKind kind);
/** @brief Convert an operation phase to a library-owned static string. @param phase Value. @return Static string. */
const char* toString(OperationPhase phase);
/** @brief Convert an operation state to a library-owned static string. @param state Value. @return Static string. */
const char* toString(OperationState state);
/** @brief Convert effect certainty to a library-owned static string. @param effect Value. @return Static string. */
const char* toString(EffectState effect);
/** @brief Convert panel power state to a library-owned static string. @param state Value. @return Static string. */
const char* toString(PanelPowerState state);

/**
 * @brief SSD1315 OLED display driver.
 *
 * Usage (full buffer mode):
 * @code
 * SSD1315::SSD1315 display;
 * SSD1315::Config cfg;
 * cfg.width = 128;
 * cfg.height = 64;
 * cfg.i2cAddress = 0x3C;
 * cfg.i2cWrite = myI2cWrite;
 * cfg.nowMs = myNowMs;
 * cfg.cooperativeYield = myYield;
 * cfg.pageBufferPages = 8;  // Full buffer
 *
 * void setup() {
 *   auto st = display.begin(cfg);
 *   if (!st.ok()) { handleError(st); }
 *   display.clear();
 *   display.drawText(0, 0, "Hello!");
 *   display.requestFlush();
 * }
 *
 * void loop() {
 *   display.tick(nowMs);
 * }
 * @endcode
 *
 * Usage (page buffer mode with owner-controlled polling):
 * @code
 * SSD1315::Config cfg;
 * cfg.pageBufferPages = 1;  // Minimal RAM
 *
 * void setup() {
 *   SSD1315::Status st = display.begin(cfg); // Initializes and leaves panel off.
 *   if (st.ok()) st = display.firstPage();
 *   uint32_t requestId = 1;
 *   while (st.ok() && display.isPageIterating()) {
 *     display.clear();
 *     // Absolute panel coordinates, redrawn identically in every window.
 *     // The driver clips the scene to the active window; do NOT add
 *     // pageBufferYOffset() here or it repeats once per window.
 *     display.drawText(0, 0, "Hello");
 *
 *     SSD1315::OperationOptions flush;
 *     flush.requestId = requestId++;
 *     st = display.startFlush(flush);
 *     while (st.ok() || st.inProgress()) {
 *       st = display.pollOperation(appNowMs(), 1, 128);
 *       if (!st.inProgress()) break;
 *       appCooperativeYield();
 *     }
 *     SSD1315::OperationResult result;
 *     SSD1315::Status take = display.takeOperationResult(result);
 *     if (!take.ok() || !result.status.ok()) {
 *       handleError(take.ok() ? result.status : take);
 *       return;
 *     }
 *     (void)display.nextPage(); // Advance only after consuming flush success.
 *   }
 *   // Admit and poll startWake() after every page window has completed.
 * }
 * @endcode
 *
 * Calls that write to the panel. Registers and GDDRAM are volatile: no wear, no
 * write limit and no permanent function. Only the pixels age while they are lit.
 * A failed write has an unknown effect, see controlStateDirty(). Every other
 * public call writes nothing.
 *
 * | Call | Writes | Undo |
 * | --- | --- | --- |
 * | begin() | Display off and all settings of Config. With a full buffer and Config::clearOnBegin also an empty picture and display on | begin() with other settings, startShutdown() |
 * | recover() | Display off, all settings, the whole framebuffer, display on | Not needed, it restores |
 * | probe() | NOP | Not needed |
 * | pollOperation(), tick() | The next writes of the running operation or flush, listed at its start call | See the start call |
 * | pollFlush(), waitFlush() | The next writes of the running flush | See requestFlush() |
 * | startInitialize() | Later: display off and all settings | begin() with other settings |
 * | startResync() | Later: as recover() | As recover() |
 * | startFlush(), requestFlush(), requestFlushRect() | Later: the changed columns of each changed page | Flush the old picture |
 * | nextPage() | Later: the columns of the RAM window, if no flush of it has run | Flush the old picture |
 * | startSleep(), startWake() | Later: display off, display on | The other one |
 * | startShutdown() | Later: display off and charge pump off | begin() |
 * | startScrollOperation(), startHorizontalScrollOperation(), startVerticalScrollOperation() | Later: scroll stop, the whole framebuffer if the chip needs it, scroll setup and start | stopScroll() and a full flush |
 * | startScroll(), startHorizontalScroll(), startVerticalScroll() | The same at once | stopScroll() and a full flush |
 * | startContentScrollOperation() | Later: some pages move by one column in the GDDRAM | Flush the old picture |
 * | scrollContent() | The same at once | Flush the old picture |
 * | stopScroll() | Scroll stop. The chip may have changed its GDDRAM | Start the scroll again |
 * | setVerticalScrollArea() | Rows that do not scroll and rows that scroll | setVerticalScrollArea() with the old rows |
 * | setSleep() | Display off or on | The other one |
 * | setContrast(), setBrightness() | Contrast | The same call with the old value |
 * | setInvert(), setFlipY(), setAllPixelsOn(), setZoom() | The setting | The same call with the old value |
 * | setFlipX() | The segment remap. Only GDDRAM written later is mirrored | setFlipX() with the old value and a full flush |
 * | setFadeMode() | Fade out or blinking | setFadeMode() with FadeMode::OFF |
 * | sendCommand(), sendCommand2(), sendCommand3(), sendCommandList() | The given bytes, without checks | recover(), or a new page-buffer start |
 *
 * Times. A limit counts from the first poll of its operation or flush. The last
 * poll may come up to 49.6 days (2^32 ms less one minute) after the first one. A
 * clock that goes back by up to one minute counts as a clock that stands still. A
 * configured wait or limit above 2^32 ms less two minutes counts as this time.
 * Do the first poll of an operation with a deadline less than 24.8 days (2^31 ms)
 * after the deadline: later the same number means a time that is still to come.
 * A direct call takes at most its number of callbacks times Config::i2cTimeoutMs.
 *
 * @warning Instances are not internally thread-safe. Externally serialize all
 *          access, including framebuffer mutation and operation polling.
 * @warning Public APIs are task-context APIs and are not ISR-safe.
 */
class SSD1315 {
 public:
  /// @brief Maximum supported display width
  static constexpr uint8_t MAX_WIDTH = 128;
  /// @brief Maximum supported display height
  static constexpr uint8_t MAX_HEIGHT = 64;
  /// @brief Maximum number of pages (MAX_HEIGHT / 8)
  static constexpr uint8_t MAX_PAGES = 8;

  /**
   * @brief Default constructor.
   */
  SSD1315();

  /**
   * @brief Destructor. Releases owned memory and performs no I2C.
   */
  ~SSD1315() noexcept;

  // Non-copyable
  SSD1315(const SSD1315&) = delete;
  SSD1315& operator=(const SSD1315&) = delete;
  SSD1315(SSD1315&&) = delete;
  SSD1315& operator=(SSD1315&&) = delete;

  // ========================================================================
  // Lifecycle
  // ========================================================================

  /**
   * @brief Validate and bind configuration without performing I2C.
   *
   * Candidate validation and allocation are completed before replacing an
   * existing binding. A rejected candidate leaves the prior binding intact.
   *
   * @param config Transport, profile, limits, timing, and framebuffer binding.
   * @return Ok on success or a configuration/allocation error.
   * @note May allocate one framebuffer when externalBuffer is null. No I2C,
   *       retry, delay, logging, or bus recovery occurs.
   * @note Rebinding is rejected while cooperative work is active, its terminal
   *       result is unconsumed, or a legacy flush is active. detach() is the
   *       explicit local-state discard path.
   * @warning A successful binding clears the complete selected framebuffer,
   *          including caller-owned Config::externalBuffer storage.
   */
  Status attach(const Config& config);

  /**
   * @brief Release the binding and owned memory without performing I2C.
   * @note Cancels/discards any local operation state. Call startShutdown() and
   *       consume its result first when physical panel shutdown is required.
   */
  void detach() noexcept;

  /**
   * @brief Check whether a validated transport/buffer binding is present.
   * @return true after successful attach()/begin() and before detach()/end().
   */
  bool isAttached() const { return _attached; }

  /**
   * @brief Validate a candidate configuration without allocation or I2C.
   * @param config Candidate transport, geometry, capacity, and buffer contract.
   * @return Ok when attach() can accept the values, otherwise a stable error.
   */
  Status validateConfig(const Config& config) const;

  /**
   * @brief Start cooperative controller initialization, leaving the panel off.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; performs no I2C.
   * @note Successful completion requires exactly 17 transport callbacks, with
   *       Config::maxWriteBytes below 9 up to 3 more.
   * @note Initialization disables fade/blink, zoom, scrolling and all-pixels-on,
   *       and resets the scroll area to top row 0 and the configured height.
   *       Runtime fade/zoom/scroll-area settings are not replayed.
   * @note The first attempted command ends page iteration, including on failure
   *       or later cancellation. Restart firstPage() after initialization and
   *       write every window before wake. Zero-attempt cancellation preserves
   *       the existing iteration.
   */
  Status startInitialize(const OperationOptions& options);
  /**
   * @brief Start a cooperative dirty-framebuffer flush with confirmed power.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; performs no I2C.
   * @note An empty flush completes on poll with zero transfers. Consume its
   *       result before calling nextPage().
   * @note With one transaction per poll, each dirty page/window uses two
   *       address callbacks plus ceil(dirtyColumns/P) data callbacks, where
   *       P=min(poll byteBudget, maxWriteBytes-1). With multi-transaction polls,
   *       the byte budget is shared and exact chunk count depends on poll
   *       boundaries; it never exceeds one data callback per dirty byte.
   * @note When building a missing full-frame baseline, failure or cancellation
   *       re-dirties the complete full buffer for a caller-admitted retry.
   *       In page-buffer mode, retry the retained window and complete the
   *       iteration; a remap or initialization requires a new full iteration.
   * @note Config::flushTimeoutMs also applies unless set to zero; supplying an
   *       OperationOptions deadline does not disable that independent timer.
   */
  Status startFlush(const OperationOptions& options);
  /**
   * @brief Start cooperative DISPLAY_OFF.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; performs no I2C.
   * @note Completion uses one transport callback.
   */
  Status startSleep(const OperationOptions& options);
  /**
   * @brief Start cooperative DISPLAY_ON plus its non-I2C timing interval.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; requires confirmed OFF state and performs no I2C.
   * @note Requires no dirty data and a known complete GDDRAM baseline. Wake
   *       never flushes implicitly; initialize-only callers must first flush
   *       the complete full buffer or every page-buffer window.
   * @note The invariant is checked again immediately before DISPLAY_ON so a
   *       post-admission framebuffer mutation terminates without that command.
   * @note Completion uses one callback plus the configured zero-I2C guard.
   *       A transport deadline does not terminate that final guard; keep
   *       polling until it completes or cancel explicitly.
   *       The first post-callback poll latches the guard start timestamp.
   */
  Status startWake(const OperationOptions& options);
  /**
   * @brief Start full initialize-off, full-frame flush, and display-on resync.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; UNSUPPORTED in page-buffer mode. Performs no I2C.
   * @note With one transaction per poll, let
   *       P=min(poll byteBudget,maxWriteBytes-1) and N=height/8. A full
   *       operation uses 18 + N*(2+ceil(width/P)) callbacks. Multi-transaction
   *       polls share their byte budget, so exact chunking is scheduling-
   *       dependent and bounded by 18 + N*(2+width) callbacks. The configured
   *       display-on guard performs no I2C.
   * @note A transport deadline does not terminate the final zero-I2C guard;
   *       keep polling until it completes or cancel explicitly.
   *       The first post-callback poll latches the guard start timestamp.
   * @note Dirty state is checked again after the flush and before DISPLAY_ON;
   *       concurrent mutation retains dirty data and fails instead of exposing
   *       a stale frame. The instance is not thread-safe; owners serialize it.
   * @note Reapplies cached Config controls but resets fade/blink, zoom and the
   *       scroll area as described by startInitialize().
   */
  Status startResync(const OperationOptions& options);
  /**
   * @brief Start cooperative display-off and charge-pump shutdown.
   * @param options Nonzero request identity and optional absolute deadline.
   * @return Ok on admission; performs no I2C.
   * @note Success leaves the controller locally uninitialized for every panel
   *       profile. A profile already configured with charge pump OFF skips the
   *       redundant charge-pump command.
   * @note Completion uses one callback with pump OFF, otherwise two.
   */
  Status startShutdown(const OperationOptions& options);

  /**
   * @brief Start owner-safe horizontal-scroll configuration.
   * @param options Nonzero request identity and optional absolute deadline.
   * @param left true for left, false for right.
   * @param startPage First scrolling page, range [0..(height/8)-1].
   * @param endPage Last scrolling page, range [startPage..(height/8)-1].
   * @param speed Controller frame interval.
   * @return Ok on zero-I2C admission or a validation/state error.
   * @note Requires 128 columns and Config::maxWriteBytes >= 8. Deactivation,
   *       setup and activation take three callbacks. Replacing an active
   *       scroll or restarting before a full rewrite adds a full flush
   *       before setup. At most `3 + (height/8)*(2 + 128)` callbacks in total.
   * @note A rewrite requires modeled power ON or OFF (PANEL_NOT_READY otherwise).
   *       In page-buffer mode, stop and rewrite every window first (STATE_ERROR).
   *       Poll budgets, the deadline and Config::flushTimeoutMs apply.
   * @note Returns BUSY while page iteration is active.
   */
  Status startHorizontalScrollOperation(
      const OperationOptions& options, bool left, uint8_t startPage,
      uint8_t endPage, ScrollSpeed speed = ScrollSpeed::FRAMES_5);

  /**
   * @brief Start owner-safe vertical-plus-horizontal scroll configuration.
   * @param options Nonzero request identity and optional absolute deadline.
   * @param left true for left, false for right.
   * @param startPage First scrolling page, range [0..(height/8)-1].
   * @param endPage Last scrolling page, range [startPage..(height/8)-1].
   * @param speed Controller frame interval.
   * @param verticalOffset Vertical step, range [0..scrollRows-1].
   * @return Ok on zero-I2C admission or a validation/state error.
   * @note Requires 128 columns and Config::maxWriteBytes >= 9. Deactivation,
   *       setup and activation take three callbacks. Replacing an active
   *       scroll or restarting before a full rewrite adds a full flush
   *       before setup. At most `3 + (height/8)*(2 + 128)` callbacks in total.
   * @note A rewrite requires modeled power ON or OFF (PANEL_NOT_READY otherwise).
   *       In page-buffer mode, stop and rewrite every window first (STATE_ERROR).
   *       Poll budgets, the deadline and Config::flushTimeoutMs apply.
   * @note Returns BUSY while page iteration is active.
   */
  Status startVerticalScrollOperation(
      const OperationOptions& options, bool left, uint8_t startPage,
      uint8_t endPage, ScrollSpeed speed, uint8_t verticalOffset);

  /**
   * @brief Start a continuous scroll with every setting of the chip.
   * @param options Nonzero request identity and optional absolute deadline.
   * @param setup Direction, pages, speed, vertical offset and columns.
   * @return Ok on zero-I2C admission or a validation/state error. UNSUPPORTED if
   *         the panel has fewer columns than the setup.
   * @note The two calls above are short forms that use all 128 columns. This one
   *       also scrolls only vertically or only a part of the columns, and a
   *       panel with fewer than 128 columns. Callbacks, rewrite and states are
   *       the same.
   * @note The data sheet does not say whether the segment remap (flipX) also turns
   *       the direction and the column range. Look at the panel.
   */
  Status startScrollOperation(const OperationOptions& options,
                              const ScrollSetup& setup);

  /**
   * @brief Start to move the content of some pages by one column.
   * @param options Nonzero request identity and optional absolute deadline.
   * @param left true for left, false for right.
   * @param startPage First page, range [0..(height/8)-1].
   * @param endPage Last page, range [startPage..(height/8)-1].
   * @param startColumn First column of the window.
   * @param endColumn Last column of the window, range [startColumn+1..width-1].
   * @return Ok on zero-I2C admission or a validation/state error.
   * @note The panel moves its GDDRAM once, the driver moves the framebuffer with
   *       it. The column where new content comes in is empty in the framebuffer
   *       and dirty. Draw it and flush, then only this column is sent.
   *       With flipX or older changes whole pages are sent.
   * @note One callback, then a wait of two frames without I2C, about 24 ms with the
   *       default timing. A deadline does not end this wait. After a cancel, or
   *       detach() and begin() with this object, the next flush or content scroll
   *       waits for the rest of it. A new object, for example after a restart of
   *       the host, does not know about a content scroll before it.
   * @note Needs the full framebuffer (UNSUPPORTED in page-buffer mode), a modeled
   *       panel that is ON (PANEL_NOT_READY), no active scroll (STATE_ERROR) and
   *       Config::maxWriteBytes >= 8. After the stop of a continuous scroll it
   *       returns STATE_ERROR until a flush has written the whole frame, it does
   *       not write the frame itself.
   * @note The two frames are those of the slowest oscillator. Below
   *       Config::oscFrequency 8 this is an assumption, see there.
   */
  Status startContentScrollOperation(const OperationOptions& options, bool left,
                                     uint8_t startPage, uint8_t endPage,
                                     uint8_t startColumn = 0,
                                     uint8_t endColumn = 127);

  /**
   * @brief Advance the single active cooperative operation.
   * @param nowMs Current monotonic milliseconds used for deadline/delay checks.
   * @param maxTransactions Maximum transport callback invocations this call; 0
   *        performs no I2C and only evaluates time/zero-I2C phases. See
   *        Config::maxWriteBytes for the one exception of a small capacity.
   * @param byteBudget Maximum framebuffer payload bytes this call. A zero value
   *        uses Config::byteBudgetPerTick when transactions are permitted.
   * @return IN_PROGRESS while active, the stable terminal status on completion
   *         and while its result is pending, or Ok when neither is present.
   * @note At most eight transactions may be requested per call. Use one for a
   *       normal external bus-owner poll. An operation with an absolute
   *       deadline is limited to one attempt per poll so a later attempt never
   *       reuses stale caller time.
   * @note The deadline bounds transport attempts. After DISPLAY_ON succeeds,
   *       its zero-I2C guard completes normally even if the deadline passes.
   * @note Each callback receives min(Config::i2cTimeoutMs, remaining deadline)
   *       when a deadline is enabled. No callback starts at or after expiry.
   */
  Status pollOperation(uint32_t nowMs, uint8_t maxTransactions,
                       uint16_t byteBudget = 0);

  /**
   * @brief Cancel the active operation without I2C.
   * @return Ok after publishing CANCELLED, STATE_ERROR when none is active.
   * @note Unconfirmed framebuffer data remains dirty for a later request.
   *       A cancelled flush rebuilding a missing full-frame baseline re-dirties
   *       the entire full buffer; it never retries implicitly.
   * @note Consume the CANCELLED result with takeOperationResult() before
   *       admitting another operation. Cancellation does not undo sent bytes.
   */
  Status cancelOperation();

  /**
   * @brief Snapshot active or unconsumed terminal progress without I2C.
   * @return Current cooperative-operation progress and result provenance.
   */
  OperationProgress getOperationProgress() const { return _operation; }

  /**
   * @brief Retrieve one terminal operation result exactly once.
   * @param[out] out Stable terminal snapshot.
   * @return Ok on retrieval or RESULT_NOT_AVAILABLE before/after consumption.
   * @note On failure, out is unchanged. Pending results block new operations
   *       and direct I2C calls until consumed; detach() explicitly discards them.
   */
  Status takeOperationResult(OperationResult& out);

  /**
   * @brief Mark cached panel controls/power unknown after external reset/work.
   * @note Call it after every pulse on RES#, after a loss of the panel supply
   *       and after another program wrote to this panel. The driver cannot see
   *       any of them over I2C: later writes would succeed on a dark panel.
   * @note Memory-only and zero-I2C. An active operation is cancelled and its
   *       consume-once terminal result remains available. An active legacy
   *       flush terminates with CANCELLED in getFlushStatus()/lastError(),
   *       without charging a transport failure. Page iteration ends; the RAM
   *       window and dirty retry data are retained. startResync() is the
   *       full-buffer recovery path. In page-buffer mode initialize again,
   *       flush any retained failed window, then restart firstPage() and write
   *       every window before wake.
   * @note An already pending cooperative result is preserved. For a cancelled
   *       legacy flush, tick() does not erase its terminal error; waitFlush()
   *       or pollFlush() can observe it without resuming I2C. Full-buffer
   *       recovery still requires resync because panel controls are unknown.
   */
  void invalidatePanelState();

  /**
   * @brief Return the command-confirmed modeled power state without I2C.
   * @return Current modeled power certainty.
   * @note This is not controller readback or visible/electrical verification.
   */
  PanelPowerState panelPowerState() const { return _panelPowerState; }

  /**
   * @brief Initialize the display with given configuration.
   *
   * Blocking compatibility facade over attach() and the same cooperative
   * initialize/resync state machine used by external owners.
   *
   * @param config Configuration struct. i2cWrite must not be null.
   * @return Status Ok on success, error on failure.
   *
   * @note Bounded blocking lifecycle call. Each callback is bounded by
   *       Config::i2cTimeoutMs. With N=height/8, a full clear/resync uses at
   *       most 18 + N*(2+width) callbacks plus displayOnDelayMs; initialize off
   *       uses 17 callbacks. The configured 128x64 worst case is 1058.
   *       Use attach()/start...()/pollOperation() in a
   *       shared-bus owner task.
   * @note In full-buffer mode, clearOnBegin=true performs initialize-off, a
   *       full GDDRAM transfer, DISPLAY_ON, and its non-I2C interval. false runs
   *       the 17-callback initialize sequence (20 packed SSD1315 commands) and
   *       returns with the panel off.
   *       Page-buffer mode always returns initialized-off; populate every page
   *       and explicitly wake before presenting the first frame.
   * @note No hidden probe is performed. A transport address NACK remains an
   *       initialization result and the validated binding is retained.
   * @note With clearOnBegin=true and a full buffer it returns INVALID_CONFIG before
   *       I2C if Config::nowMs is missing and displayOnDelayMs is not 0, or the
   *       wait after a content scroll with this object is not over.
   * @note Resets runtime effects and the scroll area as in startInitialize().
   * @note Scroll history covers one object and one panel with unchanged width
   *       and height. If the MCU resets, you replace the object or you bind it
   *       to another panel or size in between, write a full frame before the
   *       first scroll unless begin() did so.
   * @deprecated Prefer attach() and explicit cooperative operations for shared
   *             buses.
   */
  Status begin(const Config& config);

  /**
   * @brief Cooperative update function. Call every loop iteration.
   *
   * Advances at most one active operation or legacy flush transaction and the
   * memory-only power-on timing state. Returns immediately after bounded work.
   *
   * @param nowMs Current monotonic time in milliseconds.
   *
   * @note Runs at most one flush instruction per call. Data
   *       payloads are bounded by Config::byteBudgetPerTick.
   *       Its one synchronous transport callback may block for the configured
   *       I2C timeout; tick() never waits for a later poll or admits a retry.
   * @note Handles 32-bit millisecond counter wraparound correctly.
   * @note Does nothing if not attached. It never admits sleep or page policy.
   * @note Does not consume caller-owned cooperative results. Retrieve them
   *       with takeOperationResult() before admitting more I2C work.
   */
  void tick(uint32_t nowMs);

  /**
   * @brief Stop the driver and release resources.
   *
   * Compatibility alias for detach(). Safe to call repeatedly.
   * @note Performs no I2C. Use startShutdown() before end() when physical panel
   *       shutdown is required.
   */
  void end();

  /**
   * @brief Check if driver is initialized.
   * @return true after successful initialization until successful shutdown,
   *         detach()/end(), or rebinding.
   */
  bool isInitialized() const { return _initialized; }

  /**
   * @brief Get current configuration.
   * @return Reference to the bound configuration or defaults when detached.
   * @note Valid after attach(), including after failed initialization.
   */
  const Config& getConfig() const { return _config; }

  /**
   * @brief Get a snapshot of configuration and runtime state.
   * @param[out] out Snapshot populated without performing I2C.
   * @return Status::Ok() on success.
   * @note Control booleans are cached command/configuration state and are not
   *       hardware readback; qualify them with controlStateDirty and
   *       PanelPowerState. gddramSynchronized is false while dirty/incomplete.
   */
  Status getSettings(SettingsSnapshot& out) const;

  /**
   * @brief Get a snapshot of configuration and runtime state.
   * @return Snapshot populated without performing I2C.
   */
  SettingsSnapshot getSettings() const {
    SettingsSnapshot out;
    (void)getSettings(out);
    return out;
  }

  // ========================================================================
  // Health tracking and diagnostics
  // ========================================================================

  /**
   * @brief Check if device is present at configured I2C address.
   *
   * Sends a minimal I2C transaction to verify device responds with ACK.
   *
   * IMPORTANT LIMITATIONS:
   * - Does NOT initialize the device or change driver state
   * - Does NOT update health tracking (probe is diagnostic-only)
   * - Does NOT verify chip identity (SSD1315 has no WHOAMI register)
   * - ACK only confirms "something responds at this address"
   * - Modules that do not connect SDAOUT/ACK make NACK policy board-specific
   *
   * Requires attach() so the transport callback is configured.
   * Useful for:
   * - Checking if the configured device is present without affecting health state
   * - Diagnosing bus connectivity after initialization
   *
   * @return Status Ok if device ACK'd, DEVICE_NOT_FOUND for definite address
   *         NACK on ACK-capable wiring, otherwise the original transport error.
   *
   * @pre attach() must have succeeded so the transport callback is configured.
   *
   * @note SSD1315 has no WHOAMI register. Probe sends a NOP command (0xE3)
   *       and checks for ACK. Does NOT call _updateHealth().
   */
  Status probe();

  /**
   * @brief Run a bounded blocking full resynchronization compatibility facade.
   *
   * @return Status Ok on success, error on failure.
   *
   * @note recover() does not own or toggle RES#. Hardware reset sequencing is
   *       an application/platform responsibility.
   * @note Uses startResync()/pollOperation() and retains the binding on failure.
   *       It performs no hidden ACK probe, retry, recovery, or bus reset.
   * @note Its callback/time bound matches begin(clearOnBegin=true): at most
   *       18 + N*(2+width) callbacks plus displayOnDelayMs.
   * @note Returns INVALID_CONFIG before I2C if Config::nowMs is missing and
   *       displayOnDelayMs is not 0, or the wait after a content scroll is not
   *       over. startResync() with pollOperation() needs no clock callback.
   * @note Requires full-buffer mode; page-buffer mode returns UNSUPPORTED.
   *       Runtime fade/blink, zoom and scroll-area settings reset as in
   *       startInitialize(); reapply them explicitly after successful recovery.
   * @note Prefer startResync() in an external owner task.
   * @deprecated Prefer startResync() and owner-controlled polling.
   */
  Status recover();

  /**
   * @brief Get current driver state (health indicator).
   * @return Current state (UNINIT/READY/DEGRADED/OFFLINE).
   */
  DriverState state() const { return _driverState; }

  /**
   * @brief Alias for state() for cross-driver diagnostics.
   * @return Current state (UNINIT/READY/DEGRADED/OFFLINE).
   */
  DriverState driverState() const { return state(); }

  /**
   * @brief Check whether communication diagnostics are READY or DEGRADED.
   * @return true for those diagnostic states; not lifecycle/readback proof.
   */
  bool isOnline() const {
    return _driverState == DriverState::READY ||
           _driverState == DriverState::DEGRADED;
  }

  /**
   * @brief Get timestamp of the last counted transport-backed success.
   * @return Monotonic millisecond value for the current binding, or 0 if none.
   * @note Excludes zero-I2C validation, admission, and local-state results.
   */
  uint32_t lastOkMs() const { return _lastOkMs; }

  /**
   * @brief Get timestamp of the last counted transport-backed failure.
   * @return Monotonic millisecond value for the current binding, or 0 if none.
   * @note Excludes zero-I2C validation, admission, and local-state results.
   */
  uint32_t lastErrorMs() const { return _lastErrorMs; }

  /**
   * @brief Get most recent error status.
   * @return Last error, or Ok() if none.
   * @note A cancelled operation is no error: takeOperationResult() shows it, and
   *       getFlushStatus().lastError too if it was a flush or had begun to flush.
   */
  Status lastError() const { return _lastError; }

  /**
   * @brief Check whether panel control state may differ from cached settings.
   *
   * Set after a failed panel-control I2C operation such as scroll setup,
   * orientation/display mode changes, raw commands, or a failed initialization
   * or resynchronization. Cleared by a successful initialize/resync operation.
   *
   * @return true when the application must reconfigure the controller before
   *         trusting cached panel controls.
   * @note Full-buffer mode clears it with startResync() or recover().
   *       Page-buffer mode cannot resync (both return UNSUPPORTED): re-run
   *       startInitialize(), then render and flush every page window, then
   *       startWake(). Only a complete successful initialize sequence clears
   *       the flag; this is a local model, never hardware readback.
   */
  bool controlStateDirty() const { return _controlStateDirty; }

  /**
   * @brief Get the status that most recently marked control state dirty.
   * @return Static Status captured from that control-state operation.
   */
  Status controlStateError() const { return _controlStateError; }

  /**
   * @brief Get consecutive failure count.
   * @return Number of failures since last success.
   */
  uint8_t consecutiveFailures() const { return _consecutiveFailures; }

  /**
   * @brief Get failure count for the current binding.
   * @return Counted transport-backed terminal failures since attach().
   * @note Excludes zero-I2C validation, admission, and local-state results.
   */
  uint32_t totalFailures() const { return _totalFailures; }

  /**
   * @brief Get success count for the current binding.
   * @return Counted transport-backed terminal successes since attach().
   * @note Cooperative sequences publish one result, not one per callback.
   */
  uint32_t totalSuccess() const { return _totalSuccess; }

  // ========================================================================
  // Raw command access
  // ========================================================================

  /**
   * @brief Send a single command byte to the display.
   *
   * @param cmd Command byte (see CommandTable.h)
   * @return Status Ok on success, I2C error on failure.
   *
   * @pre Controller initialization must have completed successfully through
   *      startInitialize(), startResync(), or begin().
   * @note Raw passthrough does not validate arbitrary command bit patterns.
   *       Use documented SSD1315 command encodings only.
   * @note Success invalidates cached panel controls, power and GDDRAM state.
   *       Use startResync() in full-buffer mode. In page-buffer mode, follow
   *       the initialization and redraw sequence in invalidatePanelState().
   * @note Address NACK proves no command effect and retains modeled state.
   *       Data NACK, timeout, or bus error makes control/power/GDDRAM modeling
   *       unknown because the raw command's effect is ambiguous.
   *       Success or an ambiguous failure also ends page iteration; see
   *       invalidatePanelState() for recovery in either buffer mode.
   * @note Performs one blocking attempt bounded by Config::i2cTimeoutMs.
   */
  Status sendCommand(uint8_t cmd);

  /**
   * @brief Send a command with one argument byte.
   *
   * @param cmd Command byte
   * @param arg Argument byte
   * @return Status Ok on success, I2C error on failure.
   *
   * @pre Controller initialization must have completed successfully through
   *      startInitialize(), startResync(), or begin().
   * @note Raw passthrough does not validate arbitrary command/argument
   *       patterns. Use documented SSD1315 encodings only.
   * @note Success and failure certainty follow sendCommand().
   */
  Status sendCommand2(uint8_t cmd, uint8_t arg);

  /**
   * @brief Send a command with two argument bytes.
   *
   * @param cmd Command byte
   * @param arg1 First argument byte
   * @param arg2 Second argument byte
   * @return Status Ok on success, I2C error on failure.
   *
   * @pre Controller initialization must have completed successfully through
   *      startInitialize(), startResync(), or begin().
   * @note Raw passthrough does not validate arbitrary command/argument
   *       patterns. Use documented SSD1315 encodings only.
   * @note Success and failure certainty follow sendCommand().
   */
  Status sendCommand3(uint8_t cmd, uint8_t arg1, uint8_t arg2);

  /**
   * @brief Send a list of command bytes.
   *
   * @param cmds Pointer to command bytes. May be null for an empty list.
   * @param len Number of command bytes, 0 to 32.
   * @return Ok on success, INVALID_CONFIG for a null nonempty list,
   *         BUFFER_OVERFLOW if the list exceeds either size limit, or the
   *         admission, initialization or transport error.
   *
   * @pre Controller initialization must have completed successfully through
   *      startInitialize(), startResync(), or begin().
   * @note After the BUSY and NOT_INITIALIZED checks, a zero-length list
   *       returns Ok without I2C or invalidating cached panel state.
   * @note A nonempty list plus its control byte must fit Config::maxWriteBytes.
   *       The driver sends it in one attempt bounded by Config::i2cTimeoutMs.
   * @note Raw passthrough does not validate arbitrary command sequences.
   *       Use documented SSD1315 command encodings only.
   * @note For an attempted transfer, success and failure follow sendCommand().
   * @note The raw calls know no waits. The caller keeps the times of the chip
   *       before and after them, also the two frames after startContentScrollOperation().
   */
  Status sendCommandList(const uint8_t* cmds, size_t len);

  // ========================================================================
  // Display control
  // ========================================================================

  /**
   * @brief Set display contrast (brightness).
   *
   * @param contrast Value 1-255. Higher = brighter.
   * @return Status Ok on success, INVALID_CONFIG for 0.
   *
   * @note OLED pixels are self-emitting (no backlight). This controls
   *       the pixel drive current, effectively controlling brightness.
   */
  Status setContrast(uint8_t contrast);

  /**
   * @brief Alias for setContrast - set display brightness.
   *
   * @param brightness Value 1-255. Higher = brighter.
   * @return Status Ok on success, INVALID_CONFIG for 0.
   */
  Status setBrightness(uint8_t brightness) { return setContrast(brightness); }

  /**
   * @brief Invert display colors.
   *
   * @param invert true = inverted (0 pixels lit), false = normal.
   * @return Status Ok on success.
   */
  Status setInvert(bool invert);

  /**
   * @brief Flip display horizontally (segment remap).
   *
   * @param flip true = flip, false = normal.
   * @return Status Ok on success, BUSY if a changed remap would interrupt page
   *         iteration or another operation owns the driver.
   *
   * @note Segment remap affects only GDDRAM writes issued after the command;
   *       data already in the controller is not mirrored. On a successful
   *       change the driver therefore marks the framebuffer dirty and drops
   *       the synchronized-GDDRAM baseline. Flush (every page window in
   *       page-buffer mode) before the flipped image is visible or before a
   *       wake is admitted.
   * @note A changed remap is rejected before I2C while page iteration is active,
   *       including a completed window awaiting nextPage(). Reasserting the
   *       same value does not invalidate the baseline or add dirty pages.
   * @note This call sends one command and never admits a flush. After a
   *       successful change in page-buffer mode, call firstPage() and render/
   *       flush every window. Rewriting only the current RAM window is not
   *       sufficient to restore the complete-frame baseline.
   */
  Status setFlipX(bool flip);

  /**
   * @brief Flip display vertically (COM scan direction).
   *
   * @param flip true = flip, false = normal.
   * @return Status Ok on success.
   */
  Status setFlipY(bool flip);

  /**
   * @brief Set display sleep mode.
   *
   * @param sleep true = display OFF (low power), false = display ON.
   * @return Status Ok on success.
   *
   * @note When waking from sleep, power-on timing guard is applied.
   * @note Waking requires clean, completely synchronized GDDRAM; this direct
   *       compatibility call never performs a hidden flush.
   * @note Waking returns CONTROL_STATE_UNKNOWN while cached panel controls are
   *       dirty; use resync before presentation.
   * @note This direct one-attempt compatibility API has no request/result ID.
   *       External owner tasks should use startSleep()/startWake().
   */
  Status setSleep(bool sleep);

  /**
   * @brief Return the cached sleep flag from modeled command outcomes.
   * @return true when the last modeled state requested/displayed OFF.
   * @note This value is not hardware readback and may be stale while
   *       controlStateDirty() is true. Prefer panelPowerState() for certainty.
   */
  bool isSleeping() const { return _sleeping; }

  /**
   * @brief Set entire display ON (ignore RAM) or resume normal mode.
   *
   * @param allOn true = all pixels on, false = show RAM content.
   * @return Status Ok on success.
   *
   * @note Useful for quick display test without modifying buffer.
   */
  Status setAllPixelsOn(bool allOn);

  // ========================================================================
  // Auto-sleep and activity
  // ========================================================================

  /**
   * @brief Configure auto-sleep timeout.
   *
   * Retained only for source compatibility. The passive core stores the value
   * for diagnostics but does not admit power operations from tick().
   *
   * @param inactivityMs Timeout in milliseconds. 0 = disabled.
   * @deprecated Retained for source compatibility; application owns policy.
   */
  void setAutoSleep(uint32_t inactivityMs);

  /**
   * @brief Source-compatible activity-policy no-op.
   *
   * The passive core does not own activity policy; this performs no state
   * transition, wake, or I2C.
   * @deprecated Retained as a source-compatible no-op.
   */
  void touch();

  // ========================================================================
  // Page cycling (multi-screen UI)
  // ========================================================================

  /**
   * @brief Set number of user-defined UI pages for cycling.
   *
   * @param count Number of pages (1-255). Stored only; application owns policy.
   * @deprecated Retained for source compatibility; application owns UI pages.
   */
  void setUserPageCount(uint8_t count);

  /**
   * @brief Get number of user-defined UI pages.
   * @return Current page count.
   * @deprecated Retained for source compatibility; application owns UI pages.
   */
  uint8_t getUserPageCount() const { return _userPageCount; }

  /**
   * @brief Set active user page index.
   *
   * @param index Page index (0 to pageCount-1).
   * @note Clipped to valid range if out of bounds.
   * @deprecated Retained for source compatibility; application owns UI pages.
   */
  void setActiveUserPage(uint8_t index);

  /**
   * @brief Get active user page index.
   * @return Current page index.
   * @deprecated Retained for source compatibility; application owns UI pages.
   */
  uint8_t getActiveUserPage() const { return _activeUserPage; }

  /**
   * @brief Configure automatic page cycling interval.
   *
   * @param intervalMs Compatibility value only. tick() does not cycle pages.
   * @deprecated Retained for source compatibility; application owns cadence.
   */
  void setPageCycleInterval(uint32_t intervalMs);

  // ========================================================================
  // Drawing primitives
  // ========================================================================

  /**
   * @brief Clear entire framebuffer (set all pixels off).
   *
   * @note Marks all pages as dirty. Call requestFlush() to send to display.
   * @note If called while a flush is active, affected pages stay dirty for a
   *       later retry after the current flush completes or fails.
   * @note In page buffer mode, this clears only the current buffer window.
   */
  void clear();

  /**
   * @brief Fill entire framebuffer (set all pixels on).
   *
   * @note Marks all pages as dirty.
   * @note If called while a flush is active, affected pages stay dirty for a
   *       later retry after the current flush completes or fails.
   * @note In page buffer mode, this fills only the current buffer window.
   */
  void fill();

  /**
   * @brief Set a single pixel.
   *
   * @param x X coordinate (0 to width-1)
   * @param y Y coordinate (0 to height-1)
   * @param on true = pixel on, false = pixel off
   *
   * @note Out-of-bounds coordinates are silently ignored.
   * @note Marks containing page as dirty.
   */
  void setPixel(int16_t x, int16_t y, bool on = true);

  /**
   * @brief Get a pixel value.
   *
   * @param x X coordinate
   * @param y Y coordinate
   * @return true if pixel is on, false if off or out of bounds.
   *
   * @note Reads any pixel in full-buffer mode. In page-buffer mode, returns
   *       false for pixels outside the selected RAM window.
   */
  bool getPixel(int16_t x, int16_t y) const;

  /**
   * @brief Draw a horizontal line.
   *
   * @param x Start X coordinate
   * @param y Y coordinate
   * @param w Width in pixels
   * @param on Pixel state
   */
  void drawHLine(int16_t x, int16_t y, int16_t w, bool on = true);

  /**
   * @brief Draw a vertical line.
   *
   * @param x X coordinate
   * @param y Start Y coordinate
   * @param h Height in pixels
   * @param on Pixel state
   */
  void drawVLine(int16_t x, int16_t y, int16_t h, bool on = true);

  /**
   * @brief Draw a rectangle outline.
   *
   * @param x Top-left X
   * @param y Top-left Y
   * @param w Width
   * @param h Height
   * @param on Pixel state
   */
  void drawRect(int16_t x, int16_t y, int16_t w, int16_t h, bool on = true);

  /**
   * @brief Draw a filled rectangle.
   *
   * @param x Top-left X
   * @param y Top-left Y
   * @param w Width
   * @param h Height
   * @param on Pixel state
   */
  void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, bool on = true);

  /**
   * @brief Draw a line between two points.
   *
   * @param x0 Start X
   * @param y0 Start Y
   * @param x1 End X
   * @param y1 End Y
   * @param on Pixel state
   * @note Clipping off-screen endpoints rounds intersections to the nearest
   *       pixel. The restarted raster may differ from an unclipped Bresenham
   *       line by approximately one pixel near a clipped edge.
   */
  void drawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, bool on = true);

  /**
   * @brief Draw a circle outline.
   *
   * @param cx Center X
   * @param cy Center Y
   * @param r Radius; negative is a no-op, zero draws the centre pixel.
   * @param on Pixel state
   *
   * @note Coordinates and radius may lie far outside the panel; the visible
   *       arc is drawn where it actually falls and the rest is clipped. A
   *       circle whose bounding box misses the panel returns immediately.
   * @note Cost is O(r) even when only a short arc is visible, so a very large
   *       radius that does cross the panel is correspondingly slow.
   */
  void drawCircle(int16_t cx, int16_t cy, int16_t r, bool on = true);

  /**
   * @brief Draw a filled circle.
   *
   * @param cx Center X
   * @param cy Center Y
   * @param r Radius; negative is a no-op, zero draws the centre pixel.
   * @param on Pixel state
   *
   * @note Same clipping and O(r) cost characteristics as drawCircle().
   */
  void fillCircle(int16_t cx, int16_t cy, int16_t r, bool on = true);

  /**
   * @brief Draw a bitmap from PROGMEM or RAM using a checked source size.
   *
   * @param x Top-left X
   * @param y Top-left Y
   * @param bitmap Pointer to bitmap data (1 bit per pixel, MSB first)
   * @param w Bitmap width
   * @param h Bitmap height
   * @param bitmapSizeBytes Source bitmap size in bytes
   * @param on Pixel state for '1' bits
   * @return Ok when drawn or clipped/no-op; BUFFER_TOO_SMALL if the source
   *         buffer is smaller than ((w + 7) / 8) * h.
   *
   * @note Bitmap format: each byte is 8 horizontal pixels, MSB = leftmost.
   *       Every row starts on a byte boundary; the row stride is (w + 7) / 8
   *       bytes and the unused low bits of a row's last byte are ignored.
   * @note Nonpositive width/height are treated as no-op success.
   */
  Status drawBitmap(int16_t x, int16_t y, const uint8_t* bitmap,
                    int16_t w, int16_t h, size_t bitmapSizeBytes,
                    bool on = true);

  /**
   * @brief Draw a bitmap from PROGMEM or RAM using the legacy unchecked API.
   *
   * @param x Top-left X
   * @param y Top-left Y
   * @param bitmap Pointer to bitmap data (1 bit per pixel, MSB first)
   * @param w Bitmap width
   * @param h Bitmap height
   * @param on Pixel state for '1' bits
   *
   * @note Caller must ensure bitmap points to at least
   *       ((w + 7) / 8) * h bytes. Prefer the Status-returning overload when
   *       the source length is known.
   */
  void drawBitmap(int16_t x, int16_t y, const uint8_t* bitmap,
                  int16_t w, int16_t h, bool on = true);

  // ========================================================================
  // Text rendering (built-in 5x7 font)
  // ========================================================================

  /**
   * @brief Draw a single ASCII character.
   *
   * Uses built-in 5x7 fixed-width font. Characters outside printable ASCII
   * range (32-126) are rendered as a box.
   *
   * @param x Top-left X of character cell
   * @param y Top-left Y of character cell
   * @param c Character to draw
   * @param on Pixel state
   *
   * @note Character cell is 6x8 pixels (5x7 glyph + 1px spacing).
   */
  void drawChar(int16_t x, int16_t y, char c, bool on = true);

  /**
   * @brief Draw a null-terminated string.
   *
   * @param x Starting X position
   * @param y Starting Y position
   * @param str Null-terminated string
   * @param on Pixel state
   *
   * @return X position after last character (for continuation).
   *
   * @note Processes at most 512 input characters per call to keep malformed
   *       unterminated strings from becoming an unbounded steady-path scan.
   */
  int16_t drawText(int16_t x, int16_t y, const char* str, bool on = true);

  /**
   * @brief Draw bounded bytes without scanning for a terminator.
   * @param x Left cursor position in pixels.
   * @param y Top cursor position in pixels.
   * @param data Character bytes; may be non-null-terminated.
   * @param length Number of bytes available at @p data.
   * @param on true to set glyph pixels, false to clear them.
   * @return Cursor X after the bounded text, unchanged for null/zero input.
   * @note Memory-only; reads at most min(length, 512) bytes and performs no I2C.
   */
  int16_t drawTextN(int16_t x, int16_t y, const char* data, size_t length,
                    bool on = true);

  /**
   * @brief Get width of a string in pixels.
   *
   * @param str Null-terminated string
   * @return Width in pixels (6 pixels per character).
   *
   * @note Processes at most 512 input characters.
   */
  static int16_t getTextWidth(const char* str);

  /**
   * @brief Calculate width for exactly @p length character bytes.
   * @param data Character bytes; may be non-null-terminated.
   * @param length Number of bytes available at @p data.
   * @return Saturated pixel width; zero for null/zero input.
   * @note Pure helper; examines at most min(length, 512) bytes and performs no
   *       I2C or allocation.
   */
  static int16_t getTextWidthN(const char* data, size_t length);

  // ========================================================================
  // Test patterns (manufacturing/debug)
  // ========================================================================

  /**
   * @brief Fill buffer with checkerboard pattern.
   *
   * Useful for display testing and alignment verification.
   *
   * @param size Checker size in pixels (1 = every pixel, 8 = 8x8 squares)
   */
  void fillCheckerboard(uint8_t size = 1);

  /**
   * @brief Fill buffer with vertical stripes.
   *
   * @param width Stripe width in pixels
   */
  void fillVerticalStripes(uint8_t width = 1);

  /**
   * @brief Fill buffer with horizontal stripes.
   *
   * @param height Stripe height in pixels
   */
  void fillHorizontalStripes(uint8_t height = 1);

  // ========================================================================
  // Page buffer mode (u8g2-style iteration)
  // ========================================================================

  /**
   * @brief Check if driver is in page buffer mode.
   * @return true if pageBufferPages < totalPages.
   */
  bool isPageBufferMode() const;

  /**
   * @brief Begin page buffer iteration.
   *
   * Call before drawing in page buffer mode. Clears buffer and sets
   * current page to 0.
   *
   * @note In full-buffer mode, this clears and marks the complete buffer dirty
   *       without entering page iteration.
   * @return Ok after reset, NOT_INITIALIZED when detached, BUSY while an
   *         operation/result/flush is active, or STATE_ERROR while a failed
   *         or cancelled flush still has dirty data to retry. Performs no I2C.
   */
  Status firstPage();

  /**
   * @brief Advance to next page in iteration (non-blocking).
   *
   * After a successful consumed cooperative flush, advances to the next page
   * window. If no cooperative operation owns the driver and the current window
   * has not been flushed, this compatibility API may admit a legacy flush for
   * tick()/waitFlush() progression. It never blocks by itself.
   *
   * @return true if pages remain or transfer state still prevents an advance;
   *         false if iteration completed or an immediate error occurred.
   *
   * @note Advance only after the page-window flush completed and its
   *       cooperative result was consumed:
   * @code
   * drawContent(display.currentPageIndex());
   * SSD1315::OperationOptions options;
   * options.requestId = nextRequestId();
   * SSD1315::Status st = display.startFlush(options);
   * while (st.ok() || st.inProgress()) {
   *   st = display.pollOperation(appNowMs(), 1, 128);
   *   if (!st.inProgress()) break;
   * }
   * SSD1315::OperationResult result;
   * if (display.takeOperationResult(result).ok() && result.status.ok()) {
   *   bool morePages = display.nextPage(); // Memory-only advance.
   * }
   * @endcode
   *
   * @note If called while flush is in progress, returns true without advancing.
   *       This is safe; just call tick() and try again.
   * @note Active cooperative work or an unconsumed terminal result also returns
   *       true without advancing. Consume the result before changing windows.
   * @note Empty flush requests leave a completed window ready to advance.
   * @note If the current window was mutated during its transfer, retained dirty
   *       data is flushed again before this method advances the window.
   * @note If a flush error occurred, returns false and sets lastError().
   *       The current page remains selected with dirty retry data; retry the
   *       flush before starting a new iteration.
   * @note In full buffer mode, always returns false (single iteration).
   */
  bool nextPage();

  /**
   * @brief Check if page buffer iteration is in progress.
   * @return true if between firstPage() and iteration completion.
   */
  bool isPageIterating() const { return _inPageIteration; }

  /**
   * @brief Get the current RAM-window index in page-buffer iteration.
   * @return Window index in
   *         [0..ceil(totalPages/pageBufferPages)-1]. Multiply by
   *         pageBufferPages for the first physical GDDRAM page.
   */
  uint8_t currentPageIndex() const { return _currentBufferPage; }

  /**
   * @brief Get total number of display pages (height / 8).
   * @return Number of pages.
   */
  uint8_t totalPages() const { return _totalPages; }

  /**
   * @brief First absolute panel row covered by the active RAM window.
   *
   * @return Row index in pixels (currentPageIndex * pageBufferPages * 8).
   *
   * @warning Do NOT add this to a drawing coordinate. All drawing APIs take
   *          absolute panel coordinates in every window and clip to the active
   *          window themselves; offsetting the coordinate draws the scene once
   *          per window instead of once on the panel.
   * @note Use it to skip work that cannot be visible in this window, or to
   *       report progress. Each window covers up to pageBufferPages * 8 rows
   *       starting at pageBufferYOffset(), clipped to the panel height.
   */
  int16_t pageBufferYOffset() const;

  // ========================================================================
  // Flush control
  // ========================================================================

  /**
   * @brief Request flush of all dirty pages.
   *
   * Requests work without I2C. Call tick() or pollFlush() to transfer data.
   *
   * @return Ok if the flush started or the buffer was already clean, BUSY
   *         if a flush, cooperative operation or unconsumed result owns the
   *         driver, NOT_INITIALIZED before initialization, CONTROL_STATE_UNKNOWN
   *         if panel controls are uncertain, or STATE_ERROR for dirty data
   *         during active scrolling.
   *
   * @note If a flush fails, dirty flags for unsent or partially sent pages are
   *       preserved so a later requestFlush() can retry. When rebuilding a
   *       missing full-frame baseline, failure re-dirties the complete full
   *       buffer, including previously sent pages. No retry is automatic.
   * @note If framebuffer content is changed while a flush is active, affected
   *       pages remain dirty and require a later requestFlush() retry. This
   *       prevents older bytes already sent to GDDRAM from being treated as
   *       synchronized with newer framebuffer content.
   * @note Active scrolling preserves pending dirty data. Stop scrolling
   *       before writing GDDRAM. A clean buffer requires no transfer.
   * @note With a clean buffer, this leaves the window result for nextPage().
   * @note Transfers run whenever DISPLAY_OFF is command-confirmed as well as
   *       when the panel is on, so the initialize-off, flush, then wake
   *       sequence works on this legacy path too. Only the non-I2C display-on
   *       guard defers work, and only for a panel that is powering on.
   * @note Config::flushTimeoutMs counts total elapsed time from the first
   *       progress poll, including scheduling gaps and waiting for that guard.
   */
  Status requestFlush();

  /**
   * @brief Request flush of a specific rectangular region.
   *
   * @param x Left edge (column)
   * @param y Top edge (row)
   * @param w Width in pixels
   * @param h Height in pixels
   * @return After admission and initialization checks, Ok for an empty or
   *         fully off-panel rectangle. Otherwise returns requestFlush() status.
   *
   * @note Coordinates are clipped to display bounds. An empty or off-panel
   *       rectangle leaves the window result for nextPage().
   * @note Region is expanded to page boundaries vertically.
   * @note Existing dirty pages and columns remain eligible for the same job.
   * @note If a flush fails, dirty flags for affected pages are preserved
   *       conservatively for retry.
   * @note Only the part in the current RAM window is marked dirty. Stop
   *       scrolling before flushing any dirty data.
   */
  Status requestFlushRect(int16_t x, int16_t y, int16_t w, int16_t h);

  /**
   * @brief Check if flush operation is in progress.
   * @return true if flushing.
   */
  bool isFlushing() const;

  /**
   * @brief Progress an active flush by explicit instruction and byte budgets.
   *
   * One SSD1315 command/control-byte transaction or one data/control-byte
   * transaction counts as one instruction. All data instructions share
   * @p byteBudget, which excludes the 0x40 control byte.
   *
   * @param nowMs Current monotonic time in milliseconds.
   * @param maxInstructions Maximum command/data transactions to issue. 0
   *        performs no I2C and returns IN_PROGRESS while a flush is active.
   * @param byteBudget Maximum data payload bytes to send. Zero is valid only
   *        when @p maxInstructions is also zero.
   * @return Ok when no active work remains, IN_PROGRESS when more polls are
   *         needed, or an error status if the flush failed.
   *
   * @note A zero-instruction poll can advance the power-on guard and consume
   *       a terminal legacy flush result. A page iteration retains its result
   *       for nextPage(). Use getFlushStatus() for a read-only snapshot.
   * @note Steady-path API for owners that need visible poll budgets. The
   *       regular tick() path calls this with one instruction and
   *       Config::byteBudgetPerTick.
   * @note Returns BUSY without I2C while a cooperative operation is active or
   *       its terminal result has not been consumed.
   */
  Status pollFlush(uint32_t nowMs, uint8_t maxInstructions, uint16_t byteBudget);

  /**
   * @brief Snapshot current flush progress without performing I2C.
   * @return Flush status, dirty mask, active page/window, and last error.
   */
  FlushStatus getFlushStatus() const;

  /**
   * @brief Clear last error status.
   *
   * @note Does not clear flush error state, dirty retry state, or
   *       controlStateDirty(); a successful initialize/resync operation clears
   *       controlStateDirty().
   */
  void clearLastError() { _lastError = Ok(); }

  /**
   * @brief Compatibility alias for clearLastError().
   */
  void clearError() { clearLastError(); }

  /**
   * @brief Wait for the legacy power-on guard and current flush to complete.
   *
   * Calls tick() internally until flush finishes or times out.
   * Does NOT call delay(); it invokes the configured cooperativeYield hook,
   * when provided, between polls and has a finite guard for stalled injected
   * clocks.
   *
   * @param nowMs Wait start time in monotonic milliseconds. Zero is valid and
   *        is used exactly as supplied.
   * @param timeoutMs Maximum wait in milliseconds; 0 uses Config::flushTimeoutMs,
   *        or 5000 ms when that value is also zero.
   * @return Status Ok if flush completed, TIMEOUT or I2C error on failure.
   *
   * @warning Blocking CLI/test convenience helper. Do not use from unattended
   *          steady firmware paths; prefer requestFlush() with tick() or
   *          pollFlush().
   * @note Returns BUSY without I2C while a cooperative operation is active or
   *       its terminal result has not been consumed.
   * @note Config::nowMs supplies subsequent clock samples when configured. If
   *       absent, bounded progress and the finite stalled-clock guard apply.
   *       The argument and hook must use the same monotonic timebase.
   * @note An advancing clock is required to enforce elapsed time. The helper
   *       checks the sampled time before each tick and limits the callback
   *       timeout to the remaining wait budget.
   * @note Config::flushTimeoutMs remains an independent total-job bound.
   *       A wait timeout preserves dirty retry data and re-dirties the entire
   *       full buffer when an incomplete baseline is being rebuilt.
   */
  Status waitFlush(uint32_t nowMs, uint32_t timeoutMs = 0);

  // ========================================================================
  // Hardware scrolling
  // ========================================================================

  /**
   * @brief Configure and start horizontal scrolling.
   *
   * @param left true = scroll left, false = scroll right
   * @param startPage First page to scroll, range [0..(height/8)-1].
   * @param endPage Last page to scroll, range [startPage..(height/8)-1].
   * @param speed Scroll speed (frames per step)
   * @return Status Ok on success.
   *
   * @note Replacing an active scroll or restarting before a full rewrite
   *       flushes the full frame before setup. A failed rewrite leaves scrolling
   *       stopped. In page-buffer mode, stop and rewrite every window first.
   * @note While scrolling is active, framebuffer flush is blocked to avoid RAM
   *       writes during SSD1315 scroll mode.
   * @note Hardware scroll is currently supported only for 128-column panels.
   *       Non-128-wide configs return UNSUPPORTED for scroll setup.
   * @note Returns BUSY before I2C while page iteration is active.
   * @note If a rewrite is required, this call returns STATE_ERROR in page-buffer
   *       mode or PANEL_NOT_READY in full-buffer mode when modeled panel power
   *       is neither ON nor OFF. Both refusals occur before I2C and leave any
   *       running scroll unchanged.
   * @note Requires Config::maxWriteBytes >= 8 so the complete setup command
   *       and arguments remain in one physical transaction.
   * @warning This blocking call uses three callbacks without a rewrite and up
   *          to `3 + (height/8)*(2 + 128)` with one. Enforcing the elapsed
   *          Config::flushTimeoutMs limit requires an advancing Config::nowMs.
   *          Without it, the callback count and Config::i2cTimeoutMs per callback
   *          still bound the call. Use startHorizontalScrollOperation() for
   *          caller-controlled request IDs, deadlines and cancellation.
   */
  Status startHorizontalScroll(bool left, uint8_t startPage, uint8_t endPage,
                               ScrollSpeed speed = ScrollSpeed::FRAMES_5);

  /**
   * @brief Configure and start vertical + horizontal scrolling.
   *
   * @param left true = scroll left, false = scroll right
   * @param startPage First page to scroll, range [0..(height/8)-1].
   * @param endPage Last page to scroll, range [startPage..(height/8)-1].
   * @param speed Scroll speed
   * @param verticalOffset Vertical scroll offset per step (0-63)
   * @return Status Ok on success.
   *
   * @note Uses the SSD1315 vertical+horizontal setup form with full-width
   *       column range 0..127 and one-column horizontal offset.
   * @note verticalOffset must be less than the currently configured vertical
   *       scroll area row count. Default area is the full display height.
   * @note Replacing an active scroll or restarting before a full rewrite
   *       flushes the full frame before setup. A failed rewrite leaves scrolling
   *       stopped. In page-buffer mode, stop and rewrite every window first.
   * @note Hardware scroll is currently supported only for 128-column panels.
   *       Non-128-wide configs return UNSUPPORTED for scroll setup.
   * @note Returns BUSY before I2C while page iteration is active.
   * @note If a rewrite is required, this call returns STATE_ERROR in page-buffer
   *       mode or PANEL_NOT_READY in full-buffer mode when modeled panel power
   *       is neither ON nor OFF. Both refusals occur before I2C and leave any
   *       running scroll unchanged.
   * @note Requires Config::maxWriteBytes >= 9 so the complete setup command
   *       and arguments remain in one physical transaction.
   * @note While scrolling is active, framebuffer flush is blocked to avoid RAM
   *       writes during SSD1315 scroll mode.
   * @warning This blocking call uses three callbacks without a rewrite and up
   *          to `3 + (height/8)*(2 + 128)` with one. Enforcing the elapsed
   *          Config::flushTimeoutMs limit requires an advancing Config::nowMs.
   *          Without it, the callback count and Config::i2cTimeoutMs per callback
   *          still bound the call. Use startVerticalScrollOperation() for
   *          caller-controlled request IDs, deadlines and cancellation.
   */
  Status startVerticalScroll(bool left, uint8_t startPage, uint8_t endPage,
                             ScrollSpeed speed, uint8_t verticalOffset);

  /**
   * @brief Start a continuous scroll with every setting of the chip and wait for it.
   * @param setup Direction, pages, speed, vertical offset and columns.
   * @return Status Ok on success.
   * @note Blocking form of startScrollOperation() with the limits of
   *       startVerticalScroll().
   * @note startHorizontalScroll(), startVerticalScroll() and this call return
   *       INVALID_CONFIG before I2C if they must write the frame, Config::nowMs is
   *       missing and the wait after a content scroll is not over.
   */
  Status startScroll(const ScrollSetup& setup);

  /**
   * @brief Move the content of some pages by one column and wait for two frames.
   * @param left true for left, false for right.
   * @param startPage First page, range [0..(height/8)-1].
   * @param endPage Last page, range [startPage..(height/8)-1].
   * @param startColumn First column of the window.
   * @param endColumn Last column of the window, range [startColumn+1..width-1].
   * @return Status Ok on success, INVALID_CONFIG without Config::nowMs.
   * @note Blocking form of startContentScrollOperation(). One callback, then about
   *       24 ms without I2C with the default timing. It needs an advancing clock.
   */
  Status scrollContent(bool left, uint8_t startPage, uint8_t endPage,
                       uint8_t startColumn = 0, uint8_t endColumn = 127);

  /**
   * @brief Stop scrolling.
   *
   * @return Status Ok on success.
   *
   * @note One command stops scrolling without flushing. Stopping an active
   *       scroll marks the buffer dirty and ends page iteration. Rewrite the
   *       full frame before wake or another scroll. A full-buffer scroll start
   *       can do this for you. In page-buffer mode, render and flush every
   *       window in a new iteration. clearDirty() cannot replace a rewrite.
   * @note No I2C on refusal. Otherwise, at most one synchronous I2C callback
   *       bounded by Config::i2cTimeoutMs, with no retry.
   */
  Status stopScroll();

  /**
   * @brief Set vertical scroll area.
   *
   * @param topFixedRows Fixed top rows, range [0..height-1].
   * @param scrollRows Scroll-area rows, range [1..height-topFixedRows].
   * @return Status Ok on success.
   *
   * @note Vertical scroll setup validates its offset against this cached area.
   *       During scrolling, `scrollRows` must exceed the active vertical
   *       offset. Otherwise INVALID_CONFIG leaves the area unchanged without I2C.
   * @note `scrollRows` must be nonzero, `topFixedRows + scrollRows` must not
   *       exceed panel height, and Config::startLine must be less than
   *       `scrollRows`, as required by the SSD1315 vertical-scroll command.
   *       A successful initialize/resync operation resets the area to full
   *       height; begin()/recover() are the blocking compatibility paths.
   * @note No I2C on refusal. Otherwise, at most one synchronous I2C callback
   *       bounded by Config::i2cTimeoutMs, with no retry.
   */
  Status setVerticalScrollArea(uint8_t topFixedRows, uint8_t scrollRows);

  // ========================================================================
  // Advanced display features
  // ========================================================================

  /**
   * @brief Set fade out or blink mode.
   *
   * @param mode Fade mode (OFF, FADE_OUT, or BLINK)
   * @param interval Fade step code [0..15]. The controller interval is
   *        8 * (interval + 1) frames: 8, 16, ..., 128 frames.
   * @return Status Ok on success.
   * @note The runtime value is not cached for replay. A successful initialize
   *       or resync, including begin()/recover(), restores OFF with interval 0.
   */
  Status setFadeMode(FadeMode mode, uint8_t interval = 0);

  /**
   * @brief Enable or disable zoom mode.
   *
   * @param enable true = 2x vertical zoom, false = normal.
   * @return Status Ok on success; INVALID_CONFIG when enabling zoom with
   *         sequential COM pin mode.
   * @note Panel must be in alternative COM pin mode for zoom to work.
   * @note The runtime value is not cached for replay. A successful initialize
   *       or resync, including begin()/recover(), disables zoom.
   */
  Status setZoom(bool enable);

  // ========================================================================
  // Buffer access (advanced)
  // ========================================================================

  /**
   * @brief Get pointer to framebuffer.
   *
   * @return Pointer to buffer, or nullptr if not attached.
   *
   * @note Buffer format: columns x pages bytes. Each byte is 8 vertical pixels
   *       with LSB at top. Buffer[x + page*width] contains column x, page p.
   * @note Modifying buffer directly does NOT update dirty tracking.
   *       Call markDirty() after direct modifications.
   */
  uint8_t* getBuffer() { return _buffer; }

  /**
   * @brief Get a read-only pointer to the framebuffer.
   * @return Pointer to the buffer, or nullptr if not attached.
   * @note Format and lifetime match the mutable getBuffer() overload. Reading
   *       is memory-only and performs no I2C.
   */
  const uint8_t* getBuffer() const { return _buffer; }

  /**
   * @brief Get buffer size in bytes.
   * @return width x pageBufferPages, or 0 if not attached.
   */
  size_t getBufferSize() const;

  /**
   * @brief Mark a page as dirty (needs flush).
   *
   * @param page Page index (0 to totalPages-1)
   * @param minCol Minimum dirty column (default 0)
   * @param maxCol Maximum dirty column (default width-1)
   *
   * @note Call after direct buffer modifications.
   * @note In page buffer mode, pages outside the current buffer window are ignored.
   */
  void markDirty(uint8_t page, uint8_t minCol = 0, uint8_t maxCol = 255);

  /**
   * @brief Mark all pages as dirty.
   * @note In page buffer mode, this marks only the current buffer window.
   */
  void markAllDirty();

  /**
   * @brief Mark a clipped rectangle dirty without starting a flush.
   * @param x Left column in pixels.
   * @param y Top row in pixels.
   * @param w Width in pixels.
   * @param h Height in pixels.
   * @note Memory-only and safe for hostile signed coordinates.
   */
  void markDirtyRect(int16_t x, int16_t y, int16_t w, int16_t h);

  /**
   * @brief Force-clear all dirty flags.
   *
   * @note This discards retry data and preserves error diagnostics. Old errors
   *       do not block later edits. Prefer clearDirtyIfIdle() for normal use.
   * @note An active flush continues. In full-buffer mode, a later failure
   *       marks the whole frame dirty again if the baseline is missing.
   * @note Dropping pending dirty data also ends page iteration. Restart
   *       firstPage() and write every window to establish a complete baseline.
   */
  void clearDirty();

  /**
   * @brief Clear dirty flags only when no flush/retry state would be lost.
   *
   * @return OK if dirty tracking was cleared, BUSY while a flush/cooperative
   *         operation is active or its result is unconsumed, or STATE_ERROR
   *         while a failed or cancelled flush still has dirty data to retry.
   * @note Discarding pending dirty data ends page iteration as in clearDirty().
   */
  Status clearDirtyIfIdle();

  /**
   * @brief Check if any pages are dirty.
   * @return true if any page needs flush.
   */
  bool isDirty() const;

 private:
  // ========== Internal types ==========

  enum class FlushState : uint8_t {
    IDLE,           ///< No flush in progress
    SET_COL_ADDR,   ///< Setting column address for the current page/window
    SET_PAGE_ADDR,  ///< Setting page address for the current page/window
    SEND_DATA,      ///< Sending framebuffer data
    DONE,           ///< Flush completed successfully
    ERROR           ///< Flush failed
  };

  /// Which repeating test pattern _fillPattern() should render.
  enum class TestPatternKind : uint8_t {
    CHECKERBOARD,
    VERTICAL_STRIPES,
    HORIZONTAL_STRIPES
  };

  enum class PowerState : uint8_t {
    OFF,            ///< Display off, not initialized
    INIT_DELAY,     ///< Waiting for power-on timing
    READY           ///< Display ready for operation
  };

  // ========== Internal methods ==========

  Status _sendCommand(uint8_t command);
  Status _sendCommand2(uint8_t command, uint8_t arg);
  Status _sendCommand3(uint8_t command, uint8_t arg1, uint8_t arg2);
  Status _sendCommandList(const uint8_t* commands, size_t length);
  void tickPowerOn(uint32_t nowMs);
  void _fillPattern(TestPatternKind kind, uint8_t size);

  // Buffer helpers
  size_t bufferIndex(int16_t x, int16_t y) const;
  uint8_t bufferBit(int16_t y) const;
  /// Clip a rectangle to the panel. Returns false when nothing is visible.
  /// Outputs are inclusive panel-space bounds computed in widened math.
  bool _clipRect(int16_t x, int16_t y, int16_t w, int16_t h,
                 int32_t& x0, int32_t& y0, int32_t& x1, int32_t& y1) const;
  /// Translate an absolute panel row to a framebuffer row.
  /// Returns false when the row is outside the panel or the active RAM window.
  bool _bufferRow(int16_t y, int16_t& bufY) const;

  // Health tracking helpers
  uint32_t _nowMs() const;
  void _cooperativeYield() const;
  Status _updateHealth(const Status& st);
  Status _checkDirectI2cAdmission() const;
  Status _i2cWriteRaw(const uint8_t* data, size_t len);
  Status _i2cWriteOnce(const uint8_t* data, size_t len);
  Status _i2cWriteTracked(const uint8_t* data, size_t len);
  Status _probeRaw();
  void _markControlStateDirty(const Status& st);
  void _markRawCommandFailure(const Status& st);
  void _invalidateModeledPanelPower();
  void _clearControlStateDirty();
  void _onScrollDeactivateResult(const Status& st);
  void _resetRuntimeState();
  Status _validateConfig(const Config& config, size_t& requiredBufferSize) const;
  Status _startOperation(OperationKind kind, const OperationOptions& options);
  Status _validateScroll(OperationKind kind, const ScrollSetup& setup) const;
  Status _startScrollOperation(OperationKind kind, const OperationOptions& options,
                               const ScrollSetup& setup);
  Status _runBlockingScroll(OperationKind kind, const ScrollSetup& setup);
  bool _lacksClock(const Config& config, bool waits) const;
  void _moveContent();
  bool _gddramRests(uint32_t nowMs);
  Status _sendInitStep(uint8_t step);
  Status _pollInitializePhase();
  Status _pollFlushPhase(uint32_t nowMs, uint8_t maxTransactions,
                         uint16_t byteBudget);
  Status _pollFlushInternal(uint32_t nowMs, uint8_t maxInstructions,
                            uint16_t byteBudget);
  Status _flushRefusal(bool dirty) const;
  Status _requestFlushInternal();
  Status _consumeTerminalFlush();
  void _recordFlushError(const Status& st);
  Status _failFlush(const Status& st);
  bool _pageIterationOwnsFlushResult() const;
  Status _pageIterationFlushResult() const;
  void _finishOperation();
  Status _failOperation(const Status& status, EffectState effect,
                        OperationState state = OperationState::FAILED,
                        bool publishHealth = true);
  Status _terminateOperation(const Status& status, OperationState state);
  Status _runBlockingOperation(OperationKind kind);
  Status _runBlockingAdmittedOperation(const Status& started);
  OperationOptions _nextCompatibilityOptions();
  void _syncOperationFromFlush();
  bool _operationActive() const {
    return _operation.state == OperationState::ACTIVE;
  }
  static EffectState _effectForFailure(const Status& status,
                                       bool hasConfirmedPrefix);
  static Status _mapTransportResult(const TransportResult& result);

  // ========== State ==========

  Config _config{};
  bool _attached = false;
  bool _initialized = false;
  bool _sleeping = true;
  bool _allPixelsOn = false;
  bool _scrollActive = false;
  uint8_t _activeScrollVerticalOffset = 0;
  bool _scrollRewriteRequired = false;  ///< Active scroll stopped since the last full frame.

  // Buffer
  uint8_t* _buffer = nullptr;
  bool _ownsBuffer = false;
  uint8_t _totalPages = 0;

  // Dirty tracking
  uint8_t _dirtyPages = 0;  // Bitmask of dirty pages
  uint8_t _dirtyMinCol[MAX_PAGES] = {};
  uint8_t _dirtyMaxCol[MAX_PAGES] = {};
  uint32_t _dirtyGeneration[MAX_PAGES] = {};
  bool _gddramSynchronized = false; ///< Known complete baseline; dirty bits qualify it.

  // Flush state machine
  FlushState _flushState = FlushState::IDLE;
  uint8_t  _flushPage = 0;
  uint16_t _flushCol = 0;       // One-past-end can reach 128; needs uint16_t
  uint8_t  _flushEndPage = 0;
  uint8_t  _flushMinCol = 0;    // Hardware column address: 0-127, fits uint8_t
  uint8_t  _flushMaxCol = 0;    // Hardware column address: 0-127, fits uint8_t
  uint32_t _flushPageGeneration = 0;
  uint32_t _flushStartMs = 0;
  bool     _flushStarted = false;  // True once _flushStartMs is valid
  bool     _flushAccounted = false; // True once terminal state updated health
  bool     _flushRetryPending = false; // Failed or cancelled data still retained
  bool     _flushDiscarded = false; // clearDirty() came during this flush
  Status _lastError{};
  uint32_t _flushBytesCompleted = 0;
  uint16_t _flushDataChunkCount = 0;
  uint16_t _flushTransactionCount = 0;

  // Single cooperative operation and consume-once result state.
  OperationOptions _operationOptions{};
  OperationProgress _operation{};
  bool _operationResultReady = false;
  uint32_t _lastOperationRequestId = 0;
  uint8_t _initStep = 0;
  bool _operationPolled = false;     ///< True once the times below are valid.
  uint32_t _operationStartMs = 0;    ///< Time of the first poll.
  uint32_t _operationElapsedMs = 0;  ///< Longest time seen since then.
  uint32_t _operationLimitMs = 0;    ///< From the first poll to the deadline.
  uint32_t _operationDelayStartMs = 0;
  bool _operationDelayStarted = false;
  ScrollSetup _operationScroll{};
  uint32_t _compatRequestId = 0x80000000u;
  PanelPowerState _panelPowerState = PanelPowerState::UNKNOWN;
  uint32_t _transportTimeoutMs = 25;
  bool _commandMayBeOpen = false;  ///< The panel may still wait for arguments.

  // Wait after a content scroll. detach() and begin() keep it, the panel does not know them.
  uint32_t _gddramRestMs = 0;  ///< 0: no wait.
  uint32_t _gddramRestStartMs = 0;
  bool _gddramRestStarted = false;

  // Power-on timing
  PowerState _powerState = PowerState::OFF;
  uint32_t _powerOnMs = 0;
  bool _powerOnDelayStarted = false;

  // Scroll-row count cached for validating vertical scroll setup.
  uint8_t _verticalScrollTop = 0;
  bool _zoom = false;
  uint8_t _fade = 0;
  uint8_t _verticalScrollRows = 64;

  // Page cycling
  uint8_t _userPageCount = 1;
  uint8_t _activeUserPage = 0;

  // Page buffer iteration
  uint8_t _currentBufferPage = 0;
  bool _inPageIteration = false;

  // Health tracking
  DriverState _driverState = DriverState::UNINIT;
  uint32_t _lastOkMs = 0;
  uint32_t _lastErrorMs = 0;
  uint8_t _consecutiveFailures = 0;
  uint32_t _totalFailures = 0;
  uint32_t _totalSuccess = 0;
  Status _flushError{};  // Accumulated error for flush tracking
  bool _controlStateDirty = false;
  Status _controlStateError{};
};

}  // namespace SSD1315
