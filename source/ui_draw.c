#include "ui_draw.h"

#include "ui_font.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __3DS__
#include <citro3d.h>   // C3D_FrameCounter (the host preview's fake 3ds.h has its own)
#endif

// The top screen's vblanks, so that a present after a swap only waits when no vblank came since. GSP keeps one
// callback per event: ours counts until the GPU renderer starts and citro3d takes VBlank0 over, then citro3d's own
// count (C3D_FrameCounter) moves instead (the log of v1.1.2-previa4: 100 in the first 5 s, then 0 from ours). Where
// neither moves, the "under one refresh" time guess below stands in.
static volatile u32 g_vblanks;
static u32 g_vblanks_at_swap;
static void VBlankEvent(void *unused) { (void)unused; g_vblanks++; }
static u32 VBlanks(void) { return g_vblanks + C3D_FrameCounter(0); }

bool UiDraw_Init(void) {   // the font is compiled in (ui_font.c)
  gspSetEventCallback(GSPGPU_EVENT_VBlank0, VBlankEvent, NULL, false);
  return true;
}

// A swap takes effect at the next vblank; until then the buffer gfxGetFramebuffer hands
// out is still being scanned out, and drawing into it shows as flashes and torn panels.
// That happens when a slow frame (no vblank wait) is followed by a quick one, e.g. a
// skipped frame that redraws the UI.
static u64 g_swap_tick;   // 0 = the last swap has been shown

void UiDraw_Swapped(void) { g_swap_tick = svcGetSystemTick(), g_vblanks_at_swap = VBlanks(); }

void UiDraw_VBlankSeen(void) { g_swap_tick = 0; }

static u64 g_wait_ticks;   // spent blocked in UiDraw_WaitSwapShown since the last UiDraw_TakeWaitMs

void UiDraw_WaitSwapShown(void) {
  if (!g_swap_tick) return;
  if (VBlanks() != g_vblanks_at_swap) {   // the swap has been shown
    g_swap_tick = 0;
    return;
  }
  // Some vblank has certainly happened if a whole refresh (59.8 Hz) has passed.
  if (svcGetSystemTick() - g_swap_tick < SYSCLOCK_ARM11 / 59) {
    const u64 t0 = svcGetSystemTick();
    gspWaitForVBlank();
    g_wait_ticks += svcGetSystemTick() - t0;
  }
  g_swap_tick = 0;
}

bool UiDraw_SwapPending(void) {
  if (!g_swap_tick) return false;
  if (VBlanks() != g_vblanks_at_swap || svcGetSystemTick() - g_swap_tick >= SYSCLOCK_ARM11 / 59) {
    g_swap_tick = 0;
    return false;
  }
  return true;
}

u32 UiDraw_VBlankCount(void) { return VBlanks(); }

float UiDraw_TakeWaitMs(void) {
  const float ms = (float)((double)g_wait_ticks * 1000.0 / SYSCLOCK_ARM11);
  g_wait_ticks = 0;
  return ms;
}

// The screens' framebuffers are 24-bit (BGR8): HOME draws the background of a suspended
// application from them and cannot read 32-bit ones (it showed black, #20). The CPU drawing
// code works in 32 bits (0xRRGGBBAA), so it draws into these two buffers, and UiDraw_Present
// converts one to the real framebuffer when it is about to be swapped.
static uint32_t g_shadow_top[400 * 240], g_shadow_bottom[320 * 240];

// The bottom screen is double buffered: a change is presented twice, once to each framebuffer. When nothing was
// drawn into the shadow since the last full present, the second one copies the framebuffer that present wrote
// instead of converting the whole shadow again (that conversion is ~4 ms at 268 MHz). Anything that may draw takes
// the surface with UiDraw_Screen (or marks it with UiDraw_BottomDrawn), which forgets that copy.
static bool g_bottom_clean;
static uint8_t *g_bottom_last_fb;

void UiDraw_BottomDrawn(void) { g_bottom_clean = false; }

Surface UiDraw_ScreenPeek(gfxScreen_t screen) {
  return screen == GFX_TOP ? (Surface){ g_shadow_top, 400, 240 } : (Surface){ g_shadow_bottom, 320, 240 };
}

Surface UiDraw_Screen(gfxScreen_t screen) {
  if (screen != GFX_TOP) g_bottom_clean = false;
  return UiDraw_ScreenPeek(screen);
}

// 0xRRGGBBAA pixels to BGR8, four at a time as three words (the framebuffers are word aligned and n % 4 == 0).
static void ConvertBgr8(uint8_t *dst8, const uint32_t *src, int n) {
  uint32_t *dst = (uint32_t *)dst8;
  for (int i = 0; i < n; i += 4, src += 4, dst += 3) {
    const uint32_t a = src[0] >> 8, b = src[1] >> 8, c = src[2] >> 8, d = src[3] >> 8;   // 0x00RRGGBB
    dst[0] = (a & 0xFFFFFF) | b << 24;
    dst[1] = (b >> 8 & 0xFFFF) | c << 16;
    dst[2] = (c >> 16 & 0xFF) | d << 8;
  }
}

