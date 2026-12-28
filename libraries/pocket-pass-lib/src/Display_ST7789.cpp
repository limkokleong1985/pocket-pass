// Display_ST7789.cpp (TFT_eSPI-backed with optional off-screen framebuffer)

#include "Display_ST7789.h"
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <string.h>

static TFT_eSPI tft = TFT_eSPI();
static TFT_eSprite framebuffer = TFT_eSprite(&tft);

static uint16_t g_width  = LCD_WIDTH;
static uint16_t g_height = LCD_HEIGHT;
static uint8_t  g_rot = 0;
static uint8_t  g_text_rot = 0;
static bool     g_has_framebuffer = false;
static bool     g_frame_dirty = false;
static uint16_t g_frame_hold_depth = 0;
static bool     g_transition_pending = false;
// Soft, low-saturation RGB565 palettes intended for small ST7789 displays.
// Order: name, background, foreground, accent, selected background, selected foreground.
static const UIColorPalette kPalettes[] = {
  {"TERMINAL",   0x1126, 0xB7BF, 0x2A69, 0xB7BF, 0x1126}, // deep blue CRT
  {"MONO",       0x2104, 0xDEDB, 0x7BEF, 0xBDF7, 0x2104}, // neutral grayscale
  {"ICE",        0x09AF, 0xE71C, 0x3D7D, 0xB69B, 0x0830}, // cold cyan
  {"AMBER",      0x18C3, 0xFF5D, 0xFDC0, 0xFF3C, 0x18C3}, // amber phosphor
  {"MATRIX",     0x0140, 0x87F0, 0x03E0, 0x6FEA, 0x0140}, // green phosphor
  {"PIPBOY",     0x0120, 0xA7F5, 0x03E0, 0x7FF0, 0x0120}, // fallout pip-boy green
  {"DRACULA",    0x280A, 0xF79F, 0xC47A, 0xD69A, 0x2008}, // violet terminal
  {"SOLARIZED",  0x224A, 0xEEB7, 0x6C95, 0xCDB6, 0x1A08}, // solarized dark
  {"OCEAN",      0x0147, 0xD7FF, 0x2D7F, 0x86FF, 0x012D}, // ocean blue
  {"CYBER",      0x300A, 0xFF7D, 0xF81F, 0xFD9F, 0x2808}, // magenta neon
  {"RED_ALERT",  0x2000, 0xFE79, 0xF800, 0xFD14, 0x1800}, // alert red
  {"PAPER",      0xFF9A, 0x4208, 0xA4E9, 0xEED3, 0x3186}, // warm paper
  {"SEPIA",      0x38E3, 0xF6B7, 0xBC69, 0xD54D, 0x3002}, // sepia print
  {"SAGE",       0x2A69, 0xEF7D, 0x7DF1, 0xBEF7, 0x1A08}, // muted sage
  {"LILAC",      0x39CF, 0xF79F, 0xD63F, 0xE73C, 0x292C}, // lilac CRT
};
static uint8_t g_palette_idx = 0;
const uint16_t extraSpacing = TEXT_EXTRA_SPACING;

uint16_t LCD_Width()  { return g_width; }
uint16_t LCD_Height() { return g_height; }

uint8_t UI_PaletteCount(void) {
  return (uint8_t)(sizeof(kPalettes) / sizeof(kPalettes[0]));
}

const char* UI_PaletteName(uint8_t idx) {
  return kPalettes[idx % UI_PaletteCount()].name;
}

uint8_t UI_GetPalette(void) {
  return g_palette_idx;
}

void UI_SetPalette(uint8_t idx) {
  g_palette_idx = (idx < UI_PaletteCount()) ? idx : 0;
}

const UIColorPalette& UI_GetPaletteDef(void) {
  return kPalettes[g_palette_idx];
}

uint16_t UI_ColorBg(void) { return UI_GetPaletteDef().bg; }
uint16_t UI_ColorFg(void) { return UI_GetPaletteDef().fg; }
uint16_t UI_ColorAccent(void) { return UI_GetPaletteDef().accent; }
uint16_t UI_ColorSelectedBg(void) { return UI_GetPaletteDef().selectedBg; }
uint16_t UI_ColorSelectedFg(void) { return UI_GetPaletteDef().selectedFg; }

static bool uiHasRetroBackdrop() {
  return true;
}

