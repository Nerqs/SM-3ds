#include "sm_wide.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "src/types.h"
#include "src/variables.h"
#include "src/ida_types.h"
#include "src/sm_cpu_infra.h"
#include "src/sm_rtl.h"
#include "src/funcs.h"
#include "src/enemy_types.h"
#include "src/snes/ppu.h"
#include "src/snes/snes.h"

static int g_margin_x, g_extra_top, g_extra_bottom;
static int g_left, g_right;   // this frame's margins: 2 * g_margin_x in all, leaning off a room edge
static int g_top, g_bottom;   // this frame's extra rows, the same way: g_extra_top + g_extra_bottom in all
static int g_lean_from, g_lean_from_y;   // the leans (-g_left, -g_top) when a door transition started
static bool g_in_door, g_door_scrolling;
static bool g_lean_ok;      // g_left is this room's lean (the sideways slide starts from it)
static uint16 g_lean_room;
enum { kLeanStep = 2 };      // px a frame the lean may slide sideways
static int g_lean_first, g_lean_last;   // the room columns the lean's edges stood at last frame
static int g_lean_slide;     // what is left of the slide: the lean shown minus its target
static int g_door_last_count;
static int g_bg2_dx;          // BG2 shift that keeps the parallax with the leaned view
static bool g_filled;
static bool g_mode7;   // the last frame showed a mode 7 room (Ceres): the plane fills it all
static int g_room[4];        // the room in screen pixels, as drawn (screen shake included)
static int g_room_still[4];  // the same without the shake: what the lean follows

// The X-ray scope is on and set up (it freezes time; the angle is set when its tilemaps are queued).
static bool XrayActive(void) { return (time_is_frozen_flag & 0xff) && xray_angle && CanXrayShowBlocks(); }
// The scope is switching off: the game points its window table at the empty one (0x980001) and
// puts BG2 back, frames before it clears the freeze.
static bool XrayOff(void) { return hdma_ptr_1.addr == 0x0001 && hdma_ptr_1.bank == 0x98; }

// Whether the frame shows the room as it is in the level data. In a door transition only
// while the old room fades out (its level data still loaded, the camera where it was) and
// while the new one fades in (loaded, the camera at its destination); in between the
// level data already belongs to the next room while the old one is on screen. Masking the
// margins during the fades made them go black and come back at once, beside a room that
// fades.
static bool RoomShown(void) {
  switch (game_state) {
  case kGameState_7_MainGameplayFadeIn: case kGameState_8_MainGameplay: case kGameState_12_Pausing:
  case kGameState_18_Unpausing: case kGameState_27_ReserveTanksAuto: case kGameState_42_PlayingDemo:
  case kGameState_32_MadeItToCeresElevator: case kGameState_33_BlackoutFromCeres:   // Ceres escape's end
  case kGameState_9_HitDoorBlock: case kGameState_10_LoadingNextRoom:
  case kGameState_19_SamusNoHealth: case kGameState_20_SamusNoHealth:   // death: the room fading out around Samus
    return true;
  case kGameState_11_LoadingNextRoom:
    switch (door_transition_function | 0x820000) {
    case fnDoorTransitionFunction_WaitForSoundsToFinish: case fnDoorTransitionFunction_FadeOutScreen:
    case fnDoorTransition_FadeInScreenAndFinish:
      return true;
    }
    return false;
  default:
    return false;
  }
}

// A mode 7 room on screen (Ceres). Not irq_enable_mode7 alone: Ceres Ridley's getaway sets
// it for its mode 7 flight and nothing clears it until the room is left, while the room is
// back in mode 1 (issue #17: margins neither filled nor masked after the fight).
static bool Mode7Room(void) { return irq_enable_mode7 && (reg_BGMODE_fake & 7) == 7; }

// Ceres Ridley's room: its mode 7 is the boss flying at Samus, not the room (as it is in the
// elevator shaft), so the view keeps the fight's framing and side masks instead of
// showing the plane's backdrop in the margins for a second.
enum { kRoom_CeresRidley = 0xE0B5 };

// The title's mode 7 scenes (the zooms into the laboratory before the logo, and the picture itself): not a
// room, but a plane the margins can show, with nothing the game keeps up to date there, so they take the
// mode 7 path of a room (no room masks). Mode 7 only: the other pages of the cinematic stay 4:3.
bool SmWide_TitleMode7(void) {
  return game_state == kGameState_1_OpeningCinematic && (reg_BGMODE & 7) == 7;
}

// The game's options menu and the file select (state 2 and 4): a black backdrop and a starfield on BG2 that repeats by
// itself, so the margins show more of it with nothing generated; the text on BG1 is cut to the game's 256 columns
// (GpuPpu_SetLayerClip) or it would repeat there too.
bool SmWide_MenuView(void) {
  return game_state == kGameState_2_GameOptionsMenu || game_state == kGameState_4_FileSelectMenus;
}

// The game over screen: its colours are the backdrop's, a gradient by line, which the GPU renderer draws across the
// margins by itself; nothing to fill or mask there, and its layers cut to the game's 256 columns. The same for the
// death sequence once the room is gone (states 21-25: sprites only, GameState_20_SamusNoHealth_BlackOut), whose white
// flashes are the backdrop's colour.
bool SmWide_GameOverView(void) {
  return game_state >= kGameState_21_SamusNoHealth && game_state <= kGameState_26_GameOverMenu;
}

// The title's picture is in the mode 7 plane (its tile map holds tiles in the first 32x32 cells): the generated art
// goes under it. Not while the animation starts (after the file select's B the plane is empty and black for a while).
bool SmWide_TitleArt(void) {
  if (!SmWide_TitleMode7()) return false;
  const Ppu *ppu = g_snes->ppu;
  int tiles = 0;
  for (int cy = 0; cy < 32; cy++)
    for (int cx = 0; cx < 32; cx++) tiles += (ppu->vram[cy * 128 + cx] & 0xff) != 0;
  return tiles >= 64;
}

static inline int FloorDiv16(int v) { return v >> 4; }   // arithmetic shift: floor

static inline void VramPut(Ppu *ppu, uint16_t adr, uint16_t v) {
  adr &= 0x7fff;
  if (ppu->vram[adr] == v) return;
  ppu->vram[adr] = v;
  if (g_ppu_vram_dirty) g_ppu_vram_dirty[adr >> 3] = 1;
}

// The tilemap words the game's typewriter text wrote in this room (g_rtl_typewriter_vram: the Ceres
// and Zebes escape warnings, #64), as a bit per VRAM word; the fill keeps them.
static uint8_t g_tw_keep[0x8000 / 8];
static uint16_t g_tw_room, g_tw_synced;
static bool g_tw_on;

static void TypewriterSync(void) {
  g_tw_on = g_rtl_typewriter_count && g_rtl_typewriter_room == room_ptr;
  if (g_tw_room != g_rtl_typewriter_room || g_rtl_typewriter_count < g_tw_synced) {
    memset(g_tw_keep, 0, sizeof(g_tw_keep));
    g_tw_room = g_rtl_typewriter_room;
    g_tw_synced = 0;
  }
  for (; g_tw_synced < g_rtl_typewriter_count; g_tw_synced++) {
    const uint16_t adr = g_rtl_typewriter_vram[g_tw_synced] & 0x7fff;
    g_tw_keep[adr >> 3] |= (uint8_t)(1 << (adr & 7));
  }
}

static inline void FillPut(Ppu *ppu, uint16_t adr, uint16_t v) {
  adr &= 0x7fff;
  if (g_tw_on && (g_tw_keep[adr >> 3] & (1 << (adr & 7)))) return;
  VramPut(ppu, adr, v);
}

