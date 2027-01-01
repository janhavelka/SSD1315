"""Tests an SSD1315 on a board over its console. Usage: python tools/run_ssd1315_hil.py --help

The board runs examples/01_basic_bringup_cli or examples/espidf_basic. docs/SSD1315_HIL_RUNBOOK.md says what to wire and how to start.
The chip cannot be read over I2C. So the plan "normal" knows what was sent, and the plan "picture" asks a person what the panel shows.
"""
import sys
import zlib

from testkit import BASE, main, row

WIDTH, HEIGHT = 128, 64
CFG = "power control contrast invert flip_x flip_y all_on zoom fade fade_step scroll area_top area_rows pages lit picture synced".split()
# the fields of cfg that each variant of the test picture changes. After "move" the chip has moved its own copy
VARIANTS = dict(flipx="flip_x", flipy="flip_y", invert="invert", dim="contrast", zoom="zoom", blink="fade", wake="", left="scroll", up="scroll", both="scroll", move="lit picture synced", parts="pages")
AT, PAGES = "<x:-128..255> <y:-64..127>", "<from:0..7> <to:0..7>"
ON_OFF = "<on|off>"
COMMANDS = BASE + [row(name, args, cls) for cls, rows in dict(
    cached=[("cfg", "-"), ("profile", "-"), ("health", "-"), ("textw", "<text:text 60>"), ("pixel", AT), ("buffer", "<page:0..7>"), ("addr", "-"), ("addr", "<0x3c|0x3d>"), ("own", "-")],
    read=[("scan", "-"), ("probe", "<addr:0x08..0x77>")],
    setting=[
        ("off", "-"), ("init", "-"), ("init", "<pages:1..8>"), ("recover", "-"), ("shutdown", "-"), ("invalidate", "-"),
        ("clear", "-"), ("fill", "-"), ("pattern", "<checker|columns|rows> <size:1..64>"), ("testpic", "-"), ("testpic", f"<{'|'.join(VARIANTS)}>"),
        ("text", "<text:text 60>"), ("textat", f"{AT} <text:text 60>"), ("char", f"{AT} <code:0..255> {ON_OFF}"), ("pixel", f"{AT} {ON_OFF}"),
        ("line", f"{AT} <x2:-128..255> <y2:-64..127> {ON_OFF}"), ("hline", f"{AT} <w:0..255> {ON_OFF}"), ("vline", f"{AT} <h:0..127> {ON_OFF}"),
        ("rect", f"{AT} <w:0..255> <h:0..127> {ON_OFF}"), ("fillrect", f"{AT} <w:0..255> <h:0..127> {ON_OFF}"),
        ("circle", f"{AT} <r:0..127> {ON_OFF}"), ("fillcircle", f"{AT} <r:0..127> {ON_OFF}"), ("bitmap", f"{AT} <w:1..64> <h:1..64> <data:hex 1..64>"),
        ("flush", "-"), ("flush all", "-"), ("flushrect", f"{AT} <w:0..255> <h:0..127>"),
        ("display", ON_OFF), ("contrast", "<1..255>"), ("invert", ON_OFF), ("allon", ON_OFF), ("flipx", ON_OFF), ("flipy", ON_OFF), ("zoom", ON_OFF),
        ("fade", "off"), ("fade", "<out|blink> <step:0..15>"),
        ("scrollh", f"<left|right> {PAGES} <speed:0..7>"), ("scrollv", f"<left|right> {PAGES} <speed:0..7> <rows:0..63>"),
        ("scroll", f"<left|right|up> {PAGES} <speed:0..7> <rows:0..63> <x:0..127> <x2:0..127>"), ("scroll stop", "-"), ("scrollarea", "<top:0..63> <rows:1..64>"),
        ("move", f"<left|right> {PAGES} <x:0..127> <x2:0..127>"),
        *((f"own {name}", "-") for name in ("attach", "init", "flush", "wake", "sleep", "resync", "shutdown", "detach")),
        ("own scroll", "<left|up|both>"), ("own move", "<left|right>"), ("own poll", "<transfers:0..8>"), ("stress", "<count:1..100000>"), ("selftest", "-")],
    load=[("cmd", "<data:hex 1..32>")], bus=[("busrecover", "-")]).items() for name, args in rows]


