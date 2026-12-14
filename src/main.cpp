// Cardputer Adv GPS / QZSS L1S viewer for M5Launcher.
// - Dual AT6668 sources: Cap LoRa-1262 (RX G15/TX G13) and
//   Unit GPS U190 on Grove (RX G1/TX G2). Both UARTs are listened to;
//   the first source that produces valid NMEA becomes active.
//   G key cycles AUTO -> CAP -> UNIT.
// - Disaster report (MT43) card list with a left navigation rail,
//   Enter opens the full decoded text (all categories, region names
//   included; tables generated from azarashi, MIT License).
// - Sky plot, per-constellation C/N0 bars, status page.
// - No Wi-Fi/BLE, no data partition: fits beside Meshtastic in
//   M5Launcher (see README for the measured size).
//
// Keyboard: TCA8418 event byte, bit7 = press. Raw key number K
// (1-based) -> wiring row/col -> physical 4x14 grid, following the
// M5Cardputer library remap:
//   k = K-1; tr = k/10; tc = k%10;
//   row = tc % 4; col = tr*2 + (tc > 3)
// Physical grid (row, col):
//   row0: ` 1 2 3 4 5 6 7 8 9 0 - = Bksp
//   row1: Tab q w e r t y u i o p [ ] backslash
//   row2: Fn Shift a s d f g h j k l ; ' Enter
//   row3: Ctrl Opt Alt z x c v b n m , . / Space
// Arrow diamond is Fn+; (up) Fn+, (left) Fn+. (down) Fn+/ (right);
// the plain ; , . / keys are accepted as arrows too.

#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <math.h>
#include <stdarg.h>
#include <Preferences.h>
#include "font_subset.h"
#include "dcr_tables.h"

// ---------------- display (ST7789V2 240x135) ----------------
static const int PIN_BL = 38, PIN_RST = 33, PIN_DC = 34;
static const int PIN_MOSI = 35, PIN_SCK = 36, PIN_CS = 37;
static const int W = 240, H = 135;
static SPIClass spi(HSPI);
static bool flipped = false;

static void lcdCmd(uint8_t c) {
  digitalWrite(PIN_DC, LOW); digitalWrite(PIN_CS, LOW);
  spi.transfer(c); digitalWrite(PIN_CS, HIGH);
}
static void lcdData(const uint8_t *d, size_t n) {
  digitalWrite(PIN_DC, HIGH); digitalWrite(PIN_CS, LOW);
  spi.writeBytes(d, n); digitalWrite(PIN_CS, HIGH);
}
static void lcdData1(uint8_t d) { lcdData(&d, 1); }

static void lcdInit() {
  pinMode(PIN_BL, OUTPUT); digitalWrite(PIN_BL, LOW);
  pinMode(PIN_RST, OUTPUT); pinMode(PIN_DC, OUTPUT); pinMode(PIN_CS, OUTPUT);
  digitalWrite(PIN_CS, HIGH);
  spi.begin(PIN_SCK, -1, PIN_MOSI, PIN_CS);
  spi.setFrequency(40000000);
  digitalWrite(PIN_RST, HIGH); delay(10);
  digitalWrite(PIN_RST, LOW); delay(10);
  digitalWrite(PIN_RST, HIGH); delay(120);
  lcdCmd(0x01); delay(120);                 // SWRESET
  lcdCmd(0x11); delay(120);                 // SLPOUT
  lcdCmd(0x3A); lcdData1(0x55);             // COLMOD 16bpp
  lcdCmd(0x36); lcdData1(0x60);             // MADCTL MV|MX (landscape)
  lcdCmd(0x21);                             // INVON (IPS panel)
  lcdCmd(0x13);                             // NORON
  lcdCmd(0x29); delay(20);                  // DISPON
  digitalWrite(PIN_BL, HIGH);
}
static void lcdFlip() {
  flipped = !flipped;
  lcdCmd(0x36); lcdData1(flipped ? 0xA0 : 0x60);  // MV|MY vs MV|MX
}
static void setWindow(int x, int y, int w, int h) {
  int xo = 40, yo = flipped ? 52 : 53;
  uint8_t c[4] = {(uint8_t)((x + xo) >> 8), (uint8_t)(x + xo),
                  (uint8_t)((x + xo + w - 1) >> 8), (uint8_t)(x + xo + w - 1)};
  uint8_t r[4] = {(uint8_t)((y + yo) >> 8), (uint8_t)(y + yo),
                  (uint8_t)((y + yo + h - 1) >> 8), (uint8_t)(y + yo + h - 1)};
  lcdCmd(0x2A); lcdData(c, 4);
  lcdCmd(0x2B); lcdData(r, 4);
  lcdCmd(0x2C);
}
static uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
// Original palette: warm charcoal background, amber accent, teal
// secondary. Category colours live on the card edge stripe instead
// of filled badges.
static const uint16_t C_BG = 0x1082;      // charcoal #101418 approx
static const uint16_t C_RAIL = 0x0861;    // darker rail
static const uint16_t C_CARD = 0x18A5;    // card surface
static const uint16_t C_SEL = 0x21E7;     // selected card
static const uint16_t C_LINE = 0x3186;    // hairlines
static const uint16_t C_TEXT = 0xFF7D;    // warm white
static const uint16_t C_DIM = 0x9D34;     // muted grey
static const uint16_t C_ACCENT = 0xFDA8;  // amber
static const uint16_t C_TEAL = 0x2E36;    // teal
static const uint16_t C_WARN = 0xFDA8;
static const uint16_t C_BAD = 0xE8A4;
static const uint16_t C_GOOD = 0x2E36;
// Per-category stripe colours (index = disaster category code).
static const uint16_t CAT_COL[16] = {
  0x9D34, 0xE8A4, 0xFDA8, 0xFD20, 0xF81F, 0x2DDF, 0x2DDF, 0x9D34,
  0xFD20, 0xBDF7, 0x2E36, 0x2DDF, 0x07FF, 0x9D34, 0x2E36, 0x9D34};

// Off-screen framebuffer (240x135x2 = 64.8KB). All drawing goes
// here first; flushDisplay() then sends only the rows that changed
// since the previous frame, in one pass. The panel never shows the
// intermediate clear/redraw steps, so the periodic refresh no
// longer flickers, and unchanged frames are not sent at all.
static uint16_t fb[W * H];
static int rowDirtyMin[H], rowDirtyMax[H];
static bool fbReady = false;
static void markDirty(int x, int y, int w, int h) {
  for (int r = y; r < y + h; r++) {
    if (x < rowDirtyMin[r]) rowDirtyMin[r] = x;
    if (x + w - 1 > rowDirtyMax[r]) rowDirtyMax[r] = x + w - 1;
  }
}
static void fillRect(int x, int y, int w, int h, uint16_t col) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x;
  if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0) return;
  for (int r = y; r < y + h; r++)
    for (int c = x; c < x + w; c++) fb[r * W + c] = col;
  markDirty(x, y, w, h);
}
static void flushDisplay() {
  static uint32_t lastHash = 0;
  uint32_t hash = 2166136261u;
  for (int i = 0; i < W * H; i++) { hash ^= fb[i]; hash *= 16777619u; }
  if (fbReady && hash == lastHash) {  // nothing changed: send nothing
    for (int r = 0; r < H; r++) { rowDirtyMin[r] = W; rowDirtyMax[r] = -1; }
    return;
  }
  lastHash = hash;
  int y = 0;
  static uint8_t buf[W * 2];
  while (y < H) {
    if (rowDirtyMax[y] < 0) { y++; continue; }
    int x0 = rowDirtyMin[y], x1 = rowDirtyMax[y], y1 = y;
    // merge following rows whose dirty span matches into one window
    while (y1 + 1 < H && rowDirtyMin[y1 + 1] == x0 &&
           rowDirtyMax[y1 + 1] == x1) y1++;
    setWindow(x0, y, x1 - x0 + 1, y1 - y + 1);
    digitalWrite(PIN_DC, HIGH); digitalWrite(PIN_CS, LOW);
    for (int r = y; r <= y1; r++) {
      int o = 0;
      for (int c = x0; c <= x1; c++) {
        uint16_t v = fb[r * W + c];
        buf[o++] = v >> 8; buf[o++] = v & 0xFF;
      }
      spi.writeBytes(buf, o);
    }
    digitalWrite(PIN_CS, HIGH);
    y = y1 + 1;
  }
  for (int r = 0; r < H; r++) { rowDirtyMin[r] = W; rowDirtyMax[r] = -1; }
  fbReady = true;
}
static void drawPixel(int x, int y, uint16_t col) { fillRect(x, y, 1, 1, col); }
static void drawLine(int x0, int y0, int x1, int y1, uint16_t col) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, err = dx + dy;
  for (;;) {
    drawPixel(x0, y0, col);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}
