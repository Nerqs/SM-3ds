#include "sm_map.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/funcs.h"
#include "src/variables.h"

enum { kMaxRooms = 320 };

static SmRoom g_rooms[kMaxRooms];
static int g_room_count;
static bool g_scanned;

// ROM addresses: the pause-menu map tilemap table (3-byte pointers, one per area).
#define kPauseMenuMapTilemaps 0x82964A
// Pause-screen map tile graphics (4bpp, loaded to BG1's character base) and palettes.
#define kPauseScreenTiles 0xB68000
#define kPauseScreenPalettes 0xB6F000

static uint16_t Word(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// The first word after a room header is the first room-state condition; these are
// the condition routines the game uses, which tells a real header from noise.
static bool IsStateCondition(uint16_t w) {
  switch (w) {
  case 0xE5E6: case 0xE5EB: case 0xE5FF: case 0xE612: case 0xE629:
  case 0xE640: case 0xE652: case 0xE669: case 0xE676:
    return true;
  }
  return false;
}

void SmMap_Init(void) {
  if (g_scanned) return;
  g_scanned = true;
  g_room_count = 0;
  // Room headers are 11 bytes (RoomDefHeader) followed by the state list. Scan the
  // whole bank for that shape; 262 headers come out, matching the game's rooms.
  for (uint32_t a = 0x8000; a + 13 <= 0x10000 && g_room_count < kMaxRooms; a++) {
    const uint8_t *h = RomPtr(0x8F0000 | a);
    const uint8_t area = h[1], x = h[2], y = h[3], w = h[4], hh = h[5];
    const uint16_t doors = Word(h + 9);
    if (!IsStateCondition(Word(h + 11)) || area >= kSmAreaCount || w < 1 || hh < 1 || w > 25 || hh > 25 ||
        x + w > kSmMapCols || y + hh > kSmMapRows || doors < 0x8000)
      continue;
    g_rooms[g_room_count++] = (SmRoom){ (uint16_t)a, doors, area, x, y, w, hh };
  }
}

const SmRoom *SmMap_Rooms(int *count) {
  SmMap_Init();
  if (count) *count = g_room_count;
  return g_rooms;
}

static const uint16_t *Tilemap(int area) {
  // RomFixedPtr does not parenthesise its argument, so pass it a plain variable.
  const uint32_t entry = kPauseMenuMapTilemaps + 3 * area;
  const uint8_t *p = RomFixedPtr(entry);
  return (const uint16_t *)RomPtr((uint32_t)(p[2] << 16 | p[1] << 8 | p[0]));
}

// Cell order in both the tilemap and the explored bitmap: two 32-column screens.
static int CellIndex(int col, int row) { return (col >= 32 ? 1024 : 0) + row * 32 + (col & 31); }

// The explored bitmap of an area: live for the current one, the saved copy otherwise.
static uint8_t *ExploredBits(int area) {
  if (area == (int)area_index) return map_tiles_explored;
  if (area >= 0 && area < 6) return (uint8_t *)explored_map_tiles_saved + area * 256;
  return NULL;
}

uint32_t SmMap_AreaKey(int area) {
  uint32_t h = 2166136261u;
  const uint8_t *bits = ExploredBits(area);
  for (int i = 0; bits && i < 256; i++) h = (h ^ bits[i]) * 16777619u;
  if (area >= 0 && area < 6) h = (h ^ boss_bits_for_area[area]) * 16777619u;
  for (int i = 0; i < 0x40; i++) h = (h ^ item_bit_array[i]) * 16777619u;   // the item marks
  for (int i = 0; i < 0x20; i++) h = (h ^ opened_door_bit_array[i]) * 16777619u;   // the door marks,
  for (int i = 0; i < 4; i++) h = (h ^ events_that_happened[i]) * 16777619u;       // and the rooms' states
  return (h ^ (SmMap_HasMapStation(area) ? 1u : 0u)) * 16777619u;
}

static bool g_station_hidden;
void SmMap_HideStation(bool hide) { g_station_hidden = hide; }

bool SmMap_Cell(int area, int col, int row, bool *exists, bool *explored) {
  if (area < 0 || area >= kSmAreaCount || col < 0 || col >= kSmMapCols || row < 0 || row >= kSmMapRows) return false;
  const int i = CellIndex(col, row);
  // Tile 0x1F is the blank tile the game uses for "no map here".
  if (exists) *exists = (Tilemap(area)[i] & 0x3FF) != 0x1F;
  if (explored) {
    // Ceres has no saved copy.
    const uint8_t *bits = ExploredBits(area);
    *explored = bits && (bits[i >> 3] & (0x80 >> (i & 7))) != 0;
  }
  return true;
}

uint16_t SmMap_CellTile(int area, int col, int row, bool explored) {
  if (area < 0 || area >= kSmAreaCount || col < 0 || col >= kSmMapCols || row < 0 || row >= kSmMapRows) return kSmMapBlankTile;
  const uint16_t t = Tilemap(area)[CellIndex(col, row)];
  // The game clears the palette's low bit on explored cells (LoadPauseMenuMapTilemap).
  return explored ? (uint16_t)(t & ~0x400) : t;
}

void SmMap_TilePixels(uint16_t tile, uint16_t bgr555[64]) {
  const uint8_t *gfx = RomPtr(kPauseScreenTiles + (tile & 0x3FF) * 32);
  const uint16_t *pal = (const uint16_t *)RomPtr(kPauseScreenPalettes + ((tile >> 10) & 7) * 32);
  for (int y = 0; y < 8; y++) {
    const uint8_t *r = gfx + y * 2;  // bitplanes 0/1 at +0/+1, planes 2/3 at +16/+17
    for (int x = 0; x < 8; x++) {
      const int bit = 7 - x;
      const int c = (r[0] >> bit & 1) | (r[1] >> bit & 1) << 1 | (r[16] >> bit & 1) << 2 | (r[17] >> bit & 1) << 3;
      const int dx = (tile & 0x4000) ? 7 - x : x, dy = (tile & 0x8000) ? 7 - y : y;
      bgr555[dy * 8 + dx] = c ? (uint16_t)(pal[c] | 0x8000) : 0;  // bit 15 = opaque
    }
  }
}

// ---- Sprites over the map ----------------------------------------------------------
// The pause map draws its icons (refills, map station, bosses, the ship) and the labels
// beside the elevator arrows as menu sprites: a table of spritemaps in bank $82 whose
// tiles are the pause screen's object tiles ($B6C000, 4bpp, 16 tiles a row) and whose
// colours are the object palettes (colour 128 on) of the pause palette block.

#define kMenuSpritemaps 0x82C569
#define kMenuSpriteTiles 0xB6C000
#define kMapIconTables 0x82C7CB     // 8 groups of 8 area pointers, see SmMap_Icons
#define kMapElevatorDests 0x82C74D  // per area: (x, y, spritemap) words, ended by 0xFFFF
#define kMapShipX 0xD8              // the ship's spot on Crateria's map (kMap_Criteria_SavePoints)
#define kMapShipY 0x28

static int Pixel4bpp(const uint8_t *tile, int x, int y) {
  const uint8_t *r = tile + y * 2;
  const int bit = 7 - x;
  return (r[0] >> bit & 1) | (r[1] >> bit & 1) << 1 | (r[16] >> bit & 1) << 2 | (r[17] >> bit & 1) << 3;
}

bool SmMap_RenderSprite(int id, uint16_t chr, SmMapSprite *out) {
  const uint32_t table_entry = kMenuSpritemaps + 2 * id, bank = 0x820000;
  const uint8_t *pp = RomPtr(bank | Word(RomPtr(table_entry)));
  const int n = Word(pp);
  pp += 2;
  enum { kMaxEntries = 32 };
  struct { int x, y, size, chr; } e[kMaxEntries];
  if (n > kMaxEntries) return false;
  int x0 = 1 << 20, y0 = 1 << 20, x1 = -(1 << 20), y1 = -(1 << 20);
  for (int i = 0; i < n; i++, pp += 5) {
    const int w = Word(pp);
    e[i].x = (w & 0x1FF) - ((w & 0x100) ? 0x200 : 0);   // 9-bit signed
    e[i].size = (w & 0x8000) ? 16 : 8;
    e[i].y = (int8_t)pp[2];
    e[i].chr = Word(pp + 3);
    if (e[i].x < x0) x0 = e[i].x;
    if (e[i].y < y0) y0 = e[i].y;
    if (e[i].x + e[i].size > x1) x1 = e[i].x + e[i].size;
    if (e[i].y + e[i].size > y1) y1 = e[i].y + e[i].size;
  }
  if (n == 0 || x1 - x0 > kSmSpriteMaxW || y1 - y0 > kSmSpriteMaxH) return false;
  out->x0 = x0;
  out->y0 = y0;
  out->w = x1 - x0;
  out->h = y1 - y0;
  memset(out->px, 0, sizeof(out->px));
  // OAM entry 0 is the one on top, so draw from the last one back.
  for (int i = n - 1; i >= 0; i--) {
    const int c = e[i].chr | chr, tile = c & 0x1FF, pal = (c >> 9) & 7, size = e[i].size;
    if (tile >= 0x100) continue;   // second name table: not loaded in the pause screen
    for (int y = 0; y < size; y++) {
      for (int x = 0; x < size; x++) {
        const int sx = (c & 0x4000) ? size - 1 - x : x, sy = (c & 0x8000) ? size - 1 - y : y;
        const uint8_t *gfx = RomPtr(kMenuSpriteTiles + (tile + (sy >> 3) * 16 + (sx >> 3)) * 32);
        const int ci = Pixel4bpp(gfx, sx & 7, sy & 7);
        if (!ci) continue;
        const uint16_t col = Word(RomPtr(kPauseScreenPalettes + (128 + pal * 16 + ci) * 2));
        out->px[(e[i].y - y0 + y) * kSmSpriteMaxW + (e[i].x - x0 + x)] = col | 0x8000;
      }
    }
  }
  return true;
}

int SmMap_Icons(int area, SmMapIcon *out, int max) {
  int n = 0;
  if (area < 0 || area >= 6) return 0;   // Ceres has none
  const uint32_t bank = 0x820000;
#define ADD(px, py, spr, bits) do { if (n < max) out[n++] = (SmMapIcon){ (px), (py), (spr), (bits) }; } while (0)

  // Bosses: group 0, one bit of boss_bits_for_area per entry (a 0xFFFE entry only uses up
  // its bit). A defeated one is crossed out and shows always; the others only once the
  // area's map station was used.
  {
    const uint32_t entry = kMapIconTables + 2 * area;
    const uint16_t p = Word(RomPtr(entry));
    unsigned bits = boss_bits_for_area[area];
    for (const uint8_t *l = p ? RomPtr(bank | p) : NULL; l && Word(l) != 0xFFFF; l += 4, bits >>= 1) {
      if (Word(l) == 0xFFFE) continue;
      if (bits & 1) {
        ADD(Word(l), Word(l + 2), 0x62, 3584);
        ADD(Word(l), Word(l + 2), 9, 3072);
      } else if (SmMap_HasMapStation(area)) {
        ADD(Word(l), Word(l + 2), 9, 3584);
      }
    }
  }
  // Refills (groups 1 and 2) and the map station (group 3): once the cell under them is explored.
  static const struct { int group, sprite; } kPlain[] = { { 1, 0xB }, { 2, 0xA }, { 3, 0x4E } };
  for (unsigned g = 0; g < sizeof(kPlain) / sizeof(kPlain[0]); g++) {
    const uint32_t entry = kMapIconTables + kPlain[g].group * 0x10 + 2 * area;
    const uint16_t p = Word(RomPtr(entry));
    for (const uint8_t *l = p ? RomPtr(bank | p) : NULL; l && !(l[1] & 0x80); l += 4) {
      bool explored = false;
      SmMap_Cell(area, Word(l) / 8, Word(l + 2) / 8, NULL, &explored);
      if (explored) ADD(Word(l), Word(l + 2), kPlain[g].sprite, 3584);
    }
  }
  if (area == 0) ADD(kMapShipX, kMapShipY, 0x63, 3584);   // Samus' ship
  // The names beside the arrows that leave the area, with the map station only.
  if (SmMap_HasMapStation(area)) {
    const uint32_t entry = kMapElevatorDests + 2 * area;
    for (const uint8_t *l = RomPtr(bank | Word(RomPtr(entry))); Word(l) != 0xFFFF; l += 6)
      ADD(Word(l), Word(l + 2), Word(l + 4), 0);
  }
#undef ADD
  return n;
}

// The game marks the station as used when its message opens; here it counts once that closes, which is when the map comes.
bool SmMap_HasMapStation(int area) {
  if (area == (int)area_index && (queued_message_box_index == 0x14 || g_station_hidden)) return false;
  return area >= 0 && area < 6 && map_station_byte_array[area] != 0;
}

// The map a station gives leaves the secret rooms out: a bit per cell for each area, in the explored bitmap's order
// (kPauseMenuMapData, which LoadPauseMenuMapTilemap and the minimap read).
#define kStationMapData 0x829717
bool SmMap_OnStationMap(int area, int col, int row) {
  if (!SmMap_HasMapStation(area) || col < 0 || col >= kSmMapCols || row < 0 || row >= kSmMapRows) return false;
  const uint32_t entry = kStationMapData + 2 * area, bank = 0x820000;
  const uint8_t *bits = RomPtr(bank | Word(RomPtr(entry)));
  const int i = CellIndex(col, row);
  return (bits[i >> 3] & (0x80 >> (i & 7))) != 0;
}

// A room's header gives a rectangle of screens, but the room is often not a rectangle:
// the screens it does not use are full of solid blocks (and the map leaves them blank),
// so the rectangles of neighbouring rooms overlap a lot. Which screens a room really has
// is read from its level data, once, the first time it is asked.
static uint8_t g_real[kMaxRooms][80];       // bit per screen (w * h <= 625): not all solid
static uint8_t g_real_state[kMaxRooms];     // 0 not read yet, 1 read, 2 could not be read

// The room's level data (its default state's), decompressed; NULL if it could not be found.
static uint8_t *RoomLevel(const SmRoom *r) {
  // The default room state (condition 0xE5E6) follows the other conditions of the
  // header; its first field is the level data, compressed.
  const uint8_t *h = RomPtr(0x8F0000 | r->header) + 11;
  int k = 0;
  while (k < 80 && Word(h + k) != 0xE5E6) k++;
  if (k >= 80) return NULL;
  // The level data comes out of the decompressor with no size limit: a room's layer 1, its BTS and
  // its layer 2 (a custom background) go to WRAM bank $7F, 64 KB, so that is the buffer. A size
  // worked out from the room's width and height (5 bytes a block) was too small for Norfair's ADAD
  // and the Wrecked Ship's C98E (their data is 1.5 times that) and corrupted the heap: the console
  // crashed in free() when the map was tapped in those areas. tools/map-test checks every room.
  static uint8_t level_buf[kSmMapLevelBytes];
  DecompressToMem(h[k + 2] | h[k + 3] << 8 | h[k + 4] << 16, level_buf);
  return level_buf;
}

static bool ScreenIsReal(const SmRoom *r, int sx, int sy) {
  const int idx = (int)(r - g_rooms);
  if (g_real_state[idx] == 0) {
    g_real_state[idx] = 2;
    const int blocks = r->w * r->h * 256;
    const uint8_t *d = RoomLevel(r);
    if (d) {
      // Layer 1: a size word, then one word a block (type in the top nibble, 8 = solid).
      const int bw = r->w * 16;
      for (int s = 0; s < r->w * r->h; s++) {
        bool solid = true;
        for (int by = 0; by < 16 && solid; by++)
          for (int bx = 0; bx < 16 && solid; bx++) {
            const int b = ((s / r->w) * 16 + by) * bw + (s % r->w) * 16 + bx;
            if (b < blocks && (d[2 + 2 * b + 1] >> 4) != 8) solid = false;
          }
        if (!solid) g_real[idx][s >> 3] |= 1 << (s & 7);
      }
      g_real_state[idx] = 1;
    }
  }
  if (g_real_state[idx] != 1) return true;   // unknown: do not rule it out
  const int s = sy * r->w + sx;
  return (g_real[idx][s >> 3] >> (s & 7)) & 1;
}

const SmRoom *SmMap_RoomAt(int area, int col, int row) {
  SmMap_Init();
  // Of the rooms whose rectangle holds the cell, one that really has that screen wins; the
  // smaller rectangle breaks ties (a room drawn inside another one). Only if none has it
  // does a plain rectangle count.
  const SmRoom *real = NULL, *boxed = NULL;
  for (int i = 0; i < g_room_count; i++) {
    const SmRoom *r = &g_rooms[i];
    if (r->area != area || col < r->x || col >= r->x + r->w || row < r->y + 1 || row >= r->y + 1 + r->h) continue;
    const SmRoom **slot = ScreenIsReal(r, col - r->x, row - r->y - 1) ? &real : &boxed;
    if (!*slot || r->w * r->h < (*slot)->w * (*slot)->h) *slot = r;
  }
  return real ? real : boxed;
}

bool SmMap_RoomOwnsCell(const SmRoom *room, int col, int row) {
  if (!room || col < room->x || col >= room->x + room->w || row < room->y + 1 || row >= room->y + 1 + room->h) return false;
  bool exists = false;
  if (!SmMap_Cell(room->area, col, row, &exists, NULL) || !exists) return false;
  return SmMap_RoomAt(room->area, col, row) == room;
}

const SmRoom *SmMap_CurrentRoom(void) {
  SmMap_Init();
  for (int i = 0; i < g_room_count; i++)
    if (g_rooms[i].header == room_ptr && g_rooms[i].area == area_index) return &g_rooms[i];
  return NULL;
}

bool SmMap_SamusCell(int *area, int *col, int *row) {
  // Through a door the game has the new room before it moves Samus into it, which put her a cell off for a moment:
  // the cell she had stays until gameplay is back.
  static struct { bool valid; int area, col, row; } last;
  if (game_state < 0x08 || game_state > 0x12) return last.valid = false;
  int c, rr;
  const SmRoom *r = SmMap_CurrentRoom();
  if (game_state != 0x08) {
    if (!last.valid) return false;
    c = last.col, rr = last.row;
  } else {
    if (!r) return last.valid = false;
    c = r->x + (samus_x_pos >> 8), rr = r->y + 1 + (samus_y_pos >> 8);
    if (c >= r->x + r->w) c = r->x + r->w - 1;
    if (rr >= r->y + 1 + r->h) rr = r->y + r->h;
    last.valid = true, last.area = area_index, last.col = c, last.row = rr;
  }
  if (area) *area = last.area;
  if (col) *col = c;
  if (row) *row = rr;
  return true;
}

// ---- Items ------------------------------------------------------------------------
// Item PLMs in bank $84: three runs (visible, in a Chozo orb, hidden in a shot block) of
// 21 headers 4 bytes apart, in the same type order. The room argument is the item's bit.
#define kItemPlmFirst 0xEED7
#define kItemPlmRun   (kSmPickupTypes * 4)

static SmPickup g_pickups[kSmMaxPickups];
static int g_pickup_count = -1;

static SmPickupKind PickupKind(int type) {
  switch (type) {
  case 0: return kSmPickupEnergy;
  case 1: return kSmPickupMissile;
  case 2: return kSmPickupSuper;
  case 3: return kSmPickupPowerBomb;
  case 20: return kSmPickupReserve;
  default: return kSmPickupMajor;
  }
}

static void AddPickupsOfState(const SmRoom *r, uint16_t state) {
  const uint16_t plms = Word(RomPtr(0x8F0000 | (uint16_t)(state + 20)));
  if (plms < 0x8000) return;
  for (const uint8_t *e = RomPtr(0x8F0000 | plms); Word(e) != 0; e += 6) {
    const uint16_t id = Word(e);
    if (id < kItemPlmFirst || id >= kItemPlmFirst + 3 * kItemPlmRun || (id - kItemPlmFirst) % 4) continue;
    const uint16_t bit = Word(e + 4);
    if (bit >= 0x200) continue;
    bool seen = false;
    for (int i = 0; i < g_pickup_count && !seen; i++) seen = g_pickups[i].bit == bit;
    if (seen || g_pickup_count >= kSmMaxPickups) continue;
    const int type = (id - kItemPlmFirst) % kItemPlmRun / 4;
    int col = r->x + e[2] / 16, row = r->y + 1 + e[3] / 16;
    if (col >= kSmMapCols) col = kSmMapCols - 1;
    if (row >= kSmMapRows) row = kSmMapRows - 1;
    g_pickups[g_pickup_count++] = (SmPickup){ r->header, r->area, (uint8_t)col, (uint8_t)row, (uint8_t)bit,
                                              (uint8_t)type, (uint8_t)PickupKind(type) };
  }
}

static void ScanPickups(void) {
  if (g_pickup_count >= 0) return;
  SmMap_Init();
  g_pickup_count = 0;
  for (int i = 0; i < g_room_count; i++) {
    const SmRoom *r = &g_rooms[i];
    // The state list (HandleRoomDefStateSelect): condition word, its argument, the state's
    // pointer; the default state (0xE5E6) comes last and inline. Items of every state count,
    // once each (the same item is in several states of a room).
    uint16_t a = (uint16_t)(r->header + 11);
    for (int guard = 0; guard < 16; guard++) {
      const uint16_t cond = Word(RomPtr(0x8F0000 | a));
      if (cond == 0xE5E6) { AddPickupsOfState(r, (uint16_t)(a + 2)); break; }
      int arg;
      switch (cond) {
      case 0xE612: case 0xE629: arg = 1; break;
      case 0xE5EB: arg = 2; break;
      case 0xE5FF: case 0xE640: case 0xE652: case 0xE669: case 0xE676: arg = 0; break;
      default: arg = -1; break;
      }
      if (arg < 0) break;
      AddPickupsOfState(r, Word(RomPtr(0x8F0000 | (uint16_t)(a + 2 + arg))));
      a = (uint16_t)(a + 4 + arg);
    }
  }
}

const SmPickup *SmMap_Pickups(int *count) {
  ScanPickups();
  if (count) *count = g_pickup_count;
  return g_pickups;
}

bool SmMap_PickupTaken(const SmPickup *p) {
  return (item_bit_array[p->bit >> 3] >> (p->bit & 7)) & 1;
}

void SmMap_PickupCounts(int area, int total[kSmPickupKinds], int taken[kSmPickupKinds]) {
  ScanPickups();
  memset(total, 0, sizeof(int) * kSmPickupKinds);
  memset(taken, 0, sizeof(int) * kSmPickupKinds);
  for (int i = 0; i < g_pickup_count; i++) {
    const SmPickup *p = &g_pickups[i];
    if (p->area != area) continue;
    total[p->kind]++;
    if (SmMap_PickupTaken(p)) taken[p->kind]++;
  }
}

// ---- Doors ------------------------------------------------------------------------
// Coloured door caps in bank $84: grey, yellow, green and red, four headers each (6 bytes apart): on the right wall
// (facing left), on the left one, on the floor and on the ceiling. The argument is the door's bit; a grey door's also
// holds what opens it in bits 10-14 (PlmSetup_C794_GreyDoor).
#define kDoorPlmFirst 0xC842

static SmDoor g_doors[kSmMaxDoors];
static int g_door_count = -1;

static void AddDoorsOfState(const SmRoom *r, uint16_t state) {
  const uint16_t plms = Word(RomPtr(0x8F0000 | (uint16_t)(state + 20)));
  if (plms < 0x8000) return;
  for (const uint8_t *e = RomPtr(0x8F0000 | plms); Word(e) != 0; e += 6) {
    const int k = Word(e) - kDoorPlmFirst;
    if (k < 0 || k >= 16 * 6 || k % 6 || g_door_count >= kSmMaxDoors) continue;
    const int col = r->x + e[2] / 16, row = r->y + 1 + e[3] / 16;
    if (col >= kSmMapCols || row >= kSmMapRows) continue;
    const int color = k / 24;
    g_doors[g_door_count++] = (SmDoor){ r, state, (uint16_t)(Word(e + 4) & (color == kSmDoorGrey ? 0x83FF : 0xFFFF)),
                                        (uint8_t)col, (uint8_t)row, (uint8_t)(k / 6 % 4), (uint8_t)color };
  }
}

// Walks a room's state list as HandleRoomDefStateSelect does. With `add`, every state's doors are added; without it,
// returns the state the room would load in now. The condition on the door used (0xE5EB) is taken as not met.
static uint16_t WalkStates(const SmRoom *r, bool add) {
  uint16_t a = (uint16_t)(r->header + 11);
  for (int guard = 0; guard < 16; guard++) {
    const uint8_t *p = RomPtr(0x8F0000 | a);
    const uint8_t boss = r->area < 8 ? boss_bits_for_area[r->area] : 0;
    int arg = 0;
    bool met = false;
    switch (Word(p)) {
    case 0xE5E6:
      if (add) AddDoorsOfState(r, (uint16_t)(a + 2));
      return (uint16_t)(a + 2);
    case 0xE5EB: arg = 2; break;
    case 0xE5FF: met = boss & 1; break;
    case 0xE612: arg = 1, met = events_that_happened[p[2] >> 3] >> (p[2] & 7) & 1; break;
    case 0xE629: arg = 1, met = (boss & p[2]) != 0; break;
    case 0xE652: met = (collected_items & 4) && samus_max_missiles; break;
    case 0xE669: met = samus_max_power_bombs != 0; break;
    case 0xE640: case 0xE676: break;
    default: return 0;
    }
    const uint16_t state = Word(p + 2 + arg);
    if (add) AddDoorsOfState(r, state);
    else if (met) return state;
    a = (uint16_t)(a + 4 + arg);
  }
  return 0;
}

const SmDoor *SmMap_Doors(int *count) {
  if (g_door_count < 0) {
    SmMap_Init();
    g_door_count = 0;
    for (int i = 0; i < g_room_count; i++) WalkStates(&g_rooms[i], true);
  }
  if (count) *count = g_door_count;
  return g_doors;
}

// A blue door is a shootable block (type 0xC) with BTS 0x40-0x43, in the order of SmDoorSide, at the start of its four.
static SmDoor g_blue_doors[kSmMaxBlueDoors];
static int g_blue_count, g_blue_room;   // found, the next room to look at

bool SmMap_ScanDoorsStep(void) {
  SmMap_Init();
  if (g_blue_room >= g_room_count) return false;
  const SmRoom *r = &g_rooms[g_blue_room++];
  const uint8_t *d = RoomLevel(r);
  const int blocks = r->w * r->h * 256, bw = r->w * 16;
  // A size word, a word a block, a BTS byte a block.
  if (!d || Word(d) < blocks * 2 || 2 + Word(d) + blocks > kSmMapLevelBytes) return true;
  const uint8_t *bts = d + 2 + Word(d);
  for (int b = 0; b < blocks && g_blue_count < kSmMaxBlueDoors; b++) {
    if (d[2 + 2 * b + 1] >> 4 != 0xC || (bts[b] & 0xFC) != 0x40) continue;
    const int col = r->x + b % bw / 16, row = r->y + 1 + b / bw / 16;
    if (col >= kSmMapCols || row >= kSmMapRows) continue;
    g_blue_doors[g_blue_count++] = (SmDoor){ r, 0, 0, (uint8_t)col, (uint8_t)row, bts[b] & 3, kSmDoorBlue };
  }
  return true;
}

const SmDoor *SmMap_BlueDoors(int *count) {
  if (count) *count = g_blue_count;
  return g_blue_doors;
}

bool SmMap_DoorLocked(const SmDoor *d) {
  if (!(d->bit & 0x8000) && (opened_door_bit_array[d->bit >> 3] >> (d->bit & 7) & 1)) return false;
  return WalkStates(d->room, false) == d->state;
}

// ---- Debug map unlock ------------------------------------------------------------

enum { kStationAreas = 6 };
static SmMapDebugState g_debug_state[kStationAreas];
static uint8_t g_real_station[kStationAreas];
static uint8_t g_real_bits[kStationAreas][256];

SmMapDebugState SmMap_DebugState(int area) {
  return area >= 0 && area < kStationAreas ? g_debug_state[area] : kSmMapDebug_Real;
}

void SmMap_DebugCycle(int area) {
  uint8_t *bits = ExploredBits(area);
  if (area < 0 || area >= kStationAreas || !bits) return;
  switch (g_debug_state[area]) {
  case kSmMapDebug_Real:
    g_real_station[area] = map_station_byte_array[area];
    memcpy(g_real_bits[area], bits, 256);
    map_station_byte_array[area] = 1;
    g_debug_state[area] = kSmMapDebug_Station;
    break;
  case kSmMapDebug_Station:
    for (int row = 0; row < kSmMapRows; row++) {
      for (int col = 0; col < kSmMapCols; col++) {
        bool exists;
        SmMap_Cell(area, col, row, &exists, NULL);
        const int i = CellIndex(col, row);
        if (exists) bits[i >> 3] |= 0x80 >> (i & 7);
      }
    }
    g_debug_state[area] = kSmMapDebug_Explored;
    break;
  default:
    map_station_byte_array[area] = g_real_station[area];
    memcpy(bits, g_real_bits[area], 256);
    g_debug_state[area] = kSmMapDebug_Real;
    break;
  }
}

void SmMap_DebugForget(void) {
  memset(g_debug_state, 0, sizeof(g_debug_state));
}
