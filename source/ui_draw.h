// 2D drawing primitives for the bottom-screen UI and the top-screen overlay.
//
// Software-drawn straight into the framebuffer (RGBA8, column-major). Every
// screen-drawing call in bottom_ui.c goes through this header, so moving the UI
// to citro2d later only means reimplementing these few functions.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <3ds.h>

// Memory order in the RGBA8 framebuffer is A,B,G,R, i.e. R is the top byte.
#define RGB(r, g, b) (((uint32_t)(r) << 24) | ((uint32_t)(g) << 16) | ((uint32_t)(b) << 8) | 0xFFu)

#define COL_BG      RGB(14, 16, 28)
#define COL_PANEL   RGB(24, 22, 32)
#define COL_BORDER  RGB(58, 66, 104)
#define COL_TAB     RGB(34, 38, 64)
#define COL_TAB_ON  RGB(70, 96, 190)
#define COL_BTN     RGB(44, 50, 82)
#define COL_ON      RGB(30, 140, 84)
#define COL_OFF     RGB(120, 52, 52)
#define COL_TEXT    RGB(230, 232, 240)
#define COL_DIM     RGB(140, 148, 170)
#define COL_FAINT   RGB(70, 76, 100)
#define COL_GOOD    RGB(110, 220, 130)
#define COL_WARN    RGB(240, 200, 80)
#define COL_BAD     RGB(240, 100, 100)
#define COL_ENERGY  RGB(240, 190, 60)
#define COL_MISSILE RGB(220, 90, 70)
#define COL_SUPER   RGB(90, 200, 110)
#define COL_PBOMB   RGB(230, 210, 80)
#define COL_RESERVE RGB(110, 160, 240)
#define COL_TITLE   RGB(255, 181, 0)
#define COL_ACCENT  RGB(216, 168, 255)
#define COL_BOX     RGB(44, 24, 80)       // default button body
#define COL_BOX_EDGE RGB(152, 112, 200)   // default button border
#define COL_PRESSED RGB(200, 140, 0)      // body of a button just tapped
#define COL_MODAL   RGB(0, 0, 0)
#define COL_MODAL_EDGE RGB(152, 112, 200)

typedef struct { uint32_t *px; int w, h; } Surface;   // column-major, h px per column
typedef struct { int x, y, w, h; } Rect;

// Kept for symmetry with a future citro2d backend; the 5x7 font is compiled in.
bool UiDraw_Init(void);

// What the CPU draws a screen into: 32-bit pixels (0xRRGGBBAA), kept between frames.
Surface UiDraw_Screen(gfxScreen_t screen);
// The same surface, for code that only looks (or marks what it draws with UiDraw_BottomDrawn): it keeps
// UiDraw_Present's shortcut of copying the last presented framebuffer.
Surface UiDraw_ScreenPeek(gfxScreen_t screen);
void UiDraw_BottomDrawn(void);

// Converts that to the screen's real (24-bit) back buffer, to be done right before the
// swap. If a swap is still waiting for its vblank, the "back" buffer is the one on screen,
// so this first waits for that vblank (see UiDraw_Swapped). `both_eyes`: the top screen is in
// 3D and shows the same image to both.
void UiDraw_Present(gfxScreen_t screen, bool both_eyes);
// The same for the rectangle `r` only (one screen, left eye).
void UiDraw_PresentRect(gfxScreen_t screen, Rect r);

// Call after every gfxSwapBuffers / gfxScreenSwapBuffers, and UiDraw_VBlankSeen after
// waiting for a vblank. UiDraw_WaitSwapShown blocks until the last swap is on screen.
void UiDraw_Swapped(void);
void UiDraw_VBlankSeen(void);
void UiDraw_WaitSwapShown(void);
// Milliseconds UiDraw_WaitSwapShown spent blocked on a vblank since the last call (for the
// perf recorder: part of what a present costs is waiting, not working).
float UiDraw_TakeWaitMs(void);
// The last swap is not on screen yet: presenting now would have to wait for it (UiDraw_WaitSwapShown).
bool UiDraw_SwapPending(void);
// GSP's top-screen vblanks seen so far (for the debug log: about 60 a second when the count works).
u32 UiDraw_VBlankCount(void);

// Everything drawn after UiClipY stays within rows y0..y1-1, until UiNoClip.
void UiClipY(int y0, int y1);
// The same for the columns x0..x1-1, but only for rectangles (UiFillRect and what is made of them), not text.
void UiClipX(int x0, int x1);
void UiNoClip(void);
// The area UiFillRect draws in now: the clip, within the surface (right and bottom exclusive).
void UiClipBounds(Surface s, int *left, int *top, int *right, int *bottom);
void UiFillRect(Surface s, int x, int y, int w, int h, uint32_t c);
void UiFrameRect(Surface s, int x, int y, int w, int h, uint32_t c);   // 1 px outline
void UiDrawText(Surface s, int x, int y, int scale, uint32_t c, const char *str);
void UiDrawTextf(Surface s, int x, int y, uint32_t c, const char *fmt, ...) __attribute__((format(printf, 5, 6)));
int UiTextWidth(const char *str, int scale);
void UiDrawButton(Surface s, Rect r, uint32_t bg, const char *label);
// mzm-style box: 1 px border, body, 1 px bevel on top. `pressed` draws the tap flash.
void UiDrawBox(Surface s, Rect r, uint32_t body, uint32_t border, bool pressed);
// Box plus a centred label (nudged down 1 px while pressed).
void UiDrawBoxLabel(Surface s, Rect r, uint32_t body, uint32_t border, uint32_t text, bool pressed, const char *label);
void UiDrawTextCentered(Surface s, int cx, int y, uint32_t c, const char *str);
// A size x size image (row-major, RGB() pixels) with its top-left at (x, y); `gray` draws
// it in dimmed greys.
void UiBlit(Surface s, int x, int y, int size, const uint32_t *px, bool gray);
// Horizontal bar: `value` of `max` filled, with a dark track and outline.
void UiDrawBar(Surface s, int x, int y, int w, int h, int value, int max, uint32_t fill);

static inline bool UiIn(Rect r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