static void drawCircle(int cx, int cy, int r, uint16_t col) {
  int x = r, y = 0, err = 1 - r;
  while (x >= y) {
    drawPixel(cx + x, cy + y, col); drawPixel(cx - x, cy + y, col);
    drawPixel(cx + x, cy - y, col); drawPixel(cx - x, cy - y, col);
    drawPixel(cx + y, cy + x, col); drawPixel(cx - y, cy + x, col);
    drawPixel(cx + y, cy - x, col); drawPixel(cx - y, cy - x, col);
    y++;
    if (err < 0) err += 2 * y + 1;
    else { x--; err += 2 * (y - x) + 1; }
  }
}

// UTF-8 text with the generated subset font (14px cells, ASCII 8px).
static uint32_t nextUtf8(const char *&p) {
  uint8_t c = (uint8_t)*p++;
  if (c < 0x80) return c;
  if ((c & 0xE0) == 0xC0) { uint32_t v = c & 0x1F; v = (v << 6) | (*p++ & 0x3F); return v; }
  if ((c & 0xF0) == 0xE0) {
    uint32_t v = c & 0x0F;
    v = (v << 6) | (*p++ & 0x3F); v = (v << 6) | (*p++ & 0x3F); return v;
  }
  return '?';
}
static const FontGlyph *findGlyph(uint32_t cp) {
  int lo = 0, hi = FONT_GLYPH_COUNT - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (FONT_GLYPHS[mid].cp == cp) return &FONT_GLYPHS[mid];
    if (FONT_GLYPHS[mid].cp < cp) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
static int textWidth(const char *s) {
  int w = 0;
  while (*s) { uint32_t cp = nextUtf8(s); w += cp < 0x80 ? 8 : 15; }
  return w;
}
static void drawText(int x, int y, const char *s, uint16_t col, uint16_t bg = C_BG) {
  while (*s) {
    uint32_t cp = nextUtf8(s);
    int cw = cp < 0x80 ? 8 : 15;
    const FontGlyph *g = findGlyph(cp);
    if (g && x >= 0 && y >= 0 && y + 14 <= H) {
      int gw = cp < 0x80 ? 8 : 14;
      if (x + gw > W) gw = W - x;
      for (int row = 0; row < 14; row++) {
        uint16_t bits = pgm_read_word(&g->rows[row]);
        for (int px = 0; px < gw; px++)
          fb[(y + row) * W + x + px] = (bits & (0x8000 >> px)) ? col : bg;
      }
      markDirty(x, y, gw, 14);
    }
    x += cw;
    if (x > W) break;
  }
}
// Draw text clipped to maxW pixels; appends an ellipsis when cut.
static void drawTextClip(int x, int y, const char *s, int maxW,
                         uint16_t col, uint16_t bg = C_BG) {
  char buf[160];
  int o = 0, w = 0;
  const char *p = s;
  bool cut = false;
  while (*p) {
    const char *start = p;
    uint32_t cp = nextUtf8(p);
    int cw = cp < 0x80 ? 8 : 15;
    if (w + cw > maxW - 8) { cut = true; break; }
    while (start < p && o < (int)sizeof(buf) - 8) buf[o++] = *start++;
    w += cw;
  }
  if (cut) { memcpy(buf + o, "…", 3); o += 3; }
  buf[o] = 0;
  drawText(x, y, buf, col, bg);
}

// ---------------- GPS state ----------------
enum Sys { SYS_GPS, SYS_GLO, SYS_GAL, SYS_BDS, SYS_QZSS, SYS_OTHER, SYS_COUNT };
static const char *SYS_NAME[SYS_COUNT] = {"GPS", "GLO", "GAL", "BDS", "QZSS", "OTH"};
static const uint16_t SYS_COL[SYS_COUNT] = {0x07FF, 0xF81F, 0xFFE0, 0x07E0, 0xFD20, 0x9CF3};
struct Sat { uint8_t sys, prn, elev, cn0; uint16_t azim; uint32_t seen; bool valid; };
static Sat sats[96];
static int fixQuality = 0, satsUsed = 0;
static double lat = 0, lon = 0, alt = 0, hdop = 0;
static char utcTime[12] = "--:--:--";
static char fwVersion[24] = "";

static int jstHour() {  // JST hour from UTC time string, -1 if unknown
  if (utcTime[0] == '-') return -1;
  return (atoi(utcTime) + 9) % 24;
}

// ---------------- L1S messages ----------------
struct L1sMsg {
  uint8_t mt, sat, rc, dc, infoType;
  uint8_t month, day, hour, minute;  // report time, UTC
  bool isNew;
  uint32_t recvMs;
  uint8_t frame[32];                 // 250-bit frame, MSB first
  char hex[64];
};
static L1sMsg l1sHist[8];
static int l1sCount = 0;             // total non-null frames received
static int l1sNull = 0, l1sBad = 0;
static uint32_t lastQzqsmMs = 0, lastFrameMs = 0, lastGsvMs = 0;
static int l1sSel = 0;

static int getBits(const uint8_t *f, int start, int n) {
  int v = 0;
  for (int i = 0; i < n; i++) {
    int p = start + i;
    v = (v << 1) | ((f[p >> 3] >> (7 - (p & 7))) & 1);
  }
  return v;
}
static uint64_t getBits64(const uint8_t *f, int start, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; i++) {
    int p = start + i;
    v = (v << 1) | ((f[p >> 3] >> (7 - (p & 7))) & 1);
  }
  return v;
}
static const char *dcrLookup(const DcrTable &t, uint64_t code) {
  int lo = 0, hi = t.count - 1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    uint64_t c = t.entries[mid].code;
    if (c == code) return (const char *)pgm_read_ptr(&t.entries[mid].text);
    if (c < code) lo = mid + 1; else hi = mid - 1;
  }
  return nullptr;
}
// Table text, or a fallback buffer with the raw code.
static const char *dcrText(const DcrTable &t, uint64_t code, char *buf, size_t n) {
  const char *s = dcrLookup(t, code);
  if (s) return s;
  snprintf(buf, n, "コード%llu", (unsigned long long)code);
  return buf;
}

struct TextBuf {
  char *buf; int cap, len;
  void add(const char *fmt, ...) {
    if (len >= cap - 1) return;
    va_list ap; va_start(ap, fmt);
    int w = vsnprintf(buf + len, cap - len, fmt, ap);
    va_end(ap);
    if (w > 0) len += w < cap - len ? w : cap - len - 1;
  }
  void line(const char *s) { add("%s\n", s); }
};

// "12日17時35分" style for a day/hour/minute field (UTC -> JST shown
// only for the report time; inner fields keep the raw day/time).
static void fmtDayTime(TextBuf &t, const uint8_t *f, int slider) {
  int d = getBits(f, slider, 5), h = getBits(f, slider + 5, 5),
      mi = getBits(f, slider + 10, 6);
  if (d >= 1 && d <= 31 && h <= 23 && mi <= 59)
    t.add("%d日%02d:%02d UTC", d, h, mi);
  else
    t.add("時刻不明");
}
static void fmtLatLon(TextBuf &t, const uint8_t *f, int slider) {
  int ns = getBits(f, slider, 1), ld = getBits(f, slider + 1, 7),
      lm = getBits(f, slider + 8, 6), ls = getBits(f, slider + 14, 6);
  int ew = getBits(f, slider + 20, 1), od = getBits(f, slider + 21, 8),
      om = getBits(f, slider + 29, 6), os = getBits(f, slider + 35, 6);
  t.add("%s%d度%d分%d秒 %s%d度%d分%d秒",
        ns ? "南緯" : "北緯", ld, lm, ls, ew ? "西経" : "東経", od, om, os);
}
static void addNotifications(TextBuf &t, const uint8_t *f, int slider) {
  char tmp[48];
  for (int i = 0; i < 3; i++) {
    int co = getBits(f, slider + i * 9, 9);
    if (co == 0) break;
    t.line(dcrText(DCR_notification_on_disaster_prevention, co, tmp, sizeof(tmp)));
  }
}
static void addLocalGovernments(TextBuf &t, const uint8_t *f, int slider,
                                int count, int stride) {
  char tmp[64];
  for (int i = 0; i < count; i++) {
    int off = slider + i * stride;
    if (getBits(f, off + stride - 23, 23) == 0 &&
        getBits(f, off, stride > 23 ? stride - 23 : 1) == 0)
      break;
    int lg = getBits(f, off + stride - 23, 23);
    if (lg == 0) break;
    t.add("対象地域 %s\n", dcrText(DCR_local_government, lg, tmp, sizeof(tmp)));
  }
}