// Blend two RGB565 colours. amountB: 0 = colour A, 255 = colour B.
static uint16_t blend565(uint16_t a, uint16_t b, uint8_t amountB) {
  const uint16_t amountA = (uint16_t)(255U - amountB);
  const uint16_t ar = (a >> 11) & 0x1F;
  const uint16_t ag = (a >> 5)  & 0x3F;
  const uint16_t ab =  a        & 0x1F;
  const uint16_t br = (b >> 11) & 0x1F;
  const uint16_t bg = (b >> 5)  & 0x3F;
  const uint16_t bb =  b        & 0x1F;

  const uint16_t r = (uint16_t)((ar * amountA + br * amountB + 127U) / 255U);
  const uint16_t g = (uint16_t)((ag * amountA + bg * amountB + 127U) / 255U);
  const uint16_t bl = (uint16_t)((ab * amountA + bb * amountB + 127U) / 255U);
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

template <typename TCanvas>
static void fillBackdropRect(TCanvas& canvas, uint16_t x, uint16_t y, uint16_t w, uint16_t h) {
  if (w == 0 || h == 0) return;

  const uint16_t bg = UI_ColorBg();
  // Keep the CRT texture close to the background. Using accent directly creates
  // harsh stripes and substantially reduces text readability.
  const uint16_t scanline = blend565(bg, UI_ColorAccent(), 18); // ~7% accent
  const uint16_t grain    = blend565(bg, UI_ColorAccent(), 30); // ~12% accent

  canvas.fillRect(x, y, w, h, bg);

  // Sparse, faint scanlines rather than a strong line every few pixels.
  const uint32_t bottom = (uint32_t)y + h;
  const uint32_t right = (uint32_t)x + w;
  for (uint32_t yy = y + 3U; yy < bottom; yy += 8U) {
    canvas.drawFastHLine(x, (uint16_t)yy, w, scanline);
  }

  // Very light deterministic phosphor/grain dots.
  for (uint32_t yy = y + 5U; yy < bottom; yy += 17U) {
    const uint16_t px = (uint16_t)(x + ((yy * 11U + x * 3U) % w));
    if ((uint32_t)px < right) canvas.drawPixel(px, (uint16_t)yy, grain);
  }
}

template <typename TCanvas>
static void drawRetroBackdrop(TCanvas& canvas, uint16_t w, uint16_t h) {
  fillBackdropRect(canvas, 0, 0, w, h);
}

static void markFrameDirty() {
  g_frame_dirty = true;
}

static void destroyFramebuffer() {
  if (!g_has_framebuffer) return;
  framebuffer.deleteSprite();
  g_has_framebuffer = false;
}

static void ensureFramebuffer() {
  destroyFramebuffer();

  framebuffer.setColorDepth(16);
  framebuffer.setSwapBytes(false);
  g_has_framebuffer = framebuffer.createSprite(g_width, g_height) != nullptr;
  if (g_has_framebuffer) {
    if (uiHasRetroBackdrop()) drawRetroBackdrop(framebuffer, g_width, g_height);
    else framebuffer.fillSprite(UI_ColorBg());
    markFrameDirty();
  }
}

template <typename TCanvas>
static void configureTextCanvas(TCanvas& canvas,
                                uint16_t color,
                                uint16_t bg,
                                uint8_t size) {
  canvas.setTextFont(1);
  canvas.setTextSize(size);
  // Normal text over the retro backdrop must be transparent. Otherwise
  // TFT_eSPI paints a solid rectangle behind every glyph.
  if (uiHasRetroBackdrop() && bg == UI_ColorBg()) canvas.setTextColor(color);
  else canvas.setTextColor(color, bg);
  canvas.setTextDatum(TL_DATUM);
}

template <typename TCanvas>
static void drawCharImpl(TCanvas& canvas,
                         uint16_t x,
                         uint16_t y,
                         char c,
                         uint16_t color,
                         uint16_t bg,
                         uint8_t size) {
  configureTextCanvas(canvas, color, bg, size);
  char buf[2] = {c, 0};
  canvas.drawString(buf, x, y);
}

template <typename TCanvas>
static void drawStringImpl(TCanvas& canvas,
                           uint16_t x,
                           uint16_t y,
                           const char* str,
                           uint16_t color,
                           uint16_t bg,
                           uint8_t size) {
  configureTextCanvas(canvas, color, bg, size);
  canvas.drawString(str, x, y);
}

template <typename TCanvas>
static void measureTextSingleLineImpl(TCanvas& canvas,
                                      const char* str,
                                      uint8_t size,
                                      uint16_t& w,
                                      uint16_t& h) {
  if (!str || !*str) {
    w = 0;
    h = (uint16_t)(size * 8);
    return;
  }
  canvas.setTextFont(1);
  canvas.setTextSize(size);
  w = (uint16_t)canvas.textWidth(str);
  h = (uint16_t)canvas.fontHeight();
}

template <typename TCanvas>
static void drawStringWithPaddingImpl(TCanvas& canvas,
                                      uint16_t x,
                                      uint16_t y,
                                      const char* str,
                                      uint16_t fgColor,
                                      uint16_t bgColor,
                                      uint8_t size,
                                      uint16_t padX,
                                      uint16_t padY) {
  canvas.setTextFont(1);
  canvas.setTextSize(size);

  uint16_t textW = (uint16_t)canvas.textWidth(str);
  uint16_t textH = (uint16_t)canvas.fontHeight();

  uint16_t boxX = (x > padX) ? (uint16_t)(x - padX) : 0;
  uint16_t boxY = (y > padY) ? (uint16_t)(y - padY) : 0;
  uint16_t boxW = (uint16_t)(textW + 2 * padX);
  uint16_t boxH = (uint16_t)(textH + 2 * padY);
  if (uiHasRetroBackdrop() && bgColor == UI_ColorBg()) fillBackdropRect(canvas, boxX, boxY, boxW, boxH);
  else canvas.fillRect(boxX, boxY, boxW, boxH, bgColor);

  // The area was already restored above. Draw transparently when it is the
  // normal retro background so the scanlines remain visible around glyphs.
  if (uiHasRetroBackdrop() && bgColor == UI_ColorBg()) canvas.setTextColor(fgColor);
  else canvas.setTextColor(fgColor, bgColor);
  canvas.setTextDatum(TL_DATUM);
  canvas.drawString(str, x, y);
}

template <typename TCanvas>
static void drawStringWrapWidthImpl(TCanvas& canvas,
                                    uint16_t x,
                                    uint16_t y,
                                    const char* str,
                                    uint16_t color,
                                    uint16_t bg,
                                    uint8_t size,
                                    uint16_t maxWidthPx) {
  if (!str || !*str || maxWidthPx == 0) return;

  configureTextCanvas(canvas, color, bg, size);

  const uint16_t baseLineH = (uint16_t)canvas.fontHeight();
  const uint16_t lineH = (uint16_t)(baseLineH + 6);

  char lineBuf[256];
  uint16_t lineLen = 0;
  uint16_t lineW = 0;

  auto flush_line = [&]() {
    if (lineLen == 0) return;
    lineBuf[lineLen] = '\0';
    canvas.drawString(lineBuf, x, y);
    y = (uint16_t)(y + lineH);
    lineLen = 0;
    lineW = 0;
  };

  auto charWidth = [&](char c) -> int16_t {
    char tmp[2] = { c, 0 };
    return (int16_t)canvas.textWidth(tmp);
  };

  auto wordWidth = [&](const char* start, const char* end) -> int16_t {
    int16_t w = 0;
    for (const char* p = start; p < end; ++p) w += charWidth(*p);
    return w;
  };

  const char* p = str;
  while (*p) {
    if (*p == '\n') {
      flush_line();
      ++p;
      continue;
    }

    if (lineLen == 0) {
      while (*p == ' ') ++p;
      if (!*p) break;
      if (*p == '\n') { ++p; continue; }
    }

    const char* tokenStart = p;
    bool isSpaceToken = false;
    if (*p == ' ') {
      while (*p == ' ') ++p;
      isSpaceToken = true;
    } else {
      while (*p && *p != ' ' && *p != '\n') ++p;
    }
    const char* tokenEnd = p;

    int16_t tokenW = isSpaceToken ? charWidth(' ') : wordWidth(tokenStart, tokenEnd);
    if (isSpaceToken && lineLen == 0) continue;

    if (lineW + tokenW <= (int)maxWidthPx || lineLen == 0) {
      if (!isSpaceToken) {
        for (const char* q = tokenStart; q < tokenEnd; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            if (lineLen < sizeof(lineBuf) - 1) {
              lineBuf[lineLen++] = *q;
              lineW = (uint16_t)cw;
            }
          }
        }
      } else {
        int16_t sw = charWidth(' ');
        if (lineLen > 0 && lineW + sw > (int)maxWidthPx) {
          flush_line();
        } else if (sw > (int)maxWidthPx && lineLen > 0) {
          flush_line();
        } else if (lineLen < sizeof(lineBuf) - 1) {
          lineBuf[lineLen++] = ' ';
          lineW = (uint16_t)(lineW + sw);
        } else {
          flush_line();
        }
      }
    } else {
      flush_line();
      if (!isSpaceToken) {
        for (const char* q = tokenStart; q < tokenEnd; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            if (lineLen < sizeof(lineBuf) - 1) {
              lineBuf[lineLen++] = *q;
              lineW = (uint16_t)cw;
            }
          }
        }
      }
    }
  }

  if (lineLen > 0) flush_line();
}