void UiDraw_Present(gfxScreen_t screen, bool both_eyes) {
  UiDraw_WaitSwapShown();
  const uint32_t *src = screen == GFX_TOP ? g_shadow_top : g_shadow_bottom;
  const int n = screen == GFX_TOP ? 400 * 240 : 320 * 240;
  uint8_t *dst = gfxGetFramebuffer(screen, GFX_LEFT, NULL, NULL);
  if (screen != GFX_TOP) {
    if (g_bottom_clean && g_bottom_last_fb && g_bottom_last_fb != dst) memcpy(dst, g_bottom_last_fb, n * 3);
    else ConvertBgr8(dst, src, n);   // column-major, origin bottom-left, in both
    g_bottom_clean = true, g_bottom_last_fb = dst;
  } else {
    ConvertBgr8(dst, src, n);
  }
  if (both_eyes && screen == GFX_TOP)
    memcpy(gfxGetFramebuffer(GFX_TOP, GFX_RIGHT, NULL, NULL), gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL), n * 3);
}

void UiDraw_PresentRect(gfxScreen_t screen, Rect r) {
  UiDraw_WaitSwapShown();
  const Surface s = UiDraw_ScreenPeek(screen);
  if (screen != GFX_TOP) g_bottom_clean = false;   // one buffer gets the part: the other's copy is stale
  if (r.x < 0) r.w += r.x, r.x = 0;
  if (r.y < 0) r.h += r.y, r.y = 0;
  if (r.x + r.w > s.w) r.w = s.w - r.x;
  if (r.y + r.h > s.h) r.h = s.h - r.y;
  uint8_t *fb = gfxGetFramebuffer(screen, GFX_LEFT, NULL, NULL);
  for (int x = r.x; x < r.x + r.w; x++) {   // column-major, origin bottom-left: rows y..y+h-1 are one run per column
    const int i0 = x * s.h + (s.h - (r.y + r.h));
    const uint32_t *src = s.px + i0;
    uint8_t *dst = fb + i0 * 3;
    for (int k = 0; k < r.h; k++, dst += 3) {
      const uint32_t c = src[k];
      dst[0] = (uint8_t)(c >> 8), dst[1] = (uint8_t)(c >> 16), dst[2] = (uint8_t)(c >> 24);
    }
  }
}

static int g_clip_y0, g_clip_y1 = 1 << 30;
static int g_clip_x0, g_clip_x1 = 1 << 30;

void UiClipY(int y0, int y1) { g_clip_y0 = y0, g_clip_y1 = y1; }
void UiClipX(int x0, int x1) { g_clip_x0 = x0, g_clip_x1 = x1; }
void UiNoClip(void) { UiClipY(0, 1 << 30), UiClipX(0, 1 << 30); }

void UiClipBounds(Surface s, int *left, int *top, int *right, int *bottom) {
  *top = g_clip_y0 > 0 ? g_clip_y0 : 0, *bottom = g_clip_y1 < s.h ? g_clip_y1 : s.h;
  *left = g_clip_x0 > 0 ? g_clip_x0 : 0, *right = g_clip_x1 < s.w ? g_clip_x1 : s.w;
}

void UiFillRect(Surface s, int x, int y, int w, int h, uint32_t c) {
  const int top = g_clip_y0 > 0 ? g_clip_y0 : 0, bottom = g_clip_y1 < s.h ? g_clip_y1 : s.h;
  const int left = g_clip_x0 > 0 ? g_clip_x0 : 0, right = g_clip_x1 < s.w ? g_clip_x1 : s.w;
  if (x < left) { w -= left - x; x = left; }
  if (y < top) { h -= top - y; y = top; }
  if (x + w > right) w = right - x;
  if (y + h > bottom) h = bottom - y;
  for (int xx = x; xx < x + w; xx++) {
    uint32_t *col = s.px + xx * s.h + (s.h - 1 - y);
    for (int yy = 0; yy < h; yy++) col[-yy] = c;
  }
}

void UiFrameRect(Surface s, int x, int y, int w, int h, uint32_t c) {
  UiFillRect(s, x, y, w, 1, c);
  UiFillRect(s, x, y + h - 1, w, 1, c);
  UiFillRect(s, x, y, 1, h, c);
  UiFillRect(s, x + w - 1, y, 1, h, c);
}

// The next character of a UTF-8 string, as a code point (Latin-1 for the font), moving
// *str past it. A malformed byte reads as itself.
static unsigned NextChar(const char **str) {
  const unsigned char *p = (const unsigned char *)*str;
  if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    *str += 2;
    return (p[0] & 0x1F) << 6 | (p[1] & 0x3F);
  }
  if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
    *str += 3;
    return 0xFFFF;   // beyond the font
  }
  *str += 1;
  return p[0];
}