// Full decoded text of an MT43 report (detail page).
static void buildDetail(const L1sMsg &m, char *out, int cap) {
  TextBuf t{out, cap, 0};
  out[0] = 0;
  char tmp[64], tmp2[64];
  if (m.mt != 43) {
    t.add("DCX 危機管理通報 MT%d\n", m.mt);
    t.add("衛星ID %d\n", m.sat);
    t.line("Lアラート等のDCX通報です");
    t.add("受信 %lu秒前\n", (unsigned long)((millis() - m.recvMs) / 1000));
    t.add("原文 %.32s\n%s\n", m.hex, m.hex + 32);
    return;
  }
  const uint8_t *f = m.frame;
  t.add("防災気象情報(%s)(%s)(%s)\n",
        dcrText(DCR_disaster_category, m.dc, tmp, sizeof(tmp)),
        dcrText(DCR_information_type, m.infoType, tmp2, sizeof(tmp2)),
        dcrLookup(DCR_report_classification, m.rc)
            ? dcrLookup(DCR_report_classification, m.rc) : "区分不明");
  if (m.rc == 7) t.line("*** これは訓練です ***");
  if (m.infoType == 2) t.line("*** 取り消しされました ***");
  int jh = (m.hour + 9) % 24;
  t.add("発表 %d月%d日 %02d:%02d JST\n", m.month, m.day, jh, m.minute);
  t.line("");

  switch (m.dc) {
    case 1: {  // Earthquake Early Warning
      t.line("緊急地震速報");
      addNotifications(t, f, 53);
      t.add("発生時刻 "); fmtDayTime(t, f, 80); t.line("");
      t.add("震源 %s\n", dcrText(DCR_epicenter_and_hypocenter,
                                 getBits(f, 112, 10), tmp, sizeof(tmp)));
      t.add("深さ %s\n", dcrText(DCR_depth_of_hypocenter,
                                 getBits(f, 96, 9), tmp, sizeof(tmp)));
      t.add("マグニチュード %s\n", dcrText(DCR_eew_magnitude,
                                           getBits(f, 105, 7), tmp, sizeof(tmp)));
      t.add("予想震度 %s〜%s\n",
            dcrText(DCR_seismic_intensity_lower_limit, getBits(f, 122, 4), tmp, sizeof(tmp)),
            dcrText(DCR_seismic_intensity_upper_limit, getBits(f, 126, 4), tmp2, sizeof(tmp2)));
      int lgll = getBits(f, 47, 3), lgul = getBits(f, 50, 3);
      if (lgll || lgul)
        t.add("長周期地震動階級 %s〜%s\n",
              dcrText(DCR_long_period_ground_motion_lower_limit, lgll, tmp, sizeof(tmp)),
              dcrText(DCR_long_period_ground_motion_upper_limit, lgul, tmp2, sizeof(tmp2)));
      t.line("対象地域");
      for (int i = 0; i < 80; i++)
        if (getBits(f, 130 + i, 1))
          t.add(" %s\n", dcrText(DCR_eew_forecast_region, i + 1, tmp, sizeof(tmp)));
      break;
    }
    case 2: {  // Hypocenter
      t.line("震源に関する情報");
      addNotifications(t, f, 53);
      t.add("発生時刻 "); fmtDayTime(t, f, 80); t.line("");
      t.add("震源 %s\n", dcrText(DCR_epicenter_and_hypocenter,
                                 getBits(f, 112, 10), tmp, sizeof(tmp)));
      t.add("深さ %s\n", dcrText(DCR_depth_of_hypocenter,
                                 getBits(f, 96, 9), tmp, sizeof(tmp)));
      t.add("マグニチュード %s\n", dcrText(DCR_hypocenter_magnitude,
                                           getBits(f, 105, 7), tmp, sizeof(tmp)));
      t.add("震源位置 "); fmtLatLon(t, f, 122); t.line("");
      break;
    }
    case 3: {  // Seismic intensity
      t.line("震度に関する情報");
      t.add("発生時刻 "); fmtDayTime(t, f, 53); t.line("");
      for (int i = 0; i < 16; i++) {
        int off = 69 + i * 9;
        int es = getBits(f, off, 3), pl = getBits(f, off + 3, 6);
        if (es == 0 && pl == 0) break;
        t.add("%s %s\n", dcrText(DCR_prefecture, pl, tmp, sizeof(tmp)),
              dcrText(DCR_seismic_intensity, es, tmp2, sizeof(tmp2)));
      }
      break;
    }
    case 4: {  // Nankai trough
      t.line("南海トラフ地震に関する情報");
      t.add("%s\n", dcrText(DCR_information_serial_code,
                            getBits(f, 53, 4), tmp, sizeof(tmp)));
      t.add("ページ %d/%d\n", getBits(f, 201, 6), getBits(f, 207, 6));
      break;
    }
    case 5: {  // Tsunami
      t.line("津波に関する情報");
      addNotifications(t, f, 53);
      t.add("%s\n", dcrText(DCR_tsunami_warning_code,
                            getBits(f, 80, 4), tmp, sizeof(tmp)));
      for (int i = 0; i < 5; i++) {
        int off = 84 + i * 26;
        if (getBits(f, off, 26) == 0) break;
        int day = getBits(f, off, 1), h = getBits(f, off + 1, 5),
            mi = getBits(f, off + 6, 6);
        t.add("%s\n", dcrText(DCR_tsunami_forecast_region,
                              getBits(f, off + 16, 10), tmp, sizeof(tmp)));
        if (h <= 23 && mi <= 59)
          t.add(" 到達予想 %s%02d:%02d UTC\n", day ? "翌日" : "", h, mi);
        else
          t.line(" 到達予想 既に到達か不明");
        t.add(" 予想高さ %s\n", dcrText(DCR_tsunami_height,
                                        getBits(f, off + 12, 4), tmp, sizeof(tmp)));
      }
      break;
    }
    case 6: {  // Northwest Pacific tsunami (English tables only)
      t.line("北西太平洋津波情報");
      t.add("%s\n", dcrText(DCR_tsunamigenic_potential_en,
                            getBits(f, 53, 3), tmp, sizeof(tmp)));
      for (int i = 0; i < 5; i++) {
        int off = 56 + i * 28;
        if (getBits(f, off, 28) == 0) break;
        t.add("%s\n", dcrText(DCR_coastal_region_en,
                              getBits(f, off + 21, 7), tmp, sizeof(tmp)));
        t.add(" Height %s\n", dcrText(DCR_northwest_pacific_tsunami_height_en,
                                      getBits(f, off + 12, 9), tmp, sizeof(tmp)));
      }
      break;
    }
    case 8: {  // Volcano
      t.line("火山に関する情報");
      t.add("%s\n", dcrText(DCR_volcano_name, getBits(f, 76, 12), tmp, sizeof(tmp)));
      t.add("%s\n", dcrText(DCR_volcanic_warning_code,
                            getBits(f, 69, 7), tmp, sizeof(tmp)));
      t.add("活動時刻 "); fmtDayTime(t, f, 53); t.line("");
      addLocalGovernments(t, f, 88, 5, 23);
      break;
    }
    case 9: {  // Ash fall
      t.line("降灰に関する情報");
      t.add("%s %s\n", dcrText(DCR_volcano_name, getBits(f, 71, 12), tmp, sizeof(tmp)),
            dcrText(DCR_ash_fall_warning_type, getBits(f, 69, 2), tmp2, sizeof(tmp2)));
      t.add("活動時刻 "); fmtDayTime(t, f, 53); t.line("");
      for (int i = 0; i < 4; i++) {
        int off = 83 + i * 29;
        if (getBits(f, off, 29) == 0) break;
        t.add("%s %s\n",
              dcrText(DCR_expected_ash_fall_time, getBits(f, off, 3), tmp, sizeof(tmp)),
              dcrText(DCR_ash_fall_warning_code, getBits(f, off + 3, 3), tmp2, sizeof(tmp2)));
        int lg = getBits(f, off + 6, 23);
        if (lg) t.add("対象地域 %s\n", dcrText(DCR_local_government, lg, tmp, sizeof(tmp)));
      }
      break;
    }
    case 10: {  // Weather
      t.line("気象に関する情報");
      t.add("%s\n", dcrText(DCR_weather_warning_state,
                            getBits(f, 53, 3), tmp, sizeof(tmp)));
      for (int i = 0; i < 6; i++) {
        int off = 56 + i * 24;
        if (getBits(f, off, 24) == 0) break;
        t.add("%s %s\n",
              dcrText(DCR_weather_related_disaster_sub_category,
                      getBits(f, off, 5), tmp, sizeof(tmp)),
              dcrText(DCR_weather_forecast_region,
                      getBits(f, off + 5, 19), tmp2, sizeof(tmp2)));
      }
      break;
    }
    case 11: {  // Flood
      t.line("洪水に関する情報");
      for (int i = 0; i < 3; i++) {
        int off = 53 + i * 44;
        if (getBits(f, off, 44) == 0) break;
        t.add("%s\n%s\n",
              dcrText(DCR_flood_forecast_region, getBits64(f, off + 4, 40), tmp, sizeof(tmp)),
              dcrText(DCR_flood_warning_level, getBits(f, off, 4), tmp2, sizeof(tmp2)));
      }
      break;
    }
    case 12: {  // Typhoon
      t.line("台風に関する情報");
      t.add("%s %s\n", dcrText(DCR_typhoon_number, getBits(f, 87, 7), tmp, sizeof(tmp)),
            dcrText(DCR_typhoon_reference_time_type, getBits(f, 69, 3), tmp2, sizeof(tmp2)));
      t.add("基準時刻 "); fmtDayTime(t, f, 53); t.line("");
      t.add("大きさ %s 強さ %s\n",
            dcrText(DCR_typhoon_scale_category, getBits(f, 94, 4), tmp, sizeof(tmp)),
            dcrText(DCR_typhoon_intensity_category, getBits(f, 98, 4), tmp2, sizeof(tmp2)));
      t.add("位置 "); fmtLatLon(t, f, 102); t.line("");
      t.add("中心気圧 %s\n", dcrText(DCR_typhoon_central_pressure,
                                     getBits(f, 143, 11), tmp, sizeof(tmp)));
      t.add("最大風速 %s\n", dcrText(DCR_typhoon_maximum_wind_speed,
                                     getBits(f, 154, 7), tmp, sizeof(tmp)));
      t.add("最大瞬間風速 %s\n", dcrText(DCR_typhoon_maximum_gust_wind_speed,
                                         getBits(f, 161, 7), tmp, sizeof(tmp)));
      break;
    }
    case 14: {  // Marine
      t.line("海上に関する情報");
      for (int i = 0; i < 8; i++) {
        int off = 53 + i * 19;
        int dw = getBits(f, off, 5), pl = getBits(f, off + 5, 14);
        if (dw == 0 && pl == 0) break;
        t.add("%s %s\n", dcrText(DCR_marine_warning_code, dw, tmp, sizeof(tmp)),
              dcrText(DCR_marine_forecast_region, pl, tmp2, sizeof(tmp2)));
      }
      break;
    }
    default:
      t.add("未対応カテゴリ %d\n", m.dc);
      break;
  }
  t.add("\n受信 %lu秒前 衛星ID %d\n",
        (unsigned long)((millis() - m.recvMs) / 1000), m.sat);
  t.add("原文 %.32s\n%s\n", m.hex, m.hex + 32);
}

