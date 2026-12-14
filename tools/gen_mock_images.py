#!/usr/bin/env python3
"""Render 240x135 screen mock images (4x) matching src/main.cpp layout."""
import math
from PIL import Image, ImageDraw, ImageFont

W, H, S = 240, 135, 4
BG, RAIL, CARD, SEL, LINE = "#101418", "#0a0e12", "#182028", "#22303c", "#2c3a46"
TEXT, DIM, ACCENT, TEAL = "#fff3e0", "#93a1ad", "#ffb340", "#2ec4b6"
FONT = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"
f = ImageFont.truetype(FONT, 13 * S // 1, index=0)  # scaled below via canvas
# draw at native res with 13px font, then upscale NEAREST for crisp pixels
font = ImageFont.truetype(FONT, 13)
font_s = ImageFont.truetype(FONT, 11)
CX, CW = 28, W - 28 - 4


def base(page, title):
    img = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(img)
    d.rectangle([0, 0, 21, H], fill=RAIL)
    d.text((4, 2), "QZ", font=font, fill=ACCENT)
    d.text((4, 16), "L1S", font=font, fill=DIM)
    for i in range(5):
        cy = 46 + i * 18
        if i == page:
            d.rectangle([6, cy - 5, 15, cy + 4], fill=ACCENT)
            d.text((8, cy - 7), str(i + 1), font=font_s, fill=RAIL)
        else:
            d.ellipse([7, cy - 4, 15, cy + 4], outline=DIM)
    d.text((CX, 1), title, font=font, fill=TEXT)
    d.rectangle([CX, 19, CX + 25, 20], fill=ACCENT)
    for i in range(4):
        d.rectangle([168 + i * 7, 12 - i * 2, 171 + i * 7, 14], fill=TEAL if i < 3 else LINE)
    d.text((196, 1), "14:32", font=font, fill=DIM)
    return img, d


def footer(d, s):
    d.text((CX, H - 16), s, font=font_s, fill=DIM)


def card(d, y, h, stripe, sel=False):
    d.rectangle([CX, y, CX + CW - 1, y + h - 1], fill=SEL if sel else CARD)
    d.rectangle([CX, y, CX + 3, y + h - 1], fill=stripe)
    if sel:
        d.rectangle([CX, y, CX + CW - 1, y + h - 1], outline=ACCENT)


def save(img, name):
    img.resize((W * S, H * S), Image.NEAREST).save(f"images/{name}")
    print(name)


# list
img, d = base(0, "災危通報")
rows = [("海上", "#35c4dc", "12/14 09:00", "海上風警報 釧路沖 ほか7件", True, True),
        ("気象", "#35c4dc", "12/14 08:40", "大雪警報 青森県 ほか3件", False, False),
        ("地震", "#e85d5d", "12/13 22:15", "震度5弱 岩手県沖", False, False)]
for r, (cat, col, date, body, new, sel) in enumerate(rows):
    y = 25 + r * 32
    card(d, y, 29, col, sel)
    d.text((CX + 9, y), cat, font=font, fill=col)
    if new:
        d.rectangle([150, y + 5, 154, y + 9], fill=ACCENT)
        d.text((158, y), "NEW", font=font_s, fill=ACCENT)
    d.text((196, y), date[6:], font=font, fill=DIM)
    d.text((CX + 9, y + 14), body, font=font, fill=TEXT)
footer(d, "Enter 詳細 / Tab 画面 / H 説明")
save(img, "screen-l1s-list-v5.png")

# detail
img, d = base(0, "通報の詳細")
card(d, 25, 90, "#35c4dc")
lines = ["海上風警報", "発表 12/14 09:00 JST", "釧路沖", "日高沖", "十勝沖 ほか7件"]
for i, t in enumerate(lines):
    d.text((CX + 9, 29 + i * 16), t, font=font, fill=TEXT)
d.rectangle([W - 7, 28, W - 5, 70], fill=ACCENT)
footer(d, "上下 スクロール / Esc 戻る")
save(img, "screen-l1s-detail-v5.png")

# sky
img, d = base(1, "スカイプロット")
cx, cy, r = 84, 72, 44
for rr, col in [(r, DIM), (r * 2 // 3, LINE), (r // 3, LINE)]:
    d.ellipse([cx - rr, cy - rr, cx + rr, cy + rr], outline=col)
d.line([cx - r, cy, cx + r, cy], fill=LINE)
d.line([cx, cy - r, cx, cy + r], fill=LINE)
d.text((cx - 4, cy - r - 16), "N", font=font, fill=ACCENT)
sats = [(12, 65, 40, "#35c4dc"), (25, 40, 120, "#35c4dc"), (5, 55, 210, "#35c4dc"),
        (56, 48, 175, "#ffb340"), (61, 30, 160, "#ffb340"), (3, 35, 300, "#7ee08a"),
        (19, 25, 80, "#e85d9e"), (31, 70, 260, "#35c4dc")]
for prn, elev, azim, col in sats:
    rr = r * (90 - elev) / 90
    a = math.radians(azim)
    x, y = cx + rr * math.sin(a), cy - rr * math.cos(a)
    d.rectangle([x - 4, y - 4, x + 4, y + 4], fill=col)
    d.text((x - 4, y - 7), str(prn), font=font_s, fill="#000000")
x, y = 140, 24
for t, col in [("測位 OK", TEAL), ("18機 HDOP 0.8", TEXT)]:
    d.text((x, y), t, font=font, fill=col); y += 14
y += 3
for name, n, best, col in [("GPS", 9, 44, "#35c4dc"), ("GLO", 4, 38, "#e85d9e"),
                           ("GAL", 5, 41, "#ffe14d"), ("BDS", 6, 39, "#7ee08a"),
                           ("QZSS", 2, 43, "#ffb340")]:
    d.rectangle([x, y + 3, x + 7, y + 10], fill=col)
    d.text((x + 12, y), f"{name} {n}機 {best}dB", font=font_s, fill=TEXT); y += 12
footer(d, "左右・Tab 画面 / G GPS / H 説明")
save(img, "screen-skyplot-v5.png")

# bars
img, d = base(2, "信号強度")
y = 26
for name, vals, col in [("GPS 9", [44, 42, 40, 38, 36, 33, 30, 28, 24], "#35c4dc"),
                        ("GLO 4", [38, 35, 31, 27], "#e85d9e"),
                        ("GAL 5", [41, 39, 36, 32, 29], "#ffe14d"),
                        ("BDS 6", [39, 37, 34, 32, 28, 25], "#7ee08a"),
                        ("QZSS 2", [43, 40], "#ffb340")]:
    d.text((CX, y), name, font=font, fill=col)
    x = CX + 48
    for v in vals:
        hgt = max(1, v * 14 // 50)
        d.rectangle([x, y + 14 - hgt, x + 8, y + 13], fill=col if v >= 35 else DIM)
        x += 15
    y += 19
footer(d, "左右・Tab 画面 / G GPS / H 説明")
save(img, "screen-signal-v5.png")

# settings
img, d = base(4, "設定")
card(d, 25, 74, TEAL)
for i, (label, val) in enumerate([("GPS画面の更新間隔", "< 1秒 >"),
                                  ("災危通報の更新間隔", "< 5秒 >")]):
    y = 32 + i * 32
    if i == 0:
        d.rectangle([CX + 6, y - 3, CX + CW - 7, y + 20], fill=SEL)
    d.text((CX + 12, y), label, font=font, fill=TEXT if i == 0 else DIM)
    tw = d.textlength(val, font=font)
    d.text((W - tw - 12, y), val, font=font, fill=ACCENT)
d.text((CX, 102), "設定は保存され、次回起動時も有効です", font=font_s, fill=DIM)
footer(d, "上下 項目 / 左右 変更 / Tab 画面")
save(img, "screen-settings-v5.png")
