#pragma once
#include "types.h"
#include <string.h>
#include <stdio.h>

// The console's WRAM is 0x20000 bytes. The extra tail is zero padding: CalculateBlockAt
// returns the sentinel index 0xFFFF for a position outside the room and some callers
// (BlockInsideDetection) read level_data[0xFFFF] anyway, which is 128 KB past the end.
// On the SNES that lands in harmless mirrored memory; here it would be a data abort on
// the 3DS. With the padding it reads zero, i.e. an air block.
extern uint8 g_ram[0x20000 + 0x20000];
extern void RtlApuWrite(uint32 adr, uint8 val);
extern int snes_frame_counter;

extern uint8 *g_sram;
extern const uint8 *g_rom;
extern bool g_use_my_apu_code;
#define LONGPTR(t) {(t) & 0xffff, (t) >> 16}
extern bool g_debug_flag;

typedef void HandlerFunc(void);
typedef uint8 Func_V_A(void);
typedef void Func_V(void);
typedef CoroutineRet Func_V_Coroutine(void);
typedef uint8 Func_U8(void);
typedef void Func_Y_V(uint16 j);
typedef uint16 Func_Y_Y(uint16 j);
typedef void FuncXY_V(uint16 k, uint16 j);
typedef PairU16 Func_Y_To_PairU16(uint16 j);

struct LongPtr;
void mov24(LongPtr *dst, uint32 src);
uint32 Load24(const LongPtr *src);
void MemCpy(void *dst, const void *src, int size);
void Call(uint32 addr);
bool UnreachableAt(const char *file, int line);
// Reports where it was reached (the old no-argument form only said that it was).
#define Unreachable() UnreachableAt(__FILE__, __LINE__)

#define INSTR_RETURN_ADDR(x) ((const uint16*)(uintptr_t)(x))
#define INSTR_INCR_BYTES(x, n) ((const uint16*)((uintptr_t)(x) + n))
#define INSTR_ADDR_TO_PTR(k, jp) ((uint8*)(jp) - (RomBankBase(gEnemyData(k)->bank)))

#define INSTRB_RETURN_ADDR(x) ((const uint8*)(uintptr_t)(x))

#if defined(_DEBUG)
// Gives better warning messages but non inlined on tcc
static inline uint16 GET_WORD(const uint8 *p) { return *(uint16 *)(p); }
static inline const uint8 *RomFixedPtr(uint32_t addr) { return &g_rom[(((addr >> 16) << 15) | (addr & 0x7fff)) & 0x3fffff]; }
#else
#define GET_WORD(p) (*(uint16*)(p))
#define RomFixedPtr(addr) (&g_rom[(((addr >> 16) << 15) | (addr & 0x7fff)) & 0x3fffff])
#endif

#define GET_BYTE(p) (*(uint8*)(p))

