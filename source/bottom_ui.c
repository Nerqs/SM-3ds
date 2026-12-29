#include "bottom_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <3ds.h>

#include "build_config.h"
#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/variables.h"
#include "cheats.h"
#include "game_text.h"
#include "intro_skip.h"
#include "modern_controls.h"
#include "auto_bomb.h"
#include "auto_run.h"
#include "audio_gain.h"
#include "game_settings.h"
#include "debug_tools.h"
#include "ftp_server.h"
#include "scene_rec.h"
#include "sm_map.h"
#include "sm_warp.h"
#include "stereo_depth.h"
#include "ui_draw.h"
#include "updater.h"
#include "sm_wide.h"
#include "states_store.h"
#include "ui_lang.h"
#include "retro_ach.h"

#define SCREEN_W 320
#define SCREEN_H 240
#define REFRESH_FRAMES 15   // periodic redraw so live numbers (and the clock) keep moving
#define TAP_FLASH_MS 150    // how long a tapped button shows pressed
#define ARM_MS 2000         // a save-state button waits this long for its second tap

UiOptions g_ui = {
  .audio_on = true,
  .volume = kAudioVolumeDefault,
  .music_volume = 100,
  .sfx_volume = 100,
  .pacing = kPaceAuto,
  .auto_update = true,
  .update_beta = DEBUG_TOOLS != 0,   // pre-release builds follow the betas
  .new3ds_speedup = true,
  .pixel_perfect = true,   // SCALED's uneven stretch (274/256, 240/224, nearest texels) reads as broken pixels
  // The whole HUD is on the bottom screen: none on the top one. Old 3DS build: on the top screen, as the original, so
  // the bottom screen is not redrawn whenever the energy or a count changes (~15 ms a redraw there, P2.7).
  .hud_auto_hide = OLD3DS_BUILD ? 0 : 2,
  // On in every build: it is what makes Old 3DS playable (2DS: ~60 fps against ~25 with
  // the CPU renderer), and any frame it cannot draw goes to the CPU renderer anyway.
  // DEBUG_TOOLS builds can switch it off for the session (Debug tab, RENDERER).
  .gpu_render = true,
};

// Tab order as drawn, like mzm. DEBUG exists only in DEBUG_TOOLS builds.
// The values are what config.ini stores (`tab`): append only.
typedef enum { TAB_MAP, TAB_STATUS, TAB_DEBUG, TAB_STATES, TAB_OPTIONS, TAB_ACHIEVEMENTS, TAB_COUNT } Tab;

typedef enum { MODAL_NONE, MODAL_RESET, MODAL_TOOLS, MODAL_RA_DETAIL, MODAL_REPORT, MODAL_STATE, MODAL_NOTES, MODAL_ITEMS, MODAL_CONTROLS, MODAL_STATUS_HELP, MODAL_REDUX_HELP, MODAL_PAD_HELP } Modal;

static UiRomInfo g_rom_info;
static Tab g_tab = TAB_STATUS;
static Modal g_modal;
static int g_dirty = 2;             // frames left to redraw (bottom is double buffered)
// A part of the screen changed without a full redraw (the STATUS tab's clock, the MAP tab's blinking marker): only that
// rectangle is converted and presented, for two frames like g_dirty (P2.7).
static int g_part;
static Rect g_part_rect;
static bool g_present_part;         // what the last BottomUi_Frame asked for is g_present_rect only
static Rect g_present_rect;
static uint32_t g_live_key;         // what the open live tab shows (LiveKey) at its last full redraw
static uint32_t g_last_redraw;
static bool g_is_new3ds;
// OPTIONS -> SPOILERS. Off (the default, like mzm) hides what Samus has not found yet: the names on
// the STATUS tab, the item totals of the map and its window, and the map dots the game does not draw.
static bool g_show_spoilers;
static char g_toast[64];   // UTF-8
// DEBUG_TOOLS builds, config.ini: the SD log (on by default there), its mode and the FTP server as
// the DEBUG TOOLS left them.
static int g_debug_log = 1, g_debug_log_direct, g_debug_ftp = 1;
static void SaveConfig(void);
static u64 g_toast_until;
static int g_tap_x = -1000, g_tap_y;
static u64 g_tap_ms;
static bool g_tap_flash_pending;    // redraw once more when the flash ends
static bool g_ptmu;
static u8 g_battery = 5, g_charging;

void BottomUi_Toast(const char *msg) {
  snprintf(g_toast, sizeof(g_toast), "%s", msg);
  g_toast_until = osGetTime() + 1500;
  g_dirty = 2;
}
#define Toast BottomUi_Toast

// A message that holds the bottom of the screen for as long as it lasts: a build arriving over the
// debug FTP server and its install (ftp_server.h). A literal, so a change is a pointer change.
static const char *StandingNotice(void) {
  return FtpServer_Notice();
}

// The notice's line with how far it is: "RECEIVING THE INSTALLER 42%", "INSTALLING 80%", "RESTARTING IN 7 S"
// (a received .cia or SITE INSTALL, then the wait before the new build starts). `permille` is -1 when the
// total is not known (the client sent no ALLO): no bar, no percentage.
static const char *NoticeLine(char *out, size_t cap, int *permille) {
  const char *notice = StandingNotice();
  *permille = -1;
  if (!notice) return NULL;
  unsigned long long done = 0, total = 0;
  const int phase = FtpServer_Progress(&done, &total);
  if (phase == 3 && total) {
    *permille = (int)(done * 1000 / total);
    const unsigned left = (unsigned)((total - done + 999) / 1000);
    snprintf(out, cap, "%s %u S", notice, left);
  } else if (total) {
    *permille = (int)(done >= total ? 1000 : done * 1000 / total);
    snprintf(out, cap, "%s %d%%", notice, *permille / 10);
  } else {
    snprintf(out, cap, "%s...", notice);
  }
  return out;
}

// The install-only FTP server of a production build (dev-ftp.txt): its address and a CANCEL that
// stops it until the game is opened again. Over every tab and window; only that button is live.
static Rect DevFtpCancelRect(void) {
  const Rect r = { SCREEN_W - 84, SCREEN_H - 36, 76, 28 };
  return r;
}

static void DrawDevFtp(Surface s) {
  if (!FtpServer_InstallOnly()) return;
  char address[48];
  FtpServer_Address(address, sizeof(address));
  UiFillRect(s, 0, SCREEN_H - 40, SCREEN_W, 40, RGB(10, 14, 24));
  UiFillRect(s, 0, SCREEN_H - 40, SCREEN_W, 1, RGB(245, 175, 45));
  UiDrawText(s, 8, SCREEN_H - 34, 1, COL_TITLE, "FTP (INSTALL ONLY)");
  UiDrawText(s, 8, SCREEN_H - 18, 1, RGB(190, 210, 240), address);
  const Rect c = DevFtpCancelRect();
  UiFillRect(s, c.x, c.y, c.w, c.h, RGB(120, 150, 210));
  UiFillRect(s, c.x + 1, c.y + 1, c.w - 2, c.h - 2, RGB(30, 40, 70));
  UiDrawTextCentered(s, c.x + c.w / 2, c.y + 10, COL_TITLE, "CANCEL");
}

// The standing notice as a box in the middle of the screen, laid out like mzm's (a "!" badge, a gold
// title over the text): it must not be missed, an install is about to restart the game.
static void DrawStandingNotice(Surface s) {
  char line[64];
  int permille;
  const char *body = NoticeLine(line, sizeof(line), &permille);
  if (!body) return;
  const char *title = "NEW BUILD";
  // Wide enough for the longest line the notice takes, so the box does not change size as it counts.
  const int tw = UiTextWidth(title, 1), bw = UiTextWidth("RECEIVING THE INSTALLER 100%", 1);
  const int text_w = tw > bw ? tw : bw;
  const int pad = 10, icon = 22, gap = 8;
  const int w = 4 + pad + icon + gap + text_w + pad, h = 56;
  const int x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2;
  const uint32_t amber = RGB(245, 175, 45);
  UiFillRect(s, x + 3, y + 3, w, h, RGB(0, 0, 0));
  UiFillRect(s, x, y, w, h, RGB(120, 150, 210));
  UiFillRect(s, x + 1, y + 1, w - 2, h - 2, RGB(10, 14, 24));
  UiFillRect(s, x + 1, y + 1, 3, h - 2, amber);
  const int ix = x + 4 + pad, iy = y + (h - icon) / 2;
  UiFillRect(s, ix + 1, iy, icon - 2, icon, amber);
  UiFillRect(s, ix, iy + 1, icon, icon - 2, amber);
  UiDrawText(s, ix + (icon - 10) / 2, iy + (icon - 14) / 2, 2, RGB(10, 14, 24), "!");
  const int tx = ix + icon + gap;
  UiDrawText(s, tx, y + 10, 1, COL_TITLE, title);
  UiDrawText(s, tx, y + 26, 1, RGB(190, 210, 240), body);
  if (permille >= 0) {   // the bar, over the whole text column
    const int bx = tx, by = y + 42, bwid = text_w, fill = bwid * permille / 1000;
    UiFillRect(s, bx, by, bwid, 6, RGB(40, 52, 84));
    UiFillRect(s, bx, by, fill, 6, amber);
  }
}

// A tap that landed on a window or the update prompt (an overlay) lights only that overlay's buttons,
// not the ones of the tab under it that happen to sit at the same place.
static bool g_tap_on_overlay, g_drawing_overlay;
static bool Pressed(Rect r) {
  return osGetTime() - g_tap_ms < TAP_FLASH_MS && g_tap_on_overlay == g_drawing_overlay && UiIn(r, g_tap_x, g_tap_y);
}

// What the buttons have picked on a window (FocusList), while START holds the game. `g_focus_drawn`: whoever draws it shows
// it by itself; else it gets a frame.
static bool g_focus_on, g_focus_drawn;
static Rect g_focus_rect;
static bool Focused(Rect r) {
  return g_focus_on && r.x == g_focus_rect.x && r.y == g_focus_rect.y && r.w == g_focus_rect.w && r.h == g_focus_rect.h;
}

static uint32_t FpsColor(float fps) { return fps >= 58.0f ? COL_GOOD : fps >= 45.0f ? COL_WARN : COL_BAD; }

static void ReportGameplay(bool ok) {
  if (!ok) Toast("Only works inside a room");
}

// ---- Tab bar ------------------------------------------------------------------
// 30 px icon tabs from the left, clock, wifi and battery on the right (mzm's layout).

static int VisibleTabs(Tab out[TAB_COUNT]) {
  int n = 0;
  out[n++] = TAB_MAP;
  out[n++] = TAB_STATUS;
  out[n++] = TAB_STATES;
  out[n++] = TAB_ACHIEVEMENTS;
  out[n++] = TAB_OPTIONS;
#if DEBUG_TOOLS
  out[n++] = TAB_DEBUG;
#endif
  return n;
}

static Rect TabRect(int slot) { return (Rect){ 4 + slot * 34, 2, 30, 21 }; }

// 14x14 glyphs made of rectangles, centred on (cx, cy). Shapes copied from mzm.
static void DrawTabIcon(Surface s, Tab tab, int x, int y, uint32_t c) {
#define R(dx, dy, w, h) UiFillRect(s, x + (dx), y + (dy), w, h, c)
  switch (tab) {
  case TAB_MAP:   // floor plan: 3x3 rooms, hollow centre
    R(-7, -7, 4, 4); R(-2, -7, 4, 4); R(3, -7, 4, 4);
    R(-7, -2, 4, 4);                  R(3, -2, 4, 4);
    R(-7, 3, 4, 4);  R(-2, 3, 4, 4);  R(3, 3, 4, 4);
    break;
  case TAB_STATUS:   // stat bars
    R(-6, 1, 3, 4); R(-2, -4, 3, 9); R(2, -1, 3, 6);
    break;
  case TAB_DEBUG:   // bug
    R(-1, -7, 1, 2); R(1, -7, 1, 2); R(-2, -5, 4, 2);
    R(-3, -3, 3, 8); R(1, -3, 3, 8); R(-2, -4, 4, 1); R(-2, 5, 4, 1);
    R(-6, -2, 3, 1); R(-6, 1, 3, 1); R(-6, 4, 3, 1);
    R(3, -2, 3, 1);  R(3, 1, 3, 1);  R(3, 4, 3, 1);
    break;
  case TAB_STATES:   // floppy disk
    R(-6, -6, 12, 1); R(-6, 5, 12, 1); R(-6, -6, 1, 12); R(5, -5, 1, 11);
    R(3, -6, 3, 3); R(-3, -6, 5, 4); R(-4, 1, 8, 4);
    break;
  case TAB_ACHIEVEMENTS:   // trophy: cup, handles, stem, base
    R(-4, -6, 9, 6); R(-3, 0, 7, 1); R(-6, -6, 2, 1); R(-7, -5, 1, 3); R(-6, -2, 2, 1);
    R(5, -6, 2, 1); R(7, -5, 1, 3); R(5, -2, 2, 1); R(-1, 1, 3, 3); R(-4, 4, 9, 2);
    break;
  default:   // sliders
    R(-6, -4, 12, 1); R(-6, 0, 12, 1); R(-6, 4, 12, 1);
    R(-2, -5, 3, 3);  R(2, -1, 3, 3);  R(-5, 3, 3, 3);
    break;
  }
#undef R
}

static void DrawSystemStatus(Surface s) {
  const uint32_t frame = RGB(120, 132, 158), dim = RGB(58, 66, 84);
  const int cy = 13;
  // Battery: 15x8 shell and a 2x4 nub, far right.
  const int bx = 299, by = cy - 4;
  UiFrameRect(s, bx, by, 15, 8, frame);
  UiFillRect(s, bx + 15, by + 2, 2, 4, frame);
  if (g_ptmu) {
    const int w = g_battery * 11 / 5;
    const uint32_t fill = g_charging ? RGB(90, 210, 120) : g_battery <= 1 ? RGB(230, 80, 60)
                        : g_battery == 2 ? RGB(235, 190, 70) : RGB(110, 205, 130);
    if (w > 0) UiFillRect(s, bx + 2, by + 2, w, 4, fill);
    if (g_charging) {
      // Plugged in and charging: a lightning bolt over the battery, 5x8, dark edge so it
      // reads on the fill, on the shell and on the empty part alike.
      static const uint8_t kBolt[8] = { 0x03, 0x06, 0x0C, 0x1E, 0x07, 0x06, 0x0C, 0x18 };   // bit 4 = left
      for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < 8; y++) {
          for (int x = 0; x < 5; x++) {
            if (!(kBolt[y] >> (4 - x) & 1)) continue;
            if (pass == 0) {
              UiFillRect(s, bx + 5 + x - 1, by + y, 3, 1, COL_BG);
              UiFillRect(s, bx + 5 + x, by + y - 1, 1, 3, COL_BG);
            } else {
              UiFillRect(s, bx + 5 + x, by + y, 1, 1, RGB(255, 245, 160));
            }
          }
        }
      }
    }
  } else {
    UiFillRect(s, bx + 5, by + 3, 4, 2, dim);
  }
  // Wifi: three rising bars on the battery's baseline.
  const int wifi = osGetWifiStrength(), wx = bx - 16;
  for (int i = 0; i < 3; i++) {
    const int h = 3 + i * 2;
    UiFillRect(s, wx + i * 4, cy + 4 - h, 2, h, i < wifi ? frame : dim);
  }
  // Clock, left of the wifi bars. The console clock is local time.
  char buf[8] = "--:--";
  time_t t = time(NULL);
  struct tm *tm = gmtime(&t);
  if (tm) snprintf(buf, sizeof(buf), "%02d:%02d", tm->tm_hour, tm->tm_min);
  UiDrawText(s, wx - 4 - UiTextWidth(buf, 1), cy - 3, 1, RGB(210, 220, 235), buf);
}

// Low energy (P1.10, as mzm's RenderTabBar): in gameplay the tab buttons blink yellow below 60 energy and red below 30,
// 8 frames bright and 8 dim. Only the buttons change, so a blink is a partial update (TabBlinkUpdate), not a redraw.
static uint32_t g_ui_frames;        // UiPerf.frames of the frame being drawn
static int g_tab_warn_drawn;        // 0 none, 1 yellow, 2 red: what the buttons show
static bool g_tab_bright_drawn;

static int TabWarn(void) {
  if (!SmWide_Gameplay()) return 0;
  return samus_health < 30 ? 2 : samus_health < 60 ? 1 : 0;
}

static bool TabBright(void) { return (g_ui_frames & 15) < 8; }

// The tab buttons only; returns the rectangle they cover (and how many there are in *count, if asked).
static Rect DrawTabButtons(Surface s, int *count) {
  Tab tabs[TAB_COUNT];
  const int n = VisibleTabs(tabs);
  const int warn = TabWarn();
  const bool bright = TabBright();
  for (int i = 0; i < n; i++) {
    const bool on = tabs[i] == g_tab;
    const Rect r = TabRect(i);
    uint32_t edge, body, icon;
    if (warn == 2) {
      edge = bright ? (on ? RGB(230, 55, 40) : RGB(100, 30, 24)) : (on ? RGB(160, 38, 30) : RGB(65, 22, 18));
      body = bright ? (on ? RGB(140, 28, 22) : RGB(60, 18, 16)) : (on ? RGB(80, 18, 18) : RGB(35, 12, 12));
      icon = on ? RGB(255, 200, 190) : RGB(200, 120, 110);
    } else if (warn == 1) {
      edge = bright ? (on ? RGB(230, 180, 45) : RGB(100, 80, 28)) : (on ? RGB(170, 130, 35) : RGB(70, 58, 22));
      body = bright ? (on ? RGB(130, 100, 24) : RGB(55, 44, 16)) : (on ? RGB(90, 70, 18) : RGB(38, 32, 12));
      icon = on ? RGB(255, 245, 200) : RGB(200, 175, 110);
    } else {
      edge = on ? RGB(45, 150, 240) : RGB(50, 56, 75);
      body = on ? RGB(18, 70, 130) : RGB(26, 30, 42);
      icon = on ? RGB(255, 255, 255) : RGB(140, 150, 175);
    }
    UiFillRect(s, r.x, r.y, r.w, r.h, edge);
    UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, body);
    DrawTabIcon(s, tabs[i], r.x + r.w / 2, r.y + r.h / 2, icon);
  }
  g_tab_warn_drawn = warn;
  g_tab_bright_drawn = bright;
  if (count) *count = n;
  const Rect a = TabRect(0), b = TabRect(n - 1);
  return (Rect){ a.x, a.y, b.x + b.w - a.x, a.h };
}

static void DrawTabBar(Surface s) {
  int n;
  DrawTabButtons(s, &n);
  // Things that are on whatever tab is shown.
  int x = TabRect(n).x;
  if (SceneRec_Active()) { UiDrawText(s, x, 9, 1, COL_BAD, "REC"); x += 24; }
  if (Debug_PerfRecording()) { UiDrawText(s, x, 9, 1, COL_BAD, "PRF"); x += 24; }
  if (g_cheats.invincible || g_cheats.max_mode) UiDrawText(s, x, 9, 1, COL_WARN, "CHT");
  DrawSystemStatus(s);
}

// ---- Map tab ------------------------------------------------------------------
// The game's pause map, live: its frame with the area's name, its grid, tiles and sprites, all read from the ROM.
// The stylus drags it, a double tap switches the zoom around that point, the arrows beside the name change the area
// and a tap on Samus's mark goes back to her, as entering another room does. Row 0 of the tilemap is an empty margin.
// Picking a room and warping into it exists in DEBUG_TOOLS builds only.
#define MAP_X0 8            // the canvas: inside the frame
#define MAP_X1 MapX1()      // the canvas ends where the HUD's column starts (OPTIONS -> HUD LAYOUT)
#define MAP_Y0 MapY0()      // and starts higher with it: the bar at the top holds only the clock then
#define MAP_VIEW_Y1 200
#define MAP_W (MAP_X1 - MAP_X0)
#define MAP_H (MAP_VIEW_Y1 - MAP_Y0)
#define MAP_ZOOMS 2
static const int kMapCellPx[MAP_ZOOMS] = { 8, 16 };
#define MAP_CELL (kMapCellPx[g_map_zoom])
enum { kMapDragSlop = 6 };   // a stylus wobbles this much on a tap; past it the touch scrolls
enum { kMapDoubleTapMs = 350, kMapDoubleTapPx = 16 };

#define MAP_COL_SELECT    RGB(60, 255, 70)    // the room picked for a warp
#define MAP_COL_DOOR      RGB(255, 80, 40)    // its door

static int g_map_area;              // area being shown
static bool g_map_follow = true;    // follow the area Samus is in
static int g_sel_col = -1, g_sel_row = -1;
static int g_map_zoom;              // index into kMapCellPx
static int g_scroll_x, g_scroll_y;  // map pixel at the canvas's top-left corner; may be negative
static bool g_map_centre = true;    // keep the view on Samus (or the area's middle) until moved
static struct { bool active, dragging; int start_x, start_y, last_x, last_y; } g_map_touch;
static struct { int c0, c1, r0, r1; } g_map_shown = { 0, kSmMapCols - 1, 0, kSmMapRows - 1 };   // cells drawn, inclusive

static bool SideHud(void);
static bool TitleView(void);
static int MapX1(void) { return SideHud() ? 240 : 312; }
static int MapY0(void) { return SideHud() ? 16 : 40; }

static Rect ItemsRect(void) { return (Rect){ 16, 198, 64, 12 }; }   // on the frame's bottom edge: opens the items window

// Map cell <-> canvas pixel. Row 0 is the empty margin of the map, where the arrow names sit.
static int MapPxX(int col) { return MAP_X0 + col * MAP_CELL - g_scroll_x; }
static int MapPxY(int row) { return MAP_Y0 + row * MAP_CELL - g_scroll_y; }

// Keeps the scroll of one axis in range. `tight`: no further than two cells past what is drawn (the names beside the
// arrows), and centred if it all fits, for a view nobody moved. Else, dragged, until only three cells are left in view.
static int MapClampAxis(int v, int first, int last, int view, bool tight) {
  int lo = (first - 2) * MAP_CELL, hi = (last + 3) * MAP_CELL - view;
  if (!tight) lo = (first + 3) * MAP_CELL - view, hi = (last - 2) * MAP_CELL;
  if (lo > hi) lo = hi = (lo + hi) / 2;
  return v < lo ? lo : v > hi ? hi : v;
}

static void MapClampScroll(void) {
  g_scroll_x = MapClampAxis(g_scroll_x, g_map_shown.c0, g_map_shown.c1, MAP_W, g_map_centre);
  g_scroll_y = MapClampAxis(g_scroll_y, g_map_shown.r0, g_map_shown.r1, MAP_H, g_map_centre);
}

// Whether there is more map that way (0 left, 1 right, 2 up, 3 down): the pause screen's arrows.
static bool MapMore(int dir) {
  switch (dir) {
  case 0: return g_map_shown.c0 * MAP_CELL < g_scroll_x;
  case 1: return (g_map_shown.c1 + 1) * MAP_CELL > g_scroll_x + MAP_W;
  case 2: return g_map_shown.r0 * MAP_CELL < g_scroll_y;
  default: return (g_map_shown.r1 + 1) * MAP_CELL > g_scroll_y + MAP_H;
  }
}

static Rect MapArrowRect(int dir) {
  switch (dir) {
  case 0: return (Rect){ MAP_X0, (MAP_Y0 + MAP_VIEW_Y1) / 2 - 12, 20, 24 };
  case 1: return (Rect){ MAP_X1 - 20, (MAP_Y0 + MAP_VIEW_Y1) / 2 - 12, 20, 24 };
  case 2: return (Rect){ (MAP_X0 + MAP_X1) / 2 - 12, MAP_Y0, 24, 20 };
  default: return (Rect){ (MAP_X0 + MAP_X1) / 2 - 12, MAP_VIEW_Y1 - 20, 24, 20 };
  }
}

// Scrolls so that cell (col, row) is in the middle of the canvas, or as near as the map's edges allow.
static void MapCentreOn(int col, int row) {
  g_scroll_x = col * MAP_CELL + MAP_CELL / 2 - MAP_W / 2;
  g_scroll_y = row * MAP_CELL + MAP_CELL / 2 - MAP_H / 2;
  MapClampScroll();
}

#if DEBUG_TOOLS
static bool MapCellAt(int x, int y, int *col, int *row) {
  const int mx = x - MAP_X0 + g_scroll_x, my = y - MAP_Y0 + g_scroll_y;
  if (x < MAP_X0 || x >= MAP_X1 || y < MAP_Y0 || y >= MAP_VIEW_Y1 || mx < 0 || my < 0) return false;
  *col = mx / MAP_CELL;
  *row = my / MAP_CELL;
  return *col < kSmMapCols && *row < kSmMapRows;
}
#endif

#if DEBUG_TOOLS
static int g_warp_door;             // which of the doors into the selected room to use

static Rect WarpRect(void) { return (Rect){ 12, 184, 150, 14 }; }
static Rect DoorRect(void) { return (Rect){ 168, 184, 96, 14 }; }

static const SmRoom *SelectedRoom(int area) {
  return g_sel_col >= 0 ? SmMap_RoomAt(area, g_sel_col, g_sel_row) : NULL;
}
#endif

static int ShownMapArea(void) {
  if (g_map_follow && area_index < kSmAreaCount && Cheats_InGameplay()) g_map_area = (int)area_index;
  return g_map_area;
}

static void OpenItems(int area);

// The area's name in the frame's top edge spans these columns, with an arrow on each side (DrawMapFrame).
static int g_map_name_x0 = 120, g_map_name_x1 = 200;

static void MapBackToSamus(void) { g_map_follow = g_map_centre = true; }

static void MapStepArea(int step) {
  g_map_area = (ShownMapArea() + step + kSmAreaCount) % kSmAreaCount;
  g_map_follow = false;
  g_map_centre = true;
  g_sel_col = g_sel_row = -1;
}

static void MapTouch(int x, int y) {
  if (UiIn(ItemsRect(), x, y)) {
    OpenItems(ShownMapArea());
    return;
  }
  if (y >= MAP_Y0 - 14 && y < MAP_Y0) {
    if (x >= g_map_name_x0 - 32 && x < g_map_name_x0) MapStepArea(-1);
    else if (x >= g_map_name_x1 && x < g_map_name_x1 + 32) MapStepArea(1);
    return;
  }
#if DEBUG_TOOLS
  const SmRoom *room = SelectedRoom(ShownMapArea());
  if (room && UiIn(WarpRect(), x, y)) {
    Toast(SmWarp_ResultText(SmWarp_ToRoom(room, g_warp_door)));
    return;
  }
  if (room && UiIn(DoorRect(), x, y)) {
    const int n = SmWarp_DoorCount(room);
    if (n > 1) g_warp_door = (g_warp_door + 1) % n;
    return;
  }
#endif
  for (int dir = 0; dir < 4; dir++) {
    if (!MapMore(dir) || !UiIn(MapArrowRect(dir), x, y)) continue;
    if (dir < 2) g_scroll_x += dir & 1 ? MAP_W / 3 : -MAP_W / 3;
    else g_scroll_y += dir & 1 ? MAP_H / 3 : -MAP_H / 3;
    g_map_centre = false;
    MapClampScroll();
    return;
  }
  // On the canvas: a tap, a double tap or a drag. Which one it was is only known when the stylus lifts or moves
  // past the slop.
  g_map_touch.active = x >= MAP_X0 && x < MAP_X1 && y >= MAP_Y0 && y < MAP_VIEW_Y1;
  g_map_touch.dragging = false;
  g_map_touch.start_x = g_map_touch.last_x = x;
  g_map_touch.start_y = g_map_touch.last_y = y;
}

static bool MapTouchMove(int x, int y) {
  if (!g_map_touch.active) return false;
  if (!g_map_touch.dragging && abs(x - g_map_touch.start_x) < kMapDragSlop && abs(y - g_map_touch.start_y) < kMapDragSlop)
    return false;   // still a tap: keep last_* where it landed
  g_map_touch.dragging = true;
  const int sx = g_scroll_x, sy = g_scroll_y;
  g_map_centre = false;
  g_scroll_x += g_map_touch.last_x - x;
  g_scroll_y += g_map_touch.last_y - y;
  MapClampScroll();
  g_map_touch.last_x = x;
  g_map_touch.last_y = y;
  return g_scroll_x != sx || g_scroll_y != sy;
}

static void MapTouchUp(void) {
  if (!g_map_touch.active) return;
  g_map_touch.active = false;
  static u64 last_ms;
  static int last_x, last_y;
  static bool on_samus;   // the first tap was on her mark: the zoom keeps following her
  if (g_map_touch.dragging) {
    last_ms = 0;
    return;
  }
  const int x = g_map_touch.start_x, y = g_map_touch.start_y;
  const u64 now = osGetTime();
  if (last_ms && now - last_ms < kMapDoubleTapMs && abs(x - last_x) < kMapDoubleTapPx && abs(y - last_y) < kMapDoubleTapPx) {
    last_ms = 0;
    const int old_cell = MAP_CELL, mx = x - MAP_X0 + g_scroll_x, my = y - MAP_Y0 + g_scroll_y;
    g_map_zoom = (g_map_zoom + 1) % MAP_ZOOMS;
    g_scroll_x = mx * MAP_CELL / old_cell - MAP_W / 2;
    g_scroll_y = my * MAP_CELL / old_cell - MAP_H / 2;
    g_map_centre = on_samus;
    MapClampScroll();
    return;
  }
  last_ms = now, last_x = x, last_y = y;
  on_samus = false;
  int sa, sc, sr;
  if (SmMap_SamusCell(&sa, &sc, &sr) && sa == ShownMapArea() &&
      abs(x - MapPxX(sc) - MAP_CELL / 2) <= 10 && abs(y - MapPxY(sr) - MAP_CELL / 2) <= 10) {
    on_samus = true;
    MapBackToSamus();
    return;
  }
#if DEBUG_TOOLS
  g_sel_col = g_sel_row = -1;
  g_warp_door = 0;
  int col, row;
  if (MapCellAt(x, y, &col, &row) && SmMap_RoomAt(ShownMapArea(), col, row)) g_sel_col = col, g_sel_row = row;
#endif
}

// One map cell as the game draws it (its 8x8 pause-map tile) at MAP_CELL px (8 or more), each source pixel a block.
// Transparent pixels let the grid through.
// The tiles come from the ROM, so each one is decoded once (by its tile word: number, palette, flips) and kept as
// colours; a cell is then written straight into the surface (a block per source pixel, the clip applied once). At
// 268 MHz the decode and a UiFillRect per pixel were most of a map redraw.
typedef struct { uint16_t tile; bool valid; uint32_t rgb[64]; } MapTileCache;
static MapTileCache g_map_tiles[128];

static const MapTileCache *MapTileColours(uint16_t tile) {
  MapTileCache *e = &g_map_tiles[(tile ^ tile >> 7 ^ tile >> 10) & 127];
  if (!e->valid || e->tile != tile) {
    uint16_t px[64];
    SmMap_TilePixels(tile, px);
    for (int i = 0; i < 64; i++) {
      const uint16_t c = px[i];
      e->rgb[i] = c ? RGB((c & 31) << 3, (c >> 5 & 31) << 3, (c >> 10 & 31) << 3) : 0;   // 0: transparent (RGB has alpha)
    }
    e->tile = tile, e->valid = true;
  }
  return e;
}

static void DrawMapTile(Surface s, int x, int y, uint16_t tile) {
  const MapTileCache *t = MapTileColours(tile);
  const int k = MAP_CELL / 8;
  int left, top, right, bottom;
  UiClipBounds(s, &left, &top, &right, &bottom);
  for (int sx = 0; sx < 8; sx++) {
    for (int dx = 0; dx < k; dx++) {
      const int xx = x + sx * k + dx;
      if (xx < left || xx >= right) continue;
      uint32_t *col = s.px + xx * s.h + (s.h - 1);
      for (int sy = 0; sy < 8; sy++) {
        const uint32_t c = t->rgb[sy * 8 + sx];
        if (!c) continue;
        for (int dy = 0; dy < k; dy++) {
          const int yy = y + sy * k + dy;
          if (yy >= top && yy < bottom) col[-yy] = c;
        }
      }
    }
  }
}

static int FloorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }
static int CeilDiv(int a, int b) { return -FloorDiv(-a, b); }

// One of the game's menu sprites (a refill, a boss, the ship, an arrow's name) at the
// map's scale. The source is the game's 8-px-per-cell picture: shrunk by averaging the
// opaque pixels each one covers, enlarged by repeating them. Clipped by the canvas clip.
static void DrawMapSprite(Surface s, const SmMapIcon *ic) {
  static SmMapSprite spr;   // 6 KB: keep it off the stack
  if (!SmMap_RenderSprite(ic->sprite, ic->chr, &spr)) return;
  const int cell = MAP_CELL;
  // Top-left of the image in map px.
  const int sx0 = ic->x + spr.x0, sy0 = ic->y + spr.y0;
  const int dx0 = FloorDiv(sx0 * cell, 8), dx1 = CeilDiv((sx0 + spr.w) * cell, 8);
  const int dy0 = FloorDiv(sy0 * cell, 8), dy1 = CeilDiv((sy0 + spr.h) * cell, 8);
  for (int dy = dy0; dy < dy1; dy++) {
    const int cy = MAP_Y0 + dy - g_scroll_y;
    if (cy < MAP_Y0 || cy >= MAP_VIEW_Y1) continue;
    int ya = FloorDiv(dy * 8, cell), yb = cell >= 8 ? ya + 1 : CeilDiv((dy + 1) * 8, cell);
    for (int dx = dx0; dx < dx1; dx++) {
      const int cx = MAP_X0 + dx - g_scroll_x;
      if (cx < MAP_X0 || cx >= MAP_X1) continue;
      const int xa = FloorDiv(dx * 8, cell), xb = cell >= 8 ? xa + 1 : CeilDiv((dx + 1) * 8, cell);
      int r = 0, g = 0, b = 0, opaque = 0, total = 0;
      for (int yy = ya; yy < yb; yy++) {
        for (int xx = xa; xx < xb; xx++) {
          total++;
          const int ix = xx - sx0, iy = yy - sy0;
          if (ix < 0 || iy < 0 || ix >= spr.w || iy >= spr.h) continue;
          const uint16_t c = spr.px[iy * kSmSpriteMaxW + ix];
          if (!c) continue;
          r += (c & 31) << 3; g += (c >> 5 & 31) << 3; b += (c >> 10 & 31) << 3;
          opaque++;
        }
      }
      if (opaque * 2 >= total && opaque > 0) UiFillRect(s, cx, cy, 1, 1, RGB(r / opaque, g / opaque, b / opaque));
    }
  }
}

#if DEBUG_TOOLS
// Outline of a room's own cells (not its box, which also covers blank cells and the
// cells of rooms drawn over it): an edge wherever the next cell is not the room's.
static void DrawRoomOutline(Surface s, const SmRoom *room, uint32_t color) {
  if (!room) return;
  const int cell = MAP_CELL, t = cell >= 8 ? 2 : 1;   // edge thickness, inside the cell
  for (int row = room->y + 1; row < room->y + 1 + room->h; row++) {
    for (int col = room->x; col < room->x + room->w; col++) {
      if (!SmMap_RoomOwnsCell(room, col, row)) continue;
      const int x = MapPxX(col), y = MapPxY(row);
      if (!SmMap_RoomOwnsCell(room, col - 1, row)) UiFillRect(s, x, y, t, cell, color);
      if (!SmMap_RoomOwnsCell(room, col + 1, row)) UiFillRect(s, x + cell - t, y, t, cell, color);
      if (!SmMap_RoomOwnsCell(room, col, row - 1)) UiFillRect(s, x, y, cell, t, color);
      if (!SmMap_RoomOwnsCell(room, col, row + 1)) UiFillRect(s, x, y + cell - t, cell, t, color);
    }
  }
}
#endif

#if DEBUG_TOOLS
// Where the warp's door is: its cell, with a thicker bar on the side its cap is on.
static void DrawDoorMark(Surface s, const SmWarpDoorMark *d) {
  const int cell = MAP_CELL, t = cell >= 8 ? 3 : 2;
  const int x = MapPxX(d->col), y = MapPxY(d->row);
  switch (d->side) {
  case 0: UiFillRect(s, x, y, t, cell, MAP_COL_DOOR); break;
  case 1: UiFillRect(s, x + cell - t, y, t, cell, MAP_COL_DOOR); break;
  case 2: UiFillRect(s, x, y, cell, t, MAP_COL_DOOR); break;
  default: UiFillRect(s, x, y + cell - t, cell, t, MAP_COL_DOOR); break;
  }
}
#endif

// Item marks over the map, as in Zero Mission: a big hollow ball on a cell with an item still to
// take, a small dot where every item was taken. The game's own map has a small dot on most item
// cells (TileItemDot); the hidden items have none, and with SPOILERS off they get a mark only once
// taken. `fill` is the cell's colour in the middle (0 if transparent), to hollow the ball with.
static uint32_t Bgr555ToRgb(uint16_t c) { return RGB((c & 31) << 3, (c >> 5 & 31) << 3, (c >> 10 & 31) << 3); }

static bool TileItemDot(uint16_t tile, uint32_t *col, uint32_t *fill) {
  uint16_t px[64];
  SmMap_TilePixels(tile, px);
  const uint16_t c = px[3 * 8 + 3];
  *fill = c ? Bgr555ToRgb(c) : 0;
  if (!c || px[3 * 8 + 4] != c || px[4 * 8 + 3] != c || px[4 * 8 + 4] != c) return false;
  // A dot: the 2x2 middle stands out from the ring around it (a filled cell does not).
  static const uint8_t kRing[] = { 2 * 8 + 3, 2 * 8 + 4, 5 * 8 + 3, 5 * 8 + 4, 3 * 8 + 2, 4 * 8 + 2, 3 * 8 + 5, 4 * 8 + 5 };
  for (unsigned i = 0; i < sizeof(kRing); i++)
    if (px[kRing[i]] == c) return false;
  *col = Bgr555ToRgb(c);
  *fill = px[2 * 8 + 3] ? Bgr555ToRgb(px[2 * 8 + 3]) : 0;
  return true;
}

// Whether the map shows a cell: been there, on the map its station gave, or SPOILERS.
static bool CellShown(int area, int col, int row, bool explored) {
  return explored || g_show_spoilers || SmMap_OnStationMap(area, col, row);
}

static void DrawItemMarks(Surface s, int area) {
  int n;
  const SmPickup *items = SmMap_Pickups(&n);
  const int cell = MAP_CELL;
  for (int i = 0; i < n; i++) {
    const SmPickup *it = &items[i];
    if (it->area != area) continue;
    bool first = true, left = false, taken = false;   // a cell can hold two items: one left makes it big
    for (int j = 0; j < n; j++) {
      if (items[j].area != area || items[j].col != it->col || items[j].row != it->row) continue;
      if (j < i) first = false;
      if (SmMap_PickupTaken(&items[j])) taken = true;
      else left = true;
    }
    if (!first) continue;
    bool exists, explored;
    SmMap_Cell(area, it->col, it->row, &exists, &explored);
    if (!exists || !CellShown(area, it->col, it->row, explored)) continue;
    const int x = MapPxX(it->col), y = MapPxY(it->row);
    if (x + cell <= MAP_X0 || x >= MAP_X1 || y + cell <= MAP_Y0 || y >= MAP_VIEW_Y1) continue;
    uint32_t col = COL_TEXT, fill = 0;
    if (!TileItemDot(SmMap_CellTile(area, it->col, it->row, explored), &col, &fill) && !g_show_spoilers) {
      if (!taken) continue;
      left = false;   // the hidden item's mark only says where one was found
    }
    if (left) {
      // A ring in the dot's colour, hollowed with the cell's own (which hides the game's small dot).
      const int d = (cell + 1) / 2, bx = x + (cell - d) / 2, by = y + (cell - d) / 2;
      if (fill) UiFillRect(s, bx + 1, by + 1, d - 2, d - 2, fill);
      if (d >= 4) {   // corners cut: a ball
        UiFillRect(s, bx + 1, by, d - 2, 1, col);
        UiFillRect(s, bx + 1, by + d - 1, d - 2, 1, col);
        UiFillRect(s, bx, by + 1, 1, d - 2, col);
        UiFillRect(s, bx + d - 1, by + 1, 1, d - 2, col);
      } else {
        UiFrameRect(s, bx, by, d, d, col);
      }
    } else {
      const int d = cell / 4, o = (cell - d) / 2;
      UiFillRect(s, x + o, y + o, d, d, col);
    }
  }
}

// The pause screen's pieces the frame is made of (tilemap entries of its BG2, $B6E000).
enum {
  kFrameGrid = 0x0812, kFrameTop = 0x28BE, kFrameTopEndL = 0x68BD, kFrameTopEndR = 0x28BD,
  kFrameTopLeft = 0x68BF, kFrameTopRight = 0x28BF, kFrameLeft = 0x68CF, kFrameRight = 0x28CF,
};
enum { kFrameMapBottom = 24 };   // the row of that tilemap with the bottom edge

static void DrawPauseTile(Surface s, int x, int y, uint16_t entry) {
  uint16_t px[64];
  SmMap_TilePixels(entry, px);
  for (int i = 0; i < 64; i++)
    if (px[i]) UiFillRect(s, x + i % 8, y + i / 8, 1, 1, Bgr555ToRgb(px[i]));
}

// The pause screen's 8x8 letters, `tall` times as high, in one colour. Only what the ROM has: digits, A-Z and . ? ! %;
// an accented letter is drawn without its accent. -1: it cannot be written.
static int GameGlyph(unsigned ch) {
  static const char kPlain[] = "AAAAAAACEEEEIIIIDNOOOOO*OUUUUY**AAAAAAACEEEEIIIIDNOOOOO*OUUUUY*Y";   // U+00C0 on
  if (ch >= 0xC0 && ch <= 0xFF) ch = (unsigned char)kPlain[ch - 0xC0];
  if (ch >= 'a' && ch <= 'z') ch -= 32;
  if (ch >= '0' && ch <= '9') return 4 + (int)ch - '0';
  if (ch >= 'A' && ch <= 'Z') return 0x30 + (int)ch - 'A';
  return ch == '%' ? 2 : ch == '.' ? 0x4A : ch == '?' ? 0x4B : ch == '!' ? 0x4C : -1;
}

static unsigned NextLatin1(const char **str) {
  const unsigned char *p = (const unsigned char *)*str;
  if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) return *str += 2, (p[0] & 0x1Fu) << 6 | (p[1] & 0x3Fu);
  return *str += 1, p[0];
}

static int GameTextWidth(const char *str) {
  int n = 0;
  while (*str) NextLatin1(&str), n++;
  return n * 8;
}

static void DrawGameText(Surface s, int x, int y, int tall, uint32_t col, const char *str) {
  for (; *str; x += 8) {
    const int g = GameGlyph(NextLatin1(&str));
    if (g < 0) continue;
    uint16_t px[64];
    SmMap_TilePixels((uint16_t)(0x0800 | g), px);
    const int up = g < 0x30 ? tall : 0;   // the digits sit a row lower than the letters
    for (int i = 0; i < 64; i++)   // the letter is the light colour, over an opaque black
      if ((px[i] & 31) + (px[i] >> 5 & 31) + (px[i] >> 10 & 31) > 36) UiFillRect(s, x + i % 8, y + i / 8 * tall - up, 1, tall, col);
  }
}

// `text` if the ROM's letters can write it all, else `fallback` (English).
static const char *GameTextOr(const char *text, const char *fallback) {
  for (const char *p = text; *p;) {
    const unsigned ch = NextLatin1(&p);
    if (ch != ' ' && GameGlyph(ch) < 0) return fallback;
  }
  return text;
}

// The sprite `id` of the pause screen at 1:1. Its palette: 0x0E00 the map icons', 0x0600 the arrows'.
static void DrawPauseSprite(Surface s, int x, int y, int id, uint16_t chr) {
  static SmMapSprite spr;
  if (!SmMap_RenderSprite(id, chr, &spr)) return;
  for (int yy = 0; yy < spr.h; yy++)
    for (int xx = 0; xx < spr.w; xx++) {
      const uint16_t c = spr.px[yy * kSmSpriteMaxW + xx];
      if (c) UiFillRect(s, x + spr.x0 + xx, y + spr.y0 + yy, 1, 1, Bgr555ToRgb(c));
    }
}

// The pause screen's frame around the columns x0..x1-1 and the rows y0..y1-1 (whole tiles), `title` in its top edge (NULL: none).
static void DrawFrame(Surface s, int x0, int x1, int y0, int y1, const char *title) {
  const int y = y0 - 8, mid = (x0 + x1) / 2, tw = title ? (GameTextWidth(title) + 8) / 16 * 8 : 0;   // whole tiles on both sides
  DrawPauseTile(s, x0 - 8, y, kFrameTopLeft);
  DrawPauseTile(s, x1, y, kFrameTopRight);
  for (int x = x0; x < x1; x += 8)
    if (!title || x < mid - tw - 32 || x >= mid + tw + 32) DrawPauseTile(s, x, y, kFrameTop);
  if (title) {
    DrawPauseTile(s, mid - tw - 32, y, kFrameTopEndL);
    DrawPauseTile(s, mid + tw + 24, y, kFrameTopEndR);
    DrawGameText(s, mid - GameTextWidth(title) / 2, y, 1, RGB(255, 255, 255), title);
  }
  for (int yy = y0; yy < y1; yy += 8) {
    DrawPauseTile(s, x0 - 8, yy, kFrameLeft);
    DrawPauseTile(s, x1, yy, kFrameRight);
  }
  const uint16_t *bottom = (const uint16_t *)RomPtr(0xB6E000 + kFrameMapBottom * 64);
  for (int x = x0 - 8; x <= x1; x += 8) DrawPauseTile(s, x, y1, bottom[x < x0 ? 0 : x == x1 ? 31 : 1]);
}

static void DrawMapFrame(Surface s, const char *title, bool arrows) {
  DrawFrame(s, MAP_X0, MAP_X1, MAP_Y0, MAP_VIEW_Y1, title);
  const int mid = (MAP_X0 + MAP_X1) / 2, y = MAP_Y0 - 8, tw = (GameTextWidth(title) + 8) / 16 * 8, x0 = mid - tw, x1 = mid + tw;
  g_map_name_x0 = x0, g_map_name_x1 = x1;
  for (int i = 0; arrows && i < 4; i++) {   // the arrows that change the area
    const uint32_t c = RGB(248, 176, 0);
    UiFillRect(s, x0 - 15 + i, y + 3 - i, 1, 1 + 2 * i, c);
    UiFillRect(s, x1 + 14 - i, y + 3 - i, 1, 1 + 2 * i, c);
  }
}

// ---- The windows' pieces: the frame over the whole screen under the clock, the game's buttons ----
enum { kWinY0 = 28, kWinY1 = 228 };
static void DrawWindow(Surface s, const char *title) {
  UiFillRect(s, 0, kWinY0 - 8, SCREEN_W, SCREEN_H - kWinY0 + 8, RGB(0, 0, 0));
  DrawFrame(s, MAP_X0, MAP_X1, kWinY0, kWinY1, title);
}

// A small one over the page, for a question.
static void DrawAskFrame(Surface s, int y1) {
  UiFillRect(s, 34, 66, 252, y1 + 8 - 60, RGB(0, 0, 0));
  DrawFrame(s, 48, 272, 76, y1, NULL);
}

// Small letters over the frame's bottom edge at `y`, their left end at `x`.
static void DrawEdgeText(Surface s, int x, int y, const char *t) {
  UiFillRect(s, x - 4, y, UiTextWidth(t, 1) + 8, 8, RGB(0, 0, 0));
  UiDrawText(s, x, y, 1, RGB(200, 200, 200), t);
}

// The ROM's letters can write it in `w` pixels.
static bool GameFits(const char *t, int w) { return GameTextOr(t, NULL) && GameTextWidth(t) <= w; }

// A button's label in the middle of it: the ROM's letters (`rom`), twice as tall if it is high enough, or the small ones.
static void DrawGameLabel(Surface s, Rect r, uint32_t ink, bool rom, const char *label) {
  const int tall = r.h >= 22 ? 2 : 1;
  if (rom) DrawGameText(s, r.x + (r.w - GameTextWidth(label)) / 2, r.y + (r.h - 8 * tall + 1) / 2, tall, ink, label);
  else UiDrawText(s, r.x + (r.w - UiTextWidth(label, 1)) / 2, r.y + (r.h - 6) / 2, 1, ink, label);
}

// The pause screen's button: lit, but with the buttons in use only the one picked. `hot`: waiting for its second tap.
static void DrawGameButtonAs(Surface s, Rect r, const char *label, bool rom, bool hot) {
  const bool lit = !g_focus_on || Focused(r);
  if (Focused(r)) g_focus_drawn = true;
  UiFillRect(s, r.x, r.y, r.w, r.h, lit ? RGB(152, 112, 200) : RGB(110, 110, 110));
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, lit ? RGB(60, 0, 130) : RGB(70, 70, 70));
  UiFillRect(s, r.x + 2, r.y + 2, r.w - 4, r.h - 4, Pressed(r) ? RGB(255, 255, 255) : hot ? RGB(224, 48, 24) : lit ? RGB(255, 181, 0) : RGB(145, 145, 145));
  DrawGameLabel(s, r, hot ? RGB(255, 255, 255) : lit ? RGB(0, 0, 0) : RGB(66, 66, 66), rom, label);
}
static void DrawGameButton(Surface s, Rect r, const char *label) { DrawGameButtonAs(s, r, label, GameFits(label, r.w - 6), false); }

// One of a window's tabs: the one shown lit.
static void DrawGameTab(Surface s, Rect r, const char *label, bool rom, bool on) {
  UiFillRect(s, r.x, r.y, r.w, r.h, on ? RGB(152, 112, 200) : RGB(82, 81, 82));
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, Pressed(r) ? RGB(255, 255, 255) : on ? RGB(255, 181, 0) : RGB(0, 0, 0));
  DrawGameLabel(s, r, on ? RGB(0, 0, 0) : RGB(200, 200, 200), rom, label);
}

// The grid behind the map, scrolled with it by (ox, oy).
static void DrawMapGrid(Surface s, int ox, int oy) {
  uint16_t px[64];
  uint32_t col[64];
  SmMap_TilePixels(kFrameGrid, px);
  for (int i = 0; i < 64; i++) col[i] = px[i] ? Bgr555ToRgb(px[i]) : RGB(0, 0, 0);
  for (int x = MAP_X0; x < MAP_X1; x++) {
    uint32_t *p = s.px + x * s.h + (s.h - 1 - MAP_Y0);
    const uint32_t *c = &col[(x - MAP_X0 + ox) & 7];
    for (int y = 0; y < MAP_H; y++) p[-y] = c[((y + oy) & 7) * 8];
  }
}

// A door on the wall it is on, in its colour, over a dark edge (red on Norfair's pink would not show). A blue one, which
// any shot opens, is thinner and has no edge.
static void DrawDoor(Surface s, const SmDoor *d, SmDoorColor color) {
  static const uint32_t kCol[] = {   // by SmDoorColor
    RGB(184, 184, 184), RGB(255, 208, 0), RGB(56, 255, 80), RGB(255, 48, 48), RGB(72, 144, 255),
  };
  const bool blue = color == kSmDoorBlue;
  const int cell = MAP_CELL, t = blue ? cell / 8 : cell / 4, len = cell / 2, off = (cell - len) / 2, e = blue ? 0 : cell / 8;
  const int x = MapPxX(d->col), y = MapPxY(d->row);
  Rect r;
  switch (d->side) {
  case kSmDoorRight:  r = (Rect){ x + cell - t, y + off, t, len }; break;
  case kSmDoorLeft:   r = (Rect){ x, y + off, t, len }; break;
  case kSmDoorBottom: r = (Rect){ x + off, y + cell - t, len, t }; break;
  default:            r = (Rect){ x + off, y, len, t }; break;
  }
  if (r.w < r.h) UiFillRect(s, d->side == kSmDoorRight ? r.x - e : r.x, r.y - e, r.w + e, r.h + 2 * e, RGB(0, 0, 0));
  else UiFillRect(s, r.x - e, d->side == kSmDoorBottom ? r.y - e : r.y, r.w + 2 * e, r.h + e, RGB(0, 0, 0));
  UiFillRect(s, r.x, r.y, r.w, r.h, kCol[color]);
}

static bool DoorShown(const SmDoor *d, int area) {
  if (d->room->area != area) return false;
  bool exists = false, explored = false;
  SmMap_Cell(area, d->col, d->row, &exists, &explored);
  return exists && (explored || g_show_spoilers);
}

// Whether the other side of the wall has a shown door that is locked: its colour says it all.
static bool LockedAcross(const SmDoor *d, int area) {
  static const int8_t kDx[4] = { 1, -1, 0, 0 }, kDy[4] = { 0, 0, 1, -1 };   // by SmDoorSide
  int n;
  const SmDoor *o = SmMap_Doors(&n);
  for (int i = 0; i < n; i++, o++)
    if (o->col == d->col + kDx[d->side] && o->row == d->row + kDy[d->side] && o->side == (d->side ^ 1) &&
        DoorShown(o, area) && SmMap_DoorLocked(o)) return true;
  return false;
}

// The doors: the blue ones, then over them those that need something to open, in their colour (blue once opened). Only
// in the cells the player has been to; with SPOILERS, in every cell the map shows.
static void DrawDoors(Surface s, int area) {
  int n;
  const SmDoor *doors = SmMap_BlueDoors(&n);
  for (int i = 0; i < n; i++)
    if (DoorShown(&doors[i], area) && !LockedAcross(&doors[i], area)) DrawDoor(s, &doors[i], kSmDoorBlue);
  doors = SmMap_Doors(&n);
  for (int pass = 0; pass < 2; pass++)   // the same door may be there in more than one state of its room
    for (int i = 0; i < n; i++) {
      if (!DoorShown(&doors[i], area) || SmMap_DoorLocked(&doors[i]) != (pass == 1)) continue;
      DrawDoor(s, &doors[i], pass ? (SmDoorColor)doors[i].color : kSmDoorBlue);
    }
}

// Samus's mark: the pause screen's own, a square that opens into its corners, every 15 frames. The pixels under it are
// kept, so a blink rewrites only its rectangle (LiveUpdate) instead of the whole screen.
enum { kMarkSize = 16, kMarkSpriteOn = 0x5F, kMarkSpriteOff = 0x61 };   // drawn from the corner of an 8 px cell
static struct {
  int cx, cy;      // its middle
  Rect r;          // clipped to the canvas
  bool valid, on;
  uint32_t under[kMarkSize * kMarkSize];
} g_mark;

static void MarkSet(Surface s, bool on) {
  const Rect r = g_mark.r;
  for (int x = 0; x < r.w; x++)
    for (int y = 0; y < r.h; y++) s.px[(r.x + x) * s.h + (s.h - 1 - (r.y + y))] = g_mark.under[x * kMarkSize + y];
  UiClipX(r.x, r.x + r.w), UiClipY(r.y, r.y + r.h);
  DrawPauseSprite(s, g_mark.cx - 4, g_mark.cy - 4, on ? kMarkSpriteOn : kMarkSpriteOff, 0x0E00);
  UiNoClip();
  g_mark.on = on;
}

static void MarkInit(Surface s, int cx, int cy, bool on) {
  Rect r = { cx - kMarkSize / 2, cy - kMarkSize / 2, kMarkSize, kMarkSize };
  if (r.x < MAP_X0) r.w -= MAP_X0 - r.x, r.x = MAP_X0;
  if (r.y < MAP_Y0) r.h -= MAP_Y0 - r.y, r.y = MAP_Y0;
  if (r.x + r.w > MAP_X1) r.w = MAP_X1 - r.x;
  if (r.y + r.h > MAP_VIEW_Y1) r.h = MAP_VIEW_Y1 - r.y;
  if (r.w <= 0 || r.h <= 0) return;
  g_mark.r = r, g_mark.cx = cx, g_mark.cy = cy;
  for (int x = 0; x < r.w; x++)
    for (int y = 0; y < r.h; y++) g_mark.under[x * kMarkSize + y] = s.px[(r.x + x) * s.h + (s.h - 1 - (r.y + y))];
  g_mark.valid = true;
  MarkSet(s, on);
}

// The map a station gives fades in over the one there was, kept in `old`.
enum { kMapFadeFrames = 24, kMapFadeStep = 2 };
static struct { bool asked, drawing_old; uint32_t *old; uint32_t start, drawn; } g_map_fade;

static uint32_t *MapCanvasColumn(Surface s, int x) { return s.px + (MAP_X0 + x) * s.h + (s.h - MAP_VIEW_Y1); }

static void DrawMap(Surface s, const UiPerf *p);
static void MapFadeKeepOld(Surface s, const UiPerf *p) {
  g_map_fade.asked = false;
  if (!g_map_fade.old) g_map_fade.old = malloc(MAP_W * MAP_H * sizeof(uint32_t));
  if (!g_map_fade.old) return;   // no memory: it just appears
  const int c0 = g_map_shown.c0, c1 = g_map_shown.c1, r0 = g_map_shown.r0, r1 = g_map_shown.r1;
  SmMap_HideStation(true);
  g_map_fade.drawing_old = true;
  DrawMap(s, p);
  g_map_fade.drawing_old = false;
  SmMap_HideStation(false);
  g_map_shown.c0 = c0, g_map_shown.c1 = c1, g_map_shown.r0 = r0, g_map_shown.r1 = r1;
  for (int x = 0; x < MAP_W; x++) memcpy(g_map_fade.old + x * MAP_H, MapCanvasColumn(s, x), MAP_H * sizeof(uint32_t));
  g_map_fade.start = p->frames;
}

static void MapFadeBlend(Surface s, uint32_t frames) {
  if (!g_map_fade.old || g_map_fade.drawing_old) return;
  g_map_fade.drawn = frames;
  const uint32_t at = frames - g_map_fade.start;
  if (at >= kMapFadeFrames) {
    free(g_map_fade.old);
    g_map_fade.old = NULL;
    return;
  }
  const uint32_t w = at * 256 / kMapFadeFrames, v = 256 - w;
  for (int x = 0; x < MAP_W; x++) {
    const uint32_t *old = g_map_fade.old + x * MAP_H;
    uint32_t *px = MapCanvasColumn(s, x);
    for (int y = 0; y < MAP_H; y++) {
      const uint32_t a = old[y], b = px[y];
      if (a != b) px[y] = (((a >> 8 & 0xFF00FF) * v + (b >> 8 & 0xFF00FF) * w) & 0xFF00FF00) | (((a & 0xFF00FF) * v + (b & 0xFF00FF) * w) >> 8 & 0xFF00FF);
    }
  }
}

static void PartAdd(Rect r);

// The map page's view, in steps that MapViewStep can also run one per frame: what is shown and where (MapPrep), the
// grid, the cells, then the sprites, item marks and doors over them.
typedef struct { int area; int min_c, max_c, min_r, max_r; bool samus_here; int sc, sr; } MapCtx;

static void MapPrep(Surface s, const UiPerf *p, MapCtx *m) {
  const int area = ShownMapArea();
  m->area = area;
  // SPOILERS on: the whole area, secret rooms included, what was not visited in the colour a map station gives. Only
  // drawn so: the game's map data is not touched, and switching SPOILERS off brings back what was there.
  int min_c = kSmMapCols, max_c = -1, min_r = kSmMapRows, max_r = -1;   // shown cells
  for (int row = 1; row < kSmMapRows; row++) {
    for (int col = 0; col < kSmMapCols; col++) {
      bool exists, explored;
      SmMap_Cell(area, col, row, &exists, &explored);
      if (!exists || !CellShown(area, col, row, explored)) continue;
      if (col < min_c) min_c = col;
      if (col > max_c) max_c = col;
      if (row < min_r) min_r = row;
      if (row > max_r) max_r = row;
    }
  }
  m->min_c = min_c, m->max_c = max_c, m->min_r = min_r, m->max_r = max_r;
  if (max_c >= 0) g_map_shown.c0 = min_c, g_map_shown.c1 = max_c, g_map_shown.r0 = min_r, g_map_shown.r1 = max_r;
  else g_map_shown.c0 = g_map_shown.c1 = kSmMapCols / 2, g_map_shown.r0 = g_map_shown.r1 = kSmMapRows / 2;

  // The view sits on Samus when she is in this area, else on the middle of what the area shows, until it is moved.
  int sa;
  m->samus_here = SmMap_SamusCell(&sa, &m->sc, &m->sr) && sa == area;
  if (!g_map_fade.drawing_old) {   // that one where the new map will be
    if (g_map_centre) {
      if (m->samus_here) MapCentreOn(m->sc, m->sr);
      else MapCentreOn((g_map_shown.c0 + g_map_shown.c1) / 2, (g_map_shown.r0 + g_map_shown.r1) / 2);
    }
    MapClampScroll();
    if (g_map_fade.asked) MapFadeKeepOld(s, p);
  }
}

static void MapPaintCells(Surface s, const MapCtx *m) {
  UiClipX(MAP_X0, MAP_X1), UiClipY(MAP_Y0, MAP_VIEW_Y1);
  for (int row = m->min_r; row <= m->max_r; row++) {
    const int y = MapPxY(row);
    if (y + MAP_CELL <= MAP_Y0 || y >= MAP_VIEW_Y1) continue;
    for (int col = m->min_c; col <= m->max_c; col++) {
      const int x = MapPxX(col);
      if (x + MAP_CELL <= MAP_X0 || x >= MAP_X1) continue;
      bool exists, explored;
      SmMap_Cell(m->area, col, row, &exists, &explored);
      if (!exists || !CellShown(m->area, col, row, explored)) continue;
      DrawMapTile(s, x, y, SmMap_CellTile(m->area, col, row, explored));
    }
  }
  UiNoClip();
}

static void MapPaintOverlays(Surface s, const MapCtx *m) {
  UiClipX(MAP_X0, MAP_X1), UiClipY(MAP_Y0, MAP_VIEW_Y1);
  // The sprites the game puts over the pause map. The list is in the game's order, where an
  // earlier one is on top, so draw it backwards.
  SmMapIcon icons[kSmMapMaxIcons];
  const int icon_count = SmMap_Icons(m->area, icons, kSmMapMaxIcons);
  for (int i = icon_count - 1; i >= 0; i--) DrawMapSprite(s, &icons[i]);
  DrawItemMarks(s, m->area);
  DrawDoors(s, m->area);
#if DEBUG_TOOLS
  const SmRoom *picked = SelectedRoom(m->area);
  if (picked) {   // the room picked for a warp, and the door the warp will use
    DrawRoomOutline(s, picked, MAP_COL_SELECT);
    SmWarpDoorMark door;
    if (SmWarp_DoorOnMap(picked, g_warp_door, &door)) DrawDoorMark(s, &door);
  }
#endif
  for (int dir = 0; dir < 4; dir++) {
    static const uint8_t kSprite[4] = { 5, 4, 6, 7 };
    const Rect r = MapArrowRect(dir);
    if (MapMore(dir)) DrawPauseSprite(s, r.x + r.w / 2, r.y + r.h / 2, kSprite[dir], 0x0600);
  }
  UiNoClip();
}

static void DrawMap(Surface s, const UiPerf *p) {
  MapCtx m;
  MapPrep(s, p, &m);
  const int area = m.area;
  DrawMapFrame(s, GameTextOr(TrArea(area), kSmAreaNames[area]), true);
  DrawMapGrid(s, g_scroll_x, g_scroll_y);
  MapPaintCells(s, &m);
  g_mark.valid = false;
  MapPaintOverlays(s, &m);
  MapFadeBlend(s, p->frames);
  if (m.samus_here) MarkInit(s, MapPxX(m.sc) + MAP_CELL / 2, MapPxY(m.sr) + MAP_CELL / 2, (p->frames / 15) & 1);
#if DEBUG_TOOLS
  const SmRoom *picked = SelectedRoom(area);
#endif

  {   // the items taken, on the frame's bottom edge
    int all[kSmPickupKinds], got[kSmPickupKinds], sum_all = 0, sum_got = 0;
    SmMap_PickupCounts(area, all, got);
    for (int k = 0; k < kSmPickupKinds; k++) sum_all += all[k], sum_got += got[k];
    char buf[16];
    if (g_show_spoilers) snprintf(buf, sizeof(buf), "%d/%d", sum_got, sum_all);
    else snprintf(buf, sizeof(buf), "%d", sum_got);
    const Rect r = ItemsRect();
    const uint32_t col = Pressed(r) ? RGB(248, 176, 0) : RGB(255, 255, 255);
    UiFillRect(s, r.x, MAP_VIEW_Y1, 18 + GameTextWidth(buf), 8, RGB(0, 0, 0));
    UiFillRect(s, r.x + 5, MAP_VIEW_Y1 + 1, 4, 6, col);   // a ball
    UiFillRect(s, r.x + 4, MAP_VIEW_Y1 + 2, 6, 4, col);
    DrawGameText(s, r.x + 14, MAP_VIEW_Y1, 1, col, buf);
    for (const char *c = buf; *c; c++)   // the ROM has no such sign
      if (*c == '/')
        for (int i = 0; i < 6; i++) UiFillRect(s, r.x + 14 + (int)(c - buf) * 8 + 5 - i * 3 / 4, MAP_VIEW_Y1 + 1 + i, 2, 1, col);
  }

#if DEBUG_TOOLS
  if (picked) {
    const int doors = SmWarp_DoorCount(picked);
    UiFillRect(s, MAP_X0, 172, MAP_W, 28, RGB(0, 0, 0));
    UiDrawTextf(s, 12, 174, MAP_COL_SELECT, "ROOM %04X  %dX%d AT %d,%d  DOORS %d", picked->header, picked->w, picked->h, picked->x, picked->y, doors);
    if (doors > 0) {
      UiDrawBoxLabel(s, WarpRect(), COL_TAB_ON, COL_BOX_EDGE, COL_TEXT, Pressed(WarpRect()), "WARP HERE");
      char buf[32];
      snprintf(buf, sizeof(buf), "DOOR %d/%d", g_warp_door + 1, doors);
      UiDrawBoxLabel(s, DoorRect(), doors > 1 ? COL_BTN : COL_FAINT, COL_BORDER, COL_TEXT, Pressed(DoorRect()), buf);
    } else {
      UiDrawText(s, 12, 188, 1, COL_WARN, "NO DOOR LEADS TO THIS ROOM");
    }
  }
#endif
}

// ---- Status tab -----------------------------------------------------------------
// A tap on an ammo panel, the grapple or the X-ray selects it as SELECT would (Hud_RequestSelect);
// a tap on what is selected drops it, like Y.
// In DEBUG_TOOLS builds it is also where the cheats live, as in mzm: with FN on (the small
// button beside ALL, it stays on until tapped again) a tap on an item or beam adds or removes
// it instead; ALL (the free item cell) gives every item and beam, GOD and MAX sit next to the
// energy, and the map-station boxes unlock an area's map (so any room can be picked for a warp).

static Rect ReserveModeRect(void) { return (Rect){ 254, 29, 54, 14 }; }   // AUTO / MANUAL
static Rect AmmoRect(int i) { return (Rect){ 8 + i * 103, 73, 98, 26 }; }
static Rect ItemRect(int i) { return (Rect){ 8 + (i % 4) * 77, 111 + (i / 4) * 14, 74, 13 }; }
static Rect BeamRect(int i) { return (Rect){ 8 + i * 61, 165, 58, 13 }; }
static Rect StationRect(int i) { return (Rect){ 8 + i * 51, 191, 49, 14 }; }

#if DEBUG_TOOLS
static Rect GodRect(void) { return (Rect){ 254, 48, 26, 16 }; }
static Rect MaxRect(void) { return (Rect){ 282, 48, 26, 16 }; }
// The free cell after the last item: ALL, and FN at its right end.
static Rect AllRect(void) { const Rect r = ItemRect(kSmItemCount); return (Rect){ r.x, r.y, r.w - 28, r.h }; }
static Rect FnRect(void) { const Rect r = ItemRect(kSmItemCount); return (Rect){ r.x + r.w - 26, r.y, 26, r.h }; }
static bool g_status_fn;   // FN: item and beam taps edit instead of selecting (not saved)
#define COL_FN RGB(255, 140, 40)

static void DrawCheatButton(Surface s, Rect r, bool on, const char *label) {
  UiDrawBoxLabel(s, r, on ? RGB(110, 85, 20) : RGB(24, 34, 52), on ? RGB(255, 220, 90) : RGB(60, 90, 140),
                 on ? RGB(255, 220, 90) : RGB(150, 190, 230), Pressed(r), label);
}
#endif

// The game time, the only thing on the STATUS tab that changes every second: redrawn on its own (LiveUpdate).
static const Rect kStatusTimeRect = { 224, 210, 96, 9 };
static uint32_t g_time_drawn;

static uint32_t GameTimeKey(void) {
  return (uint32_t)game_time_hours << 16 | (uint32_t)game_time_minutes << 8 | (uint32_t)game_time_seconds;
}

static void DrawStatusTime(Surface s) {
  const Rect r = kStatusTimeRect;
  UiFillRect(s, r.x, r.y, r.w, r.h, COL_BG);
  UiDrawTextf(s, 224, 211, COL_DIM, "%02u:%02u:%02u", (unsigned)game_time_hours, (unsigned)game_time_minutes,
              (unsigned)game_time_seconds);
  g_time_drawn = GameTimeKey();
}

// The corner mark of what a stylus tap selects (an ammo panel, the grapple, the X-ray): a small
// folded corner at the bottom right, bright when SELECT would take it now, dim when not (no ammo,
// switched off). Nothing on what Samus does not have yet.
static void DrawTapMark(Surface s, Rect r, bool ready) {
  const uint32_t c = ready ? COL_ACCENT : COL_FAINT;
  for (int i = 0; i < 6; i++) UiFillRect(s, r.x + r.w - 2 - i, r.y + r.h - 7 + i, i + 1, 1, c);
}

// A HUD item on STATUS has two looks: marked (a tinted body: the one chosen) and active (a double
// yellow frame: the one the game uses now, its HUD highlight). With the original controls they are
// the same item, SELECT's. With the modern ones (modern_controls.h) the marked one is the missile kind
// R + X fires (the game's HUD draws it too, g_rtl_hud_marked) and the active one what a button holds.
#define COL_HUD_MARKED RGB(48, 44, 14)
static bool StatusHudMarked(int item) {
  return ModernControls_On() ? (g_rtl_hud_marked >> item & 1) != 0 : Hud_Selected() == item;
}
static bool StatusHudActive(int item) { return Hud_Selected() == item; }
// With the modern controls a tap only marks the missile kind; the other items are the buttons' job.
static bool StatusHudTappable(int item) {
  return !ModernControls_On() || item == kSmHudMissiles || item == kSmHudSupers;
}

// A long press on an item or a beam switches it on or off, as the pause menu's equipment screen does
// (Equip_RequestToggle): a bar fills along the cell's bottom while it is held, and the switch is asked
// for once when it is full. Lifting or sliding off the cell before that does nothing.
static bool g_start_paused;
enum { kEquipHoldMs = 500 };
typedef struct { bool active, fired, beam; int index; u64 t0; } EquipHold;
static EquipHold g_equip_hold;
static Rect EquipHoldRect(void) { return g_equip_hold.beam ? BeamRect(g_equip_hold.index) : ItemRect(g_equip_hold.index); }

static void DrawEquipHold(Surface s, Rect r, bool beam, int index) {
  if (!g_equip_hold.active || g_equip_hold.beam != beam || g_equip_hold.index != index) return;
  const u64 t = osGetTime() - g_equip_hold.t0;
  const int w = g_equip_hold.fired || t >= kEquipHoldMs ? r.w : (int)((u64)r.w * t / kEquipHoldMs);
  UiFillRect(s, r.x, r.y + r.h - 2, w, 2, COL_ACCENT);
}

// The "?" beside ITEMS: what a tap or a long press does on the tab (MODAL_STATUS_HELP).
static Rect StatusHelpRect(void) { return (Rect){ 286, 99, 26, 11 }; }

static void DrawHudActiveFrame(Surface s, Rect r) {
  UiFrameRect(s, r.x, r.y, r.w, r.h, COL_WARN);
  UiFrameRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, COL_WARN);
}

// The HUD's own icons: 2bpp BG3 tiles at $9AB200 laid out as the game puts them in its HUD
// (kHudTilemaps_Missiles, sm_80.c: rows of `w` tiles, flip bits included), coloured with the HUD's
// palettes (BG3 palette 5, 4 when highlighted) from the game's palette buffer. Outside of gameplay
// that buffer holds other screens' colours, so the last ones seen in a room are kept.
enum { kHudIconMissiles, kHudIconSupers, kHudIconPowerBombs, kHudIconGrapple, kHudIconXray };
static const struct { int w, h; uint16_t t[6]; } kHudIcons[] = {
  { 3, 2, { 0x344B, 0x3449, 0x744B, 0x344C, 0x344A, 0x744C } },
  { 2, 2, { 0x3434, 0x7434, 0x3435, 0x7435 } },
  { 2, 2, { 0x3436, 0x7436, 0x3437, 0x7437 } },
  { 2, 2, { 0x3438, 0x7438, 0x3439, 0x7439 } },
  { 2, 2, { 0x343A, 0x743A, 0x343B, 0x743B } },
};

static void DrawHudIcon(Surface s, int x, int y, int icon, bool highlight, bool dim) {
  static uint16_t pal[2][4] = { { 0, 0x7FFF, 0x4A52, 0x2108 }, { 0, 0x6318, 0x3DEF, 0x18C6 } };
  if (game_state == 0x08 && (palette_buffer[4 * 4 + 1] | palette_buffer[5 * 4 + 1])) {
    memcpy(pal[0], &palette_buffer[4 * 4], sizeof(pal[0]));
    memcpy(pal[1], &palette_buffer[5 * 4], sizeof(pal[1]));
  }
  const uint16_t *p = pal[highlight ? 0 : 1];
  for (int ty = 0; ty < kHudIcons[icon].h; ty++) {
    for (int tx = 0; tx < kHudIcons[icon].w; tx++) {
      const uint16_t t = kHudIcons[icon].t[ty * kHudIcons[icon].w + tx];
      const uint8_t *gfx = RomPtr(0x9AB200 + (t & 0x3FF) * 16);
      for (int py = 0; py < 8; py++) {
        const uint8_t *row = gfx + ((t & 0x8000) ? 7 - py : py) * 2;
        for (int px = 0; px < 8; px++) {
          const int bit = (t & 0x4000) ? px : 7 - px;
          const int c = (row[0] >> bit & 1) | (row[1] >> bit & 1) << 1;
          if (!c) continue;
          const uint16_t v = p[c];
          UiFillRect(s, x + tx * 8 + px, y + ty * 8 + py, 1, 1,
                     dim ? COL_FAINT : RGB((v & 31) << 3, (v >> 5 & 31) << 3, (v >> 10 & 31) << 3));
        }
      }
    }
  }
}

static void DrawStatus(Surface s) {
  const unsigned health = samus_health, max_health = samus_max_health;

  // Energy panel, three rows: a label on the left, its picture on the right.
  //   ENERGY      energy tanks (yellow)          [AUTO]
  //   247/499     the current tank's bar          GOD MAX
  //   RESERVE     reserve tanks (grey) 160/300
  // The reserve row only once Samus has a reserve tank. Those hold 100 each, filled by the energy
  // picked up beyond the maximum, so one can be part full: each fills from the left in proportion
  // (9 px = 100). AUTO pours them in when the energy runs out, MANUAL from the pause menu; the
  // button switches it as the pause menu does (Hud_ToggleReserveMode).
  UiFillRect(s, 8, 26, 304, 44, COL_PANEL);
  UiFrameRect(s, 8, 26, 304, 44, COL_BORDER);
  UiDrawText(s, 14, 30, 1, COL_DIM, Tr(kStrEnergy));
  {
    char big[8];
    snprintf(big, sizeof(big), "%u", health);
    UiDrawText(s, 14, 40, 2, COL_ENERGY, big);
    UiDrawTextf(s, 14 + UiTextWidth(big, 2) + 1, 47, COL_DIM, "/%u", max_health);
  }
  const unsigned tanks = max_health >= 199 ? (max_health - 99) / 100 : 0;
  const unsigned full = health >= 100 ? health / 100 : 0;
  for (unsigned i = 0; i < tanks && i < 14; i++) {
    const int x = 96 + (int)i * 11;
    if (i < full) UiFillRect(s, x, 30, 9, 9, COL_ENERGY);
    else UiFrameRect(s, x, 30, 9, 9, COL_FAINT);
  }
  UiDrawBar(s, 96, 43, 152, 7, (int)(health % 100), 99, COL_ENERGY);
  if (samus_max_reserve_health) {
    UiDrawText(s, 14, 57, 1, COL_DIM, Tr(kStrReserve));
    const unsigned rtanks = samus_max_reserve_health / 100, rhealth = samus_reserve_health;
    unsigned i = 0;
    for (; i < rtanks && i < 4; i++) {
      const int x = 96 + (int)i * 11;
      const unsigned in = rhealth >= (i + 1) * 100 ? 100 : rhealth > i * 100 ? rhealth - i * 100 : 0;
      UiFrameRect(s, x, 56, 9, 9, COL_FAINT);
      if (in) UiFillRect(s, x, 56, ((int)in * 9 + 50) / 100 > 0 ? ((int)in * 9 + 50) / 100 : 1, 9, RGB(190, 196, 212));
    }
    UiDrawTextf(s, 96 + (int)i * 11 + 4, 57, COL_TEXT, "%u/%u", rhealth, (unsigned)samus_max_reserve_health);
    const Rect mr = ReserveModeRect();
    const bool manual = reserve_health_mode == 2;
    UiDrawBoxLabel(s, mr, COL_BOX, COL_BOX_EDGE, manual ? COL_TEXT : COL_RESERVE, Pressed(mr), Tr(manual ? kStrManual : kStrAuto));
  }
#if DEBUG_TOOLS
  DrawCheatButton(s, GodRect(), g_cheats.invincible, "GOD");
  DrawCheatButton(s, MaxRect(), g_cheats.max_mode, "MAX");
#endif

  // Ammo panels.
  static const uint32_t kAmmoCol[3] = { COL_MISSILE, COL_SUPER, COL_PBOMB };
  const unsigned cur[3] = { samus_missiles, samus_super_missiles, samus_power_bombs };
  const unsigned max[3] = { samus_max_missiles, samus_max_super_missiles, samus_max_power_bombs };
  for (int i = 0; i < 3; i++) {
    const Rect ar = AmmoRect(i);
    const int x = ar.x;
    // Missiles 1, super missiles 2, power bombs 3, marked and active as above. The top screen's HUD
    // can be hidden while this tab is open, so it shows here.
    UiFillRect(s, x, 73, 98, 26, StatusHudMarked(kSmHudMissiles + i) ? COL_HUD_MARKED : COL_PANEL);
    UiFrameRect(s, x, 73, 98, 26, COL_BORDER);
    if (StatusHudActive(kSmHudMissiles + i)) DrawHudActiveFrame(s, ar);
    // The HUD's icon on the left (grey while Samus has none), the count and its bar beside it.
    if (max[i] || g_show_spoilers)
      DrawHudIcon(s, x + 4 + (24 - kHudIcons[i].w * 8) / 2, 78, kHudIconMissiles + i, StatusHudActive(kSmHudMissiles + i), !max[i]);
    if (max[i] || g_show_spoilers) UiDrawTextf(s, x + 32, 77, max[i] ? COL_TEXT : COL_FAINT, "%u/%u", cur[i], max[i]);
    else UiDrawText(s, x + 32, 77, 1, COL_FAINT, "---");
    UiDrawBar(s, x + 32, 88, 60, 7, (int)cur[i], (int)max[i], kAmmoCol[i]);
    if (max[i] && StatusHudTappable(kSmHudMissiles + i)) DrawTapMark(s, ar, ModernControls_On() || cur[i] > 0);
  }

  // Items: green = equipped, yellow = collected but switched off, dim = missing.
  UiDrawText(s, 8, 102, 1, COL_DIM, Tr(kStrItems));
  for (int i = 0; i < kSmItemCount; i++) {
    const Rect r = ItemRect(i);
    const bool have = (collected_items & kSmItems[i].mask) != 0;
    const bool on = (Equip_Items() & kSmItems[i].mask) != 0;
    // The grapple beam (4) and the X-ray scope (5) are HUD items too.
    const int hud = kSmItems[i].mask == 0x4000 ? kSmHudGrapple : kSmItems[i].mask == 0x8000 ? kSmHudXray : -1;
    UiFillRect(s, r.x, r.y, r.w, r.h, Pressed(r) ? COL_PRESSED : hud >= 0 && StatusHudMarked(hud) ? COL_HUD_MARKED : COL_PANEL);
    UiDrawText(s, r.x + 4, r.y + 3, 1, have ? (on ? COL_GOOD : COL_WARN) : COL_FAINT, have || g_show_spoilers ? TrItem(i) : "---");
#if DEBUG_TOOLS
    if (g_status_fn) UiFrameRect(s, r.x, r.y, r.w, r.h, COL_FN);
#endif
    if (hud >= 0 && have && StatusHudTappable(hud)) DrawTapMark(s, r, on);
    if (hud >= 0 && StatusHudActive(hud)) DrawHudActiveFrame(s, r);
    DrawEquipHold(s, r, false, i);
  }
  UiDrawBoxLabel(s, StatusHelpRect(), COL_BOX, COL_BOX_EDGE, COL_ACCENT, Pressed(StatusHelpRect()), "?");
#if DEBUG_TOOLS
  {
    bool all = true;
    for (int i = 0; i < kSmItemCount; i++) all &= (collected_items & kSmItems[i].mask) != 0;
    for (int i = 0; i < kSmBeamCount; i++) all &= (collected_beams & kSmBeams[i].mask) != 0;
    DrawCheatButton(s, AllRect(), all, "ALL");
    const Rect fr = FnRect();
    UiDrawBoxLabel(s, fr, g_status_fn ? RGB(110, 55, 10) : RGB(24, 34, 52), g_status_fn ? COL_FN : RGB(60, 90, 140),
                   g_status_fn ? COL_FN : RGB(150, 190, 230), Pressed(fr), "FN");
  }
#endif
  UiDrawText(s, 8, 156, 1, COL_DIM, Tr(kStrBeams));
  for (int i = 0; i < kSmBeamCount; i++) {
    const Rect r = BeamRect(i);
    const bool have = (collected_beams & kSmBeams[i].mask) != 0;
    const bool on = (Equip_Beams() & kSmBeams[i].mask) != 0;
    UiFillRect(s, r.x, r.y, r.w, r.h, Pressed(r) ? COL_PRESSED : COL_PANEL);
    UiDrawText(s, r.x + 4, r.y + 3, 1, have ? (on ? COL_GOOD : COL_WARN) : COL_FAINT, have || g_show_spoilers ? TrBeam(i) : "---");
#if DEBUG_TOOLS
    if (g_status_fn) UiFrameRect(s, r.x, r.y, r.w, r.h, COL_FN);
#endif
    DrawEquipHold(s, r, true, i);
  }

  // Map stations (Ceres has none). Debug builds: grey none, green used, purple forced,
  // orange every cell explored.
  UiDrawText(s, 8, 182, 1, COL_DIM, Tr(kStrMapStations));
#if DEBUG_TOOLS
  UiDrawText(s, 20 + UiTextWidth(Tr(kStrMapStations), 1), 182, 1, COL_FAINT, "TAP: MAP > EXPLORED > REAL");
#endif
  for (int i = 0; i < 6; i++) {
    const Rect r = StationRect(i);
    const SmMapDebugState st = SmMap_DebugState(i);
    uint32_t body = RGB(22, 26, 38), edge = RGB(45, 52, 70), text = COL_FAINT;
    if (st == kSmMapDebug_Explored) { body = RGB(70, 45, 15); edge = RGB(255, 170, 60); text = COL_TEXT; }
    else if (st == kSmMapDebug_Station) { body = RGB(45, 30, 70); edge = RGB(170, 110, 240); text = COL_TEXT; }
    else if (SmMap_HasMapStation(i)) { body = RGB(18, 62, 32); edge = RGB(70, 220, 110); text = COL_TEXT; }
    UiDrawBoxLabel(s, r, body, edge, text, Pressed(r), TrAreaShort(i));
  }

  // Where and how long.
  const unsigned area = area_index < 8 ? area_index : 7;
  UiDrawTextf(s, 8, 211, COL_TEXT, "%s  %s %02X", TrArea(area), Tr(kStrRoom), (unsigned)room_index);
  DrawStatusTime(s);
}

// What a tap selects: the HUD item, or -1.
static int StatusHudItemAt(int x, int y) {
  for (int i = 0; i < 3; i++)
    if (UiIn(AmmoRect(i), x, y)) return kSmHudMissiles + i;
  for (int i = 0; i < kSmItemCount; i++) {
    if (!UiIn(ItemRect(i), x, y)) continue;
    return kSmItems[i].mask == 0x4000 ? kSmHudGrapple : kSmItems[i].mask == 0x8000 ? kSmHudXray : -1;
  }
  return -1;
}

// A tap on a HUD item: selects it as SELECT would, or drops it; with the modern controls it marks the missile kind.
static void HudItemTap(int item) {
  if (!StatusHudTappable(item)) return;
  if (ModernControls_On()) {
    if (item != ModernControls_Missile() && (item == kSmHudMissiles ? samus_max_missiles : samus_max_super_missiles)) {
      ModernControls_SetMissile(item);
      g_rtl_hud_click = true;
    }
    return;
  }
  Hud_RequestSelect(Hud_Selected() == item ? kSmHudNone : item);
}

static void StatusTouch(int x, int y) {
#if DEBUG_TOOLS
  if (UiIn(GodRect(), x, y)) {
    g_cheats.invincible = !g_cheats.invincible;
    return;
  }
  if (UiIn(MaxRect(), x, y)) {
    ReportGameplay(Cheats_SetMax(!g_cheats.max_mode));
    return;
  }
  if (UiIn(AllRect(), x, y)) {
    ReportGameplay(Cheats_GiveAll());
    return;
  }
  if (UiIn(FnRect(), x, y)) {
    g_status_fn = !g_status_fn;
    return;
  }
  if (g_status_fn) {
    for (int i = 0; i < kSmItemCount; i++)
      if (UiIn(ItemRect(i), x, y)) { ReportGameplay(Cheats_ToggleItem(i)); return; }
    for (int i = 0; i < kSmBeamCount; i++)
      if (UiIn(BeamRect(i), x, y)) { ReportGameplay(Cheats_ToggleBeam(i)); return; }
  }
  for (int i = 0; i < 6; i++) {
    if (!UiIn(StationRect(i), x, y)) continue;
    if (!Cheats_InGameplay()) { ReportGameplay(false); return; }
    SmMap_DebugCycle(i);
    static const char *const kMsg[] = { "Map: real state", "Map: station used", "Map: all explored" };
    Toast(kMsg[SmMap_DebugState(i)]);
    return;
  }
#endif
  if (samus_max_reserve_health && UiIn(ReserveModeRect(), x, y)) {
    Hud_ToggleReserveMode();
    return;
  }
  if (g_start_paused && UiIn((Rect){ 8, 54, 240, 15 }, x, y)) {   // MANUAL: pours the reserve, as the pause menu did
    Hud_UseReserve();
    return;
  }
  if (UiIn(StatusHelpRect(), x, y)) {
    g_modal = MODAL_STATUS_HELP;
    return;
  }
  for (int i = 0; i < kSmItemCount + kSmBeamCount; i++) {   // a long press begins
    const bool beam = i >= kSmItemCount;
    const int k = beam ? i - kSmItemCount : i;
    if (!UiIn(beam ? BeamRect(k) : ItemRect(k), x, y)) continue;
    if (beam ? Equip_CanToggleBeam(kSmBeams[k].mask) : Equip_CanToggleItem(kSmItems[k].mask))
      g_equip_hold = (EquipHold){ .active = true, .beam = beam, .index = k, .t0 = osGetTime() };
    break;
  }
  const int item = StatusHudItemAt(x, y);
  if (item >= 0) HudItemTap(item);
}

// ---- The game-style pages' HUD and buttons ---------------------------------------
// The MAP, SAMUS and MENU pages have the game's own HUD at the top instead of the tab bar, live and with its items tappable, and
// the pause screen's buttons at the bottom: MAP, SAMUS (the STATUS tab) and MENU (the OPTIONS tab, and the save states and
// achievements it opens). The old tab bar is left on the DEBUG_TOOLS pages.
enum { kHudBarH = 32, kHudBarItems = 5, kNavButtons = 3 };
static const uint8_t kHudBarX[kHudBarItems] = { 88, 127, 154, 181, 208 };   // by kSmHudMissiles + i, as kHudIcons
enum { kHudBig = 12 };   // the weapons' tiles in the bar and the column: half as big again as the game's
enum { kSideX = 252, kSideY0 = 26, kSideW = SCREEN_W - kSideX, kSideItemY = 66, kSideItemH = 28 };   // the column

static bool SideHud(void) { return g_ui.hud_side && g_tab == TAB_MAP && g_modal == MODAL_NONE; }   // a window has the whole screen
static uint32_t g_hud_bar_key;

// A tile of the HUD (2bpp, $9AB200) in the pause screen's copy of its palettes.
static void DrawHudTile(Surface s, int x, int y, uint16_t e) {
  const uint8_t *gfx = RomPtr(0x9AB200 + (e & 0x3FF) * 16);
  const uint16_t *pal = (const uint16_t *)RomPtr(0xB6F000 + (e >> 10 & 7) * 8);
  for (int py = 0; py < 8; py++) {
    const uint8_t *row = gfx + ((e & 0x8000) ? 7 - py : py) * 2;
    for (int px = 0; px < 8; px++) {
      const int bit = (e & 0x4000) ? px : 7 - px, c = (row[0] >> bit & 1) | (row[1] >> bit & 1) << 1;
      if (c) UiFillRect(s, x + px, y + py, 1, 1, Bgr555ToRgb(pal[c]));
    }
  }
}

static void DrawHudTileScaled(Surface s, int x, int y, int size, uint16_t e) {
  const uint8_t *gfx = RomPtr(0x9AB200 + (e & 0x3FF) * 16);
  const uint16_t *pal = (const uint16_t *)RomPtr(0xB6F000 + (e >> 10 & 7) * 8);
  for (int yy = 0; yy < size; yy++) {
    const int py = yy * 8 / size;
    const uint8_t *row = gfx + ((e & 0x8000) ? 7 - py : py) * 2;
    for (int xx = 0; xx < size; xx++) {
      const int px = xx * 8 / size, bit = (e & 0x4000) ? px : 7 - px, c = (row[0] >> bit & 1) | (row[1] >> bit & 1) << 1;
      if (c) UiFillRect(s, x + xx, y + yy, 1, 1, Bgr555ToRgb(pal[c]));
    }
  }
}

static void DrawHudNumber(Surface s, int x, int y, int digits, unsigned v) {
  for (int i = digits - 1; i >= 0; i--, v /= 10) DrawHudTile(s, x + i * 8, y, (uint16_t)(0x2C00 | (v % 10 + 9) % 10));   // tiles 1..9, 0
}

static bool HudBarHas(int i) {
  switch (i) {
  case 0: return samus_max_missiles != 0;
  case 1: return samus_max_super_missiles != 0;
  case 2: return samus_max_power_bombs != 0;
  case 3: return (collected_items & 0x4000) != 0;
  default: return (collected_items & 0x8000) != 0;
  }
}

static bool HudBarLit(int i) { return StatusHudActive(kSmHudMissiles + i) || StatusHudMarked(kSmHudMissiles + i); }

static uint32_t HudBarKey(void) {
  uint32_t h = 2166136261u;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
  MIX(samus_health), MIX(samus_max_health), MIX(samus_reserve_health), MIX(reserve_health_mode);
  MIX(samus_missiles), MIX(samus_super_missiles), MIX(samus_power_bombs);
  for (int i = 0; i < kHudBarItems; i++) MIX(HudBarHas(i) ? 1 + HudBarLit(i) : 0);
  MIX(TabWarn() ? 1 + TabBright() : 0);
#undef MIX
  return h;
}

static void DrawHudItemAs(Surface s, int i, int x, int y, int size) {
  const int w = kHudIcons[i].w;
  for (int k = 0; k < w * kHudIcons[i].h; k++)   // palette 5, 4 when selected, as ToggleHudItemHighlight
    DrawHudTileScaled(s, x + k % w * size, y + k / w * size, size,
                      HudBarLit(i) ? (uint16_t)(kHudIcons[i].t[k] & ~0x0400) : kHudIcons[i].t[k]);
}
static void DrawHudItem(Surface s, int i, int x, int y) { DrawHudItemAs(s, i, x, y, kHudBig); }

// Every weapon's box as wide as the missile's (3x2 tiles, 36x24 at the bar's 1.5x). A square icon (2x2) keeps its
// picture untouched in the middle; only its box grows: 4 columns (6 px) more on each side, inside the edge column,
// coloured as the box's own top and bottom edge and its plain fill. Only the edge rows (0 and 15) are carried on: the
// X-ray's drawing has a dark base along row 14, which carried on made a line under the whole box (owner, 2026-12-22). Repeating the icon's own columns instead put a band through
// the grapple and the X-ray, whose drawing reaches them (owner, 2026-12-22).
static void DrawHudItemWide(Surface s, int i, int x, int y) {
  if (kHudIcons[i].w == 3) {
    DrawHudItem(s, i, x, y);
    return;
  }
  uint8_t idx[16][16];
  uint16_t pal_entry = 0;
  for (int k = 0; k < 4; k++) {
    const uint16_t e = HudBarLit(i) ? (uint16_t)(kHudIcons[i].t[k] & ~0x0400) : kHudIcons[i].t[k];
    pal_entry = e;
    const uint8_t *gfx = RomPtr(0x9AB200 + (e & 0x3FF) * 16);
    for (int py = 0; py < 8; py++) {
      const uint8_t *row = gfx + ((e & 0x8000) ? 7 - py : py) * 2;
      for (int px = 0; px < 8; px++) {
        const int bit = (e & 0x4000) ? px : 7 - px;
        idx[k / 2 * 8 + py][k % 2 * 8 + px] = (uint8_t)((row[0] >> bit & 1) | (row[1] >> bit & 1) << 1);
      }
    }
  }
  // The box's plain fill: the colour its second and second-to-last columns have most in the middle rows.
  int count[4] = { 0 };
  for (int sy = 2; sy < 14; sy++) count[idx[sy][1]]++, count[idx[sy][14]]++;
  int fill = 0;
  for (int c = 1; c < 4; c++)
    if (count[c] > count[fill]) fill = c;
  const uint16_t *pal = (const uint16_t *)RomPtr(0xB6F000 + (pal_entry >> 10 & 7) * 8);
  for (int oy = 0; oy < 24; oy++) {
    const int sy = oy * 16 / 24;
    const bool border_row = sy == 0 || sy == 15;
    for (int ox = 0; ox < 36; ox++) {
      const int wx = ox * 24 / 36;   // in a 24-column box: edge, 4 grown, the icon's 14 inner columns, 4 grown, edge
      int c;
      if (wx == 0) c = idx[sy][0];
      else if (wx == 23) c = idx[sy][15];
      else if (wx >= 5 && wx < 19) c = idx[sy][wx - 4];
      else c = border_row ? idx[sy][wx < 5 ? 1 : 14] : fill;
      if (c) UiFillRect(s, x + ox, y + oy, 1, 1, Bgr555ToRgb(pal[c]));
    }
  }
}

// OPTIONS -> HUD LAYOUT, on the MAP page: the energy and the weapons in a column on the right, the weapons in rows
// easy to tap, their counts beside them.
static void DrawHudSide(Surface s) {
  UiFillRect(s, kSideX, kSideY0, kSideW, 212 - kSideY0, RGB(0, 0, 0));
  if (!samus_max_health) return;
  for (int i = 0; i < 14 && i < samus_max_health / 100; i++)
    DrawHudTile(s, kSideX + 6 + i % 7 * 8, kSideY0 + (i < 7 ? 8 : 0), i < samus_health / 100 ? 0x2831 : 0x3430);
  if (!TabWarn() || TabBright()) {   // low energy: it blinks
    unsigned v = samus_health % 100;
    for (int d = 1; d >= 0; d--, v /= 10) DrawHudTileScaled(s, kSideX + 6 + d * 16, kSideY0 + 20, 16, (uint16_t)(0x2C00 | (v % 10 + 9) % 10));
  }
  if (reserve_health_mode == 1) {
    static const uint16_t kAuto[6] = { 0x3C33, 0x3C46, 0x3C47, 0x3C48, 0xBC33, 0xBC46 };
    for (int i = 0; i < 6; i++)
      DrawHudTile(s, kSideX + 44 + i % 2 * 8, kSideY0 + 16 + i / 2 * 8, samus_reserve_health ? kAuto[i] : (uint16_t)(kAuto[i] & ~0x1000));
  }
  const unsigned ammo[3] = { samus_missiles, samus_super_missiles, samus_power_bombs };
  for (int i = 0, n = 0; i < kHudBarItems; i++) {
    if (!HudBarHas(i)) continue;
    const int y = kSideItemY + n++ * kSideItemH;
    DrawHudItemWide(s, i, kSideX + 4, y + 2);   // every weapon as wide as the missile
    if (i < 3) DrawHudNumber(s, kSideX + 4 + 36 + 2, y + 10, i == 0 ? 3 : 2, ammo[i]);
  }
}

static void SideHudTouch(int y) {
  if (y >= kSideY0 + 14 && y < kSideY0 + 40 && samus_max_reserve_health) {
    Hud_ToggleReserveMode();
    return;
  }
  for (int i = 0, n = 0; i < kHudBarItems; i++) {
    if (!HudBarHas(i)) continue;
    const int y0 = kSideItemY + n++ * kSideItemH;
    if (y >= y0 - 1 && y < y0 + kSideItemH - 1) {
      HudItemTap(kSmHudMissiles + i);
      return;
    }
  }
}

static void DrawHudBar(Surface s) {
  const bool side = SideHud();
  UiFillRect(s, side ? kSideX : 0, 0, side ? kSideW : SCREEN_W, side ? kSideY0 : kHudBarH, RGB(0, 0, 0));
  g_hud_bar_key = HudBarKey();
  DrawSystemStatus(s);
  int fx = 262;   // things that are on whatever tab is shown
  if (SceneRec_Active()) UiDrawText(s, fx, 21, 1, COL_BAD, "REC"), fx += 20;
  if (Debug_PerfRecording()) UiDrawText(s, fx, 21, 1, COL_BAD, "PRF"), fx += 20;
  if (g_cheats.invincible || g_cheats.max_mode) UiDrawText(s, fx, 21, 1, COL_WARN, "CHT");
  if (TitleView()) return;   // no game yet (the RAM may still hold the last one's)
  if (side) {
    DrawHudSide(s);
    return;
  }
  if (!samus_max_health) return;   // no game yet
  for (int i = 0; i < 14 && i < samus_max_health / 100; i++)
    DrawHudTile(s, 12 + i % 7 * 8, i < 7 ? 12 : 4, i < samus_health / 100 ? 0x2831 : 0x3430);
  if (reserve_health_mode == 1) {   // kHudTilemaps_AutoReserve: lit while the reserve has something
    static const uint16_t kAuto[6] = { 0x3C33, 0x3C46, 0x3C47, 0x3C48, 0xBC33, 0xBC46 };
    for (int i = 0; i < 6; i++)
      DrawHudTile(s, 71 + i % 2 * 8, 4 + i / 2 * 8, samus_reserve_health ? kAuto[i] : (uint16_t)(kAuto[i] & ~0x1000));
  }
  if (!TabWarn() || TabBright()) {   // low energy: it blinks
    static const uint8_t kEnergyLabel[4] = { 0x0B, 0x0C, 0x0D, 0x32 };
    for (int i = 0; i < 4; i++) DrawHudTile(s, 12 + i * 8, 21, (uint16_t)(0x2C00 | kEnergyLabel[i]));
    DrawHudNumber(s, 52, 21, 2, samus_health % 100);
  }
  const unsigned ammo[3] = { samus_missiles, samus_super_missiles, samus_power_bombs };
  for (int i = 0; i < kHudBarItems; i++) {
    if (!HudBarHas(i)) continue;
    DrawHudItem(s, i, kHudBarX[i], 0);
    if (i < 3) DrawHudNumber(s, kHudBarX[i] + (kHudIcons[i].w * kHudBig - (i == 0 ? 24 : 16)) / 2, 24, i == 0 ? 3 : 2, ammo[i]);
  }
}

static void HudBarTouch(int x) {
  if (x >= 68 && x < 92 && samus_max_reserve_health) {
    Hud_ToggleReserveMode();
    return;
  }
  for (int i = 0; i < kHudBarItems; i++) {
    if (x < kHudBarX[i] - 3 || x >= kHudBarX[i] + kHudIcons[i].w * kHudBig + 3 || !HudBarHas(i)) continue;
    HudItemTap(kSmHudMissiles + i);
    return;
  }
}

static Rect NavRect(int i) { return (Rect){ 12 + i * 101, 212, 94, 24 }; }

static void DrawNavButtons(Surface s, int shown) {
  const char *label[kNavButtons] = { GameTextOr(Tr(kStrMapMark), "MAP"), "SAMUS", "MENU" };
  if (TitleView()) label[2] = GameTextOr(Tr(kStrNavBack), "BACK"), shown = 2;   // before a game: back to Samus's face
  for (int i = TitleView() ? 2 : 0; i < kNavButtons; i++) {
    const Rect r = NavRect(i);
    const bool on = i == shown;
    UiFillRect(s, r.x, r.y, r.w, r.h, on ? RGB(152, 112, 200) : RGB(110, 110, 110));
    UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, on ? RGB(60, 0, 130) : RGB(70, 70, 70));
    UiFillRect(s, r.x + 2, r.y + 2, r.w - 4, r.h - 4, on ? RGB(255, 181, 0) : RGB(145, 145, 145));
    DrawGameText(s, r.x + (r.w - GameTextWidth(label[i])) / 2, r.y + 4, 2, on ? RGB(0, 0, 0) : RGB(66, 66, 66), label[i]);
  }
}

// ---- The SAMUS page ----------------------------------------------------------------
// The game's equipment screen, live: its tilemap from the ROM with the names of what Samus has, switched on or off, her
// figure in the suit she wears and the reserve. A tap switches a thing, as in Super Metroid DS; with the game held by
// START the D-pad moves the game's own cursor from one to the next and A switches it. In DEBUG_TOOLS builds the cheats
// are on the old STATUS page, behind CHEATS on the frame's bottom edge; its icon in the tab bar comes back here.
enum { kEqTanks = 0, kEqBeams = 2, kEqSuits = 7, kEqBoots = 13, kEqCount = 16 };   // what can be picked; the right column from kEqSuits
#define EQ_X0 32            // where the screen's tilemap goes
#define EQ_Y0 (-8)
#define EQ_LX (EQ_X0 - 8)   // its left part and Samus: 8 px to the left, for the bigger boxes on the right

// The boxes of things to pick, half as big again as the game's (their item rows 12 px high, their letters 12 px wide),
// in place of the tilemap's rows r0-r1 and columns c0-c1 (whole boxes, borders included). Samus and the reserve's box
// keep the game's size; the lines from her to the boxes bend to where the rows went.
typedef struct { int r0, r1, c0, c1, x, y; } EqBox;
static const EqBox kEqBoxes[] = {
  { 8, 11, 20, 30, 188, 41 },    // SUIT
  { 12, 17, 20, 30, 188, 81 },   // MISC
  { 18, 22, 20, 30, 188, 145 },  // BOOTS
  { 15, 21, 3, 9, 28, 108 },     // BEAM
};
enum { kEqBoxCount = 4, kEqBig = 12 };

static const EqBox *EqBoxAt(int row, int col) {
  for (int i = 0; i < kEqBoxCount; i++) {
    const EqBox *b = &kEqBoxes[i];
    if (row >= b->r0 && row <= b->r1 && col >= b->c0 && col <= b->c1) return b;
  }
  return NULL;
}

// Where the tilemap's cell is drawn: 8x8, 8x12 (a box's side), 12x8 (its top or bottom) or 12x12 (inside it).
static Rect EqCellRect(int row, int col) {
  const EqBox *b = EqBoxAt(row, col);
  if (!b) return (Rect){ EQ_LX + col * 8, EQ_Y0 + row * 8, 8, 8 };
  Rect r;
  r.x = b->x + (col == b->c0 ? 0 : 8 + (col - b->c0 - 1) * kEqBig);
  r.w = col == b->c0 || col == b->c1 ? 8 : kEqBig;
  r.y = b->y + (row == b->r0 ? 0 : 8 + (row - b->r0 - 1) * kEqBig);
  r.h = row == b->r0 || row == b->r1 ? 8 : kEqBig;
  return r;
}

#if DEBUG_TOOLS
static bool g_status_tools;   // the old STATUS page, with the cheats
static Rect CheatsRect(void) { return (Rect){ 248, 198, 60, 12 }; }
#else
enum { g_status_tools = 0 };
#endif

static bool SamusPage(void) { return g_tab == TAB_STATUS && !g_status_tools; }
static bool MenuTab(void) { return g_tab == TAB_OPTIONS || g_tab == TAB_STATES || g_tab == TAB_ACHIEVEMENTS; }   // MENU and what it opens
static bool GamePage(void) { return g_tab == TAB_MAP || SamusPage() || MenuTab(); }   // the pages with the game's HUD and its buttons

static int g_eq_sel;
enum { kEqCurMaxW = kSmSpriteMaxW * 3 / 2, kEqCurMaxH = kSmSpriteMaxH * 3 / 2 };   // the cursor, as big as the boxes' rows
static struct { bool valid, big; int x, y, id, step; Rect r; uint32_t under[kEqCurMaxW * kEqCurMaxH]; } g_eq_cursor;

static uint16_t EqWord(uint32_t table, int i) { return ((const uint16_t *)RomPtr(table))[i]; }
static int EqCategory(int k) { return k >= kEqBoots ? 3 : k >= kEqSuits ? 2 : k >= kEqBeams ? 1 : 0; }
static int EqIndex(int k) { static const uint8_t kFirst[4] = { kEqTanks, kEqBeams, kEqSuits, kEqBoots }; return k - kFirst[EqCategory(k)]; }

// By category: the bits, where the names go in the tilemap (RAM addresses, from $7E3800) and the names (bank $82).
static uint16_t EqMask(int k) {
  static const uint32_t kMasks[4] = { 0, 0x82C04C, 0x82C056, 0x82C062 };
  return k < kEqBeams ? 0 : EqWord(kMasks[EqCategory(k)], EqIndex(k));
}
static int EqCell(int k) {
  static const uint32_t kOffs[4] = { 0x82C068, 0x82C06C, 0x82C076, 0x82C082 };
  return (EqWord(kOffs[EqCategory(k)], EqIndex(k)) - 0x3800) / 2;
}
static const uint16_t *EqName(int k) {
  static const uint32_t kNames[4] = { 0x82C088, 0x82C08C, 0x82C096, 0x82C0A2 };
  return (const uint16_t *)RomPtr(0x820000 | EqWord(kNames[EqCategory(k)], EqIndex(k)));
}
static int EqLen(int k) { return k < kEqBeams ? 7 : k < kEqSuits ? 5 : 9; }

// Whether it can be picked now.
static bool EqHas(int k) {
  if (k == 0) return samus_max_reserve_health != 0;
  if (k == 1) return samus_max_reserve_health && samus_reserve_health && reserve_health_mode == 2;
  return k < kEqSuits ? !hyper_beam_flag && Equip_CanToggleBeam(EqMask(k)) : Equip_CanToggleItem(EqMask(k));
}

static Rect EqRect(int k) {
  const int c = EqCell(k);
  const Rect r = EqCellRect(c / 32, c % 32);
  return (Rect){ r.x, r.y, EqLen(k) * r.w, k == 1 ? 24 : r.h };   // the reserve: down to its tanks
}

static void EqUse(int k) {
  if (!EqHas(k)) return;
  if (k == 0) Hud_ToggleReserveMode();
  else if (k == 1) { if (g_start_paused && Hud_UseReserve()) g_eq_sel = 0; }   // only the pause menu could
  else ReportGameplay(k < kEqSuits ? Equip_RequestToggle(0, EqMask(k)) : Equip_RequestToggle(EqMask(k), 0));
}

static bool EqFixSelection(void) {
  for (int i = 0; i < kEqCount && !EqHas(g_eq_sel); i++) g_eq_sel = (g_eq_sel + 1) % kEqCount;
  return EqHas(g_eq_sel);
}

static void EqMove(int dx, int dy) {
  if (!EqFixSelection()) return;
  const bool right = g_eq_sel >= kEqSuits;
  if (dy) {
    for (int k = g_eq_sel + dy; k >= 0 && k < kEqCount && (k >= kEqSuits) == right; k += dy)
      if (EqHas(k)) { g_eq_sel = k; return; }
    return;
  }
  if ((dx > 0) == right) return;
  int best = -1, best_d = 0;
  const int y = EqRect(g_eq_sel).y;
  for (int k = right ? 0 : kEqSuits; k < (right ? kEqSuits : kEqCount); k++) {
    const int d = abs(EqRect(k).y - y);
    if (EqHas(k) && (best < 0 || d < best_d)) best = k, best_d = d;
  }
  if (best >= 0) g_eq_sel = best;
}

static void SamusTouch(int x, int y) {
#if DEBUG_TOOLS
  if (UiIn(CheatsRect(), x, y)) {
    g_status_tools = true;
    return;
  }
#endif
  int best = -1, best_d = 0;   // the rows are 8 or 12 px high: the nearest one takes it
  for (int k = 0; k < kEqCount; k++) {
    const Rect r = EqRect(k);
    const int d = y < r.y ? r.y - y : y >= r.y + r.h ? y - (r.y + r.h - 1) : 0;
    if (!EqHas(k) || x < r.x - 8 || x >= r.x + r.w + 8 || d > 5) continue;
    if (best < 0 || d < best_d) best = k, best_d = d;
  }
  if (best < 0) return;
  g_eq_sel = best;
  EqUse(best);
}

// What SELECT does in the game: the next HUD item, then none.
static void PadHudNext(void) {
  if (ModernControls_On()) {
    HudItemTap(ModernControls_Missile() == kSmHudMissiles ? kSmHudSupers : kSmHudMissiles);
    return;
  }
  const unsigned ammo[3] = { samus_missiles, samus_super_missiles, samus_power_bombs };
  int i = Hud_Selected() == kSmHudNone ? 0 : Hud_Selected() - kSmHudMissiles + 1;
  while (i < kHudBarItems && (!HudBarHas(i) || (i < 3 && !ammo[i]))) i++;
  Hud_RequestSelect(i < kHudBarItems ? kSmHudMissiles + i : kSmHudNone);
}

// ZL / ZR in gameplay (New 3DS, a trigger no weapon is on): the weapon before or after the one selected, as SELECT
// steps through them but both ways, none between the last and the first. The modern scheme has only the missile
// kind to pick (SELECT's job there).
void BottomUi_HudStep(int dir) {
  if (ModernControls_On()) {
    HudItemTap(ModernControls_Missile() == kSmHudMissiles ? kSmHudSupers : kSmHudMissiles);
    return;
  }
  const unsigned ammo[3] = { samus_missiles, samus_super_missiles, samus_power_bombs };
  const int n = kHudBarItems + 1;   // the items, then none
  int i = Hud_Selected() == kSmHudNone ? kHudBarItems : Hud_Selected() - kSmHudMissiles;
  for (int k = 0; k < n; k++) {
    i = (i + dir + n) % n;
    if (i == kHudBarItems || (HudBarHas(i) && (i >= 3 || ammo[i]))) break;
  }
  Hud_RequestSelect(i < kHudBarItems ? kSmHudMissiles + i : kSmHudNone);
}

static void PadSamus(int pressed) {
  if (pressed & kUiPadUp) EqMove(0, -1);
  else if (pressed & kUiPadDown) EqMove(0, 1);
  else if (pressed & kUiPadLeft) EqMove(-1, 0);
  else if (pressed & kUiPadRight) EqMove(1, 0);
  if ((pressed & kUiPadA) && EqFixSelection()) EqUse(g_eq_sel);
  if (pressed & kUiPadSelect) PadHudNext();
}

// A sprite in the palette the pause screen makes glow, at `step` (0-13) of it.
enum { kGlowSteps = 14 };
// `big`: half as big again, from (x, y) (the boxes' rows, kEqBig).
static void DrawGlowSpriteAs(Surface s, int x, int y, int id, int step, bool big) {
  static SmMapSprite spr;
  if (!SmMap_RenderSprite(id, 0x0600, &spr)) return;
  const uint16_t *base = (const uint16_t *)RomPtr(0xB6F000 + 11 * 32), *glow = (const uint16_t *)RomPtr(0x82A987) + step * 16;
  const int num = big ? 3 : 1, den = big ? 2 : 1;
  for (int yy = 0; yy < spr.h * num / den; yy++)
    for (int xx = 0; xx < spr.w * num / den; xx++) {
      uint16_t c = spr.px[(yy * den / num) * kSmSpriteMaxW + xx * den / num];
      if (!c) continue;
      for (int i = 1; i < 16; i++)
        if ((base[i] & 0x7FFF) == (c & 0x7FFF)) { c = glow[i]; break; }
      UiFillRect(s, x + spr.x0 * num / den + xx, y + spr.y0 * num / den + yy, 1, 1, Bgr555ToRgb(c));
    }
}

static void DrawGlowSprite(Surface s, int x, int y, int id, int step) { DrawGlowSpriteAs(s, x, y, id, step, false); }

static int GlowStep(uint32_t frames) { return (int)(frames / 4 % kGlowSteps); }

// The cursor keeps the pixels under it, as Samus's mark does: its glow rewrites only its rectangle (LiveUpdate).
static void EqCursorSet(Surface s, int step) {
  const Rect r = g_eq_cursor.r;
  for (int x = 0; x < r.w; x++)
    for (int y = 0; y < r.h; y++) s.px[(r.x + x) * s.h + (s.h - 1 - (r.y + y))] = g_eq_cursor.under[x * kEqCurMaxH + y];
  DrawGlowSpriteAs(s, g_eq_cursor.x, g_eq_cursor.y, g_eq_cursor.id, step, g_eq_cursor.big);
  g_eq_cursor.step = step;
}

static void EqCursorInit(Surface s, int step) {
  static SmMapSprite spr;
  const int cat = EqCategory(g_eq_sel);
  const uint16_t *at = (const uint16_t *)RomPtr(0x820000 | EqWord(0x82C18E, cat)) + 2 * EqIndex(g_eq_sel);
  g_eq_cursor.id = EqWord(0x82C202, cat);
  {   // where the game puts it beside the name, moved with the name's cell
    const int c = EqCell(g_eq_sel);
    const Rect cell = EqCellRect(c / 32, c % 32);
    g_eq_cursor.big = cell.h > 8;
    const int num = g_eq_cursor.big ? 3 : 1, den = g_eq_cursor.big ? 2 : 1;
    g_eq_cursor.x = cell.x + ((at[0] - 1) - c % 32 * 8) * num / den;
    g_eq_cursor.y = cell.y + ((at[1] - 1) - c / 32 * 8) * num / den;
  }
  if (!SmMap_RenderSprite(g_eq_cursor.id, 0x0600, &spr)) return;
  const int num = g_eq_cursor.big ? 3 : 1, den = g_eq_cursor.big ? 2 : 1;
  const Rect r = { g_eq_cursor.x + spr.x0 * num / den, g_eq_cursor.y + spr.y0 * num / den, spr.w * num / den, spr.h * num / den };
  if (r.x < 0 || r.y < 0 || r.x + r.w > SCREEN_W || r.y + r.h > SCREEN_H) return;
  g_eq_cursor.r = r;
  for (int x = 0; x < r.w; x++)
    for (int y = 0; y < r.h; y++) g_eq_cursor.under[x * kEqCurMaxH + y] = s.px[(r.x + x) * s.h + (s.h - 1 - (r.y + y))];
  g_eq_cursor.valid = true;
  EqCursorSet(s, step);
}

// A pause screen tile stretched to w x h.
static void DrawPauseTileScaled(Surface s, int x, int y, int w, int h, uint16_t entry) {
  uint16_t px[64];
  SmMap_TilePixels(entry, px);
  for (int yy = 0; yy < h; yy++)
    for (int xx = 0; xx < w; xx++) {
      const uint16_t c = px[(yy * 8 / h) * 8 + xx * 8 / w];
      if (c) UiFillRect(s, x + xx, y + yy, 1, 1, Bgr555ToRgb(c));
    }
}

// A tile at half as big again (12x12), smoothed: each pixel the mean of the 1, 2 or 4 source pixels it covers (the
// game's pixel letters at 1.5x without the uneven doubled columns of plain scaling; SAMUS page boxes).
static void DrawPauseTile12(Surface s, int x, int y, uint16_t entry) {
  uint16_t px[64];
  SmMap_TilePixels(entry, px);
  for (int yy = 0; yy < 12; yy++) {
    const int sy0 = yy / 3 * 2 + (yy % 3 == 2), sy1 = yy / 3 * 2 + (yy % 3 != 0);
    for (int xx = 0; xx < 12; xx++) {
      const int sx0 = xx / 3 * 2 + (xx % 3 == 2), sx1 = xx / 3 * 2 + (xx % 3 != 0);
      const int sx = x + xx, sy = y + yy;
      if (sx < 0 || sy < 0 || sx >= s.w || sy >= s.h) continue;
      uint32_t *dst = s.px + sx * s.h + (s.h - 1 - sy);
      unsigned r = 0, g = 0, bl = 0, n = 0;
      const int ys[2] = { sy0, sy1 }, xs[2] = { sx0, sx1 };
      for (int a = 0; a < 2; a++)
        for (int c = 0; c < 2; c++) {
          const uint16_t v = px[ys[a] * 8 + xs[c]];
          uint32_t rgb = v ? Bgr555ToRgb(v) : *dst;   // see-through: what is under it
          r += rgb >> 24, g += rgb >> 16 & 0xFF, bl += rgb >> 8 & 0xFF, n += v != 0;
        }
      if (n) *dst = (r / 4) << 24 | (g / 4) << 16 | (bl / 4) << 8 | 0xFF;
    }
  }
}

// The row of tile 0x154 (a box's side with a line leaving it, at its outer column) where the line is: its 5th, or
// its 4th flipped upside down. The colour is that line's: the outer column's pixel there.
static int EqStubRow(uint16_t entry, bool right, uint16_t *col) {
  uint16_t px[64];
  SmMap_TilePixels(entry, px);
  const int y = (entry & 0x8000) ? 3 : 4;
  *col = px[y * 8 + (right ? 7 : 0)];
  return *col ? y : -1;
}

// The equipment screen's tilemap rows 6-24: the boxes bigger (kEqBoxes), the rest as the game draws it.
static void DrawEqMap(Surface s, const uint16_t *map) {
  for (int row = 6; row < 25; row++)
    for (int col = 0; col < 32; col++) {
      const uint16_t e = map[row * 32 + col];
      const EqBox *b = EqBoxAt(row, col);
      if (b && (row == b->r0 || row == b->r1) && col != b->c0 && col != b->c1) continue;   // below, as one
      if ((e & 0x3FF) <= 1) continue;
      const Rect r = EqCellRect(row, col);
      if (r.w == 8 && r.h == 8) DrawPauseTile(s, r.x, r.y, e);
      else if (r.w == 12 && r.h == 12) DrawPauseTile12(s, r.x, r.y, e);
      else DrawPauseTileScaled(s, r.x, r.y, r.w, r.h, e);
    }
  for (int i = 0; i < kEqBoxCount; i++) {
    const EqBox *b = &kEqBoxes[i];
    const int x0 = b->x + 8, w = (b->c1 - b->c0 - 1) * kEqBig;
    // The top: the title at the game's size in the middle, the line stretched on both sides of it.
    for (int k = 0; k < 2; k++) {
      const int row = k ? b->r1 : b->r0, y = EqCellRect(row, b->c0).y;
      int first = -1, last = -1;
      uint16_t line = 0;
      for (int col = b->c0 + 1; col < b->c1; col++) {
        const uint16_t e = map[row * 32 + col];
        if ((e & 0x3FF) == 0x142) { if (!line) line = e; continue; }
        if (first < 0) first = col;
        last = col;
      }
      if (!line) line = (uint16_t)((map[row * 32 + b->c0] & 0xFC00) | 0x142);
      const int tw = first < 0 ? 0 : (last - first + 1) * 8, tx = x0 + (w - tw) / 2;
      if (tw) {
        DrawPauseTileScaled(s, x0, y, tx - x0, 8, line);
        DrawPauseTileScaled(s, tx + tw, y, x0 + w - tx - tw, 8, line);
        for (int col = first; col <= last; col++)
          if ((map[row * 32 + col] & 0x3FF) > 1) DrawPauseTile(s, tx + (col - first) * 8, y, map[row * 32 + col]);
      } else {
        DrawPauseTileScaled(s, x0, y, w, 8, line);
      }
    }
    // The lines from Samus: from where the game's box had its side (the line's end) to where it is now.
    const bool left_box = b->c1 < 12;
    const int edge = left_box ? b->c1 : b->c0;
    for (int row = b->r0 + 1; row < b->r1; row++) {
      uint16_t col_px;
      const uint16_t e = map[row * 32 + edge];
      if ((e & 0x3FF) != 0x154) continue;
      const int py = EqStubRow(e, left_box, &col_px);
      if (py < 0) continue;
      const Rect now = EqCellRect(row, edge);
      const int y_old = EQ_Y0 + row * 8 + py, y_new = now.y + py * now.h / 8;
      const uint32_t c = Bgr555ToRgb(col_px);
      const int ya = y_old < y_new ? y_old : y_new, yb = y_old < y_new ? y_new : y_old;
      if (left_box) {
        UiFillRect(s, now.x + now.w, ya, 1, yb - ya + 1, c);
      } else {   // Samus's side at EQ_LX + 20 * 8; the box's at now.x
        const int from = EQ_LX + 20 * 8, mid = (from + now.x) / 2;
        UiFillRect(s, from, y_old, mid - from + 1, 1, c);
        UiFillRect(s, mid, ya, 1, yb - ya + 1, c);
        UiFillRect(s, mid, y_new, now.x - mid, 1, c);
      }
    }
  }
}

static void EqPalette(uint16_t *e, int n, uint16_t pal) {   // ChangePaletteValues
  while (n--) *e = (uint16_t)((*e & ~0x1C00) | pal), e++;
}

static void DrawSamus(Surface s) {
  uint16_t map[32 * 32];
  memcpy(map, RomPtr(0xB6E800), sizeof(map));
  // As LoadEquipmentScreenEquipmentTilemaps and the screen's own routines (sm_82.c) fill it in.
  for (int k = 0; k < kEqCount; k++) {
    uint16_t *e = &map[EqCell(k)];
    const int n = EqLen(k);
    if (k < kEqBeams) {
      if (samus_max_reserve_health) memcpy(e, EqName(k), n * 2);
      continue;
    }
    if (hyper_beam_flag && k < kEqSuits) {
      memcpy(e, RomPtr(0x820000 | EqWord(0x82C0A8, k - kEqBeams)), n * 2);
      continue;
    }
    const uint16_t m = EqMask(k);
    if (!((k < kEqSuits ? collected_beams : collected_items) & m)) {
      memset(e, 0, n * 2);
      continue;
    }
    memcpy(e, EqName(k), n * 2);
    if (!((k < kEqSuits ? Equip_Beams() : Equip_Items()) & m)) EqPalette(e, n, 0x0C00);
  }
  const int reserve = samus_reserve_health;
  if (samus_max_reserve_health) {
    const uint16_t *mode = (const uint16_t *)RomPtr(reserve_health_mode == 1 ? 0x82BF2A : 0x82BF22);   // AUTO, MANUAL
    if (reserve_health_mode)
      for (int i = 0; i < 4; i++) map[327 + i] = (uint16_t)((map[327 + i] & 0xFC00) | mode[i]);
    map[394] = 0x0804 + reserve % 10, map[393] = 0x0804 + reserve / 10 % 10, map[392] = 0x0804 + reserve / 100;
  }
  const uint16_t flow = samus_max_reserve_health && reserve_health_mode == 1 ? 0x1800 : 0x1C00;   // the pipe to the energy
  for (int i = 0; i < 8; i++) EqPalette(&map[129 + i * 32], 1, flow);
  EqPalette(&map[385], 2, flow);
  int suit = 0;
  while (suit < 3 && (Equip_Items() & 0x101) != EqWord(0x82B257, suit)) suit++;
  const uint16_t *figure = (const uint16_t *)RomPtr(0x820000 | EqWord(0x82B25F, suit));
  for (int row = 0; row < 17; row++) memcpy(&map[236 + row * 32], figure + row * 8, 16);

  DrawMapFrame(s, "SAMUS", false);
  DrawMapGrid(s, 0, 0);
  DrawEqMap(s, map);

  // The reserve tanks (EquipmentScreenDisplayReserveTankAmount).
  if (samus_max_reserve_health) {
    const int tanks = samus_max_reserve_health / 100, full = reserve / 100, part = reserve % 100;
    int i = 0;
    for (; i < full && i < 4; i++) DrawGlowSprite(s, EQ_LX + 0x18 + i * 8, EQ_Y0 + 0x5F, 0x1B, 0);
    if (part && i < 4) {
      const int at = part / 14;
      DrawGlowSprite(s, EQ_LX + 0x18 + i++ * 8, EQ_Y0 + 0x5F, 0x20 + (at < 4 && part % 14 ? at + 1 : at), 0);
    }
    for (; i < tanks && i < 4; i++) DrawGlowSprite(s, EQ_LX + 0x18 + i * 8, EQ_Y0 + 0x5F, 0x20, 0);
    DrawGlowSprite(s, EQ_LX + 0x18 + i * 8, EQ_Y0 + 0x5F, 0x1F, 0);
  }

  {   // the game's time, on the frame's bottom edge
    char buf[12];
    snprintf(buf, sizeof(buf), "%02u %02u", (unsigned)game_time_hours, (unsigned)game_time_minutes);
    const uint32_t col = RGB(255, 255, 255);
    UiFillRect(s, 16, MAP_VIEW_Y1, 8 + GameTextWidth(buf), 8, RGB(0, 0, 0));
    DrawGameText(s, 20, MAP_VIEW_Y1, 1, col, buf);
    UiFillRect(s, 39, MAP_VIEW_Y1 + 2, 2, 1, col), UiFillRect(s, 39, MAP_VIEW_Y1 + 5, 2, 1, col);   // the ROM has no such sign
  }
#if DEBUG_TOOLS
  UiFillRect(s, 252, MAP_VIEW_Y1, 52, 8, RGB(0, 0, 0));
  DrawGameText(s, 254, MAP_VIEW_Y1, 1, Pressed(CheatsRect()) ? RGB(248, 176, 0) : RGB(255, 255, 255), "CHEATS");
#endif
  g_eq_cursor.valid = false;
  if (g_start_paused && g_modal == MODAL_NONE && Updater_Prompt() == UPD_PROMPT_NONE && EqFixSelection())
    EqCursorInit(s, GlowStep(g_ui_frames));
}

// ---- States tab -----------------------------------------------------------------
// Any number of save states (states_store.c), newest first as cards, scrolled by dragging the
// list or its bar like the achievements. NEW saves into a fresh one; a tap on a card opens it
// (MODAL_STATE): the screenshot of the top screen, what Samus had, a colour mark to tell it
// apart, and LOAD / SAVE OVER / DELETE, each with a second tap to confirm.

enum {
  kStListY0 = 60, kStListY1 = 198,
  kStCardX = 12, kStCardW = 288, kStCardPitch = 34, kStCardH = 32,
  kStBarX = 304, kStBarW = 4, kStBarHitX = 300,
  kStDragSlop = 6,
  kStListMax = 512,   // shown; the rest are older ones (the count says how many there are)
};
static StateInfo g_states[kStListMax];
static int g_states_n, g_states_total;
static int g_st_scroll;
static struct { bool active, dragging, bar; int start_y, last_y; } g_st_touch;
static StateInfo g_st_detail;               // the card opened
static uint16_t g_st_shot[kStateShotW * kStateShotH];
static bool g_st_shot_ok;
static int g_arm_state = -1, g_arm_action;   // action 1 = load, 2 = save over, 3 = delete
static u64 g_arm_ms;

static const uint32_t kMarkColors[kStateMarks] = {
  RGB(70, 85, 110), RGB(235, 70, 70), RGB(240, 150, 50), RGB(235, 215, 70),
  RGB(80, 210, 110), RGB(70, 205, 215), RGB(80, 130, 245), RGB(185, 105, 240),
};

static void RefreshSlots(void) {
  g_states_total = States_Scan(g_states, kStListMax);
  g_states_n = g_states_total < kStListMax ? g_states_total : kStListMax;
}

// The number a state shows: its place in time, 1 the oldest (the list is newest first). It is not
// the file's id, which only ever grows: delete the 4 and the 5 becomes the 4.
static int StPosition(int id) {
  for (int i = 0; i < g_states_n; i++)
    if (g_states[i].id == id) return g_states_total - i;
  return id;
}

static int StMaxScroll(void) {
  const int content = g_states_n * kStCardPitch - (kStCardPitch - kStCardH);
  return content > kStListY1 - kStListY0 ? content - (kStListY1 - kStListY0) : 0;
}

static void StClampScroll(void) {
  const int max = StMaxScroll();
  if (g_st_scroll > max) g_st_scroll = max;
  if (g_st_scroll < 0) g_st_scroll = 0;
}

static void StScrollToBar(int y) {
  g_st_scroll = (y - kStListY0) * StMaxScroll() / (kStListY1 - kStListY0);
  StClampScroll();
}

static Rect StNewRect(void) { return (Rect){ 12, 43, 296, 15 }; }
static int g_st_sel;   // picked with the buttons: 0 is NEW, then the cards

// The state's own numbers from the game's RAM, for the file next to it.
static void CurrentStateInfo(StateInfo *si, int id, int mark) {
  memset(si, 0, sizeof(*si));
  si->id = id;
  si->has_info = true;
  si->saved_at = (long long)time(NULL);
  si->area = area_index, si->room = room_index;
  si->health = samus_health, si->max_health = samus_max_health, si->reserve = samus_reserve_health, si->max_reserve = samus_max_reserve_health;
  si->missiles = samus_missiles, si->max_missiles = samus_max_missiles;
  si->supers = samus_super_missiles, si->max_supers = samus_max_super_missiles;
  si->pbs = samus_power_bombs, si->max_pbs = samus_max_power_bombs;
  si->hours = game_time_hours, si->minutes = game_time_minutes;
  si->mark = mark;
  snprintf(si->version, sizeof(si->version), "%s", g_rom_info.version);
}

static void DrawStateCard(Surface s, int y, const StateInfo *si) {
  const int x = kStCardX;
  const bool picked = g_start_paused && g_st_sel == 1 + (int)(si - g_states);
  UiFillRect(s, x, y, kStCardW, kStCardH, picked ? RGB(255, 181, 0) : RGB(82, 81, 82));
  UiFillRect(s, x + 1, y + 1, kStCardW - 2, kStCardH - 2, picked ? RGB(64, 40, 0) : RGB(0, 0, 0));
  UiFillRect(s, x + 1, y + 1, 6, kStCardH - 2, kMarkColors[si->mark]);
  UiDrawTextf(s, x + 14, y + 6, COL_TEXT, "%d", g_states_total - (int)(si - g_states));
  if (!si->has_info) {
    UiDrawText(s, x + 14, y + 19, 1, COL_DIM, Tr(kStrSavedNoDetails));
    return;
  }
  UiDrawTextf(s, x + 54, y + 6, RGB(170, 210, 245), "%s %02X", TrAreaShort(si->area < kSmAreaCount ? si->area : 0), si->room);
  UiDrawTextf(s, x + 110, y + 6, COL_ENERGY, "E%u", si->health);
  if (si->max_missiles) UiDrawTextf(s, x + 152, y + 6, COL_MISSILE, "M%u", si->missiles);
  UiDrawTextf(s, x + 14, y + 19, COL_DIM, "%u:%02u", si->hours, si->minutes);
  const time_t t = (time_t)si->saved_at;
  struct tm *tm = gmtime(&t);
  if (tm) UiDrawTextf(s, x + 70, y + 19, COL_DIM, "%04d-%02d-%02d %02d:%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min);
}

static void DrawStates(Surface s) {
  if (g_st_sel > g_states_n) g_st_sel = g_states_n;   // the last one was deleted
  DrawMapFrame(s, GameTextOr(Tr(kStrSaveStates), "SAVE STATES"), false);
  DrawMapGrid(s, 0, 0);
  {   // how many, on the frame's bottom edge
    char buf[12];
    snprintf(buf, sizeof(buf), "%d", g_states_total);
    UiFillRect(s, 16, MAP_VIEW_Y1, 8 + GameTextWidth(buf), 8, RGB(0, 0, 0));
    DrawGameText(s, 20, MAP_VIEW_Y1, 1, RGB(255, 255, 255), buf);
  }
  {
    const Rect r = StNewRect();
    const bool lit = !g_start_paused || g_st_sel == 0;
    const uint32_t ink = lit ? RGB(0, 0, 0) : RGB(66, 66, 66);
    UiFillRect(s, r.x, r.y, r.w, r.h, lit ? RGB(152, 112, 200) : RGB(110, 110, 110));
    UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, Pressed(r) ? RGB(255, 255, 255) : lit ? RGB(255, 181, 0) : RGB(145, 145, 145));
    const char *t = Tr(kStrNewState);   // "+ NEW": the ROM has no plus
    if (!strncmp(t, "+ ", 2)) t += 2;
    t = GameTextOr(t, "NEW");
    const int x = SCREEN_W / 2 - GameTextWidth(t) / 2;
    UiFillRect(s, x - 14, r.y + 6, 8, 2, ink);
    UiFillRect(s, x - 11, r.y + 3, 2, 8, ink);
    DrawGameText(s, x, r.y + 4, 1, ink, t);
  }
  if (!g_states_n) {
    UiDrawTextCentered(s, SCREEN_W / 2, 120, COL_DIM, Tr(kStrStatesNone));
    return;
  }
  StClampScroll();
  UiClipY(kStListY0, kStListY1);
  for (int i = 0; i < g_states_n; i++) {
    const int y = kStListY0 - g_st_scroll + i * kStCardPitch;
    if (y + kStCardH <= kStListY0) continue;
    if (y >= kStListY1) break;
    DrawStateCard(s, y, &g_states[i]);
  }
  UiNoClip();
  const int max = StMaxScroll();
  if (max > 0) {
    const int track = kStListY1 - kStListY0;
    int thumb = track * track / (track + max);
    if (thumb < 16) thumb = 16;
    UiFillRect(s, kStBarX, kStListY0, kStBarW, track, RGB(48, 48, 48));
    UiFillRect(s, kStBarX, kStListY0 + g_st_scroll * (track - thumb) / max, kStBarW, thumb, RGB(255, 181, 0));
  }
}

static void NewState(void) {
  g_ui.save_slot = States_NextId();
  g_ui.req_save_state = true;
}

// Opens the card `i` (MODAL_STATE).
static void OpenState(int i) {
  g_st_detail = g_states[i];
  if (States_WriteBusy()) States_WaitWrites();   // its picture may be the one being written
  g_st_shot_ok = States_ReadShot(g_st_detail.id, g_st_shot);
  g_arm_state = -1;
  g_modal = MODAL_STATE;
}

static void StatesTouch(int x, int y) {
  if (UiIn(StNewRect(), x, y)) {
    NewState();
  } else if (y >= kStListY0 && y < kStListY1 && g_states_n) {
    // A card opens on release, and only if the touch never became a drag.
    g_st_touch.active = true;
    g_st_touch.dragging = false;
    g_st_touch.bar = x >= kStBarHitX && StMaxScroll() > 0;
    g_st_touch.start_y = g_st_touch.last_y = y;
    if (g_st_touch.bar) StScrollToBar(y);
  }
}

static bool StatesTouchMove(int y) {
  if (!g_st_touch.active) return false;
  const int before = g_st_scroll;
  if (g_st_touch.bar) {
    StScrollToBar(y);
  } else if (g_st_touch.dragging || abs(y - g_st_touch.start_y) >= kStDragSlop) {
    g_st_touch.dragging = true;
    g_st_scroll += g_st_touch.last_y - y;
    StClampScroll();
  } else {
    return false;
  }
  g_st_touch.last_y = y;
  return g_st_scroll != before;
}

static void StatesTouchUp(void) {
  if (!g_st_touch.active) return;
  g_st_touch.active = false;
  if (g_st_touch.dragging || g_st_touch.bar) return;
  const int at = g_st_touch.start_y - kStListY0 + g_st_scroll;
  const int i = at / kStCardPitch;
  if (i >= 0 && i < g_states_n && at % kStCardPitch < kStCardH) {
    g_st_sel = i + 1;
    OpenState(i);
  }
}

// ---- One state in full -----------------------------------------------------------
static Rect StMarkRect(int i) { return (Rect){ 62 + i * 30, 166, 26, 14 }; }
static Rect StButtonRect(int i) { return (Rect){ 13 + i * 75, 194, 70, 24 }; }   // LOAD, SAVE OVER, DELETE, CLOSE

static bool StArmed(int action) { return g_arm_state == g_st_detail.id && g_arm_action == action && osGetTime() - g_arm_ms < ARM_MS; }

static void DrawStateDetail(Surface s) {
  const StateInfo *si = &g_st_detail;
  DrawWindow(s, GameTextOr(Tr(kStrSaveStates), "SAVE STATES"));
  {   // its number and when it was saved, on the frame's bottom edge
    char num[12];
    snprintf(num, sizeof(num), "%d", StPosition(si->id));
    UiFillRect(s, 16, kWinY1, 8 + GameTextWidth(num), 8, RGB(0, 0, 0));
    DrawGameText(s, 20, kWinY1, 1, RGB(255, 255, 255), num);
  }
  if (si->has_info) {
    const time_t t = (time_t)si->saved_at;
    struct tm *tm = gmtime(&t);
    char buf[24] = "";
    if (tm) snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min);
    if (tm) DrawEdgeText(s, 300 - UiTextWidth(buf, 1), kWinY1, buf);
  }
  // The screenshot, 1:1.
  const int sx = 14, sy = 35;
  UiFillRect(s, sx - 1, sy - 1, kStateShotW + 2, kStateShotH + 2, RGB(60, 75, 100));
  if (g_st_shot_ok) {
    for (int y = 0; y < kStateShotH; y++) {
      for (int x = 0; x < kStateShotW; x++) {
        const uint16_t c = g_st_shot[y * kStateShotW + x];
        const unsigned r = c >> 11 & 31, g = c >> 5 & 63, b = c & 31;
        s.px[(sx + x) * s.h + (s.h - 1 - (sy + y))] = RGB(r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2);
      }
    }
  } else {
    UiFillRect(s, sx, sy, kStateShotW, kStateShotH, RGB(14, 18, 28));
    UiDrawTextCentered(s, sx + kStateShotW / 2, sy + kStateShotH / 2 - 3, COL_FAINT, Tr(kStrNoImage));
  }
  // What Samus had.
  const int tx = 222;
  int y = 35;
  if (si->has_info) {
    UiDrawTextf(s, tx, y, RGB(170, 210, 245), "%s %02X", TrAreaShort(si->area < kSmAreaCount ? si->area : 0), si->room), y += 13;
    UiDrawTextf(s, tx, y, COL_ENERGY, "E %u/%u", si->health, si->max_health), y += 12;
    if (si->max_reserve) UiDrawTextf(s, tx, y, COL_RESERVE, "RES %u/%u", si->reserve, si->max_reserve), y += 12;
    UiDrawTextf(s, tx, y, COL_MISSILE, "M %u/%u", si->missiles, si->max_missiles), y += 12;
    UiDrawTextf(s, tx, y, COL_GOOD, "S %u/%u", si->supers, si->max_supers), y += 12;
    UiDrawTextf(s, tx, y, COL_WARN, "PB %u/%u", si->pbs, si->max_pbs), y += 12;
    UiDrawTextf(s, tx, y, COL_DIM, "%s %u:%02u", Tr(kStrTime), si->hours, si->minutes), y += 14;
    if (si->version[0] && si->version[0] != '-') UiDrawTextf(s, tx, y, COL_FAINT, "%.14s", si->version);
  } else {
    UiDrawText(s, tx, y, 1, COL_DIM, Tr(kStrSavedNoDetails));
  }
  // The mark.
  UiDrawText(s, 16, 169, 1, COL_DIM, Tr(kStrMark));
  for (int i = 0; i < kStateMarks; i++) {
    const Rect r = StMarkRect(i);
    UiFillRect(s, r.x - 1, r.y - 1, r.w + 2, r.h + 2, i == si->mark ? RGB(255, 255, 255) : RGB(30, 38, 55));
    UiFillRect(s, r.x, r.y, r.w, r.h, kMarkColors[i]);
  }
  // LOAD, SAVE OVER and DELETE take a second tap.
  static const UiStr kLabels[4] = { kStrLoad, kStrSaveOver, kStrDelete, kStrClose };
  bool rom = true;   // the same letters on the four
  for (int i = 0; i < 4; i++) rom &= GameFits(Tr(kLabels[i]), StButtonRect(i).w - 6);
  for (int i = 0; i < 4; i++) {
    const bool armed = i < 3 && StArmed(i + 1);
    DrawGameButtonAs(s, StButtonRect(i), armed ? "OK?" : Tr(kLabels[i]), rom || armed, armed);
  }
}

static void StateDetailTouch(int x, int y) {
  StateInfo *si = &g_st_detail;
  for (int i = 0; i < kStateMarks; i++) {
    if (!UiIn(StMarkRect(i), x, y)) continue;
    si->mark = i;
    if (si->has_info) States_WriteInfo(si);
    for (int k = 0; k < g_states_n; k++)
      if (g_states[k].id == si->id) g_states[k].mark = i;
    return;
  }
  if (UiIn(StButtonRect(3), x, y)) {
    g_modal = MODAL_NONE;
    return;
  }
  for (int i = 0; i < 3; i++) {
    if (!UiIn(StButtonRect(i), x, y)) continue;
    const int action = i + 1;
    if (!StArmed(action)) {
      g_arm_state = si->id;
      g_arm_action = action;
      g_arm_ms = osGetTime();
      return;
    }
    g_arm_state = -1;
    if (action == 3) {
      const int number = StPosition(si->id);
      BottomUi_Busy();
      States_Delete(si->id);
      RefreshSlots();
      StClampScroll();
      char buf[48];
      snprintf(buf, sizeof(buf), Tr(kStrStateDeleted), number);
      Toast(buf);
      g_modal = MODAL_NONE;
    } else {
      g_ui.save_slot = si->id;
      if (action == 1) g_ui.req_load_state = true;
      else g_ui.req_save_state = true;
      g_modal = MODAL_NONE;
    }
    return;
  }
  g_arm_state = -1;
}

void BottomUi_StateInfoNow(int slot, void *state_info) {
  int mark = 0;   // saving over a state keeps its mark
  for (int i = 0; i < g_states_n; i++)
    if (g_states[i].id == slot) mark = g_states[i].mark;
  CurrentStateInfo(state_info, slot, mark);
}

// Nothing here touches the SD card: the state's files are written by another thread (States_SaveAsync), and the
// game would wait for the card behind it.
void BottomUi_StateSaved(int slot, bool ok, const void *state_info) {
  if (ok && state_info) {
    const StateInfo *now = state_info;
    int at = -1;
    for (int i = 0; i < g_states_n; i++)
      if (g_states[i].id == slot) at = i;
    if (at >= 0) {   // saved over: its new date and picture, in its place (the list is by creation, States_Scan)
      g_states[at] = *now;
    } else {   // a new one: the newest, first
      if (g_states_n < kStListMax) g_states_n++;
      at = g_states_n - 1;
      g_states_total++;
      for (int i = at; i > 0; i--) g_states[i] = g_states[i - 1];
      g_states[0] = *now;
    }
  } else if (!ok) {
    RefreshSlots();
  }
  char buf[64];
  snprintf(buf, sizeof(buf), Tr(ok ? kStrSavedSlot : kStrSaveFailed), StPosition(slot));
  Toast(buf);
}

// A loaded state or a reset brings its own RAM: the MAX backup and the forced maps no
// longer describe it.
static void ForgetDebugState(void) {
  g_cheats.max_mode = false;
  SmMap_DebugForget();
}

void BottomUi_StateLoaded(int slot, bool ok) {
  if (ok) ForgetDebugState();
  char buf[64];
  snprintf(buf, sizeof(buf), Tr(ok ? kStrLoadedSlot : kStrLoadFailed), StPosition(slot));
  Toast(buf);
}

void BottomUi_GameReset(void) {
  ForgetDebugState();
  Toast(Tr(kStrGameReset));
}

static void SelectTab(Tab t);
void BottomUi_MapStationUsed(void) {
  if (g_modal == MODAL_REPORT) return;   // a capture being written up stays
  SelectTab(TAB_MAP);
  MapBackToSamus();
  g_map_fade.asked = true;
  g_dirty = 2;
}

// ---- The MENU page ----------------------------------------------------------------
// The OPTIONS tab in the pause screen's frame: a list of orange rows, each opening a page of settings (its name in the
// frame, the arrows beside it change the page), another tab or a window. A tap on a setting picks and changes it, and the
// bottom of the frame says what the one picked does. MENU at the bottom of the screen goes back to the list. With the game
// held by START the D-pad picks and changes them (PadMenu).

typedef enum {
  OPT_PACING, OPT_AUDIO, OPT_FPS, OPT_LANGUAGE, OPT_DISPLAY, OPT_WIDE, OPT_AUTO_UPDATE, OPT_CHANNEL,
  OPT_UPDATES, OPT_HUD, OPT_NOTES, OPT_SPOILERS, OPT_CONTROLS, OPT_BUTTONS, OPT_AUTO_BOMB, OPT_CHARGE_PULL, OPT_AUTO_RUN,
  OPT_HUD_SPREAD, OPT_HUD_SIDE, OPT_HEAVY, OPT_AIR_SPIN, OPT_AUTO_SPACE, OPT_REDUX, OPT_REDUX_LIST, OPT_PAD_HELP, OPT_VOLUME, OPT_MUSIC, OPT_SFX, OPT_RESET, OPT_COUNT
} OptCell;

// Each setting's name (kStrCount: FPS, the same in every language) and what it does.
static const struct { UiStr label, info; } kOpts[OPT_COUNT] = {
  [OPT_PACING] = { kStrPacing, kStrOptInfoPacing }, [OPT_AUDIO] = { kStrAudio, kStrOptInfoAudio },
  [OPT_FPS] = { kStrCount, kStrOptInfoFps }, [OPT_LANGUAGE] = { kStrLanguage, kStrOptInfoLanguage },
  [OPT_DISPLAY] = { kStrDisplay, kStrOptInfoDisplay }, [OPT_WIDE] = { kStrView, kStrOptInfoView },
  [OPT_AUTO_UPDATE] = { kStrUpdate, kStrOptInfoAutoUpdate }, [OPT_CHANNEL] = { kStrChannel, kStrOptInfoChannel },
  [OPT_UPDATES] = { kStrUpdsLabel, kStrOptInfoUpdates }, [OPT_HUD] = { kStrHud, kStrOptInfoHud },
  [OPT_NOTES] = { kStrWhatsNew, kStrOptInfoNotes }, [OPT_SPOILERS] = { kStrSpoilers, kStrOptInfoSpoilers },
  [OPT_CONTROLS] = { kStrControls, kStrOptInfoControls }, [OPT_BUTTONS] = { kStrOptButtons, kStrOptInfoHelp },
  [OPT_AUTO_BOMB] = { kStrAutoBomb, kStrOptInfoAutoBomb }, [OPT_CHARGE_PULL] = { kStrChargePull, kStrOptInfoChargePull },
  [OPT_AUTO_RUN] = { kStrAutoRun, kStrOptInfoAutoRun }, [OPT_HUD_SPREAD] = { kStrHudSpread, kStrOptInfoHudSpread },
  [OPT_HUD_SIDE] = { kStrHudLayout, kStrOptInfoHudLayout },
  [OPT_HEAVY] = { kStrHeavy, kStrOptInfoHeavy }, [OPT_AIR_SPIN] = { kStrAirSpin, kStrOptInfoAirSpin },
  [OPT_AUTO_SPACE] = { kStrAutoSpace, kStrOptInfoAutoSpace }, [OPT_REDUX] = { kStrRedux, kStrOptInfoRedux },
  [OPT_REDUX_LIST] = { kStrOptReduxList, kStrOptInfoRedux }, [OPT_PAD_HELP] = { kStrOptPadHelp, kStrOptInfoPadHelp }, [OPT_VOLUME] = { kStrVolume, kStrOptInfoVolume },
  [OPT_MUSIC] = { kStrMusic, kStrOptInfoMusic }, [OPT_SFX] = { kStrSfx, kStrOptInfoSfx },
  [OPT_RESET] = { kStrResetGame, kStrOptInfoReset },
};

enum { kPageControls, kPagePlay, kPageScreen, kPageSound, kPageGeneral, kMenuPages, kMenuRoot = -1 };
static const struct { UiStr title; const char *en; int n; uint8_t opt[7]; } kPages[kMenuPages] = {
  [kPageControls] = { kStrControls, "CONTROLS", 7, { OPT_CONTROLS, OPT_BUTTONS, OPT_PAD_HELP, OPT_AUTO_BOMB, OPT_AUTO_RUN, OPT_AIR_SPIN, OPT_AUTO_SPACE } },
  [kPagePlay] = { kStrOptPlay, "PLAY", 4, { OPT_CHARGE_PULL, OPT_HEAVY, OPT_REDUX, OPT_REDUX_LIST } },
  [kPageScreen] = { kStrOptScreen, "SCREEN", 7, { OPT_DISPLAY, OPT_WIDE, OPT_HUD_SPREAD, OPT_HUD, OPT_HUD_SIDE, OPT_FPS, OPT_PACING } },
  [kPageSound] = { kStrOptSound, "SOUND", 4, { OPT_AUDIO, OPT_VOLUME, OPT_MUSIC, OPT_SFX } },
  [kPageGeneral] = { kStrOptGeneral, "GENERAL", 7, { OPT_LANGUAGE, OPT_SPOILERS, OPT_AUTO_UPDATE, OPT_CHANNEL, OPT_UPDATES, OPT_NOTES, OPT_RESET } },
};

// The list: each row opens one of those pages, a tab or the items window.
enum { kMenuStates = -2, kMenuAchievements = -3, kMenuItems = -4 };
static const struct { UiStr label; const char *en; int page; } kMenu[] = {
  { kStrSaveStates, "SAVE STATES", kMenuStates }, { kStrControls, "CONTROLS", kPageControls }, { kStrOptPlay, "PLAY", kPagePlay },
  { kStrOptScreen, "SCREEN", kPageScreen }, { kStrOptSound, "SOUND", kPageSound }, { kStrRaAchievements, "ACHIEVEMENTS", kMenuAchievements },
  { kStrItems, "ITEMS", kMenuItems }, { kStrOptGeneral, "GENERAL", kPageGeneral },
};
enum { kMenuCount = sizeof(kMenu) / sizeof(kMenu[0]) };

static int g_menu_page = kMenuRoot;
static int g_menu_sel, g_page_sel;   // the row picked in the list, and in the page open
static int g_menu_slider = -1;       // the setting whose bar the touch drags

static Rect MenuRowRect(int i) { return (Rect){ 44, 43 + i * 19, 232, 18 }; }
static Rect OptRowRect(int i) { return (Rect){ 12, 43 + i * 16, 296, 15 }; }
enum { kOptInfoY = 161, kOptInfoLines = 3, kOptInfoChars = 48 };
#if DEBUG_TOOLS
static Rect MenuDebugRect(void) { return (Rect){ 248, 198, 60, 12 }; }
#endif

#define COL_GAME_ON   RGB(255, 181, 0)      // the pause screen's button lit
#define COL_GAME_EDGE RGB(82, 81, 82)
#define COL_GAME_DIM  RGB(145, 145, 145)

// A text in the ROM's letters, or in the interface's font when they cannot write it.
static bool GameWritable(const char *t) { return GameTextOr(t, NULL) != NULL; }
static int MenuTextWidth(const char *t) { return GameWritable(t) ? GameTextWidth(t) : UiTextWidth(t, 1); }
static void DrawMenuText(Surface s, int x, int y, uint32_t col, const char *t) {
  if (GameWritable(t)) DrawGameText(s, x, y, 1, col, t);
  else UiDrawText(s, x, y, 1, col, t);
}

static void DrawMenuBall(Surface s, int x, int y) {
  UiFillRect(s, x + 1, y, 4, 6, RGB(200, 0, 0));
  UiFillRect(s, x, y + 1, 6, 4, RGB(200, 0, 0));
  UiFillRect(s, x + 1, y + 1, 2, 2, RGB(255, 190, 190));
}

// A page's row: lit when picked, with the value at its right end.
static void DrawMenuRow(Surface s, Rect r, bool picked, const char *label, const char *value, uint32_t value_col) {
  UiFillRect(s, r.x, r.y, r.w, r.h, picked ? RGB(152, 112, 200) : COL_GAME_EDGE);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, picked ? COL_GAME_ON : RGB(0, 0, 0));
  if (picked) DrawMenuBall(s, r.x + 5, r.y + 5);
  DrawMenuText(s, r.x + 15, r.y + 4, picked ? RGB(0, 0, 0) : RGB(255, 255, 255), label);
  if (value) DrawMenuText(s, r.x + r.w - 7 - MenuTextWidth(value), r.y + 4, picked ? RGB(0, 0, 0) : value_col, value);
}

// A row in half the width, for a page with two columns: lit only when the buttons pick it. Both texts in the same letters.
static void DrawMenuCell(Surface s, Rect r, const char *label, const char *value, bool dim) {
  const bool on = Focused(r) || Pressed(r);
  if (Focused(r)) g_focus_drawn = true;
  const uint32_t ink = on ? RGB(0, 0, 0) : RGB(255, 255, 255), vink = on ? ink : dim ? COL_GAME_DIM : COL_GAME_ON;
  UiFillRect(s, r.x, r.y, r.w, r.h, on ? RGB(152, 112, 200) : COL_GAME_EDGE);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, on ? COL_GAME_ON : RGB(0, 0, 0));
  const int gw = GameTextWidth(label) + (value ? GameTextWidth(value) + 8 : 0);
  if (GameWritable(label) && (!value || GameWritable(value)) && gw <= r.w - 10) {
    DrawGameText(s, r.x + 5, r.y + 4, 1, ink, label);
    if (value) DrawGameText(s, r.x + r.w - 5 - GameTextWidth(value), r.y + 4, 1, vink, value);
  } else {
    UiDrawText(s, r.x + 5, r.y + 5, 1, ink, label);
    if (value) UiDrawText(s, r.x + r.w - 5 - UiTextWidth(value, 1), r.y + 5, 1, vink, value);
  }
}

// The FPS counter's corner: a small screen with a block in the corner. Its right end at `x`.
static void DrawFpsCornerIcon(Surface s, int x, int y, int corner, bool picked) {
  x -= 22;
  UiFrameRect(s, x, y, 22, 11, picked ? RGB(0, 0, 0) : COL_GAME_DIM);
  const int bx = corner == 2 || corner == 4 ? x + 22 - 9 : x + 1, by = corner >= 3 ? y + 11 - 5 : y + 1;
  UiFillRect(s, bx, by, 8, 4, picked ? RGB(0, 0, 0) : COL_GAME_ON);
}

static int DrawWrapped(Surface s, int x, int y, int chars, int lines, uint32_t col, const char *text);

// The settings whose value is a bar to drag: HUD SPREAD (#63) and the sound's volumes (#67).
typedef struct { OptCell cell; int *value; int max, step; } OptSlider;
static const OptSlider kOptSliders[] = {
  { OPT_HUD_SPREAD, &g_ui.hud_spread, 100, 5 },
  { OPT_VOLUME, &g_ui.volume, kAudioVolumeMax, 10 },
  { OPT_MUSIC, &g_ui.music_volume, kAudioMixMax, 10 },
  { OPT_SFX, &g_ui.sfx_volume, kAudioMixMax, 10 },
};
static const OptSlider *SliderOf(int opt) {
  for (size_t i = 0; i < sizeof(kOptSliders) / sizeof(kOptSliders[0]); i++)
    if ((int)kOptSliders[i].cell == opt) return &kOptSliders[i];
  return NULL;
}

// Whether a slider applies now: HUD SPREAD is for WIDE, the volumes for when the sound is on.
static bool SliderLive(const OptSlider *sl) {
  return sl->cell == OPT_HUD_SPREAD ? g_ui.wide : g_ui.audio_on;
}

// A slider's bar in its row, 0 at the left end; a long name takes some of it.
static Rect SliderBarRect(Rect row, const OptSlider *sl) {
  const int name = row.x + 15 + MenuTextWidth(Tr(kOpts[sl->cell].label)) + 10, x = name > 150 ? name : 150;
  return (Rect){ x, row.y + 5, 262 - x, 5 };
}

static int SliderAt(Rect bar, const OptSlider *sl, int x) {
  const int v = (x - bar.x) * sl->max / (bar.w - 1);
  return v < 0 ? 0 : v > sl->max ? sl->max : (v + sl->step / 2) / sl->step * sl->step;
}

static void DrawSliderRow(Surface s, Rect r, bool picked, const OptSlider *sl) {
  const bool on = SliderLive(sl);
  char buf[8];
  snprintf(buf, sizeof(buf), "%d%%", *sl->value);
  DrawMenuRow(s, r, picked, Tr(kOpts[sl->cell].label), buf, on ? COL_GAME_ON : COL_GAME_DIM);
  const Rect b = SliderBarRect(r, sl);
  const uint32_t ink = picked ? RGB(0, 0, 0) : on ? COL_GAME_ON : COL_GAME_DIM;
  const int fill = (b.w - 1) * *sl->value / sl->max;
  UiFillRect(s, b.x, b.y + 1, b.w, b.h - 2, picked ? RGB(176, 120, 0) : COL_GAME_EDGE);
  UiFillRect(s, b.x, b.y + 1, fill, b.h - 2, ink);
  if (sl->max > 100) UiFillRect(s, b.x + (b.w - 1) * 100 / sl->max, b.y - 1, 1, b.h + 2, ink);   // 100 %, the original's level
  UiFillRect(s, b.x + fill - 2, b.y - 2, 5, b.h + 4, picked ? RGB(0, 0, 0) : on ? RGB(255, 255, 255) : COL_GAME_DIM);
}

// A setting's value as its row shows it (NULL: none), and whether it is off or waiting (dimmed) in *dim.
static const char *OptValue(int opt, bool *dim) {
  static const UiStr kPaceNames[kPaceCount] = { kStrAuto, kStrPaceLock, kStrPaceNoSkip };
  bool on;
  switch (opt) {
  case OPT_PACING: return Tr(kPaceNames[g_ui.pacing]);
  case OPT_LANGUAGE: return UiLang_Name(g_ui_lang);
  case OPT_DISPLAY: return Tr(g_ui.pixel_perfect ? kStrPixelP : kStrScaled);
  case OPT_WIDE: *dim = !g_ui.wide; return Tr(g_ui.wide ? kStrViewWide : kStrViewOriginal);
  case OPT_HUD: *dim = !g_ui.hud_auto_hide;
    return Tr(g_ui.hud_auto_hide == 2 ? kStrHudBottomOnly : g_ui.hud_auto_hide ? kStrHudHidden : kStrHudShown);
  case OPT_HUD_SIDE: *dim = !g_ui.hud_side; return Tr(g_ui.hud_side ? kStrHudSide : kStrHudTop);
  case OPT_CONTROLS: return Tr(ModernControls_On() ? kStrModern : kStrClassic);
  case OPT_AUTO_UPDATE: *dim = !g_ui.auto_update; return Tr(g_ui.auto_update ? kStrAuto : kStrNo);
  case OPT_CHANNEL: return Tr(g_ui.update_beta ? kStrChanBeta : kStrChanStable);
  case OPT_NOTES: *dim = true; return Updater_RemoteTag();
  case OPT_UPDATES:
    switch (Updater_State()) {
    case UPD_CHECKING: *dim = true; return Tr(kStrUpdsChecking);
    case UPD_UP_TO_DATE: return Tr(kStrUpdUpToDate);
    case UPD_AVAILABLE: return Tr(kStrUpdsNew);
    case UPD_DOWNLOADING: *dim = true; return Tr(kStrUpdsInstalling);
    case UPD_INSTALLED: return Tr(kStrUpdsRestart);
    case UPD_ERROR: return Tr(kStrUpdsError);
    default: *dim = true; return Tr(kStrUpdsCheck);
    }
  case OPT_BUTTONS: case OPT_REDUX_LIST: case OPT_PAD_HELP: case OPT_RESET: return NULL;
  case OPT_FPS: on = false; break;                        // on, its row has the corner's icon
  case OPT_AUDIO: on = g_ui.audio_on; break;
  case OPT_SPOILERS: on = g_show_spoilers; break;
  case OPT_AUTO_BOMB: on = AutoBomb_On(); break;          // auto_bomb.c
  case OPT_CHARGE_PULL: on = g_rtl_charge_pull; break;    // this one and the next ones: sm_rtl.h, off by default
  case OPT_AUTO_RUN: on = AutoRun_On(); break;            // auto_run.c, #60
  case OPT_HEAVY: on = g_rtl_heavy_physics; break;        // #65
  case OPT_AIR_SPIN: on = g_rtl_air_spin; break;          // #68
  case OPT_AUTO_SPACE: on = g_rtl_auto_space_jump; break; // #73
  default: on = g_rtl_redux; break;                       // P4.26
  }
  *dim = !on;
  return Tr(on ? kStrOn : kStrOff);
}

static void DrawOptions(Surface s) {
  if (g_menu_page == kMenuRoot) {
    DrawMapFrame(s, "MENU", false);
    DrawMapGrid(s, 0, 0);
    for (int i = 0; i < kMenuCount; i++) {
      const Rect r = MenuRowRect(i);
      const bool lit = g_start_paused ? i == g_menu_sel : true;   // without the buttons nothing is picked: a tap opens it
      UiFillRect(s, r.x, r.y, r.w, r.h, lit ? RGB(152, 112, 200) : RGB(110, 110, 110));
      UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, Pressed(r) ? RGB(255, 255, 255) : lit ? COL_GAME_ON : COL_GAME_DIM);
      if (lit) DrawMenuBall(s, r.x + 9, r.y + 6);
      DrawGameText(s, r.x + 26, r.y + 1, 2, lit ? RGB(0, 0, 0) : RGB(66, 66, 66), GameTextOr(Tr(kMenu[i].label), kMenu[i].en));
    }
#if DEBUG_TOOLS
    UiFillRect(s, 260, MAP_VIEW_Y1, 44, 8, RGB(0, 0, 0));
    DrawGameText(s, 262, MAP_VIEW_Y1, 1, Pressed(MenuDebugRect()) ? COL_GAME_ON : RGB(255, 255, 255), "DEBUG");
#endif
    return;
  }
  DrawMapFrame(s, GameTextOr(Tr(kPages[g_menu_page].title), kPages[g_menu_page].en), true);
  DrawMapGrid(s, 0, 0);
  for (int i = 0; i < kPages[g_menu_page].n; i++) {
    const int opt = kPages[g_menu_page].opt[i];
    const Rect r = OptRowRect(i);
    const bool picked = i == g_page_sel;
    const OptSlider *sl = SliderOf(opt);
    if (sl) {
      DrawSliderRow(s, r, picked, sl);
      continue;
    }
    bool dim = false;
    const char *value = OptValue(opt, &dim);
    const bool corner = opt == OPT_FPS && g_ui.fps_overlay;
    DrawMenuRow(s, r, picked, kOpts[opt].label == kStrCount ? "FPS" : Tr(kOpts[opt].label), corner ? NULL : value, dim ? COL_GAME_DIM : COL_GAME_ON);
    if (corner) DrawFpsCornerIcon(s, r.x + r.w - 7, r.y + 2, g_ui.fps_overlay, picked);
  }
  // What the one picked does.
  UiFillRect(s, MAP_X0 + 4, kOptInfoY - 5, MAP_W - 8, 38, RGB(0, 0, 0));
  DrawWrapped(s, MAP_X0 + 10, kOptInfoY, kOptInfoChars, kOptInfoLines, RGB(255, 255, 255), Tr(kOpts[kPages[g_menu_page].opt[g_page_sel]].info));
  if (g_menu_page == kPageGeneral) {   // the version and the ROM, on the frame's bottom edge
    char buf[96];
    snprintf(buf, sizeof(buf), "%s   ROM %.8s%s", g_rom_info.version, g_rom_info.rom_sha1, g_rom_info.rom_had_header ? " (HEADER)" : "");
    const int w = UiTextWidth(buf, 1);
    UiFillRect(s, 156 - w / 2, MAP_VIEW_Y1, w + 8, 8, RGB(0, 0, 0));
    UiDrawTextCentered(s, SCREEN_W / 2, MAP_VIEW_Y1, COL_GAME_DIM, buf);
  }
}

static void OpenNotes(void);
static void OpenControlsHelp(void);
static void OpenReduxHelp(void);

// CONTROLS (and config.ini): the scheme and the item boxes' lines that go with it.
static void SetControls(bool modern) {
  ModernControls_Set(modern);
  GameText_SetModernLines(modern);
}

static int Cycle(int v, int dir, int n) { return (v + dir + n) % n; }

// Changes a setting (or opens its window): `dir` -1 to the value before, 1 to the next one. A slider moves by a step.
static void OptChange(int opt, int dir) {
  const OptSlider *sl = SliderOf(opt);
  if (sl) {
    const int v = *sl->value + dir * sl->step;
    *sl->value = v < 0 ? 0 : v > sl->max ? sl->max : v;
    return;
  }
  switch ((OptCell)opt) {
  case OPT_PACING:
    g_ui.pacing = Cycle(g_ui.pacing, dir, kPaceCount);
    if (g_ui.pacing == kPaceNoSkip) Toast(Tr(kStrFrameSkipOffToast));
    break;
  case OPT_AUDIO: g_ui.audio_on = !g_ui.audio_on; break;
  case OPT_FPS: g_ui.fps_overlay = Cycle(g_ui.fps_overlay, dir, 5); break;
  case OPT_DISPLAY: g_ui.pixel_perfect = !g_ui.pixel_perfect; break;
  case OPT_WIDE: g_ui.wide = !g_ui.wide; break;
  case OPT_LANGUAGE: UiLang_Set(Cycle(g_ui_lang, dir, UiLang_Count())); break;
  case OPT_AUTO_UPDATE: g_ui.auto_update = !g_ui.auto_update; break;
  case OPT_CHANNEL:
    g_ui.update_beta = !g_ui.update_beta;
    Updater_SetBeta(g_ui.update_beta);
    break;
  case OPT_HUD: g_ui.hud_auto_hide = (g_ui.hud_auto_hide + 1) % 3; break;
  case OPT_HUD_SIDE: g_ui.hud_side = !g_ui.hud_side; break;
  case OPT_CONTROLS: SetControls(!ModernControls_On()); break;
  case OPT_BUTTONS: OpenControlsHelp(); break;
  case OPT_AUTO_BOMB: AutoBomb_Set(!AutoBomb_On()); break;
  case OPT_CHARGE_PULL: g_rtl_charge_pull = !g_rtl_charge_pull; break;
  case OPT_AUTO_RUN: AutoRun_Set(!AutoRun_On()); break;
  case OPT_HEAVY: g_rtl_heavy_physics = !g_rtl_heavy_physics; break;
  case OPT_AIR_SPIN: g_rtl_air_spin = !g_rtl_air_spin; break;
  case OPT_AUTO_SPACE: g_rtl_auto_space_jump = !g_rtl_auto_space_jump; break;
  case OPT_REDUX: g_rtl_redux = !g_rtl_redux; break;
  case OPT_REDUX_LIST: OpenReduxHelp(); break;
  case OPT_PAD_HELP: g_modal = MODAL_PAD_HELP; break;
  case OPT_SPOILERS: g_show_spoilers = !g_show_spoilers; break;
  case OPT_NOTES: OpenNotes(); break;
  case OPT_UPDATES: Updater_CheckNow(); break;   // a newer build asks (the prompt); the result shows in the row
  case OPT_RESET: g_modal = MODAL_RESET; break;
  default: break;
  }
}

static bool OptOpensWindow(int opt) {
  return opt == OPT_BUTTONS || opt == OPT_REDUX_LIST || opt == OPT_PAD_HELP || opt == OPT_NOTES || opt == OPT_UPDATES || opt == OPT_RESET;
}

static void MenuOpenPage(int page) {
  g_menu_page = page;
  g_page_sel = 0;
  g_menu_slider = -1;
}

static void MenuStepPage(int step) {
  MenuOpenPage(Cycle(g_menu_page, step, kMenuPages));
  for (int i = 0; i < kMenuCount; i++)
    if (kMenu[i].page == g_menu_page) g_menu_sel = i;   // where going back leaves the list
}

static void MenuOpen(int i) {
  g_menu_sel = i;
  switch (kMenu[i].page) {
  case kMenuStates: SelectTab(TAB_STATES); break;
  case kMenuAchievements: SelectTab(TAB_ACHIEVEMENTS); break;
  case kMenuItems: OpenItems(ShownMapArea()); break;
  default: MenuOpenPage(kMenu[i].page); break;
  }
}

// The slider dragged takes the value at column x.
static bool MenuSliderTo(int x) {
  const OptSlider *sl = SliderOf(g_menu_slider);
  if (!sl) return false;
  const int v = SliderAt(SliderBarRect(OptRowRect(g_page_sel), sl), sl, x);
  if (v == *sl->value) return false;
  *sl->value = v;
  return true;
}

static void OptionsTouch(int x, int y) {
  if (g_menu_page == kMenuRoot) {
#if DEBUG_TOOLS
    if (UiIn(MenuDebugRect(), x, y)) {
      SelectTab(TAB_DEBUG);
      return;
    }
#endif
    for (int i = 0; i < kMenuCount; i++)
      if (UiIn(MenuRowRect(i), x, y)) {
        MenuOpen(i);
        return;
      }
    return;
  }
  if (y >= 26 && y < MAP_Y0) {
    if (x >= g_map_name_x0 - 32 && x < g_map_name_x0) MenuStepPage(-1);
    else if (x >= g_map_name_x1 && x < g_map_name_x1 + 32) MenuStepPage(1);
    return;
  }
  for (int i = 0; i < kPages[g_menu_page].n; i++) {
    const Rect r = OptRowRect(i);
    if (!UiIn((Rect){ r.x, r.y, r.w, r.h + 1 }, x, y)) continue;
    const int opt = kPages[g_menu_page].opt[i];
    const OptSlider *sl = SliderOf(opt);
    g_page_sel = i;
    if (!sl) {
      OptChange(opt, 1);
    } else if (x >= SliderBarRect(r, sl).x - 6) {   // on its name: only picked
      g_menu_slider = opt;
      MenuSliderTo(x);
    }
    return;
  }
}

// ---- Modals ---------------------------------------------------------------------

static Rect YesRect(void) { return (Rect){ 56, 134, 96, 24 }; }
static Rect NoRect(void) { return (Rect){ 168, 134, 96, 24 }; }

// A question's first line, in the ROM's letters if they fit.
static void DrawAskTitle(Surface s, int y, const char *t) {
  if (GameFits(t, 220)) DrawGameText(s, SCREEN_W / 2 - GameTextWidth(t) / 2, y, 1, COL_TITLE, t);
  else UiDrawTextCentered(s, SCREEN_W / 2, y, COL_TITLE, t);
}

static void DrawResetModal(Surface s) {
  DrawAskFrame(s, 164);
  DrawAskTitle(s, 84, Tr(kStrResetQuestion));
  UiDrawTextCentered(s, SCREEN_W / 2, 104, COL_TEXT, Tr(kStrResetLost1));
  UiDrawTextCentered(s, SCREEN_W / 2, 114, COL_TEXT, Tr(kStrResetLost2));
  DrawGameButton(s, YesRect(), Tr(kStrReset));
  DrawGameButton(s, NoRect(), Tr(kStrCancel));
}

static void ResetModalTouch(int x, int y) {
  if (UiIn(YesRect(), x, y)) {
    g_ui.req_reset = true;
    g_modal = MODAL_NONE;
  } else if (UiIn(NoRect(), x, y)) {
    g_modal = MODAL_NONE;
  }
}


// ---- Controls window ------------------------------------------------------------
// OPTIONS -> "?" beside CONTROLS: what each button does, a tab for each scheme (the one in use
// first). The original's buttons are read from the game's own configuration (CONTROLLER SETTING
// MODE can move them); the modern ones are fixed (modern_controls.c).

static bool g_controls_help_modern;   // the tab shown
static Rect ControlsTabRect(int i) { return (Rect){ 14 + i * 94, 31, 90, 15 }; }
static Rect ControlsCloseRect(void) { return (Rect){ 116, 207, 88, 18 }; }

static void OpenControlsHelp(void) {
  g_controls_help_modern = ModernControls_On();
  g_modal = MODAL_CONTROLS;
}

// A SNES button mask of the game's configuration as the 3DS button's name (`fallback`: none set).
static const char *ButtonName(uint16_t mask, const char *fallback) {
  static const struct { uint16_t bit; const char *name; } kNames[] = {
    { 0x0080, "A" }, { 0x8000, "B" }, { 0x0040, "X" }, { 0x4000, "Y" }, { 0x0020, "L" }, { 0x0010, "R" },
    { 0x2000, "SELECT" }, { 0x1000, "START" },
  };
  for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++)
    if (mask & kNames[i].bit) return kNames[i].name;
  return fallback;
}

// A key as the console shows it: a small box with its name, or the D-pad (DOWN: its lower arm lit).
// Returns its width.
static int DrawKey(Surface s, int x, int y, const char *name) {
  if (!strcmp(name, "DPAD") || !strcmp(name, "DOWN")) {
    const uint32_t ink = RGB(200, 168, 240);
    UiFillRect(s, x + 4, y, 3, 11, ink);
    UiFillRect(s, x, y + 4, 11, 3, ink);
    if (name[1] == 'O') UiFillRect(s, x + 4, y + 7, 3, 4, COL_WARN);
    return 11;
  }
  const int w = UiTextWidth(name, 1) + 6;
  UiFillRect(s, x, y, w, 11, RGB(44, 24, 80));
  UiFrameRect(s, x, y, w, 11, RGB(152, 112, 200));
  UiDrawText(s, x + 3, y + 2, 1, COL_TEXT, name);
  return w;
}

// "R+X": the keys of one row with a + between them.
// Keys pressed together ("R+X") or either one ("X/ZR").
static void DrawKeys(Surface s, int x, int y, const char *keys) {
  char buf[32];
  snprintf(buf, sizeof(buf), "%s", keys);
  for (char *k = buf; *k;) {
    char *end = k + strcspn(k, "+/");
    const char sep = *end;
    *end = 0;
    x += DrawKey(s, x, y, k) + 2;
    if (!sep) break;
    const char t[2] = { sep, 0 };
    UiDrawText(s, x, y + 2, 1, COL_DIM, t);
    x += 8;
    k = end + 1;
  }
}

static Rect StatusHelpCloseRect(void);

// ---- Bottom screen buttons window ------------------------------------------------------
// MENU -> CONTROLS -> BOTTOM SCREEN BUTTONS: what each button does here while START holds the game, and the
// triggers in the game (New 3DS: they also page as X and Y do).
static void DrawPadHelpModal(Surface s) {
  enum { kKeysX = 16, kTextX = 92, kY0 = 34, kPitch = 13 };
  DrawWindow(s, GameTextOr(Tr(kStrOptPadHelp), "BOTTOM SCREEN BUTTONS"));
  const struct { const char *keys, *keys_new; UiStr what; } kRows[] = {
    { "START", NULL, kStrPhStart }, { "L", NULL, kStrPhL }, { "R", NULL, kStrPhR }, { "DPAD", NULL, kStrPhDpad },
    { "A", NULL, kStrPhA }, { "B", NULL, kStrPhB }, { "X", "X/ZR", kStrPhNext }, { "Y", "Y/ZL", kStrPhPrev },
    { "SELECT", NULL, kStrPhSelect },
  };
  int y = kY0;
  for (size_t i = 0; i < sizeof(kRows) / sizeof(kRows[0]); i++, y += kPitch) {
    if (i & 1) UiFillRect(s, 12, y - 1, 296, kPitch - 1, COL_PANEL);
    DrawKeys(s, kKeysX, y, g_is_new3ds && kRows[i].keys_new ? kRows[i].keys_new : kRows[i].keys);
    UiDrawText(s, kTextX, y + 2, 1, COL_TEXT, Tr(kRows[i].what));
  }
  if (!g_is_new3ds) {
    DrawGameButton(s, StatusHelpCloseRect(), Tr(kStrClose));
    return;
  }
  y += 3;
  UiDrawText(s, kKeysX, y + 2, 1, COL_DIM, Tr(kStrPhInGame));
  y += kPitch;
  for (int t = 0; t < 2; t++, y += kPitch) {
    const ModernFace f = t ? kFaceZR : kFaceZL;
    char buf[48];
    if (ModernControls_TriggerUsed(f)) {   // a modern weapon is there
      for (int w = 0; w < kModernWeapons; w++)
        if (ModernControls_WeaponButton((ModernWeapon)w) == f)
          snprintf(buf, sizeof(buf), "%s", Tr(w == kModernMissile ? kStrCtlMissile : w == kModernGrapple ? kStrCtlGrapple : kStrCtlXray));
    } else {
      snprintf(buf, sizeof(buf), "%s", Tr(ModernControls_On() ? kStrCtlMissileKind : t ? kStrPhWeaponNext : kStrPhWeaponPrev));
    }
    DrawKeys(s, kKeysX, y, t ? "ZR" : "ZL");
    UiDrawText(s, kTextX, y + 2, 1, COL_TEXT, buf);
  }
  DrawGameButton(s, StatusHelpCloseRect(), Tr(kStrClose));
}

// A row of the window that can be changed: which button it is on. Modern: an action's button
// (kEditAction + ModernAction), a weapon's (kEditWeapon + ModernWeapon); original: one of the game's
// seven buttons (kEditClassic + its index in GameSettings_CurrentButtons' order).
enum { kEditNone = 0, kEditAction = 1, kEditWeapon = 5, kEditClassic = 8 };

static int g_ctl_capture;   // the row waiting for its new button (kEdit...), or kEditNone

// A key's SNES mask for a frontend pad bit (bit i is the button 0x8000 >> i).
static uint16_t SnesMaskOfPadBit(int bit) { return (uint16_t)(0x8000 >> bit); }

bool BottomUi_CapturingButton(void) { return g_modal == MODAL_CONTROLS && g_ctl_capture != kEditNone; }

// The modern button a pad bit is (A B X Y, and ZL ZR on a New 3DS), or -1.
static int FaceOfPadBit(int bit) {
  switch (bit) {
  case 8: return kFaceA;
  case 0: return kFaceB;
  case 9: return kFaceX;
  case 1: return kFaceY;
  case 12: return g_is_new3ds ? kFaceZL : -1;
  case 13: return g_is_new3ds ? kFaceZR : -1;
  default: return -1;
  }
}

// A weapon put on a button: a toast saying why not, when it cannot go there.
static bool AssignWeapon(ModernWeapon w, ModernFace face) {
  if (ModernControls_SetWeaponButton(w, face)) return true;
  BottomUi_Toast(Tr(face == ModernControls_ButtonOf(kModernJump) ? kStrCtlNoWeaponOnJump : kStrCtlMissileNotRun));
  return false;
}

void BottomUi_ButtonCaptured(int pad_bit) {
  if (!BottomUi_CapturingButton() || pad_bit < 0) return;
  if (pad_bit == 3) {   // START takes none: the row keeps its button
    g_ctl_capture = kEditNone;
    g_dirty = 2;
    return;
  }
  const int edit = g_ctl_capture;
  if (edit >= kEditClassic) {
    // The original's buttons: any of A B X Y L R SELECT, and the action that had it takes this one's old one.
    if (pad_bit == 3 || (pad_bit >= 4 && pad_bit <= 7) || pad_bit > 11) return;   // START, the D-pad, ZL and ZR are not assignable
    // On the player's setting, not the game's memory (#70: a save state brought those back, and on the
    // title, in the intro or a demo the game holds buttons that are not the player's).
    uint16_t b[kClassicButtons];
    GameSettings_CurrentButtons(b);
    const int mine = edit - kEditClassic;
    const uint16_t mask = SnesMaskOfPadBit(pad_bit);
    for (int i = 0; i < kClassicButtons; i++)
      if (i != mine && b[i] == mask) b[i] = b[mine];
    b[mine] = mask;
    GameSettings_SetButtons(b);
  } else {
    // The modern scheme's buttons are the four on the right, and for a weapon ZL and ZR too.
    const int face = FaceOfPadBit(pad_bit);
    if (face < 0 || (face >= kFaceButtons && edit < kEditWeapon)) return;
    if (edit >= kEditWeapon) {
      AssignWeapon((ModernWeapon)(edit - kEditWeapon), (ModernFace)face);
    } else {
      ModernControls_SetButton((ModernAction)(edit - kEditAction), (ModernFace)face);
    }
  }
  g_ctl_capture = kEditNone;
  g_dirty = 2;
}

// The window's rows for the tab shown, as keys and what they do, with what each one changes.
typedef struct { char keys[16]; UiStr what; int edit; } ControlsRow;
enum { kControlsRows = 12, kControlsY0 = 50, kControlsPitch = 12 };

static int ControlsRows(ControlsRow rows[kControlsRows]) {
  int n = 0;
  if (!g_controls_help_modern) {
    const struct { int cfg; UiStr what; } kClassic[] = {
      { 0, kStrCtlJump }, { 1, kStrCtlRun }, { 2, kStrCtlFire }, { 3, kStrCtlChoose }, { 4, kStrCtlCancel },
      { 5, kStrCtlAimUp }, { 6, kStrCtlAimDown },
    };
    rows[n++] = (ControlsRow){ "DPAD", kStrCtlMove, kEditNone };
    uint16_t cfg[kClassicButtons];   // the player's, not whatever the game holds now (#70)
    GameSettings_CurrentButtons(cfg);
    for (size_t i = 0; i < sizeof(kClassic) / sizeof(kClassic[0]); i++) {
      static const char *const kDefault[7] = { "A", "B", "X", "SELECT", "Y", "R", "L" };
      ControlsRow r = { "", kClassic[i].what, kEditClassic + kClassic[i].cfg };
      snprintf(r.keys, sizeof(r.keys), "%s", ButtonName(cfg[kClassic[i].cfg], kDefault[kClassic[i].cfg]));
      rows[n++] = r;
    }
    rows[n++] = (ControlsRow){ "START", kStrCtlPause, kEditNone };
  } else {
    char b[kModernActions][4], w[kModernWeapons][8];
    for (int a = 0; a < kModernActions; a++) snprintf(b[a], sizeof(b[a]), "%s", ModernControls_FaceName(ModernControls_ButtonOf((ModernAction)a)));
    for (int i = 0; i < kModernWeapons; i++)
      snprintf(w[i], sizeof(w[i]), "%s", ModernControls_WeaponKeys((ModernWeapon)i, "+"));
    const ControlsRow kModern[] = {
      { "DPAD", kStrCtlMove, kEditNone },
      { "", kStrCtlJump, kEditAction + kModernJump }, { "", kStrCtlRun, kEditAction + kModernRun },
      { "", kStrCtlFireBomb, kEditAction + kModernShoot }, { "", kStrCtlMorph, kEditAction + kModernMorph },
      { "L", kStrCtlAimUp, kEditNone }, { "L+DOWN", kStrCtlAimDownLock, kEditNone },
      { "", kStrCtlMissile, kEditWeapon + kModernMissile }, { "", kStrCtlGrapple, kEditWeapon + kModernGrapple },
      { "", kStrCtlXray, kEditWeapon + kModernXray },
      { "SELECT", kStrCtlMissileKind, kEditNone }, { "START", kStrCtlPause, kEditNone },
    };
    for (size_t i = 0; i < sizeof(kModern) / sizeof(kModern[0]); i++) {
      ControlsRow r = kModern[i];
      if (r.edit >= kEditWeapon) snprintf(r.keys, sizeof(r.keys), "%s", w[r.edit - kEditWeapon]);
      else if (r.edit >= kEditAction) snprintf(r.keys, sizeof(r.keys), "%s", b[r.edit - kEditAction]);
      rows[n++] = r;
    }
  }
  return n;
}

static Rect ControlsResetRect(void) { return (Rect){ 210, 31, 96, 15 }; }
static Rect ControlsRowRect(int i) { return (Rect){ 12, kControlsY0 + i * kControlsPitch - 1, 296, kControlsPitch }; }

static void DrawControlsModal(Surface s) {
  enum { kTextX = 100 };
  DrawWindow(s, GameTextOr(Tr(kStrControls), "CONTROLS"));
  DrawGameButton(s, ControlsResetRect(), Tr(kStrReset));
  for (int i = 0; i < 2; i++) {
    const char *name = Tr(i ? kStrModern : kStrClassic);
    DrawGameTab(s, ControlsTabRect(i), name, GameFits(name, 84), (i == 1) == g_controls_help_modern);
  }
  ControlsRow rows[kControlsRows];
  const int n = ControlsRows(rows);
  for (int i = 0; i < n; i++) {
    const int y = kControlsY0 + i * kControlsPitch;
    const bool waiting = rows[i].edit != kEditNone && rows[i].edit == g_ctl_capture;
    if (waiting) UiFillRect(s, 12, y - 1, 296, kControlsPitch, RGB(60, 52, 20));
    else if (i & 1) UiFillRect(s, 12, y - 1, 296, kControlsPitch, COL_PANEL);
    if (waiting) UiDrawText(s, 16, y + 2, 1, COL_WARN, "...");
    else DrawKeys(s, 16, y, rows[i].keys);
    UiDrawText(s, kTextX, y + 2, 1, waiting ? COL_WARN : COL_TEXT, Tr(waiting ? kStrCtlPressButton : rows[i].what));
  }
  UiDrawText(s, 16, kControlsY0 + n * kControlsPitch + 3, 1, COL_DIM, Tr(kStrCtlConfigNote));
  DrawGameButton(s, ControlsCloseRect(), Tr(kStrClose));
}

static void ControlsModalTouch(int x, int y) {
  if (UiIn(ControlsCloseRect(), x, y)) {
    g_modal = MODAL_NONE;
    g_ctl_capture = kEditNone;
  } else if (UiIn(ControlsResetRect(), x, y)) {
    g_ctl_capture = kEditNone;
    if (g_controls_help_modern) {
      ModernControls_ResetMapping();
    } else {   // the game's own defaults (OptionsMenuControllerFunc_8), in the rows' order
      static const uint16_t kDefaults[kClassicButtons] = { 0x80, 0x8000, 0x40, 0x2000, 0x4000, 0x10, 0x20 };
      GameSettings_SetButtons(kDefaults);
    }
  }
  for (int i = 0; i < 2; i++)
    if (UiIn(ControlsTabRect(i), x, y)) {
      g_controls_help_modern = i == 1;
      g_ctl_capture = kEditNone;
    }
  // A row: it waits for the new button (the same row again, or another, changes the wait).
  ControlsRow rows[kControlsRows];
  const int n = ControlsRows(rows);
  for (int i = 0; i < n; i++) {
    if (UiIn(ControlsRowRect(i), x, y) && rows[i].edit != kEditNone) g_ctl_capture = g_ctl_capture == rows[i].edit ? kEditNone : rows[i].edit;
  }
}

// ---- STATUS help window -----------------------------------------------------------
// The "?" beside ITEMS: what can be touched on the tab, for both control schemes and then for each, wrapped to the
// window (DrawWrapped).

static Rect StatusHelpCloseRect(void) { return (Rect){ 116, 207, 88, 18 }; }

static int DrawWrapped(Surface s, int x, int y, int chars, int lines, uint32_t col, const char *text);

static void DrawStatusHelpModal(Surface s) {
  DrawWindow(s, GameTextOr(Tr(kStrStHelpTitle), "THE STATUS TAB"));
  // What can be touched: for both schemes, then for each (the one in use with its title green).
  const bool modern = ModernControls_On();
  static const struct { UiStr head; UiStr paras[2]; int scheme; } kParts[] = {   // scheme: -1 both, 0 classic, 1 modern
    { kStrStHelpBoth, { kStrStHelpReserve, kStrStHelpEquip }, -1 },
    { kStrStHelpClassic, { kStrStHelpClassicTap, kStrCount }, 0 },
    { kStrStHelpModern, { kStrStHelpModernTap, kStrCount }, 1 },
  };
  int y = 36;
  for (size_t i = 0; i < sizeof(kParts) / sizeof(kParts[0]); i++) {
    const bool in_use = kParts[i].scheme == (modern ? 1 : 0);
    UiDrawText(s, 16, y, 1, in_use ? COL_GOOD : COL_ACCENT, Tr(kParts[i].head));
    y += 11;
    for (int k = 0; k < 2 && kParts[i].paras[k] != kStrCount; k++) {
      UiFillRect(s, 16, y + 2, 3, 3, COL_DIM);
      char para[256];
      const char *text = Tr(kParts[i].paras[k]);
      if (kParts[i].paras[k] == kStrStHelpModernTap) {   // names what the missile is fired with (R + a button, or ZL / ZR)
        snprintf(para, sizeof(para), text, ModernControls_WeaponKeys(kModernMissile, " + "));
        text = para;
      }
      y += DrawWrapped(s, 24, y, 47, 6, COL_TEXT, text) * 10 + 2;
    }
    y += 4;
  }
  DrawGameButton(s, StatusHelpCloseRect(), Tr(kStrClose));
}

static void StatusHelpTouch(int x, int y) {
  if (UiIn(StatusHelpCloseRect(), x, y)) g_modal = MODAL_NONE;
}

// ---- REDUX window ---------------------------------------------------------------
// OPTIONS -> "?" beside REDUX: what the option changes (sm_rtl.h, P4.26), a tab for each kind, one point a change.

enum { kReduxTabs = 4, kReduxMaxPoints = 6 };
static int g_redux_help_tab;
static Rect ReduxTabRect(int i) { return (Rect){ 14 + i * 74, 34, 70, 16 }; }

static void OpenReduxHelp(void) {
  g_redux_help_tab = 0;
  g_modal = MODAL_REDUX_HELP;
}

static void DrawReduxHelpModal(Surface s) {
  static const struct { UiStr title; UiStr points[kReduxMaxPoints]; } kTabs[kReduxTabs] = {
    { kStrRxWorld, { kStrRxWorld1, kStrRxWorld2, kStrRxWorld3, kStrRxWorld4, kStrRxWorld5, kStrRxWorld6 } },
    { kStrRxMoves, { kStrRxMoves1, kStrRxMoves2, kStrRxMoves3, kStrRxMoves4, kStrRxMoves5, kStrCount } },
    { kStrRxSpeed, { kStrRxSpeed1, kStrRxSpeed2, kStrRxSpeed3, kStrCount, kStrCount, kStrCount } },
    { kStrRxWeapons, { kStrRxWeapons1, kStrRxWeapons2, kStrRxWeapons3, kStrRxWeapons4, kStrCount, kStrCount } },
  };
  DrawWindow(s, "SUPER METROID REDUX");
  bool rom = true;   // the same letters on the four
  for (int i = 0; i < kReduxTabs; i++) rom &= GameFits(Tr(kTabs[i].title), 66);
  for (int i = 0; i < kReduxTabs; i++) DrawGameTab(s, ReduxTabRect(i), Tr(kTabs[i].title), rom, i == g_redux_help_tab);
  int y = 60;
  for (int k = 0; k < kReduxMaxPoints && kTabs[g_redux_help_tab].points[k] != kStrCount; k++) {
    UiFillRect(s, 16, y + 2, 3, 3, COL_DIM);
    y += DrawWrapped(s, 24, y, 47, 4, COL_TEXT, Tr(kTabs[g_redux_help_tab].points[k])) * 10 + 4;
  }
  DrawGameButton(s, StatusHelpCloseRect(), Tr(kStrClose));
}

static void ReduxHelpTouch(int x, int y) {
  for (int i = 0; i < kReduxTabs; i++)
    if (UiIn(ReduxTabRect(i), x, y)) g_redux_help_tab = i;
  if (UiIn(StatusHelpCloseRect(), x, y)) g_modal = MODAL_NONE;
}

// ---- Items window ---------------------------------------------------------------
// Opened from the items box on the MAP tab: what has been taken in each area, kind by kind
// (SmMap_PickupCounts), and under it the unique items of the area picked (the one the map
// shows when it opens; a tap on a row picks another). SPOILERS off shows the counts taken
// only, never a total, and lists only the unique items found.

enum { kItemsAreas = 6 };   // Ceres has no items
static int g_items_area;
static Rect ItemsRowRect(int i) { return (Rect){ 12, 45 + i * 13, 296, 12 }; }
static Rect ItemsCloseRect(void) { return (Rect){ 116, 207, 88, 18 }; }
static const int kItemsColX[kSmPickupKinds + 1] = { 46, 112, 152, 190, 84, 226, 262 };   // by SmPickupKind, then TOT

// A major item's name from its PLM type (kSmItems / kSmBeams order in cheats.c).
static const char *MajorName(int type) {
  static const int8_t kItem[kSmPickupTypes] = { -1, -1, -1, -1, 3, -1, -1, 4, 6, -1, -1, 8, 0, 1, 10, -1, 9, 5, 7, 2, -1 };
  static const int8_t kBeam[kSmPickupTypes] = { -1, -1, -1, -1, -1, 0, 1, -1, -1, 2, 3, -1, -1, -1, -1, 4, -1, -1, -1, -1, -1 };
  if (type < 0 || type >= kSmPickupTypes) return "?";
  return kItem[type] >= 0 ? TrItem(kItem[type]) : kBeam[type] >= 0 ? TrBeam(kBeam[type]) : "?";
}

static void OpenItems(int area) {
  g_items_area = area >= 0 && area < kItemsAreas ? area : -1;
  g_modal = MODAL_ITEMS;
}

static void DrawItemsCount(Surface s, int x, int y, int got, int all, uint32_t col) {
  char buf[16];
  if (g_show_spoilers) {
    if (all == 0) {
      UiDrawText(s, x, y, 1, COL_FAINT, "-");
      return;
    }
    snprintf(buf, sizeof(buf), "%d/%d", got, all);
    UiDrawText(s, x, y, 1, got == all ? COL_GOOD : col, buf);
  } else {
    snprintf(buf, sizeof(buf), "%d", got);
    UiDrawText(s, x, y, 1, got ? col : COL_FAINT, buf);
  }
}

static void DrawItemsModal(Surface s) {
  static const uint32_t kKindCol[kSmPickupKinds] = { COL_ENERGY, COL_MISSILE, COL_SUPER, COL_PBOMB, COL_RESERVE, COL_TEXT };
  DrawWindow(s, GameTextOr(Tr(kStrItems), "ITEMS"));

  int sum_all[kSmPickupKinds] = { 0 }, sum_got[kSmPickupKinds] = { 0 }, all_total = 0, got_total = 0;
  int all[kItemsAreas][kSmPickupKinds], got[kItemsAreas][kSmPickupKinds];
  for (int a = 0; a < kItemsAreas; a++) {
    SmMap_PickupCounts(a, all[a], got[a]);
    for (int k = 0; k < kSmPickupKinds; k++) {
      sum_all[k] += all[a][k], sum_got[k] += got[a][k];
      all_total += all[a][k], got_total += got[a][k];
    }
  }
  char count[24];   // on the frame's bottom edge
  if (g_show_spoilers) snprintf(count, sizeof(count), "%d/%d (%d%%)", got_total, all_total, all_total ? got_total * 100 / all_total : 0);
  else snprintf(count, sizeof(count), "%d", got_total);
  DrawEdgeText(s, 20, kWinY1, count);

  // Column heads: energy and reserve tanks are E and R, the ammo has its own short names.
  const int hy = 34;
  UiDrawText(s, 14, hy, 1, COL_ACCENT, Tr(kStrArea));
  UiDrawText(s, kItemsColX[kSmPickupEnergy], hy, 1, COL_ENERGY, "E");
  UiDrawText(s, kItemsColX[kSmPickupReserve], hy, 1, COL_RESERVE, "R");
  UiDrawText(s, kItemsColX[kSmPickupMissile], hy, 1, COL_MISSILE, TrAmmo(0));
  UiDrawText(s, kItemsColX[kSmPickupSuper], hy, 1, COL_SUPER, TrAmmo(1));
  UiDrawText(s, kItemsColX[kSmPickupPowerBomb], hy, 1, COL_PBOMB, TrAmmo(2));
  UiDrawText(s, kItemsColX[kSmPickupMajor], hy, 1, COL_TEXT, Tr(kStrMajorShort));
  UiDrawText(s, kItemsColX[kSmPickupKinds], hy, 1, COL_TEXT, Tr(kStrTotalShort));

  for (int a = 0; a <= kItemsAreas; a++) {   // the last row is the whole game
    const Rect r = ItemsRowRect(a);
    const bool total_row = a == kItemsAreas, picked = a == g_items_area;
    const int *ra = total_row ? sum_all : all[a], *rg = total_row ? sum_got : got[a];
    if (total_row) UiFillRect(s, r.x, r.y - 1, r.w, 1, COL_BORDER);
    else UiFillRect(s, r.x, r.y, r.w, r.h, picked ? RGB(96, 64, 0) : (a & 1) ? COL_MODAL : COL_PANEL);
    if (picked && !g_focus_on) UiFrameRect(s, r.x, r.y, r.w, r.h, RGB(255, 181, 0));
    UiDrawText(s, 14, r.y + 3, 1, total_row ? COL_TITLE : picked ? RGB(255, 232, 168) : COL_TEXT,
               total_row ? Tr(kStrTotalShort) : TrAreaShort(a));
    int row_all = 0, row_got = 0;
    for (int k = 0; k < kSmPickupKinds; k++) {
      DrawItemsCount(s, kItemsColX[k], r.y + 3, rg[k], ra[k], kKindCol[k]);
      row_all += ra[k], row_got += rg[k];
    }
    DrawItemsCount(s, kItemsColX[kSmPickupKinds], r.y + 3, row_got, row_all, COL_TEXT);
  }

  // The unique items of the area picked, two columns, in the game's item order.
  const int ly = ItemsRowRect(kItemsAreas).y + 18;
  if (g_items_area >= 0) {
    char head[48];
    snprintf(head, sizeof(head), "%s - %s", Tr(kStrUniqueItems), TrArea(g_items_area));
    UiDrawText(s, 14, ly, 1, COL_ACCENT, head);
    int n, shown = 0;
    const SmPickup *items = SmMap_Pickups(&n);
    for (int i = 0; i < n; i++) {
      const SmPickup *it = &items[i];
      if (it->area != g_items_area || it->kind != kSmPickupMajor) continue;
      const bool taken = SmMap_PickupTaken(it);
      if (!taken && !g_show_spoilers) continue;   // not even a "---": that would tell how many are left
      const int x = 20 + (shown % 2) * 146, y = ly + 12 + (shown / 2) * 10;
      UiFillRect(s, x - 6, y + 2, 3, 3, taken ? COL_GOOD : COL_FAINT);
      UiDrawText(s, x, y, 1, taken ? COL_GOOD : COL_DIM, MajorName(it->type));
      shown++;
    }
    if (!shown) UiDrawText(s, 20, ly + 12, 1, COL_FAINT, Tr(kStrNone));
  }
  DrawGameButton(s, ItemsCloseRect(), Tr(kStrClose));
}

static void ItemsModalTouch(int x, int y) {
  if (UiIn(ItemsCloseRect(), x, y)) {
    g_modal = MODAL_NONE;
    return;
  }
  for (int a = 0; a < kItemsAreas; a++)
    if (UiIn(ItemsRowRect(a), x, y)) g_items_area = a;
}

// ---- What's new ----------------------------------------------------------------------
// The release notes the updater read on its last check (Updater_CopyNotes), in a window over
// any tab: opened from OPTIONS, or from the "new version" prompt, which hides while it is up
// and comes back on CLOSE. The text is wrapped once, when the window opens.
enum {
  kNotesCols = 44, kNotesMaxLines = 128, kNotesLineBytes = 96, kNotesY0 = 34, kNotesY1 = 202, kNotesPitch = 10,
  kNotesBarX = 302, kNotesBarW = 4, kNotesBarHitX = 294,
};
static Rect NotesCloseRect(void) { return (Rect){ 116, 207, 88, 18 }; }
static char g_notes_text[6144];
static char g_notes_lines[kNotesMaxLines][kNotesLineBytes];
static bool g_notes_head[kNotesMaxLines];   // a "== vX ==" line
static int g_notes_count, g_notes_scroll;   // lines, pixels
static struct { bool active, bar; int last_y; } g_notes_touch;

// Appends one wrapped line; false when the table is full.
static bool NotesAddLine(const char *text, int bytes, bool head) {
  if (g_notes_count >= kNotesMaxLines) return false;
  if (bytes > kNotesLineBytes - 1) bytes = kNotesLineBytes - 1;
  memcpy(g_notes_lines[g_notes_count], text, bytes);
  g_notes_lines[g_notes_count][bytes] = 0;
  g_notes_head[g_notes_count++] = head;
  return true;
}

static void WrapNotes(void) {
  g_notes_count = 0;
  g_notes_scroll = 0;
  const char *p = g_notes_text;
  while (*p) {
    const char *e = strchr(p, '\n');
    if (!e) e = p + strlen(p);
    const bool head = !strncmp(p, "== ", 3);
    const char *t = p;
    bool first = true;
    while (t < e) {
      const int indent = head || first || strncmp(p, "- ", 2) ? 0 : 2;   // a bullet's continuation hangs under its text
      const int room = kNotesCols - indent;
      int n = 0, cut = 0;
      const char *q = t, *cut_at = t;
      while (q < e && n < room) {   // by characters: a UTF-8 sequence is one
        q++;
        while (q < e && (*q & 0xC0) == 0x80) q++;
        n++;
        if (q >= e || *q == ' ') cut = n, cut_at = q;
      }
      if (q >= e) cut_at = e;
      else if (!cut) cut_at = q;
      char line[kNotesLineBytes];
      int len = snprintf(line, sizeof(line), "%*s%.*s", indent, "", (int)(cut_at - t), t);
      if (len >= (int)sizeof(line)) len = sizeof(line) - 1;
      if (!NotesAddLine(line, len, head)) return;
      t = cut_at;
      while (t < e && *t == ' ') t++;
      first = false;
    }
    p = *e ? e + 1 : e;
  }
}

static void OpenNotes(void) {
  Updater_CopyNotes(g_notes_text, sizeof(g_notes_text));
  WrapNotes();
  g_notes_touch.active = false;
  g_modal = MODAL_NOTES;
}

static int NotesMaxScroll(void) {
  const int content = g_notes_count * kNotesPitch, view = kNotesY1 - kNotesY0;
  return content > view ? content - view : 0;
}

static void NotesClamp(void) {
  const int max = NotesMaxScroll();
  if (g_notes_scroll > max) g_notes_scroll = max;
  if (g_notes_scroll < 0) g_notes_scroll = 0;
}

static void NotesScrollToBar(int y) {
  const int track = kNotesY1 - kNotesY0;
  g_notes_scroll = (y - kNotesY0) * (NotesMaxScroll() + track) / track - track / 2;
  NotesClamp();
}

static void DrawNotes(Surface s) {
  DrawWindow(s, GameTextOr(Tr(kStrWhatsNew), "NEWS"));
  const char *tag = Updater_RemoteTag();
  if (tag[0]) DrawEdgeText(s, 300 - UiTextWidth(tag, 1), kWinY1, tag);
  if (!g_notes_count) {
    UiDrawTextCentered(s, SCREEN_W / 2, 120, COL_DIM, Tr(kStrNotesEmpty));
  } else {
    NotesClamp();
    UiClipY(kNotesY0, kNotesY1);
    for (int i = 0; i < g_notes_count; i++) {
      const int y = kNotesY0 + 2 - g_notes_scroll + i * kNotesPitch;
      if (y + kNotesPitch <= kNotesY0) continue;
      if (y >= kNotesY1) break;
      UiDrawText(s, 14, y, 1, g_notes_head[i] ? COL_TITLE : RGB(220, 235, 255), g_notes_lines[i]);
    }
    UiNoClip();
    const int max = NotesMaxScroll();
    if (max > 0) {
      const int track = kNotesY1 - kNotesY0;
      int thumb = track * track / (track + max);
      if (thumb < 16) thumb = 16;
      UiFillRect(s, kNotesBarX, kNotesY0, kNotesBarW, track, RGB(48, 48, 48));
      UiFillRect(s, kNotesBarX, kNotesY0 + g_notes_scroll * (track - thumb) / max, kNotesBarW, thumb, RGB(255, 181, 0));
    }
  }
  DrawGameButton(s, NotesCloseRect(), Tr(kStrClose));
}

static void NotesTouch(int x, int y) {
  if (UiIn(NotesCloseRect(), x, y)) {
    g_modal = MODAL_NONE;
  } else if (y >= kNotesY0 && y < kNotesY1) {
    g_notes_touch.active = true;
    g_notes_touch.bar = x >= kNotesBarHitX && NotesMaxScroll() > 0;
    g_notes_touch.last_y = y;
    if (g_notes_touch.bar) NotesScrollToBar(y);
  }
}

static bool NotesTouchMove(int y) {
  if (!g_notes_touch.active) return false;
  const int before = g_notes_scroll;
  if (g_notes_touch.bar) NotesScrollToBar(y);
  else g_notes_scroll += g_notes_touch.last_y - y, NotesClamp();
  g_notes_touch.last_y = y;
  return g_notes_scroll != before;
}

// ---- Update prompt ------------------------------------------------------------
// The updater (updater.c) asks over any tab: a newer build is there (install?), it is installing
// (a bar), it is installed (restart?), or the install failed. Nothing else answers a touch while
// one is up.

static bool NotesAvailable(void) {
  char c[2];
  return Updater_CopyNotes(c, sizeof(c)) > 0;
}

// The "new version" prompt grows a WHAT'S NEW button under YES / NO when the check brought notes.
static Rect PromptNotesRect(void) { return (Rect){ 80, 164, 160, 18 }; }
static Rect PromptOkRect(void) { return (Rect){ 112, 134, 96, 24 }; }

static void DrawUpdatePrompt(Surface s) {
  const UpdPrompt prompt = Updater_Prompt();
  if (prompt == UPD_PROMPT_NONE || g_modal == MODAL_NOTES) return;   // the notes window has the screen
  const bool notes = prompt == UPD_PROMPT_ASK_INSTALL && NotesAvailable();
  DrawAskFrame(s, notes ? 188 : 164);
  char line[64];
  switch (prompt) {
  case UPD_PROMPT_ASK_INSTALL:
    snprintf(line, sizeof(line), Tr(kStrUpdAsk), Updater_RemoteTag());
    DrawAskTitle(s, 84, line);
    UiDrawTextCentered(s, SCREEN_W / 2, 101, COL_TEXT, Tr(kStrUpdAsk2));
    snprintf(line, sizeof(line), Tr(kStrUpdFrom), g_rom_info.version, Updater_RemoteTag());
    UiDrawTextCentered(s, SCREEN_W / 2, 116, COL_DIM, line);
    if (notes) DrawGameButton(s, PromptNotesRect(), Tr(kStrWhatsNew));
    DrawGameButton(s, YesRect(), Tr(kStrYes));
    DrawGameButton(s, NoRect(), Tr(kStrNo));
    break;
  case UPD_PROMPT_PROGRESS: {
    DrawAskTitle(s, 92, Tr(kStrUpdInstalling));
    const int pct = Updater_Progress();
    UiFrameRect(s, 60, 120, 200, 12, COL_MODAL_EDGE);
    UiFillRect(s, 62, 122, 196 * pct / 100, 8, COL_TITLE);
    snprintf(line, sizeof(line), "%d%%", pct);
    UiDrawTextCentered(s, SCREEN_W / 2, 142, COL_DIM, line);
    break;
  }
  case UPD_PROMPT_ASK_RESTART:
    // A 3dsx with no Luma loader to start it again: YES quits to the Homebrew Launcher.
    DrawAskTitle(s, 100, Tr(Updater_QuitsToLauncher() ? kStrUpdReopen : kStrUpdRestart));
    DrawGameButton(s, YesRect(), Tr(kStrYes));
    DrawGameButton(s, NoRect(), Tr(kStrNo));
    break;
  case UPD_PROMPT_ERROR:
    DrawAskTitle(s, 84, Tr(kStrUpdFailed));
    UiDrawTextCentered(s, SCREEN_W / 2, 102, COL_TEXT, Updater_Message());
    if (Updater_KeptCia()) UiDrawTextCentered(s, SCREEN_W / 2, 114, COL_TEXT, Tr(kStrUpdKept));
    DrawGameButton(s, PromptOkRect(), Tr(kStrOk));
    break;
  default: break;
  }
}

static void UpdatePromptTouch(int x, int y) {
  switch (Updater_Prompt()) {
  case UPD_PROMPT_ASK_INSTALL:
  case UPD_PROMPT_ASK_RESTART:
    if (UiIn(YesRect(), x, y)) Updater_AnswerPrompt(true);
    else if (UiIn(NoRect(), x, y)) Updater_AnswerPrompt(false);
    else if (Updater_Prompt() == UPD_PROMPT_ASK_INSTALL && UiIn(PromptNotesRect(), x, y) && NotesAvailable()) OpenNotes();
    break;
  case UPD_PROMPT_ERROR:
    if (UiIn(PromptOkRect(), x, y)) Updater_AnswerPrompt(true);
    break;
  default: break;
  }
}

// Debug tools: a 2-column grid in a window over the Debug tab, like mzm's.
#if DEBUG_TOOLS

// ---- Report: say what is wrong before a capture is written ---------------------------
// SCREEN DUMP, FRAME DUMP and stopping SCENE REC open this window instead of writing at
// once. The game pauses while it is open (nothing moves under the reason being typed); a
// reason, or a text typed on the keyboard, becomes the capture's note (debug/sm-<kind>-NNNN-
// note.txt, Debug_SetNote) and the capture is written; CANCEL writes nothing. A recording
// being stopped also has RESUME (keep recording); CANCEL throws it away.
typedef enum { REPORT_DUMP, REPORT_FRAME_DUMP, REPORT_SCENE_REC } ReportKind;
static ReportKind g_report_kind;
static bool g_report_was_paused;

static const char *const kReportReasons[] = {
  "3D DEPTH WRONG", "WIDE VIEW BUG", "SPRITE MISSING", "SPRITE FLASHES",
  "WRONG COLOURS", "GLITCH OR GARBAGE", "GAME LOGIC", "PERFORMANCE",
};
enum { kReportReasonCount = sizeof(kReportReasons) / sizeof(kReportReasons[0]) };

static Rect ReasonRect(int i) { return (Rect){ 16 + (i % 2) * 148, 62 + (i / 2) * 28, 140, 24 }; }
static Rect CustomRect(void) { return (Rect){ 16, 182, 140, 24 }; }
// A recording being stopped has two ways out: RESUME (the play triangle) keeps it recording,
// the cross throws it away. For a dump they are the same, so there is one CANCEL.
static Rect ReportResumeRect(void) { return (Rect){ 164, 182, 68, 24 }; }
static Rect ReportCancelRect(void) {
  return g_report_kind == REPORT_SCENE_REC ? (Rect){ 236, 182, 68, 24 } : (Rect){ 164, 182, 140, 24 };
}

static void OpenReport(ReportKind kind) {
  if (g_modal == MODAL_REPORT) return;
  g_report_kind = kind;
  g_report_was_paused = g_ui.paused;
  g_ui.paused = true;
  g_modal = MODAL_REPORT;
  g_dirty = 2;
}

static void DrawReportModal(Surface s) {
  static const char *const kKind[] = { "SCREEN DUMP", "FRAME DUMP", "SCENE REC" };
  UiFillRect(s, 10, 26, 300, 210, COL_MODAL_EDGE);
  UiFillRect(s, 11, 27, 298, 208, COL_MODAL);
  UiDrawText(s, 20, 33, 1, COL_TITLE, "WHAT IS WRONG?");
  UiDrawTextf(s, 20, 45, COL_DIM, "%s - THE GAME IS PAUSED", kKind[g_report_kind]);
  for (int i = 0; i < kReportReasonCount; i++) {
    const Rect r = ReasonRect(i);
    UiDrawBoxLabel(s, r, RGB(24, 32, 50), RGB(50, 80, 130), COL_TEXT, Pressed(r), kReportReasons[i]);
  }
  UiDrawBoxLabel(s, CustomRect(), RGB(30, 55, 90), RGB(90, 160, 240), RGB(180, 225, 255), Pressed(CustomRect()),
                 "WRITE IT...");
  const Rect cancel = ReportCancelRect();
  if (g_report_kind != REPORT_SCENE_REC) {
    UiDrawBoxLabel(s, cancel, RGB(64, 22, 22), RGB(180, 60, 60), RGB(255, 150, 150), Pressed(cancel), "CANCEL");
    UiDrawTextCentered(s, SCREEN_W / 2, 216, COL_FAINT, "CANCEL WRITES NOTHING");
    return;
  }
  const Rect resume = ReportResumeRect();
  UiDrawBox(s, resume, RGB(22, 44, 30), RGB(60, 150, 90), Pressed(resume));
  const int rx = resume.x + resume.w / 2 - 2, ry = resume.y + resume.h / 2;
  for (int dy = -6; dy <= 6; dy++) {   // play triangle: widest in the middle row
    const int len = 11 - (dy < 0 ? -dy : dy) * 11 / 6;
    if (len > 0) UiFillRect(s, rx - 4, ry + dy, len, 1, RGB(120, 230, 140));
  }
  UiDrawBox(s, cancel, RGB(64, 22, 22), RGB(180, 60, 60), Pressed(cancel));
  const int cx = cancel.x + cancel.w / 2, cy = cancel.y + cancel.h / 2;
  for (int d = -5; d <= 5; d++) {   // a cross: both diagonals, 2 px thick
    UiFillRect(s, cx + d - 1, cy + d - 1, 2, 2, RGB(255, 110, 110));
    UiFillRect(s, cx + d - 1, cy - d - 1, 2, 2, RGB(255, 110, 110));
  }
  UiDrawTextCentered(s, SCREEN_W / 2, 216, COL_FAINT, "PLAY KEEPS RECORDING   X THROWS IT AWAY");
}

// The reason is chosen: write the capture, and give the pause back as it was. The dumps
// are taken by the main loop on its next frame, so a game that was paused runs that one
// frame (g_ui.repause) and pauses again.
static void ReportDone(const char *reason) {
  g_modal = MODAL_NONE;
  g_dirty = 2;
  if (!reason) {
    Debug_SetNote(NULL);
    if (g_report_kind == REPORT_SCENE_REC) SceneRec_Discard();   // stopped and cancelled: no file, no note
    g_ui.paused = g_report_was_paused;
    Toast(Debug_LastMessage()[0] && g_report_kind == REPORT_SCENE_REC ? Debug_LastMessage() : "Nothing written");
    return;
  }
  Debug_SetNote(reason);
  switch (g_report_kind) {
  case REPORT_DUMP: g_ui.req_dump = true; break;
  case REPORT_FRAME_DUMP: g_ui.req_frame_dump = true; break;
  case REPORT_SCENE_REC:
    BottomUi_Busy();
    SceneRec_Toggle();   // stopping writes the file: a few seconds with the game frozen
    Toast(Debug_LastMessage());
    g_ui.paused = g_report_was_paused;
    return;
  }
  g_ui.paused = false;
  g_ui.repause = g_report_was_paused;
}

static void ReportTouch(int x, int y) {
  for (int i = 0; i < kReportReasonCount; i++)
    if (UiIn(ReasonRect(i), x, y)) {
      ReportDone(kReportReasons[i]);
      return;
    }
  if (UiIn(CustomRect(), x, y)) {
    SwkbdState kb;
    char text[120] = "";
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, sizeof(text) - 1);
    swkbdSetHintText(&kb, "What is wrong in this capture?");
    if (swkbdInputText(&kb, text, sizeof(text)) == SWKBD_BUTTON_CONFIRM && text[0]) ReportDone(text);
    g_dirty = 2;   // a cancelled or empty text leaves the window open
  } else if (g_report_kind == REPORT_SCENE_REC && UiIn(ReportResumeRect(), x, y)) {
    g_modal = MODAL_NONE;   // back to the game, still recording
    g_ui.paused = g_report_was_paused;
    g_dirty = 2;
  } else if (UiIn(ReportCancelRect(), x, y)) {
    ReportDone(NULL);
  }
}

typedef enum {
  TOOL_DUMP, TOOL_FRAME_DUMP, TOOL_LOG, TOOL_MARK, TOOL_SCENE_REC, TOOL_PERF, TOOL_RENDERER, TOOL_GPU_CHECK, TOOL_PLANE_TINT, TOOL_FORCE_3D, TOOL_GPU_TEST, TOOL_FTP,
  TOOL_COUNT
} Tool;

// GPU TEST's states, in the order of kGpuTest* (gpu_ppu_3ds.h).
static const char *const kGpuTestName[] = { "OFF", "BG NOT TEXTURED", "NO BG", "NO SPRITES", "NO TOP PASS", "NO COLOUR MATH", "NO CLEARS", "NO STRIP RUNS" };
enum { kGpuTestModes = sizeof(kGpuTestName) / sizeof(kGpuTestName[0]) };

static Rect ToolRect(int i) { return (Rect){ 16 + (i % 2) * 148, 42 + (i / 2) * 25, 140, 23 }; }
static Rect CloseRect(void) { return (Rect){ 116, 212, 88, 20 }; }
// Cells with something that runs (log, scene recorder), as in mzm: the right side is a
// start/stop button, the rest of the cell changes its option.
static Rect SideRect(int i) {
  const Rect r = ToolRect(i);
  return (Rect){ r.x + r.w - 32, r.y, 32, r.h };
}

static void DrawToolCell(Surface s, int i, const char *label, const char *state, uint32_t state_col) {
  const Rect r = ToolRect(i);
  UiDrawBox(s, r, RGB(24, 32, 50), RGB(50, 80, 130), Pressed(r));
  UiDrawText(s, r.x + 6, r.y + 3, 1, COL_TEXT, label);
  UiDrawText(s, r.x + 6, r.y + 13, 1, state_col, state);
}

// Green play triangle while stopped (tap to start), red stop square while running.
static void DrawSideButton(Surface s, int i, bool running) {
  const Rect r = SideRect(i);
  const uint32_t fg = running ? RGB(255, 90, 90) : RGB(120, 230, 140);
  UiFillRect(s, r.x, r.y + 3, 1, r.h - 6, RGB(90, 110, 150));
  UiFillRect(s, r.x + 1, r.y + 3, r.w - 4, r.h - 6, Pressed(r) ? COL_PRESSED : running ? RGB(70, 22, 22) : RGB(22, 44, 30));
  const int cx = r.x + 1 + (r.w - 4) / 2, cy = r.y + r.h / 2;
  if (running) {
    UiFillRect(s, cx - 5, cy - 5, 10, 10, fg);
  } else {
    for (int dy = -6; dy <= 6; dy++) {   // pointing right: widest in the middle row
      const int len = 11 - (dy < 0 ? -dy : dy) * 11 / 6;
      if (len > 0) UiFillRect(s, cx - 4, cy + dy, len, 1, fg);
    }
  }
}

static void DrawToolsModal(Surface s) {
  UiFillRect(s, 10, 26, 300, 210, COL_MODAL_EDGE);
  UiFillRect(s, 11, 27, 298, 208, COL_MODAL);
  UiDrawText(s, 20, 33, 1, COL_TITLE, "DEBUG TOOLS");
  const uint32_t act = RGB(140, 170, 210), opt = RGB(255, 215, 0);
  DrawToolCell(s, TOOL_DUMP, "SCREEN DUMP", "DUMP SET", act);
  DrawToolCell(s, TOOL_FRAME_DUMP, "FRAME DUMP", "SET + PPU/HDMA LOG", act);
  DrawToolCell(s, TOOL_LOG, "LOG TO SD",
               Debug_LogBuffered() ? "BUFFERED" : "DIRECT", Debug_LogBuffered() ? opt : COL_WARN);
  DrawSideButton(s, TOOL_LOG, Debug_LogEnabled());
  DrawToolCell(s, TOOL_MARK, "LOG MARK", Debug_LogEnabled() ? "MARK" : "LOG IS OFF", Debug_LogEnabled() ? act : COL_FAINT);
  {
    char rec[16];
    if (SceneRec_Active()) snprintf(rec, sizeof(rec), "%d/%d", SceneRec_Frames(), SceneRec_Capacity());
    else snprintf(rec, sizeof(rec), "%s", SceneRec_RateLabel());
    DrawToolCell(s, TOOL_SCENE_REC, "SCENE REC", rec, SceneRec_Active() ? COL_BAD : opt);
    DrawSideButton(s, TOOL_SCENE_REC, SceneRec_Active());
  }
  DrawToolCell(s, TOOL_PERF, "PERF RECORDER", Debug_PerfRecording() ? "RECORDING" : "OFF",
               Debug_PerfRecording() ? COL_BAD : act);
  DrawToolCell(s, TOOL_RENDERER, "RENDERER", g_ui.gpu_render ? "GPU (CPU FALLBACK)" : "CPU",
               g_ui.gpu_render ? COL_GOOD : act);
  DrawToolCell(s, TOOL_GPU_CHECK, "GPU CHECK", g_ui.gpu_render ? "GPU VS CPU, DUMP SET" : "RENDERER IS CPU",
               g_ui.gpu_render ? act : COL_FAINT);
  static const char *const kTintName[] = { "OFF", "PLANES", "DRAW ORDER", "STEREO DEPTH" };
  DrawToolCell(s, TOOL_PLANE_TINT, "PLANE TINT", !g_ui.gpu_render ? "RENDERER IS CPU" : kTintName[g_ui.plane_tint & 3],
               !g_ui.gpu_render ? COL_FAINT : g_ui.plane_tint ? COL_GOOD : act);
  DrawToolCell(s, TOOL_FORCE_3D, "FORCE 3D", !g_ui.gpu_render ? "RENDERER IS CPU" : g_ui.force_3d ? "ON: 2 EYES" : "OFF",
               !g_ui.gpu_render ? COL_FAINT : g_ui.force_3d ? COL_WARN : COL_DIM);
  DrawToolCell(s, TOOL_GPU_TEST, "GPU TEST", !g_ui.gpu_render ? "RENDERER IS CPU" : kGpuTestName[g_ui.gpu_test % kGpuTestModes],
               !g_ui.gpu_render ? COL_FAINT : g_ui.gpu_test ? COL_WARN : COL_DIM);
  {   // the SD card and the remote control over the network while the game runs (ftp_server.h)
    unsigned sent = 0, received = 0;
    bool connected = false;
    char address[40];
    FtpServer_Stats(&sent, &received, &connected);
    FtpServer_Address(address, sizeof(address));
    char *port = strstr(address, ":5000");   // the port is always 5000: the IP is what the cell needs
    if (port) *port = 0;
    const bool waiting = !FtpServer_Running() && g_debug_ftp;
    DrawToolCell(s, TOOL_FTP, connected ? "FTP  CLIENT ON" : "FTP SERVER", waiting ? "WAITING FOR WI-FI" : address,
                 FtpServer_Running() ? COL_GOOD : waiting ? COL_WARN : act);
    DrawSideButton(s, TOOL_FTP, FtpServer_Running() || waiting);
  }
  if (g_ui.plane_tint >= 2 && g_ui.gpu_render) {   // legend of the ramps: back dark .. front bright
    UiDrawText(s, 16, 195, 1, COL_DIM, "BACK");
    for (int i = 0; i < 160; i++) {
      const uint32_t c = StereoDepth_RampColor(i / 159.0f, g_ui.plane_tint == 3 ? kRampDepth : kRampOrder);
      UiFillRect(s, 52 + i, 196, 1, 6, RGB(c >> 16 & 255, c >> 8 & 255, c & 255));
    }
    UiDrawText(s, 216, 195, 1, COL_DIM, "FRONT");
  } else if (g_ui.plane_tint == 1 && g_ui.gpu_render) {   // legend: a chip and the name of each plane, nearest first
    int x = 16;
    for (int p = 0; p < kStereoPlaneCount - 1; p++) {
      const uint32_t c = StereoDepth_PlaneColor((StereoPlane)p);
      UiFillRect(s, x, 196, 6, 6, RGB(c >> 16 & 255, c >> 8 & 255, c & 255));
      UiDrawText(s, x + 8, 195, 1, COL_DIM, StereoDepth_PlaneName((StereoPlane)p));
      x += 8 + (int)strlen(StereoDepth_PlaneName((StereoPlane)p)) * 6 + 6;
    }
  }
  UiDrawTextCentered(s, SCREEN_W / 2, 204, COL_WARN, Debug_LastMessage());
  UiDrawBoxLabel(s, CloseRect(), COL_BOX, COL_BOX_EDGE, COL_TEXT, Pressed(CloseRect()), "CLOSE");
}

static void ToolsModalTouch(int x, int y) {
  if (UiIn(CloseRect(), x, y)) {
    g_modal = MODAL_NONE;
    return;
  }
  for (int i = 0; i < TOOL_COUNT; i++) {
    if (!UiIn(ToolRect(i), x, y)) continue;
    const bool side = UiIn(SideRect(i), x, y);
    switch ((Tool)i) {
    case TOOL_DUMP: OpenReport(REPORT_DUMP); break;
    case TOOL_FRAME_DUMP: OpenReport(REPORT_FRAME_DUMP); break;
    case TOOL_LOG:
      if (side) {
        if (Debug_LogEnabled()) BottomUi_Busy();   // stopping writes what is buffered
        Debug_LogSetEnabled(!Debug_LogEnabled());
        g_debug_log = Debug_LogEnabled();
        Toast(Debug_LastMessage());
      } else {
        Debug_LogSetBuffered(!Debug_LogBuffered());
        g_debug_log_direct = !Debug_LogBuffered();
        Toast(Debug_LogBuffered() ? "Log: buffered, 16 KB blocks" : "Log: direct, every line");
      }
      break;
    case TOOL_MARK:
      if (Debug_LogEnabled()) { Debug_LogMark(); Toast("Mark written"); }
      else Toast("Turn the log on first");
      break;
    case TOOL_SCENE_REC:
      if (side) {
        if (SceneRec_Active()) {
          OpenReport(REPORT_SCENE_REC);   // stopping writes the file: asks what is wrong first
        } else {
          SceneRec_Toggle();
          Toast(Debug_LastMessage());
        }
      } else if (SceneRec_Active()) {
        Toast("Stop the recorder to change the rate");
      } else {
        SceneRec_CycleRate();
      }
      break;
    case TOOL_PERF:
      if (Debug_PerfRecording()) BottomUi_Busy();   // stopping writes the CSV
      Debug_PerfToggle();
      Toast(Debug_LastMessage());
      break;
    case TOOL_RENDERER: g_ui.gpu_render = !g_ui.gpu_render; break;
    case TOOL_GPU_CHECK:
      if (!g_ui.gpu_render) Toast("Switch the renderer to GPU first");
      else g_ui.req_gpu_check = true;
      break;
    case TOOL_PLANE_TINT:
      if (!g_ui.gpu_render) Toast("Switch the renderer to GPU first");
      else g_ui.plane_tint = (g_ui.plane_tint + 1) % 4;
      break;
    case TOOL_FORCE_3D:
      if (!g_ui.gpu_render) Toast("Switch the renderer to GPU first");
      else g_ui.force_3d = !g_ui.force_3d;
      break;
    case TOOL_GPU_TEST:
      if (!g_ui.gpu_render) Toast("Switch the renderer to GPU first");
      else g_ui.gpu_test = (g_ui.gpu_test + 1) % kGpuTestModes;
      break;
    case TOOL_FTP:
      if (FtpServer_Running() || g_debug_ftp) {   // also cancels a start still waiting for Wi-Fi
        FtpServer_Stop();
        g_debug_ftp = 0;
        Toast("FTP stopped");
      } else {
        g_debug_ftp = 1;
        char address[40];
        if (FtpServer_Start()) {
          FtpServer_Address(address, sizeof(address));
          char msg[64];
          snprintf(msg, sizeof(msg), "FTP %s", address);
          Toast(msg);
        } else {
          FtpServer_Address(address, sizeof(address));
          char msg[64];
          snprintf(msg, sizeof(msg), "FTP: %s (retrying)", address);
          Toast(msg);
        }
      }
      SaveConfig();   // the next launch (an install over FTP relaunches) finds it as left
      break;
    default: break;
    }
    return;
  }
}


// ---- Debug tab ------------------------------------------------------------------

static Rect ToolsButtonRect(void) { return (Rect){ 8, 202, 304, 22 }; }

static void DrawDebug(Surface s, const UiPerf *p) {
  int y = 30;
  UiDrawTextf(s, 8, y, COL_WARN, "%s", Debug_LastMessage()); y += 12;
  UiDrawTextf(s, 8, y, FpsColor(p->game_fps), "SPEED %.1f", p->game_fps);
  UiDrawTextf(s, 104, y, FpsColor(p->fps), "SHOWN %.1f", p->fps);
  UiDrawTextf(s, 208, y, COL_DIM, "%s", p->is_new3ds ? (g_ui.new3ds_speedup ? "N3DS 804" : "N3DS 268") : "O3DS 268");
  y += 12;
  UiDrawTextf(s, 8, y, COL_TEXT, "WORK %.1f  LOGIC+PPU %.1f MS", p->frame_ms, p->logic_ms); y += 12;
  UiDrawTextf(s, 8, y, COL_TEXT, "TOP DRAW %.1f  AUDIO %.1f MS  CORE1 %lu%%", p->draw_ms, p->audio_ms,
              (unsigned long)p->core1_limit);
  y += 12;
  UiDrawTextf(s, 8, y, COL_TEXT, "AUDIO LOCK %.1f SPC %.1f DSP %.1f RS %.1f", p->audio_part_ms[0], p->audio_part_ms[1],
              p->audio_part_ms[2], p->audio_part_ms[3]);
  y += 16;
  UiDrawTextf(s, 8, y, COL_DIM, "%s ROM %.8s%s %uK FREE", g_rom_info.version, g_rom_info.rom_sha1,
              g_rom_info.rom_had_header ? "*" : "", (unsigned)(linearSpaceFree() / 1024)); y += 12;
  UiDrawTextf(s, 8, y, COL_TEXT, "STATE %02X  AREA %u  ROOM %04X", (unsigned)game_state, (unsigned)area_index,
              (unsigned)room_ptr); y += 12;
  UiDrawTextf(s, 8, y, COL_TEXT, "SAMUS X %u Y %u  POSE %02X", (unsigned)samus_x_pos, (unsigned)samus_y_pos,
              (unsigned)samus_pose); y += 12;
  // Boss flags per area, raw: which bit is which boss differs per area.
  UiDrawTextf(s, 8, y, COL_DIM, "BOSS C%02X B%02X N%02X W%02X M%02X T%02X", boss_bits_for_area[0], boss_bits_for_area[1],
              boss_bits_for_area[2], boss_bits_for_area[3], boss_bits_for_area[4], boss_bits_for_area[5]);
  y += 16;
  UiDrawTextf(s, 8, y, g_ui.gpu_render ? COL_GOOD : COL_DIM, "RENDERER %s  GPU %lu  CPU FALLBACK %lu",
              g_ui.gpu_render ? "GPU" : "CPU", (unsigned long)p->gpu_frames, (unsigned long)p->gpu_fallbacks);
  y += 12;
  if (p->gpu_reason) UiDrawTextf(s, 8, y, COL_WARN, "LAST FALLBACK: %s", p->gpu_reason);
  y += 12;
  if (p->gpu_calibration) UiDrawTextf(s, 8, y, COL_DIM, "%s", p->gpu_calibration);
  UiDrawBoxLabel(s, ToolsButtonRect(), RGB(30, 55, 90), RGB(90, 160, 240), RGB(180, 225, 255), Pressed(ToolsButtonRect()),
                 "DEBUG TOOLS");
}

static void DebugTouch(int x, int y) {
  if (UiIn(ToolsButtonRect(), x, y)) g_modal = MODAL_TOOLS;
}
#endif

// ---- Achievements tab -------------------------------------------------------------
// RetroAchievements (retro_ach.h), laid out after mzm's achievement windows: the account
// and the settings (log in, on/off, where the notice shows with a sample, the sound) on
// top, then the set as cards with their badges, scrolled by dragging the list or its bar.
// A tap on a card opens it (MODAL_RA_DETAIL). The unlock notice is drawn over any tab.

enum {
  kRaListY0 = 108, kRaListY1 = 198,   // the cards' band
  kRaCardX = 12, kRaCardW = 288, kRaCardPitch = 34, kRaCardH = 32,
  kRaBarX = 304, kRaBarW = 4, kRaBarHitX = 300,
  kRaDragSlop = 6,   // a stylus wobbles this much on a tap; past it the touch scrolls
};
static int g_ra_scroll;   // pixels
static struct { bool active, dragging, bar; int start_y, last_y; } g_ra_touch;
static RaAchievement g_ra_detail;   // the card opened, copied: the list may change under it

static Rect RaCellRect(int i) { return (Rect){ 12 + (i % 2) * 150, 54 + (i / 2) * 18, 146, 16 }; }
static Rect RaPreviewRect(void) { const Rect r = RaCellRect(2); return (Rect){ r.x + r.w - 20, r.y, 20, r.h }; }
static Rect RaSortRect(void) { return (Rect){ 166, 91, 120, 14 }; }
static Rect RaDirRect(void) { return (Rect){ 288, 91, 20, 14 }; }
static Rect RaDetailCloseRect(void) { return (Rect){ 116, 207, 88, 18 }; }
static Rect RaNoticeRect(void) { Rect r = RaCellRect(2); r.w -= RaPreviewRect().w + 2; return r; }
static int g_ra_focus;   // picked with the buttons (FocusList)

// Copies at most `chars` characters (UTF-8) of `src`.
static void ClipText(char *dst, size_t size, const char *src, int chars) {
  size_t n = 0;
  for (int c = 0; src[n] && c < chars; c++) {
    size_t len = 1;
    while (src[n + len] && (src[n + len] & 0xC0) == 0x80) len++;
    if (n + len >= size) break;
    n += len;
  }
  memcpy(dst, src, n);
  dst[n] = 0;
}

// `text` on up to `lines` lines of `chars` characters, broken at spaces, 10 px apart.
// Returns the lines used.
static int DrawWrapped(Surface s, int x, int y, int chars, int lines, uint32_t col, const char *text) {
  int line = 0;
  for (; line < lines && *text; line++) {
    int n = 0, cut = 0;
    size_t at = 0, cut_at = 0;
    while (text[at] && n < chars) {
      size_t len = 1;
      while (text[at + len] && (text[at + len] & 0xC0) == 0x80) len++;
      at += len, n++;
      if (text[at] == ' ' || !text[at]) cut = n, cut_at = at;
    }
    if (!text[at] || !cut) cut_at = at;
    char buf[160];
    snprintf(buf, sizeof(buf), "%.*s", (int)cut_at, text);
    UiDrawText(s, x, y + line * 10, 1, col, buf);
    text += cut_at;
    while (*text == ' ') text++;
  }
  return line;
}

static bool RaLoggedIn(void) {
  const RaStatus st = RetroAch_Status();
  return st == kRaOnline || st == kRaOffline || st == kRaConnecting;
}

static int RaMaxScroll(void) {
  const int content = RetroAch_Count() * kRaCardPitch - (kRaCardPitch - kRaCardH);
  return content > kRaListY1 - kRaListY0 ? content - (kRaListY1 - kRaListY0) : 0;
}

static void RaClampScroll(void) {
  const int max = RaMaxScroll();
  if (g_ra_scroll > max) g_ra_scroll = max;
  if (g_ra_scroll < 0) g_ra_scroll = 0;
}

// Scrollbar track position -> scroll offset.
static void RaScrollToBar(int y) {
  g_ra_scroll = (y - kRaListY0) * RaMaxScroll() / (kRaListY1 - kRaListY0);
  RaClampScroll();
}

static uint32_t RaTypeColor(RaType t) {
  switch (t) {
  case kRaTypeMissable: return RGB(255, 140, 40);
  case kRaTypeProgression: return RGB(90, 160, 255);
  case kRaTypeWin: return RGB(210, 120, 255);
  default: return COL_DIM;
  }
}

// RA's glyph for a special type, 12x12 at (x, y), as on its website: a warning triangle
// (missable), rising bars (progression), a chequered flag (win condition).
static void DrawTypeIcon(Surface s, int x, int y, RaType t, bool dim) {
  if (t == kRaTypeStandard) return;
  uint32_t c = RaTypeColor(t);
  if (dim) c = ((c >> 24) / 2 + 30) << 24 | ((c >> 16 & 0xFF) / 2 + 30) << 16 | ((c >> 8 & 0xFF) / 2 + 30) << 8 | 0xFF;
  const uint32_t bg = RGB(12, 16, 24);
  if (t == kRaTypeMissable) {
    for (int r = 0; r < 6; r++) UiFillRect(s, x + 5 - r, y + r * 2, 2 + r * 2, 2, c);
    UiFillRect(s, x + 5, y + 3, 2, 4, bg);
    UiFillRect(s, x + 5, y + 8, 2, 2, bg);
  } else if (t == kRaTypeProgression) {
    UiFillRect(s, x, y + 7, 3, 5, c);
    UiFillRect(s, x + 4, y + 4, 3, 8, c);
    UiFillRect(s, x + 8, y + 1, 3, 11, c);
  } else {
    UiFillRect(s, x + 1, y, 2, 12, c);
    UiFillRect(s, x + 3, y + 1, 8, 6, c);
    static const int8_t kSquares[5][2] = { { 3, 1 }, { 7, 1 }, { 5, 3 }, { 3, 5 }, { 7, 5 } };
    for (int i = 0; i < 5; i++) UiFillRect(s, x + kSquares[i][0], y + kSquares[i][1], 2, 2, bg);
  }
}

// The badge, or while it loads a box with a check (unlocked) or a question mark.
static void DrawBadge(Surface s, int x, int y, int size, const RaAchievement *a) {
  const uint32_t *px = RetroAch_Badge(a->badge, size);
  if (px) {
    UiBlit(s, x, y, size, px, !a->unlocked);
    return;
  }
  UiFillRect(s, x, y, size, size, RGB(12, 16, 24));
  const int m = size / 5;
  UiFillRect(s, x + m, y + m, size - 2 * m, size - 2 * m, a->unlocked ? RGB(60, 200, 100) : RGB(40, 50, 70));
  UiDrawText(s, x + size / 2 - 2, y + size / 2 - 3, 1, a->unlocked ? COL_TEXT : RGB(120, 140, 170),
             a->unlocked ? "*" : "?");
}

// 8x8 padlock at (x, y): open and green when unlocked, closed and grey otherwise.
static void DrawPadlock(Surface s, int x, int y, bool open) {
  const uint32_t c = open ? RGB(80, 255, 120) : RGB(110, 130, 160);
  if (open) {
    UiFillRect(s, x + 3, y, 4, 1, c);
    UiFillRect(s, x + 6, y + 1, 1, 2, c);
  } else {
    UiFillRect(s, x + 2, y, 4, 1, c);
    UiFillRect(s, x + 2, y + 1, 1, 2, c);
    UiFillRect(s, x + 5, y + 1, 1, 2, c);
  }
  UiFillRect(s, x + 1, y + 3, 6, 4, c);
}

static void DrawCard(Surface s, int y, const RaAchievement *a) {
  const int x = kRaCardX;
  UiFillRect(s, x, y, kRaCardW, kRaCardH, a->unlocked ? RGB(35, 120, 65) : RGB(82, 81, 82));
  UiFillRect(s, x + 1, y + 1, kRaCardW - 2, kRaCardH - 2, a->unlocked ? RGB(8, 32, 16) : RGB(0, 0, 0));
  UiFillRect(s, x + 1, y + 1, 30, 30, a->unlocked ? RGB(80, 255, 120) : RGB(60, 75, 100));
  DrawBadge(s, x + 2, y + 2, kRaBadgeSmall, a);
  char buf[96];
  ClipText(buf, sizeof(buf), a->title, 38);
  UiDrawText(s, x + 36, y + 6, 1, a->unlocked ? RGB(140, 240, 170) : RGB(220, 235, 255), buf);
  snprintf(buf, sizeof(buf), Tr(kStrRaPoints), (unsigned)a->points);
  UiDrawText(s, x + 36, y + 19, 1, a->unlocked ? RGB(120, 255, 160) : RGB(140, 160, 190), buf);
  DrawPadlock(s, x + kRaCardW - 13, y + 4, a->unlocked);
  DrawTypeIcon(s, x + kRaCardW - 15, y + 16, a->type, !a->unlocked);
}

static void DrawAchievements(Surface s) {
  DrawMapFrame(s, GameTextOr(Tr(kStrRaAchievements), "ACHIEVEMENTS"), false);
  UiFillRect(s, MAP_X0, MAP_Y0, MAP_W, MAP_H, RGB(0, 0, 0));
  UiFillRect(s, 236, MAP_VIEW_Y1, 68, 8, RGB(0, 0, 0));
  DrawGameText(s, 238, MAP_VIEW_Y1, 1, RGB(145, 145, 145), "SOFTCORE");
  // One line: the server's last word beats the connection state.
  char buf[96];
  uint32_t col = COL_DIM;
  if (RetroAch_Message()[0]) {
    ClipText(buf, sizeof(buf), RetroAch_Message(), 48);
    col = COL_WARN;
  } else {
    switch (RetroAch_Status()) {
    case kRaOff: snprintf(buf, sizeof(buf), "%s", Tr(kStrRaDisabled)); break;
    case kRaNoAccount: snprintf(buf, sizeof(buf), "%s", Tr(kStrRaNoAccount)); break;
    case kRaConnecting: snprintf(buf, sizeof(buf), "%s", Tr(kStrRaConnecting)); col = COL_WARN; break;
    case kRaOnline: snprintf(buf, sizeof(buf), Tr(kStrRaOnline), RetroAch_User()); col = COL_GOOD; break;
    case kRaOffline: snprintf(buf, sizeof(buf), "%s", Tr(kStrRaOffline)); col = COL_WARN; break;
    case kRaLoginError: snprintf(buf, sizeof(buf), "%s", Tr(kStrRaLoginError)); col = COL_BAD; break;
    }
  }
  UiDrawText(s, 12, 43, 1, col, buf);

  // Settings, two by two, as mzm's SETTINGS window.
  const bool on = RetroAch_Enabled();
  DrawMenuCell(s, RaCellRect(0), Tr(RaLoggedIn() ? kStrRaLogout : kStrRaLogin), NULL, false);
  DrawMenuCell(s, RaCellRect(1), Tr(kStrRaAchievements), Tr(on ? kStrOn : kStrOff), !on);
  DrawMenuCell(s, RaNoticeRect(), Tr(kStrRaNotify), Tr(RetroAch_NotifyTop() ? kStrRaTop : kStrRaBottom), false);
  const Rect p = RaPreviewRect();   // the sample: a play triangle
  DrawGameButton(s, p, "");
  for (int i = 0; i < 4; i++) UiFillRect(s, p.x + 8 + i, p.y + 4 + i, 1, 8 - 2 * i, RGB(0, 0, 0));
  const bool snd = RetroAch_Sound();
  DrawMenuCell(s, RaCellRect(3), Tr(kStrRaSound), Tr(snd ? kStrOn : kStrOff), !snd);

  const int n = RetroAch_Count();
  if (!n) {
    const bool loading = on && RetroAch_Status() == kRaOnline && !RetroAch_Message()[0];
    UiDrawTextCentered(s, SCREEN_W / 2, 160, COL_DIM, Tr(loading ? kStrRaLoading : kStrRaNoList));
    return;
  }
  snprintf(buf, sizeof(buf), Tr(kStrRaSummary), RetroAch_UnlockedCount(), n, (unsigned)RetroAch_Points(true),
           (unsigned)RetroAch_Points(false));
  UiDrawText(s, 12, 95, 1, COL_GOOD, buf);
  // The order, and its direction as a chevron (down = descending).
  static const UiStr kSorts[kRaSortCount] = { kStrRaSortDefault, kStrRaSortTitle, kStrRaSortPoints, kStrRaSortRecent };
  DrawGameButton(s, RaSortRect(), Tr(kSorts[RetroAch_Sort()]));
  const Rect d = RaDirRect();
  DrawGameButton(s, d, "");
  for (int row = 0; row < 4; row++) {
    const int w = 1 + 2 * (RetroAch_Descending() ? 3 - row : row);
    UiFillRect(s, d.x + d.w / 2 - w / 2, d.y + 3 + row * 2, w, 2, RGB(0, 0, 0));
  }

  RaClampScroll();
  UiClipY(kRaListY0, kRaListY1);
  for (int i = 0; i < n; i++) {
    const int y = kRaListY0 - g_ra_scroll + i * kRaCardPitch;
    if (y + kRaCardH <= kRaListY0) continue;
    if (y >= kRaListY1) break;
    DrawCard(s, y, RetroAch_Get(i));
  }
  UiNoClip();
  const int max = RaMaxScroll();
  if (max > 0) {
    const int track = kRaListY1 - kRaListY0;
    int thumb = track * track / (track + max);
    if (thumb < 16) thumb = 16;
    UiFillRect(s, kRaBarX, kRaListY0, kRaBarW, track, RGB(48, 48, 48));
    UiFillRect(s, kRaBarX, kRaListY0 + g_ra_scroll * (track - thumb) / max, kRaBarW, thumb, RGB(255, 181, 0));
  }
}

static void AchievementsTouch(int x, int y) {
  if (UiIn(RaCellRect(0), x, y)) {
    if (RaLoggedIn()) RetroAch_Logout();
    else RetroAch_PromptLogin();
  } else if (UiIn(RaCellRect(1), x, y)) {
    RetroAch_SetEnabled(!RetroAch_Enabled());
  } else if (UiIn(RaPreviewRect(), x, y)) {
    RetroAch_ShowPreview();
  } else if (UiIn(RaCellRect(2), x, y)) {
    RetroAch_SetNotifyTop(!RetroAch_NotifyTop());
  } else if (UiIn(RaCellRect(3), x, y)) {
    RetroAch_SetSound(!RetroAch_Sound());
  } else if (!RetroAch_Count()) {
    return;
  } else if (UiIn(RaSortRect(), x, y)) {
    RetroAch_SetSort((RaSort)((RetroAch_Sort() + 1) % kRaSortCount), RetroAch_Descending());
    g_ra_scroll = 0;   // the old offset means nothing in a new order
  } else if (UiIn(RaDirRect(), x, y)) {
    RetroAch_SetSort(RetroAch_Sort(), !RetroAch_Descending());
    g_ra_scroll = 0;
  } else if (y >= kRaListY0 && y < kRaListY1) {
    // A card opens on release, and only if the touch never became a drag.
    g_ra_touch.active = true;
    g_ra_touch.dragging = false;
    g_ra_touch.bar = x >= kRaBarHitX && RaMaxScroll() > 0;
    g_ra_touch.start_y = g_ra_touch.last_y = y;
    if (g_ra_touch.bar) RaScrollToBar(y);
  }
}

static bool AchievementsTouchMove(int y) {
  if (!g_ra_touch.active) return false;
  const int before = g_ra_scroll;
  if (g_ra_touch.bar) {
    RaScrollToBar(y);
  } else if (g_ra_touch.dragging || abs(y - g_ra_touch.start_y) >= kRaDragSlop) {
    g_ra_touch.dragging = true;
    g_ra_scroll += g_ra_touch.last_y - y;
    RaClampScroll();
  } else {
    return false;   // still a tap: keep last_y where it landed
  }
  g_ra_touch.last_y = y;
  return g_ra_scroll != before;
}

static void AchievementsTouchUp(void) {
  if (!g_ra_touch.active) return;
  g_ra_touch.active = false;
  if (g_ra_touch.dragging || g_ra_touch.bar) return;
  const int i = (g_ra_touch.start_y - kRaListY0 + g_ra_scroll) / kRaCardPitch;
  const RaAchievement *a = RetroAch_Get(i);
  if (a && (g_ra_touch.start_y - kRaListY0 + g_ra_scroll) % kRaCardPitch < kRaCardH) {
    g_ra_detail = *a;
    g_modal = MODAL_RA_DETAIL;
  }
}

// One achievement in full, as mzm's detail window: the badge at full size, the title,
// points, state with the unlock date, type, and the whole description.
static void DrawRaDetail(Surface s) {
  const RaAchievement *a = &g_ra_detail;
  DrawWindow(s, GameTextOr(Tr(kStrRaAchievements), "ACHIEVEMENTS"));
  UiFillRect(s, 16, 36, kRaBadgeBig + 4, kRaBadgeBig + 4, a->unlocked ? RGB(80, 255, 120) : RGB(60, 75, 100));
  DrawBadge(s, 18, 38, kRaBadgeBig, a);
  const int tx = 18 + kRaBadgeBig + 10;
  const int lines = DrawWrapped(s, tx, 38, (306 - tx) / 6, 3, RGB(255, 230, 120), a->title);
  int y = 42 + lines * 10;
  char buf[64];
  snprintf(buf, sizeof(buf), Tr(kStrRaPoints), (unsigned)a->points);
  UiDrawText(s, tx, y, 1, RGB(120, 255, 160), buf);
  y += 12;
  UiDrawText(s, tx, y, 1, a->unlocked ? RGB(80, 255, 120) : RGB(150, 170, 200),
             Tr(a->unlocked ? kStrRaUnlockedState : kStrRaLockedState));
  y += 12;
  if (a->unlocked && a->unlock_time) {
    const time_t t = (time_t)a->unlock_time;
    const struct tm *tm = gmtime(&t);
    if (tm && strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", tm)) UiDrawText(s, tx, y, 1, RGB(150, 180, 210), buf);
  }
  if (a->type != kRaTypeStandard) {
    static const UiStr kTypes[] = { kStrRaMissable, kStrRaMissable, kStrRaProgression, kStrRaWin };
    DrawTypeIcon(s, 18, 114, a->type, false);
    UiDrawText(s, 36, 117, 1, RaTypeColor(a->type), Tr(kTypes[a->type]));
  }
  DrawWrapped(s, 18, 136, 47, 7, RGB(220, 235, 255), a->description);
  DrawGameButton(s, RaDetailCloseRect(), Tr(kStrClose));
}

static void RaDetailTouch(int x, int y) {
  if (UiIn(RaDetailCloseRect(), x, y)) g_modal = MODAL_NONE;
}

// The unlock notice's box, 300x36 at (x, y), with the badge when it has been loaded.
static void DrawNoticeBox(Surface s, int x, int y, const RaAchievement *a) {
  const Rect r = { x, y, 300, 36 };
  UiFillRect(s, r.x, r.y, r.w, r.h, COL_GOOD);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, RGB(14, 20, 32));
  const uint32_t *badge = RetroAch_Badge(a->badge, kRaBadgeSmall);
  int tx = r.x + 10;
  if (badge) {
    UiBlit(s, r.x + 4, r.y + 4, kRaBadgeSmall, badge, false);
    tx = r.x + 4 + kRaBadgeSmall + 6;
  } else {
    UiFillRect(s, r.x + 3, r.y + 3, 2, r.h - 6, RGB(40, 150, 90));
  }
  UiDrawText(s, tx, r.y + 8, 1, COL_GOOD, Tr(kStrRaUnlocked));
  char title[96], line[128];
  ClipText(title, sizeof(title), a->title, badge ? 34 : 38);
  snprintf(line, sizeof(line), "%s (+%u)", title, (unsigned)a->points);
  UiDrawText(s, tx, r.y + 21, 1, COL_TEXT, line);
}

// On the bottom screen: over the tab bar on any tab, for as long as RetroAch_Toast says.
static void DrawUnlockNotice(Surface s) {
  const RaAchievement *a = RetroAch_Toast();
  if (a && !RetroAch_NotifyTop()) DrawNoticeBox(s, 10, 2, a);
}

// ---- Persistent options -----------------------------------------------------
// Saved to config.ini in the data folder whenever one changes. Not persisted on
// purpose: pause, turbo, cheats and the perf and scene recorders, which would be confusing or
// harmful to find switched on at the next boot. DEBUG_TOOLS builds also keep the SD log (on or
// off, buffered or direct) and the FTP server as they were left, so a build installed over FTP
// comes back reachable.

// The Old 3DS build keeps its own settings (its lighter defaults), beside the same saves and states.
#if OLD3DS_BUILD
#define CONFIG_PATH "config-old.ini"
#else
#define CONFIG_PATH "config.ini"
#endif

typedef struct {
  int tab, pacing, audio, fps_overlay, pixel_perfect, wide, language, map_zoom, auto_update, update_beta, hud_hide, hud_side, spoilers,
      controls, missile, auto_bomb, charge_pull, auto_run, hud_spread, heavy, air_spin, auto_space, redux, volume, music_volume, sfx_volume;
  unsigned mapping;   // ModernControls_MappingKey
  unsigned classic[kClassicButtons];   // the original scheme's buttons (GameSettings_Buttons), all 0 while there is no setting
  int icon_cancel, moon_walk;          // the game's special settings (GameSettings_*), 0 while there is no setting
  // DEBUG_TOOLS builds only: the DEBUG TOOLS the next launch finds as they were left.
  int debug_log, debug_log_direct, debug_ftp;
} SavedOptions;

static SavedOptions CurrentOptions(void) {
  SavedOptions o = { g_tab, g_ui.pacing, g_ui.audio_on, g_ui.fps_overlay,
                     g_ui.pixel_perfect, g_ui.wide, g_ui_lang, g_map_zoom, g_ui.auto_update, g_ui.update_beta, g_ui.hud_auto_hide, g_ui.hud_side,
                     g_show_spoilers, ModernControls_On(), ModernControls_Missile(), AutoBomb_On(), g_rtl_charge_pull, AutoRun_On(), g_ui.hud_spread, g_rtl_heavy_physics, g_rtl_air_spin, g_rtl_auto_space_jump, g_rtl_redux,
                     g_ui.volume, g_ui.music_volume, g_ui.sfx_volume, ModernControls_MappingKey(),
                     { 0 }, 0, 0, g_debug_log, g_debug_log_direct, g_debug_ftp };
  if (GameSettings_Have()) {
    uint16_t b[kClassicButtons];
    GameSettings_Buttons(b);
    for (int i = 0; i < kClassicButtons; i++) o.classic[i] = b[i];
    o.icon_cancel = GameSettings_IconCancel(), o.moon_walk = GameSettings_MoonWalk();
  }
  return o;
}

static SavedOptions g_saved_options;   // what config.ini holds

static void SaveConfig(void) {
  FILE *f = fopen(CONFIG_PATH, "w");
  if (!f) return;
  SavedOptions o = CurrentOptions();
  g_saved_options = o;
  fprintf(f, "# Super Metroid 3DS options (written by the bottom screen)\n");
  fprintf(f, "tab=%d\npacing=%d\naudio=%d\nfps_overlay=%d\npixel_perfect=%d\nwide=%d\n"
          "language=%s\nmap_zoom=%d\nauto_update=%d\nupdate_beta=%d\nhud_auto_hide=%d\nhud_side=%d\nspoilers=%d\ncontrols=%s\nmodern_missile=%d\nauto_bomb_jump=%d\ncharge_pull=%d\nauto_run=%d\nhud_spread=%d\nheavy_physics=%d\nair_spin=%d\nauto_space_jump=%d\nredux=%d\n"
          "volume=%d\nmusic_volume=%d\nsfx_volume=%d\n",
          o.tab, o.pacing, o.audio, o.fps_overlay, o.pixel_perfect, o.wide,
          UiLang_Code(o.language), o.map_zoom, o.auto_update, o.update_beta, o.hud_hide, o.hud_side, o.spoilers,
          o.controls ? "modern" : "classic", o.missile, o.auto_bomb, o.charge_pull, o.auto_run, o.hud_spread, o.heavy, o.air_spin, o.auto_space, o.redux,
          o.volume, o.music_volume, o.sfx_volume);
  // The modern buttons: each action's face button, and the action each weapon rides on (R + that button)
  // or its trigger (ZL, ZR).
  for (int a = 0; a < kModernActions; a++)
    fprintf(f, "modern_%s=%s\n", ModernControls_ActionName((ModernAction)a), ModernControls_FaceName(ModernControls_ButtonOf((ModernAction)a)));
  static const char *const kWeaponKeys[kModernWeapons] = { "missile", "xray", "grapple" };
  for (int w = 0; w < kModernWeapons; w++)
    fprintf(f, "modern_with_%s=%s\n", kWeaponKeys[w], ModernControls_WeaponPlaceName((ModernWeapon)w));
  // The original scheme's buttons (jump, run, shoot, item switch, item cancel, aim up, aim down) as SNES masks,
  // and the game's special settings: ICON CANCEL automatic, MOON WALK on (#70).
  if (GameSettings_Have()) {
    fprintf(f, "classic_buttons=%04X,%04X,%04X,%04X,%04X,%04X,%04X\n", o.classic[0], o.classic[1], o.classic[2], o.classic[3],
            o.classic[4], o.classic[5], o.classic[6]);
    fprintf(f, "special_settings=%d,%d\n", o.icon_cancel, o.moon_walk);
  }
#if DEBUG_TOOLS
  fprintf(f, "debug_log=%d\ndebug_log_direct=%d\ndebug_ftp=%d\n", o.debug_log, o.debug_log_direct, o.debug_ftp);
#endif
  fclose(f);
}

static bool TabVisible(Tab t) {
  Tab tabs[TAB_COUNT];
  const int n = VisibleTabs(tabs);
  for (int i = 0; i < n; i++)
    if (tabs[i] == t) return true;
  return false;
}

// One `modern_*` line of config.ini: an action's button ("modern_jump=B") or the action a weapon
// rides on ("modern_with_xray=run"), or its trigger ("modern_with_missile=ZR", New 3DS only). An
// invalid line, or one that would put a weapon on jump or the missile on run, is ignored. Weapons are
// read after the buttons because the file lists them so.
static bool LoadModernMapping(const char *key, const char *value) {
  static const char *const kWeaponKeys[kModernWeapons] = { "missile", "xray", "grapple" };
  ModernAction a;
  ModernFace f;
  for (int i = 0; i < kModernWeapons; i++) {
    char want[24];
    snprintf(want, sizeof(want), "modern_with_%s", kWeaponKeys[i]);
    if (!strcmp(key, want)) {
      if (ModernControls_ActionFromName(value, &a)) ModernControls_SetWeaponButton((ModernWeapon)i, ModernControls_ButtonOf(a));
      else if (g_is_new3ds && ModernControls_FaceFromName(value, &f) && f >= kFaceButtons)
        ModernControls_SetWeaponButton((ModernWeapon)i, f);
      return true;
    }
  }
  for (int i = 0; i < kModernActions; i++) {
    char want[24];
    snprintf(want, sizeof(want), "modern_%s", ModernControls_ActionName((ModernAction)i));
    if (!strcmp(key, want)) {
      if (ModernControls_FaceFromName(value, &f)) ModernControls_SetButton((ModernAction)i, f);
      return true;
    }
  }
  return false;
}

static void LoadConfig(void) {
  FILE *f = fopen(CONFIG_PATH, "r");
  if (!f) return;
  // HUD: a config.ini from before BOTTOM SCREEN ONLY (no hud_side in it) takes the new default; one saved since keeps
  // what the player picked.
  int hud_hide = -1;
  bool hud_chosen = false;
  char line[64];
  while (fgets(line, sizeof(line), f)) {
    char key[32];
    int v;
    char code[16];
    // The language by its code ("language=es"); builds before the language files stored an index.
    static const char *const kOldLangs[] = { "en", "es", "ca", "fr", "pt", "ja" };
    if (sscanf(line, "language=%d", &v) == 1) {
      if (v >= 0 && v < (int)(sizeof(kOldLangs) / sizeof(kOldLangs[0])) && UiLang_FromCode(kOldLangs[v]) >= 0)
        UiLang_Set(UiLang_FromCode(kOldLangs[v]));
      continue;
    }
    if (sscanf(line, "language=%15[^\r\n]", code) == 1) {
      if (UiLang_FromCode(code) >= 0) UiLang_Set(UiLang_FromCode(code));
      continue;
    }
    if (sscanf(line, "controls=%15[^\r\n]", code) == 1) {
      SetControls(!strcmp(code, "modern"));
      continue;
    }
    if (!strncmp(line, "classic_buttons=", 16)) {
      GameSettings_ParseButtons(line + 16);   // an invalid one is left out: the game's own stay
      continue;
    }
    if (!strncmp(line, "special_settings=", 17)) {
      GameSettings_ParseSpecial(line + 17);
      continue;
    }
    if (!strncmp(line, "modern_", 7) && sscanf(line, "%31[^=]=%15[^\r\n]", key, code) == 2 && LoadModernMapping(key, code))
      continue;
    if (sscanf(line, "%31[^=]=%d", key, &v) != 2) continue;
    if (!strcmp(key, "tab") && v >= 0 && v < TAB_COUNT && TabVisible((Tab)v)) g_tab = (Tab)v;
    else if (!strcmp(key, "pacing") && v >= 0 && v < kPaceCount) g_ui.pacing = (int)v;
    else if (!strcmp(key, "frameskip")) g_ui.pacing = v ? kPaceAuto : kPaceNoSkip;   // the old on/off setting
    else if (!strcmp(key, "audio")) g_ui.audio_on = v != 0;
    else if (!strcmp(key, "fps_overlay") && v >= 0 && v <= 4) g_ui.fps_overlay = (int)v;   // 1 was "on": the top-left corner
    else if (!strcmp(key, "pixel_perfect")) g_ui.pixel_perfect = v != 0;
    else if (!strcmp(key, "wide")) g_ui.wide = v != 0;
    else if (!strcmp(key, "auto_update")) g_ui.auto_update = v != 0;
    else if (!strcmp(key, "update_beta")) g_ui.update_beta = v != 0;
    else if (!strcmp(key, "hud_auto_hide")) hud_hide = v < 0 ? 0 : v > 2 ? 2 : v;
    else if (!strcmp(key, "hud_side")) g_ui.hud_side = v != 0, hud_chosen = true;
    else if (!strcmp(key, "spoilers")) g_show_spoilers = v != 0;
    else if (!strcmp(key, "modern_missile")) ModernControls_SetMissile(v);
    else if (!strcmp(key, "auto_bomb_jump")) AutoBomb_Set(v != 0);
    else if (!strcmp(key, "charge_pull")) g_rtl_charge_pull = v != 0;
    else if (!strcmp(key, "auto_run")) AutoRun_Set(v != 0);
    else if (!strcmp(key, "hud_spread") && v >= 0 && v <= 100) g_ui.hud_spread = (int)v;
    else if (!strcmp(key, "volume") && v >= 0 && v <= kAudioVolumeMax) g_ui.volume = (int)v;
    else if (!strcmp(key, "music_volume") && v >= 0 && v <= kAudioMixMax) g_ui.music_volume = (int)v;
    else if (!strcmp(key, "sfx_volume") && v >= 0 && v <= kAudioMixMax) g_ui.sfx_volume = (int)v;
    else if (!strcmp(key, "heavy_physics")) g_rtl_heavy_physics = v != 0;
    else if (!strcmp(key, "air_spin")) g_rtl_air_spin = v != 0;
    else if (!strcmp(key, "auto_space_jump")) g_rtl_auto_space_jump = v != 0;
    else if (!strcmp(key, "redux")) g_rtl_redux = v != 0;
    else if (!strcmp(key, "map_zoom") && v >= 0 && v < MAP_ZOOMS) g_map_zoom = v;
#if DEBUG_TOOLS
    else if (!strcmp(key, "debug_log")) g_debug_log = v != 0;
    else if (!strcmp(key, "debug_log_direct")) g_debug_log_direct = v != 0;
    else if (!strcmp(key, "debug_ftp")) g_debug_ftp = v != 0;
#endif
  }
  if (hud_hide >= 0 && hud_chosen) g_ui.hud_auto_hide = hud_hide;
  fclose(f);
}

// ---- Touch and frame --------------------------------------------------------

static void SelectTab(Tab t) {
  g_tab = t;
  g_modal = MODAL_NONE;
  g_arm_state = -1;
#if DEBUG_TOOLS
  g_status_tools = false;
#endif
  g_menu_page = kMenuRoot;
  g_menu_slider = -1;
  g_ra_focus = 0;
  if (t == TAB_STATES) RefreshSlots(), g_st_sel = 0, g_st_scroll = 0;
}

// ---- Before a game: Samus's face -----------------------------------------------------
// On the title, the file select and the game's options (and the demos between them) the bottom screen shows only the
// face Samus has in a new game's introduction, blinking as there, and MENU, which opens the menu as in the game.
// Everything from the ROM when first shown: the introduction's tiles and the face's tilemap (as
// CinematicFunction_Intro_Initial loads them, VRAM 0 and BG2's 0x4800), its palettes (kPalettes_Intro), and the eyes'
// tiles of the blink (CinematicBgPreInstr_SamusBlink's instructions write them into the tilemap's rows 13 and 14).
static bool TitleView(void) {
  return game_state <= 7 || game_state >= 0x28;   // up to a game's start, and the title's demos (0x28-0x2C)
}
static bool TitlePage(void) { return TitleView() && !MenuTab(); }

static struct { bool tried, ok; uint8_t tiles[0x8000], map[0x800]; } *g_face;
static int g_blink_drawn = -1;
enum { kTitleX = 32, kTitleY = 8, kTitleRow0 = 2, kTitleRows = 24 };   // the tilemap's rows shown
static Rect TitleMenuRect(void) { return NavRect(2); }   // where MENU is in the game

// The game's decompressor (DecompressToMem), reading the ROM by itself: the game's own keeps its position in RAM.
static void FaceDecompress(uint32_t src, uint8_t *dst, int cap) {
  int at = 0;
#define NEXT() (src_b = *RomPtr(src), src = ((src & 0xFFFF) == 0xFFFF) ? src + 0x8001 : src + 1, src_b)
  uint8_t src_b;
  for (;;) {
    uint8_t b = NEXT(), cmd;
    int len;
    if (b == 0xFF) break;
    if ((b & 0xE0) == 0xE0) cmd = (uint8_t)((8 * b) & 0xE0), len = ((b & 3) << 8 | NEXT()) + 1;
    else cmd = b & 0xE0, len = (b & 0x1F) + 1;
    if (cmd & 0x80) {
      const uint8_t inv = cmd & 0x20 ? 0xFF : 0;
      int from;
      if (cmd >= 0xC0) from = at - NEXT();
      else { from = NEXT(); from += NEXT() * 256; }
      while (len--) { if (at < cap && from >= 0 && from < cap) dst[at] = dst[from] ^ inv; at++, from++; }
    } else if (cmd == 0x20) {
      b = NEXT();
      while (len--) { if (at < cap) dst[at] = b; at++; }
    } else if (cmd == 0x40) {
      const uint8_t b1 = NEXT(), b2 = NEXT();
      for (int i = 0; i < len; i++, at++) if (at < cap) dst[at] = i & 1 ? b2 : b1;
    } else if (cmd == 0x60) {
      b = NEXT();
      while (len--) { if (at < cap) dst[at] = b++; at++; }
    } else {
      while (len--) { b = NEXT(); if (at < cap) dst[at] = b; at++; }
    }
  }
#undef NEXT
}

static bool FaceLoad(void) {
  if (g_face) return g_face->ok;
  g_face = calloc(1, sizeof(*g_face));
  if (!g_face) return false;
  FaceDecompress(0x95F90E, g_face->tiles, sizeof(g_face->tiles));
  FaceDecompress(0x9788CC, g_face->map, sizeof(g_face->map));
  g_face->ok = true;
  return true;
}

// The eyes: open, then half shut and shut for a few frames every four seconds or so, as in the introduction.
static int BlinkStep(void) {
  const int t = (int)(g_ui_frames % 240);
  return t < 6 ? 1 : t < 14 ? 2 : t < 20 ? 1 : 0;
}

static uint16_t FaceEntry(int row, int col, int blink) {
  // The eyes are tiles 0x389-0x38B over 0x399-0x39B; half shut 0x31D-0x31F / 0x32D-0x32F, shut 0x33A-0x33C / 0x34A-0x34C.
  static const uint16_t kEyes[3][2] = { { 0x0F89, 0x0F99 }, { 0x0F1D, 0x0F2D }, { 0x0F3A, 0x0F4A } };
  if ((row == 13 || row == 14) && col >= 17 && col <= 19) return (uint16_t)(kEyes[blink][row - 13] + col - 17);
  return (uint16_t)(g_face->map[(row * 32 + col) * 2] | g_face->map[(row * 32 + col) * 2 + 1] << 8);
}

static void DrawFaceTile(Surface s, int row, int col, int blink) {
  const uint16_t e = FaceEntry(row, col, blink);
  const uint16_t *pal = (const uint16_t *)RomPtr(0x8CE3E9) + (e >> 10 & 7) * 16;
  const uint8_t *g = g_face->tiles + (e & 0x3FF) * 32;
  const int x0 = kTitleX + col * 8, y0 = kTitleY + (row - kTitleRow0) * 8;
  for (int y = 0; y < 8; y++) {
    const int sy = (e & 0x8000) ? 7 - y : y;
    for (int x = 0; x < 8; x++) {
      const int bit = (e & 0x4000) ? x : 7 - x;
      const uint8_t *r = g + sy * 2;
      const int c = (r[0] >> bit & 1) | (r[1] >> bit & 1) << 1 | (r[16] >> bit & 1) << 2 | (r[17] >> bit & 1) << 3;
      UiFillRect(s, x0 + x, y0 + y, 1, 1, c ? Bgr555ToRgb(pal[c]) : RGB(0, 0, 0));
    }
  }
}

static void DrawTitlePage(Surface s) {
  UiFillRect(s, 0, 0, SCREEN_W, SCREEN_H, RGB(0, 0, 0));
  if (FaceLoad()) {
    const int blink = BlinkStep();
    for (int row = kTitleRow0; row < kTitleRow0 + kTitleRows; row++)
      for (int col = 0; col < 32; col++) DrawFaceTile(s, row, col, blink);
    g_blink_drawn = blink;
  }
  DrawSystemStatus(s);
  DrawGameButton(s, TitleMenuRect(), "MENU");
}

static void TouchDownImpl(int x, int y) {
  if (FtpServer_InstallOnly() && UiIn(DevFtpCancelRect(), x, y)) {
    FtpServer_Cancel();
    return;
  }
  Tab tabs[TAB_COUNT];
  const int n = VisibleTabs(tabs);
  if (g_modal == MODAL_NOTES && Updater_Prompt() != UPD_PROMPT_NONE) {   // opened from the prompt: it steps aside
    NotesTouch(x, y);
    return;
  }
  if (Updater_Prompt() != UPD_PROMPT_NONE) {   // the update prompt is over everything
    UpdatePromptTouch(x, y);
    return;
  }
#if DEBUG_TOOLS
  if (g_modal == MODAL_REPORT) {   // the game is paused until a reason or CANCEL: nothing else works
    ReportTouch(x, y);
    return;
  }
#endif
  if (TitlePage() && g_modal == MODAL_NONE) {   // before a game: MENU only
    if (UiIn(TitleMenuRect(), x, y)) SelectTab(TAB_OPTIONS);
    return;
  }
  if (GamePage()) {   // no tab bar there: the HUD at the top and the buttons at the bottom, but under a window
    if (g_modal == MODAL_NONE && SideHud() && x >= kSideX && y >= kSideY0 && y < 210) {
      SideHudTouch(y);
      return;
    }
    if (TitleView() && g_modal == MODAL_NONE) {   // the menu before a game: BACK only, to Samus's face; no HUD
      if (UiIn(NavRect(2), x, y)) {
        SelectTab(TAB_MAP);
        return;
      }
      if (y < 26 || y >= 210) return;
    }
    if (g_modal == MODAL_NONE && y < 26 && !SideHud() && !TitleView()) {
      HudBarTouch(x);
      return;
    }
    static const Tab kNavTabs[kNavButtons] = { TAB_MAP, TAB_STATUS, TAB_OPTIONS };
    for (int i = 0; i < kNavButtons && g_modal == MODAL_NONE; i++) {
      if (!UiIn(NavRect(i), x, y)) continue;
      if (g_tab != kNavTabs[i] || g_menu_page != kMenuRoot) SelectTab(kNavTabs[i]);   // MENU on a page of it: its list
      return;
    }
  } else {
    for (int i = 0; i < n; i++) {
      if (UiIn(TabRect(i), x, y)) {
        SelectTab(tabs[i]);
        return;
      }
    }
  }
  // A window swallows every touch below the tab bar.
  switch (g_modal) {
  case MODAL_RESET: ResetModalTouch(x, y); return;
  case MODAL_RA_DETAIL: RaDetailTouch(x, y); return;
  case MODAL_STATE: StateDetailTouch(x, y); return;
  case MODAL_NOTES: NotesTouch(x, y); return;
  case MODAL_ITEMS: ItemsModalTouch(x, y); return;
  case MODAL_CONTROLS: ControlsModalTouch(x, y); return;
  case MODAL_STATUS_HELP: StatusHelpTouch(x, y); return;
  case MODAL_REDUX_HELP: ReduxHelpTouch(x, y); return;
  case MODAL_PAD_HELP: if (UiIn(StatusHelpCloseRect(), x, y)) g_modal = MODAL_NONE; return;
#if DEBUG_TOOLS
  case MODAL_TOOLS: ToolsModalTouch(x, y); return;
#endif
  default: break;
  }
  switch (g_tab) {
  case TAB_MAP:     MapTouch(x, y); break;
  case TAB_STATUS:
    if (SamusPage()) SamusTouch(x, y);
    else StatusTouch(x, y);
    break;
  case TAB_STATES:  StatesTouch(x, y); break;
  case TAB_OPTIONS: OptionsTouch(x, y); break;
  case TAB_ACHIEVEMENTS: AchievementsTouch(x, y); break;
#if DEBUG_TOOLS
  case TAB_DEBUG:   DebugTouch(x, y); break;
#endif
  default: break;
  }
}

void BottomUi_TouchDown(int x, int y) {
  g_tap_x = x;
  g_tap_y = y;
  g_tap_ms = osGetTime();
  g_tap_flash_pending = true;
  g_tap_on_overlay = Updater_Prompt() != UPD_PROMPT_NONE || g_modal != MODAL_NONE;
  SavedOptions before = CurrentOptions();
  TouchDownImpl(x, y);
  SavedOptions after = CurrentOptions();
  if (memcmp(&before, &after, sizeof(before)) != 0) SaveConfig();
  g_dirty = 2;
}

static void SaveIfChanged(void) {
  const SavedOptions o = CurrentOptions();
  if (memcmp(&o, &g_saved_options, sizeof(o)) != 0) SaveConfig();
}

void BottomUi_TouchMove(int x, int y) {
  if (g_equip_hold.active && !UiIn(EquipHoldRect(), x, y)) g_equip_hold.active = false;
  if (g_tab == TAB_ACHIEVEMENTS && g_modal == MODAL_NONE && AchievementsTouchMove(y)) g_dirty = 2;
  if (g_tab == TAB_STATES && g_modal == MODAL_NONE && StatesTouchMove(y)) g_dirty = 2;
  if (g_menu_slider >= 0 && MenuSliderTo(x)) g_dirty = 2;
  if (g_tab == TAB_MAP && g_modal == MODAL_NONE && MapTouchMove(x, y)) g_dirty = 2;
  if (g_modal == MODAL_NOTES && NotesTouchMove(y)) g_dirty = 2;
}

void BottomUi_TouchUp(void) {
  g_equip_hold.active = false;
  if (g_menu_slider >= 0) SaveIfChanged();   // a slider let go
  g_menu_slider = -1;
  if (g_tab == TAB_ACHIEVEMENTS && g_modal == MODAL_NONE) AchievementsTouchUp();
  if (g_tab == TAB_STATES && g_modal == MODAL_NONE) StatesTouchUp();
  if (g_tab == TAB_MAP && g_modal == MODAL_NONE) MapTouchUp();
  g_map_touch.active = false;
  g_ra_touch.active = false;
  g_notes_touch.active = false;
  g_dirty = 2;
}

// ---- The game held by START: the bottom screen with the buttons ---------------------
static struct { bool shown, down; int x, y, held_frames; } g_ptr = { .x = 160, .y = 120 };   // the pointer; `down`: A held

bool BottomUi_StartPaused(void) { return g_start_paused; }

// On a page with its own use of the buttons. On a window and on the achievements they pick (FocusList); on the DEBUG_TOOLS
// pages, which have the old look, they move a pointer.
static bool PadOnPage(void) { return GamePage() && g_tab != TAB_ACHIEVEMENTS && g_modal == MODAL_NONE && Updater_Prompt() == UPD_PROMPT_NONE; }

static bool g_pad_unsaved;   // a setting changed with the buttons: saved once they are let go

static void PointerRelease(void) {
  if (g_ptr.down) BottomUi_TouchUp();
  g_ptr.down = false;
}

void BottomUi_SetStartPaused(bool on) {
  if (on == g_start_paused) return;
  PointerRelease();
  if (g_pad_unsaved) g_pad_unsaved = false, SaveIfChanged();
  g_start_paused = on;
  g_ptr.shown = on;
  if (!on) MapBackToSamus();
  g_ptr.held_frames = 0;
  g_dirty = 2;
}

static void PadPage(int step) {   // MAP, SAMUS, MENU; the other tabs count as MENU
  static const Tab kTabs[3] = { TAB_MAP, TAB_STATUS, TAB_OPTIONS };
  int at = 2;
  for (int i = 0; i < 3; i++)
    if (g_tab == kTabs[i]) at = i;
  SelectTab(kTabs[(at + step + 3) % 3]);
  SaveConfig();
}

static void PadMap(int pressed, int dx, int dy) {
  if (dx || dy) {
    g_map_centre = false;
    g_scroll_x += dx, g_scroll_y += dy;
    MapClampScroll();
  }
  if (pressed & kUiPadA) {   // the zoom, around the middle
    const int old_cell = MAP_CELL, mx = g_scroll_x + MAP_W / 2, my = g_scroll_y + MAP_H / 2;
    g_map_zoom = (g_map_zoom + 1) % MAP_ZOOMS;
    g_scroll_x = mx * MAP_CELL / old_cell - MAP_W / 2;
    g_scroll_y = my * MAP_CELL / old_cell - MAP_H / 2;
    MapClampScroll();
  }
  if (pressed & kUiPadB) MapBackToSamus();
  if (pressed & kUiPadX) MapStepArea(1);
  if (pressed & kUiPadY) MapStepArea(-1);
  if (pressed & kUiPadSelect) OpenItems(ShownMapArea());
}

// The MENU page: up and down pick, A opens or changes, left and right change a value, X and Y the page, B goes back.
static void PadMenu(int pressed) {
  const int dy = pressed & kUiPadDown ? 1 : pressed & kUiPadUp ? -1 : 0;
  const int dx = pressed & kUiPadRight ? 1 : pressed & kUiPadLeft ? -1 : 0;
  if (g_menu_page == kMenuRoot) {
    if (dy) g_menu_sel = Cycle(g_menu_sel, dy, kMenuCount);
    if (pressed & kUiPadA) MenuOpen(g_menu_sel);
    else if (pressed & kUiPadB) SelectTab(TAB_MAP), SaveConfig();
    return;
  }
  if (pressed & kUiPadB) {
    g_menu_page = kMenuRoot;
    return;
  }
  if (pressed & (kUiPadX | kUiPadY)) {
    MenuStepPage(pressed & kUiPadX ? 1 : -1);
    return;
  }
  if (dy) g_page_sel = Cycle(g_page_sel, dy, kPages[g_menu_page].n);
  const int opt = kPages[g_menu_page].opt[g_page_sel];
  const bool a = pressed & kUiPadA;
  if (OptOpensWindow(opt) ? a : dx || (a && !SliderOf(opt))) {
    OptChange(opt, dx < 0 ? -1 : 1);
    g_pad_unsaved = true;
  }
}

// The save states: up and down pick NEW or a card, A does it, B goes back to the menu.
static void PadStates(int pressed) {
  if (pressed & kUiPadB) {
    SelectTab(TAB_OPTIONS);
    return;
  }
  g_st_sel += pressed & kUiPadDown ? 1 : pressed & kUiPadUp ? -1 : 0;
  if (g_st_sel > g_states_n) g_st_sel = g_states_n;
  if (g_st_sel < 0) g_st_sel = 0;
  if (g_st_sel) {   // in view
    const int top = (g_st_sel - 1) * kStCardPitch, view = kStListY1 - kStListY0;
    if (g_st_scroll > top) g_st_scroll = top;
    if (g_st_scroll < top + kStCardH - view) g_st_scroll = top + kStCardH - view;
  }
  if (!(pressed & kUiPadA)) return;
  if (g_st_sel) OpenState(g_st_sel - 1);
  else NewState();
}

// What can be picked on the window (or the achievements) on screen, where a touch would use it; `first`: what is picked when it
// opens. 0: nothing, or not one of these.
enum { kFocusMax = 640, kRaFocusCards = 7 };   // the achievements' cards come after their settings
static Rect g_focus_list[kFocusMax];
static int FocusList(int *first) {
  Rect *out = g_focus_list;
  int n = 0;
  *first = 0;
  const UpdPrompt prompt = Updater_Prompt();
  if (prompt != UPD_PROMPT_NONE && g_modal != MODAL_NOTES) {
    if (prompt == UPD_PROMPT_ERROR) out[n++] = PromptOkRect();
    if (prompt != UPD_PROMPT_ASK_INSTALL && prompt != UPD_PROMPT_ASK_RESTART) return n;
    out[n++] = NoRect(), out[n++] = YesRect();
    if (prompt == UPD_PROMPT_ASK_INSTALL && NotesAvailable()) out[n++] = PromptNotesRect();
    return n;
  }
  switch (g_modal) {
  case MODAL_RESET: out[n++] = NoRect(), out[n++] = YesRect(); break;   // CANCEL first
  case MODAL_NOTES: out[n++] = NotesCloseRect(); break;                 // up and down scroll it
  case MODAL_RA_DETAIL: out[n++] = RaDetailCloseRect(); break;
  case MODAL_STATUS_HELP: case MODAL_PAD_HELP: out[n++] = StatusHelpCloseRect(); break;
  case MODAL_STATE:
    for (int i = 0; i < 4; i++) out[n++] = StButtonRect(i);
    for (int i = 0; i < kStateMarks; i++) out[n++] = StMarkRect(i);
    break;
  case MODAL_ITEMS:
    for (int a = 0; a < kItemsAreas; a++) out[n++] = ItemsRowRect(a);
    out[n++] = ItemsCloseRect();
    *first = g_items_area >= 0 ? g_items_area : 0;
    break;
  case MODAL_REDUX_HELP:
    for (int i = 0; i < kReduxTabs; i++) out[n++] = ReduxTabRect(i);
    out[n++] = StatusHelpCloseRect();
    break;
  case MODAL_CONTROLS: {
    ControlsRow rows[kControlsRows];
    const int count = ControlsRows(rows);
    out[n++] = ControlsTabRect(0), out[n++] = ControlsTabRect(1), out[n++] = ControlsResetRect(), out[n++] = ControlsCloseRect();
    *first = n;
    for (int i = 0; i < count; i++)
      if (rows[i].edit != kEditNone) out[n++] = ControlsRowRect(i);
    break;
  }
  case MODAL_NONE:
    if (g_tab != TAB_ACHIEVEMENTS) break;
    out[n++] = RaCellRect(0), out[n++] = RaCellRect(1), out[n++] = RaNoticeRect(), out[n++] = RaPreviewRect(), out[n++] = RaCellRect(3);
    if (!RetroAch_Count()) break;
    out[n++] = RaSortRect(), out[n++] = RaDirRect();   // up to kRaFocusCards
    for (int i = 0; i < RetroAch_Count() && n < kFocusMax; i++)
      out[n++] = (Rect){ kRaCardX, kRaListY0 - g_ra_scroll + i * kRaCardPitch, kRaCardW, kRaCardH };
    break;
  default: break;
  }
  return n;
}

// Which of them is picked, kept until another window opens.
static int g_focus, g_focus_window = -1;
static int *FocusAt(int n, int first) {
  if (g_modal == MODAL_NONE && Updater_Prompt() == UPD_PROMPT_NONE) {
    g_focus_window = -1;
    if (g_ra_focus >= n) g_ra_focus = 0;
    return &g_ra_focus;
  }
  const int window = (int)Updater_Prompt() * 64 + (int)g_modal;
  if (window != g_focus_window || g_focus >= n) g_focus_window = window, g_focus = first;
  return &g_focus;
}

// The nearest one that way: what is in line with it first.
static int FocusNext(int n, int at, int dx, int dy) {
  const Rect c = g_focus_list[at];
  int best = at, best_d = 1 << 30;
  for (int i = 0; i < n; i++) {
    const Rect r = g_focus_list[i];
    const int cx = (2 * r.x + r.w - 2 * c.x - c.w) / 2, cy = (2 * r.y + r.h - 2 * c.y - c.h) / 2;
    const int gap_x = r.x >= c.x + c.w ? r.x - c.x - c.w : c.x >= r.x + r.w ? c.x - r.x - r.w : 0;
    const bool level = r.y < c.y + c.h && c.y < r.y + r.h;
    if (dx ? !level || cx * dx <= 0 : level || cy * dy <= 0) continue;
    const int d = dx ? abs(cx) : abs(cy) * 8 + gap_x * 2 + abs(cx) / 4;
    if (d < best_d) best = i, best_d = d;
  }
  return best;
}

static void FocusTap(Rect r) {
  BottomUi_TouchDown(r.x + r.w / 2, r.y + r.h / 2);
  BottomUi_TouchUp();
}

static bool FocusPage(void) {
  int first;
  const bool any = FocusList(&first) > 0;
  if (!any) g_focus_window = -1;   // the next window opens on its first pick
  return any;
}

// The buttons there: the D-pad picks, A uses it, B closes the window (or says no).
static void PadFocus(int pressed, int scroll) {
  int first;
  const int n = FocusList(&first);
  int *at = FocusAt(n, first);
  if (g_modal == MODAL_NOTES && scroll) {
    g_notes_scroll += scroll;
    NotesClamp();
    return;
  }
  const int dx = pressed & kUiPadRight ? 1 : pressed & kUiPadLeft ? -1 : 0, dy = dx ? 0 : pressed & kUiPadDown ? 1 : pressed & kUiPadUp ? -1 : 0;
  if (dx || dy) {
    const int was = *at;
    // From one card to the next, also when it is out of view; else by what is seen.
    if (g_modal == MODAL_NONE && dy && was + dy >= kRaFocusCards && was >= kRaFocusCards) *at = was + dy < n ? was + dy : was;
    else *at = FocusNext(n, was, dx, dy);
    if (g_modal == MODAL_NONE && *at >= kRaFocusCards) {   // the card in view
      const int top = (*at - kRaFocusCards) * kRaCardPitch, view = kRaListY1 - kRaListY0;
      if (g_ra_scroll > top) g_ra_scroll = top;
      if (g_ra_scroll < top + kRaCardH - view) g_ra_scroll = top + kRaCardH - view;
      RaClampScroll();
    }
    // An area's row and a tab show theirs at once.
    if (*at != was && ((g_modal == MODAL_ITEMS && *at < kItemsAreas) || (g_modal == MODAL_REDUX_HELP && *at < kReduxTabs))) FocusTap(g_focus_list[*at]);
    return;
  }
  if (pressed & kUiPadA) {
    FocusTap(g_focus_list[*at]);
  } else if (pressed & kUiPadB) {
    const UpdPrompt prompt = Updater_Prompt();
    if (prompt != UPD_PROMPT_NONE && g_modal != MODAL_NOTES) FocusTap(prompt == UPD_PROMPT_ERROR ? PromptOkRect() : NoRect());
    else if (g_modal != MODAL_NONE) g_modal = MODAL_NONE, g_arm_state = -1;
    else SelectTab(TAB_OPTIONS);
  }
}

static void PadPointer(int pressed, int held, int dx, int dy) {
  if (dx || dy || (pressed & kUiPadA)) g_ptr.shown = true;
  g_ptr.x += dx, g_ptr.y += dy;
  g_ptr.x = g_ptr.x < 2 ? 2 : g_ptr.x > SCREEN_W - 3 ? SCREEN_W - 3 : g_ptr.x;
  g_ptr.y = g_ptr.y < 2 ? 2 : g_ptr.y > SCREEN_H - 3 ? SCREEN_H - 3 : g_ptr.y;
  if (pressed & kUiPadA) {
    PointerRelease();
    g_ptr.down = true;
    BottomUi_TouchDown(g_ptr.x, g_ptr.y);
  } else if (g_ptr.down && !(held & kUiPadA)) {
    PointerRelease();
  } else if (g_ptr.down && (dx || dy)) {
    BottomUi_TouchMove(g_ptr.x, g_ptr.y);
  }
  if ((pressed & kUiPadB) && Updater_Prompt() == UPD_PROMPT_NONE) {   // closes the window, or back to the map
    PointerRelease();
    if (g_modal != MODAL_NONE) g_modal = MODAL_NONE;
    else SelectTab(TAB_MAP), SaveConfig();
  }
}

void BottomUi_Pad(int pressed, int held) {
  if (!g_start_paused || g_modal == MODAL_REPORT) return;
  const bool dir = held & (kUiPadUp | kUiPadDown | kUiPadLeft | kUiPadRight);
  g_ptr.held_frames = dir ? g_ptr.held_frames + 1 : 0;
  const int step = g_ptr.held_frames > 12 ? 4 : 2;   // slow at first, to aim
  const int dx = (held & kUiPadRight ? step : 0) - (held & kUiPadLeft ? step : 0);
  const int dy = (held & kUiPadDown ? step : 0) - (held & kUiPadUp ? step : 0);
  if (g_pad_unsaved && !pressed && !dir) g_pad_unsaved = false, SaveIfChanged();
  if (!pressed && !dir && !g_ptr.down) return;
  g_dirty = 2;
  if ((pressed & (kUiPadL | kUiPadR)) && Updater_Prompt() == UPD_PROMPT_NONE) {
    PointerRelease();
    PadPage(pressed & kUiPadR ? 1 : -1);
    return;
  }
  // One step a press, more while it is held.
  const int steps = pressed | (g_ptr.held_frames > 20 && g_ptr.held_frames % 7 == 0 ? held & (kUiPadUp | kUiPadDown | kUiPadLeft | kUiPadRight) : 0);
  if (!g_ptr.down && FocusPage()) {
    PadFocus(steps, dy);
  } else if (!PadOnPage() || g_ptr.down) {
    PadPointer(pressed, held, dx, dy);
  } else if (g_tab == TAB_MAP) {
    PadMap(pressed, dx, dy);
  } else if (g_tab == TAB_OPTIONS) {
    PadMenu(steps);
  } else if (g_tab == TAB_STATES) {
    PadStates(steps);
  } else if (pressed & kUiPadB) {
    SelectTab(TAB_MAP);
    SaveConfig();
  } else {
    PadSamus(steps);
  }
}

static void DrawPointer(Surface s) {
  if (!g_start_paused || !g_ptr.shown || PadOnPage() || FocusPage() || Updater_Prompt() == UPD_PROMPT_PROGRESS) return;
  static const char *const kArrow[12] = {   // # its edge, o its body
    "#", "##", "#o#", "#oo#", "#ooo#", "#oooo#", "#ooooo#", "#oooooo#", "#oooo####", "#oo#o#", "## #oo#", "    ##",
  };
  for (int y = 0; y < 12; y++)
    for (int x = 0; kArrow[y][x]; x++)
      if (kArrow[y][x] != ' ')
        UiFillRect(s, g_ptr.x + x, g_ptr.y + y, 1, 1, kArrow[y][x] == '#' ? RGB(0, 0, 0) : g_ptr.down ? RGB(255, 181, 0) : RGB(255, 255, 255));
}

int BottomUi_HudHidden(void) {
  if (!g_ui.hud_auto_hide) return 0;
  if (g_ui.hud_auto_hide == 2) return 3;
  return g_tab == TAB_MAP ? 3 : g_tab == TAB_STATUS || GamePage() ? 1 : 0;   // the MAP page has the status half too
}

void BottomUi_Busy(void) {
  // The buffer still holds the last frame of the UI: put the box over it and show it now.
  Surface s = UiDraw_Screen(GFX_BOTTOM);
  const Rect r = { 70, 98, 180, 40 };
  UiFillRect(s, r.x, r.y, r.w, r.h, COL_MODAL_EDGE);
  UiFillRect(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, COL_MODAL);
  UiDrawTextCentered(s, r.x + r.w / 2, r.y + 16, COL_TITLE, Tr(kStrWait));
  UiDraw_Present(GFX_BOTTOM, false);
  gfxFlushBuffers();
  gfxScreenSwapBuffers(GFX_BOTTOM, false);
  UiDraw_Swapped();
  g_dirty = 2;   // the next frame draws the tab again
}

static void DrawBottom(const UiPerf *p) {
  Surface s = UiDraw_Screen(GFX_BOTTOM);
  g_focus_on = g_focus_drawn = false;
  if (g_start_paused) {
    int first;
    const int n = FocusList(&first);
    if (n) g_focus_on = true, g_focus_rect = g_focus_list[*FocusAt(n, first)];
    else g_focus_window = -1;
  }
  bool window = false;   // one that covers the page, but for its edges: black there, and the clock above it
  if (TitlePage() && g_modal == MODAL_NONE) {
    DrawTitlePage(s);
  } else if (GamePage()) {
    UiFillRect(s, 0, 0, SCREEN_W, SCREEN_H, RGB(0, 0, 0));
    window = g_modal != MODAL_NONE && g_modal != MODAL_RESET && g_modal != MODAL_REPORT;
    if (!window) DrawHudBar(s);
    DrawNavButtons(s, g_tab == TAB_MAP ? 0 : MenuTab() ? 2 : 1);
  } else {
    UiFillRect(s, 0, 0, SCREEN_W, SCREEN_H, COL_BG);
    DrawTabBar(s);
  }
  switch (TitlePage() && g_modal == MODAL_NONE ? TAB_COUNT : g_tab) {
  case TAB_MAP:     DrawMap(s, p); break;
  case TAB_STATUS:
    if (SamusPage()) DrawSamus(s);
    else DrawStatus(s);
    break;
  case TAB_STATES:  DrawStates(s); break;
  case TAB_OPTIONS: DrawOptions(s); break;
  case TAB_ACHIEVEMENTS: DrawAchievements(s); break;
#if DEBUG_TOOLS
  case TAB_DEBUG:   DrawDebug(s, p); break;
#endif
  default: break;
  }
  if (window) {
    UiFillRect(s, 0, 0, SCREEN_W, SCREEN_H, RGB(0, 0, 0));
    DrawSystemStatus(s);
  }
  g_drawing_overlay = true;
  switch (g_modal) {
  case MODAL_RESET: DrawResetModal(s); break;
  case MODAL_RA_DETAIL: DrawRaDetail(s); break;
  case MODAL_STATE: DrawStateDetail(s); break;
  case MODAL_NOTES: DrawNotes(s); break;
  case MODAL_ITEMS: DrawItemsModal(s); break;
  case MODAL_CONTROLS: DrawControlsModal(s); break;
  case MODAL_STATUS_HELP: DrawStatusHelpModal(s); break;
  case MODAL_REDUX_HELP: DrawReduxHelpModal(s); break;
  case MODAL_PAD_HELP: DrawPadHelpModal(s); break;
#if DEBUG_TOOLS
  case MODAL_TOOLS: DrawToolsModal(s); break;
  case MODAL_REPORT: DrawReportModal(s); break;
#endif
  default: break;
  }
  DrawUpdatePrompt(s);
  g_drawing_overlay = false;
  if (g_focus_on && !g_focus_drawn) {
    Rect r = g_focus_rect;
    if (g_modal == MODAL_NONE && g_tab == TAB_ACHIEVEMENTS && g_ra_focus >= kRaFocusCards) {   // the card in the list's rows only
      const int y0 = r.y < kRaListY0 ? kRaListY0 : r.y, y1 = r.y + r.h > kRaListY1 ? kRaListY1 : r.y + r.h;
      r.y = y0, r.h = y1 > y0 ? y1 - y0 : 0;
    }
    if (r.h > 2) {
      UiFrameRect(s, r.x - 1, r.y - 1, r.w + 2, r.h + 2, RGB(255, 181, 0));
      UiFrameRect(s, r.x, r.y, r.w, r.h, RGB(255, 181, 0));
    }
  }
  if (g_toast[0]) {
    // On the game-style pages the bottom rows hold the buttons, so it goes inside the frame there.
    const bool map = GamePage() && g_modal == MODAL_NONE;
    const int y = map ? MAP_VIEW_Y1 - 10 : SCREEN_H - 12;
    UiFillRect(s, map ? MAP_X0 : 0, y - 2, map ? MAP_W : SCREEN_W, 12, map || window ? RGB(0, 0, 0) : COL_BG);
    UiDrawText(s, map ? MAP_X0 + 4 : 8, y, 1, COL_WARN, g_toast);
  }
  DrawStandingNotice(s);
  DrawDevFtp(s);
  DrawUnlockNotice(s);
  DrawPointer(s);
}

// Does the tab or window on screen change by itself (game values, markers, live numbers, a
// timeout)? Those are redrawn every REFRESH_FRAMES; the others only when an event marks them.
static bool LiveOk(void);
static bool UiIsLive(void) {
  switch (g_modal) {
  case MODAL_NONE: case MODAL_RESET: case MODAL_RA_DETAIL: case MODAL_NOTES: case MODAL_ITEMS: case MODAL_CONTROLS: case MODAL_STATUS_HELP: case MODAL_REDUX_HELP: case MODAL_PAD_HELP: break;
#if DEBUG_TOOLS
  // The tools window covers the tab: only the scene recorder's frame count moves by itself (the rest changes on a tap).
  case MODAL_TOOLS: return SceneRec_Active() || FtpServer_Running();
  case MODAL_REPORT: return false;   // the game is paused under it
#endif
  default: return true;   // a state's detail (its two-tap confirm times out)
  }
  if (RetroAch_Toast()) return true;
  switch (g_tab) {
  case TAB_STATUS: case TAB_MAP: return true;
#if DEBUG_TOOLS
  case TAB_DEBUG: return true;
#endif
  case TAB_STATES: case TAB_OPTIONS: case TAB_ACHIEVEMENTS: return LiveOk();   // their HUD
  default: return false;
  }
}

// The clock, battery and Wi-Fi bars are drawn on every tab; true when what they show changed.
static bool ChromeChanged(void) {
  static long minute = -1;
  static int wifi = -1, battery = -1, charging = -1;
  const long m = (long)(time(NULL) / 60);
  const int w = osGetWifiStrength();
  if (m == minute && w == wifi && g_battery == battery && g_charging == charging) return false;
  if (minute >= 0 && m == minute)   // not just the clock: say which, in the debug log (it showed every 2 s once)
    Debug_Log("bottom UI: redraw, wifi %d -> %d, battery %d -> %d, charging %d -> %d", wifi, w, battery, g_battery, charging, g_charging);
  minute = m, wifi = w, battery = g_battery, charging = g_charging;
  return true;
}

// The tabs with the HUD show game values that change by themselves (P2.7). With nothing over them they are redrawn
// whole only when one of those values changes (LiveKey), and their clock or blinking mark rewrite only their own
// rectangle (LiveUpdate); otherwise (a window, a notice, the update prompt) every REFRESH_FRAMES as before.
static bool LiveOk(void) {
  return (g_tab == TAB_STATUS || GamePage()) && g_modal == MODAL_NONE && !RetroAch_Toast() &&
         Updater_Prompt() == UPD_PROMPT_NONE;
}

static uint32_t LiveKey(void) {
  uint32_t h = 2166136261u;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
  MIX(g_tab);
  if (SamusPage()) {   // its HUD has its own key (HudBarKey)
    MIX(samus_reserve_health), MIX(samus_max_reserve_health), MIX(reserve_health_mode), MIX(hyper_beam_flag);
    MIX(collected_items), MIX(equipped_items), MIX(collected_beams), MIX(equipped_beams);
    MIX(game_time_hours), MIX(game_time_minutes);
  } else if (g_tab == TAB_STATUS) {
    MIX(samus_health), MIX(samus_max_health), MIX(samus_reserve_health), MIX(samus_max_reserve_health), MIX(reserve_health_mode);
    MIX(samus_missiles), MIX(samus_max_missiles), MIX(samus_super_missiles), MIX(samus_max_super_missiles);
    MIX(samus_power_bombs), MIX(samus_max_power_bombs), MIX(hud_item_index), MIX(g_rtl_hud_marked), MIX(ModernControls_On());
    MIX(collected_items), MIX(equipped_items), MIX(collected_beams), MIX(equipped_beams);
    for (int i = 0; i < 6; i++) MIX(SmMap_HasMapStation(i)), MIX(SmMap_DebugState(i));
    MIX(area_index), MIX(room_index);
#if DEBUG_TOOLS
    MIX(g_cheats.invincible), MIX(g_cheats.max_mode);
#endif
  } else if (g_tab == TAB_MAP) {
    const int area = ShownMapArea();
    int sa = -1, sc = 0, sr = 0;
    MIX(area), MIX(SmMap_SamusCell(&sa, &sc, &sr)), MIX(sa), MIX(sc), MIX(sr);
    MIX((uintptr_t)SmMap_CurrentRoom()), MIX(SmMap_AreaKey(area));
  }
#undef MIX
  return h;
}

// What the map page shows around its view: the area (its name, the item count) and what is known of it. When only
// Samus's square or room changed, the view alone is redrawn and presented (MapViewRedraw), not the whole screen.
// Whether the last whole redraw (DrawBottom, which fills both buffers) drew the plain map page, and with what around
// the view: a view redraw only replaces the view inside such a page. The title's face, a window, a menu or another
// layout on screen (the title to a game, a load, a reset, closing a window...) make the next change a whole redraw.
static bool g_map_page_drawn;
static uint32_t g_map_page_key_drawn;
static uint32_t MapPageKey(void) {
  const int area = ShownMapArea();
  int all[kSmPickupKinds], got[kSmPickupKinds], sum = 0;
  SmMap_PickupCounts(area, all, got);
  for (int k = 0; k < kSmPickupKinds; k++) sum = sum * 31 + got[k];
  uint32_t h = (uint32_t)area * 2654435761u ^ SmMap_AreaKey(area) ^ (uint32_t)sum * 40503u;
#define MIX(v) (h = (h ^ (uint32_t)(v)) * 16777619u)
  MIX(g_map_zoom), MIX(g_show_spoilers), MIX(MAP_X1), MIX(MAP_Y0), MIX(g_ui.hud_side), MIX(g_ui_lang), MIX(g_modal);
  MIX(TitlePage()), MIX(GamePage()), MIX(g_start_paused), MIX(game_state >= 0x08 && game_state <= 0x12);
#undef MIX
  return h;
}

static bool MapPageShown(void) {   // what DrawBottom draws now is the plain map page
  return g_tab == TAB_MAP && GamePage() && !TitlePage() && g_modal == MODAL_NONE && !g_start_paused;
}

static bool MapViewRedrawOk(void) {
#if DEBUG_TOOLS
  if (g_sel_col >= 0) return false;   // the picked room's line sits in the canvas
#endif
  return g_map_page_drawn && MapPageShown() && LiveOk() && !g_toast[0] && !g_map_fade.old && !g_map_fade.asked &&
         !FtpServer_InstallOnly() && MapPageKey() == g_map_page_key_drawn;
}

// A view redraw, one step a frame (at 268 MHz the whole of it took ~10 ms on top of the game's frame): the steps paint
// an off-screen copy of the screen, and the last one copies the canvas into the bottom screen, puts Samus's mark on
// and presents that rectangle only. The marker so follows Samus 3 frames late. 0: none running.
static struct { int step; MapCtx m; } g_map_view;
static uint32_t g_map_off_px[SCREEN_W * SCREEN_H];
static float g_map_view_worst_ms, g_map_step_worst_ms[4];
static int g_map_view_count, g_map_full_count;

static void MapViewStep(const UiPerf *p) {
  const u64 t0 = svcGetSystemTick();
  const Surface off = { g_map_off_px, SCREEN_W, SCREEN_H };
  const int step = g_map_view.step;
  switch (step) {
  case 1: MapPrep(off, p, &g_map_view.m), DrawMapGrid(off, g_scroll_x, g_scroll_y); break;
  case 2: MapPaintCells(off, &g_map_view.m); break;
  case 3: MapPaintOverlays(off, &g_map_view.m); break;
  default: {
    Surface s = UiDraw_Screen(GFX_BOTTOM);
    for (int x = MAP_X0; x < MAP_X1; x++) {   // column-major, origin bottom-left: the canvas's rows are one run a column
      const int i0 = x * SCREEN_H + (SCREEN_H - MAP_VIEW_Y1);
      memcpy(s.px + i0, g_map_off_px + i0, MAP_H * sizeof(uint32_t));
    }
    g_mark.valid = false;
    const MapCtx *m = &g_map_view.m;
    if (m->samus_here) MarkInit(s, MapPxX(m->sc) + MAP_CELL / 2, MapPxY(m->sr) + MAP_CELL / 2, (p->frames / 15) & 1);
    PartAdd((Rect){ MAP_X0, MAP_Y0, MAP_W, MAP_H });
    g_map_view_count++;
    break;
  }
  }
  const float ms = (float)((double)(svcGetSystemTick() - t0) * 1000.0 / SYSCLOCK_ARM11);
  if (ms > g_map_step_worst_ms[step - 1]) g_map_step_worst_ms[step - 1] = ms;
  if (ms > g_map_view_worst_ms) g_map_view_worst_ms = ms;
  g_map_view.step = step == 4 ? 0 : step + 1;
}

void BottomUi_TakeMapTimes(float *view_worst_ms, float parts_ms[4], int *views, int *fulls) {
  *view_worst_ms = g_map_view_worst_ms, *views = g_map_view_count, *fulls = g_map_full_count;
  for (int i = 0; i < 4; i++) parts_ms[i] = g_map_step_worst_ms[i], g_map_step_worst_ms[i] = 0;
  g_map_view_worst_ms = 0, g_map_view_count = g_map_full_count = 0;
}

static void PartAdd(Rect r) {
  if (g_part) {
    const int x1 = g_part_rect.x + g_part_rect.w > r.x + r.w ? g_part_rect.x + g_part_rect.w : r.x + r.w;
    const int y1 = g_part_rect.y + g_part_rect.h > r.y + r.h ? g_part_rect.y + g_part_rect.h : r.y + r.h;
    if (r.x > g_part_rect.x) r.x = g_part_rect.x;
    if (r.y > g_part_rect.y) r.y = g_part_rect.y;
    r.w = x1 - r.x, r.h = y1 - r.y;
  }
  g_part_rect = r;
  g_part = 2;
  UiDraw_BottomDrawn();
}

// The low-energy blink and its start or end: the tab buttons alone. The unlock notice sits over them: they wait for it.
static void TabBlinkUpdate(void) {
  if (GamePage()) return;   // its HUD blinks instead (HudBarKey)
  const int warn = TabWarn();
  if (warn == g_tab_warn_drawn && (!warn || TabBright() == g_tab_bright_drawn)) return;
  if (RetroAch_Toast()) return;
  PartAdd(DrawTabButtons(UiDraw_Screen(GFX_BOTTOM), NULL));
}

static void LiveUpdate(const UiPerf *p) {
  // The install-only FTP strip covers the bottom rows: a partial redraw would paint over it.
  if (FtpServer_InstallOnly()) return;
  Surface s = UiDraw_ScreenPeek(GFX_BOTTOM);   // what it draws goes through PartAdd
  if (TitlePage()) {   // only the eyes change
    if (g_modal == MODAL_NONE && g_face && g_face->ok && BlinkStep() != g_blink_drawn) {
      g_blink_drawn = BlinkStep();
      for (int row = 13; row <= 14; row++)
        for (int col = 17; col <= 19; col++) DrawFaceTile(s, row, col, g_blink_drawn);
      PartAdd((Rect){ kTitleX + 17 * 8, kTitleY + (13 - kTitleRow0) * 8, 24, 16 });
    }
    return;
  }
  if (g_tab == TAB_STATUS && !SamusPage() && GameTimeKey() != g_time_drawn) {
    DrawStatusTime(s);
    PartAdd(kStatusTimeRect);
  } else if (GamePage()) {   // the HUD and the mark or cursor on different frames: a part is one rectangle
    if (HudBarKey() != g_hud_bar_key) {
      DrawHudBar(s);
      PartAdd(SideHud() ? (Rect){ kSideX, 0, kSideW, 212 } : (Rect){ 0, 0, SCREEN_W, kHudBarH });
    } else if (g_tab == TAB_STATUS) {
      if (g_eq_cursor.valid && !g_part && GlowStep(p->frames) != g_eq_cursor.step) {
        EqCursorSet(s, GlowStep(p->frames));
        PartAdd(g_eq_cursor.r);
      }
    } else if (g_tab == TAB_MAP && g_mark.valid && !g_part && (bool)((p->frames / 15) & 1) != g_mark.on) {
      MarkSet(s, !g_mark.on);
      PartAdd(g_mark.r);
    }
  }
}

bool BottomUi_PresentRect(Rect *r) {
  if (!g_present_part) return false;
  *r = g_present_rect;
  return true;
}

bool BottomUi_Frame(const UiPerf *p) {
  const u64 now = osGetTime();
  if (g_equip_hold.active) {   // a long press on STATUS: its bar moves, and when full the switch is asked for
    if (g_tab != TAB_STATUS || g_modal != MODAL_NONE) {
      g_equip_hold.active = false;
    } else if (!g_equip_hold.fired && now - g_equip_hold.t0 >= kEquipHoldMs) {
      g_equip_hold.fired = true;
      const uint16_t m = g_equip_hold.beam ? kSmBeams[g_equip_hold.index].mask : kSmItems[g_equip_hold.index].mask;
      ReportGameplay(g_equip_hold.beam ? Equip_RequestToggle(0, m) : Equip_RequestToggle(m, 0));
    }
    g_dirty = 2;
  }
  {   // Options changed away from the touch screen (SELECT's missile kind with the modern controls, the
      // game's CONTROLS row): saved once the game is out of gameplay, so the SD card is not written mid-run.
    const SavedOptions o = CurrentOptions();
    if (game_state != 0x08 && memcmp(&o, &g_saved_options, sizeof(o)) != 0) SaveConfig();
  }
  g_ui_frames = p->frames;
  static bool doors_found;
  if (!doors_found && !SmMap_ScanDoorsStep()) doors_found = true, g_dirty = 2;
  {   // entering another room brings the map back to Samus
    static uint16_t seen_room;
    if (Cheats_InGameplay() && room_ptr != seen_room) {
      seen_room = room_ptr;
      if (!g_map_follow || !g_map_centre) MapBackToSamus(), g_dirty = 2;
    }
  }
  const char *why = NULL;   // what asked for a redraw this frame, for the debug log
  {
    static const char *notice_seen;
    static int permille_seen = -2;
    static char line_seen[64];
    static bool dev_ftp_seen;
    char line[64];
    int permille;
    const char *notice = NoticeLine(line, sizeof(line), &permille);
    const bool dev_ftp = FtpServer_InstallOnly();
    // Redrawn when the line (a percent, a second) or the bar's pixel moves.
    if (notice != notice_seen || dev_ftp != dev_ftp_seen || permille / 10 != permille_seen / 10 ||
        (notice && strcmp(line, line_seen) != 0)) {
      notice_seen = notice;
      permille_seen = permille;
      snprintf(line_seen, sizeof(line_seen), "%s", notice ? line : "");
      dev_ftp_seen = dev_ftp;
      g_dirty = 2;
      why = "standing notice changed";
    }
  }
  if (g_map_fade.old && g_tab == TAB_MAP && g_modal == MODAL_NONE && p->frames - g_map_fade.drawn >= kMapFadeStep) g_dirty = 2;
  if (g_toast[0] && now > g_toast_until) {
    g_toast[0] = 0;
    g_dirty = 2;
    why = "toast ended";
  }
  static uint32_t ra_seen;
  if (RetroAch_Version() != ra_seen) {
    ra_seen = RetroAch_Version();
    g_dirty = 2;
    why = "RetroAchievements changed";
  }
  static uint32_t updater_seen;
  if (Updater_Version() != updater_seen) {
    updater_seen = Updater_Version();
    g_dirty = 2;
    why = "updater changed";
  }
  if (g_tap_flash_pending && now - g_tap_ms >= TAP_FLASH_MS) {
    g_tap_flash_pending = false;
    g_dirty = 2;
    why = "tap flash ended";
  }
  // The bottom screen costs ~15 ms to redraw and present on an Old 3DS, so it is redrawn only
  // when something it shows has changed: on a tab or window whose content moves by itself every
  // REFRESH_FRAMES, elsewhere when the clock, battery or Wi-Fi bars change.
  if (UiIsLive()) {
    if (LiveOk()) {
      const uint32_t key = LiveKey();
      if (key != g_live_key && g_dirty < 2 && MapViewRedrawOk()) g_map_view.step = 1, g_live_key = key;
      else if (key != g_live_key) g_live_key = key, g_dirty = 2, why = "tab values changed";
    } else if (p->frames - g_last_redraw >= REFRESH_FRAMES) {
      g_last_redraw = p->frames;
      g_dirty = 2;
    }
  }
  if (ChromeChanged()) g_dirty = 2, why = "clock, wifi or battery changed";
  const bool notice = RetroAch_Toast() != NULL;   // the unlock notice times out on its own
  static bool notice_seen;
#if DEBUG_TOOLS
  static bool perf_seen;   // the perf recorder stops by itself when its buffer is full: the tools window shows it
  if (Debug_PerfRecording() != perf_seen) {
    perf_seen = !perf_seen;
    g_dirty = 2;
  }
#endif
  if (notice != notice_seen) {
    notice_seen = notice;
    g_dirty = 2;
    why = "unlock notice";
  }
  // The battery moves far slower than anything else here, and the two PTM calls cost 2-3 ms on an
  // Old 3DS (the perf CSV: ui_ms 2-3 with no present, every 120 frames, enough to overrun the frame):
  // every 20 s.
  if (g_ptmu && p->frames % 1200 == 0) {
    PTMU_GetBatteryLevel(&g_battery);
    PTMU_GetBatteryChargeState(&g_charging);
    if (g_battery > 5) g_battery = 5;
  }
  if (why && !UiIsLive() && g_dirty == 2) Debug_Log("bottom UI: redraw, %s", why);   // not the live tabs: they redraw every 15 frames
  g_present_part = false;
  // A change needs two frames (the screen is double buffered): the first draws it, the second
  // only presents the same picture to the other buffer.
  if (g_map_view.step && (g_dirty == 2 || !MapViewRedrawOk())) {   // something else redraws the page: it carries the view
    g_map_view.step = 0;
    g_dirty = 2;
  }
  if (g_map_view.step) MapViewStep(p);
  if (g_dirty == 2) {
    DrawBottom(p), g_live_key = LiveOk() ? LiveKey() : 0;
    g_map_page_drawn = MapPageShown() && !g_toast[0];
    if (g_map_page_drawn) g_map_page_key_drawn = MapPageKey(), g_map_full_count++;
  }
  if (LiveOk()) LiveUpdate(p);
  TabBlinkUpdate();
  if (g_dirty > 0) {
    g_dirty--;
    if (g_part) g_part--;   // a full present carries the part too
    return true;
  }
  if (g_part > 0) {
    g_part--;
    g_present_part = true;
    g_present_rect = g_part_rect;
    return true;
  }
  return false;
}

// The overlay's box: 2 px around the text, as wide as its longest line (6 px a character,
// the last one 5), five lines 10 px apart. `box` is its colour: opaque black on the CPU
// path (it sits in the black margin), see-through black on the GPU path (it may sit over
// the game with WIDE).
enum { kOverlayMaxW = 60, kOverlayH = 51 };

static void DrawTopToastCpu(void);

// The corner of the surface the overlay sits in: 1 top-left, 2 top-right, 3 bottom-left, 4 bottom-right.
static int OverlayX(Surface s, int corner, int w) { return corner == 2 || corner == 4 ? s.w - w : 0; }
static int OverlayY(Surface s, int corner, int h) { return corner >= 3 ? s.h - h : 0; }

static void DrawOverlay(Surface s, int corner, const UiPerf *p, uint32_t box) {
  char line[5][12];
  snprintf(line[0], sizeof(line[0]), "%.1f", p->game_fps);
  snprintf(line[1], sizeof(line[1]), "L%.1f", p->logic_ms);
  snprintf(line[2], sizeof(line[2]), "D%.1f", p->draw_ms);
  snprintf(line[3], sizeof(line[3]), "A%.1f", p->audio_ms);
  snprintf(line[4], sizeof(line[4]), "S%.1f", p->fps);
  int chars = 0;
  for (int i = 0; i < 5; i++) {
    const int n = (int)strlen(line[i]);
    if (n > chars) chars = n;
  }
  int w = chars * 6 + 3;
  if (w > kOverlayMaxW) w = kOverlayMaxW;
  const int x0 = OverlayX(s, corner, w), y0 = OverlayY(s, corner, kOverlayH);
  UiFillRect(s, x0, y0, w, kOverlayH, box);
  const uint32_t col[5] = { FpsColor(p->game_fps), COL_TEXT, COL_TEXT, COL_TEXT, COL_DIM };
  for (int i = 0; i < 5; i++) UiDrawText(s, x0 + 2, y0 + 2 + i * 10, 1, col[i], line[i]);
}

void BottomUi_DrawTopOverlay(const UiPerf *p) {
  DrawTopToastCpu();
  // The game is centred (274 or 256 px wide on a 400 px screen); the overlay sits in a margin,
  // which the game never redraws, at the corner chosen in OPTIONS. Where it was is cleared for
  // two frames after a change: the top screen is double buffered.
  static int clear_frames, drawn_corner, clear_corner;
  Surface s = UiDraw_Screen(GFX_TOP);
  const int corner = g_ui.fps_overlay;
  if (corner != drawn_corner) {
    if (drawn_corner) clear_corner = drawn_corner, clear_frames = 2;
    drawn_corner = corner;
  }
  if (clear_frames > 0) {
    clear_frames--;
    UiFillRect(s, OverlayX(s, clear_corner, kOverlayMaxW), OverlayY(s, clear_corner, kOverlayH), kOverlayMaxW, kOverlayH,
               RGB(0, 0, 0));
  }
  if (!corner) return;
  // The box shrinks with the numbers: clear what a wider one left in this buffer.
  UiFillRect(s, OverlayX(s, corner, kOverlayMaxW), OverlayY(s, corner, kOverlayH), kOverlayMaxW, kOverlayH, RGB(0, 0, 0));
  DrawOverlay(s, corner, p, RGB(0, 0, 0));
}

// The achievement notice on the top screen, CPU path: drawn over the frame; once gone, the
// margins it covered are cleared for both buffers (the game redraws its own columns).
static void DrawTopToastCpu(void) {
  static int clear_frames;
  Surface s = UiDraw_Screen(GFX_TOP);
  const RaAchievement *a = RetroAch_Toast();
  if (a && RetroAch_NotifyTop()) {
    DrawNoticeBox(s, 50, 4, a);
    clear_frames = 2;
  } else if (clear_frames > 0) {
    clear_frames--;
    const int game_x0 = g_ui.pixel_perfect ? 72 : 63;
    UiFillRect(s, 50, 4, game_x0 - 50, 36, RGB(0, 0, 0));
    UiFillRect(s, 400 - game_x0, 4, game_x0 - 50, 36, RGB(0, 0, 0));
  }
}

bool BottomUi_DrawTopToastInto(uint32_t *px) {
  const RaAchievement *a = RetroAch_Toast();
  if (!a || !RetroAch_NotifyTop()) return false;
  Surface s = { px, 512, 64 };
  DrawNoticeBox(s, 0, 0, a);
  return true;
}

// The game held by START: PAUSED in the game's letters with a dark edge, as in Super Metroid DS.
static void DrawPausePrompt(Surface s, int *w, int *h) {
  // Its last corner is what dims the picture (GpuPpu3ds_SetPromptPause).
  UiFillRect(s, kTopPromptW - 8, kTopPromptH - 8, 8, 8, 0x00000090u);
  const char *t = GameTextOr(Tr(kStrPaused), "PAUSED");
  const int x = 4;
  *w = GameTextWidth(t) + 8, *h = 24;
  for (int dy = -1; dy <= 1; dy++)
    for (int dx = -1; dx <= 1; dx++) DrawGameText(s, x + dx, 4 + dy, 2, RGB(82, 81, 82), t);
  DrawGameText(s, x, 4, 2, RGB(255, 255, 255), t);
}

// The intro's skip hint and choice (intro_skip.h) at the bottom of the top screen: a translucent box in
// the texture's top-left corner, its size in *w x *h.
bool BottomUi_DrawTopPromptInto(uint32_t *px, int *w, int *h) {
  const IntroSkipShown shown = IntroSkip_Shown();
  if (shown == kIntroSkipHidden && !g_start_paused) return false;
  Surface s = { px, kTopPromptW, kTopPromptH };
  UiFillRect(s, 0, 0, kTopPromptW, kTopPromptH, 0);
  if (g_start_paused) {
    DrawPausePrompt(s, w, h);
    return true;
  }
  const uint32_t fill = 0x000000C0u;   // black, alpha 0xC0 (RGBA8: alpha is the low byte)
  if (shown == kIntroSkipHint) {
    const char *t = Tr(kStrIntroSkipHint);
    *w = UiTextWidth(t, 1) + 10, *h = 13;
    UiFillRect(s, 0, 0, *w, *h, fill);
    UiDrawText(s, 5, 3, 1, COL_DIM, t);
    return true;
  }
  // The choice: Ceres (nothing of the game missed) or Zebes (Ceres missed, said in its colour).
  enum { kW = 392, kX = 8, kChars = 62 };
  *w = kW;
  int y = 6;
  UiFillRect(s, 0, 0, kW, kTopPromptH, fill);
  UiDrawText(s, kX, y, 1, COL_TITLE, Tr(kStrIntroSkipTitle));
  y += 13;
  static const struct { UiStr name, note; uint32_t note_col; } kRows[2] = {
    { kStrIntroSkipCeres, kStrIntroSkipCeresNote, COL_DIM }, { kStrIntroSkipZebes, kStrIntroSkipZebesNote, COL_WARN },
  };
  for (int i = 0; i < 2; i++) {
    const bool on = IntroSkip_Cursor() == i;
    UiDrawText(s, kX, y, 1, on ? COL_GOOD : COL_TEXT, on ? ">" : " ");
    UiDrawText(s, kX + 10, y, 1, on ? COL_GOOD : COL_TEXT, Tr(kRows[i].name));
    y += 10;
    y += DrawWrapped(s, kX + 10, y, kChars, 2, kRows[i].note_col, Tr(kRows[i].note)) * 10 + 4;
  }
  UiDrawText(s, kX, y + 2, 1, COL_DIM, Tr(kStrIntroSkipKeys));
  *h = y + 14;
  UiFrameRect(s, 0, 0, kW, *h, COL_BOX_EDGE);
  return true;
}

bool BottomUi_DrawOverlayInto(uint32_t *px, int w, int h, const UiPerf *p) {
  if (!g_ui.fps_overlay) return false;
  Surface s = { px, w, h };
  UiFillRect(s, 0, 0, w, h, 0);   // transparent around the box
  DrawOverlay(s, g_ui.fps_overlay, p, 0x00000090u);  // black, alpha 0x90 (RGBA8: alpha is the low byte)
  return true;
}

// The game's OPTION MODE picked a language (game_text_screens.c): saved as if tapped here.
static void OnGameLanguage(void) {
  SaveConfig();
  g_dirty = 2;
}

// The game's CONTROLLER SETTING MODE -> CLASSIC / MODERN row (sm_rtl.h, RtlControlsMenu); saved by BottomUi_Frame.
static bool ControlsMenuModern(void) { return ModernControls_On(); }
static void ControlsMenuSetModern(bool on) {
  SetControls(on);
  g_dirty = 2;
}
// The game's CONTROLLER SETTING MODE, MODERN's rows (game_text_screens.c ControllerList): a face button
// (or for a weapon ZL / ZR, which the game asks for through `trigger`) pressed on a row that can change
// goes to the table. Row 6 (POWER BOMB) is the missile's button.
static bool ControlsMenuAssign(int row, int face) {
  if (face >= kFaceButtons && row < 5) return false;
  switch (row) {
  case 0: ModernControls_SetButton(kModernJump, (ModernFace)face); return true;
  case 1: ModernControls_SetButton(kModernRun, (ModernFace)face); return true;
  case 2: ModernControls_SetButton(kModernShoot, (ModernFace)face); return true;
  case 3: ModernControls_SetButton(kModernMorph, (ModernFace)face); return true;
  case 5: case 6: return AssignWeapon(kModernMissile, (ModernFace)face);
  case 7: return AssignWeapon(kModernGrapple, (ModernFace)face);
  case 8: return AssignWeapon(kModernXray, (ModernFace)face);
  default: return false;
  }
}
static int ControlsMenuTrigger(void) { return g_is_new3ds ? ModernControls_TriggerPressed() : -1; }
static const RtlControlsMenu kControlsMenu = { ControlsMenuModern, ControlsMenuSetModern, ControlsMenuAssign, ControlsMenuTrigger };

// ---- Init -------------------------------------------------------------------

bool BottomUi_Init(const UiRomInfo *rom) {
  g_rom_info = *rom;
  SmMap_Init();
  SmWarp_Init();
  APT_CheckNew3DS(&g_is_new3ds);
#if OLD3DS_BUILD
  g_is_new3ds = false;   // the Old 3DS build: no ZL / ZR rows or hints, no 804 MHz, on any console
#endif
  g_ui.new3ds_speedup = g_is_new3ds;   // always the fast mode where there is one (an old config.ini's choice is ignored)
  UiLang_Set(UiLang_FromSystem());   // until config.ini says otherwise
  LoadConfig();
  g_saved_options = CurrentOptions();
  g_ui_lang_on_change = OnGameLanguage;
  g_rtl_controls_menu = &kControlsMenu;
  GameSettings_Init();   // the game's own settings are the player's (#70)
  if (g_is_new3ds) osSetSpeedupEnable(true);
  g_ptmu = R_SUCCEEDED(ptmuInit());
  if (g_ptmu) {
    PTMU_GetBatteryLevel(&g_battery);
    PTMU_GetBatteryChargeState(&g_charging);
  }
  if (g_tab == TAB_STATES) RefreshSlots();
  g_dirty = 2;
  return UiDraw_Init();
}

void BottomUi_StatesChanged(void) {
  RefreshSlots();
  g_dirty = 2;
}

#if DEBUG_TOOLS
bool BottomUi_DebugLogWanted(void) { return g_debug_log != 0; }
bool BottomUi_DebugLogDirect(void) { return g_debug_log_direct != 0; }
bool BottomUi_DebugFtpWanted(void) { return g_debug_ftp != 0; }
#endif

void BottomUi_Exit(void) {
  const SavedOptions o = CurrentOptions();
  if (memcmp(&o, &g_saved_options, sizeof(o)) != 0) SaveConfig();
  if (g_ptmu) ptmuExit();
  osSetSpeedupEnable(false);
}