int UiTextWidth(const char *str, int scale) {
  int n = 0;
  while (*str) NextChar(&str), n++;
  return n * kUiAdvance * scale;
}

void UiDrawText(Surface s, int x, int y, int scale, uint32_t c, const char *str) {
  for (; *str; x += kUiAdvance * scale) {
    const unsigned ch = NextChar(&str);
    const uint8_t *glyph = ch <= 0xFF ? UiFont_Glyph((unsigned char)ch) : NULL;
    if (!glyph) continue;
    const uint8_t *mark = UiFont_Mark((unsigned char)ch);   // rare: drawn the slow way
    for (int row = 0; mark && row < 2; row++)
      for (int col = 0; col < kUiGlyphW; col++)
        if (mark[row] & (1u << (kUiGlyphW - 1 - col)))
          UiFillRect(s, x + col * scale, y - (kUiMarkRise - row) * scale, scale, scale, c);
    if (scale == 1) {
      // Common case: write pixels directly, no per-pixel rectangle clipping.
      if (x < 0 || x + kUiGlyphW > s.w || y < 0 || y + kUiGlyphH > s.h) continue;
      const int r0 = g_clip_y0 > y ? g_clip_y0 - y : 0;
      const int r1 = g_clip_y1 < y + kUiGlyphH ? g_clip_y1 - y : kUiGlyphH;
      for (int col = 0; col < kUiGlyphW; col++) {
        uint32_t *px = s.px + (x + col) * s.h + (s.h - 1 - y);
        for (int row = r0; row < r1; row++)
          if (glyph[row] & (1u << (kUiGlyphW - 1 - col))) px[-row] = c;
      }
      continue;
    }
    for (int row = 0; row < kUiGlyphH; row++)
      for (int col = 0; col < kUiGlyphW; col++)
        if (glyph[row] & (1u << (kUiGlyphW - 1 - col)))
          UiFillRect(s, x + col * scale, y + row * scale, scale, scale, c);
  }
}

void UiBlit(Surface s, int x, int y, int size, const uint32_t *px, bool gray) {
  const int top = g_clip_y0 > 0 ? g_clip_y0 : 0, bottom = g_clip_y1 < s.h ? g_clip_y1 : s.h;
  for (int xx = 0; xx < size; xx++) {
    if (x + xx < 0 || x + xx >= s.w) continue;
    uint32_t *col = s.px + (x + xx) * s.h + (s.h - 1 - y);
    for (int yy = 0; yy < size; yy++) {
      if (y + yy < top || y + yy >= bottom) continue;
      uint32_t c = px[yy * size + xx];
      if (gray) {   // dimmed grey, as RA shows a locked badge
        const uint32_t l = ((c >> 24) * 30 + (c >> 16 & 0xFF) * 59 + (c >> 8 & 0xFF) * 11) / 160;
        c = l << 24 | l << 16 | l << 8 | 0xFF;
      }
      col[-yy] = c;
    }
  }
}

void UiDrawTextf(Surface s, int x, int y, uint32_t c, const char *fmt, ...) {
  char buf[64];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  UiDrawText(s, x, y, 1, c, buf);
}

void UiDrawButton(Surface s, Rect r, uint32_t bg, const char *label) {
  UiFillRect(s, r.x, r.y, r.w, r.h, bg);
  UiDrawText(s, r.x + (r.w - UiTextWidth(label, 1)) / 2, r.y + (r.h - kUiGlyphH) / 2, 1, COL_TEXT, label);
}

void UiDrawBox(Surface s, Rect r, uint32_t body, uint32_t border, bool pressed) {
  if (pressed) {
    body = COL_PRESSED;
    border = RGB(255, 232, 168);
  }
  UiFillRect(s, r.x, r.y, r.w, r.h, border);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, body);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, 1, pressed ? border : RGB(112, 88, 152));
}

void UiDrawBoxLabel(Surface s, Rect r, uint32_t body, uint32_t border, uint32_t text, bool pressed, const char *label) {
  UiDrawBox(s, r, body, border, pressed);
  UiDrawText(s, r.x + (r.w - UiTextWidth(label, 1)) / 2, r.y + (r.h - kUiGlyphH) / 2 + (pressed ? 1 : 0), 1, text, label);
}

void UiDrawTextCentered(Surface s, int cx, int y, uint32_t c, const char *str) {
  UiDrawText(s, cx - UiTextWidth(str, 1) / 2, y, 1, c, str);
}

void UiDrawBar(Surface s, int x, int y, int w, int h, int value, int max, uint32_t fill) {
  UiFillRect(s, x, y, w, h, COL_BG);
  if (max > 0 && value > 0) {
    if (value > max) value = max;
    UiFillRect(s, x + 1, y + 1, (w - 2) * value / max, h - 2, fill);
  }
  UiFrameRect(s, x, y, w, h, COL_BORDER);
}