// One-line summary for the list, e.g. "海上風警報 釧路沖 ほか7件".
static void buildSummary(const L1sMsg &m, char *out, int cap) {
  char tmp[64], tmp2[64];
  if (m.mt != 43) {
    snprintf(out, cap, "DCX危機管理通報 MT%d", m.mt);
    return;
  }
  const uint8_t *f = m.frame;
  switch (m.dc) {
    case 14: {
      int n = 0, dw0 = 0, pl0 = 0;
      for (int i = 0; i < 8; i++) {
        int off = 53 + i * 19;
        int dw = getBits(f, off, 5), pl = getBits(f, off + 5, 14);
        if (dw == 0 && pl == 0) break;
        if (n == 0) { dw0 = dw; pl0 = pl; }
        n++;
      }
      if (n > 1)
        snprintf(out, cap, "%s %s ほか%d件",
                 dcrText(DCR_marine_warning_code, dw0, tmp, sizeof(tmp)),
                 dcrText(DCR_marine_forecast_region, pl0, tmp2, sizeof(tmp2)), n - 1);
      else
        snprintf(out, cap, "%s %s",
                 dcrText(DCR_marine_warning_code, dw0, tmp, sizeof(tmp)),
                 dcrText(DCR_marine_forecast_region, pl0, tmp2, sizeof(tmp2)));
      break;
    }
    case 1:
      snprintf(out, cap, "緊急地震速報 %s",
               dcrText(DCR_epicenter_and_hypocenter, getBits(f, 112, 10), tmp, sizeof(tmp)));
      break;
    case 2:
      snprintf(out, cap, "震源 %s %s",
               dcrText(DCR_epicenter_and_hypocenter, getBits(f, 112, 10), tmp, sizeof(tmp)),
               dcrText(DCR_hypocenter_magnitude, getBits(f, 105, 7), tmp2, sizeof(tmp2)));
      break;
    case 5:
      snprintf(out, cap, "津波 %s",
               dcrText(DCR_tsunami_warning_code, getBits(f, 80, 4), tmp, sizeof(tmp)));
      break;
    case 8:
    case 9:
      snprintf(out, cap, "%s %s",
               dcrText(DCR_volcano_name, getBits(f, m.dc == 8 ? 76 : 71, 12), tmp, sizeof(tmp)),
               dcrText(DCR_disaster_category, m.dc, tmp2, sizeof(tmp2)));
      break;
    case 10:
      snprintf(out, cap, "%s %s",
               dcrText(DCR_weather_related_disaster_sub_category,
                       getBits(f, 56, 5), tmp, sizeof(tmp)),
               dcrText(DCR_weather_forecast_region, getBits(f, 61, 19), tmp2, sizeof(tmp2)));
      break;
    case 12:
      snprintf(out, cap, "%s %s",
               dcrText(DCR_typhoon_number, getBits(f, 87, 7), tmp, sizeof(tmp)),
               dcrText(DCR_typhoon_intensity_category, getBits(f, 98, 4), tmp2, sizeof(tmp2)));
      break;
    default:
      snprintf(out, cap, "%s %s",
               dcrText(DCR_disaster_category, m.dc, tmp, sizeof(tmp)),
               dcrText(DCR_information_type, m.infoType, tmp2, sizeof(tmp2)));
      break;
  }
}

// ---------------- dual UART sources ----------------
struct Source {
  HardwareSerial *ser;
  const char *name;
  int rx, tx;
  char line[256];
  int len;
  uint32_t lastNmeaMs, sentences;
  bool initSent;
};
static Source sources[2] = {
  {&Serial1, "CAP", 15, 13, {0}, 0, 0, 0, false},
  {&Serial2, "UNIT", 1, 2, {0}, 0, 0, 0, false},
};
static int srcMode = 0;      // 0 auto, 1 cap, 2 unit
static int activeSrc = -1;

static void sendInit(Source &s) {
  // AT6668 L1S enable (URANUS6 V6.3.8.0+). Never send tracking-
  // dropping configs such as PCAS04,7 / CFG-NAVX (see L1S-SPEC).
  s.ser->print("$PCAS04,FF*29\r\n");
  delay(30);
  // Sentence selection (PCAS03 field order: GGA,GLL,GSA,GSV,RMC,VTG,
  // ZDA,ANT,...): GGA+GSA+GSV+RMC on. This matters because the
  // Meshtastic firmware sets the same module to GGA+RMC only
  // (PCAS03,1,0,0,0,1,...) and the module keeps that selection, so
  // without re-enabling GSV here the sky plot / satellite counts
  // stay empty even though position and L1S work. Sentence
  // selection does not drop tracking (verified on U190).
  s.ser->print("$PCAS03,1,0,1,1,1,0,0,0,0,0,,,0,0*02\r\n");
  delay(30);
  static const uint8_t cfgMsg[] = {0xBA, 0xCE, 0x04, 0x00, 0x06, 0x01, 0x4E,
                                   0x19, 0x01, 0x00, 0x52, 0x19, 0x07, 0x01};
  s.ser->write(cfgMsg, sizeof(cfgMsg));
  delay(30);
  s.ser->print("$PCAS06,0*1B\r\n");
  s.initSent = true;
}