# ---------------------------------------------------------------- pictures, drawn here again
def box(x, y, w, h):
    return {(a, b) for a in range(max(x, 0), min(x + w, WIDTH)) for b in range(max(y, 0), min(y + h, HEIGHT))}


def frame(x, y, w, h):
    return box(x, y, w, h) - box(x + 1, y + 1, w - 2, h - 2)


def columns(x, y, *data):
    """Bytes of the RAM or of a font, the lowest bit is on top."""
    return {(x + i, y + bit) for i, byte in enumerate(data) for bit in range(8) if byte >> bit & 1}


def every_second(number):
    return {(x, y) for x, y in ALL if number(x, y) % 2}


def circle(x, y, r):
    """The nearest pixel for each of the eight parts."""
    arc = {(a, round((r * r - a * a) ** 0.5)) for a in range(r) if 2 * a * a <= r * r}
    return {(x + s * a, y + t * b) for p, q in arc for a, b in ((p, q), (q, p)) for s in (1, -1) for t in (1, -1)}


def disc(x, y, r):
    edge = circle(x, y, r)
    return {(a, b) for a, b in box(x - r, y - r, 2 * r + 1, 2 * r + 1) if min(q for p, q in edge if p == a) <= b <= max(q for p, q in edge if p == a)}


def moved(points, by):
    return {(x + by, y) for x, y in points if 0 <= x + by < WIDTH}


