# Examples

| Folder | What it does |
| --- | --- |
| `01_basic_bringup_cli/` | Diagnostic console on Arduino |
| `espidf_basic/` | The same console on ESP-IDF |
| `common/` | Sources of the console and the I2C callback for both frameworks |
| `common/testkit/` | Shared console and I2C bus, a copy that is never edited here |

SDA is GPIO 8 and SCL is GPIO 9, both need pull-ups. `common/BoardConfig.h` changes
that, and the size and the electrical settings of the panel.

The examples start with a 128x64 panel at 0x3C that uses the charge pump of the chip.
For the other address set the build define `SSD1315_I2C_ADDRESS=0x3D`. With PlatformIO
it stands in `build_flags` as `-DSSD1315_I2C_ADDRESS=0x3D`, for ESP-IDF in the
environment variable `EXTRA_CPPFLAGS`.

## Start the console

```bash
python -m platformio run -e esp32s3dev -t upload -t monitor
idf.py -C examples/espidf_basic set-target esp32s3 build flash monitor
```

Both work with ESP32-S3 (USB Serial/JTAG) and ESP32-S2 (USB CDC). Use
`esp32s2dev` or `esp32s2` for the S2.

The start frees the bus and switches the panel on with an empty picture. Without a
panel the console says so and works, `init` tries again. It does not wait for a
terminal, so press Enter if you see no prompt.

## A first session

```text
> version
> testpic
> cfg
> text Hello 123
> contrast 200
> invert on
> invert off
> stress 100
> selftest
> off
```

`help` lists all commands, `help picture` one group and `help text` one command.
Commands are lower case, numbers are decimal or `0x`. `cancel` stops a command
that runs. The list is also in the [README](../README.md#console-commands).

- The chip has no register that can be read over I2C. `cfg` and `status` show what the
  driver has sent, and `unknown` after a transfer that was lost. Only a person can see
  what the panel shows, so the end of a command says `verified=no`.
- OK comes after the panel has the whole picture. Each drawing command sends its picture.
- `off` always works, also without the driver or after a lost transfer. It ends a command
  that runs and switches the panel and its charge pump off, at each address where this
  console has switched a panel on. After it only `init` brings a picture back.
- A picture with more than half of the pixels on goes out after 10 s, because an OLED
  ages: `fill`, `allon on`, or `invert on` with a dark picture. The console then does the
  same as `off` and says `dark` with the address and the result. `status` shows the time
  that is left. The 10 s do not count for what the raw bytes of `cmd` show: that stays
  until `off`.
- `addr 0x3d` selects the other address for the next `init` or `own attach`. A panel that
  is on at the old address goes dark before that, and the console says `dark`.
- After `cmd`, `invalidate` or a lost transfer the settings are unknown, and the driver
  refuses most calls until `recover` or `init`.
- `init 1` starts with a page buffer of one page. Each command then draws a new picture,
  and nothing of the old one stays. Where the picture must go out again, as after `flipx`
  and `scroll stop`, the answer says `draw_again=yes`.
- `selftest` tries all kinds of calls and sends the old settings and the old picture
  again. It says `restored=no`, because nobody can read them back. It needs the whole
  picture in RAM, so after `init 1` it asks for `init`.
- `BUSY` means that another command runs. `DRIVER_BUSY` is the `BUSY` of the driver.
- `probe` sees that a device answers. The SSD1315 has no identity register.

## The owner style by hand

The `own` commands start an operation that moves on only with `own poll`, so
every step can be watched, and stopped with `cancel`:

```text
> own sleep
> own poll 1
> own
> own wake
> own poll 1
```