const uint8 *RomPtr(uint32_t addr);
static inline uint8 *RomPtr_RAM(uint16_t addr) { assert(addr < 0x2000); return g_ram + addr; }
static inline const uint8 *RomPtr_80(uint16_t addr) { return RomPtr(0x800000 | addr); }
static inline const uint8 *RomPtr_81(uint16_t addr) { return RomPtr(0x810000 | addr); }
static inline const uint8 *RomPtr_82(uint16_t addr) { return RomPtr(0x820000 | addr); }
static inline const uint8 *RomPtr_83(uint16_t addr) { return RomPtr(0x830000 | addr); }
static inline const uint8 *RomPtr_84(uint16_t addr) { return RomPtr(0x840000 | addr); }
static inline const uint8 *RomPtr_85(uint16_t addr) { return RomPtr(0x850000 | addr); }
static inline const uint8 *RomPtr_86(uint16_t addr) { return RomPtr(0x860000 | addr); }
static inline const uint8 *RomPtr_87(uint16_t addr) { return RomPtr(0x870000 | addr); }
static inline const uint8 *RomPtr_88(uint16_t addr) { return RomPtr(0x880000 | addr); }
static inline const uint8 *RomPtr_89(uint16_t addr) { return RomPtr(0x890000 | addr); }
static inline const uint8 *RomPtr_8A(uint16_t addr) { return RomPtr(0x8a0000 | addr); }
static inline const uint8 *RomPtr_8B(uint16_t addr) { return RomPtr(0x8b0000 | addr); }
static inline const uint8 *RomPtr_8C(uint16_t addr) { return RomPtr(0x8c0000 | addr); }
static inline const uint8 *RomPtr_8D(uint16_t addr) { return RomPtr(0x8d0000 | addr); }
static inline const uint8 *RomPtr_8E(uint16_t addr) { return RomPtr(0x8e0000 | addr); }
static inline const uint8 *RomPtr_8F(uint16_t addr) { return RomPtr(0x8f0000 | addr); }
static inline const uint8 *RomPtr_90(uint16_t addr) { return RomPtr(0x900000 | addr); }
static inline const uint8 *RomPtr_91(uint16_t addr) { return RomPtr(0x910000 | addr); }
static inline const uint8 *RomPtr_92(uint16_t addr) { return RomPtr(0x920000 | addr); }
static inline const uint8 *RomPtr_93(uint16_t addr) { return RomPtr(0x930000 | addr); }
static inline const uint8 *RomPtr_94(uint16_t addr) { return RomPtr(0x940000 | addr); }
static inline const uint8 *RomPtr_9B(uint16_t addr) { return RomPtr(0x9b0000 | addr); }
static inline const uint8 *RomPtr_A0(uint16_t addr) { return RomPtr(0xa00000 | addr); }
static inline const uint8 *RomPtr_A1(uint16_t addr) { return RomPtr(0xa10000 | addr); }
static inline const uint8 *RomPtr_A2(uint16_t addr) { return RomPtr(0xa20000 | addr); }
static inline const uint8 *RomPtr_A3(uint16_t addr) { return RomPtr(0xa30000 | addr); }
static inline const uint8 *RomPtr_A4(uint16_t addr) { return RomPtr(0xa40000 | addr); }
static inline const uint8 *RomPtr_A5(uint16_t addr) { return RomPtr(0xa50000 | addr); }
static inline const uint8 *RomPtr_A6(uint16_t addr) { return RomPtr(0xa60000 | addr); }
static inline const uint8 *RomPtr_A7(uint16_t addr) { return RomPtr(0xa70000 | addr); }
static inline const uint8 *RomPtr_A8(uint16_t addr) { return RomPtr(0xa80000 | addr); }
static inline const uint8 *RomPtr_A9(uint16_t addr) { return RomPtr(0xa90000 | addr); }
static inline const uint8 *RomPtr_AD(uint16_t addr) { return RomPtr(0xad0000 | addr); }
static inline const uint8 *RomPtr_B3(uint16_t addr) { return RomPtr(0xb30000 | addr); }
static inline const uint8 *RomPtr_B4(uint16_t addr) { return RomPtr(0xb40000 | addr); }
static inline const uint8 *RomPtr_B7(uint16_t addr) { return RomPtr(0xb70000 | addr); }
static inline const uint8 *RomPtrWithBank(uint8 bank, uint16_t addr) { return RomPtr((bank << 16) | addr); }
static inline const uint8 *RomBankBase(uint8 bank) { return RomPtr((bank << 16) + 0x8000) - 0x8000; }

void WriteReg(uint16 reg, uint8 value);
void WriteRegWord(uint16 reg, uint16 value);
uint16 ReadRegWord(uint16 reg);
uint8 ReadReg(uint16 reg);

typedef void RunFrameFunc(uint16 input, int run_what);
typedef void SyncAllFunc();

// Debug teleport support: when `active`, LoadFromLoadStation uses these values instead of
// the save station's, so a normal game load (game_state 6) builds any room at any position.
typedef struct RtlWarpLoad {
  bool active;
  uint16 warp_room, warp_door;           // not room_ptr/door_def_ptr: those are macros
  uint16 warp_screen_x, warp_screen_y;   // camera top-left
  uint16 warp_samus_x, warp_samus_y;     // absolute, in the room
} RtlWarpLoad;
extern RtlWarpLoad g_rtl_warp_load;