// One block's four tilemap entries, as UpdateLevelOrBackgroundDataColumn (sm_80.c)
// derives them from a level data word: tile table entry, bit 10 flips X, bit 11 flips Y.
static void PutBlock(Ppu *ppu, uint16_t base, int vx, int vy, uint16_t block) {
  const TileTable *t = &tile_table.tables[block & 0x3ff];
  uint16_t tl = t->top_left, tr = t->top_right, bl = t->bottom_left, br = t->bottom_right;
  switch (block & 0xc00) {
  case 0x400: {   // X flip: left and right swap
    const uint16_t a = tl, b = bl;
    tl = tr ^ 0x4000, tr = a ^ 0x4000, bl = br ^ 0x4000, br = b ^ 0x4000;
    break;
  }
  case 0x800: {   // Y flip: top and bottom swap
    const uint16_t a = tl, b = tr;
    tl = bl ^ 0x8000, tr = br ^ 0x8000, bl = a ^ 0x8000, br = b ^ 0x8000;
    break;
  }
  case 0xc00: {   // both: diagonal swap
    const uint16_t a = tl, b = tr;
    tl = br ^ 0xc000, tr = bl ^ 0xc000, bl = b ^ 0xc000, br = a ^ 0xc000;
    break;
  }
  }
  // 64x32 tilemap: two 32x32 screens; a block is 2x2 tiles.
  const uint16_t adr = base + (vy & 15) * 64 + (vx & 15) * 2 + ((vx & 16) ? 0x400 : 0);
  FillPut(ppu, adr, tl);
  FillPut(ppu, adr + 1, tr);
  FillPut(ppu, adr + 32, bl);
  FillPut(ppu, adr + 33, br);
}

// Fills one BG layer: `data` is its level data (room_width_in_blocks per row), `sc` its
// BGnSC register, `hofs`/`vofs` its scroll and `lx`/`ly` the level position the game
// scrolls it by (layerN_x_pos / y_pos).
// `all_columns`: write the game's own columns too (the view is not where the game keeps
// them).
// `hofs`/`vofs` are the scroll the PPU draws with; `base_h`/`base_v` the one the game maps
// level blocks to tilemap blocks by, before any screen shake (HandleRoomShaking and the
// room shakes add to the BG scroll registers after the game has placed its columns: mapping
// by the shaken scroll put blocks one column off whenever the shake crossed a block edge,
// and they showed once the camera brought those columns into view; Ceres escape).
static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---- What the margins show where the room has nothing -------------------------------------------------------------
// A room's level is a rectangle of screens, and some of them are not room: red, so the camera never goes there, and
// the filler block repeated (ScreenIsRoom); the original never shows them. Neither is anything beyond the level's
// edges. WIDE shows them in the margins: black before (the owner disliked it, 2026-12-22), now the room's edge goes on
// into them: beyond the level its last column or row repeated (its corner block in a corner), and in a screen that is
// not room the edge column of the nearest room screen beside it. Only in the picture,
// and only what that edge already shows, so no hidden place is revealed. The Red Brinstar elevator's red side screens
// (A322) are another place behind the wall, so they count as not room either.
static bool ScreenUniform(int sx, int sy);
static bool BottomRowsEmpty(int sx);
static bool RowsEmpty(int sx, int y0);
static struct { uint16 room; uint8 sc[50]; int w, h; int8 to[64]; bool bottom_hidden[64], top_hidden[64]; } g_used;   // to: the room screen for each

// Red screens are often rooms the camera may not enter yet (a shaft's side, 92FD): those are room, and showing them is
// the point. Not room: a red screen of the see-through filler block (block number 0x3FF) repeated, which shows only
// the background or black (A471's right column, B585's), CF80's screen of "X" blocks, and A322's red side screens.
// A red screen of another block repeated is plain rock or sky and stays (948C's left, the Landing Site's cave: black
// there was what the owner saw, 2026-12-21).
static bool ScreenIsRoom(int sx, int sy) {
  if (scrolls[sy * room_width_in_scrolls + sx] != 0) return true;
  if (room_ptr == 0xA322) return false;
  if (!ScreenUniform(sx, sy)) return true;
  const uint16 block = level_data[sy * 16 * room_width_in_blocks + sx * 16];
  return (block & 0x3FF) != 0x3FF && room_ptr != 0xCF80;
}

static void UsedScreensUpdate(void) {
  const int w = room_width_in_scrolls, h = room_height_in_scrolls;
  if (w <= 0 || h <= 0 || w * h > 64) return;
  if (g_used.room == room_ptr && g_used.w == w && g_used.h == h && !memcmp(g_used.sc, scrolls, w * h < 50 ? w * h : 50))
    return;
  g_used.room = room_ptr, g_used.w = w, g_used.h = h;
  memcpy(g_used.sc, scrolls, w * h < 50 ? w * h : 50);
  bool room[64];
  for (int i = 0; i < w * h; i++) room[i] = ScreenIsRoom(i % w, i / w);
  for (int sx = 0; sx < w; sx++)
    g_used.bottom_hidden[sx] = room_height_in_blocks > 2 && scrolls[(h - 1) * w + sx] == 1 && BottomRowsEmpty(sx),
    g_used.top_hidden[sx] = room_height_in_blocks > 4 && RowsEmpty(sx, 0);
  for (int i = 0; i < w * h; i++) {
    g_used.to[i] = (int8)i;
    if (room[i]) continue;
    int best = -1, best_d = 1 << 30;
    // The nearest room screen in the same screen row. Not one above or below: there a screen of the empty filler shows
    // the background through it (the sky over 94FD's ocean), which the room's own top or bottom edge would cover.
    for (int j = i / w * w; j < i / w * w + w; j++) {
      if (!room[j]) continue;
      const int d = abs(j % w - i % w);
      if (d < best_d) best_d = d, best = j;
    }
    if (best >= 0) g_used.to[i] = (int8)best;
  }
}

static bool BottomHidden(int sx) {
  return g_used.room == room_ptr && sx >= 0 && sx < g_used.w && g_used.w <= 64 && g_used.bottom_hidden[sx];
}

// Those two rows are taken for beyond the room only where they hold one or two blocks (empty or filler): where the
// level put more there (a floor's spikes going on, A2CE), they are shown as they are.
static bool BottomRowsEmpty(int sx) { return RowsEmpty(sx, room_height_in_blocks - 2); }

// The level's first two block rows, likewise: the camera stops at the top of the level, where the HUD covers the
// view's first 32 rows. With the HUD on the bottom screen they would show, and where they hold nothing (an empty
// black band over 9CB3's corridor) the row under them goes on instead.
static bool TopHidden(int sx) {
  return g_used.room == room_ptr && sx >= 0 && sx < g_used.w && g_used.w <= 64 && g_used.top_hidden[sx];
}

// Two block rows from y0 in screen column sx hold one or two different blocks.
static bool RowsEmpty(int sx, int y0) {
  const int w = room_width_in_blocks;
  uint16 a = level_data[y0 * w + sx * 16], other = a;
  for (int y = y0; y < y0 + 2; y++)
    for (int x = sx * 16; x < sx * 16 + 16 && x < w; x++) {
      const uint16 v = level_data[y * w + x];
      if (v == a || v == other) continue;
      if (other != a) return false;
      other = v;
    }
  return true;
}