template <typename TCanvas>
static void drawStringWrapWidthScrolledImpl(TCanvas& canvas,
                                            uint16_t x,
                                            uint16_t y,
                                            const char* str,
                                            uint16_t color,
                                            uint16_t bg,
                                            uint8_t size,
                                            uint16_t maxWidthPx,
                                            uint16_t maxHeightPx,
                                            uint16_t scrollPosY) {
  if (!str || !*str || maxWidthPx == 0 || maxHeightPx == 0) return;

  configureTextCanvas(canvas, color, bg, size);

  const uint16_t baseLineH = (uint16_t)canvas.fontHeight();
  const uint16_t lineH = (uint16_t)(baseLineH + 6);
  const int32_t viewTop = (int32_t)scrollPosY;
  const int32_t viewBot = (int32_t)scrollPosY + (int32_t)maxHeightPx;

  char lineBuf[256];
  uint16_t lineLen = 0;
  uint16_t lineW = 0;
  int32_t layoutY = 0;

  auto charWidth = [&](char c) -> int16_t {
    char tmp[2] = { c, 0 };
    return (int16_t)canvas.textWidth(tmp);
  };
  auto wordWidth = [&](const char* start, const char* end) -> int16_t {
    int16_t w = 0;
    for (const char* p = start; p < end; ++p) w += charWidth(*p);
    return w;
  };
  auto draw_if_visible = [&](const char* textLine, int32_t lineBaselineY) {
    int32_t top = lineBaselineY;
    int32_t bot = lineBaselineY + (int32_t)lineH;
    if (bot <= viewTop || top >= viewBot) return;
    int16_t screenY = (int16_t)(y + (lineBaselineY - (int32_t)scrollPosY));
    canvas.drawString(textLine, x, screenY);
  };
  auto flush_line = [&]() {
    if (lineLen == 0) {
      layoutY += lineH;
      return;
    }
    lineBuf[lineLen] = '\0';
    draw_if_visible(lineBuf, layoutY);
    layoutY += lineH;
    lineLen = 0;
    lineW = 0;
  };

  const char* p = str;
  while (*p) {
    if (layoutY > viewBot) break;

    if (*p == '\n') {
      flush_line();
      ++p;
      continue;
    }

    if (lineLen == 0) {
      while (*p == ' ') ++p;
      if (!*p) break;
      if (*p == '\n') { ++p; continue; }
    }

    const char* tokenStart = p;
    bool isSpaceToken = false;
    if (*p == ' ') {
      while (*p == ' ') ++p;
      isSpaceToken = true;
    } else {
      while (*p && *p != ' ' && *p != '\n') ++p;
    }
    const char* tokenEnd = p;

    int16_t tokenW = isSpaceToken ? charWidth(' ') : wordWidth(tokenStart, tokenEnd);
    if (isSpaceToken && lineLen == 0) continue;

    if (lineW + tokenW <= (int)maxWidthPx || lineLen == 0) {
      if (!isSpaceToken) {
        for (const char* q = tokenStart; q < tokenEnd; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            if (lineLen < sizeof(lineBuf) - 1) {
              lineBuf[lineLen++] = *q;
              lineW = (uint16_t)cw;
            }
          }
        }
      } else {
        int16_t sw = charWidth(' ');
        if (lineLen > 0 && lineW + sw > (int)maxWidthPx) {
          flush_line();
        } else if (sw > (int)maxWidthPx && lineLen > 0) {
          flush_line();
        } else if (lineLen < sizeof(lineBuf) - 1) {
          lineBuf[lineLen++] = ' ';
          lineW = (uint16_t)(lineW + sw);
        } else {
          flush_line();
        }
      }
    } else {
      flush_line();
      if (!isSpaceToken) {
        for (const char* q = tokenStart; q < tokenEnd; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            if (lineLen < sizeof(lineBuf) - 1) {
              lineBuf[lineLen++] = *q;
              lineW = (uint16_t)cw;
            }
          }
        }
      }
    }
  }

  if (lineLen > 0) flush_line();
}