// 3DS port, WIDE view: pixels shown left and right of the 256 px view (0 = off; uneven
// next to a room edge). Widens the generic "on screen" checks that decide which enemies
// run and are drawn and when enemy projectiles, sprite objects and Samus's projectiles are
// dropped, so things in the margins behave as on screen.
extern uint16 g_rtl_wide_margin_left, g_rtl_wide_margin_right;
// 3DS port, WIDE view: the HUD lines (0-31) show the room under the HUD instead of black:
// the HUD IRQ keeps BG1, BG2 and sprites on there (BG3 has priority, BGMODE 9).
extern bool g_rtl_wide_hud_over_room;
// 3DS port, WIDE view: rows shown above and below the 224 (PIXEL PERFECT). Widens the
// sprite pieces' bottom cut (DrawSpritemap) and the enemies' top on-screen check.
extern uint16 g_rtl_wide_extra_top, g_rtl_wide_extra_bottom;
// Whether a sprite at screen x (the game's 16-bit sum, as in `((x + 128) & 0xFE00) == 0`) is drawn:
// -128 <= x < 384, widened by the WIDE margins (a margin may be wider than the 128 px the test allows
// on the left, 128 on the right). The original test with WIDE off.
static inline bool RtlSpriteXInRange(uint16 x) {
  const int16 v = (int16)x;
  return ((x + 128) & 0xFE00) == 0 || (v >= -128 - (int)g_rtl_wide_margin_left && v < 384 + (int)g_rtl_wide_margin_right);
}
// 3DS port, WIDE view: the power bomb's half-width for each table entry (the entry is the
// distance from the explosion's centre line), as computed before the window is cut to the
// screen's 0..255, so the margins can show the explosion's real outline.
extern uint8 g_rtl_pb_half_width[256];
// 3DS port, WIDE view: the last cone CalculateXrayHdmaTableInner (sm_91.c) drew into a
// window table (the X-ray scope, the security eyes' beam): its apex on the screen and its
// angles (SM's: 256 a turn, 0 up, 64 right), so the margins can show the cone the game cut
// to 0..255. `table` is the WRAM offset of the window table it filled (0x9800: the X-ray's,
// window 2; the eyes' window 1 otherwise). `fresh` is set there and cleared by the reader.
typedef struct { int16 x, y; uint16 center, half_width, table; bool fresh; } RtlXrayCone;
extern RtlXrayCone g_rtl_xray_cone;
extern uint16 *g_rtl_xray_out;
void RtlXrayBuildBlock(uint16 *out, uint16 r18, uint16 dst_r22, uint16 block, bool left);
// 3DS port, WIDE view: the room (room_ptr) in which an enemy last wrote its own tilemap to
// BG2 (Spore Spawn, Kraid, Mother Brain...): BG2 is not level background data there.
extern uint16 g_rtl_enemy_bg2_room;
// 3DS port, WIDE view: the full position of OAM entries drawn this frame by an object that
// said where it is. OAM X has 9 bits and Y 8, so with margins (and the HUD lines showing
// sprites) a piece far off one side reads as one on the other side, and a piece below the
// screen as one at the top. The X/Y the drawers get cannot be trusted for this: their high
// bits are often meaningless (Samus's X is -15153 for a piece at 207, the gunship's
// -15487 for 385), since only the low bits reach the PPU. So an object sets an anchor, its
// own screen position, and each piece it draws is the X mod 512 / Y mod 256 nearest to it.
// Entries drawn without an anchor stay kRtlOamUnknown (the renderer decodes the 9 bits).
enum { kRtlOamUnknown = -32768, kRtlOamHiddenY = 0x4000 };
extern int16 g_rtl_oam_x[128], g_rtl_oam_y[128];
extern int16 g_rtl_oam_anchor_x, g_rtl_oam_anchor_y;   // kRtlOamUnknown = none
void RtlOamXReset(void);
static inline void RtlOamSetAnchor(int x, int y) {
  g_rtl_oam_anchor_x = (int16)x;
  g_rtl_oam_anchor_y = (int16)y;
}
static inline void RtlOamClearAnchor(void) { g_rtl_oam_anchor_x = g_rtl_oam_anchor_y = kRtlOamUnknown; }
// 3DS port: the tilemap words the escape warnings wrote in this room: the typed letters
// (HandleTypewriterText_Ext: the Ceres self-destruct warning after Ridley, the Zebes escape's after
// Mother Brain) and Ceres' EMERGENCY and its rows (Ridley_Func_59, _62). They go straight into the
// room's layer tilemap, which WIDE's fill (source/sm_wide.c) rewrites from the level data every
// frame: that erased the text (#64). The fill leaves these words alone.
// g_rtl_typewriter_room is the room they belong to (room_ptr); another room means none.
enum { kRtlTypewriterMax = 256 };
extern uint16 g_rtl_typewriter_vram[kRtlTypewriterMax];
extern uint16 g_rtl_typewriter_count, g_rtl_typewriter_room;
// 3DS port, translated message boxes (source/game_text.c): called with 1 once a message
// box's tilemap is in VRAM (drawn, or rewritten by the save prompt's YES/NO toggle) and with
// 0 when it is gone. g_rtl_message_box_vram is the VRAM word address of its top border row.
// The game's RAM is left alone: only VRAM changes.
extern void (*g_rtl_message_box_hook)(int shown);
// 3DS port, map stations without the pause menu: when set, the game does not open its pause map once MAP DATA ACCESS
// COMPLETED. closes. It gives Samus back at once (as the end of that pause does), plays on, and calls this.
extern void (*g_rtl_map_station_hook)(void);
// 3DS port, one language for the game and the port (docs/PLAN.md P4.9): when set, OPTION MODE's
// ENGLISH TEXT / JAPANESE TEXT rows become one LANGUAGE entry (row 1; row 2 shows the language and
// the cursor skips it) that opens a list of the port's languages, a screen of its own
// (game_options_screen_index kRtlLanguageScreen). japanese_text_flag follows the language: set for
// the Japanese one, clear for any other. The text of both screens is drawn by the port
// (source/game_text_screens.c); the game's code only moves the cursor and blanks the list
// screen's rows. NULL: the game's own rows.
typedef struct {
  int (*count)(void);
  int (*current)(void);
  void (*choose)(int i);
  bool (*is_japanese)(int i);
} RtlLanguageMenu;
extern const RtlLanguageMenu *g_rtl_language_menu;
enum { kRtlLanguageScreen = 13, kRtlLanguageMaxShown = 10 };
// The tilemap row (16 px letters: this row and the next) of language i of n on the list screen:
// three rows apart like OPTION MODE's when they fit, two otherwise.
static inline int RtlLanguageMenuRow(int i, int n) { return n <= 6 ? 6 + 3 * i : 5 + 2 * i; }
// 3DS port, the control scheme in the game's own options (docs/modern-controls.md): when set,
// CONTROLLER SETTING MODE shows CLASSIC / MODERN in a fixed row under the title (kRtlCtlHeadRow; left
// and right switch it from any row) and under it a list of kRtlCtlShown rows that scrolls a row at a
// time: with CLASSIC the game's 7 button rows, END and RESET TO DEFAULT (the game's own functions
// assign, check and reset); with MODERN 10 rows with the modern scheme's buttons, then END: a
// face button pressed on a row that can be changed goes to `assign` (the frontend's table). The game's code moves g_rtl_ctl_cursor / g_rtl_ctl_top and the cursor
// sprite; the rows are drawn by the port (source/game_text_screens.c) while g_rtl_controls_row_shown.
// NULL: the game's own screen.
typedef struct {
  bool (*modern)(void);
  void (*set_modern)(bool on);
  // MODERN: row 0..9 of the list, button 0 A, 1 B, 2 X, 3 Y, 4 ZL, 5 ZR. False: that row does not take it.
  bool (*assign)(int row, int face);
  // MODERN: ZL (4) or ZR (5) pressed this frame (they never reach the joypad), else -1. NULL: none.
  int (*trigger)(void);
} RtlControlsMenu;
extern const RtlControlsMenu *g_rtl_controls_menu;
// 3DS port (#70): called when the player changes the game's own settings in OPTION MODE: CONTROLLER SETTING
// left with its buttons written back, or set to the defaults, and a SPECIAL SETTING toggled. The port keeps
// them as its settings; anything else that changes them (a save file, a save state) is not the player's
// choice. NULL: nothing.
extern void (*g_rtl_game_settings_changed)(void);
// The CONTROLLER SETTING screen's own copy of the buttons, rebuilt from button_config_* (after the port
// put its settings back over a save state that was made on that screen).
void RtlReloadControllerOptions(void);
extern bool g_rtl_controls_row_shown;
extern int g_rtl_ctl_cursor, g_rtl_ctl_top;
enum { kRtlCtlHeadRow = 5, kRtlCtlRow0 = 8, kRtlCtlPitch = 3, kRtlCtlShown = 7, kRtlCtlClassicCount = 9, kRtlCtlModernCount = 11 };
static inline int RtlCtlCount(bool modern) { return modern ? kRtlCtlModernCount : kRtlCtlClassicCount; }
// A button's icon on that screen, 3x2 tilemap words: 0 X, 1 A, 2 B, 3 SELECT, 4 Y, 5 L, 6 R.
const uint16 *RtlCtlButtonIcon(int button);
// The button (as above) the original's action 0..6 (SHOT .. ANGLE DOWN) is set to.
int RtlCtlBinding(int action);
// 3DS port: a HUD item (0 none, 1 missiles, 2 supers, 3 power bombs, 4 grapple, 5 X-ray) asked
// for by the frontend (a tap on the bottom screen; one day a button of a modern control scheme).
// HandleSwitchingHudSelection takes it in the next game frame as if SELECT had landed on it: an
// item the game would skip (no ammo, not equipped) leaves the selection as it was. `frame` is
// nmi_frame_counter_word when it was asked; a request not taken within 2 frames (the game was not
// handling the HUD selection: a cutscene, the pause menu) is dropped. item < 0 = none.
// keep_charge: the beam charge (flare_counter) survives the switch, which the game's switch handlers
// clear (the modern controls' charge beam combo, #66: the power bomb selected on a full charge).
typedef struct { int8 item; uint16 frame; bool keep_charge; } RtlHudSelect;
extern RtlHudSelect g_rtl_hud_select;
// 3DS port: the intro skipped from the frontend (source/intro_skip.c). Set while game_state is the
// intro (0x1E); its next frame goes straight to black and on as if the intro had ended
// (kRtlIntroSkipCeres: the new game in Ceres) or as if Ceres had been escaped (kRtlIntroSkipZebes:
// the landing on Zebes, saved so). Cleared when taken; ignored in any other game state.
enum { kRtlIntroSkipNone, kRtlIntroSkipCeres, kRtlIntroSkipZebes };
extern int g_rtl_intro_skip;
// 3DS port, an option (OPTIONS -> PLAY -> CHARGE PULLS DROPS, off by default): while the charge beam charges, the
// health and ammo enemies drop that are near Samus fly to her and are picked up as if touched.
extern bool g_rtl_charge_pull;
// 3DS port, an option (OPTIONS -> PLAY -> HEAVY PHYSICS, off by default, #65): the values of Super Metroid
// Redux's optional "Heavy Physics" patch (ShadowOne333, code/Optional/HeavyPhysicsRedux.asm, after GBA
// Style's), a Samus who falls about twice as fast, as in Zero Mission: more gravity in air, a higher top
// falling speed, stronger jumps, wall jumps and bomb jumps, more air control, bombs that go off sooner.
// The wall jump is the port's own: as high as this option's jump and pushed off at most 2 px a frame, as
// in Zero Mission (Redux's rose higher and pushed Samus far off the wall, #65).
// RtlHeavyPhysics: on, and not in a title screen demo, whose inputs were recorded with the original's.
extern bool g_rtl_heavy_physics;
bool RtlHeavyPhysics(void);
// 3DS port, an option (OPTIONS -> PLAY -> REDUX, off by default, P4.26): Super Metroid Redux's changes to the
// game itself (ShadowOne333's hack; its values, the port's own code, sm_redux.c): missile doors that open with
// one missile, faster doors and door transitions, message boxes that a button closes after half a second,
// a sound instead of the fanfare for the expansions (tanks, missiles, super missiles, power bombs), faster
// elevators, missile stations that reload every weapon; and Redux's moves: RESPIN (AIR SPIN on), QUICK MORPH (item cancel +
// down), BOMB SKIP (down held), SPEED BALL (the spring ball runs), Space Jump's wider window and in liquids, the wall jump
// found 2 px further, super missile recoil, SPARK RESTART, the speed booster charged twice as fast and kept through a spin's
// turn, the fall's speed and the run's on landing; and a power bomb reveals a super missile block, Screw Attack (shinespark,
// speed booster) goes through a frozen enemy and thaws it, the X-ray opens at once, wider (26) and turns twice as fast. Heavy physics stay their own option (in Redux too).
// RtlRedux: on, and not in a title screen demo. RtlRedux_SyncRom: puts Redux's ROM data in or takes it out
// as RtlRedux changes, once a frame (RtlRunFrame).
extern bool g_rtl_redux;
bool RtlRedux(void);
void RtlRedux_SyncRom(void);
// REDUX in the item lists: plays the sound of an expansion instead of its fanfare (true: the fanfare is not
// queued); RtlRedux_TakeExpansionSound: true once after it, the room's music then not restarted.
bool RtlRedux_ExpansionSound(const uint8 *plmp);
bool RtlRedux_TakeExpansionSound(void);
// 3DS port, an option (OPTIONS -> PLAY -> AIR SPIN, off by default, #68): as in Zero Mission, the jump button
// pressed in the air during a plain jump or a fall (neither up, down nor an aim button held) starts a spin
// jump with the speed Samus has: no new jump. So a fall or a jump without a run can end in a wall jump.
// RtlAirSpin: on, and not in a title screen demo.
extern bool g_rtl_air_spin;
bool RtlAirSpin(void);
// 3DS port, an option (OPTIONS -> PLAY -> AUTO SPACE JUMP, off by default, #73): with Space Jump, the jump button
// held in a spin jump counts as a new press on the first frame the game accepts one (falling, inside its speed
// window, Samus_Movement_03_SpinJumping), so holding it climbs without tapping in rhythm, as in the Zero Mission
// port. RtlAutoSpaceJump: on, and not in a title screen demo.
extern bool g_rtl_auto_space_jump;
bool RtlAutoSpaceJump(void);
// 3DS port: items and beams to equip or unequip, asked for by the frontend (a long press on the
// bottom screen's STATUS tab), as the pause menu's equipment screen would: GameState_8_MainGameplay
// takes it at the start of its next frame, toggles only what Samus has and the equipment screen
// lists (not the grapple or the X-ray; no beam while the hyper beam is on), keeps Spazer and Plasma
// apart, then refreshes Samus and the beam as unpausing does (SamusFunc_E633,
// UpdateBeamTilesAndPalette). `frame` is nmi_frame_counter_word when asked; a request not taken
// within 2 frames (no gameplay: a door, the pause menu) is dropped.
typedef struct { uint16 items, beams, frame; } RtlEquipToggle;
extern RtlEquipToggle g_rtl_equip_toggle;
// 3DS port, modern controls (source/modern_controls.c, docs/modern-controls.md). g_rtl_hud_marked:
// bit n = HUD item n is drawn as marked (BG3 palette 0, amber) while it is not the selected one; 0 with the
// original controls. g_rtl_hud_quiet: no click when the selection changes (the modern buttons change
// it on every press); g_rtl_hud_click: one click, asked for when the marked item changes. All of it
// is C state, never WRAM: the game's RAM keeps only what a SNES pad could produce.
extern uint8 g_rtl_hud_marked;
extern bool g_rtl_hud_quiet, g_rtl_hud_click;
extern uint16 g_rtl_message_box_vram;
// 3DS port, WIDE view: OAM entries that belong to the HUD (the Ceres escape timer). The
// view leans off a room edge while the HUD keeps its place on the screen, so the renderer
// moves these with the HUD. Set while g_rtl_oam_hud_drawing is (DrawTimer).
extern uint8 g_rtl_oam_hud[128];
extern bool g_rtl_oam_hud_drawing;
// What the renderer reads: g_rtl_oam_x/y/hud of the OAM the NMI last uploaded
// (RtlOamShown). While a door transition scrolls, the game frame that started it waits
// mid-way: its start reset the tags, but OAM in RAM (and so in the PPU) still holds the last
// finished frame's entries. The Ceres timer then lost its HUD tag and scrolled with the
// door (issue #15). So the copy is taken only once a frame has rebuilt OAM
// (ClearUnusedOam sets g_rtl_oam_built).
extern int16 g_rtl_oam_shown_x[128], g_rtl_oam_shown_y[128];
extern uint8 g_rtl_oam_shown_hud[128];
extern bool g_rtl_oam_built;
void RtlOamShown(void);
// The entry at OAM byte offset `idx` was written with X `x` and Y `y` (the 8 bits stored);
// `hidden`: the drawer parked it off-screen on purpose.
static inline void RtlOamTag(int idx, int x, int y, bool hidden) {
  const int i = (idx >> 2) & 127;
  g_rtl_oam_hud[i] = g_rtl_oam_hud_drawing;
  if (g_rtl_oam_anchor_x == kRtlOamUnknown) {
    g_rtl_oam_x[i] = g_rtl_oam_y[i] = kRtlOamUnknown;
    return;
  }
  int dx = (x - g_rtl_oam_anchor_x) & 0x1ff, dy = (y - g_rtl_oam_anchor_y) & 0xff;
  if (dx >= 256) dx -= 512;
  if (dy >= 128) dy -= 256;
  g_rtl_oam_x[i] = (int16)(g_rtl_oam_anchor_x + dx);
  g_rtl_oam_y[i] = hidden ? kRtlOamHiddenY : (int16)(g_rtl_oam_anchor_y + dy);
}

