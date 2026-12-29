// Host check of the map's room scan (source/sm_map.c): the level data of every room it finds must
// fit the buffer ScreenIsReal decompresses into (kSmMapLevelBytes), and asking every cell of every
// area for its room must not crash. The decompressor has no size limit, so a room that does not
// fit corrupts whatever follows the buffer: the console died in free() on the map of Norfair.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/funcs.h"
#include "src/variables.h"
#include "src/sm_cpu_infra.h"
#include "sm_map.h"

bool g_debug_flag, g_is_turbo, g_want_dump_memmap_flags, g_new_ppu = true, g_other_image;
struct SpcPlayer *g_spc_player;
int g_got_mismatch_count;
void NORETURN Die(const char *e) { fprintf(stderr, "Die: %s\n", e); exit(3); }
void Warning(const char *e) {}
void RtlDrawPpuFrame(uint8 *b, size_t p, uint32 f) {}
void RtlApuLock(void) {} void RtlApuUnlock(void) {} void RtlApuQueueLock(void) {} void RtlApuQueueUnlock(void) {}
int SDL_GetKeyFromName(const char *n) { return 0; }

static inline uint16_t Wd(const uint8_t *p) { return p[0] | p[1] << 8; }

int main(int argc, char **argv) {
  if (argc < 2 || !SnesInit(argv[1])) { fprintf(stderr, "cannot load the ROM\n"); return 1; }
  int n, bad = 0, max_len = 0, max_room = 0;
  const SmRoom *rooms = SmMap_Rooms(&n);
  static uint8_t a[1 << 20], b[1 << 20];
  for (int i = 0; i < n; i++) {
    const SmRoom *r = &rooms[i];
    const uint8_t *h = RomPtr(0x8F0000 | r->header) + 11;
    int k = 0;
    while (k < 80 && Wd(h + k) != 0xE5E6) k++;
    if (k >= 80) continue;   // the map treats such a room as unknown
    const uint32_t src = h[k + 2] | h[k + 3] << 8 | h[k + 4] << 16;
    memset(a, 0xA5, sizeof(a)), memset(b, 0x5A, sizeof(b));
    DecompressToMem(src, a), DecompressToMem(src, b);   // two fills tell where the output ends
    int len = 0;
    for (int j = (int)sizeof(a) - 1; j >= 0; j--)
      if (a[j] != 0xA5 || b[j] != 0x5A) { len = j + 1; break; }
    if (len > max_len) max_len = len, max_room = r->header;
    if (len > kSmMapLevelBytes) {
      bad++;
      printf("FAIL room %04X area %d %dx%d: the level data is %d bytes, the buffer %d\n", r->header, r->area, r->w, r->h, len,
             kSmMapLevelBytes);
    }
  }
  int found = 0;
  for (int area = 0; area < kSmAreaCount; area++)
    for (int row = 0; row < kSmMapRows; row++)
      for (int col = 0; col < kSmMapCols; col++) found += SmMap_RoomAt(area, col, row) != NULL;
  printf("%d rooms, the largest level data %d bytes (room %04X) of %d; %d cells with a room\n", n, max_len, max_room, kSmMapLevelBytes,
         found);
  // The item scan (SmMap_Pickups): the game's 100 items, each on a cell its area's map draws.
  {
    static const int kWant[kSmPickupKinds] = { 14, 46, 10, 10, 4, 16 };
    int count, kinds[kSmPickupKinds] = { 0 };
    const SmPickup *items = SmMap_Pickups(&count);
    for (int i = 0; i < count; i++) {
      kinds[items[i].kind]++;
      bool exists = false;
      SmMap_Cell(items[i].area, items[i].col, items[i].row, &exists, NULL);
      if (getenv("MAP_TEST_ITEMS"))
        printf("item bit %3d type %2d area %d cell %2d,%2d room %04X%s\n", items[i].bit, items[i].type, items[i].area,
               items[i].col, items[i].row, items[i].room, exists ? "" : "  (no map cell)");
      if (!exists) bad++, printf("FAIL item bit %d in room %04X: cell %d,%d is not on the map\n", items[i].bit, items[i].room, items[i].col, items[i].row);
    }
    printf("%d items: %d energy, %d missile, %d super, %d power bomb, %d reserve, %d major\n", count, kinds[0], kinds[1],
           kinds[2], kinds[3], kinds[4], kinds[5]);
    for (int k = 0; k < kSmPickupKinds; k++)
      if (kinds[k] != kWant[k]) bad++, printf("FAIL item kind %d: %d, expected %d\n", k, kinds[k], kWant[k]);
  }
  // The map a station gives (SmMap_OnStationMap): the same cells as the game's own pause map, nothing explored.
  {
    void LoadPauseMenuMapTilemap(void);
    int count;
    const SmPickup *items = SmMap_Pickups(&count);
    memset(map_tiles_explored, 0, 256);
    for (int area = 0; area < 6; area++) {
      area_index = area;
      map_station_byte_array[area] = 0xFF;
      LoadPauseMenuMapTilemap();
      const uint16_t *game = (const uint16_t *)(g_ram + 0x4000);
      int all = 0, shown = 0, diff = 0, secret_items = 0;
      for (int row = 0; row < kSmMapRows; row++)
        for (int col = 0; col < kSmMapCols; col++) {
          bool exists;
          SmMap_Cell(area, col, row, &exists, NULL);
          const bool ours = exists && SmMap_OnStationMap(area, col, row);
          const bool theirs = (game[(col >= 32 ? 1024 : 0) + row * 32 + (col & 31)] & 0x3FF) != 0x1F;
          all += exists, shown += ours, diff += ours != theirs;
        }
      for (int i = 0; i < count; i++) secret_items += items[i].area == area && !SmMap_OnStationMap(area, items[i].col, items[i].row);
      printf("area %d: its station gives %d of %d cells, %d items are in the others\n", area, shown, all, secret_items);
      if (diff) bad++, printf("FAIL area %d: %d cells differ from the game's pause map\n", area, diff);
    }
  }
  if (bad) return 1;
  printf("map_test: OK\n");
  return 0;
}