// The block of the level the margins show at (bx, by), which may be beyond the level or in a screen that is not room.
static void RoomBlock(int *bx, int *by) {
  // Under a blue bottom screen the level's last two block rows are never on screen in the original (the camera stops
  // there with the HUD's 32 rows still covering the view's top; under green it goes 31 rows further:
  // HandleAutoscrolling_Y): they count as beyond the room too, often left empty or unfinished.
  const int w = room_width_in_blocks;
  int x = ClampInt(*bx, 0, w - 1);
  const int h = room_height_in_blocks - (BottomHidden(x >> 4) ? 2 : 0);
  int y = ClampInt(*by, TopHidden(x >> 4) ? 2 : 0, h - 1);
  const int sw = g_used.w;
  if (g_used.room == room_ptr && sw > 0) {
    const int s = (y >> 4) * sw + (x >> 4);
    if (s >= 0 && s < g_used.w * g_used.h && g_used.to[s] != s) {
      const int t = g_used.to[s], tx = t % sw * 16, ty = t / sw * 16;
      const int top = ty + (ty == 0 && TopHidden(t % sw) ? 2 : 0);
      const int bottom = ty + 15 - (ty + 16 >= room_height_in_blocks && BottomHidden(t % sw) ? 2 : 0);
      x = ClampInt(*bx, tx, tx + 15), y = ClampInt(*by, top, bottom);
    }
  }
  *bx = x, *by = y;
}

static void FillLayer(Ppu *ppu, const uint16 *data, uint8 sc, uint16 hofs, uint16 vofs, uint16 base_h,
                      uint16 base_v, uint16 lx, uint16 ly, bool all_columns) {
  if (!(sc & 1)) return;   // not a 64-column tilemap: not the layout the game streams
  const uint16_t base = (uint16_t)((sc & 0xfc) << 8);
  const int w = room_width_in_blocks, h = room_height_in_blocks;
  const int vx0 = base_h >> 4, vy0 = base_v >> 4;
  const int lx0 = FloorDiv16((int16)lx), ly0 = FloorDiv16((int16)ly);
  // Block columns k (relative to the game's first) that screen x in [-left, 256 + right)
  // shows; rows j for output rows [-top, 224 + bottom), output row r showing BG row
  // vofs + r + 1.
  const int fx = (base_h & 15) + (int16)(hofs - base_h), fy = (base_v & 15) + (int16)(vofs - base_v);
  const int k0 = FloorDiv16(fx - g_left), k1 = FloorDiv16(fx + 255 + g_right);
  const int j0 = FloorDiv16(fy + 1 - g_top), j1 = FloorDiv16(fy + 224 + g_bottom);
  (void)h;
  for (int k = k0; k <= k1; k++) {
    const bool game_column = !all_columns && k >= 0 && k <= 16;
    for (int j = j0; j <= j1; j++) {
      // The game keeps rows 1..14 of its 17 columns (row 15 too, but the view's extra
      // rows below can need that tilemap row for row -1).
      if (game_column && j >= 1 && j <= 14) continue;
      int bx = lx0 + k, by = ly0 + j;
      RoomBlock(&bx, &by);   // beyond the room or where it has nothing: the nearest room's edge goes on
      PutBlock(ppu, base, vx0 + k, vy0 + j, data[by * w + bx]);
    }
  }
}

// ---- HUD over the room --------------------------------------------------------------
// The HUD's empty cells are tilemap entry 0x2C0F: char 0x0F in colour 3 of palette 3,
// opaque black. While the room shows under the HUD they become a fully transparent BG3
// char instead (found in VRAM), and go back to 0x2C0F afterwards. The HUD tilemap is BG3SC
// 0x5A (VRAM word 0x5800); its 32 lines are tile rows 0-3.
enum { kHudMap = 0x5800, kHudCells = 4 * 32, kHudBlank = 0x2C0F };
static int g_clear_char = -1;      // a BG3 char whose 8 words are zero
static uint16_t g_clear_entry;      // 0x2C00 | that char, written in place of kHudBlank

static uint16_t Bg3Chars(void) { return (uint16_t)((reg_BG34NBA & 0x0f) << 12); }

static bool CharClear(const Ppu *ppu, int c) {
  const uint16_t base = Bg3Chars() + c * 8;
  for (int i = 0; i < 8; i++)
    if (ppu->vram[(base + i) & 0x7fff]) return false;
  return true;
}

// The minimap's top and right borders are the HUD's row 0 and column 31: chars 0x1D, 0x1C (the
// corner) and 0x1E, whose dots are on their last row or first column and the other 7 px opaque black
// (colour 3). Over the room that black showed as a band above the minimap and one right of it
// (the status half is see-through), so while the HUD is over the room those 7 px are made colour 0.
// Each char's 8 rows (2bpp words: plane 1 in the high byte), as the HUD's graphics hold them and see-through;
// a char is only changed from one to the other, never when it holds something else.
static const struct { uint16_t chr, solid[8], clear[8]; } kMinimapEdges[3] = {
  { 0x1D, { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFF55 }, { 0, 0, 0, 0, 0, 0, 0, 0xFF55 } },
  { 0x1C, { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFF7F }, { 0, 0, 0, 0, 0, 0, 0, 0x8000 } },
  { 0x1E, { 0xFFFF, 0xFF7F, 0xFFFF, 0xFF7F, 0xFFFF, 0xFF7F, 0xFFFF, 0xFF7F },
          { 0x8080, 0x8000, 0x8080, 0x8000, 0x8080, 0x8000, 0x8080, 0x8000 } },
};

static void MinimapEdges(Ppu *ppu, bool clear) {
  for (int i = 0; i < 3; i++) {
    const uint16_t base = (uint16_t)(Bg3Chars() + kMinimapEdges[i].chr * 8);
    const uint16_t *from = clear ? kMinimapEdges[i].solid : kMinimapEdges[i].clear;
    const uint16_t *to = clear ? kMinimapEdges[i].clear : kMinimapEdges[i].solid;
    bool match = true;
    for (int y = 0; y < 8; y++) match &= ppu->vram[(base + y) & 0x7fff] == from[y];
    if (match)
      for (int y = 0; y < 8; y++) VramPut(ppu, (uint16_t)(base + y), to[y]);
  }
}

// The HUD's text: the digits (chars 0x00-0x09, kDigitTilesetsHealth / Weapon), ENERGY (0x0B-0x0D,
// 0x32), the energy tanks (0x30 empty, 0x31 full) and the reserve's AUTO with its arrows (0x33,
// 0x46-0x48, kHudTilemaps_AutoReserve) are drawn on an opaque black background
// (colour 3, both planes set), a black box over the room under them (#62). While the HUD is over
// the room those pixels are made colour 0; the char's words are kept to put them back. As with the
// minimap's edges, a char is only changed back when it still holds what this wrote (a new HUD load
// writes the originals again).
static const uint8_t kHudTextChars[] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                                         0x0B, 0x0C, 0x0D, 0x32, 0x30, 0x31, 0x33, 0x46, 0x47, 0x48 };
enum { kHudTextCount = sizeof(kHudTextChars) };
static uint16_t g_text_solid[kHudTextCount][8], g_text_clear[kHudTextCount][8];
static bool g_text_cleared[kHudTextCount];

