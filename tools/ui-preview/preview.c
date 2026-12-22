#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "3ds.h"
#include "build_config.h"
#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/variables.h"
#include "bottom_ui.h"
#include "ui_draw.h"
#include "updater.h"
#include "states_store.h"
#include <sys/stat.h>
#include "ui_lang.h"
#include "cheats.h"
#include "intro_skip.h"
#include "modern_controls.h"
#include "debug_tools.h"
#include "src/sm_cpu_infra.h"
#include "sm_map.h"
static uint8_t fb[2][400 * 240 * 4];
static u64 g_now = 100000;   // advanced between shots so tap flashes and toasts expire
void gfxFlushBuffers(void) {}
void gfxScreenSwapBuffers(gfxScreen_t screen, bool hasStereo) { (void)screen, (void)hasStereo; }
u8 *gfxGetFramebuffer(gfxScreen_t s, gfx3dSide_t side, u16 *w, u16 *h) { if (w) *w = 240; if (h) *h = s == GFX_TOP ? 400 : 320; return fb[s]; }
u64 osGetTime(void) { return g_now; }
u64 svcGetSystemTick(void) { return 0; }
void gspWaitForVBlank(void) {}
size_t linearSpaceFree(void) { return 20 * 1024 * 1024; }
int APT_CheckNew3DS(bool *o) { *o = true; return 0; }
void osSetSpeedupEnable(bool e) {}
Result ptmuInit(void) { return 0; }
void ptmuExit(void) {}
Result PTMU_GetBatteryLevel(u8 *out) { *out = 3; return 0; }
Result PTMU_GetBatteryChargeState(u8 *out) { *out = 1; return 0; }
u8 osGetWifiStrength(void) { return 2; }
void NORETURN Die(const char *e) { exit(1); }
void Warning(const char *e) {}
static bool g_gameplay;   // what SmWide_Gameplay says (the low-energy blink only runs in gameplay)
bool SmWide_Gameplay(void) { return g_gameplay; }

static void Dump(const char *name) {
  FILE *f = fopen(name, "wb");
  fprintf(f, "P6\n320 240\n255\n");
  for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) {
    const uint8_t *p = &((const uint8_t *)UiDraw_Screen(GFX_BOTTOM).px)[(x * 240 + (239 - y)) * 4];   // A,B,G,R
    fputc(p[3], f); fputc(p[2], f); fputc(p[1], f);
  }
  fclose(f);
}

static UiPerf perf = { .fps = 60, .game_fps = 60, .frame_ms = 13.7f, .logic_ms = 9.8f, .draw_ms = 2.8f, .audio_ms = 4.7f,
                       .audio_part_ms = {0, 0.1f, 4.6f, 0.1f}, .frames = 1234, .is_new3ds = true };
static int g_shot;

// Lets tap flashes expire, draws both buffers and writes shotNN.ppm.
static void Shot(const char *what) {
  g_now += 1000;
  perf.frames += 16;
  BottomUi_Frame(&perf);
  BottomUi_Frame(&perf);
  char name[64];
  snprintf(name, sizeof(name), "shot%02d.ppm", g_shot++);
  Dump(name);
  printf("%s: %s\n", name, what);
}

// The bottom screen after some frames of the incremental path (map view redraws, parts) against a whole redraw of
// the same state: a view redraw over a page of another kind (the title's face, a window) leaves the rest of it there.
static int g_incr_bad;
static void CheckIncremental(const char *what) {
  static uint32_t incr[320 * 240];
  for (int i = 0; i < 8; i++) BottomUi_Frame(&perf);
  memcpy(incr, UiDraw_Screen(GFX_BOTTOM).px, sizeof(incr));
  BottomUi_StatesChanged();   // a whole redraw
  BottomUi_Frame(&perf), BottomUi_Frame(&perf);
  const bool same = !memcmp(incr, UiDraw_Screen(GFX_BOTTOM).px, sizeof(incr));
  printf("incremental, %s: %s\n", what, same ? "same as a whole redraw" : "DIFFERENT FROM a whole redraw");
  if (!same) {
    char name[64];
    snprintf(name, sizeof(name), "incr-bad-%02d.ppm", g_incr_bad++);
    memcpy(UiDraw_Screen(GFX_BOTTOM).px, incr, sizeof(incr));
    Dump(name);
  }
}

static void Tap(int x, int y) {
  BottomUi_TouchDown(x, y);
  BottomUi_TouchUp();
}

static void Drag(int x0, int y0, int x1, int y1) {
  BottomUi_TouchDown(x0, y0);
  BottomUi_TouchMove(x1, y1);
  BottomUi_TouchUp();
}