void RtlReset(int mode);
void RtlSetupEmuCallbacks(uint8 *emu_ram, RunFrameFunc *func, SyncAllFunc *sync_all);
void RtlClearKeyLog();
void RtlStopReplay();

enum {
  kSaveLoad_Save = 1,
  kSaveLoad_Load = 2,
  kSaveLoad_Replay = 3,
};

bool RtlSaveLoad(int cmd, int slot);
bool RtlSaveLoadFile(int cmd, const char *name, int slot);
void RtlCheat(char c);
void RtlApuLock();
void RtlApuUnlock();
// Small lock for the APU port queue only (see RtlPushApuState).
void RtlApuQueueLock();
void RtlApuQueueUnlock();
void RtlApuUpload(const uint8 *p);
void RtlRenderAudio(int16 *audio_buffer, int samples, int channels);
void RtlPushApuState();
bool RtlRunFrame(int inputs);
void RtlReadSram();
void RtlWriteSram();
bool RtlSaveSnapshot(const char *filename, bool saving_with_bug);
// 3DS port: the same state as RtlSaveSnapshot writes, into `out` (a ByteArray from util.h), for a file written elsewhere.
struct ByteArray;
bool RtlSaveSnapshotToMemory(struct ByteArray *out);
void RtlUpdateSnesPatchForBugfix();
extern uint16 currently_installed_bug_fix_counter;