static void HudText(Ppu *ppu, bool clear) {
  for (int i = 0; i < kHudTextCount; i++) {
    const uint16_t base = (uint16_t)(Bg3Chars() + kHudTextChars[i] * 8);
    uint16_t *now = &ppu->vram[0];
    bool is_clear = g_text_cleared[i];
    if (is_clear)
      for (int y = 0; y < 8; y++) is_clear &= now[(base + y) & 0x7fff] == g_text_clear[i][y];
    if (clear && !is_clear) {
      // The char as the game has it now: keep it and write it without its colour 3 pixels.
      bool changed = false;
      for (int y = 0; y < 8; y++) {
        const uint16_t w = now[(base + y) & 0x7fff];
        const uint16_t black = (uint16_t)((w & (w >> 8)) & 0xFF);
        g_text_solid[i][y] = w;
        g_text_clear[i][y] = (uint16_t)(w & ~(black | (black << 8)));
        changed |= black != 0;
      }
      g_text_cleared[i] = changed;
      if (changed)
        for (int y = 0; y < 8; y++) VramPut(ppu, (uint16_t)(base + y), g_text_clear[i][y]);
    } else if (!clear && is_clear) {
      for (int y = 0; y < 8; y++) VramPut(ppu, (uint16_t)(base + y), g_text_solid[i][y]);
      g_text_cleared[i] = false;
    } else if (!clear) {
      g_text_cleared[i] = false;
    }
  }
}

static void HudRestore(Ppu *ppu) {
  MinimapEdges(ppu, false);
  HudText(ppu, false);
  if (!g_clear_entry) return;
  for (int i = 0; i < kHudCells; i++)
    if (ppu->vram[kHudMap + i] == g_clear_entry) VramPut(ppu, kHudMap + i, kHudBlank);
  g_clear_entry = 0;
}

static void HudSeeThrough(Ppu *ppu) {
  if (g_clear_char < 0 || !CharClear(ppu, g_clear_char)) {
    g_clear_char = -1;
    // From the top down (the HUD uses the low chars), but only chars below the BG1
    // tilemap (VRAM 0x5000): higher "chars" are tilemap words that change as the game
    // scrolls, this file's own fills included.
    for (int c = (0x5000 - Bg3Chars()) / 8 - 1; c > 0 && g_clear_char < 0; c--)
      if (CharClear(ppu, c)) g_clear_char = c;
  }
  MinimapEdges(ppu, true);
  HudText(ppu, true);
  if (g_clear_char < 0) return;
  const uint16_t entry = (uint16_t)(0x2C00 | g_clear_char);
  if (g_clear_entry && g_clear_entry != entry) HudRestore(ppu);
  g_clear_entry = entry;
  for (int i = 0; i < kHudCells; i++)
    if (ppu->vram[kHudMap + i] == kHudBlank) VramPut(ppu, kHudMap + i, entry);
}

// Where the margins go: evenly, unless that shows beyond a room edge while the other side
// has room to spare. Then the view leans away from the edge, which ends up on the screen's
// border, as if the camera stopped there (the game's camera is left alone: door
// transitions rely on it). Narrower rooms are centred. The extra rows above and below
// (PIXEL PERFECT) lean the same way (issue #7); the HUD keeps its place on the screen.
// Returns the first column (row) shown, from -total (all of it before the view) to 0 (all
// after it), for a room whose edges are at screen columns (rows) `lo_edge` and `hi_edge`,
// a view `size` wide and `before` of the `total` evenly.
static int LeanFor(int lo_edge, int hi_edge, int before, int total, int size) {
  const int lo = lo_edge, hi = hi_edge - (size + total);
  int v0 = lo <= hi ? (-before < lo ? lo : -before > hi ? hi : -before) : (lo + hi) / 2;
  if (v0 > 0) v0 = 0;
  if (v0 < -total) v0 = -total;
  return v0;
}

static int LeanX(int lo_edge, int hi_edge) { return LeanFor(lo_edge, hi_edge, g_margin_x, 2 * g_margin_x, 256); }

static int LeanY(int lo_edge, int hi_edge) {
  return LeanFor(lo_edge, hi_edge, g_extra_top, g_extra_top + g_extra_bottom, 224);
}

static void SetLean(int x0) {
  g_left = -x0;
  g_right = 2 * g_margin_x - g_left;
}

static void SetLeanY(int y0) {
  g_top = -y0;
  g_bottom = g_extra_top + g_extra_bottom - g_top;
}

// What the next frame's game logic treats as on screen: the margins and rows just chosen.
static void PublishView(void) {
  g_rtl_wide_margin_left = (uint16)g_left;
  g_rtl_wide_margin_right = (uint16)g_right;
  g_rtl_wide_extra_top = (uint16)g_top;
  g_rtl_wide_extra_bottom = (uint16)g_bottom;
}

// During a door transition the lean moves from the old room's to the new room's along with
// the scrolling (64 frames of 4 px across, 57 down or up; half with REDUX), the new one taken at the
// destination camera: the door then travels to where the new room shows it, rather than
// jumping there when the transition ends. Before the scrolling starts the old lean stays:
// the counter still holds the previous transition's end (64) until FixDoorsMovingUp /
// DoorTransitionFunction_SetupScrolling set it to 0, and the room size and destination may
// still be the old ones. That reset is seen as the counter going down (or 0): the first
// scrolling step runs in the same frame, so the hook may never see the 0 itself.
static void LeanDoor(void) {
  if (!g_in_door) {
    g_in_door = true;
    g_door_scrolling = false;
    g_door_last_count = door_transition_frame_counter;
    g_lean_from = -g_left;
    g_lean_from_y = -g_top;
  }
  const bool across = !(door_direction & 2);
  // REDUX scrolls 8 px a frame, in half the frames (sm_80.c, DoorScrollStep).
  const int step = RtlRedux() ? 8 : 4;
  const int frames = across ? 256 / step : 224 / step + 1, n = door_transition_frame_counter;
  if (n == 0 || n < g_door_last_count) g_door_scrolling = true;
  g_door_last_count = n;
  if (!g_door_scrolling || n <= 0) {
    SetLean(g_lean_from);
    SetLeanY(g_lean_from_y);
    return;
  }
  // Across, the camera ends at door_destination_x_pos; up or down it keeps its x. Its y
  // ends at door_destination_y_pos either way (output row r shows level row y + r + 1).
  const int cam = across ? (int16)door_destination_x_pos : (int16)layer1_x_pos;
  const int cam_y = (int16)door_destination_y_pos;
  const int to = LeanX(-cam, room_width_in_blocks * 16 - cam);
  const int to_y = LeanY(-cam_y - 1, room_height_in_blocks * 16 - cam_y - 1);
  const int k = n > frames ? frames : n;
  SetLean(g_lean_from + (to - g_lean_from) * k / frames);
  SetLeanY(g_lean_from_y + (to_y - g_lean_from_y) * k / frames);
}

// BG2's X as the game derives it from layer 1 (CalculateLayer2Xpos). The scrolling-sky
// rooms (Landing Site, the ocean) instead scroll BG2 by bands with HDMA, drifting with time
// and never with the camera's X (HdmaobjPreInstr_SkyLandBG2XscrollInner): fixed.
static int Layer2X(int l1) {
  switch (room_main_code_ptr) {
  case (uint16)fnRoomCode_ScrollingSkyLand_: case (uint16)fnRoomCode_ScrollingSkyOcean_:
  case (uint16)fnRoomCode_ScrollingSkyLand_Shakes:
    return 0;
  }
  if (!layer2_scroll_x) return l1;
  if (layer2_scroll_x == 1) return (int16)layer2_x_pos;   // fixed
  const int t = layer2_scroll_x & 0xfe;
  return t * ((l1 >> 8) & 0xff) + ((t * (l1 & 0xff)) >> 8);
}