template <typename TCanvas>
static void measureWrappedTextHeightAndLines_Impl(TCanvas& canvas,
                                                  const char* str,
                                                  uint8_t size,
                                                  uint16_t maxWidthPx,
                                                  uint16_t& outTotalH,
                                                  uint16_t& outNumLines) {
  outTotalH = 0;
  outNumLines = 0;
  if (!str || !*str || maxWidthPx == 0) return;

  canvas.setTextFont(1);
  canvas.setTextSize(size);

  const uint16_t baseLineH = (uint16_t)canvas.fontHeight();
  const uint16_t lineH = (uint16_t)(baseLineH + extraSpacing);

  char lineBuf[256];
  uint16_t lineLen = 0;
  uint16_t lineW = 0;

  auto charWidth = [&](char c) -> int16_t {
    char tmp[2] = { c, 0 };
    return (int16_t)canvas.textWidth(tmp);
  };
  auto wordWidth = [&](const char* s, const char* e) -> int16_t {
    int16_t w = 0;
    for (const char* p = s; p < e; ++p) w += charWidth(*p);
    return w;
  };
  auto flush_line = [&]() {
    outTotalH = (uint16_t)(outTotalH + lineH);
    outNumLines = (uint16_t)(outNumLines + 1);
    lineLen = 0;
    lineW = 0;
  };

  const char* p = str;
  while (*p) {
    if (*p == '\n') { flush_line(); ++p; continue; }
    if (lineLen == 0) {
      while (*p == ' ') ++p;
      if (!*p) break;
      if (*p == '\n') { ++p; continue; }
    }

    const char* s = p;
    bool spaceTok = false;
    if (*p == ' ') { while (*p == ' ') ++p; spaceTok = true; }
    else { while (*p && *p != ' ' && *p != '\n') ++p; }
    const char* e = p;

    int16_t tokW = spaceTok ? charWidth(' ') : wordWidth(s, e);
    if (spaceTok && lineLen == 0) continue;

    if (lineW + tokW <= (int)maxWidthPx || lineLen == 0) {
      if (!spaceTok) {
        for (const char* q = s; q < e; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)cw;
          }
        }
      } else {
        int16_t sw = charWidth(' ');
        if (lineLen > 0 && lineW + sw > (int)maxWidthPx) {
          flush_line();
        } else if (lineLen < sizeof(lineBuf) - 1) {
          lineBuf[lineLen++] = ' ';
          lineW = (uint16_t)(lineW + sw);
        } else {
          flush_line();
        }
      }
    } else {
      flush_line();
      if (!spaceTok) {
        for (const char* q = s; q < e; ++q) {
          int16_t cw = charWidth(*q);
          if (lineW + cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (cw > (int)maxWidthPx && lineLen > 0) flush_line();
          if (lineLen < sizeof(lineBuf) - 1) {
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)(lineW + cw);
          } else {
            flush_line();
            lineBuf[lineLen++] = *q;
            lineW = (uint16_t)cw;
          }
        }
      }
    }
  }

  if (lineLen > 0) flush_line();
}

template <typename TCanvas>
static void drawStringWrapWidthScrolledTailAwareImpl(TCanvas& canvas,
                                                     uint16_t x,
                                                     uint16_t y,
                                                     const char* str,
                                                     uint16_t color,
                                                     uint16_t bg,
                                                     uint8_t size,
                                                     uint16_t maxWidthPx,
                                                     uint16_t maxHeightPx,
                                                     uint16_t& ioScrollPosY,
                                                     uint8_t visibleLines) {
  if (!str || !*str || maxWidthPx == 0 || maxHeightPx == 0) return;

  uint16_t totalH = 0;
  uint16_t numLines = 0;
  measureWrappedTextHeightAndLines_Impl(canvas, str, size, maxWidthPx, totalH, numLines);

  uint16_t baseLineH = (uint16_t)(8u * size);
  uint16_t lineH = (uint16_t)(baseLineH + extraSpacing);

  int32_t viewH = (int32_t)maxHeightPx;
  int32_t maxScroll = (int32_t)totalH - viewH;
  if (maxScroll < 0) maxScroll = 0;

  int32_t desiredScroll = (int32_t)ioScrollPosY;
  if (visibleLines > 0) {
    uint16_t topLine = 0;
    if (numLines > visibleLines) topLine = (uint16_t)(numLines - visibleLines);
    desiredScroll = (int32_t)topLine * (int32_t)lineH;
    if (desiredScroll > maxScroll) desiredScroll = maxScroll;
    if (desiredScroll < 0) desiredScroll = 0;
  }
  ioScrollPosY = (uint16_t)desiredScroll;

  drawStringWrapWidthScrolledImpl(canvas, x, y, str, color, bg, size, maxWidthPx, maxHeightPx, ioScrollPosY);
}

void LCD_WriteCommand(uint8_t) {}
void LCD_WriteData(uint8_t) {}
void LCD_WriteData_Word(uint16_t) {}
void LCD_addWindow(uint16_t, uint16_t, uint16_t, uint16_t, uint16_t*) {}

void LCD_Reset(void) {}

void LCD_SetOrientation(uint8_t rot) {
  g_rot = (rot & 3);
  tft.setRotation(g_rot);
  if (g_rot == 0 || g_rot == 2) {
    g_width = LCD_WIDTH;
    g_height = LCD_HEIGHT;
  } else {
    g_width = LCD_HEIGHT;
    g_height = LCD_WIDTH;
  }
  setTextRotation(g_rot);
  ensureFramebuffer();
}

void setTextRotation(uint8_t rot) { g_text_rot = (rot & 3); }
uint8_t getTextRotation() { return g_text_rot; }

void LCD_Init(void) {
  Backlight_Init();

  tft.init();
#ifdef ENABLE_TFT_DMA
  tft.initDMA();
#endif

  tft.setTextFont(1);
  tft.setTextSize(1);
  tft.setSwapBytes(false);

  LCD_SetOrientation(ORIENT_PORTRAIT);
  tft.invertDisplay(true);
  tft.fillScreen(UI_ColorBg());
}

void LCD_BeginFrame(void) {
  ++g_frame_hold_depth;
}

void LCD_EndFrame(void) {
  if (g_frame_hold_depth == 0) {
    LCD_Present();
    return;
  }
  --g_frame_hold_depth;
  if (g_frame_hold_depth == 0) {
    LCD_Present();
  }
}

static bool uiUseCrtWarpPresent();
static void pushCrtWarpRows(uint16_t y, uint16_t h);

static void pushTransitionRows(uint16_t y, uint16_t h) {
  if (!g_has_framebuffer || h == 0 || y >= g_height) return;
  if ((uint32_t)y + h > g_height) h = (uint16_t)(g_height - y);
  if (uiUseCrtWarpPresent()) {
    pushCrtWarpRows(y, h);
    return;
  }

  uint16_t* pixels = (uint16_t*)framebuffer.getPointer();
  if (!pixels) return;
  tft.pushImage(0, y, g_width, h, pixels + ((uint32_t)y * g_width));
}

static bool uiUseCrtWarpPresent() {
  const char* name = UI_PaletteName(UI_GetPalette());
  return strcmp(name, "PIPBOY") == 0;
}

static uint16_t crtCurveInsetForY(uint16_t y, uint16_t h) {
  const int32_t center = (int32_t)h / 2;
  const int32_t dy = abs((int32_t)y - center);
  const int32_t maxInset = 13;
  return (uint16_t)((dy * dy * maxInset) / ((int32_t)center * center));
}

static uint16_t pushImageColor565(uint16_t color) {
  return (uint16_t)((color << 8) | (color >> 8));
}

