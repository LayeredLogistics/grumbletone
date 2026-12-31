#!/usr/bin/env python3
"""Host preview of the 128x128 Grumbletone face.

Drawing follows main/face.cc, main/cards.cc, main/sketch.cc, main/menu.cc, and the 5x7 font.
Frames are scaled 4x with nearest-neighbour and written as animated GIFs.
"""

from __future__ import annotations

import math
import os
import subprocess
import tempfile

from PIL import Image

W = 128
H = 128
SCALE = 4

# Same 5x7 columns as main/font5x7.h. Bit 0 is the top row.
FONT = [
    (0x00, 0x00, 0x00, 0x00, 0x00),
    (0x00, 0x00, 0x5F, 0x00, 0x00),
    (0x00, 0x07, 0x00, 0x07, 0x00),
    (0x14, 0x7F, 0x14, 0x7F, 0x14),
    (0x24, 0x2A, 0x7F, 0x2A, 0x12),
    (0x23, 0x13, 0x08, 0x64, 0x62),
    (0x36, 0x49, 0x55, 0x22, 0x50),
    (0x00, 0x05, 0x03, 0x00, 0x00),
    (0x00, 0x1C, 0x22, 0x41, 0x00),
    (0x00, 0x41, 0x22, 0x1C, 0x00),
    (0x08, 0x2A, 0x1C, 0x2A, 0x08),
    (0x08, 0x08, 0x3E, 0x08, 0x08),
    (0x00, 0x50, 0x30, 0x00, 0x00),
    (0x08, 0x08, 0x08, 0x08, 0x08),
    (0x00, 0x60, 0x60, 0x00, 0x00),
    (0x20, 0x10, 0x08, 0x04, 0x02),
    (0x3E, 0x51, 0x49, 0x45, 0x3E),
    (0x00, 0x42, 0x7F, 0x40, 0x00),
    (0x42, 0x61, 0x51, 0x49, 0x46),
    (0x21, 0x41, 0x45, 0x4B, 0x31),
    (0x18, 0x14, 0x12, 0x7F, 0x10),
    (0x27, 0x45, 0x45, 0x45, 0x39),
    (0x3C, 0x4A, 0x49, 0x49, 0x30),
    (0x01, 0x71, 0x09, 0x05, 0x03),
    (0x36, 0x49, 0x49, 0x49, 0x36),
    (0x06, 0x49, 0x49, 0x29, 0x1E),
    (0x00, 0x36, 0x36, 0x00, 0x00),
    (0x00, 0x56, 0x36, 0x00, 0x00),
    (0x00, 0x08, 0x14, 0x22, 0x41),
    (0x14, 0x14, 0x14, 0x14, 0x14),
    (0x41, 0x22, 0x14, 0x08, 0x00),
    (0x02, 0x01, 0x51, 0x09, 0x06),
    (0x32, 0x49, 0x79, 0x41, 0x3E),
    (0x7E, 0x11, 0x11, 0x11, 0x7E),
    (0x7F, 0x49, 0x49, 0x49, 0x36),
    (0x3E, 0x41, 0x41, 0x41, 0x22),
    (0x7F, 0x41, 0x41, 0x22, 0x1C),
    (0x7F, 0x49, 0x49, 0x49, 0x41),
    (0x7F, 0x09, 0x09, 0x01, 0x01),
    (0x3E, 0x41, 0x41, 0x51, 0x32),
    (0x7F, 0x08, 0x08, 0x08, 0x7F),
    (0x00, 0x41, 0x7F, 0x41, 0x00),
    (0x20, 0x40, 0x41, 0x3F, 0x01),
    (0x7F, 0x08, 0x14, 0x22, 0x41),
    (0x7F, 0x40, 0x40, 0x40, 0x40),
    (0x7F, 0x02, 0x04, 0x02, 0x7F),
    (0x7F, 0x04, 0x08, 0x10, 0x7F),
    (0x3E, 0x41, 0x41, 0x41, 0x3E),
    (0x7F, 0x09, 0x09, 0x09, 0x06),
    (0x3E, 0x41, 0x51, 0x21, 0x5E),
    (0x7F, 0x09, 0x19, 0x29, 0x46),
    (0x46, 0x49, 0x49, 0x49, 0x31),
    (0x01, 0x01, 0x7F, 0x01, 0x01),
    (0x3F, 0x40, 0x40, 0x40, 0x3F),
    (0x1F, 0x20, 0x40, 0x20, 0x1F),
    (0x7F, 0x20, 0x18, 0x20, 0x7F),
    (0x63, 0x14, 0x08, 0x14, 0x63),
    (0x03, 0x04, 0x78, 0x04, 0x03),
    (0x61, 0x51, 0x49, 0x45, 0x43),
]


def rgb565(r, g, b):
    return ((r & 0xF8), (g & 0xFC), (b & 0xF8))