// The leaned view stands for a camera (l1 + m - left) that the game does not have: BG1 and
// sprites follow it by construction, BG2 must be moved to where its parallax would put it.
static void Bg2Shift(void) {
  // The scope's BG2 is a copy of BG1's blocks: no parallax to restore.
  if (XrayActive()) {
    g_bg2_dx = 0;
    return;
  }
  // An enemy that draws its body in BG2 (Kraid, Draygon, Mother Brain) moves it with BG1 and its own sprites: no parallax to
  // restore, or the body slides away from the arms and hands (Draygon: the lean changes as Samus climbs; Mother Brain: the
  // torso apart from her head and legs).
  if (g_rtl_enemy_bg2_room == room_ptr && (room_ptr == 0xA59F || room_ptr == 0xDA60 || room_ptr == 0xDD58)) {   // Kraid's, Draygon's and Mother Brain's rooms
    g_bg2_dx = 0;
    return;
  }
  const int l1 = (uint16)layer1_x_pos, d = g_margin_x - g_left;
  g_bg2_dx = d ? Layer2X(l1 + d) - Layer2X(l1) - d : 0;
}

// The explosion's window per captured line y (screen line y - 1): table entry k is the
// distance from the centre line, the lines below it one entry behind (the indirect HDMA
// table, found by matching the captured WH2/WH3 against the tables), and the half-width the
// game computed before cutting it to the screen (g_rtl_pb_half_width).
static int16_t g_win2[kPpuCaptureLines][2];
static bool g_win2_on;

static void ExplosionExtent(void) {
  g_win2_on = (power_bomb_explosion_status & 0x8000) != 0;
  if (!g_win2_on) return;
  const int cx = (int16)(power_bomb_explosion_x_pos - layer1_x_pos);
  const int cy = (int16)(power_bomb_explosion_y_pos - layer1_y_pos);
  for (int y = 0; y < kPpuCaptureLines; y++) {
    const int d = y - 1 - cy, k = d <= 0 ? -d : d - 1;
    if (y == 0 || k > 255) {
      g_win2[y][0] = kGpuWinNone;
      continue;
    }
    const int w = g_rtl_pb_half_width[k];
    g_win2[y][0] = (int16_t)(cx - w);
    g_win2[y][1] = (int16_t)(cx + w + 1);
  }
}

const int16_t (*SmWide_Window2Extent(void))[2] { return g_win2_on ? (const int16_t (*)[2])g_win2 : NULL; }

// The X-ray scope's or a security eye's cone (g_rtl_xray_cone) per captured line, in view
// columns, for the window it is drawn with (X-ray: 2, eyes: 1): the game cuts it to 0..255,
// the margins need where it really is.
// Each edge is a ray from the apex; on a line, the cone is the columns whose direction from
// the apex lies within its angles. kGpuWinFar stands for "beyond any margin".
static int16_t g_win1[kPpuCaptureLines][2];
static bool g_win1_on;
static int g_cone_window;

// x on the line `dy` rows from the apex (dy != 0) along SM angle `a` (in the half that line
// can be reached in).
static double ConeX(double ax, double dy, double a) { return ax - dy * tan(a * (M_PI / 128)); }

static void ConeSpan(int ax, int dy, int center, int half, int16_t out[2]) {
  out[0] = kGpuWinNone;
  const double a1 = center - half, a2 = center + half;
  if (dy == 0) {   // the apex line: only straight sideways
    const bool right = a1 <= 64 && a2 >= 64, left = a1 <= 192 && a2 >= 192;
    if (right || left) out[0] = (int16_t)(left ? -kGpuWinFar : ax), out[1] = (int16_t)(right ? kGpuWinFar : ax + 1);
    return;
  }
  // The angles a line above (below) the apex reaches: (-64, 64) ((64, 192)).
  const double h0 = dy < 0 ? -64 : 64, h1 = dy < 0 ? 64 : 192;
  for (int k = -1; k <= 1; k++) {
    const double b1 = fmax(a1 + 256 * k, h0), b2 = fmin(a2 + 256 * k, h1);
    if (b1 >= b2) continue;
    // Above, x grows with the angle; below, it shrinks. An end at the half's edge is a ray
    // along the line: unbounded.
    double lo, hi;
    if (dy < 0) {
      lo = b1 <= h0 ? -kGpuWinFar : ConeX(ax, dy, b1);
      hi = b2 >= h1 ? kGpuWinFar : ConeX(ax, dy, b2);
    } else {
      lo = b2 >= h1 ? -kGpuWinFar : ConeX(ax, dy, b2);
      hi = b1 <= h0 ? kGpuWinFar : ConeX(ax, dy, b1);
    }
    lo = fmax(lo, -kGpuWinFar), hi = fmin(hi, kGpuWinFar);
    out[0] = (int16_t)floor(lo + 0.5), out[1] = (int16_t)floor(hi + 0.5) + 1;
    if (out[0] >= out[1]) out[0] = kGpuWinNone;
    return;
  }
}

static void ConeExtent(void) {
  // The X-ray scope switching off leaves frames in which the game does not work the cone out but
  // its windows are still on: the last one stands until the scope is done (time unfrozen), or
  // the margins showed the BG2 pages' garbage there.
  if (!g_rtl_xray_cone.fresh && g_win1_on && g_cone_window == 2 && (time_is_frozen_flag & 0xff) && !XrayOff()) return;
  g_win1_on = g_rtl_xray_cone.fresh;
  g_rtl_xray_cone.fresh = false;
  if (!g_win1_on) return;
  const RtlXrayCone *c = &g_rtl_xray_cone;
  g_win1[0][0] = kGpuWinNone;
  for (int l = 1; l < kPpuCaptureLines; l++)
    // Measured against the game's own tables: its apex is column x - 1 of captured line y.
    ConeSpan(c->x - 1, l - c->y, c->center & 0xff, c->half_width, g_win1[l]);
  g_cone_window = c->table == 0x9800 ? 2 : 1;
}

const int16_t (*SmWide_WindowCone(int *window))[2] {
  *window = g_cone_window;
  return g_win1_on ? (const int16_t (*)[2])g_win1 : NULL;
}

// ---- The X-ray scope in the margins -------------------------------------------------------
// While the scope is on, BG2 shows its cone: a copy of BG1's blocks with the ones it reveals
// drawn as they are under it. The game builds that tilemap for its 17 block columns only
// (Xray_SetupStage4, in the two 32x32 pages BG2SC points at). For the margins' block columns
// the same tilemap is built here with the game's own block drawers (RtlXrayBuildBlock), over a
// copy of what BG1 shows there, and written to the pages' other columns (a 64-column map: the
// left margin wraps to its end).
// When the scope goes off, the game writes BG2's two pages back from the copy it read before
// drawing its own (Xray_SetupStage4 / 5 into WRAM 7E:5000-5FFF; HdmaobjPreInstr_XrayFunc3 / 4 write
// them back, one page a frame): that copy has the margins' columns too, so it is all that is put
// back here, at once, from the first frame of the switch-off (#69). A copy of VRAM taken here once
// the cone was up held the scope's own map instead, and brought the copy of BG1 back as the room's
// background until the next room.
static uint16_t g_xmap[2048 + 128];    // the pages as the game lays them out (+ what its drawers write past the last row)
static bool g_xsaved;   // margin columns written over BG2's pages: they go back when the scope goes off

static int XIdx(int tc, int tr) { return ((tc & 63) >= 32 ? 1024 : 0) + (tr & 31) * 32 + (tc & 31); }