static uint16_t sampleCrtVirtualPixel(uint16_t x, uint16_t y, const uint16_t* pixels) {
  const uint16_t bg = pushImageColor565(UI_ColorBg());
  const uint16_t frame = pushImageColor565(UI_ColorFg());
  const uint16_t inner = pushImageColor565(blend565(UI_ColorBg(), UI_ColorFg(), 72));
  const uint16_t frameT = 4;
  const uint16_t contentInsetX = 11;
  const uint16_t contentInsetY = 11;

  // The frame is part of the virtual source image, so it is curved by the warp.
  if (x < frameT || x >= (uint16_t)(g_width - frameT) ||
      y < frameT || y >= (uint16_t)(g_height - frameT)) {
    return frame;
  }

  if (x == contentInsetX - 1U || x == (uint16_t)(g_width - contentInsetX) ||
      y == contentInsetY - 1U || y == (uint16_t)(g_height - contentInsetY)) {
    return inner;
  }

  if (x < contentInsetX || x >= (uint16_t)(g_width - contentInsetX) ||
      y < contentInsetY || y >= (uint16_t)(g_height - contentInsetY)) {
    return bg;
  }

  const uint16_t contentW = (uint16_t)(g_width - contentInsetX * 2U);
  const uint16_t contentH = (uint16_t)(g_height - contentInsetY * 2U);
  uint16_t srcX = (uint16_t)((((uint32_t)x - contentInsetX) * g_width + (contentW / 2U)) / contentW);
  uint16_t srcY = (uint16_t)((((uint32_t)y - contentInsetY) * g_height + (contentH / 2U)) / contentH);
  if (srcX >= g_width) srcX = (uint16_t)(g_width - 1U);
  if (srcY >= g_height) srcY = (uint16_t)(g_height - 1U);

  return pixels[(uint32_t)srcY * g_width + srcX];
}

static void buildCrtWarpRow(uint16_t y, const uint16_t* pixels, uint16_t* rowBuf) {
  const uint16_t bg = pushImageColor565(UI_ColorBg());
  const int32_t centerX = (int32_t)g_width / 2;
  const uint16_t curveInset = crtCurveInsetForY(y, g_height);
  const uint16_t inset = curveInset;
  const uint16_t activeW = g_width > inset * 2U ? (uint16_t)(g_width - inset * 2U) : 0U;

  for (uint16_t x = 0; x < g_width; ++x) {
    if (activeW == 0 || x < inset || x >= (uint16_t)(g_width - inset)) {
      rowBuf[x] = bg;
      continue;
    }

    // Map the curved output row back into the virtual pre-warp image.
    const int32_t localX = (int32_t)(x - inset);
    int32_t srcX = ((localX * (int32_t)g_width) + (activeW / 2)) / activeW;
    if (srcX < 0) srcX = 0;
    if (srcX >= (int32_t)g_width) srcX = (int32_t)g_width - 1;

    // Very small horizontal barrel component: stronger near left/right edges,
    // zero near the center. Kept conservative for readability.
    const int32_t dx = srcX - centerX;
    const int32_t bend = (dx * abs(dx) * (int32_t)curveInset) / ((int32_t)centerX * (int32_t)centerX * 3L);
    srcX += bend;
    if (srcX < 0) srcX = 0;
    if (srcX >= (int32_t)g_width) srcX = (int32_t)g_width - 1;

    rowBuf[x] = sampleCrtVirtualPixel((uint16_t)srcX, y, pixels);
  }
}

static void pushCrtWarpRows(uint16_t y, uint16_t h) {
  if (!g_has_framebuffer || h == 0 || y >= g_height) return;
  if ((uint32_t)y + h > g_height) h = (uint16_t)(g_height - y);
  const uint16_t* pixels = (const uint16_t*)framebuffer.getPointer();
  if (!pixels) return;

  static uint16_t rowBuf[LCD_HEIGHT > LCD_WIDTH ? LCD_HEIGHT : LCD_WIDTH];
  const uint16_t endY = (uint16_t)(y + h);
  for (uint16_t row = y; row < endY; ++row) {
    buildCrtWarpRow(row, pixels, rowBuf);
    tft.pushImage(0, row, g_width, 1, rowBuf);
  }
}

static void presentFramebuffer() {
  if (!g_has_framebuffer) return;
  if (!uiUseCrtWarpPresent()) {
    framebuffer.pushSprite(0, 0);
    return;
  }

  tft.startWrite();
  pushCrtWarpRows(0, g_height);
  tft.endWrite();
}

static void runCrtTransition() {
  const uint16_t bg = UI_ColorBg();
  const uint16_t lineColor = UI_ColorFg();
  const uint16_t center = g_height / 2U;
  const uint8_t steps = 20;
  const uint8_t frameDelayMs = 1;
  const uint16_t lineH = 5;
  const uint16_t expandLineH = (uint16_t)(lineH + 2U);

  uint16_t previousCover = 0;
  for (uint8_t step = 1; step <= steps; ++step) {
    const uint16_t cover = (uint16_t)(((uint32_t)center * step) / steps);
    const uint16_t stripH = (uint16_t)(cover - previousCover);

    tft.startWrite();
    if (stripH > 0) {
      // Cover only the newly collapsed strips. This keeps both phases similar in cost.
      tft.fillRect(0, (uint16_t)(previousCover), g_width, stripH, bg);
      tft.fillRect(0, (uint16_t)(g_height - cover), g_width, stripH, bg);
    }

    const uint16_t topEdge = (uint16_t)min((uint32_t)g_height - lineH, (uint32_t)cover);
    const uint16_t bottomEdge = cover + lineH < g_height
        ? (uint16_t)(g_height - cover - lineH)
        : 0;
    tft.fillRect(0, topEdge, g_width, lineH, lineColor);
    tft.fillRect(0, bottomEdge, g_width, lineH, lineColor);
    tft.endWrite();

    previousCover = cover;
    delay(frameDelayMs);
  }

  tft.startWrite();
  tft.fillScreen(bg);
  const uint16_t lineY = center >= expandLineH / 2U ? (uint16_t)(center - (expandLineH / 2U)) : 0;
  tft.fillRect(0, lineY, g_width, expandLineH, lineColor);
  tft.endWrite();
  delay(35);

  uint16_t previousHalf = 0;
  uint16_t previousTopEdge = lineY;
  uint16_t previousBottomEdge = lineY;
  for (uint8_t step = 1; step <= steps; ++step) {
    const uint16_t half = (uint16_t)(((uint32_t)center * step) / steps);
    const uint16_t topEdge = center > half
        ? (uint16_t)((center - half) > 1U ? (center - half - 1U) : 0U)
        : 0;
    const uint16_t bottomEdge = (uint16_t)min(
        (uint32_t)g_height - expandLineH,
        (uint32_t)center + half - (expandLineH - 1U));

    tft.startWrite();
    if (topEdge < (uint16_t)(previousTopEdge + expandLineH)) {
      const uint16_t topRestoreH = (uint16_t)(previousTopEdge + expandLineH - topEdge);
      pushTransitionRows(topEdge, topRestoreH);
    }
    if (bottomEdge > previousBottomEdge) {
      const uint16_t bottomRestoreH = (uint16_t)(bottomEdge + expandLineH - previousBottomEdge);
      pushTransitionRows(previousBottomEdge, bottomRestoreH);
    }

    tft.fillRect(0, topEdge, g_width, expandLineH, lineColor);
    tft.fillRect(0, bottomEdge, g_width, expandLineH, lineColor);
    tft.endWrite();

    previousHalf = half;
    previousTopEdge = topEdge;
    previousBottomEdge = bottomEdge;
    delay(frameDelayMs);
  }
  presentFramebuffer();
}

