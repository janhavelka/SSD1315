# SSD1315 HIL Runbook

`tools/run_ssd1315_hil.py` sends the commands of the diagnostic console
(`examples/README.md`) to a board, compares each answer, puts the settings of the start
back and ends with one verdict. The console is a diagnostic tool, not a production bus
manager. Write the outcome into the [hardware ledger](SSD1315_HARDWARE_VALIDATION.md).

An SSD1315 cannot be read over I2C. So there are two plans with separate verdicts:

| Plan | What it proves |
| --- | --- |
| `normal` | All commands, settings and operations as the driver and the bus see them. It needs nobody. Its result names each picture as `not_tested`, because nobody looked |
| `picture` | What a person sees on the panel: 16 pictures, one question for each |

## 1. What to wire

One panel at SDA GPIO 8 and SCL GPIO 9 with pull-ups, supply and ground. `RES#` needs
the reset of the module or of the board. Other pins, another address and other electrical
settings stand in `examples/common/BoardConfig.h`. The plans draw for 128x64 pixels.

## 2. Build and flash

Use a clean checkout: the runner compares all 40 digits of the commit and takes no
firmware from changed files.

```powershell
git status --short
.\scripts\pio.cmd run -e esp32s3dev --target upload --upload-port <PORT>
```

`esp32s2dev` is for the ESP32-S2. For ESP-IDF, in an activated environment:

```sh
idf.py -C examples/espidf_basic set-target <esp32s3 or esp32s2>
idf.py -C examples/espidf_basic -p <PORT> build flash
```

## 3. The bench file

Copy `docs/hil/bench.example.json` to a place outside of the repository, one file for
each panel, and change:

| Field | What to write |
| --- | --- |
| `board` | The six digits that `version` shows as `board` |
| `label` | Your name for the board, as it is written on it |
| `target` | `esp32s3` or `esp32s2` |
| `dtr` | `true` for the ESP32-S2 with Arduino (USB CDC with TinyUSB), else `false` |
| `part` | Module and marking as you read them. The chip has no identity register, so `part_proof` stays `person` |
| `probe` | `0x3c`, or `0x3d` with firmware that was built for it, see `examples/README.md` |
| `supply_mv`, `wiring` | What you measured and connected, also pull-ups, `RES#` and IREF |
| `other_devices` | Every other device on the bus as `{"addr": "0x50", "name": "EEPROM", "general_call_ok": true}` |
| `allowed_classes` | Without `load` the raw bytes of `cmd` are left out, without `bus` the command `busrecover` |
| `operator` | Your initials |

Each start of the firmware frees the bus with nine clocks and a Stop, also if `bus` is not
allowed. Do not connect a device that must not see them.

## 4. The runs

Press reset, close every terminal and start from the checkout that the firmware was
built from. A port needs `pyserial`.

```text
python tools/run_ssd1315_hil.py --bench <BENCH_FILE> --dry-run --full
python tools/run_ssd1315_hil.py --bench <BENCH_FILE> --port <PORT> --framework arduino --full
python tools/run_ssd1315_hil.py --bench <BENCH_FILE> --port <PORT> --framework arduino --full --plan picture
```

The first line opens nothing and lists every command. `--framework esp-idf` is for the
ESP-IDF example. Without `--full` or an `--allow` option the runner changes nothing.
`--soak-seconds <S>` or `--soak-cycles <N>` makes the soak of the plan `normal` longer,
up to 7 days. It sends changing pictures and settings that a restart of the driver would
lose. `--help` lists all options.

The plan `picture` shows a picture, asks "What does the panel show?" and lists the
possible answers in another order each time. Look at the panel and type the words of the
answer, for example `upside down`. Then the panel goes off, and the same question wants
`nothing`. Without an answer in 5 minutes the run ends. The test picture is a frame with
TOP LEFT in it, a disc below on the right and a line below on the left, so each mirrored
or cut picture looks different.

Look at once when a question says so: the console itself ends a bright picture after 10 s.
Type `too late` if you did not see it. This is no fault of the panel, the run is then
INCONCLUSIVE, and the other pictures still come.

A run begins with an empty picture and the settings of `BoardConfig.h`, whatever was typed
before, so a panel that was off is on. After each case, also after a failure, Ctrl+C or a
lost port, the runner of the plan `normal` sends `init` as soon as it can (if it does not
understand something, `off` before it) and compares all settings with the start. If a run
was killed, `--restore-from <FOLDER>` does this. The plan `picture` switches the panel off
with `off` after each picture, and `init` brings it back.

## 5. The verdict