// The tabs. MAP, SAMUS (STATUS) and MENU (OPTIONS) are the buttons at the bottom; the save states and the achievements are
// rows of the menu and DEBUG is on its frame. Only DEBUG has the old tab bar, its icons at 4 + slot * 34 in this order.
enum { kMap = 0, kStatus = 1, kStates = 2, kAchievements = 3, kOptions = 4, kDebug = 5 };
enum { kMenuStatesRow = 0, kMenuControls, kMenuPlay, kMenuScreen, kMenuSound, kMenuAchievementsRow, kMenuItems, kMenuGeneral };
static int g_shown_tab = kStatus;   // where it starts without a config.ini
static void MenuRow(int row) { Tap(160, 43 + row * 19 + 9); }
static void TapTab(int slot) {
  if (slot == g_shown_tab) return;
  if (g_shown_tab == kDebug) {
    Tap(4 + slot * 34 + 15, 12);
  } else {
    Tap(slot == kMap ? 59 : slot == kStatus ? 160 : 261, 224);
    if (slot == kStates) MenuRow(kMenuStatesRow);
    if (slot == kAchievements) MenuRow(kMenuAchievementsRow);
    if (slot == kDebug) Tap(270, 204);
  }
  g_shown_tab = slot;
}
// The MAP page: a double tap switches the zoom around the point; the arrow right of a name of up to 8 letters.
static void MapZoom(int x, int y) { Tap(x, y), Tap(x, y); }
static void MapNextArea(void) { Tap(200, 34); }

// A page of the menu, and the settings in it by row (kPages in bottom_ui.c).
static void OptPage(int row) {
  TapTab(kOptions);
  Tap(261, 224);   // MENU: back to the list
  MenuRow(row);
}
static int OptRowY(int row) { return 43 + row * 16 + 7; }
static void OptRow(int row) { Tap(40, OptRowY(row)); }
enum { kOptScheme = 0, kOptButtons, kOptAutoBomb };                                  // CONTROLS
enum { kOptChargePull = 0, kOptHeavy, kOptRedux, kOptReduxList };                    // PLAY
enum { kOptDisplay = 0, kOptView, kOptSpread, kOptHud, kOptFps, kOptFrames };        // SCREEN
enum { kOptAudio = 0, kOptVolume, kOptMusic, kOptSfx };                              // SOUND
enum { kOptLanguage = 0, kOptSpoilers, kOptUpdate, kOptChannel, kOptUpdates, kOptNotes, kOptReset };   // GENERAL
enum { kOptBarX = 150, kOptBarW = 112 };                                             // a slider's bar

