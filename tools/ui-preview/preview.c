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

static void Tap(int x, int y) {
  BottomUi_TouchDown(x, y);
  BottomUi_TouchUp();
}

static void Drag(int x0, int y0, int x1, int y1) {
  BottomUi_TouchDown(x0, y0);
  BottomUi_TouchMove(x1, y1);
  BottomUi_TouchUp();
}

// Tab x positions: 4 + slot * 34, slots in drawing order (DEBUG last, when built).
enum { kMap = 0, kStatus = 1, kStates = 2, kAchievements = 3, kOptions = 4, kDebug = 5 };
static int g_shown_tab = kStatus;   // where it starts without a config.ini
static void TapTab(int slot) {
  if (slot == g_shown_tab) return;
  if (g_shown_tab == kMap || g_shown_tab == kStatus) Tap(261, 224);   // no tab bar there: MENU opens the OPTIONS tab, which has it
  Tap(4 + slot * 34 + 15, 12);
  g_shown_tab = slot;
}
// The MAP page: a double tap switches the zoom around the point; the arrow right of a name of up to 8 letters.
static void MapZoom(int x, int y) { Tap(x, y), Tap(x, y); }
static void MapNextArea(void) { Tap(200, 34); }

// The OPTIONS list (OptLayout in bottom_ui.c) scrolled to its top or its end by a drag, and a point in
// each cell there.
static void OptTop(void) {   // two drags too: the list is longer than one drag
  for (int i = 0; i < 2; i++) BottomUi_TouchDown(160, 40), BottomUi_TouchMove(160, 239), BottomUi_TouchUp();
}
static void OptEnd(void) {   // the list ends at y 204: two drags reach its end
  for (int i = 0; i < 2; i++) BottomUi_TouchDown(160, 200), BottomUi_TouchMove(160, 30), BottomUi_TouchUp();
}
// SCREEN and PLAY where they were before the SOUND group (#67): the list scrolled 86 px from its top (the
// drag starts on HUD, not on a bar).
static void OptScreen(void) { OptTop(), BottomUi_TouchDown(160, 200), BottomUi_TouchMove(160, 114), BottomUi_TouchUp(); }
enum { kOptLanguageX = 20, kOptSpoilersX = 95, kOptGeneralY = 55 };   // at the top
enum { kOptAudioX = 40, kOptSoundY = 110, kOptSound2Y = 144 };          // at the top: AUDIO | VOLUME, MUSIC | EFFECTS
enum { kOptVolumeBarX = 166, kOptMusicBarX = 14, kOptSfxBarX = 166, kOptSliderW = 101 };   // a bar's 0 %, its length
// the rest from OptScreen()
enum { kOptDisplayX = 20, kOptViewX = 95, kOptHudX = 200, kOptScreenY = 105 };
enum { kOptFpsX = 20, kOptFramesX = 95, kOptScreen2Y = 140 };
enum { kOptControlsX = 40, kOptHelpX = 140, kOptAutoBombX = 200, kOptPlayY = 192 };
enum { kOptChargeX = 200, kOptReduxHelpX = 290, kOptChargeEndY = 50 };   // at the end: REDUX (beside AUTO SPACE JUMP) and its "?"
enum { kOptUpdateX = 20, kOptChannelX = 95, kOptUpdatesX = 170, kOptNotesX = 245, kOptUpdatesY = 100, kOptResetY = 152 };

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

  TapTab(kMap);
  Shot("map");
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
  Tap(160, 222);                     // CLOSE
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
  Tap(160, 220);                     // close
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
    Tap(160, 220);                     // CLOSE
    TapTab(kOptions);
    OptTop();
    Tap(kOptSpoilersX, kOptGeneralY);  // SPOILERS: on
    Shot("options, spoilers on");
    TapTab(kStatus);
    Shot("status, spoilers on");
    TapTab(kMap);
    Shot("map, Brinstar 2X, spoilers on");
    Tap(30, 204);
    Tap(150, 56 + 2 * 13 + 5);         // the Norfair row
    Shot("items window, spoilers on, Norfair picked");
    Tap(160, 220);
    g_now += 1000;
    MapZoom(160, 120);                 // back to 1X
    TapTab(kOptions);
    OptTop();
    Tap(kOptSpoilersX, kOptGeneralY);  // SPOILERS: off again
  }
  {   // The CONTROLS window: both schemes, a row waiting for its button, then changed (P4.18).
    TapTab(kOptions);
    OptScreen();
    Tap(kOptHelpX, kOptPlayY);         // the "?" beside CONTROLS
    Shot("controls window");
    Tap(150 + 80 + 5, 30 + 5);         // the other tab
    Shot("controls window, the other scheme");
    Tap(40, 54 + 12 * 2 + 5);          // the RUN row
    Shot("controls window, modern: RUN row waiting for its button");
    BottomUi_ButtonCaptured(1);        // Y (pad bit 1): run on Y, morph on B, X-ray and grapple follow
    Shot("controls window, modern: RUN on Y");
    Tap(40, 54 + 12 * 7 + 5);          // the MISSILE row
    BottomUi_ButtonCaptured(13);       // ZR (pad bit 13, New 3DS): the missile alone on ZR (P4.21)
    Shot("controls window, modern: MISSILE on ZR");
    Tap(40, 54 + 12 * 9 + 5);          // the X-RAY row
    BottomUi_ButtonCaptured(8);        // A, jump's button: refused, with a toast
    Shot("controls window, modern: X-RAY on jump refused");
    Tap(80 + 5, 30 + 5);               // RESET
    Tap(150 + 5, 30 + 5);              // the original's tab
    Shot("controls window, original");
    Tap(160 + 80, 214 + 5);            // CLOSE
  }
  TapTab(kStates);
  Shot("states");
  BottomUi_TouchDown(150, 160);      // drag the list up by 90 px
  BottomUi_TouchMove(150, 70);
  BottomUi_TouchUp();
  Shot("states, scrolled");
  Tap(150, 46 + 5);                  // the card at the top: its detail window
  Shot("state detail window");
  Tap(62 + 3 * 30 + 5, 172 + 5);     // a mark
  Tap(12 + 2 * 76 + 5, 198 + 5);     // DELETE: armed
  Shot("state detail window, delete armed");
  Tap(12 + 3 * 76 + 5, 198 + 5);     // CLOSE
  BottomUi_Busy();
  Shot("states, please wait (a save or a dump in progress)");
  extern bool g_preview_ra_toast;
  TapTab(kAchievements);
  Shot("achievements");
  BottomUi_TouchDown(150, 220);      // drag the list up by 60 px
  for (int y = 216; y >= 160; y -= 8) BottomUi_TouchMove(150, y);
  BottomUi_TouchUp();
  Shot("achievements, list dragged");
  BottomUi_TouchDown(312, 237);      // the scrollbar's bottom end
  BottomUi_TouchUp();
  Shot("achievements, scrollbar to the end");
  Tap(150, 130);                     // a card: its detail window
  Shot("achievements, detail window");
  Tap(160, 220);                     // close
  BottomUi_TouchDown(312, 106);      // back to the top
  BottomUi_TouchUp();
  Tap(150, 106 + 2 * 34 + 10);       // the third card (missable, long title)
  Shot("achievements, detail of a locked one");
  Tap(160, 220);
  Tap(150, 106 + 10);                // the first card (unlocked): its date
  Shot("achievements, detail of an unlocked one");
  Tap(160, 220);
  g_preview_ra_toast = true;
  Shot("achievements, unlock notice");
  g_preview_ra_toast = false;
  Tap(100, 70 + 5);                  // NOTICE: top
  Tap(100 + 154, 70 + 5);            // SOUND: off
  Tap(230, 95);                      // ORDER: next
  Shot("achievements, settings changed");
  TapTab(kOptions);
  OptTop();
  Shot("options, the top: general and sound");
  OptScreen();
  Tap(kOptDisplayX, kOptScreenY);    // DISPLAY -> PIXEL PERFECT
  Shot("options");
  Tap(kOptAutoBombX, kOptPlayY);     // AUTO BOMB JUMP: OFF
  BottomUi_TouchDown(160, 200), BottomUi_TouchMove(160, 140), BottomUi_TouchUp();   // dragged 60 px up
  Shot("options, scrolled 60 px: auto bomb jump off, its description");
  OptEnd();
  Tap(kOptChargeX, kOptChargeEndY);  // REDUX, the PLAY group's last cell now: ON
  Shot("options, the end: redux on, its description");
  Tap(kOptChargeX, kOptChargeEndY);  // and back
  Tap(kOptReduxHelpX, kOptChargeEndY);   // "?" beside REDUX: the window, each tab
  for (int t = 0; t < 4; t++) {
    char what[48];
    Tap(14 + t * 74 + 35, 46 + 8);
    snprintf(what, sizeof(what), "redux window, tab %d, English", t + 1);
    Shot(what);
  }
  Tap(160, 222);                     // CLOSE
  OptScreen();
  Tap(kOptAutoBombX, kOptPlayY);
  Tap(kOptHelpX, kOptPlayY);         // "?" beside CONTROLS: the window
  Shot("controls window, English");
  Tap(260, 220);                     // CLOSE
  BottomUi_TouchDown(312, 203), BottomUi_TouchUp();   // the bar's bottom: the end of the list
  Shot("options, the end (the bar)");
  Tap(160, kOptResetY);              // RESET GAME
  Shot("options, reset window");
  Tap(216, 148);                     // cancel
  // The updater: its cell in every state, and the prompts over the tab.
  extern UpdState g_preview_upd_state;
  extern UpdPrompt g_preview_upd_prompt;
  extern int g_preview_upd_progress;
  extern bool g_preview_upd_kept;
  extern const char *g_preview_upd_message;
  // The half buttons: a tap changes each.
  // The sound's bars (#67): dragged along, then the sound switched off (the bars dimmed).
  OptTop();
  BottomUi_TouchDown(kOptVolumeBarX + kOptSliderW / 2, kOptSoundY), BottomUi_TouchMove(kOptVolumeBarX + kOptSliderW * 3 / 4, kOptSoundY), BottomUi_TouchUp();
  BottomUi_TouchDown(kOptMusicBarX + kOptSliderW / 4, kOptSound2Y), BottomUi_TouchUp();
  Shot("options, sound: volume 300 %, music 50 %, effects 100 %");
  if (g_ui.volume != 300 || g_ui.music_volume != 50 || g_ui.sfx_volume != 100) {
    fprintf(stderr, "sound bars: volume %d music %d effects %d\n", g_ui.volume, g_ui.music_volume, g_ui.sfx_volume);
    return 1;
  }
  Tap(kOptAudioX, kOptSoundY);       // AUDIO: sound off
  Shot("options, sound off: the bars dimmed");
  g_ui.volume = 200, g_ui.music_volume = 100;
  OptScreen();
  Tap(kOptFpsX, kOptScreen2Y);       // FPS: top-left
  Tap(kOptFpsX, kOptScreen2Y);       // top-right
  Tap(kOptFramesX, kOptScreen2Y);    // FRAMES: LOCK 30
  Tap(kOptViewX, kOptScreenY);       // VIEW: WIDE
  Shot("options, half buttons changed (FPS corner, LOCK 30, WIDE)");
  Tap(kOptFramesX, kOptScreen2Y);    // FRAMES: NO SKIP (the toast)
  Shot("options, NO SKIP toast");
  Tap(kOptFramesX, kOptScreen2Y);    // FRAMES: AUTO again
  Tap(kOptFpsX, kOptScreen2Y), Tap(kOptFpsX, kOptScreen2Y), Tap(kOptFpsX, kOptScreen2Y);   // FPS back to NO
  Tap(kOptViewX, kOptScreenY);       // VIEW: back
  OptTop();
  Tap(kOptAudioX, kOptSoundY);       // AUDIO: sound on
  OptEnd();
  Tap(kOptChannelX, kOptUpdatesY);   // CHANNEL: + BETAS
  Shot("options, the end: CHANNEL tapped");
  Tap(kOptChannelX, kOptUpdatesY);   // CHANNEL: back
  Tap(kOptNotesX, kOptUpdatesY);     // WHAT'S NEW before any check
  Shot("what's new, nothing yet");
  Tap(160, 220);                     // CLOSE
  Tap(kOptUpdatesX, kOptUpdatesY);   // UPDATES: check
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
  Tap(160, 220);                     // CLOSE: the prompt comes back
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
  // Every other language: the player-facing tabs and the reset window. LANGUAGE is the
  // last option cell (left column, fourth row) and cycles.
  for (int lang = 1; lang < UiLang_Count(); lang++) {
    TapTab(kOptions);
    OptTop();
    Tap(kOptLanguageX, kOptGeneralY);   // LANGUAGE
    if (g_ui_lang != lang) { fprintf(stderr, "LANGUAGE did not cycle\n"); return 1; }
    char what[64];
    snprintf(what, sizeof(what), "options, the top: general and sound, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    OptScreen();
    Tap(kOptControlsX, kOptPlayY);   // CONTROLS: MODERN in one language, CLASSIC in the next
    // The game marks the missile kind each frame of gameplay (modern_controls.c); here by hand.
    g_rtl_hud_marked = ModernControls_On() ? 1 << kSmHudMissiles : 0;
    Tap(kOptFramesX, kOptScreen2Y), Tap(kOptFramesX, kOptScreen2Y);   // FRAMES: LOCK 30, then NO SKIP: its toast
    snprintf(what, sizeof(what), "options, frame skip off toast, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(kOptFramesX, kOptScreen2Y);  // FRAMES: AUTO again
    OptEnd();
    snprintf(what, sizeof(what), "options, the end, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(kOptReduxHelpX, kOptChargeEndY);   // "?" beside REDUX: the window, each tab
    for (int t = 0; t < 4; t++) {
      Tap(14 + t * 74 + 35, 46 + 8);
      snprintf(what, sizeof(what), "redux window, tab %d, %s", t + 1, UiLang_Name(g_ui_lang));
      Shot(what);
    }
    Tap(160, 222);                   // CLOSE
    Tap(160, kOptResetY);            // RESET GAME
    snprintf(what, sizeof(what), "options, reset window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(216, 148);                   // cancel
    OptScreen();
    Tap(kOptHelpX, kOptPlayY);      // "?" beside CONTROLS: the window, both tabs
    snprintf(what, sizeof(what), "controls window, scheme in use, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(ModernControls_On() ? 150 + 5 : 230 + 5, 30 + 5);
    snprintf(what, sizeof(what), "controls window, other tab, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(260, 220);                   // CLOSE
    TapTab(kStatus);
    snprintf(what, sizeof(what), "status, %s, %s controls", UiLang_Name(g_ui_lang), ModernControls_On() ? "modern" : "classic");
    Shot(what);
#if DEBUG_TOOLS
    Tap(270, 204);                   // CHEATS, and "?" beside ITEMS: its help
    Tap(299, 104);
    snprintf(what, sizeof(what), "cheats page help window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(160, 222);                   // CLOSE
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
    Tap(150, 106 + 2 * 34 + 10);
    snprintf(what, sizeof(what), "achievements, detail window, %s", UiLang_Name(g_ui_lang));
    Shot(what);
    Tap(160, 220);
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