class Canvas:
    def __init__(self):
        self.px = [(0, 0, 0)] * (W * H)

    def clear(self, color):
        self.px = [color] * (W * H)

    def pixel(self, x, y, color):
        if 0 <= x < W and 0 <= y < H:
            self.px[y * W + x] = color

    def fill_rect(self, x, y, w, h, color):
        for yy in range(y, y + h):
            for xx in range(x, x + w):
                self.pixel(xx, yy, color)

    def text_width(self, text, scale=1):
        return len(text) * 6 * scale

    def text(self, x, y, text, color, scale=1):
        cx = x
        for ch in text:
            if "a" <= ch <= "z":
                ch = chr(ord(ch) - 32)
            if ord(ch) < 32 or ord(ch) > 90:
                ch = "?"
            glyph = FONT[ord(ch) - 32]
            for col in range(5):
                bits = glyph[col]
                for row in range(7):
                    if bits & (1 << row):
                        self.fill_rect(cx + col * scale, y + row * scale, scale, scale, color)
            cx += 6 * scale

    def image(self):
        img = Image.new("RGB", (W, H))
        img.putdata(self.px)
        return img.resize((W * SCALE, H * SCALE), Image.NEAREST)


def C(r, g, b):
    return rgb565(r, g, b)


def fill_circle(cv, cx, cy, r, color):
    for y in range(-r, r + 1):
        span = int(math.sqrt(r * r - y * y))
        cv.fill_rect(cx - span, cy + y, span * 2 + 1, 1, color)


def ring(cv, cx, cy, r, color):
    for a in range(0, 360, 4):
        rad = a * 3.1415926 / 180.0
        cv.pixel(cx + int(math.cos(rad) * r), cy + int(math.sin(rad) * r), color)
        cv.pixel(cx + int(math.cos(rad) * (r - 1)), cy + int(math.sin(rad) * (r - 1)), color)


def line(cv, x0, y0, x1, y1, color):
    dx = abs(x1 - x0)
    sx = 1 if x0 < x1 else -1
    dy = -abs(y1 - y0)
    sy = 1 if y0 < y1 else -1
    err = dx + dy
    while True:
        cv.pixel(x0, y0, color)
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy


def draw_magic_eye(cv, cx, cy, r, open_, glow):
    g = int(90 + glow * 140)
    fill_circle(cv, cx, cy, r + 2, C(40, 28, 16))
    ring(cv, cx, cy, r + 2, C(180, 140, 60))
    fill_circle(cv, cx, cy, r, C(10, g // 3, 12))
    half = 0.15 + (1.0 - open_) * 1.15
    for y in range(-r, r + 1):
        for x in range(-r, r + 1):
            if x * x + y * y > r * r:
                continue
            ang = math.atan2(float(x), float(-y))
            shadow = abs(ang) < half and y < r // 3
            if shadow:
                cv.pixel(cx + x, cy + y, C(4, 18, 8))
            else:
                bright = int(40 + glow * 180)
                dist = math.sqrt(x * x + y * y) / r
                gg = int(bright * (1.05 - dist * 0.35))
                cv.pixel(cx + x, cy + y, C(20, gg, 30))
    fill_circle(cv, cx, cy, 2, C(180, 255, 140))


def draw_tube(cv, x, y, h, bright, popped, t):
    cv.fill_rect(x, y, 14, h, C(60, 40, 28))
    cv.fill_rect(x + 2, y + 2, 10, h - 4, C(20, 10, 6))
    if not popped:
        gh = int((h - 8) * (0.35 + bright * 0.65))
        glow = C(int(80 + bright * 160), int(30 + bright * 70), 8)
        cv.fill_rect(x + 4, y + h - 4 - gh, 6, gh, glow)
        line(cv, x + 7, y + h - 6, x + 7, y + 6, C(255, 200, 80))
    else:
        cv.fill_rect(x + 3, y + 4, 8, h - 8, C(30, 24, 20))
        spark = (t // 80) % 3
        cv.pixel(x + 6 + spark, y - 2, C(255, 240, 160))
        cv.pixel(x + 4, y - 4, C(255, 120, 40))
        fill_circle(cv, x + 8, y - 8 - int((t // 60) % 6), 2, C(70, 70, 70))
        fill_circle(cv, x + 4, y - 12 - int((t // 90) % 5), 2, C(50, 50, 50))
    cv.fill_rect(x + 1, y + h, 12, 3, C(90, 90, 90))


def draw_knob(cv, cx, cy, angle, drop):
    y = cy + drop
    fill_circle(cv, cx, y, 7, C(70, 42, 24))
    ring(cv, cx, y, 7, C(160, 110, 50))
    ix = cx + int(math.cos(angle) * 4)
    iy = y + int(math.sin(angle) * 4)
    line(cv, cx, y, ix, iy, C(230, 200, 120))
    if drop > 2:
        line(cv, cx - 10, y - 2, cx - 8, y + 2, C(200, 200, 200))
        line(cv, cx + 10, y - 2, cx + 8, y + 2, C(200, 200, 200))


def draw_moustache(cv, cx, cy, wiggle):
    hair = C(28, 22, 18)
    lift = int(wiggle * 2)
    for i in range(16):
        x = cx - 4 - i
        y = cy + int(math.sin(i * 0.45) * 3) - ((i - 10) if i > 10 else 0) + lift
        cv.pixel(x, y, hair)
        cv.pixel(x, y + 1, hair)
        cv.pixel(x, y - 1, C(50, 40, 32))
    for i in range(16):
        x = cx + 4 + i
        y = cy + int(math.sin(i * 0.45) * 3) - ((i - 10) if i > 10 else 0) - lift
        cv.pixel(x, y, hair)
        cv.pixel(x, y + 1, hair)
        cv.pixel(x, y - 1, C(50, 40, 32))


def draw_cone(cv, cx, cy, r, open_):
    fill_circle(cv, cx, cy, r + 3, C(50, 36, 22))
    ring(cv, cx, cy, r + 3, C(120, 90, 40))
    inner = 4 + int(open_ * 8)
    rr = r
    while rr >= inner:
        shade = 150 - (r - rr) * 3
        ring(cv, cx, cy, rr, C(shade, shade - 30, 70))
        rr -= 3
    fill_circle(cv, cx, cy, inner, C(30, 22, 16))
    fill_circle(cv, cx, cy, 2 + int(open_ * 2), C(18, 12, 8))


def draw_dial(cv, x, y, h, needle, jitter, hopped):
    cv.fill_rect(x, y, 12, h, C(40, 22, 8))
    cv.fill_rect(x + 1, y + 1, 10, h - 2, C(90, 48, 10))
    for i in range(9):
        ty = y + 3 + i * (h - 6) // 8
        cv.fill_rect(x + 2, ty, 5 if i % 2 == 0 else 3, 1, C(230, 170, 60))
    ny = y + 3 + int((1.0 - needle) * (h - 8))
    nx = x - 2 + int(jitter)
    if hopped:
        ny -= 6
        nx += 4
    cv.fill_rect(nx, ny, 16, 2, C(210, 30, 24))


def draw_wires(cv, t):
    wire = C(40, 40, 36)
    for i in range(5):
        x = 28 + i * 16
        sway = int(math.sin((t / 180.0) + i) * 3)
        line(cv, x, 8, x + sway, 0, wire)
        line(cv, x + sway, 0, x + sway + 3, 4, C(90, 30, 20))


def face_draw(cv, mood, audio_level, t_ms, battery=87):
    if audio_level < 0:
        audio_level = 0
    if audio_level > 1:
        audio_level = 1
    cv.clear(C(18, 12, 8))
    for y in range(112, 128):
        cv.fill_rect(0, y, 128, 1, C(42 + (y % 3) * 4, 28, 16))
    cv.fill_rect(6, 10, 116, 100, C(78, 84, 88))
    cv.fill_rect(8, 12, 112, 96, C(62, 68, 72))
    for i in range(10):
        cv.fill_rect(112 + (i % 3), 12 + i, 8, 1, C(18, 12, 8))

    tube = 0.45
    eye_open = 0.35
    eye_glow = 0.55
    needle = 0.45
    mouth = 0.08
    if mood == "warming":
        tube = 0.25 + 0.2 * (0.5 + 0.5 * math.sin(t_ms / 400.0))
        eye_glow = 0.25 + 0.2 * math.sin(t_ms / 300.0)
        eye_open = 0.15
        needle = 0.2
    elif mood == "idle":
        tube = 0.55
        eye_open = 0.4 + 0.05 * math.sin(t_ms / 700.0)
        needle = 0.4
    elif mood == "listening":
        tube = 0.7
        eye_open = 0.75
        eye_glow = 0.85
        needle = 0.7
    elif mood == "thinking":
        tube = 0.5
        eye_open = 0.3 + 0.2 * math.sin(t_ms / 180.0)
        needle = 0.55 + 0.1 * math.sin(t_ms / 220.0)
    elif mood == "talking":
        tube = 0.8
        eye_open = 0.55 + audio_level * 0.4
        eye_glow = 0.9
        needle = 0.5 + audio_level * 0.3
        mouth = 0.15 + audio_level * 0.85
    elif mood == "surprised":
        tube = 0.95
        eye_open = 1.0
        eye_glow = 1.0
        needle = 0.9
        mouth = 0.7
    elif mood == "annoyed":
        tube = 0.4
        eye_open = 0.2
        needle = 0.25
        mouth = 0.05
    elif mood == "fed_up":
        tube = 0.3
        eye_open = 0.1
        eye_glow = 0.35
        needle = 0.1
    elif mood == "happy":
        tube = 0.85
        eye_open = 0.8
        eye_glow = 0.95
        needle = 0.75
        mouth = 0.25 + audio_level * 0.4
    elif mood == "error":
        tube = 0.15
        eye_open = 0.05
        eye_glow = 0.15
        needle = 0.05

    if battery >= 0 and battery < 30:
        tube *= 0.28 + 0.72 * (battery / 30.0)
    draw_tube(cv, 16, 16, 30, tube, False, t_ms)
    draw_tube(cv, 78, 16, 30, tube, mood == "error", t_ms)
    draw_magic_eye(cv, 56, 32, 14, eye_open, eye_glow)

    jitter = 0.0
    hopped = False
    if mood == "surprised":
        phase = t_ms % 1400
        if phase < 700:
            jitter = math.sin(t_ms / 30.0) * 3.0
            hopped = phase > 250
    draw_dial(cv, 108, 40, 52, needle, jitter, hopped)
    if battery >= 0:
        station = str(min(100, battery))
        tw = cv.text_width(station, 1)
        ny = 40 + 3 + int((1.0 - needle) * (52 - 8))
        tx = max(86, 108 - tw - 2)
        ty = ny - 8
        if ty < 42:
            ty = 42
        if ty > 84:
            ty = 84
        cv.text(tx, ty, station, C(240, 180, 70), 1)
    draw_cone(cv, 56, 78, 22, mouth)
    wiggle = audio_level if mood == "talking" else 0.15 * math.sin(t_ms / 500.0)
    draw_moustache(cv, 56, 58, wiggle)

    spin = t_ms / 200.0
    drop_l = 0
    drop_r = 0
    if mood == "surprised" and (t_ms % 2000) > 900:
        drop_r = 10
        spin *= 2.0
    if mood == "fed_up":
        drop_l = 8
    draw_knob(cv, 18, 100, spin, drop_l)
    draw_knob(cv, 100, 100, -spin * 0.7, drop_r)
    if mood == "fed_up":
        draw_wires(cv, t_ms)
    cv.pixel(12, 16, C(180, 180, 170))
    cv.pixel(116, 104, C(180, 180, 170))


def band_color(name):
    n = name.lower()
    table = {
        "black": (20, 20, 20),
        "brown": (110, 60, 30),
        "red": (190, 30, 24),
        "orange": (220, 110, 20),
        "yellow": (220, 190, 30),
        "green": (30, 140, 50),
        "blue": (30, 70, 180),
        "violet": (120, 50, 160),
        "purple": (120, 50, 160),
        "grey": (140, 140, 140),
        "gray": (140, 140, 140),
        "white": (230, 230, 230),
        "gold": (200, 160, 50),
        "silver": (180, 180, 190),
    }
    r, g, b = table.get(n, (80, 80, 80))
    return C(r, g, b)


def draw_resistor(cv, highlight=-1):
    cv.clear(C(10, 8, 6))
    cv.fill_rect(4, 4, 120, 120, C(48, 32, 16))
    cv.fill_rect(7, 7, 114, 114, C(16, 12, 8))
    cv.text(12, 12, "RESISTOR", C(230, 180, 70), 1)
    cv.fill_rect(28, 36, 72, 22, C(196, 164, 110))
    cv.fill_rect(18, 44, 12, 6, C(170, 170, 170))
    cv.fill_rect(98, 44, 12, 6, C(170, 170, 170))
    bands = ["blue", "red", "yellow", "green"]
    for i, band in enumerate(bands):
        cv.fill_rect(34 + i * 10, 36, 5, 22, band_color(band))
        if i == highlight:
            # Preview-only marker so the GIF can step through the four bands.
            cv.fill_rect(34 + i * 10, 34, 5, 1, C(240, 240, 220))
    # Device font has no ohm or plus-minus glyphs.
    cv.text(16, 68, "620K", C(240, 200, 90), 2)
    cv.text(16, 92, "+/-0.5%", C(200, 180, 140), 1)


def draw_ticker(cv, t_ms, text):
    face_draw(cv, "talking", 0.45, t_ms)
    cv.fill_rect(0, 118, 128, 10, C(28, 16, 6))
    width = cv.text_width(text, 1)
    x = 2
    if width > 124:
        scroll = (t_ms // 40) % (width + 20)
        x = 128 - scroll
    cv.text(x, 119, text, C(240, 176, 64), 1)


MENU = [
    "CHARACTERS",
    "LEDGER",
    "TOOLS",
    "TIMERS",
    "SUBTITLES",
    "BENCH MODE",
    "VOLUME",
    "WIFI SETUP",
    "LINK DRIVE",
    "SYNC DRIVE",
    "UPDATE",
    "POCKET LOCK",
]


def draw_menu(cv, selected):
    cv.clear(C(8, 6, 4))
    cv.fill_rect(3, 3, 122, 122, C(56, 38, 18))
    cv.fill_rect(6, 6, 116, 116, C(12, 10, 8))
    cv.text(14, 10, "MENU", C(230, 180, 70), 1)
    first = 0 if selected < 7 else selected - 6
    for row in range(7):
        i = first + row
        if i >= len(MENU):
            break
        y = 24 + row * 13
        color = C(80, 220, 90) if i == selected else C(210, 180, 110)
        if i == selected:
            cv.text(10, y, ">", color, 1)
        cv.text(20, y, MENU[i], color, 1)


def draw_handoff(cv, t_ms):
    cv.clear(C(8, 8, 8))
    seed = (t_ms * 1103515245 + 12345) & 0xFFFFFFFF
    for _ in range(180):
        seed = (seed * 1664525 + 1013904223) & 0xFFFFFFFF
        x = seed % 128
        y = (seed >> 8) % 128
        v = 40 + ((seed >> 16) % 160)
        cv.pixel(x, y, C(v, v, v))
    cx, cy, r = 64, 64, 36
    ring(cv, cx, cy, r, C(220, 150, 40))
    ang = (t_ms % 1200) / 1200.0 * 3.1415926 - 3.1415926
    x = cx + int(math.cos(ang) * (r - 4))
    y = cy + int(math.sin(ang) * (r - 4))
    line(cv, cx, cy, x, y, C(230, 40, 30))
    cv.text(28, 108, "TUNING", C(240, 180, 70), 1)


PALETTE = {
    "amber": C(240, 180, 70),
    "brass": C(196, 150, 72),
    "green": C(70, 210, 90),
    "cream": C(236, 214, 160),
    "red": C(220, 48, 36),
    "dim": C(120, 96, 64),
    "ink": C(16, 12, 8),
}


def stamp(cv, x, y, w, color):
    r = w // 2
    for yy in range(y - r, y - r + w):
        for xx in range(x - r, x - r + w):
            cv.pixel(xx, yy, color)


def thick_line(cv, x0, y0, x1, y1, color, w):
    dx = abs(x1 - x0)
    sx = 1 if x0 < x1 else -1
    dy = -abs(y1 - y0)
    sy = 1 if y0 < y1 else -1
    err = dx + dy
    while True:
        stamp(cv, x0, y0, w, color)
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 >= dy:
            err += dy
            x0 += sx
        if e2 <= dx:
            err += dx
            y0 += sy


def sketch_circle(cv, cx, cy, r, color, w, fill):
    if r < 1:
        r = 1
    if fill:
        for y in range(-r, r + 1):
            span = int(math.sqrt(r * r - y * y))
            cv.fill_rect(cx - span, cy + y, span * 2 + 1, 1, color)
        return
    for a in range(0, 360, 3):
        rad = a * 3.1415926 / 180.0
        stamp(cv, cx + int(math.cos(rad) * r), cy - int(math.sin(rad) * r), w, color)


def sketch_arc(cv, cx, cy, r, a0, a1, color, w):
    if r < 1:
        r = 1
    a0 = ((a0 % 360) + 360) % 360
    a1 = ((a1 % 360) + 360) % 360
    a = a0
    for _ in range(130):
        rad = a * 3.1415926 / 180.0
        stamp(cv, cx + int(math.cos(rad) * r), cy - int(math.sin(rad) * r), w, color)
        if a == a1:
            break
        a = (a + 3) % 360


def sketch_arrow(cv, x0, y0, x1, y1, color, w):
    thick_line(cv, x0, y0, x1, y1, color, w)
    ang = math.atan2(float(y1 - y0), float(x1 - x0))
    thick_line(
        cv, x1, y1, x1 - int(math.cos(ang - 0.5) * 7), y1 - int(math.sin(ang - 0.5) * 7), color, w
    )
    thick_line(
        cv, x1, y1, x1 - int(math.cos(ang + 0.5) * 7), y1 - int(math.sin(ang + 0.5) * 7), color, w
    )


def sketch_resistor(cv, x, y, length, horiz, color, w):
    if length < 16:
        length = 16
    half = length // 2
    if horiz:
        thick_line(cv, x - half, y, x - half + 4, y, color, w)
        x0 = x - half + 4
        step = max(3, (length - 8) // 6)
        px, py = x0, y
        for i in range(6):
            nx = x0 + (i + 1) * step
            ny = y + (-4 if i % 2 == 0 else 4)
            thick_line(cv, px, py, nx, ny, color, w)
            px, py = nx, ny
        thick_line(cv, px, py, x + half, y, color, w)
    else:
        thick_line(cv, x, y - half, x, y - half + 4, color, w)
        y0 = y - half + 4
        step = max(3, (length - 8) // 6)
        px, py = x, y0
        for i in range(6):
            ny = y0 + (i + 1) * step
            nx = x + (-4 if i % 2 == 0 else 4)
            thick_line(cv, px, py, nx, ny, color, w)
            px, py = nx, ny
        thick_line(cv, px, py, x, y + half, color, w)


def sketch_cap(cv, x, y, horiz, color, w):
    if horiz:
        thick_line(cv, x - 12, y, x - 3, y, color, w)
        thick_line(cv, x + 3, y, x + 12, y, color, w)
        thick_line(cv, x - 3, y - 7, x - 3, y + 7, color, w)
        thick_line(cv, x + 3, y - 7, x + 3, y + 7, color, w)
    else:
        thick_line(cv, x, y - 12, x, y - 3, color, w)
        thick_line(cv, x, y + 3, x, y + 12, color, w)
        thick_line(cv, x - 7, y - 3, x + 7, y - 3, color, w)
        thick_line(cv, x - 7, y + 3, x + 7, y + 3, color, w)


def sketch_gnd(cv, x, y, color, w):
    thick_line(cv, x, y, x, y + 6, color, w)
    thick_line(cv, x - 8, y + 6, x + 8, y + 6, color, w)
    thick_line(cv, x - 5, y + 9, x + 5, y + 9, color, w)
    thick_line(cv, x - 2, y + 12, x + 2, y + 12, color, w)


def sketch_diode(cv, x, y, horiz, led, color, w):
    if horiz:
        thick_line(cv, x - 12, y, x - 6, y, color, w)
        thick_line(cv, x + 6, y, x + 12, y, color, w)
        thick_line(cv, x - 6, y - 6, x - 6, y + 6, color, w)
        thick_line(cv, x - 6, y - 6, x + 5, y, color, w)
        thick_line(cv, x - 6, y + 6, x + 5, y, color, w)
        thick_line(cv, x + 6, y - 6, x + 6, y + 6, color, w)
        if led:
            thick_line(cv, x + 2, y - 8, x + 7, y - 13, color, 1)
            thick_line(cv, x + 6, y - 7, x + 11, y - 12, color, 1)
    else:
        thick_line(cv, x, y - 12, x, y - 6, color, w)
        thick_line(cv, x, y + 6, x, y + 12, color, w)
        thick_line(cv, x - 6, y - 6, x + 6, y - 6, color, w)
        thick_line(cv, x - 6, y - 6, x, y + 5, color, w)
        thick_line(cv, x + 6, y - 6, x, y + 5, color, w)
        thick_line(cv, x - 6, y + 6, x + 6, y + 6, color, w)
        if led:
            thick_line(cv, x + 8, y - 2, x + 13, y - 7, color, 1)
            thick_line(cv, x + 7, y + 2, x + 12, y - 3, color, 1)


def sketch_battery(cv, x, y, horiz, color, w):
    if horiz:
        thick_line(cv, x - 12, y, x - 4, y, color, w)
        thick_line(cv, x + 4, y, x + 12, y, color, w)
        thick_line(cv, x - 4, y - 8, x - 4, y + 8, color, w)
        thick_line(cv, x + 3, y - 4, x + 3, y + 4, color, w)
    else:
        thick_line(cv, x, y - 12, x, y - 4, color, w)
        thick_line(cv, x, y + 4, x, y + 12, color, w)
        thick_line(cv, x - 8, y - 4, x + 8, y - 4, color, w)
        thick_line(cv, x - 4, y + 3, x + 4, y + 3, color, w)


def sketch_switch(cv, x, y, horiz, closed, color, w):
    if horiz:
        thick_line(cv, x - 14, y, x - 8, y, color, w)
        thick_line(cv, x + 8, y, x + 14, y, color, w)
        sketch_circle(cv, x - 8, y, 2, color, 1, True)
        sketch_circle(cv, x + 8, y, 2, color, 1, True)
        thick_line(cv, x - 8, y, x + 8 if closed else x + 6, y if closed else y - 8, color, w)
    else:
        thick_line(cv, x, y - 14, x, y - 8, color, w)
        thick_line(cv, x, y + 8, x, y + 14, color, w)
        sketch_circle(cv, x, y - 8, 2, color, 1, True)
        sketch_circle(cv, x, y + 8, 2, color, 1, True)
        thick_line(cv, x, y - 8, x if closed else x + 8, y + 8 if closed else y + 6, color, w)


def draw_sketch(cv, sketch, reveal=None):
    bg = sketch.get("bg", "ink")
    cv.clear(C(42, 28, 16) if bg == "dim" else C(16, 12, 8))
    frame = C(196, 150, 72)
    cv.fill_rect(0, 0, 128, 1, frame)
    cv.fill_rect(0, 127, 128, 1, frame)
    cv.fill_rect(0, 0, 1, 128, frame)
    cv.fill_rect(127, 0, 1, 128, frame)
    draw = sketch.get("draw", [])
    if reveal is None:
        reveal = len(draw)
    for el in draw[:reveal]:
        op = el.get("op", "")
        color = PALETTE.get(el.get("c", "amber"), PALETTE["amber"])
        w = el.get("w", 2)
        if op == "line":
            thick_line(cv, el["x1"], el["y1"], el["x2"], el["y2"], color, w)
        elif op == "arrow":
            sketch_arrow(cv, el["x1"], el["y1"], el["x2"], el["y2"], color, w)
        elif op in ("poly", "polyline"):
            pts = el.get("pts", [])
            for i in range(0, len(pts) - 3, 2):
                thick_line(cv, pts[i], pts[i + 1], pts[i + 2], pts[i + 3], color, w)
        elif op == "rect":
            x, y, rw, rh = el["x"], el["y"], el["w"], el["h"]
            if el.get("fill"):
                cv.fill_rect(x, y, rw, rh, color)
            else:
                sw = el.get("sw", 2)
                thick_line(cv, x, y, x + rw - 1, y, color, sw)
                thick_line(cv, x, y + rh - 1, x + rw - 1, y + rh - 1, color, sw)
                thick_line(cv, x, y, x, y + rh - 1, color, sw)
                thick_line(cv, x + rw - 1, y, x + rw - 1, y + rh - 1, color, sw)
        elif op == "circle":
            sketch_circle(cv, el["x"], el["y"], el["r"], color, w, el.get("fill", False))
        elif op == "arc":
            sketch_arc(cv, el["x"], el["y"], el["r"], el.get("a0", 0), el.get("a1", 180), color, w)
        elif op == "text":
            shown = el.get("s", "")
            large = el.get("size") == "large"
            shown = shown[: 10 if large else 16]
            cv.text(el["x"], el["y"], shown, color, 2 if large else 1)
        elif op == "resistor":
            sketch_resistor(cv, el["x"], el["y"], el.get("len", 28), el.get("dir", "h") != "v", color, w)
        elif op == "cap":
            sketch_cap(cv, el["x"], el["y"], el.get("dir", "h") != "v", color, w)
        elif op == "gnd":
            sketch_gnd(cv, el["x"], el["y"], color, w)
        elif op == "diode":
            sketch_diode(cv, el["x"], el["y"], el.get("dir", "h") != "v", el.get("led", False), color, w)
        elif op == "battery":
            sketch_battery(cv, el["x"], el["y"], el.get("dir", "h") != "v", color, w)
        elif op == "switch":
            sketch_switch(
                cv, el["x"], el["y"], el.get("dir", "h") != "v", el.get("closed", False), color, w
            )
    title = sketch.get("title", "")
    if title:
        cv.fill_rect(2, 2, 124, 9, C(42, 28, 16) if bg == "dim" else C(16, 12, 8))
        cv.text(3, 3, title, C(240, 180, 70), 1)


def sine_pts():
    pts = []
    for i in range(16):
        x = 14 + i * 100 // 15
        y = 72 - int(26 * math.sin(2 * math.pi * i / 15.0))
        pts.extend([x, y])
    return pts


SKETCH_DIVIDER = {
    "title": "DIVIDER",
    "bg": "ink",
    "draw": [
        {"op": "battery", "x": 24, "y": 68, "dir": "v", "c": "brass", "w": 2},
        {"op": "line", "x1": 24, "y1": 56, "x2": 24, "y2": 28, "c": "cream", "w": 2},
        {"op": "line", "x1": 24, "y1": 28, "x2": 68, "y2": 28, "c": "cream", "w": 2},
        {"op": "resistor", "x": 68, "y": 46, "dir": "v", "len": 28, "c": "amber", "w": 2},
        {"op": "line", "x1": 68, "y1": 60, "x2": 68, "y2": 74, "c": "cream", "w": 2},
        {"op": "resistor", "x": 68, "y": 88, "dir": "v", "len": 28, "c": "amber", "w": 2},
        {"op": "line", "x1": 68, "y1": 102, "x2": 68, "y2": 108, "c": "cream", "w": 2},
        {"op": "gnd", "x": 68, "y": 108, "c": "green", "w": 2},
        {"op": "line", "x1": 24, "y1": 80, "x2": 24, "y2": 108, "c": "cream", "w": 2},
        {"op": "line", "x1": 24, "y1": 108, "x2": 68, "y2": 108, "c": "cream", "w": 2},
        {"op": "line", "x1": 68, "y1": 67, "x2": 92, "y2": 67, "c": "green", "w": 2},
        {"op": "arrow", "x1": 92, "y1": 67, "x2": 108, "y2": 67, "c": "green", "w": 2},
        {"op": "text", "x": 8, "y": 16, "s": "VIN", "size": "tiny", "c": "cream"},
        {"op": "text", "x": 82, "y": 40, "s": "R1", "size": "large", "c": "amber"},
        {"op": "text", "x": 82, "y": 82, "s": "R2", "size": "large", "c": "amber"},
        {"op": "text", "x": 86, "y": 52, "s": "VOUT", "size": "tiny", "c": "green"},
    ],
}

SKETCH_HEADER = {
    "title": "HEADER",
    "bg": "ink",
    "draw": [
        {"op": "rect", "x": 18, "y": 36, "w": 92, "h": 40, "c": "brass", "sw": 2},
        {"op": "circle", "x": 34, "y": 56, "r": 5, "fill": True, "c": "amber", "w": 2},
        {"op": "circle", "x": 54, "y": 56, "r": 5, "fill": True, "c": "green", "w": 2},
        {"op": "circle", "x": 74, "y": 56, "r": 5, "fill": True, "c": "cream", "w": 2},
        {"op": "circle", "x": 94, "y": 56, "r": 5, "fill": True, "c": "cream", "w": 2},
        {"op": "arrow", "x1": 34, "y1": 22, "x2": 34, "y2": 46, "c": "red", "w": 2},
        {"op": "text", "x": 42, "y": 18, "s": "PIN1", "size": "tiny", "c": "red"},
        {"op": "text", "x": 30, "y": 82, "s": "1", "size": "large", "c": "amber"},
        {"op": "text", "x": 50, "y": 82, "s": "2", "size": "large", "c": "green"},
        {"op": "text", "x": 70, "y": 82, "s": "3", "size": "large", "c": "cream"},
        {"op": "text", "x": 90, "y": 82, "s": "4", "size": "large", "c": "cream"},
        {"op": "text", "x": 22, "y": 104, "s": "GND", "size": "tiny", "c": "amber"},
        {"op": "text", "x": 48, "y": 104, "s": "5V", "size": "tiny", "c": "green"},
        {"op": "text", "x": 68, "y": 104, "s": "TX", "size": "tiny", "c": "cream"},
        {"op": "text", "x": 88, "y": 104, "s": "RX", "size": "tiny", "c": "cream"},
    ],
}

SKETCH_WAVE = {
    "title": "SINE",
    "bg": "ink",
    "draw": [
        {"op": "line", "x1": 12, "y1": 72, "x2": 118, "y2": 72, "c": "dim", "w": 1},
        {"op": "line", "x1": 16, "y1": 28, "x2": 16, "y2": 112, "c": "dim", "w": 1},
        {"op": "polyline", "pts": sine_pts(), "c": "amber", "w": 2},
        {"op": "text", "x": 20, "y": 30, "s": "+", "size": "large", "c": "green"},
        {"op": "text", "x": 20, "y": 96, "s": "-", "size": "large", "c": "red"},
        {"op": "text", "x": 88, "y": 100, "s": "TIME", "size": "tiny", "c": "brass"},
        {"op": "arrow", "x1": 86, "y1": 112, "x2": 116, "y2": 112, "c": "brass", "w": 2},
    ],
}


def sketch_frames(sketch, hold=6):
    frames = []
    n = len(sketch["draw"])
    for reveal in range(1, n + 1):
        cv = Canvas()
        draw_sketch(cv, sketch, reveal)
        frames.append(cv.image())
    cv = Canvas()
    draw_sketch(cv, sketch)
    for _ in range(hold):
        frames.append(cv.image())
    return frames


def save_gif(path, frames, duration_ms):
    frames[0].save(
        path,
        save_all=True,
        append_images=frames[1:],
        duration=duration_ms,
        loop=0,
        disposal=2,
        optimize=False,
    )


def mood_frames(mood, count, step_ms, level_fn):
    frames = []
    for i in range(count):
        cv = Canvas()
        t = i * step_ms
        face_draw(cv, mood, level_fn(t), t)
        frames.append(cv.image())
    return frames


def host_frames(binary, mode, count):
    frames = []
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.check_call([binary, mode, tmp, str(count)])
        for i in range(count):
            image = Image.open(os.path.join(tmp, f"frame_{i:03d}.ppm")).convert("RGB")
            frames.append(image.resize((W * SCALE, H * SCALE), Image.NEAREST))
    return frames


def build_host_face(root):
    gen = os.path.join(root, "preview", ".face_gen")
    os.makedirs(gen, exist_ok=True)
    subprocess.check_call(
        [
            "/usr/bin/python3",
            os.path.join(root, "tools", "png_to_rgb565.py"),
            os.path.join(root, "art"),
            gen,
        ]
    )
    binary = os.path.join(gen, "host_face")
    subprocess.check_call(
        [
            "g++",
            "-std=c++17",
            "-O2",
            "-I",
            os.path.join(root, "main"),
            "-I",
            gen,
            os.path.join(root, "preview", "host_face.cc"),
            os.path.join(root, "preview", "host_display.cc"),
            os.path.join(root, "main", "face.cc"),
            os.path.join(gen, "face_art.cc"),
            "-o",
            binary,
        ]
    )
    return binary


def main():
    out = os.path.dirname(os.path.abspath(__file__))
    root = os.path.dirname(out)
    binary = build_host_face(root)
    moods = [
        "warming",
        "idle",
        "listening",
        "thinking",
        "talking",
        "surprised",
        "annoyed",
        "fed_up",
        "happy",
        "error",
    ]
    for mood in moods:
        save_gif(os.path.join(out, f"mood_{mood}.gif"), host_frames(binary, mood, 24), 80)
    save_gif(os.path.join(out, "knob_gag.gif"), host_frames(binary, "knob", 48), 80)
    save_gif(os.path.join(out, "tube_pop.gif"), host_frames(binary, "tube_pop", 24), 80)

    frames = []
    for i in range(8):
        cv = Canvas()
        draw_resistor(cv, i % 4)
        frames.append(cv.image())
    save_gif(os.path.join(out, "card_resistor.gif"), frames, 200)

    ticker = "SIX HUNDRED TWENTY KILOHMS PLUS OR MINUS HALF A PERCENT"
    frames = []
    for i in range(36):
        cv = Canvas()
        draw_ticker(cv, i * 80, ticker)
        frames.append(cv.image())
    save_gif(os.path.join(out, "ticker.gif"), frames, 80)

    frames = []
    for i in range(28):
        cv = Canvas()
        draw_menu(cv, (i // 4) % len(MENU))
        frames.append(cv.image())
    save_gif(os.path.join(out, "menu.gif"), frames, 120)

    save_gif(os.path.join(out, "handoff.gif"), host_frames(binary, "handoff", 24), 80)

    save_gif(os.path.join(out, "sketch_divider.gif"), sketch_frames(SKETCH_DIVIDER), 140)
    save_gif(os.path.join(out, "sketch_header.gif"), sketch_frames(SKETCH_HEADER), 140)
    save_gif(os.path.join(out, "sketch_wave.gif"), sketch_frames(SKETCH_WAVE), 140)
    print("wrote preview GIFs in", out)


if __name__ == "__main__":
    main()