// ---------------- NMEA parsing ----------------
static bool nmeaChecksumOk(const char *line) {
  const char *star = strrchr(line, '*');
  if (!star || strlen(star) < 3) return false;
  uint8_t x = 0;
  for (const char *p = line + 1; p < star; p++) x ^= (uint8_t)*p;
  return x == (uint8_t)strtol(star + 1, nullptr, 16);
}
static int splitFields(char *buf, char *fields[], int maxF) {
  int n = 0;
  fields[n++] = buf;
  for (char *p = buf; *p && n < maxF; p++) {
    if (*p == ',') { *p = 0; fields[n++] = p + 1; }
    if (*p == '*') { *p = 0; break; }
  }
  return n;
}
static int sysFromTalker(const char *t) {
  if (!strncmp(t, "GP", 2)) return SYS_GPS;
  if (!strncmp(t, "GL", 2)) return SYS_GLO;
  if (!strncmp(t, "GA", 2)) return SYS_GAL;
  if (!strncmp(t, "GB", 2) || !strncmp(t, "BD", 2)) return SYS_BDS;
  if (!strncmp(t, "GQ", 2)) return SYS_QZSS;
  return SYS_OTHER;
}
static void upsertSat(int sys, int prn, int elev, int azim, int cn0) {
  if (prn <= 0) return;
  Sat *slot = nullptr;
  for (auto &s : sats) if (s.valid && s.sys == sys && s.prn == prn) slot = &s;
  if (!slot) for (auto &s : sats) if (!s.valid) { slot = &s; break; }
  if (!slot) slot = &sats[0];
  slot->sys = sys; slot->prn = prn; slot->elev = elev;
  slot->azim = azim; slot->cn0 = cn0; slot->seen = millis(); slot->valid = true;
}
static double nmeaCoord(const char *v, const char *hemi) {
  if (!v || !*v) return 0;
  double raw = atof(v);
  int deg = (int)(raw / 100);
  double out = deg + (raw - deg * 100) / 60.0;
  if (hemi && (*hemi == 'S' || *hemi == 'W')) out = -out;
  return out;
}

// CRC-24Q over the first 226 bits of the 250-bit frame.
static uint32_t crc24q(const uint8_t frame[32]) {
  uint32_t crc = 0;
  for (int i = 0; i < 226; i++) {
    int bit = (frame[i >> 3] >> (7 - (i & 7))) & 1;
    int top = (crc >> 23) & 1;
    crc = ((crc << 1) & 0xFFFFFF) ^ ((bit ^ top) ? 0x864CFB : 0);
  }
  return crc;
}
static void handleQzqsm(char *fields[], int nf) {
  lastQzqsmMs = millis();
  if (nf < 3 || !fields[1][0] || !fields[2][0]) return;  // heartbeat
  const char *hex = fields[2];
  if (strlen(hex) != 63) { l1sBad++; return; }
  // 63 hex digits = 252 bits; drop the low 2 padding bits.
  uint8_t frame[32] = {0};
  for (int i = 0; i < 63; i++) {
    char c = hex[i];
    int v = (c >= '0' && c <= '9') ? c - '0'
            : (c >= 'A' && c <= 'F') ? c - 'A' + 10
            : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
    if (v < 0) { l1sBad++; return; }
    int bitPos = i * 4;
    for (int b = 0; b < 4; b++) {
      int p = bitPos + b;
      if (p < 250 && (v & (8 >> b))) frame[p >> 3] |= 0x80 >> (p & 7);
    }
  }
  int mt = getBits(frame, 8, 6);
  uint32_t crcIn = getBits(frame, 226, 24);
  if (crc24q(frame) != crcIn) { l1sBad++; return; }
  bool nullMsg = true;
  for (int i = 14; i < 226; i++)
    if (getBits(frame, i, 1)) { nullMsg = false; break; }
  lastFrameMs = millis();
  if (nullMsg) { l1sNull++; return; }
  // Dedup identical frames (rotation repeats every ~24 s).
  int shown = l1sCount < 8 ? l1sCount : 8;
  for (int i = 0; i < shown; i++)
    if (!strcmp(l1sHist[i].hex, hex)) { l1sHist[i].recvMs = millis(); return; }
  memmove(&l1sHist[1], &l1sHist[0], sizeof(L1sMsg) * 7);
  L1sMsg &m = l1sHist[0];
  memset(&m, 0, sizeof(m));
  m.mt = mt; m.sat = atoi(fields[1]); m.recvMs = millis(); m.isNew = true;
  memcpy(m.frame, frame, 32);
  strncpy(m.hex, hex, sizeof(m.hex) - 1);
  if (mt == 43) {
    m.rc = getBits(frame, 14, 3);
    m.dc = getBits(frame, 17, 4);
    m.month = getBits(frame, 21, 4);
    m.day = getBits(frame, 25, 5);
    m.hour = getBits(frame, 30, 5);
    m.minute = getBits(frame, 35, 6);
    m.infoType = getBits(frame, 41, 2);
  }
  l1sCount++;
  l1sSel = 0;
}

