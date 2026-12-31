#!/usr/bin/env python3
"""Make src/led_spread.h from the list of LED pins in src/leddrv.c.

    make_led_spread.py          (run in the repository; after changing led_pins)

led_dcol_masks() has to turn "which LEDs of this double column are lit" into
"which pins of port A and of port B are outputs", 176 times for every frame.
Bit by bit that took 10 to 20 ms a frame. The tables made here do it four
bits at a time: led_spread[port][n][v] = the pins of that port for bits
4n .. 4n+3 = v of a word that has one bit per pin of led_pins.
"""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "..", "..", "src")


def pins(defined):
    """[(port, pin number)] in the order of led_pins, with the given macros defined."""
    text = open(os.path.join(SRC, "leddrv.c")).read()
    body = text[text.index("led_pins[LED_PINCOUNT] = {"):]
    body = body[:body.index("};")]
    out, state = [], None                   # state: whether the lines of a conditional part count
    for line in body.splitlines():
        s = line.strip()
        if s.startswith("#if"):
            state = any(name in defined for name in re.findall(r"[A-Z][A-Z0-9_]+", s))
        elif s.startswith("#else"):
            state = not state
        elif s.startswith("#endif"):
            state = None
        else:
            m = re.match(r"PINDESC\((\w), (\d+)\)", s)
            if m and state in (None, True):
                out.append((m.group(1), int(m.group(2))))
    assert len(out) == 23, len(out)
    return out


def table(p):
    lines = []
    for port in "AB":
        lines.append("\t{")
        for n in range(6):
            row = []
            for v in range(16):
                mask = 0
                for b in range(4):
                    i = 4 * n + b
                    if v >> b & 1 and i < len(p) and p[i][0] == port:
                        mask |= 1 << p[i][1]
                row.append("0x%05x" % mask)
            lines.append("\t\t{ " + ", ".join(row) + " },")
        lines.append("\t},")
    return "\n".join(lines)


def main():
    out = ["/* Made by tools/badgefun/make_led_spread.py from led_pins in leddrv.c: do not",
           " * edit, make it again. led_spread[port A, B][n][v]: the pins of that port for",
           " * bits 4n .. 4n+3 = v of a word with one bit per LED pin. */",
           "static const uint32_t led_spread[2][6][16] = {",
           "#if defined(HARDWARE_REV3)", table(pins({"HARDWARE_REV3"})),
           "#elif defined(LED_T_PB6)", table(pins({"LED_T_PB6"})),
           "#else", table(pins(set())), "#endif", "};", ""]
    open(os.path.join(SRC, "led_spread.h"), "w").write("\n".join(out))
    print("src/led_spread.h written")


if __name__ == "__main__":
    main()