uint16 Mult8x8(uint8 a, uint8 b);
uint16 SnesDivide(uint16 a, uint8 b);
uint16 SnesModulus(uint16 a, uint8 b);

typedef struct SpcPlayer SpcPlayer;
extern SpcPlayer *g_spc_player;

enum {
  kJoypadL_A = 0x80,
  kJoypadL_X = 0x40,
  kJoypadL_L = 0x20,
  kJoypadL_R = 0x10,

  kJoypadH_B = 0x80,
  kJoypadH_Y = 0x40,
  kJoypadH_Select = 0x20,
  kJoypadH_Start = 0x10,

  kJoypadH_Up = 0x8,
  kJoypadH_Down = 0x4,
  kJoypadH_Left = 0x2,
  kJoypadH_Right = 0x1,

  kJoypadH_AnyDir = 0xf,
};

struct OamEnt;
struct VramWriteEntry;


PairU16 MakePairU16(uint16 k, uint16 j);

#define kPoseParams ((SamusPoseParams*)RomFixedPtr(0x91b629))
#define kAtmosphericGraphicAnimationTimers ((uint16*)RomFixedPtr(0x908b93))
#define kAtmosphericTypeNumFrames ((uint16*)RomFixedPtr(0x908bef))
#define g_off_908BFF ((uint16*)RomFixedPtr(0x908bff))
#define g_stru_90A83A ((DisableMinimapAndMarkBossRoomAsExploredEnt*)RomFixedPtr(0x90a83a))
#define kPlayerPoseToPtr ((uint16*)RomFixedPtr(0x90c7df))
#define kDrawArmCannon_Tab2 ((uint16*)RomFixedPtr(0x90c7a5))
extern const int16 kSinCosTable8bit_Sext[320];
#define kPoseTransitionTable ((uint16*)RomFixedPtr(0x919ee2))
#define kDemoSetDefPtrs ((uint16*)RomFixedPtr(0x918885))
#define kSpeedBoostToCtr ((uint16*)RomFixedPtr(0x91b61f))
#define kSpeedBoostToAnimFramePtr ((uint16 *)RomFixedPtr(0x91B5DE))
#define kSamusPoseToBaseSpritemapIndexTop ((uint16*)RomFixedPtr(0x929263))
#define kSamusPoseToBaseSpritemapIndexBottom ((uint16*)RomFixedPtr(0x92945d))
#define kSamusAnimationDelayData ((uint16*)RomFixedPtr(0x91b010))
#define kCommonEnemySpeeds_Linear ((uint16*)RomFixedPtr(0xa28187))
#define kCommonEnemySpeeds_Quadratic ((uint16*)RomFixedPtr(0xa2838f))
#define kCommonEnemySpeeds_Quadratic32 ((uint32*)RomFixedPtr(0xa0cbc7))
#define kSine16bit ((uint16*)RomFixedPtr(0xa0b1c3))
#define kTanTable ((uint16*)RomFixedPtr(0x91c9d4))