| Verdict | Exit code | Meaning |
| --- | --- | --- |
| PASS | 0 | Everything that the options allow ran and was good, and the settings are as before |
| FAIL | 1 | Board, panel or library did something wrong |
| BLOCKED | 2 | Nothing was tested, for example wrong firmware, a wrong bench file, or the plan `picture` without `--full` |
| INCONCLUSIVE | 3 | Nobody can tell, for example after Ctrl+C, a lost port, a question without an answer or `too late` |

`hil_logs/<run_id>/` has `result.json` with every step and with `not_tested`, and
`raw.log` with every byte. Only the `result.json` of the newest full run for each target
and framework is stored, as `docs/hil/<run_id>.json`. `tools/testkit/check_results.py`
checks the stored files.

No run says anything about the RAM of the panel, a supply that was away for a moment, the
controller on the module, voltages or the timing on the wires. `probe` and `scan` only see
that a device answers. Nobody compares the electrical settings that `profile` shows with the
module, and the run does not know whether the first start of the firmware was good.

CI runs both plans against the console with a model of the panel, and again with one fault
each that must not pass: `python tools/test_ssd1315_plan.py`. The plan `picture` gets typed
answers there: right ones, one wrong one, `too late` and none. This is no hardware evidence.

## 6. What the data sheet leaves open

Do these by hand in a terminal, and write the result into the ledger with the module, its
electrical settings and the temperature.

1. **Two frames after a content scroll.** `testpic move` moves the picture 32 times by one
   column with the shortest wait, and sends only the empty edge. The picture must be 32
   columns further left, complete and with straight lines. The plan `picture` asks this
   too. Do it again on a warm and on a cold module.
2. **Direction and columns with `flipX`.** The data sheet does not say whether the segment
   remap also turns a scroll. Look which way the picture goes, and which half moves:

   ```text
   flipx on
   testpic
   scrollh left 0 7 7
   scroll stop
   scroll left 0 7 7 0 0 63
   scroll stop
   testpic
   cmd 2d00000107007f confirm
   off
   ```

   Send the line with `cmd` several times. It is the content scroll to the left without the
   driver, so nothing repairs the picture afterwards. Do the same after `flipx off`.
3. **Oscillator codes below 8.** The data sheet has a frequency only for code 8. The driver
   assumes that a smaller code is at least half as fast. Build with
   `config.oscFrequency = 0` in `BoardConfig.h`, start `testpic` and `scrollh left 0 7 7`,
   and stop the time of ten turns. One turn is 256 frames and must take at most 5.6 s with
   the other settings as they are (2.8 s with code 8). Then run the plan `picture`.
4. **A command that lacks its argument.** The data sheet does not say whether the chip waits
   for the argument over a Stop:

   ```text
   testpic
   cmd 81 confirm
   cmd ae confirm
   off
   ```

   If the picture stays after `cmd ae`, the chip took it as the contrast and keeps waiting. If
   the panel goes dark, a Stop ends an open command. The driver is right in both cases.

## 7. Faults

Only if it is safe for board and panel. The runner cannot do these.

| Fault | What must happen |
| --- | --- |
| No panel | The start, `init` and `probe` say `I2C_BUS_ERROR`, `probe 0x3c` says `I2C_NACK_ADDR`, and the console still works |
| The panel was away for a moment | Nothing sees it if no transfer ran meanwhile, and the panel stays dark. `recover` brings settings and picture back |
| SDA held low | Commands end with an error after the limit of the transfer, `busrecover confirm` and `recover` work after the line is free |
| `RES#` pulsed | The panel is dark, `cfg` still shows the old settings. `recover` brings the picture back |

## 8. An old picture stays visible

An OLED that shows the same picture for a long time keeps a shadow of it. Use these
commands before you look for a fault in the driver:

```text
init
display off
display on
pattern checker 8
off
```

- A shadow with `display off` is in the panel, not in its RAM.
- Old content that is gone with `display off` and comes back with `display on` is in the RAM.
  Switch the supply off and on, then try `init` again.
- If another panel is clean with the same firmware, the first panel is the cause. If it
  shows the same old pixels, compare wiring, electrical settings and a trace of the bus.

## 9. Evidence

- `result.json` and `raw.log` of both plans.
- A photo or video of the test picture, of a full bright panel and of a scroll.
- A photo of the wiring, with supply, pull-ups and `RES#`.
- With a logic analyzer: the address, the control bytes `0x00` and `0x40`, the window of a
  flush, the bytes of a scroll, no transfer during the two frames after `move`, and the
  clock of the bus.
- Every fault of section 7 that was not tried, and why.