static void handleLine(Source &s, char *line) {
  if (line[0] != '$' || !nmeaChecksumOk(line)) return;
  s.lastNmeaMs = millis();
  s.sentences++;
  if (srcMode == 0 && activeSrc < 0) activeSrc = &s - sources;
  bool isActive = (&s - sources) == activeSrc;
  char buf[256];
  strncpy(buf, line, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
  if (strstr(buf, "SW=URANUS6")) {
    const char *p = strstr(buf, "SW=");
    if (p && isActive) { strncpy(fwVersion, p + 3, sizeof(fwVersion) - 1); }
    return;
  }
  char *f[24];
  int nf = splitFields(buf, f, 24);
  if (nf < 1) return;
  const char *type = f[0] + 3;  // skip $ + talker
  if (!strcmp(f[0], "$QZQSM")) { if (isActive) handleQzqsm(f, nf); return; }
  if (!isActive) return;
  if (!strcmp(type, "GSV") && nf >= 4) {
    lastGsvMs = millis();
    int sys = sysFromTalker(f[0] + 1);
    for (int i = 4; i + 3 < nf; i += 4) {
      if (!f[i][0]) continue;
      upsertSat(sys, atoi(f[i]), atoi(f[i + 1]), atoi(f[i + 2]),
                f[i + 3][0] ? atoi(f[i + 3]) : 0);
    }
  } else if (!strcmp(type, "GGA") && nf >= 10) {
    if (strlen(f[1]) >= 6)
      snprintf(utcTime, sizeof(utcTime), "%.2s:%.2s:%.2s", f[1], f[1] + 2, f[1] + 4);
    lat = nmeaCoord(f[2], f[3]);
    lon = nmeaCoord(f[4], f[5]);
    fixQuality = atoi(f[6]);
    satsUsed = atoi(f[7]);
    hdop = atof(f[8]);
    alt = atof(f[9]);
  } else if (!strcmp(type, "RMC") && nf >= 7) {
    if (strlen(f[1]) >= 6)
      snprintf(utcTime, sizeof(utcTime), "%.2s:%.2s:%.2s", f[1], f[1] + 2, f[1] + 4);
    if (f[2][0] == 'A') { lat = nmeaCoord(f[3], f[4]); lon = nmeaCoord(f[5], f[6]); }
  }
}
static void pollSource(Source &s) {
  while (s.ser->available()) {
    char c = s.ser->read();
    if (c == '\n') {
      s.line[s.len] = 0;
      if (s.len > 0 && s.line[s.len - 1] == '\r') s.line[s.len - 1] = 0;
      handleLine(s, s.line);
      s.len = 0;
    } else if (s.len < (int)sizeof(s.line) - 1) {
      s.line[s.len++] = c;
    } else {
      s.len = 0;  // resync on overlong line
    }
  }
}

// ---------------- keyboard (TCA8418) ----------------
// Event byte: bit7 set = press, clear = release; low 7 bits are the
// 1-based key number. Remap follows the M5Cardputer library.
static bool fnHeld = false;
static bool kbdInit() {
  Wire.begin(8, 9);
  auto wr = [](uint8_t reg, uint8_t val) {
    Wire.beginTransmission(0x34); Wire.write(reg); Wire.write(val);
    return Wire.endTransmission() == 0;
  };
  if (!wr(0x01, 0x00)) return false;        // CFG: defaults
  wr(0x1D, 0x7F);                           // KP_GPIO1: 7 matrix rows
  wr(0x1E, 0xFF);                           // KP_GPIO2: 8 matrix cols
  wr(0x1F, 0x00);                           // KP_GPIO3: none
  wr(0x01, 0x11);                           // CFG: KE_IEN | INT_CFG
  return true;
}
// Physical key identity on the 4x14 grid.
enum Key {
  KEY_NONE, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER, KEY_TAB,
  KEY_ESC, KEY_BKSP, KEY_SPACE, KEY_G, KEY_H, KEY_R, KEY_S, KEY_OTHER
};
static Key gridKey(int row, int col) {
  if (row == 2 && col == 11) return KEY_UP;      // ; (Fn layer: up)
  if (row == 3 && col == 10) return KEY_LEFT;    // , (Fn layer: left)
  if (row == 3 && col == 11) return KEY_DOWN;    // . (Fn layer: down)
  if (row == 3 && col == 12) return KEY_RIGHT;   // / (Fn layer: right)
  if (row == 2 && col == 13) return KEY_ENTER;   // ok
  if (row == 1 && col == 0) return KEY_TAB;
  if (row == 0 && col == 0) return KEY_ESC;      // esc / `
  if (row == 0 && col == 13) return KEY_BKSP;
  if (row == 3 && col == 13) return KEY_SPACE;
  if (row == 2 && col == 6) return KEY_G;        // g
  if (row == 2 && col == 7) return KEY_H;        // h
  if (row == 1 && col == 4) return KEY_R;        // r
  if (row == 2 && col == 2) return KEY_S;        // s
  return KEY_OTHER;
}
// Drain the event FIFO; call cb for each press. Fn state is tracked
// from press/release of the Fn key (row2 col0).
static void kbdPoll(void (*cb)(Key)) {
  Wire.beginTransmission(0x34); Wire.write(0x02);  // INT_STAT
  if (Wire.endTransmission(false) != 0) return;
  if (Wire.requestFrom(0x34, 1) != 1) return;
  if (!(Wire.read() & 0x01)) return;
  for (int i = 0; i < 10; i++) {
    Wire.beginTransmission(0x34); Wire.write(0x04);  // KEY_EVENT_A
    if (Wire.endTransmission(false) != 0) break;
    if (Wire.requestFrom(0x34, 1) != 1) break;
    uint8_t ev = Wire.read();
    if (ev == 0) break;
    bool press = ev & 0x80;
    int k = (ev & 0x7F) - 1;
    if (k < 0) continue;
    int tr = k / 10, tc = k % 10;
    int row = tc % 4;
    int col = tr * 2 + (tc > 3 ? 1 : 0);
    if (row == 2 && col == 0) { fnHeld = press; continue; }  // Fn
    if (press) cb(gridKey(row, col));
  }
  Wire.beginTransmission(0x34); Wire.write(0x02); Wire.write(0x01);
  Wire.endTransmission();
}

// ---------------- UI ----------------
static int page = 0;  // 0 L1S list, 1 sky, 2 bars, 3 status, 4 settings
static const char *PAGE_NAME[5] = {"災危通報", "スカイプロット", "信号強度",
                                   "受信の状態", "設定"};
// Display refresh intervals (the module itself outputs at 1Hz;
// these control how often the screen reflects new information).
static const uint32_t GPS_INTERVALS[] = {500, 1000, 2000, 5000, 10000};
static const uint32_t L1S_INTERVALS[] = {1000, 2000, 5000, 10000, 30000};
static int gpsIntervalIdx = 1;  // 1s
static int l1sIntervalIdx = 2;  // 5s
static int settingsSel = 0;
static Preferences prefs;
static void loadSettings() {
  prefs.begin("gpsl1s", true);
  gpsIntervalIdx = prefs.getInt("gpsIdx", 1);
  l1sIntervalIdx = prefs.getInt("l1sIdx", 2);
  prefs.end();
  if (gpsIntervalIdx < 0 || gpsIntervalIdx > 4) gpsIntervalIdx = 1;
  if (l1sIntervalIdx < 0 || l1sIntervalIdx > 4) l1sIntervalIdx = 2;
}
static void saveSettings() {
  prefs.begin("gpsl1s", false);
  prefs.putInt("gpsIdx", gpsIntervalIdx);
  prefs.putInt("l1sIdx", l1sIntervalIdx);
  prefs.end();
}
static bool detailOpen = false;
static int detailScroll = 0;
static bool helpOpen = false;
static char statusMsg[64] = "";

static int countSys(int sys, int *bestCn0 = nullptr) {
  int n = 0, best = 0;
  uint32_t now = millis();
  for (auto &s : sats)
    if (s.valid && s.sys == sys && now - s.seen < 15000) {
      n++; if (s.cn0 > best) best = s.cn0;
    }
  if (bestCn0) *bestCn0 = best;
  return n;
}
static int bestCn0All() {
  int best = 0;
  uint32_t now = millis();
  for (auto &s : sats)
    if (s.valid && now - s.seen < 15000 && s.cn0 > best) best = s.cn0;
  return best;
}
// Layout: 22px navigation rail on the left (page dots), content
// starts at x=28. No top/bottom bars; the title sits on the
// background with a short amber rule, hints are plain dim text.
static const int CX = 28;             // content left edge
static const int CW = W - CX - 4;     // content width

static void drawRail() {
  fillRect(0, 0, 22, H, C_RAIL);
  drawText(4, 4, "QZ", C_ACCENT, C_RAIL);
  drawText(4, 18, "L1S", C_DIM, C_RAIL);
  for (int i = 0; i < 5; i++) {
    int cy = 46 + i * 18;
    if (i == page && !detailOpen) {
      fillRect(6, cy - 5, 10, 10, C_ACCENT);
      char b[2] = {(char)('1' + i), 0};
      drawText(7, cy - 6, b, C_RAIL, C_ACCENT);
    } else {
      drawCircle(11, cy, 4, C_DIM);
    }
  }
}
static void drawHeader() {
  drawRail();
  const char *title = detailOpen ? "通報の詳細" : PAGE_NAME[page];
  drawText(CX, 3, title, C_TEXT);
  fillRect(CX, 19, 26, 2, C_ACCENT);
  // strongest-satellite C/N0 as four small squares
  int best = bestCn0All();
  int bars = best >= 42 ? 4 : best >= 36 ? 3 : best >= 30 ? 2 : best > 0 ? 1 : 0;
  for (int i = 0; i < 4; i++)
    fillRect(168 + i * 7, 12 - i * 2, 4, 3 + i * 2, i < bars ? C_TEAL : C_LINE);
  char buf[16];
  int jh = jstHour();
  if (jh >= 0) snprintf(buf, sizeof(buf), "%02d:%.2s", jh, utcTime + 3);
  else snprintf(buf, sizeof(buf), "--:--");
  drawText(W - textWidth(buf) - 4, 3, buf, C_DIM);
}
static void drawFooter(const char *s) {
  drawTextClip(CX, H - 15, s, CW, C_DIM);
}
// Card with a category-coloured edge stripe; selected cards get an
// amber outline instead of a filled highlight row.
static void drawCard(int y, int h, uint16_t stripe, bool sel) {
  fillRect(CX, y, CW, h, sel ? C_SEL : C_CARD);
  fillRect(CX, y, 4, h, stripe);
  if (sel) {
    fillRect(CX, y, CW, 1, C_ACCENT);
    fillRect(CX, y + h - 1, CW, 1, C_ACCENT);
    fillRect(CX + CW - 1, y, 1, h, C_ACCENT);
  }
}

static void drawL1sList() {
  int shown = l1sCount < 8 ? l1sCount : 8;
  if (shown == 0) {
    drawCard(28, 62, C_TEAL, false);
    drawText(CX + 10, 36, "まだ受信していません", C_TEXT, C_CARD);
    char buf[64];
    snprintf(buf, sizeof(buf), "QZQSM %s / ヌル %d件",
             lastQzqsmMs ? "受信中" : "未受信", l1sNull);
    drawText(CX + 10, 54, buf, lastQzqsmMs ? C_GOOD : C_WARN, C_CARD);
    drawTextClip(CX + 10, 72, "屋外か窓際でみちびきを捕捉してください",
                 CW - 14, C_DIM, C_CARD);
    return;
  }
  if (l1sSel >= shown) l1sSel = shown - 1;
  if (l1sSel < 0) l1sSel = 0;
  static int top = 0;
  if (l1sSel < top) top = l1sSel;
  if (l1sSel > top + 2) top = l1sSel - 2;
  char tmp[64], buf[160];
  for (int r = 0; r < 3 && top + r < shown; r++) {
    int i = top + r;
    const L1sMsg &m = l1sHist[i];
    int y = 25 + r * 32;
    bool sel = i == l1sSel;
    uint16_t bg = sel ? C_SEL : C_CARD;
    uint16_t stripe = m.mt == 43 ? CAT_COL[m.dc & 15] : C_ACCENT;
    drawCard(y, 29, stripe, sel);
    const char *cat = m.mt == 43
        ? dcrText(DCR_disaster_category, m.dc, tmp, sizeof(tmp)) : "DCX";
    drawText(CX + 9, y + 1, cat, stripe, bg);
    int tx = CX + 9 + textWidth(cat) + 8;
    if (m.rc == 7) {  // training: outlined tag, not a filled badge
      int w = textWidth("訓練") + 6;
      fillRect(tx, y + 2, w, 1, C_WARN);
      fillRect(tx, y + 15, w, 1, C_WARN);
      fillRect(tx, y + 2, 1, 14, C_WARN);
      fillRect(tx + w - 1, y + 2, 1, 14, C_WARN);
      drawText(tx + 3, y + 2, "訓練", C_WARN, bg);
      tx += w + 6;
    }
    if (m.mt == 43) {
      int jh = (m.hour + 9) % 24;
      snprintf(buf, sizeof(buf), "%d/%d %02d:%02d", m.month, m.day, jh, m.minute);
    } else {
      snprintf(buf, sizeof(buf), "%lu分前",
               (unsigned long)((millis() - m.recvMs) / 60000));
    }
    int dateX = W - textWidth(buf) - 8;
    if (m.isNew) {  // amber dot + NEW, right-aligned before the date
      fillRect(dateX - 34, y + 6, 5, 5, C_ACCENT);
      drawText(dateX - 27, y + 1, "NEW", C_ACCENT, bg);
    }
    drawText(dateX, y + 1, buf, C_DIM, bg);
    buildSummary(m, buf, sizeof(buf));
    drawTextClip(CX + 9, y + 15, buf, CW - 14, C_TEXT, bg);
  }
}

// Wrap detail text into display lines (maxW px).
static char detailText[4096];
static char detailLineBuf[64][128];
static int wrapDetail() {
  int n = 0;
  const char *p = detailText;
  while (*p && n < 64) {
    char *dst = detailLineBuf[n];
    int o = 0, w = 0;
    while (*p && *p != '\n') {
      const char *start = p;
      uint32_t cp = nextUtf8(p);
      int cw = cp < 0x80 ? 8 : 15;
      if (w + cw > CW - 16) { p = start; break; }
      while (start < p && o < 124) dst[o++] = *start++;
      w += cw;
    }
    dst[o] = 0;
    n++;
    if (*p == '\n') p++;
  }
  return n;
}
static void drawDetail() {
  int shown = l1sCount < 8 ? l1sCount : 8;
  if (shown == 0) { detailOpen = false; return; }
  const L1sMsg &m = l1sHist[l1sSel];
  drawCard(25, 90, m.mt == 43 ? CAT_COL[m.dc & 15] : C_ACCENT, false);
  buildDetail(m, detailText, sizeof(detailText));
  int n = wrapDetail();
  int visible = 5;
  if (detailScroll > n - visible) detailScroll = n - visible;
  if (detailScroll < 0) detailScroll = 0;
  for (int i = 0; i < visible && detailScroll + i < n; i++)
    drawTextClip(CX + 9, 30 + i * 16, detailLineBuf[detailScroll + i],
                 CW - 14, C_TEXT, C_CARD);
  // scroll thumb on the card's right edge
  if (n > visible) {
    int th = 84 * visible / n;
    int ty = 28 + (84 - th) * detailScroll / (n - visible);
    fillRect(W - 7, ty, 3, th, C_ACCENT);
  }
  char buf[32];
  snprintf(buf, sizeof(buf), "%d / %d行", detailScroll + 1, n);
  drawText(W - textWidth(buf) - 4, H - 31, buf, C_DIM);
}

static void drawSky() {
  int cx = 84, cy = 72, r = 44;
  drawCircle(cx, cy, r, C_DIM);
  drawCircle(cx, cy, r * 2 / 3, C_LINE);
  drawCircle(cx, cy, r / 3, C_LINE);
  drawLine(cx - r, cy, cx + r, cy, C_LINE);
  drawLine(cx, cy - r, cx, cy + r, C_LINE);
  drawText(cx - 4, cy - r - 15, "N", C_ACCENT);
  uint32_t now = millis();
  for (auto &s : sats) {
    if (!s.valid || now - s.seen >= 15000 || s.elev > 90) continue;
    float rr = r * (90 - s.elev) / 90.0f;
    float a = s.azim * PI / 180.0f;
    int x = cx + (int)(rr * sinf(a)), y = cy - (int)(rr * cosf(a));
    uint16_t col = s.cn0 >= 35 ? SYS_COL[s.sys] : C_DIM;
    fillRect(x - 3, y - 3, 7, 7, col);
    char b[6]; snprintf(b, sizeof(b), "%d", s.prn);
    drawText(x - textWidth(b) / 2, y - 6, b, 0x0000, col);
  }
  int x = 140, y = 25;
  char buf[64];
  snprintf(buf, sizeof(buf), "測位 %s", fixQuality > 0 ? "OK" : "NG");
  drawText(x, y, buf, fixQuality > 0 ? C_GOOD : C_WARN); y += 14;
  snprintf(buf, sizeof(buf), "%d機 HDOP %.1f", satsUsed, hdop);
  drawText(x, y, buf, C_TEXT); y += 17;
  for (int sys = 0; sys < SYS_QZSS + 1; sys++) {
    int best; int n = countSys(sys, &best);
    fillRect(x, y + 3, 8, 8, SYS_COL[sys]);
    snprintf(buf, sizeof(buf), "%s %d機 %ddB", SYS_NAME[sys], n, best);
    drawText(x + 12, y, buf, C_TEXT); y += 12;
  }
}
static void drawBars() {
  int y = 26;
  uint32_t now = millis();
  for (int sys = 0; sys < SYS_QZSS + 1 && y < H - 40; sys++) {
    Sat *list[24]; int n = 0;
    for (auto &s : sats)
      if (s.valid && s.sys == sys && now - s.seen < 15000 && n < 24) list[n++] = &s;
    for (int i = 0; i < n; i++)
      for (int j = i + 1; j < n; j++)
        if (list[j]->cn0 > list[i]->cn0) { Sat *t = list[i]; list[i] = list[j]; list[j] = t; }
    char buf[32];
    snprintf(buf, sizeof(buf), "%s %d", SYS_NAME[sys], n);
    drawText(CX, y, buf, SYS_COL[sys]);
    int x = CX + 48;
    for (int i = 0; i < n && i < 10; i++) {
      int hgt = list[i]->cn0 * 14 / 50;
      if (hgt > 14) hgt = 14;
      if (hgt < 1 && list[i]->cn0 > 0) hgt = 1;
      fillRect(x, y + 14 - hgt, 9, hgt, list[i]->cn0 >= 35 ? SYS_COL[sys] : C_DIM);
      x += 15;
    }
    y += 19;
  }
}
static void drawStatus() {
  char buf[96];
  int y = 26;
  drawCard(25, 90, C_TEAL, false);
  snprintf(buf, sizeof(buf), "GPS接続 %s (Gキーで切替)",
           srcMode == 0 ? "自動" : sources[srcMode - 1].name);
  drawText(CX + 9, y, buf, C_TEXT, C_CARD); y += 16;
  for (int i = 0; i < 2; i++) {
    uint32_t age = sources[i].lastNmeaMs ? (millis() - sources[i].lastNmeaMs) / 1000 : 9999;
    snprintf(buf, sizeof(buf), "%s RX G%d TX G%d %s%s",
             sources[i].name, sources[i].rx, sources[i].tx,
             age < 5 ? "受信中" : "無信号",
             i == activeSrc ? " 使用中" : "");
    drawText(CX + 9, y, buf, age < 5 ? C_GOOD : C_DIM, C_CARD); y += 16;
  }
  snprintf(buf, sizeof(buf), "緯度 %.6f 経度 %.6f", lat, lon);
  drawTextClip(CX + 9, y, buf, CW - 14, C_TEXT, C_CARD); y += 16;
  snprintf(buf, sizeof(buf), "高度 %.1fm 測位%s 使用%d機", alt,
           fixQuality > 0 ? "OK" : "NG", satsUsed);
  drawText(CX + 9, y, buf, C_TEXT, C_CARD); y += 16;
  snprintf(buf, sizeof(buf), "L1S 受信%d件 ヌル%d 不良%d", l1sCount, l1sNull, l1sBad);
  drawText(CX + 9, y, buf, C_TEXT, C_CARD); y += 16;
  if (fwVersion[0]) drawText(CX + 9, y, fwVersion, C_DIM, C_CARD);
  if (statusMsg[0]) drawTextClip(CX, H - 31, statusMsg, CW, C_WARN);
}
static void drawSettings() {
  drawCard(25, 74, C_TEAL, false);
  const char *labels[2] = {"GPS画面の更新間隔", "災危通報の更新間隔"};
  uint32_t vals[2] = {GPS_INTERVALS[gpsIntervalIdx],
                      L1S_INTERVALS[l1sIntervalIdx]};
  char buf[64];
  for (int i = 0; i < 2; i++) {
    int y = 32 + i * 32;
    bool sel = i == settingsSel;
    if (sel) fillRect(CX + 6, y - 3, CW - 12, 24, C_SEL);
    drawText(CX + 12, y, labels[i], sel ? C_TEXT : C_DIM,
             sel ? C_SEL : C_CARD);
    if (vals[i] < 1000)
      snprintf(buf, sizeof(buf), "< %.1f秒 >", vals[i] / 1000.0);
    else
      snprintf(buf, sizeof(buf), "< %lu秒 >", (unsigned long)(vals[i] / 1000));
    drawText(W - textWidth(buf) - 12, y, buf, C_ACCENT,
             sel ? C_SEL : C_CARD);
  }
  drawTextClip(CX, 102, "設定は保存され、次回起動時も有効です", CW, C_DIM);
}
static void drawHelp() {
  fillRect(34, 24, W - 44, 88, C_CARD);
  fillRect(34, 24, 4, 88, C_ACCENT);
  int y = 28;
  drawText(46, y, "キー操作", C_ACCENT, C_CARD); y += 16;
  const char *lines[] = {
    "上下: 選択・スクロール",
    "左右/Tab: 画面切替",
    "Enter: 詳細を開く",
    "Esc/Bksp: 戻る",
    "G: GPS切替 S: 設定 H: 説明",
    "R: 画面反転",
  };
  for (auto *s : lines) { drawText(46, y, s, C_TEXT, C_CARD); y += 14; }
}
static void draw() {
  fillRect(0, 0, W, H, C_BG);
  drawHeader();
  if (detailOpen) {
    drawDetail();
    drawFooter("上下 スクロール / Esc 戻る");
  } else {
    switch (page) {
      case 0: drawL1sList(); break;
      case 1: drawSky(); break;
      case 2: drawBars(); break;
      case 3: drawStatus(); break;
      default: drawSettings(); break;
    }
    if (page == 0) drawFooter("Enter 詳細 / Tab 画面 / H 説明");
    else if (page == 4) drawFooter("上下 項目 / 左右 変更 / Tab 画面");
    else drawFooter("左右・Tab 画面 / G GPS / H 説明");
  }
  if (helpOpen) drawHelp();
  flushDisplay();
}

static void onKey(Key k) {
  if (helpOpen) { helpOpen = false; draw(); return; }
  if (detailOpen) {
    if (k == KEY_UP) detailScroll--;
    else if (k == KEY_DOWN) detailScroll++;
    else if (k == KEY_ESC || k == KEY_BKSP || k == KEY_ENTER) detailOpen = false;
    draw();
    return;
  }
  switch (k) {
    case KEY_UP:
      if (page == 0 && l1sSel > 0) l1sSel--;
      else if (page == 4 && settingsSel > 0) settingsSel--;
      break;
    case KEY_DOWN:
      if (page == 0) l1sSel++;
      else if (page == 4 && settingsSel < 1) settingsSel++;
      break;
    case KEY_LEFT:
      if (page == 4) {
        int &idx = settingsSel == 0 ? gpsIntervalIdx : l1sIntervalIdx;
        if (idx > 0) { idx--; saveSettings(); }
      } else page = (page + 4) % 5;
      break;
    case KEY_RIGHT:
      if (page == 4) {
        int &idx = settingsSel == 0 ? gpsIntervalIdx : l1sIntervalIdx;
        if (idx < 4) { idx++; saveSettings(); }
      } else page = (page + 1) % 5;
      break;
    case KEY_TAB:
      page = (page + 1) % 5;
      break;
    case KEY_S:
      page = 4;
      break;
    case KEY_ENTER:
      if (page == 0 && l1sCount > 0) {
        detailOpen = true;
        detailScroll = 0;
        if (l1sSel < 8) l1sHist[l1sSel].isNew = false;
      }
      break;
    case KEY_ESC:
      page = 0;
      break;
    case KEY_G: {
      srcMode = (srcMode + 1) % 3;
      if (srcMode > 0) activeSrc = srcMode - 1;
      snprintf(statusMsg, sizeof(statusMsg), "GPS接続: %s",
               srcMode == 0 ? "自動" : sources[srcMode - 1].name);
      break;
    }
    case KEY_H:
      helpOpen = true;
      break;
    case KEY_R:
      lcdFlip();
      break;
    default:
      break;  // other keys do nothing (no accidental page change)
  }
  draw();
}

void setup() {
  Serial.begin(115200);
  for (int r = 0; r < H; r++) { rowDirtyMin[r] = W; rowDirtyMax[r] = -1; }
  loadSettings();
  lcdInit();
  kbdInit();
  for (auto &s : sources) {
    s.ser->setRxBufferSize(4096);
    s.ser->begin(115200, SERIAL_8N1, s.rx, s.tx);
  }
  delay(300);
  for (auto &s : sources) sendInit(s);
  draw();
}

void loop() {
  for (auto &s : sources) pollSource(s);

  uint32_t now = millis();
  if (srcMode == 0) {
    if (activeSrc >= 0 && now - sources[activeSrc].lastNmeaMs > 8000) {
      int other = 1 - activeSrc;
      if (now - sources[other].lastNmeaMs < 8000) activeSrc = other;
    }
  }
  static uint32_t lastInitMs = 0;
  bool qzqsmStale = !lastQzqsmMs || now - lastQzqsmMs > 60000;
  // If NMEA is flowing but GSV never arrives, the module is probably
  // still on a GGA+RMC-only sentence selection left by other
  // firmware; re-send init (which re-enables GSV) at most every 30s.
  bool gsvMissing = activeSrc >= 0 && now > 15000 &&
                    (!lastGsvMs || now - lastGsvMs > 20000);
  if ((now - lastInitMs > 60000 && qzqsmStale) ||
      (now - lastInitMs > 30000 && gsvMissing)) {
    for (auto &s : sources) sendInit(s);
    lastInitMs = now;
  }

  kbdPoll(onKey);

  // Redraw pacing from the settings page (defaults: GPS pages 1s,
  // L1S list/detail 5s). New reports and key presses redraw
  // immediately; flushDisplay() skips unchanged frames.
  static uint32_t lastDraw = 0;
  static int lastCount = -1;
  uint32_t interval = (page == 0 || detailOpen)
                          ? L1S_INTERVALS[l1sIntervalIdx]
                          : GPS_INTERVALS[gpsIntervalIdx];
  if (now - lastDraw >= interval || l1sCount != lastCount) {
    lastDraw = now;
    lastCount = l1sCount;
    draw();
  }
  delay(5);
}