void CallEnemyAi(uint32 ea);
void CallEnemyPreInstr(uint32 ea);
const uint16 *CallEnemyInstr(uint32 ea, uint16 k, const uint16 *jp);

void CalculateBlockContainingPixelPos(uint16 xpos, uint16 ypos);

/* 148 */
typedef enum SnesRegs {
  INIDISP = 0x2100,
  OBSEL = 0x2101,
  OAMADDL = 0x2102,
  OAMADDH = 0x2103,
  OAMDATA = 0x2104,
  BGMODE = 0x2105,
  MOSAIC = 0x2106,
  BG1SC = 0x2107,
  BG2SC = 0x2108,
  BG3SC = 0x2109,
  BG4SC = 0x210A,
  BG12NBA = 0x210B,
  BG34NBA = 0x210C,
  BG1HOFS = 0x210D,
  BG1VOFS = 0x210E,
  BG2HOFS = 0x210F,
  BG2VOFS = 0x2110,
  BG3HOFS = 0x2111,
  BG3VOFS = 0x2112,
  BG4HOFS = 0x2113,
  BG4VOFS = 0x2114,
  VMAIN = 0x2115,
  VMADDL = 0x2116,
  VMADDH = 0x2117,
  VMDATAL = 0x2118,
  VMDATAH = 0x2119,
  M7SEL = 0x211A,
  M7A = 0x211B,
  M7B = 0x211C,
  M7C = 0x211D,
  M7D = 0x211E,
  M7X = 0x211F,
  M7Y = 0x2120,
  CGADD = 0x2121,
  CGDATA = 0x2122,
  W12SEL = 0x2123,
  W34SEL = 0x2124,
  WOBJSEL = 0x2125,
  WH0 = 0x2126,
  WH1 = 0x2127,
  WH2 = 0x2128,
  WH3 = 0x2129,
  WBGLOG = 0x212A,
  WOBJLOG = 0x212B,
  TM = 0x212C,
  TS = 0x212D,
  TMW = 0x212E,
  TSW = 0x212F,
  CGWSEL = 0x2130,
  CGADSUB = 0x2131,
  COLDATA = 0x2132,
  SETINI = 0x2133,
  MPYL = 0x2134,
  MPYM = 0x2135,
  MPYH = 0x2136,
  SLHV = 0x2137,
  RDOAM = 0x2138,
  RDVRAML = 0x2139,
  RDVRAMH = 0x213A,
  RDCGRAM = 0x213B,
  OPHCT = 0x213C,
  OPVCT = 0x213D,
  STAT77 = 0x213E,
  STAT78 = 0x213F,
  APUI00 = 0x2140,
  APUI01 = 0x2141,
  APUI02 = 0x2142,
  APUI03 = 0x2143,
  WMDATA = 0x2180,
  WMADDL = 0x2181,
  WMADDM = 0x2182,
  WMADDH = 0x2183,
  JOYA = 0x4016,
  JOYB = 0x4017,
  NMITIMEN = 0x4200,
  WRIO = 0x4201,
  WRMPYA = 0x4202,
  WRMPYB = 0x4203,
  WRDIVL = 0x4204,
  WRDIVH = 0x4205,
  WRDIVB = 0x4206,
  HTIMEL = 0x4207,
  HTIMEH = 0x4208,
  VTIMEL = 0x4209,
  VTIMEH = 0x420A,
  MDMAEN = 0x420B,
  HDMAEN = 0x420C,
  MEMSEL = 0x420D,
  RDNMI = 0x4210,
  TIMEUP = 0x4211,
  HVBJOY = 0x4212,
  RDIO = 0x4213,
  RDDIVL = 0x4214,
  RDDIVH = 0x4215,
  RDMPYL = 0x4216,
  RDMPYH = 0x4217,
  JOY1L = 0x4218,
  JOY1H = 0x4219,
  JOY2L = 0x421A,
  JOY2H = 0x421B,
  JOY3L = 0x421C,
  JOY3H = 0x421D,
  JOY4L = 0x421E,
  JOY4H = 0x421F,
  DMAP0 = 0x4300,
  BBAD0 = 0x4301,
  A1T0L = 0x4302,
  A1T0H = 0x4303,
  A1B0 = 0x4304,
  DAS0L = 0x4305,
  DAS0H = 0x4306,
  DAS00 = 0x4307,
  A2A0L = 0x4308,
  A2A0H = 0x4309,
  NTRL0 = 0x430A,
  UNUSED0 = 0x430B,
  MIRR0 = 0x430F,
  DMAP1 = 0x4310,
  BBAD1 = 0x4311,
  A1T1L = 0x4312,
  A1T1H = 0x4313,
  A1B1 = 0x4314,
  DAS1L = 0x4315,
  DAS1H = 0x4316,
  DAS10 = 0x4317,
  A2A1L = 0x4318,
  A2A1H = 0x4319,
  NTRL1 = 0x431A,
  UNUSED1 = 0x431B,
  MIRR1 = 0x431F,
  DMAP2 = 0x4320,
  BBAD2 = 0x4321,
  A1T2L = 0x4322,
  A1T2H = 0x4323,
  A1B2 = 0x4324,
  DAS2L = 0x4325,
  DAS2H = 0x4326,
  DAS20 = 0x4327,
  A2A2L = 0x4328,
  A2A2H = 0x4329,
  NTRL2 = 0x432A,
  UNUSED2 = 0x432B,
  MIRR2 = 0x432F,
  DMAP3 = 0x4330,
  BBAD3 = 0x4331,
  A1T3L = 0x4332,
  A1T3H = 0x4333,
  A1B3 = 0x4334,
  DAS3L = 0x4335,
  DAS3H = 0x4336,
  DAS30 = 0x4337,
  A2A3L = 0x4338,
  A2A3H = 0x4339,
  NTRL3 = 0x433A,
  UNUSED3 = 0x433B,
  MIRR3 = 0x433F,
  DMAP4 = 0x4340,
  BBAD4 = 0x4341,
  A1T4L = 0x4342,
  A1T4H = 0x4343,
  A1B4 = 0x4344,
  DAS4L = 0x4345,
  DAS4H = 0x4346,
  DAS40 = 0x4347,
  A2A4L = 0x4348,
  A2A4H = 0x4349,
  NTRL4 = 0x434A,
  UNUSED4 = 0x434B,
  MIRR4 = 0x434F,
  DMAP5 = 0x4350,
  BBAD5 = 0x4351,
  A1T5L = 0x4352,
  A1T5H = 0x4353,
  A1B5 = 0x4354,
  DAS5L = 0x4355,
  DAS5H = 0x4356,
  DAS50 = 0x4357,
  A2A5L = 0x4358,
  A2A5H = 0x4359,
  NTRL5 = 0x435A,
  UNUSED5 = 0x435B,
  MIRR5 = 0x435F,
  DMAP6 = 0x4360,
  BBAD6 = 0x4361,
  A1T6L = 0x4362,
  A1T6H = 0x4363,
  A1B6 = 0x4364,
  DAS6L = 0x4365,
  DAS6H = 0x4366,
  DAS60 = 0x4367,
  A2A6L = 0x4368,
  A2A6H = 0x4369,
  NTRL6 = 0x436A,
  UNUSED6 = 0x436B,
  MIRR6 = 0x436F,
  DMAP7 = 0x4370,
  BBAD7 = 0x4371,
  A1T7L = 0x4372,
  A1T7H = 0x4373,
  A1B7 = 0x4374,
  DAS7L = 0x4375,
  DAS7H = 0x4376,
  DAS70 = 0x4377,
  A2A7L = 0x4378,
  A2A7H = 0x4379,
  NTRL7 = 0x437A,
  UNUSED7 = 0x437B,
  MIRR7 = 0x437F,
} SnesRegs;