static void XrayMargins(Ppu *ppu) {
  // The scope starts a couple of frames before the game has its own BG2 map and cone up; the margins wait for the cone.
  // XrayOff: the switch-off has begun (BG2SC is the room's again).
  if (!XrayActive() || !g_win1_on || XrayOff()) {
    if (g_xsaved) {   // BG2 as the game saved it, both pages now
      const uint16_t room_base = (uint16_t)((reg_BG2SC & 0xfc) << 8);
      for (int i = 0; i < 2048; i++) VramPut(ppu, (uint16_t)(room_base + i), ram4000.xray_tilemaps[0x800 + i]);
    }
    g_xsaved = false;
    return;
  }
  const uint16_t base = (uint16_t)((reg_BG2SC & 0xfc) << 8);
  if (!(reg_BG2SC & 1) || !(reg_BG1SC & 1)) return;
  g_xsaved = true;
  const uint16_t b1 = (uint16_t)((reg_BG1SC & 0xfc) << 8);
  const int bxm = (uint16)(layer1_x_pos + bg1_x_offset) >> 4, bym = (uint16)(layer1_y_pos + bg1_y_offset) >> 4;
  const int lx0 = FloorDiv16((int16)layer1_x_pos), ly0 = FloorDiv16((int16)layer1_y_pos);
  const int fx = reg_BG2HOFS & 15;
  int k0 = FloorDiv16(fx - g_left), k1 = FloorDiv16(fx + 255 + g_right);
  if (k0 >= 0 && k1 <= 16) return;   // no margin columns
  if (k1 - k0 > 31) k1 = k0 + 31;
  // BG1's blocks, as BG1 shows them (its margins are filled by now).
  for (int k = k0; k <= k1; k++)
    for (int j = 0; j < 16; j++)
      for (int d = 0; d < 4; d++) {
        const int dx = d & 1, dy = d >> 1;
        g_xmap[XIdx(2 * k + dx, 2 * j + dy)] =
            ppu->vram[(b1 + XIdx(2 * (bxm + k) + dx, 2 * (bym + j) + dy)) & 0x7fff];
      }
  // The blocks the scope reveals, drawn as the game does: a row at a time, left to right.
  const int w = room_width_in_blocks, h = room_height_in_blocks;
  for (int j = 0; j < 16; j++) {
    const int lr = ly0 + j;
    if (lr < 0 || lr >= h) continue;
    for (int k = k0; k <= k1; k++) {
      const int lc = lx0 + k;
      if (lc < 0 || lc >= w) continue;
      const uint16 dst = (uint16)(2 * XIdx(2 * k, 2 * j));
      if (k == k0 && lc > 0) RtlXrayBuildBlock(g_xmap, 0, dst, (uint16)(lr * w + lc), true);
      RtlXrayBuildBlock(g_xmap, k == k1 ? 1 : 2, dst, (uint16)(lr * w + lc), false);
    }
  }
  // Out to the margins' columns; the game's own (0..16) stay as it built them.
  for (int k = k0; k <= k1; k++) {
    if (k >= 0 && k <= 16) continue;
    for (int j = 0; j < 16; j++)
      for (int d = 0; d < 4; d++) {
        const int idx = XIdx(2 * k + (d & 1), 2 * j + (d >> 1));
        VramPut(ppu, (uint16_t)(base + idx), g_xmap[idx]);
      }
  }
}

static inline int FloorDiv256(int v);
static bool ScreenShown(int sx, int sy);

// The room's horizontal edges for the lean, in screen columns: the first and last screen columns
// the margins may show (ScreenShown), not the level's own width. Some rooms are wider than their
// playable part (the elevator rooms: a plain red screen beside the shaft); leaning by the level
// edge pushed the view to the room's side and the masked filler showed as a black band (#76).
static void ShownEdgesX(int *lo, int *hi) {
  int first = room_width_in_scrolls, last = -1;
  // Only the screen rows the view spans: a side screen that is real room further up or down
  // is masked where the view shows its plain part (the masks work per screen row too).
  const int sy0 = FloorDiv256(-g_extra_top - g_room_still[1]);
  const int sy1 = FloorDiv256(224 + g_extra_bottom - 1 - g_room_still[1]);
  for (int sx = 0; sx < room_width_in_scrolls; sx++)
    for (int sy = sy0 < 0 ? 0 : sy0; sy <= sy1 && sy < room_height_in_scrolls; sy++)
      if (ScreenShown(sx, sy)) {
        if (sx < first) first = sx;
        last = sx;
        break;
      }
  if (last < 0) return;   // nothing shown: keep the level's edges
  *lo = g_room_still[0] + first * 256;
  *hi = g_room_still[0] + (last + 1) * 256;
}