static void runMonoTransition() {
  const uint16_t bg = UI_ColorBg();
  const uint16_t fg = UI_ColorFg();
  const uint16_t cursor = UI_ColorSelectedBg();
  const uint16_t blockW = 24;
  const uint16_t blockH = 16;
  const uint16_t cols = (uint16_t)((g_width + blockW - 1U) / blockW);

  tft.startWrite();
  tft.fillScreen(bg);
  tft.endWrite();

  for (uint16_t y = 0; y < g_height; y = (uint16_t)(y + blockH)) {
    const uint16_t h = (uint16_t)min((uint32_t)blockH, (uint32_t)g_height - y);
    const uint16_t rowIndex = (uint16_t)(y / blockH);

    for (uint16_t colStep = 0; colStep < cols; ++colStep) {
      const uint16_t col = (rowIndex & 1U) ? (uint16_t)(cols - 1U - colStep) : colStep;
      const uint16_t x = (uint16_t)(col * blockW);
      if (x >= g_width) continue;
      const uint16_t w = (uint16_t)min((uint32_t)blockW, (uint32_t)g_width - x);

      tft.startWrite();
      tft.fillRect(x, y, w, h, fg);
      if (w > 4U && h > 4U) {
        tft.fillRect((uint16_t)(x + 2U), (uint16_t)(y + 2U), (uint16_t)(w - 4U), (uint16_t)(h - 4U), cursor);
      }
      tft.endWrite();
      delay(2);

      tft.startWrite();
      if (g_has_framebuffer) {
        const uint16_t* pixels = (const uint16_t*)framebuffer.getPointer();
        if (pixels) {
          for (uint16_t row = 0; row < h; ++row) {
            tft.pushImage(x, (uint16_t)(y + row), w, 1, pixels + ((uint32_t)(y + row) * g_width) + x);
          }
        }
      }
      tft.endWrite();
    }
  }

  presentFramebuffer();
}

static void runTerminalTransition() {
  const uint16_t bg = UI_ColorBg();
  const uint16_t fg = UI_ColorFg();
  const uint16_t accent = UI_ColorAccent();
  const uint16_t rowH = 8;
  const uint16_t cursorH = 3;
  uint16_t previousReveal = 0;

  tft.startWrite();
  tft.fillScreen(bg);
  tft.endWrite();

  for (uint16_t y = 0; y < g_height; y = (uint16_t)(y + rowH)) {
    const uint16_t revealH = (uint16_t)min((uint32_t)rowH, (uint32_t)g_height - y);

    tft.startWrite();
    pushTransitionRows(y, revealH);

    const uint16_t cursorY = (uint16_t)min((uint32_t)g_height - cursorH, (uint32_t)y + revealH);
    const uint16_t cursorColor = ((y / rowH) & 1U) ? accent : fg;
    tft.fillRect(0, cursorY, g_width, cursorH, cursorColor);
    tft.endWrite();

    delay(1);

    tft.startWrite();
    const uint16_t restoreStart = previousReveal;
    const uint16_t restoreEnd = (uint16_t)min((uint32_t)g_height, (uint32_t)cursorY + cursorH);
    if (restoreEnd > restoreStart) {
      pushTransitionRows(restoreStart, (uint16_t)(restoreEnd - restoreStart));
    }
    tft.endWrite();

    previousReveal = (uint16_t)(y + revealH);
  }

  presentFramebuffer();
}

static uint32_t matrixNoise(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352dUL;
  x ^= x >> 15;
  x *= 0x846ca68bUL;
  x ^= x >> 16;
  return x;
}

