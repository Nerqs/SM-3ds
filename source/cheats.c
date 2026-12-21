#include "cheats.h"

#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/variables.h"

Cheats g_cheats;

const SmFlag kSmItems[kSmItemCount] = {
  { 0x0001, "VARIA" },  { 0x0020, "GRAV" },   { 0x0004, "MORPH" }, { 0x1000, "BOMB" },
  { 0x0100, "HIJUMP" }, { 0x0200, "SPACE" },  { 0x2000, "SPEED" }, { 0x0008, "SCREW" },
  { 0x0002, "SPRING" }, { 0x4000, "GRAPPL" }, { 0x8000, "XRAY" },
};

const SmFlag kSmBeams[kSmBeamCount] = {
  { 0x1000, "CHARGE" }, { 0x0002, "ICE" }, { 0x0001, "WAVE" }, { 0x0004, "SPAZER" }, { 0x0008, "PLASMA" },
};

const char *const kSmAreaNames[8] = {
  "Crateria", "Brinstar", "Norfair", "Wrecked Ship", "Maridia", "Tourian", "Ceres", "Debug",
};

enum {
  kMaxMissiles = 230,
  kMaxSupers = 50,
  kMaxPowerBombs = 50,
  kMaxEnergy = 1499,    // 99 + 14 tanks * 100
  kMaxReserve = 400,    // 4 reserve tanks
  kBeamSpazer = 0x0004,
  kBeamPlasma = 0x0008,
};

// Capacities before MAX was switched on.
static struct { uint16_t health, reserve, missiles, supers, power_bombs, reserve_mode; } g_before_max;

bool Cheats_InGameplay(void) {
  // 0x08 main gameplay, 0x09-0x0B door transitions, 0x0C-0x12 pause menu.
  return game_state >= 0x08 && game_state <= 0x12;
}

static void RefillEnergy(void) {
  if (samus_max_health) samus_health = samus_max_health;
  if (samus_max_reserve_health) samus_reserve_health = samus_max_reserve_health;
}

static void RefillAmmo(void) {
  samus_missiles = samus_max_missiles;
  samus_super_missiles = samus_max_super_missiles;
  samus_power_bombs = samus_max_power_bombs;
}

// Damage can kill within the same frame that dealt it, so refill both before
// the frame (covers anything that would leave us at or below zero) and after it.
void Cheats_BeforeFrame(void) {
  if (!Cheats_InGameplay()) return;
  if (g_cheats.invincible) RefillEnergy();
  if (g_cheats.max_mode) RefillAmmo();
}

void Cheats_AfterFrame(void) {
  Cheats_BeforeFrame();
}

bool Cheats_ToggleItem(int index) {
  if (!Cheats_InGameplay() || index < 0 || index >= kSmItemCount) return false;
  const uint16_t m = kSmItems[index].mask;
  if (equipped_items & m) {
    collected_items &= ~m;
    equipped_items &= ~m;
  } else {
    collected_items |= m;
    equipped_items |= m;
  }
  return true;
}

bool Cheats_ToggleBeam(int index) {
  if (!Cheats_InGameplay() || index < 0 || index >= kSmBeamCount) return false;
  const uint16_t m = kSmBeams[index].mask;
  if (equipped_beams & m) {
    collected_beams &= ~m;
    equipped_beams &= ~m;
    return true;
  }
  collected_beams |= m;
  if (m == kBeamSpazer) equipped_beams &= ~kBeamPlasma;
  if (m == kBeamPlasma) equipped_beams &= ~kBeamSpazer;
  equipped_beams |= m;
  return true;
}

static void Clamp(uint16_t *cur, uint16_t max) {
  if (*cur > max) *cur = max;
}

bool Cheats_SetMax(bool on) {
  if (!Cheats_InGameplay() || on == g_cheats.max_mode) return false;
  if (on) {
    g_before_max.health = samus_max_health;
    g_before_max.reserve = samus_max_reserve_health;
    g_before_max.missiles = samus_max_missiles;
    g_before_max.supers = samus_max_super_missiles;
    g_before_max.power_bombs = samus_max_power_bombs;
    g_before_max.reserve_mode = reserve_health_mode;
    samus_max_health = kMaxEnergy;
    samus_max_reserve_health = kMaxReserve;
    samus_max_missiles = kMaxMissiles;
    samus_max_super_missiles = kMaxSupers;
    samus_max_power_bombs = kMaxPowerBombs;
    if (!reserve_health_mode) reserve_health_mode = 1;   // auto-use, as a normal pickup sets it
    RefillEnergy();
    RefillAmmo();
  } else {
    samus_max_health = g_before_max.health;
    samus_max_reserve_health = g_before_max.reserve;
    samus_max_missiles = g_before_max.missiles;
    samus_max_super_missiles = g_before_max.supers;
    samus_max_power_bombs = g_before_max.power_bombs;
    reserve_health_mode = g_before_max.reserve_mode;
    Clamp(&samus_health, samus_max_health);
    Clamp(&samus_reserve_health, samus_max_reserve_health);
    Clamp(&samus_missiles, samus_max_missiles);
    Clamp(&samus_super_missiles, samus_max_super_missiles);
    Clamp(&samus_power_bombs, samus_max_power_bombs);
  }
  g_cheats.max_mode = on;
  return true;
}

