// Debug cheats that write straight into the game's RAM.
//
// They act on the native game state (g_ram), so they need no ROM patching and
// work the same on the console as on the PC build. All of them do nothing
// outside of gameplay, so a stray tap at the title screen cannot corrupt the
// save-file loading.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
  bool invincible;   // GOD: energy and reserves are refilled around every frame
  bool max_mode;     // MAX: capacities at their maximum and ammo refilled every frame
} Cheats;

extern Cheats g_cheats;

typedef struct {
  uint16_t mask;
  const char *name;   // up to 6 characters, to fit the status grid
} SmFlag;

// Bits of collected_items / equipped_items and collected_beams / equipped_beams.
enum { kSmItemCount = 11, kSmBeamCount = 5 };
extern const SmFlag kSmItems[kSmItemCount];
extern const SmFlag kSmBeams[kSmBeamCount];
extern const char *const kSmAreaNames[8];

// True while the game is running a room (including doors and the pause menu),
// false at the title, file select, death and ending.
bool Cheats_InGameplay(void);

// Called by the main loop around RtlRunFrame.
void Cheats_BeforeFrame(void);
void Cheats_AfterFrame(void);

// The actions below return false (and do nothing) outside of gameplay.

// Items and beams: missing -> collected and equipped -> missing. Spazer and Plasma
// are never equipped together (the game's beam tables have no such combination).
bool Cheats_ToggleItem(int index);
bool Cheats_ToggleBeam(int index);

// MAX on: remembers the current capacities, then 14 energy tanks, 4 reserve tanks,
// 230/50/50 ammo, kept full. MAX off: gives the remembered capacities back.
bool Cheats_SetMax(bool on);

// Every item and beam, collected and equipped (Plasma rather than Spazer). Capacities
// are MAX's job.
bool Cheats_GiveAll(void);

// Not a cheat: what SELECT does, for a tap on the bottom screen (and one day the buttons of a
// modern control scheme, issue #32). Asks the game to select `item` in its next frame
// (g_rtl_hud_select): one it would skip with SELECT (no ammo, not equipped) is left alone.
// False outside of a room.
enum { kSmHudNone, kSmHudMissiles, kSmHudSupers, kSmHudPowerBombs, kSmHudGrapple, kSmHudXray };
bool Hud_RequestSelect(int item);
// The same, keeping the beam charge the game's switch would clear (#66, the charge beam combo).
bool Hud_RequestSelectKeepCharge(int item);

// Not a cheat: the pause menu's equipment screen, for a long press on the bottom screen. Asks the
// game to switch these items / beams on or off (masks of equipped_items / equipped_beams) in its
// next frame (g_rtl_equip_toggle), with that screen's rules. False outside of a room.
bool Equip_RequestToggle(uint16_t items, uint16_t beams);
// Whether the equipment screen lets this item / beam be switched (collected; not the grapple or the X-ray).
bool Equip_CanToggleItem(uint16_t mask);
bool Equip_CanToggleBeam(uint16_t mask);

// The reserve tanks' mode, AUTO <-> MANUAL, as the pause menu's tanks screen switches it (the HUD's
// AUTO mark goes with it). False outside of a room or without reserve tanks.
bool Hud_ToggleReserveMode(void);
// The reserve tanks poured into the energy, as that screen does in MANUAL. Only with the game held by START
// (BottomUi_StartPaused): nothing of the game runs then. False when there is nothing to pour or no room.
bool Hud_UseReserve(void);

// What is selected and equipped, with what was asked for and not taken yet (with the game held by START the requests wait
// for its next frame).
int Hud_Selected(void);
uint16_t Equip_Items(void);
uint16_t Equip_Beams(void);

// Whether START would open the pause menu now (Samus_PauseCheck's conditions: in a room, no door, no power bomb, not in Ceres).
bool Pause_Allowed(void);