static void runMatrixTransition() {
  const uint16_t bg = UI_ColorBg();
  const uint16_t fg = UI_ColorFg();
  const uint16_t headColor = UI_ColorSelectedBg();
  static const char glyphs[] = "0123456789ABCDEF#%+*?@";
  const uint8_t glyphCount = (uint8_t)(sizeof(glyphs) - 1U);
  const uint16_t colStep = 12;
  const uint16_t rowStep = 12;
  const uint8_t frames = 15;
  const uint8_t revealStartFrame = 10;
  static uint32_t transitionCounter = 0;
  const uint32_t transitionSeed = matrixNoise(micros() ^ (++transitionCounter * 0x9e3779b9UL));

  uint16_t previousReveal = 0;
  for (uint8_t frame = 0; frame < frames; ++frame) {
    uint16_t reveal = 0;
    if (frame >= revealStartFrame) {
      const uint8_t revealFrame = (uint8_t)(frame - revealStartFrame + 1U);
      const uint8_t revealFrames = (uint8_t)(frames - revealStartFrame);
      reveal = (uint16_t)(((uint32_t)g_height * revealFrame) / revealFrames);
    }

    tft.startWrite();
    if (reveal > previousReveal) {
      pushTransitionRows(previousReveal, (uint16_t)(reveal - previousReveal));
      previousReveal = reveal;
    }

    tft.setTextFont(1);
    tft.setTextSize(1);
    tft.setTextDatum(TL_DATUM);
    for (uint16_t x = 4; x < g_width; x = (uint16_t)(x + colStep)) {
      const uint16_t col = (uint16_t)(x / colStep);
      const uint32_t colNoise = matrixNoise(transitionSeed ^ (uint32_t)col * 0x45d9f3bUL);
      const uint8_t blockRows = (uint8_t)(2U + (matrixNoise(colNoise ^ frame * 0x27d4eb2dUL) % 12U));
      const uint8_t speed = (uint8_t)(18U + (matrixNoise(colNoise ^ 0x6c8e9cf5UL) % 18U));
      const int16_t startOffset = (int16_t)(12U + (matrixNoise(colNoise ^ 0xa24baed5UL) % 112U));
      const int16_t head = (int16_t)(frame * speed) - startOffset;
      const uint16_t bandX = x > 1U ? (uint16_t)(x - 1U) : 0U;
      const uint16_t bandW = (uint16_t)min((uint32_t)colStep, (uint32_t)g_width - bandX);

      for (uint8_t row = 0; row < blockRows; ++row) {
        const int16_t y = (int16_t)(head - (int16_t)(row * rowStep));
        if (y < (int16_t)reveal || y > (int16_t)g_height - 8) continue;

        const uint32_t cellNoise = matrixNoise(colNoise ^ (uint32_t)frame * 0x165667b1UL ^ (uint32_t)row * 0xd3a2646cUL);
        if (row > 0 && (cellNoise % 5U) == 0U) continue;

        const uint8_t glyphIdx = (uint8_t)(matrixNoise(cellNoise ^ 0x7f4a7c15UL) % glyphCount);
        const uint16_t color = (row == 0) ? headColor : fg;
        const uint16_t cellY = (uint16_t)y;
        const uint16_t cellH = (uint16_t)min((uint32_t)rowStep, (uint32_t)g_height - cellY);
        char c[2] = { glyphs[glyphIdx], 0 };

        tft.fillRect(bandX, cellY, bandW, cellH, bg);
        tft.setTextColor(color, bg);
        tft.drawString(c, x, cellY);
      }
    }
    tft.endWrite();
    delay(0);
  }

  if (previousReveal < g_height) {
    pushTransitionRows(previousReveal, (uint16_t)(g_height - previousReveal));
  }
  presentFramebuffer();
}

static void runPaletteTransition() {
  const char* paletteName = UI_PaletteName(UI_GetPalette());
  if (strcmp(paletteName, "MATRIX") == 0) {
    runMatrixTransition();
    return;
  }
  if (strcmp(paletteName, "TERMINAL") == 0) {
    runTerminalTransition();
    return;
  }
  if (strcmp(paletteName, "MONO") == 0) {
    runMonoTransition();
    return;
  }

  runCrtTransition();
}

void LCD_BeginTransition(void) {
  if (!g_has_framebuffer || g_transition_pending) return;
  g_transition_pending = true;
}

void LCD_EndTransition(void) {
  if (!g_transition_pending) {
    LCD_Present();
    return;
  }

  g_transition_pending = false;
  if (g_has_framebuffer && g_frame_dirty) runPaletteTransition();
  g_frame_dirty = false;
}

void LCD_Present(void) {
  if (g_transition_pending || g_frame_hold_depth > 0 || !g_frame_dirty) return;
  if (g_has_framebuffer) presentFramebuffer();
  g_frame_dirty = false;
}

void LCD_SetCursor(uint16_t Xstart, uint16_t Ystart, uint16_t Xend, uint16_t Yend) {
  if (Xend >= g_width) Xend = g_width - 1;
  if (Yend >= g_height) Yend = g_height - 1;
  if (!g_has_framebuffer) {
    tft.setWindow(Xstart, Ystart, Xend, Yend);
  }
}

void LCD_Clear(uint16_t color) {
  const bool useBackdrop = uiHasRetroBackdrop() && color == UI_ColorBg();
  if (g_has_framebuffer) {
    if (useBackdrop) drawRetroBackdrop(framebuffer, g_width, g_height);
    else framebuffer.fillSprite(color);
  } else {
    if (useBackdrop) drawRetroBackdrop(tft, g_width, g_height);
    else tft.fillScreen(color);
  }
  markFrameDirty();
}

void LCD_DrawPixel(uint16_t x, uint16_t y, uint16_t color) {
  if (x >= g_width || y >= g_height) return;
  if (g_has_framebuffer) framebuffer.drawPixel(x, y, color);
  else tft.drawPixel(x, y, color);
  markFrameDirty();
}

void LCD_FillRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
  if (w == 0 || h == 0) return;
  if (x >= g_width || y >= g_height) return;
  if (x + w > g_width) w = g_width - x;
  if (y + h > g_height) h = g_height - y;
  const bool useBackdrop = uiHasRetroBackdrop() && color == UI_ColorBg();
  if (g_has_framebuffer) {
    if (useBackdrop) fillBackdropRect(framebuffer, x, y, w, h);
    else framebuffer.fillRect(x, y, w, h, color);
  } else {
    if (useBackdrop) fillBackdropRect(tft, x, y, w, h);
    else tft.fillRect(x, y, w, h, color);
  }
  markFrameDirty();
}

static uint8_t g_backlight_percent = 100;

void Backlight_Init(void) {
  pinMode(EXAMPLE_PIN_NUM_BK_LIGHT, OUTPUT);
  digitalWrite(EXAMPLE_PIN_NUM_BK_LIGHT, HIGH);
  g_backlight_percent = 100;
}

void Set_Backlight(uint8_t Light) {
  g_backlight_percent = Light;
  if (Light == 0) digitalWrite(EXAMPLE_PIN_NUM_BK_LIGHT, LOW);
  else digitalWrite(EXAMPLE_PIN_NUM_BK_LIGHT, HIGH);
}

void LCD_DrawLine(int16_t x0, int16_t y0, int16_t x1, int16_t y1, uint16_t color) {
  if (g_has_framebuffer) framebuffer.drawLine(x0, y0, x1, y1, color);
  else tft.drawLine(x0, y0, x1, y1, color);
  markFrameDirty();
}

void LCD_DrawRect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
  if (w == 0 || h == 0) return;
  if (g_has_framebuffer) framebuffer.drawRect(x, y, w, h, color);
  else tft.drawRect(x, y, w, h, color);
  markFrameDirty();
}