bool Cheats_GiveAll(void) {
  if (!Cheats_InGameplay()) return false;
  for (int i = 0; i < kSmItemCount; i++) {
    collected_items |= kSmItems[i].mask;
    equipped_items |= kSmItems[i].mask;
  }
  for (int i = 0; i < kSmBeamCount; i++)
    collected_beams |= kSmBeams[i].mask;
  equipped_beams = (equipped_beams & ~kBeamSpazer) | 0x1000 | 0x0002 | 0x0001 | kBeamPlasma;
  return true;
}

bool Hud_RequestSelect(int item) {
  if (game_state != 0x08 || item < kSmHudNone || item > kSmHudXray) return false;
  g_rtl_hud_select.frame = nmi_frame_counter_word;
  g_rtl_hud_select.item = (int8)item;
  g_rtl_hud_select.keep_charge = false;
  return true;
}

bool Hud_RequestSelectKeepCharge(int item) {
  if (!Hud_RequestSelect(item)) return false;
  g_rtl_hud_select.keep_charge = true;
  return true;
}

bool Equip_RequestToggle(uint16_t items, uint16_t beams) {
  if (game_state != 0x08 || !(items | beams)) return false;
  // Added to one still waiting (several while the game is held), Spazer and Plasma never both.
  uint16_t want = Equip_Beams() ^ beams;
  if ((beams & kBeamSpazer) && (want & kBeamSpazer)) want &= ~kBeamPlasma;
  if ((beams & kBeamPlasma) && (want & kBeamPlasma)) want &= ~kBeamSpazer;
  g_rtl_equip_toggle.items = (Equip_Items() ^ items) ^ equipped_items;
  g_rtl_equip_toggle.beams = want ^ equipped_beams;
  g_rtl_equip_toggle.frame = nmi_frame_counter_word;
  return true;
}

static bool Fresh(uint16_t frame) { return (uint16_t)(nmi_frame_counter_word - frame) <= 2; }

int Hud_Selected(void) {
  return g_rtl_hud_select.item >= 0 && Fresh(g_rtl_hud_select.frame) ? g_rtl_hud_select.item : hud_item_index;
}

uint16_t Equip_Items(void) { return equipped_items ^ (Fresh(g_rtl_equip_toggle.frame) ? g_rtl_equip_toggle.items : 0); }
uint16_t Equip_Beams(void) { return equipped_beams ^ (Fresh(g_rtl_equip_toggle.frame) ? g_rtl_equip_toggle.beams : 0); }

bool Hud_UseReserve(void) {
  if (game_state != 0x08 || reserve_health_mode != 2 || !samus_reserve_health || samus_health >= samus_max_health) return false;
  const uint16_t room = samus_max_health - samus_health, n = samus_reserve_health < room ? samus_reserve_health : room;
  samus_health += n;
  samus_reserve_health -= n;
  return true;
}

bool Pause_Allowed(void) {
  return game_state == 0x08 && !power_bomb_flag && !time_is_frozen_flag && !door_transition_flag_enemies && area_index != 6 &&
         samus_health != 0;
}

bool Equip_CanToggleItem(uint16_t mask) { return (collected_items & mask) && !(mask & 0xC000); }
bool Equip_CanToggleBeam(uint16_t mask) { return (collected_beams & mask) != 0; }

bool Hud_ToggleReserveMode(void) {
  if (game_state != 0x08 || !samus_max_reserve_health) return false;
  if (reserve_health_mode == 1) {
    // EquipmentScreenHudReserveAutoTilemap_Off: blank the AUTO mark; in AUTO HandleHudTilemap draws it every frame.
    reserve_health_mode = 2;
    static const uint8_t kAutoMarkCells[] = { 8, 9, 40, 41, 72, 73 };
    for (unsigned i = 0; i < sizeof(kAutoMarkCells); i++) hud_tilemap[kAutoMarkCells[i]] = 0x2C0F;
  } else {
    reserve_health_mode = 1;
  }
  return true;
}