int main(int argc, char **argv) {
  if (!SnesInit(argv[1])) { fprintf(stderr, "cannot load %s\n", argv[1]); return 1; }
  UiRomInfo rom = { "Super Metroid (Japan, USA).sfc", "da957f0d63d14cb441d215462904c4fa8519c613", false,
                    "v0.1.1-dev.30.4+abcdef0" };
  // A plausible mid-game state: Landing Site, some Crateria explored.
  game_state = 8; area_index = 0; room_index = 0x1A; room_ptr = 0x91F8;
  samus_x_pos = 700; samus_y_pos = 300;
  samus_health = 247; samus_max_health = 499; samus_reserve_health = 160; samus_max_reserve_health = 300; reserve_health_mode = 1;
  samus_missiles = 45; samus_max_missiles = 75; samus_super_missiles = 5; samus_max_super_missiles = 10; samus_power_bombs = 0; samus_max_power_bombs = 10;
  collected_items = 0x0001 | 0x0004 | 0x1000 | 0x0100 | 0x4000 | 0x8000; equipped_items = 0x0001 | 0x0004 | 0x1000 | 0x4000;
  collected_beams = 0x1000 | 0x0002; equipped_beams = 0x1000;
  game_time_hours = 3; game_time_minutes = 27; game_time_seconds = 9;
  hud_item_index = 2;   // the super missiles selected with SELECT
  boss_bits_for_area[1] = 3; boss_bits_for_area[0] = 1;
  map_station_byte_array[1] = 1;
  int n; const SmRoom *rooms = SmMap_Rooms(&n);
  for (int i = 0; i < n; i++) {
    if (rooms[i].area != 0 || rooms[i].x < 14) continue;
    for (int j = 0; j < rooms[i].h; j++) for (int k = 0; k < rooms[i].w; k++) {
      int col = rooms[i].x + k, row = rooms[i].y + 1 + j, idx = (col >= 32 ? 1024 : 0) + row * 32 + (col & 31);
      map_tiles_explored[idx >> 3] |= 0x80 >> (idx & 7);
    }
  }
  // Fourteen states with different marks, areas and times, a screenshot on every other one.
  mkdir("saves", 0777);
  static uint16_t shot[kStateShotW * kStateShotH];
  FILE *fshot = fopen("state_shot.bin", "rb");
  if (fshot && fread(shot, 2, kStateShotW * kStateShotH, fshot) == (size_t)(kStateShotW * kStateShotH)) {
    fclose(fshot);
  } else {
    if (fshot) fclose(fshot);
    for (int i = 0; i < kStateShotH; i++)
      for (int j = 0; j < kStateShotW; j++) shot[i * kStateShotW + j] = (uint16_t)((j * 31 / kStateShotW) << 11 | (i * 63 / kStateShotH) << 5 | 12);
  }
  for (int i = 0; i < 14; i++) {
    StateInfo si = { .id = i, .has_info = i != 5, .saved_at = 1759400000 + i * 7200 + (i % 3) * 86400, .area = (unsigned)(i % 6),
                     .room = 0x10 + i * 3, .health = 99 + i * 20, .max_health = 299, .reserve = i % 2 ? 50 : 0, .missiles = 5 + i,
                     .max_missiles = 45, .supers = i % 4, .max_supers = 10, .pbs = i % 3, .max_pbs = 10, .hours = (unsigned)i / 2,
                     .minutes = (unsigned)(i * 7) % 60, .mark = i % kStateMarks };
    snprintf(si.version, sizeof(si.version), "v0.2.3-dev.%d+abc1234", i);
    char name[32];
    snprintf(name, sizeof(name), "saves/save%d.sav", i);
    FILE *f = fopen(name, "wb");
    if (f) fclose(f);
    if (si.has_info) States_WriteInfo(&si);
    if (i % 2 == 0) States_WriteShot(i, shot);
  }
  BottomUi_Init(&rom);
  while (SmMap_ScanDoorsStep()) {}   // the console looks at a room a frame

  {   // before a game (the title): Samus's face and MENU, which opens the menu; its B comes back
    const uint16 state = game_state;
    game_state = 1;
    Shot("title: Samus's face, MENU");
    perf.frames = (perf.frames / 240 + 1) * 240 + 10 - 16;   // the eyes shut (BlinkStep)
    Shot("title: Samus's face, blinking");
    Tap(261, 224);
    Shot("title: MENU opened (BACK only, no HUD)");
    Tap(261, 224);
    Shot("title: BACK, Samus's face again");
    game_state = state;
  }
  TapTab(kMap);
  Shot("map");
  {   // Samus a square on: the map's view is redrawn in steps (MapViewStep), which must end as a whole redraw would
    static uint32_t stepped[320 * 240];
    samus_x_pos += 0x100;
    for (int i = 0; i < 6; i++) BottomUi_Frame(&perf);
    memcpy(stepped, UiDraw_Screen(GFX_BOTTOM).px, sizeof(stepped));
    TapTab(kMap);
    g_now += 1000;
    BottomUi_Frame(&perf), BottomUi_Frame(&perf);
    const bool same = !memcmp(stepped, UiDraw_Screen(GFX_BOTTOM).px, sizeof(stepped));
    float view_ms, parts[4];
    int views, fulls;
    BottomUi_TakeMapTimes(&view_ms, parts, &views, &fulls);
    printf("map view redrawn in steps (%d stepped, %d whole): %s the whole redraw\n", views, fulls, same ? "same as" : "DIFFERENT FROM");
    if (!same) Dump("map-view-stepped.ppm");
    samus_x_pos -= 0x100;
    TapTab(kMap);
    g_now += 1000;
  }
#if DEBUG_TOOLS
  Tap(184, 76);                      // pick a map cell
  Shot("map, a room picked");
  g_now += 1000;
  Tap(128, 116);                     // a room whose box overlaps its neighbours (92FD)
  Shot("map, a room that is not a rectangle picked");
#endif
  g_now += 1000;
  MapZoom(160, 90);
  Shot("map, zoom 2X");
  Drag(200, 100, 140, 80);           // scroll
  Shot("map, zoom 2X dragged");
  Tap(302, 120);                     // the arrow at the right edge
  Shot("map, zoom 2X, scrolled with the arrow");
  MapZoom(100, 150);                 // back to 1X
  g_ui.hud_side = true;              // OPTIONS -> HUD LAYOUT: the energy and the weapons in a column on the right
  Shot("map, HUD on the right side");
  Tap(280, 96);                      // the column's second weapon row
  Shot("map, HUD on the right side, a weapon tapped");
  {   // every weapon lit in turn: the square icons' boxes as wide as the missile's, their pictures untouched
    static const char *const kNames[] = { "missile", "super missile", "power bomb", "grapple", "X-ray" };
    const uint16 old = hud_item_index;
    for (int k = 1; k <= 5; k++) {
      char what[64];
      hud_item_index = (uint16)k;
      g_rtl_hud_select.item = -1;   // not the tap just above
      snprintf(what, sizeof(what), "map, HUD on the right side, %s lit", kNames[k - 1]);
      Shot(what);
    }
    hud_item_index = old;
  }
  BottomUi_SetStartPaused(true);     // START, then SELECT: the area's items, over the whole screen
  BottomUi_Pad(kUiPadSelect, kUiPadSelect);
  Shot("map, HUD on the right side, START + SELECT: items window");
  BottomUi_Pad(kUiPadB, kUiPadB);
  BottomUi_SetStartPaused(false);
  g_ui.hud_side = false;
  TapTab(kStatus);
  Shot("samus");
  {   // the low-energy blink of the tab buttons (P1.10)
    const uint16 health = samus_health;
    g_gameplay = true;
    samus_health = 25;
    Shot("status, energy 25: HUD, bright");
    perf.frames += 8;
    Shot("status, energy 25: HUD, dim");
    samus_health = 50;
    perf.frames += 8;
    Shot("status, energy 50: HUD, bright");
    samus_health = health;
    g_gameplay = false;
    Shot("status, energy back: tabs as usual");
  }
#if DEBUG_TOOLS
  Tap(270, 204);                     // CHEATS: the old page
  Shot("cheats page");
  Tap(299, 104);                     // "?" beside ITEMS: its help
  Shot("cheats page help window, English");
  Tap(160, 216);                     // CLOSE
  Tap(260, 55);                      // GOD
  Tap(290, 55);                      // MAX
  Tap(287 + 10, 139 + 5);            // FN on: item and beam taps edit
  Tap(8 + 1 * 77 + 5, 111 + 5);      // GRAV on
  Tap(8 + 4 * 61 + 5, 165 + 5);      // PLASMA on
  Tap(8 + 0 * 51 + 5, 191 + 5);      // Crateria: station
  Tap(8 + 2 * 51 + 5, 191 + 5);      // Norfair: station
  Tap(8 + 2 * 51 + 5, 191 + 5);      // Norfair: explored
  Shot("status after debug taps (FN, GOD, MAX, GRAV, PLASMA, CRA station, NOR explored)");
  Tap(287 + 10, 139 + 5);            // FN off
  Tap(4 + kStatus * 34 + 15, 12);    // its own icon: the SAMUS page again
  TapTab(kMap);
  MapNextArea(), MapNextArea();      // Norfair
  Shot("map, Norfair all explored");
  MapZoom(160, 120);
  Shot("map, Norfair zoom 2X");
  MapZoom(160, 120);                 // back to 1X
  Tap(120, 34), Tap(120, 34);        // the other arrow: Crateria again
  TapTab(kDebug);
  Shot("debug");
  Tap(160, 210);
  Shot("debug tools window");
  Tap(16 + 5, 44 + 5);               // SCREEN DUMP: asks what is wrong first
  Shot("report window (screen dump)");
  Tap(164 + 5, 182 + 5);             // CANCEL
  Shot("after cancel: nothing written, back to the debug tab");
  Tap(160, 210);
  Tap(16 + 5, 44 + 4 * 29 + 5);      // PLANE TINT: planes
  Shot("debug tools window, plane tint: planes");
  Tap(16 + 5, 44 + 4 * 29 + 5);
  Shot("debug tools window, plane tint: draw order");
  Tap(16 + 5, 44 + 4 * 29 + 5);
  Shot("debug tools window, plane tint: stereo depth");
  Tap(16 + 5, 44 + 4 * 29 + 5);   // back to off
  Tap(16 + 140 - 16, 44 + 2 * 29 + 13);   // SCENE REC: start
  Tap(16 + 140 - 16, 44 + 2 * 29 + 13);   // and stop: the report window, with RESUME and the cross
  Shot("report window (stopping a scene recording)");
  Tap(236 + 5, 182 + 5);             // the cross: discard
  Tap(160, 216);                     // close
#endif
  {   // Items: some of Brinstar's taken (the map's dots, the items window), SPOILERS off then on.
    static const int kTaken[] = { 13, 14, 15, 17, 23, 26, 38 };
    for (unsigned i = 0; i < sizeof(kTaken) / sizeof(kTaken[0]); i++) item_bit_array[kTaken[i] >> 3] |= 1 << (kTaken[i] & 7);
    TapTab(kMap);
    MapNextArea();                     // Brinstar
    MapZoom(160, 120);
    Shot("map, Brinstar 2X: item dots, big = still there, small = taken");
    Tap(30, 204);                      // the items count
    Shot("items window, spoilers off");
    Tap(160, 216);                     // CLOSE
    OptPage(kMenuGeneral);
    OptRow(kOptSpoilers);              // SPOILERS: on
    Shot("options, spoilers on");
    TapTab(kStatus);
    Shot("status, spoilers on");
    TapTab(kMap);
    Shot("map, Brinstar 2X, spoilers on");
    BottomUi_SetStartPaused(true);     // X: the next area, Maridia, not visited: all of it, as a map station shows it
    BottomUi_Pad(kUiPadX, kUiPadX);
    BottomUi_Pad(kUiPadX, kUiPadX);
    Shot("map, an area not visited, spoilers on: all of it");
    BottomUi_Pad(kUiPadY, kUiPadY);
    BottomUi_Pad(kUiPadY, kUiPadY);
    BottomUi_SetStartPaused(false);
    Tap(30, 204);
    Tap(150, 45 + 2 * 13 + 5);         // the Norfair row
    Shot("items window, spoilers on, Norfair picked");
    Tap(160, 220);
    g_now += 1000;
    MapZoom(160, 120);                 // back to 1X
    OptPage(kMenuGeneral);
    OptRow(kOptSpoilers);              // SPOILERS: off again
  }
  {   // The CONTROLS window: both schemes, a row waiting for its button, then changed (P4.18).
    OptPage(kMenuControls);
    OptRow(kOptButtons);               // CHANGE BUTTONS
    Shot("controls window");
    Tap(150, 38);                     // the other tab
    Shot("controls window, the other scheme");
    Tap(40, 50 + 12 * 2 + 5);          // the RUN row
    Shot("controls window, modern: RUN row waiting for its button");
    BottomUi_ButtonCaptured(1);        // Y (pad bit 1): run on Y, morph on B, X-ray and grapple follow
    Shot("controls window, modern: RUN on Y");
    Tap(40, 50 + 12 * 7 + 5);          // the MISSILE row
    BottomUi_ButtonCaptured(13);       // ZR (pad bit 13, New 3DS): the missile alone on ZR (P4.21)
    Shot("controls window, modern: MISSILE on ZR");
    Tap(40, 50 + 12 * 9 + 5);          // the X-RAY row
    BottomUi_ButtonCaptured(8);        // A, jump's button: refused, with a toast
    Shot("controls window, modern: X-RAY on jump refused");
    Tap(250, 38);                      // RESET
    Tap(50, 38);                       // the original's tab
    Shot("controls window, original");
    Tap(160, 216);                     // CLOSE
  }
  TapTab(kStates);
  Shot("states");
  BottomUi_TouchDown(150, 160);      // drag the list up by 90 px
  BottomUi_TouchMove(150, 70);
  BottomUi_TouchUp();
  Shot("states, scrolled");
  Tap(150, 60 + 5);                  // the card at the top: its detail window
  Shot("state detail window");
  Tap(62 + 3 * 30 + 5, 166 + 5);     // a mark
  Tap(13 + 2 * 75 + 5, 194 + 5);     // DELETE: armed
  Shot("state detail window, delete armed");
  Tap(13 + 3 * 75 + 5, 194 + 5);     // CLOSE
  BottomUi_Busy();
  Shot("states, please wait (a save or a dump in progress)");
  extern bool g_preview_ra_toast;
  TapTab(kAchievements);
  Shot("achievements");
  BottomUi_TouchDown(150, 190);      // drag the list up by 60 px
  for (int y = 186; y >= 130; y -= 8) BottomUi_TouchMove(150, y);
  BottomUi_TouchUp();
  Shot("achievements, list dragged");
  BottomUi_TouchDown(305, 197);      // the scrollbar's bottom end
  BottomUi_TouchUp();
  Shot("achievements, scrollbar to the end");
  Tap(150, 130);                     // a card: its detail window
  Shot("achievements, detail window");
  Tap(160, 216);                     // close
  BottomUi_TouchDown(305, 108);      // back to the top
  BottomUi_TouchUp();
  Tap(150, 108 + 2 * 34 + 10);       // the third card (missable, long title)
  Shot("achievements, detail of a locked one");
  Tap(160, 220);
  Tap(150, 108 + 10);                // the first card (unlocked): its date
  Shot("achievements, detail of an unlocked one");
  Tap(160, 220);
  g_preview_ra_toast = true;
  Shot("achievements, unlock notice");
  g_preview_ra_toast = false;
  Tap(80, 72 + 5);                   // NOTICE: top
  Tap(80 + 150, 72 + 5);             // SOUND: off
  Tap(230, 97);                      // ORDER: next
  Shot("achievements, settings changed");
  TapTab(kOptions);
  Shot("menu");
  MenuRow(kMenuItems);
  Shot("menu, items window");
  Tap(160, 216);                     // CLOSE
  OptPage(kMenuScreen);
  OptRow(kOptDisplay);               // DISPLAY -> PIXEL PERFECT
  Shot("options, screen: display changed");
  Tap(212, 34);                      // the arrow right of the name: SOUND
  Shot("options, sound");
  OptPage(kMenuControls);
  OptRow(kOptAutoBomb);              // AUTO BOMB JUMP: OFF
  Shot("options, controls: auto bomb jump off, its description");
  OptRow(kOptAutoBomb);
  OptPage(kMenuPlay);
  OptRow(kOptRedux);
  Shot("options, play: redux on, its description");
  OptRow(kOptRedux);
  OptRow(kOptReduxList);             // the window, each tab
  for (int t = 0; t < 4; t++) {
    char what[48];
    Tap(14 + t * 74 + 35, 34 + 8);
    snprintf(what, sizeof(what), "redux window, tab %d, English", t + 1);
    Shot(what);
  }
  Tap(160, 216);                     // CLOSE
  OptPage(kMenuGeneral);
  OptRow(kOptReset);                 // RESET GAME
  Shot("options, reset window");
  Tap(216, 148);                     // cancel
  // The updater: its cell in every state, and the prompts over the tab.
  extern UpdState g_preview_upd_state;
  extern UpdPrompt g_preview_upd_prompt;
  extern int g_preview_upd_progress;
  extern bool g_preview_upd_kept;
  extern const char *g_preview_upd_message;
  // The sound's bars (#67): dragged along, then the sound switched off (the bars dimmed).
  OptPage(kMenuSound);
  BottomUi_TouchDown(kOptBarX + kOptBarW / 2, OptRowY(kOptVolume)), BottomUi_TouchMove(kOptBarX + kOptBarW * 3 / 4, OptRowY(kOptVolume)), BottomUi_TouchUp();
  BottomUi_TouchDown(kOptBarX + kOptBarW / 4, OptRowY(kOptMusic)), BottomUi_TouchUp();
  OptRow(kOptSfx);                   // on its name: only picked
  Shot("options, sound: volume 300 %, music 50 %, effects 100 %");
  if (g_ui.volume != 300 || g_ui.music_volume != 50 || g_ui.sfx_volume != 100) {
    fprintf(stderr, "sound bars: volume %d music %d effects %d\n", g_ui.volume, g_ui.music_volume, g_ui.sfx_volume);
    return 1;
  }
  OptRow(kOptAudio);                 // AUDIO: sound off
  Shot("options, sound off: the bars dimmed");
  OptRow(kOptAudio);
  g_ui.volume = 200, g_ui.music_volume = 100;
  OptPage(kMenuScreen);
  OptRow(kOptFps), OptRow(kOptFps);  // FPS: top-left, top-right
  OptRow(kOptFrames);                // FRAMES: LOCK 30
  OptRow(kOptView);                  // VIEW: WIDE
  Shot("options, screen: FPS corner, LOCK 30, WIDE");
  OptRow(kOptFrames);                // FRAMES: NO SKIP (the toast)
  Shot("options, NO SKIP toast");
  OptRow(kOptFrames);                // FRAMES: AUTO again
  OptRow(kOptFps), OptRow(kOptFps), OptRow(kOptFps);   // FPS back to NO
  OptRow(kOptView);                  // VIEW: back
  OptPage(kMenuGeneral);
  OptRow(kOptChannel);               // CHANNEL: + BETAS
  Shot("options, general: CHANNEL tapped");
  OptRow(kOptChannel);               // CHANNEL: back
  OptRow(kOptNotes);                 // WHAT'S NEW before any check
  Shot("what's new, nothing yet");
  Tap(160, 216);                     // CLOSE
  OptRow(kOptUpdates);               // UPDATES: check
  if (g_preview_upd_state != UPD_CHECKING) { fprintf(stderr, "UPDATES did not start a check\n"); return 1; }
  Shot("options, checking for updates");
  g_preview_upd_state = UPD_UP_TO_DATE;
  Shot("options, up to date");
  g_preview_upd_state = UPD_AVAILABLE;
  g_preview_upd_prompt = UPD_PROMPT_ASK_INSTALL;
  Shot("update prompt: install?");
  Tap(160, 176);                     // WHAT'S NEW, from the prompt
  Shot("what's new, from the prompt");
  BottomUi_TouchDown(160, 120), BottomUi_TouchMove(160, 60), BottomUi_TouchUp();   // drag: scroll
  Shot("what's new, scrolled");
  Tap(160, 216);                     // CLOSE: the prompt comes back
  Shot("update prompt: install? again");
  g_preview_upd_prompt = UPD_PROMPT_PROGRESS;
  g_preview_upd_state = UPD_DOWNLOADING;
  g_preview_upd_progress = 40;
  Shot("update prompt: installing");
  g_preview_upd_prompt = UPD_PROMPT_ASK_RESTART;
  g_preview_upd_state = UPD_INSTALLED;
  Shot("update prompt: restart?");
  g_preview_upd_prompt = UPD_PROMPT_ERROR;
  g_preview_upd_state = UPD_ERROR;
  g_preview_upd_message = "AM FINISH OW 0xC8A04402";
  g_preview_upd_kept = true;
  Shot("update prompt: failed");
  Tap(160, 148);                     // OK
  Shot("options, update error");
  g_preview_upd_state = UPD_IDLE;
  // Every other language: the player-facing tabs and the reset window. LANGUAGE cycles.
  for (int lang = 1; lang < UiLang_Count(); lang++) {
    OptPage(kMenuGeneral);
    OptRow(kOptLanguage);
    if (g_ui_lang != lang) { fprintf(stderr, "LANGUAGE did not cycle\n"); return 1; }
    char what[64];
    snprintf(what, sizeof(what), "options, general, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptRow(kOptReset);               // RESET GAME
    snprintf(what, sizeof(what), "options, reset window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(216, 148);                   // cancel
    Tap(261, 224);
    snprintf(what, sizeof(what), "menu, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptPage(kMenuSound);
    snprintf(what, sizeof(what), "options, sound, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptPage(kMenuScreen);
    snprintf(what, sizeof(what), "options, screen, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptRow(kOptFrames), OptRow(kOptFrames);   // FRAMES: LOCK 30, then NO SKIP: its toast
    snprintf(what, sizeof(what), "options, frame skip off toast, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptRow(kOptFrames);              // FRAMES: AUTO again
    OptPage(kMenuPlay);
    snprintf(what, sizeof(what), "options, play, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptRow(kOptReduxList);           // the window, each tab
    for (int t = 0; t < 4; t++) {
      Tap(14 + t * 74 + 35, 34 + 8);
      snprintf(what, sizeof(what), "redux window, tab %d, %s", t + 1, UiLang_Name(g_ui_lang));
      Shot(what);
    }
    Tap(160, 216);                   // CLOSE
    OptPage(kMenuControls);
    OptRow(kOptScheme);              // CONTROLS: MODERN in one language, CLASSIC in the next
    // The game marks the missile kind each frame of gameplay (modern_controls.c); here by hand.
    g_rtl_hud_marked = ModernControls_On() ? 1 << kSmHudMissiles : 0;
    snprintf(what, sizeof(what), "options, controls, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptRow(kOptButtons);             // the window, both tabs
    snprintf(what, sizeof(what), "controls window, scheme in use, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(ModernControls_On() ? 50 : 150, 38);
    snprintf(what, sizeof(what), "controls window, other tab, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(160, 216);                   // CLOSE
    TapTab(kStatus);
    snprintf(what, sizeof(what), "status, %s, %s controls", UiLang_Name(g_ui_lang), ModernControls_On() ? "modern" : "classic");
    Shot(what);
#if DEBUG_TOOLS
    Tap(270, 204);                   // CHEATS, and "?" beside ITEMS: its help
    Tap(299, 104);
    snprintf(what, sizeof(what), "cheats page help window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(160, 216);                   // CLOSE
    Tap(4 + kStatus * 34 + 15, 12);  // its own icon: the SAMUS page again
#endif
    TapTab(kStates);
    snprintf(what, sizeof(what), "states, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    TapTab(kMap);
    snprintf(what, sizeof(what), "map, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    TapTab(kAchievements);
    g_preview_ra_toast = true;
    snprintf(what, sizeof(what), "achievements, unlock notice, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    g_preview_ra_toast = false;
    Tap(150, 108 + 2 * 34 + 10);
    snprintf(what, sizeof(what), "achievements, detail window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(160, 220);
  }
  {   // the transitions into and out of the map page, each followed by Samus moving a square (a view redraw)
    const uint16 state = game_state;
    const uint16 x0 = samus_x_pos;
#define MOVE() (samus_x_pos ^= 0x100)
    UiLang_Set(0), game_state = 8, TapTab(kMap);
    CheckIncremental("map, at rest");
    MOVE(), CheckIncremental("map, Samus a square on");
    game_state = 1, CheckIncremental("game to title (reset)");
    game_state = state, MOVE(), CheckIncremental("title to game");
    game_state = 1, CheckIncremental("title again");
    game_state = 0x06, CheckIncremental("loading a game");
    game_state = state, MOVE(), CheckIncremental("loaded, gameplay");
    game_state = 0x13, MOVE(), CheckIncremental("death");
    game_state = state, MOVE(), CheckIncremental("back from death");
    BottomUi_SetStartPaused(true), MOVE(), CheckIncremental("START pause");
    BottomUi_SetStartPaused(false), MOVE(), CheckIncremental("pause ended");
    BottomUi_SetStartPaused(true), BottomUi_Pad(kUiPadSelect, kUiPadSelect), MOVE(), CheckIncremental("items window");
    BottomUi_Pad(kUiPadB, kUiPadB), BottomUi_SetStartPaused(false), MOVE(), CheckIncremental("items window closed");
    g_ui.hud_side = true, MOVE(), CheckIncremental("HUD to the side");
    g_ui.hud_side = false, MOVE(), CheckIncremental("HUD back at the top");
    UiLang_Set(1), MOVE(), CheckIncremental("another language");
    UiLang_Set(0), MOVE(), CheckIncremental("English again");
    BottomUi_Toast("TEST"), MOVE(), CheckIncremental("a toast");
    g_now += 10000, MOVE(), CheckIncremental("the toast gone");
    MOVE();   // a page change while the view's steps run
    BottomUi_Frame(&perf), BottomUi_Frame(&perf);
    TapTab(kStatus), CheckIncremental("SAMUS mid view redraw");
    TapTab(kMap), MOVE(), CheckIncremental("back to the map");
    BottomUi_MapStationUsed(), MOVE(), CheckIncremental("map station");
    g_now += 10000, MOVE(), CheckIncremental("after the map station");
#undef MOVE
    samus_x_pos = x0, game_state = state;
    BottomUi_StatesChanged();
    printf("incremental checks: %d different\n", g_incr_bad);
  }
  // The intro's skip hint and choice (intro_skip.h) as the top screen shows them, over a grey picture:
  // promptNN.ppm, 400 x 240, in English and in every UI language.
  for (int lang = 0; lang < UiLang_Count(); lang++) {
    UiLang_Set(lang);
    const uint16 saved_state = game_state;
    game_state = 0x1E;
    for (int step = 0; step < 3; step++) {
      IntroSkip_Frame(0);
      if (step) IntroSkip_Frame(step == 1 ? 1 << 3 : 1 << 5);   // START opens the choice, Down picks Zebes
      static uint32_t px[kTopPromptW * kTopPromptH];
      int w = 0, h = 0;
      if (!BottomUi_DrawTopPromptInto(px, &w, &h)) continue;
      char name[64];
      snprintf(name, sizeof(name), "prompt%02d.ppm", lang * 3 + step);
      FILE *f = fopen(name, "wb");
      fprintf(f, "P6\n400 240\n255\n");
      const int x0 = (400 - w) / 2, y0 = 240 - 6 - h;
      for (int y = 0; y < 240; y++) for (int x = 0; x < 400; x++) {
        int c[3] = { 90, 70, 110 };
        if (x >= x0 && x < x0 + w && y >= y0 && y < y0 + h) {
          const uint32_t p = px[(x - x0) * kTopPromptH + (kTopPromptH - 1 - (y - y0))];   // RGBA8
          const int a = p & 0xFF;
          for (int k = 0; k < 3; k++) c[k] = (c[k] * (255 - a) + (int)(p >> (24 - 8 * k) & 0xFF) * a) / 255;
        }
        fputc(c[0], f); fputc(c[1], f); fputc(c[2], f);
      }
      fclose(f);
      printf("%s: intro skip %s, %s\n", name, step ? "choice" : "hint", UiLang_Name(g_ui_lang));
    }
    IntroSkip_Frame(0);
    IntroSkip_Frame(1 << 0);   // B closes it
    game_state = saved_state;
  }
  UiLang_Set(kLangEn);
  // Translations must keep the English conversions (they go through snprintf).
  int bad = 0;
  for (int lang = 0; lang < UiLang_Count(); lang++) {
    for (int id = 0; id < kStrCount; id++) {
      UiLang_Set(kLangEn);
      const char *en = Tr((UiStr)id);
      UiLang_Set(lang);
      const char *t = Tr((UiStr)id), *a = en, *b = t;
      for (;;) {
        a = strchr(a, '%'), b = strchr(b, '%');
        if (!a || !b) break;
        if (a[1] != b[1]) break;
        a += 2, b += 2;
      }
      if (a || b) printf("FORMAT MISMATCH: %s / %s\n", en, t), bad++;
    }
  }
  return bad ? 1 : 0;
}
bool g_debug_flag, g_is_turbo, g_want_dump_memmap_flags, g_new_ppu = true, g_other_image;
struct SpcPlayer *g_spc_player;
int g_got_mismatch_count;
void RtlDrawPpuFrame(uint8 *b, size_t p, uint32 f) {}
void RtlApuLock(void) {}
void RtlApuUnlock(void) {}
void RtlApuQueueLock(void) {}
void RtlApuQueueUnlock(void) {}
int SDL_GetKeyFromName(const char *n) { return 0; }