void LCD_DrawCircle(int16_t xc, int16_t yc, int16_t r, uint16_t color) {
  if (r < 0) return;
  if (g_has_framebuffer) framebuffer.drawCircle(xc, yc, r, color);
  else tft.drawCircle(xc, yc, r, color);
  markFrameDirty();
}

void LCD_FillCircle(int16_t xc, int16_t yc, int16_t r, uint16_t color) {
  if (r < 0) return;
  if (g_has_framebuffer) framebuffer.fillCircle(xc, yc, r, color);
  else tft.fillCircle(xc, yc, r, color);
  markFrameDirty();
}

void drawCharRot(uint16_t x, uint16_t y, char c, uint16_t color, uint16_t bg, uint8_t size, uint8_t rot) {
  (void)rot;
  if (g_has_framebuffer) drawCharImpl(framebuffer, x, y, c, color, bg, size);
  else drawCharImpl(tft, x, y, c, color, bg, size);
  markFrameDirty();
}

void drawStringRot(uint16_t x, uint16_t y, const char* str,
                   uint16_t color, uint16_t bg, uint8_t size, bool wrap, uint8_t rot) {
  (void)wrap;
  (void)rot;
  if (g_has_framebuffer) drawStringImpl(framebuffer, x, y, str, color, bg, size);
  else drawStringImpl(tft, x, y, str, color, bg, size);
  markFrameDirty();
}

void drawChar(uint16_t x, uint16_t y, char c, uint16_t color, uint16_t bg, uint8_t size) {
  drawCharRot(x, y, c, color, bg, size, g_text_rot);
}

void drawString(uint16_t x, uint16_t y, const char* str, uint16_t color, uint16_t bg, uint8_t size, bool wrap) {
  drawStringRot(x, y, str, color, bg, size, wrap, g_text_rot);
}

void measureTextSingleLine(const char* str, uint8_t size, uint16_t& w, uint16_t& h) {
  if (g_has_framebuffer) measureTextSingleLineImpl(framebuffer, str, size, w, h);
  else measureTextSingleLineImpl(tft, str, size, w, h);
}

void drawStringWithPaddingRot(uint16_t x, uint16_t y,
                              const char* str,
                              uint16_t fgColor, uint16_t bgColor,
                              uint8_t size,
                              uint16_t padX, uint16_t padY,
                              bool wrap, uint8_t rot) {
  (void)wrap;
  (void)rot;
  if (g_has_framebuffer) drawStringWithPaddingImpl(framebuffer, x, y, str, fgColor, bgColor, size, padX, padY);
  else drawStringWithPaddingImpl(tft, x, y, str, fgColor, bgColor, size, padX, padY);
  markFrameDirty();
}

void drawStringWithPadding(uint16_t x, uint16_t y,
                           const char* str,
                           uint16_t fgColor, uint16_t bgColor,
                           uint8_t size,
                           uint16_t padX, uint16_t padY,
                           bool wrap) {
  drawStringWithPaddingRot(x, y, str, fgColor, bgColor, size, padX, padY, wrap, g_text_rot);
}

void drawStringWrapWidth(uint16_t x, uint16_t y,
                         const char* str,
                         uint16_t color, uint16_t bg,
                         uint8_t size,
                         uint16_t maxWidthPx,
                         uint8_t rot) {
  (void)rot;
  if (g_has_framebuffer) drawStringWrapWidthImpl(framebuffer, x, y, str, color, bg, size, maxWidthPx);
  else drawStringWrapWidthImpl(tft, x, y, str, color, bg, size, maxWidthPx);
  markFrameDirty();
}

void drawStringWrapWidth(uint16_t x, uint16_t y,
                         const char* str,
                         uint16_t color, uint16_t bg,
                         uint8_t size,
                         uint16_t maxWidthPx) {
  drawStringWrapWidth(x, y, str, color, bg, size, maxWidthPx, g_text_rot);
}

void drawStringWrapWidthScrolled(uint16_t x, uint16_t y,
                                 const char* str,
                                 uint16_t color, uint16_t bg,
                                 uint8_t size,
                                 uint16_t maxWidthPx,
                                 uint16_t maxHeightPx,
                                 uint16_t scrollPosY,
                                 uint8_t rot) {
  (void)rot;
  if (g_has_framebuffer) drawStringWrapWidthScrolledImpl(framebuffer, x, y, str, color, bg, size, maxWidthPx, maxHeightPx, scrollPosY);
  else drawStringWrapWidthScrolledImpl(tft, x, y, str, color, bg, size, maxWidthPx, maxHeightPx, scrollPosY);
  markFrameDirty();
}

void drawStringWrapWidthScrolled(uint16_t x, uint16_t y,
                                 const char* str,
                                 uint16_t color, uint16_t bg,
                                 uint8_t size,
                                 uint16_t maxWidthPx,
                                 uint16_t maxHeightPx,
                                 uint16_t scrollPosY) {
  drawStringWrapWidthScrolled(x, y, str, color, bg, size, maxWidthPx, maxHeightPx, scrollPosY, g_text_rot);
}

uint16_t measureWrappedTextHeight(const char* str, uint8_t size, uint16_t maxWidthPx) {
  uint16_t totalH = 0;
  uint16_t lines = 0;
  if (g_has_framebuffer) measureWrappedTextHeightAndLines_Impl(framebuffer, str, size, maxWidthPx, totalH, lines);
  else measureWrappedTextHeightAndLines_Impl(tft, str, size, maxWidthPx, totalH, lines);
  return totalH;
}

void drawStringWrapWidthScrolledTailAware(uint16_t x, uint16_t y,
                                          const char* str,
                                          uint16_t color, uint16_t bg,
                                          uint8_t size,
                                          uint16_t maxWidthPx,
                                          uint16_t maxHeightPx,
                                          uint16_t& ioScrollPosY,
                                          uint8_t visibleLines) {
  if (g_has_framebuffer) {
    drawStringWrapWidthScrolledTailAwareImpl(framebuffer, x, y, str, color, bg, size,
                                             maxWidthPx, maxHeightPx, ioScrollPosY, visibleLines);
  } else {
    drawStringWrapWidthScrolledTailAwareImpl(tft, x, y, str, color, bg, size,
                                             maxWidthPx, maxHeightPx, ioScrollPosY, visibleLines);
  }
  markFrameDirty();
}