static void BeforePpuDraw(void) {
  g_filled = false;
  ExplosionExtent();
  ConeExtent();
  // A screen shake moves the room on the screen for a frame or two; the lean must not
  // follow it, or the whole view jitters against the sprites (Ceres escape).
  const uint16 base_h = bg1_x_offset + layer1_x_pos, base_v = bg1_y_offset + layer1_y_pos;
  const int shake_x = (int16)(reg_BG1HOFS - base_h), shake_y = (int16)(reg_BG1VOFS - base_v);
  const int fx = base_h & 15, fy = base_v & 15;
  const int lx0 = FloorDiv16((int16)layer1_x_pos), ly0 = FloorDiv16((int16)layer1_y_pos);
  // Screen column c shows level x lx0*16 + fx + shake_x + c; output row r shows
  // ly0*16 + fy + shake_y + r + 1.
  g_room_still[0] = -(lx0 * 16 + fx);
  g_room_still[1] = -(ly0 * 16 + fy + 1);
  g_room_still[2] = g_room_still[0] + room_width_in_blocks * 16;
  g_room_still[3] = g_room_still[1] + room_height_in_blocks * 16;
  for (int i = 0; i < 4; i++) g_room[i] = g_room_still[i] - (i & 1 ? shake_y : shake_x);
  Ppu *ppu = g_snes->ppu;
  const bool door = game_state == kGameState_9_HitDoorBlock || game_state == kGameState_10_LoadingNextRoom ||
                    game_state == kGameState_11_LoadingNextRoom;
  const bool shown = RoomShown() && !Mode7Room();
  if (door && !shown) LeanDoor();
  // A mode 7 room: the plane holds the whole room (outside it, transparent), so nothing is
  // filled or masked; only the HUD's blank cells let it show under the HUD.
  const bool title7 = SmWide_TitleMode7();
  g_mode7 = (RoomShown() && Mode7Room()) || title7;
  if (g_mode7) {
    g_in_door = false;
    if (room_ptr == kRoom_CeresRidley) {   // framed as in the rest of the fight
      SetLean(LeanX(g_room_still[0], g_room_still[2]));
      SetLeanY(LeanY(g_room_still[1], g_room_still[3]));
    } else {
      SetLean(-g_margin_x);
      SetLeanY(-g_extra_top);
    }
    g_bg2_dx = 0;
    PublishView();
    if (g_rtl_wide_hud_over_room && !title7) HudSeeThrough(ppu);
    return;
  }
  if (!shown) {
    // The game over screen centred: it kept the fight's last lean, off to one side when Samus died by a wall (Mother
    // Brain's room, #72). Not the death sequence before it, whose sprites would jump.
    if (game_state == kGameState_26_GameOverMenu) SetLean(-g_margin_x), SetLeanY(-g_extra_top);
    HudRestore(ppu);   // margins masked: a door transition's rooms disagree
    if (door) Bg2Shift();
    PublishView();
    return;
  }
  g_in_door = false;
  int edge_lo = g_room_still[0], edge_hi = g_room_still[2];
  ShownEdgesX(&edge_lo, &edge_hi);
  // Near an edge the target moves one to one with the camera, which holds the view still against the edge: that part
  // is followed at once. Limiting it too let the view run past the edge and spring back whenever the camera moved
  // faster than the slide. Only a change of the edges themselves (a side screen that is room at some height and filler
  // at another) slides; a new room (a warp, a loaded state) takes its lean at once.
  const int first = edge_lo - g_room_still[0], last = edge_hi - g_room_still[0];
  const int target = LeanX(edge_lo, edge_hi);
  if (!g_lean_ok || g_lean_room != room_ptr)
    g_lean_slide = 0;
  else if (first != g_lean_first || last != g_lean_last)   // from where the old edges would show the view now
    g_lean_slide += LeanX(g_room_still[0] + g_lean_first, g_room_still[0] + g_lean_last) - target;
  g_lean_slide = g_lean_slide > kLeanStep ? g_lean_slide - kLeanStep : g_lean_slide < -kLeanStep ? g_lean_slide + kLeanStep : 0;
  g_lean_first = first, g_lean_last = last;
  int lean = target + g_lean_slide;
  lean = lean > 0 ? 0 : lean < -2 * g_margin_x ? -2 * g_margin_x : lean;
  g_lean_ok = true, g_lean_room = room_ptr;
  SetLean(lean);
  // Not leaning off the level's hidden bottom rows (RoomBlock fills them): the extra rows above the view take the
  // HUD lines' registers, where the room is not drawn, so more of them there would be black.
  SetLeanY(LeanY(g_room_still[1], g_room_still[3]));
  Bg2Shift();
  PublishView();
  // Every column, the game's own too: with WIDE on, the columns the game keeps up to date were left stale
  // (a black column behind Samus in C98E, a BG2 pillar drawn ahead of her), so the fill owns them all,
  // but for the typewriter text's words.
  TypewriterSync();
  UsedScreensUpdate();
  FillLayer(ppu, level_data, reg_BG1SC, reg_BG1HOFS, reg_BG1VOFS, bg1_x_offset + layer1_x_pos,
            bg1_y_offset + layer1_y_pos, layer1_x_pos, layer1_y_pos, true);
  // BG2 from the level's background data, when the game streams it like BG1 (otherwise it
  // is a fixed background already loaded whole), moved with the parallax shift: then the
  // game's columns are not where the view is, so every column is written.
  // Not when an enemy draws its body in BG2 here (Spore Spawn): the fill wrote the room's
  // background over the boss's tiles in the rows and columns it keeps up to date.
  if (!(layer2_scroll_x & 1) && !(layer2_scroll_y & 1) && g_rtl_enemy_bg2_room != room_ptr)
    FillLayer(ppu, custom_background, reg_BG2SC, reg_BG2HOFS + g_bg2_dx, reg_BG2VOFS,
              bg2_x_scroll + layer2_x_pos + g_bg2_dx, bg2_y_scroll + layer2_y_pos, layer2_x_pos + g_bg2_dx,
              layer2_y_pos, true);
  XrayMargins(ppu);
  if (g_rtl_wide_hud_over_room) HudSeeThrough(ppu);
  g_filled = true;
}

// ---- Hiding the HUD's halves -----------------------------------------------------------
// OPTIONS -> HUD hides, on the top screen, the half of the HUD the bottom screen's tab shows:
// the status half (energy, reserve, ammunition and the selected weapon: columns 0-25 of the HUD's
// four tile rows) on the STATUS tab, the minimap (columns 26-31) on the MAP tab. The cells become
// the HUD's blank entry, which the WIDE view makes see-through like the rest. The game rewrites
// rows 1-3 of its HUD tilemap into VRAM every frame (HandleHudTilemap), so those come back by
// themselves; row 0 is written once, and holds the minimap's top border, so it is put back here.
enum { kHudMapCol = 26 };
static bool g_hide_status, g_hide_map, g_hud_touched, g_wide_on;

static void HudHide(Ppu *ppu) {
  if (!RoomShown() || (!g_hide_status && !g_hide_map && !g_hud_touched)) return;
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 32; c++) {
      const bool hide = c >= kHudMapCol ? g_hide_map : g_hide_status;
      if (hide) VramPut(ppu, kHudMap + r * 32 + c, kHudBlank);
    }
  }
  if (!g_hide_map) {   // the minimap's top border, as InitializeHud writes it (kHudTilemaps)
    for (int c = kHudMapCol; c < 32; c++) {
      const uint16_t entry = c == 31 ? 0x2C1C : 0x2C1D;
      if (ppu->vram[kHudMap + c] == kHudBlank) VramPut(ppu, kHudMap + c, entry);
    }
  }
  g_hud_touched = g_hide_status || g_hide_map;
}

static void Dispatch(void) {
  HudHide(g_snes->ppu);
  if (g_wide_on) BeforePpuDraw();
}

static void InstallHook(void) {
  g_rtl_before_ppu_draw = g_wide_on || g_hide_status || g_hide_map || g_hud_touched ? Dispatch : NULL;
}

void SmWide_HideHud(bool status, bool map) {
  g_hide_status = status;
  g_hide_map = map;
  if (status || map) g_hud_touched = true;
  InstallHook();
}

void SmWide_SetView(int margin_x, int extra_top, int extra_bottom, bool hud_over_room) {
  if (margin_x != g_margin_x) {   // even until the next gameplay frame works out the lean
    g_left = g_right = margin_x;
    g_bg2_dx = 0;
    g_in_door = false;
    g_rtl_wide_margin_left = g_rtl_wide_margin_right = (uint16)margin_x;
  }
  if (extra_top != g_extra_top || extra_bottom != g_extra_bottom) {
    g_top = extra_top;
    g_bottom = extra_bottom;
    g_in_door = false;
    g_rtl_wide_extra_top = (uint16)extra_top;
    g_rtl_wide_extra_bottom = (uint16)extra_bottom;
  }
  g_margin_x = margin_x;
  g_extra_top = extra_top;
  g_extra_bottom = extra_bottom;
  g_rtl_wide_hud_over_room = hud_over_room;
  const bool on = margin_x || extra_top || extra_bottom;
  g_wide_on = on;
  InstallHook();
  if (!on) {
    g_filled = false;
    HudRestore(g_snes->ppu);
  } else if (!hud_over_room) {
    MinimapEdges(g_snes->ppu, false);   // the HUD in its own band: its black is wanted
  }
}

void SmWide_Rows(int *top, int *bottom, int *hud_y) {
  *top = g_top;
  *bottom = g_bottom;
  // The HUD keeps its place on the screen: centred in the frame's rows, like the 224.
  *hud_y = (g_bottom - g_top) / 2;
}

bool SmWide_Filled(void) { return g_filled; }

bool SmWide_Mode7(void) { return g_mode7; }