def ram(points):
    data = bytearray(WIDTH * HEIGHT // 8)
    for x, y in points:
        data[y // 8 * WIDTH + x] |= 1 << y % 8
    return data


def seen(points):
    """What cfg shows of this picture."""
    return dict(lit=str(len(points)), picture=f"0x{zlib.crc32(ram(points)):08x}")


EMPTY, ALL = set(), box(0, 0, WIDTH, HEIGHT)
LETTER_H = (0x7F, 0x08, 0x08, 0x08, 0x7F)
LEFT, BLOCKS = box(8, 8, 24, 16), box(8, 8, 24, 16) | box(100, 40, 20, 20)        # another picture in each mirror


# ---------------------------------------------------------------- steps
def said(effect, fields):
    """The fields, and that the console does not say that it has read a change back: this chip cannot be read."""
    return dict(fields, verified="no") if effect == "changed" else fields


def ask(command, code="OK", effect="none", more=None, **fields):
    return dict(command=command, expect=dict(code=code, effect=effect, fields=said(effect, fields)), **more or {})


def put(command, fields=None, **after):
    """A command that changes the panel, and what cfg must show then."""
    return dict(command=command, expect=dict(effect="changed", fields=said("changed", fields or {})), after=after)


def draw(command, points):
    return put(command, **seen(points))


def page(number, points):
    """All names and values of the answer of the command buffer."""
    data = ram(points)[number * WIDTH:][:WIDTH]
    want = dict(code="OK", detail="0", effect="none", rows="4", **{f"column.{i}": str(32 * i) for i in range(4)}, **{f"data.{i}": data[32 * i:][:32].hex() for i in range(4)})
    return dict(command=f"buffer {number}", judge=lambda answer, saved: None if answer == want else f"buffer shows {answer}")


def only_changed(fields):
    """These fields of cfg are not as in the plain test picture, and all others are."""
    def judge(answer, saved):
        old = [name for name in fields if answer[name] == saved["testpic"][name]]
        return f"{old} did not change" if old else None
    return dict(command="cfg", same="testpic", free=fields, judge=judge)


def refused(code, *commands):
    return [ask(command, code) for command in commands]


def by_hand(command, transfers, polls=1, wait_ms=0, judge=None, **after):
    """An operation that only "own poll" moves on. wait_ms: the panel needs this time, which begins with the next poll."""
    steps = polls * [ask("own poll 8", effect="changed")]
    steps += [ask("own poll 0", operation_state="active"), dict(wait_ms=wait_ms), ask("own poll 0")] if wait_ms else []
    return [dict(command=command, job="steps"), *steps,
            dict(command=None, expect=dict(effect="changed", fields=said("changed", dict(operation_state="succeeded", transfers=transfers if judge else str(transfers)))),
                         **dict(after=after) if after else {}, **dict(judge=judge) if judge else {})]


def pump_off(answer, saved):
    """One transfer switches the panel off, and one its charge pump if the module uses it."""
    wanted = "1" if saved["profile"]["pump"] == "0x10" else "2"
    return None if answer["transfers"] == wanted else f"{answer['transfers']} transfers and not {wanted}"


def stress(count):
    return dict(command=f"stress {count}", job=True, limit_ms=count * 500 + 10000,
                expect=dict(effect="changed", fields=said("changed", dict(ok=str(count), failed="0", max_picture_ms=[1, 5000]))), after=seen(EMPTY))


DRAW_BLOCKS = [draw("clear", EMPTY), draw("fillrect 8 8 24 16 on", LEFT), draw("fillrect 100 40 20 20 on", BLOCKS)]
READY = ask("status", state="READY", power="on", control="known", synced="yes", bright="no")
BRIGHT = ask("status", bright="yes", dark_in_ms=[1, 10000])
OFF = dict(power="off", control="unknown", synced="no")        # then only init brings the panel back
LOST = dict(power="unknown", control="unknown", synced="no")
# not the settings of a start, so that a driver or an ESP32 that starts again is seen
SET_OTHER = [put("contrast 200", contrast="200"), put("flipx on", flip_x="on"), put("flipy on", flip_y="on"), put("zoom on", zoom="on"),
             put("fade blink 15", fade="blink", fade_step="15"), put("scrollarea 8 40", area_top="8", area_rows="40")]
SELFTEST = "storage probe drawing flush power settings scroll page_buffer".split()
SCROLLS = ["scrollh left 0 7 7", "scrollh right 2 3 0", "scrollv left 0 7 7 1", "scrollv right 0 7 4 63", "scroll up 0 7 7 1 0 127", "scroll left 0 7 7 0 8 99"]


# ---------------------------------------------------------------- cases
def panel(name, *steps, **more):
    """What this case changes, "init" puts back: an empty picture and the settings of the start."""
    return dict(id=name, kind="check", state=["cfg"], steps=list(steps), **more)


def setting(name, field, way, values, *during):
    """One setting, which its own command puts back."""
    return dict(id=name, kind="write", state=["cfg"], field=field, set={field: way}, test_values=values, during=list(during))


def empty(name, *steps):
    """Whatever was there before. Nobody can put an old picture back, so a run begins and ends with an empty one."""
    return panel(name, *steps, free=CFG)


def start(bench):
    return [ask(f"addr {bench['probe']['addr']}"), ask("init", effect="changed")]


# ---------------------------------------------------------------- the plan "picture", for a person in front of the panel
LOOKS = [("testpic", "upright"), *((f"testpic {name}", look) for name, look in dict(
    flipx="mirrored", flipy="upside down", invert="dark on bright", dim="dim", zoom="stretched", blink="blinking", wake="upright", left="moves left", up="moves up",
    both="moves left and up", move="cut on the left", parts="upright").items()), ("pattern checker 8", "checkerboard"), ("fill", "all bright"), ("allon on", "all bright")]
ANSWERS = list(dict.fromkeys(look for _, look in LOOKS)) + ["nothing", "something else"]
QUESTION = "What does the panel show? The test picture is a frame with TOP LEFT in it, a disc below on the right and a line below on the left."
# no answer of the list, so the runner takes it for a question that nobody has answered, and not for a fault of the panel
SOON = " Look at once, it goes dark after 10 s. If you have looked later, type: too late"
BRIGHT_LOOKS = ("dark on bright", "all bright")


def shown(command, look):
    """A picture and its question, and what the next one needs."""
    name = command.replace(" ", "_")
    return [dict(id=name, kind="person", command=command, question=QUESTION + SOON * (look in BRIGHT_LOOKS), answers=ANSWERS, answer=look, off=dict(command="off", answer="nothing")),
            empty(f"{name}_end", ask("init", effect="changed"), ask("cfg", more=dict(same="start")))]


def picture(bench):
    """Each case needs the right for settings. Without it nothing is left, and the run is BLOCKED."""
    return dict(
        library="SSD1315", chip="SSD1315", start_writes="settings,picture", commands=COMMANDS,
        cases=[empty("start", *start(bench), ask("cfg", more=dict(save="start"))), *(case for command, look in LOOKS for case in shown(command, look))],
        not_tested=[("settings, bus and operations", "the plan normal has them")])


# ---------------------------------------------------------------- the plan "normal", it needs nobody
def normal(bench):
    address, others = bench["probe"]["addr"], [x["addr"] for x in bench["other_devices"]]
    everybody, second = sorted([address, *others]), "0x3d" if address == "0x3c" else "0x3c"
    nobody = next(a for a in (second, "0x77", "0x76", "0x75") if a not in everybody)
    return dict(
        library="SSD1315", chip="SSD1315", start_writes="settings,picture", commands=COMMANDS,
        config=dict(set={name: "init" for name in reversed(CFG)}),         # the last ones have no case of the kind write, so init is the first command that goes out
        cases=[
            empty("dark", *start(bench)),
            dict(id="start", kind="check", steps=[
                ask("cfg", power="on", control="known", synced="yes", scroll="off", all_on="off", more=dict(save="start")), ask("status", job="none"),
                ask("profile", width=str(WIDTH), height=str(HEIGHT)), ask("health", online="yes", failures="0"),
                ask("addr", addr=address, used=address), ask(f"addr {address}", addr=address, used=address), ask("own", attached="yes", initialized="yes"),
                ask("textw HH", width_px="12"), ask("pixel 0 0"), page(7, EMPTY), dict(command="help cmd", expect=dict(fields={"class": "load"})),
                ask("cancel", stopped="none")]),
            dict(id="bus", kind="check", steps=[
                ask("health", more=dict(save="health")),
                dict(command="scan", job=True, limit_ms=60000, expect=dict(fields=dict(
                    found=str(len(everybody)), **{f"addr.{i}" if others else "addr": a for i, a in enumerate(everybody)}))),
                ask("probe", addr=address, identity="none"), ask(f"probe {address}", addr=address), ask(f"probe {nobody}", "I2C_NACK_ADDR"),
                dict(command="health", same="health")]),                    # none of them counts
            # ------------------------------------------------ settings
            setting("contrast", "contrast", "contrast {contrast}", ["1", "255"], put("contrast 2", contrast="2"), put("recover")),
            setting("invert", "invert", "invert {invert}", ["on", "off"], BRIGHT, put("recover")),
            setting("allon", "all_on", "allon {all_on}", ["on", "off"], BRIGHT, put("recover", all_on="off"), ask("status", bright="no")),
            setting("flipx", "flip_x", "flipx {flip_x}", ["on", "off"], put("recover")),
            setting("flipy", "flip_y", "flipy {flip_y}", ["on", "off"], put("recover")),
            setting("zoom", "zoom", "zoom {zoom}", ["on", "off"], put("recover", zoom="off")),
            setting("power", "power", {"on": "display on", "off": "display off", "unknown": "init", "starting": "init"}, ["off", "on"], ask("status", bright="no", power="off"), put("display on", power="on"), put("display off", power="off")),
            panel("fade", put("fade out 4", fade="out", fade_step="4"), put("fade blink 15", fade="blink", fade_step="15"), put("fade off", fade="off", fade_step="0"),
                  put("fade blink 0", fade="blink"), put("recover", fade="off")),
            # ------------------------------------------------ pictures
            panel("shapes", *DRAW_BLOCKS, ask("pixel 31 23", pixel="on"), ask("pixel 32 23", pixel="off"), page(1, BLOCKS),
                  draw("fill", ALL), draw("clear", EMPTY), draw("pixel 127 63 on", {(127, 63)}), draw("pixel 127 63 off", EMPTY),
                  draw("line 0 0 63 63 on", {(n, n) for n in range(64)}), draw("line 63 63 0 0 off", EMPTY),
                  draw("hline -5 10 50 on", box(-5, 10, 50, 1)), draw("hline 0 10 45 off", EMPTY), draw("vline 10 60 50 on", box(10, 60, 1, 50)), draw("vline 10 60 4 off", EMPTY),
                  draw("rect 5 5 30 20 on", frame(5, 5, 30, 20)), draw("rect 5 5 30 20 off", EMPTY),
                  draw("bitmap 60 28 8 2 3c42", columns(60, 28, 0, 2, 1, 1, 1, 1, 2, 0)), draw("fillrect 60 28 8 2 off", EMPTY),
                  draw("circle 64 32 20 on", circle(64, 32, 20)), draw("circle 64 32 20 off", EMPTY), draw("fillcircle 64 32 20 on", disc(64, 32, 20)), draw("fillcircle 64 32 20 off", EMPTY)),
            panel("patterns", *(draw(f"pattern checker {n}", every_second(lambda x, y: x // n + y // n)) for n in (1, 8, 64)),
                  *(draw(f"pattern columns {n}", every_second(lambda x, y: x // n)) for n in (1, 8, 64)), *(draw(f"pattern rows {n}", every_second(lambda x, y: y // n)) for n in (1, 8, 32))),
            panel("text", draw("text HH", columns(0, 0, *LETTER_H, 0, *LETTER_H)), draw("textat 10 20 H", columns(0, 0, *LETTER_H, 0, *LETTER_H) | columns(10, 20, *LETTER_H)),
                  draw("text H", columns(0, 0, *LETTER_H)), draw("char 0 0 72 off", EMPTY), draw("char 100 40 72 on", columns(100, 40, *LETTER_H))),
            panel("flush", *DRAW_BLOCKS, ask("flush", bytes="0", transfers="0"), put("flush all", dict(bytes="1024")), put("flushrect 0 0 64 8", dict(bytes="64")), put("flushrect 120 0 50 64", dict(bytes="64")),
                  ask("flushrect 200 0 8 8", bytes="0", transfers="0")),
            # the same picture after each change
            panel("testpic", ask("testpic", effect="changed"), ask("cfg", more=dict(save="testpic")),
                  *(step for name, fields in VARIANTS.items() for step in (ask(f"testpic {name}", effect="changed", more=dict(job=True)), only_changed(fields.split()))), own=CFG),
            panel("parts", *(step for n in (1, 3, 8) for step in (
                *DRAW_BLOCKS, put(f"init {n}", pages=str(n), **seen(EMPTY)), ask(f"buffer {n}" if n < 8 else "cancel", "INVALID_CONFIG" if n < 8 else "OK"), draw("fillrect 8 8 24 16 on", LEFT), put("init", pages="8", **seen(EMPTY)))),
                put("init 1", pages="1"), *refused("UNSUPPORTED", "flush all", "flushrect 0 0 8 8", "move left 0 7 0 127", "selftest"), ask("flipx on", effect="changed", draw_again="yes"),
                put("fillrect 8 8 24 16 on", flip_x="on", synced="yes", **seen(LEFT)), put("scrollh left 0 7 7", scroll="on"), put("scroll stop", dict(draw_again="yes"), scroll="off", synced="no")),
            panel("off", ask("cfg", more=dict(save="off")), *SET_OTHER, draw("fill", ALL), BRIGHT,
                  *(2 * [ask("off", effect="changed"), ask("cfg", more=dict(same="off", free=list(OFF)), **OFF)]), ask("status", state="UNINIT", bright="no"), ask("probe", addr=address),
                  *refused("NOT_INITIALIZED", "pixel 0 0 on", "flush all", "display on"), *refused("CONTROL_STATE_UNKNOWN", "selftest"), ask("init", effect="changed"), ask("cfg", more=dict(same="off")), READY, own=CFG),
            # the console ends a bright picture by itself, as off does
            panel("bright", draw("fill", ALL), BRIGHT, dict(command="status", until=dict(bright="no"), tries=60, wait_ms=500, after=dict(**OFF, **seen(EMPTY))), ask("status", state="UNINIT"), put("init", power="on", control="known", synced="yes"), READY),
            # ------------------------------------------------ motion
            panel("scroll", *DRAW_BLOCKS, *(step for command in SCROLLS for step in (put(command, scroll="on"), *refused("STATE_ERROR", "pixel 0 0 on", "move left 0 7 0 127"), put("scroll stop", scroll="off"))),
                  *(step for way in ("left", "up", "both") for step in (*by_hand(f"own scroll {way}", 3, scroll="on"), put("scroll stop", scroll="off"))),
                  put("scrollarea 8 40", area_top="8", area_rows="40"), put("scrollv right 0 7 0 39", scroll="on"), put("recover", scroll="off", area_top="0", area_rows="64")),
            panel("move", *DRAW_BLOCKS, draw("move left 0 7 0 127", moved(BLOCKS, -1)), draw("move right 0 7 0 127", BLOCKS), draw("move right 0 3 0 63", moved(LEFT, 1) | BLOCKS - LEFT)),
            # ------------------------------------------------ registers, start and stop
            panel("recover", *SET_OTHER, *DRAW_BLOCKS, dict(command="invalidate", after=LOST), *refused("CONTROL_STATE_UNKNOWN", "pixel 0 0 on", "flush all", "display on", "selftest"),
                  put("recover", power="on", control="known", synced="yes", zoom="off", fade="off", fade_step="0", area_top="0", area_rows="64"), READY),
            panel("cmd", *DRAW_BLOCKS, put("cmd e3 confirm", **LOST), put("recover", power="on", control="known", synced="yes"),
                  put("cmd 81ff confirm", **LOST), put("cmd d33f40 confirm"), put("cmd a5a7ae2e confirm"), put("recover", power="on", control="known", synced="yes"), READY),
            panel("init", *SET_OTHER, *DRAW_BLOCKS, ask("init", effect="changed"), ask("cfg", more=dict(same="start")), READY),
            panel("shutdown", put("shutdown", power="off", control="unknown"), *refused("NOT_INITIALIZED", "display on", "pixel 0 0 on"), ask("status", state="UNINIT"), put("recover", power="on", control="known"), READY),
            panel("busrecover", *DRAW_BLOCKS, put("busrecover confirm"), ask("probe", addr=address)),
            panel("selftest", *SET_OTHER[:-1], *DRAW_BLOCKS, dict(command="selftest", job=True, limit_ms=30000, after={}, expect=dict(effect="changed", fields=dict(
                restored="no", rows=str(len(SELFTEST)), **{f"passed.{i}": name for i, name in enumerate(SELFTEST)}))), READY),
            dict(id="address", kind="check", state=["cfg", "addr"], own=["addr", "used"], restore=["addr {addr}", "init"], steps=[
                *([] if second in others else [                            # never binds the driver to a device that answers there
                    ask(f"probe {second}", "I2C_NACK_ADDR"), ask(f"addr {second}", addr=second, used=address), READY, ask("own attach", effect="changed"), ask("addr", addr=second, used=second), ask("own", attached="yes", initialized="no")]),
                ask(f"addr {address}"), put("init"), ask("addr", addr=address, used=address), READY]),
            # ------------------------------------------------ operations that "own poll" moves on
            panel("cancel", dict(command="own sleep", job="steps"), ask("own poll 0", operation_state="active"), ask("cancel", stopped="own sleep"),
                  ask(None, "CANCELLED", sent_state="none"), READY, *DRAW_BLOCKS,
                  dict(command="stress 100000", job=True, limit_ms=50100000, cancel_ms=2000, expect=dict(code="CANCELLED", effect="changed", fields=dict(failed="0")), after=seen(EMPTY)),
                  ask("result", name="stress"), ask("status", job="none"), READY,
                  dict(command="own resync", job="steps"), ask("own poll 8", effect="changed"), *refused("BUSY", "fill", "contrast 1", "own sleep"), ask("cancel", stopped="own resync"),
                  dict(command=None, expect=dict(code="CANCELLED", effect="changed", fields=dict(sent_state="partial")), after=LOST),
                  put("recover", power="on", control="known", synced="yes"), READY),
            panel("owner", ask("cfg", more=dict(save="owner")), *SET_OTHER[:2], *DRAW_BLOCKS, ask("own detach"), ask("own", attached="no", initialized="no"), *refused("NOT_INITIALIZED", "probe", "contrast 1"),
                  ask("own attach"), ask("own", attached="yes", initialized="no"), *by_hand("own init", 17, polls=3), ask("cfg", power="off", more=dict(same="owner", free=["power", "synced"])),
                  *by_hand("own resync", 42, polls=10, wait_ms=150), ask("cfg", more=dict(same="owner")), READY, own=CFG),
            panel("own", ask("profile", more=dict(save="profile")), put("flipx off", flip_x="off"), *DRAW_BLOCKS, *by_hand("own sleep", 1, power="off"), *by_hand("own wake", 1, wait_ms=150, power="on"), READY,
                  *by_hand("own move left", 1, wait_ms=50, synced="no", **seen(moved(BLOCKS, -1))), *by_hand("own flush", 24, polls=3, synced="yes"), *by_hand("own move right", 1, wait_ms=50, synced="no", **seen(BLOCKS)),
                  *by_hand("own resync", 42, polls=10, wait_ms=150, synced="yes"), *by_hand("own shutdown", [1, 2], judge=pump_off, power="off", control="unknown"), *by_hand("own resync", 42, polls=10, wait_ms=150, power="on", control="known"),
                  ask("own poll 1", "NO_JOB"), READY),
            # ------------------------------------------------ commands that must do nothing
            dict(id="refused", kind="check", steps=[
                *refused("BAD_ARGUMENT", "cfg 1", "buffer 8", "probe 0x07", "addr 0x3e", "textw"), *refused("UNKNOWN_COMMAND", "fillall", "CFG", "demo")]),
            panel("refused_setting",
                  *refused("BAD_ARGUMENT", "pixel 0", "pixel 256 0", "contrast 0", "contrast 256", "contrast", "invert 2", "fill 1", "init 0", "init 9", "pattern dots 8", "pattern checker 0", "pixel 0 64000 on", "fade out 16", "scrollh up 0 7 0",
                           "scrollh left 0 8 0", "scrollarea 0 65", "own poll 9", "own scroll right", "stress 0", "testpic all"),
                  *refused("INVALID_CONFIG", "scrollh left 5 2 0", "move left 5 2 0 127", "scrollarea 40 40"), *refused("BUFFER_TOO_SMALL", "bitmap 0 0 8 8 3c42"), dict(wait_ms=0, after={})),
            panel("refused_cmd", *refused("CONFIRM_MISSING", "cmd a5"), *refused("BAD_ARGUMENT", "cmd a confirm"), dict(wait_ms=0, after={})),
            panel("refused_bus", *refused("CONFIRM_MISSING", "busrecover"), dict(wait_ms=0, after={})),
            # ------------------------------------------------ for a long time
            dict(id="pictures", kind="soak", state=["cfg"], cycles=5, cycle_ms=30000, fresh="each answer OK says that the bus took the bytes, the panel cannot be read", cycle=[
                *SET_OTHER, *DRAW_BLOCKS, put("display off", power="off"), put("display on", power="on"), stress(20), put("recover", zoom="off", fade="off", fade_step="0", area_top="0", area_rows="64"),
                ask("health", failures="0", total_failed="0"), READY]),
            dict(id="end", kind="check", steps=[ask("cfg", more=dict(same="start")), ask("health", online="yes", failures="0")]),
        ],
        not_tested=[(f"picture of {command!r}", "nobody looked, the plan picture asks a person") for command, _ in LOOKS] + [
            ("RAM of the panel", "the chip cannot be read over I2C, so only what was sent is known"),
            ("electrical settings", "profile shows charge pump, reference current, pre-charge and the others, nobody compares them with the module"),
            ("first start", "the firmware starts the panel before the run, and the run does not ask whether that was good"),
            ("supply of the panel", "a panel that had no power for a moment answers like a good one"),
            ("missing panel", "nobody knows what a write without an answer has done, so only the PC test has it"),
            ("other sizes than 128x64", "the plan draws for this one"),
            ("color", "only changes the text for people")],
    )


if __name__ == "__main__":
    sys.exit(main(dict(normal=normal, picture=picture), __file__))