// Draygon's body is a picture on BG2's tilemap, which is 256 rows tall and repeats: with her low on the screen
// (Samus climbing above her) a second body shows in the rows above, without the arms (they are sprites). Her hook
// (Draygon_Func_36) sets BG2VOFS from her position plus a constant that is only known modulo 256, so which copy is
// the real one is decided by her position: the top of the picture sits ~60 rows above her (measured on a dump:
// y 409, camera 138, picture's top at row 206; the same for x: 62 columns left of her, 512 between copies). Only that
// copy is drawn: screen columns [x0, x1), output rows [y0, y1).
bool SmWide_Bg2Clip(int *x0, int *x1, int *y0, int *y1) {
  // Only the fight: dying to the boss gives the death sequence and the game over screen, which main.c clips to the game's
  // 256 columns; this came first there and left them unclipped (VRAM's garbage in the right margin, #72).
  if (SmWide_GameOverView() || SmWide_MenuView()) return false;
  // Mother Brain's torso (phases 2 and 3, once the room's BG2 is hers: layer2_scroll_x 1: the game writes 257 to the pair; the room's own value is 0xC1) is a picture of ~14 x 11 tiles at
  // the top left of BG2's tilemap, which repeats every 256 columns: with her at the far left a second torso showed in the
  // right margin. The game scrolls it with BG2HOFS = 34 - her x (MotherBrain_MoveBodyDown): the picture's left edge is at
  // -BG2HOFS.
  if (room_ptr == 0xDD58 && g_rtl_enemy_bg2_room == room_ptr && layer2_scroll_x == 1) {
    *x0 = -(int16)reg_BG2HOFS;
    *x1 = *x0 + 200;   // the picture is ~112 wide; less than the 256 between copies
    *y0 = -4096;       // copies above and below are never in view
    *y1 = 4096;
    return true;
  }
  // Crocomire's body is BG2 too. While she is more than 128 columns beyond either screen edge the game parks it by
  // scrolling BG2 to 256 (Crocomire_8BA4): off the 256-column view, but the tilemap repeats and the right margin showed it
  // fixed on the screen however far Samus walked away from her.
  // Shown, her picture starts at screen column -BG2HOFS and is longer than what is left of the tilemap's 512 columns: its end
  // wrapped round to the left margin (the tail, on the wrong side of the screen). Only that one copy is drawn.
  if (room_ptr == 0xA98D && g_rtl_enemy_bg2_room == room_ptr) {
    if (reg_BG2HOFS == 256) {
      *x0 = *x1 = 0;
    } else {
      *x0 = -(int16)reg_BG2HOFS;
      *x1 = *x0 + 512;
    }
    *y0 = -4096;
    *y1 = 4096;
    return true;
  }
  if (room_ptr != 0xDA60 || enemy_gfx_drawn_hook.bank != 165 || enemy_gfx_drawn_hook.addr != FUNC16(Draygon_Func_36))
    return false;
  const Enemy_Draygon *E = Get_Draygon(0);
  const int e = (int16)E->base.y_pos - (int16)layer1_y_pos;    // her row on the screen (may be off it)
  const int mod = (-1 - (int)reg_BG2VOFS) & 255;               // output row of the picture's top, in [0, 256)
  const int want = e - 60;
  const int top = mod + 256 * ((want - mod + 128 + 256 * 8) / 256 - 8);   // the copy nearest to where she is
  *y0 = top;
  *y1 = top + 176;   // the picture is ~115 rows; less than the 256 between copies
  const int ex = (int16)E->base.x_pos - (int16)layer1_x_pos;
  const int xmod = (-(int)reg_BG2HOFS) & 511;   // screen column of the picture's left edge, in [0, 512)
  const int xwant = ex - 62;
  const int left = xmod + 512 * ((xwant - xmod + 256 + 512 * 8) / 512 - 8);
  *x0 = left;
  *x1 = left + 220;  // the picture is ~125 wide; less than the 512 between copies
  return true;
}

bool SmWide_Gameplay(void) { return RoomShown() || game_state == kGameState_11_LoadingNextRoom; }

void SmWide_Margins(int *left, int *right, int *hud_x, int *bg2_dx) {
  *left = g_left;
  *right = g_right;
  *bg2_dx = g_bg2_dx;
  // The HUD keeps its place on the screen: centred in the frame.
  *hud_x = (g_right - g_left) / 2;
}

static inline int FloorDiv256(int v) { return v >> 8; }

// Whether screen (sx, sy) of the room is one block repeated: unfinished filler (CF80 has
// a screen of "X" blocks behind a door), or plain sky or rock.
static bool ScreenUniform(int sx, int sy) {
  const int w = room_width_in_blocks;
  const uint16 first = level_data[sy * 16 * w + sx * 16];
  for (int by = sy * 16; by < sy * 16 + 16; by++)
    for (int bx = sx * 16; bx < sx * 16 + 16; bx++)
      if (level_data[by * w + bx] != first) return false;
  return true;
}

// The screens the lean keeps the view on: room ones (ScreenIsRoom). What the margins show beyond them is the nearest
// room screen's edge going on (RoomBlock), so nothing is masked any more once the margins are filled.
static bool ScreenShown(int sx, int sy) {
  if (sx < 0 || sy < 0 || sx >= room_width_in_scrolls || sy >= room_height_in_scrolls) return false;
  return ScreenIsRoom(sx, sy);
}

// A mode 7 room's lines below the HUD that are mode 1 (Ceres Ridley's getaway: the floor
// rows, by HDMA) read tilemaps nobody fills for the margins, so those show garbage.
static void MaskMode1Lines(GpuFrame *f, const PpuLineCapture *cap) {
  for (int r = kSmWideHudRows; r < f->y1;) {
    const int line = r < kGpuRows ? r + 1 : kGpuRows;   // the extra rows below repeat the last line
    if (cap->line[line].mode == 7) { r++; continue; }
    int r1 = r + 1;
    while (r1 < f->y1 && cap->line[r1 < kGpuRows ? r1 + 1 : kGpuRows].mode != 7) r1++;
    if (f->x0 < 0) GpuPpu_AddMask(f, f->x0, r, -f->x0, r1 - r);
    if (f->x1 > 256) GpuPpu_AddMask(f, 256, r, f->x1 - 256, r1 - r);
    r = r1;
  }
}

void SmWide_AddMasks(GpuFrame *f, const PpuLineCapture *cap) {
  if (SmWide_MenuView() || SmWide_GameOverView()) return;   // nothing is filled or masked: the layers are clipped
  if (g_mode7 && room_ptr == kRoom_CeresRidley) {
    // The side margins (outside the room, black all fight); the extra rows above and below
    // keep the room's rows BG1 still holds from the last fill.
    if (f->x0 < 0) GpuPpu_AddMask(f, f->x0, f->y0, -f->x0, f->y1 - f->y0);
    if (f->x1 > 256) GpuPpu_AddMask(f, 256, f->y0, f->x1 - 256, f->y1 - f->y0);
    return;
  }
  if (g_mode7) {
    MaskMode1Lines(f, cap);
    return;
  }
  // What the frame shows beyond the game's own 256x224 view: the side margins (full
  // height) and the extra rows above and below it.
  const int regions[4][4] = {
    { f->x0, f->y0, 0, f->y1 }, { 256, f->y0, f->x1, f->y1 },
    { 0, f->y0, 256, 0 }, { 0, kGpuRows, 256, f->y1 },
  };
  for (int k = 0; k < 4; k++) {
    const int c0 = regions[k][0], r0 = regions[k][1], c1 = regions[k][2], r1 = regions[k][3];
    if (c0 >= c1 || r0 >= r1) continue;
    if (!g_filled) {
      // All of it: the margins' tilemap columns hold whatever the last fill left (a door
      // transition showed stale BG1 blocks beside the HUD). The HUD is drawn over the masks
      // (GpuFrame.hud_first), so it shows even where it sits in a margin.
      GpuPpu_AddMask(f, c0, r0, c1 - c0, r1 - r0);
      continue;
    }
    // Filled: beyond the room and where it has nothing, the nearest room edge goes on (RoomBlock): no mask.
  }
}

void SmWide_RoomRect(int *x0, int *y0, int *x1, int *y1) {
  *x0 = g_room[0], *y0 = g_room[1], *x1 = g_room[2], *y1 = g_room[3];
}
