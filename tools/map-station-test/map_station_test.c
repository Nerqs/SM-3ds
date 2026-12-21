// Host check of the map stations (g_rtl_map_station_hook): see run.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/sm_cpu_infra.h"
#include "src/config.h"
#include "src/snes/ppu.h"
#include "src/spc_player.h"
#include "src/variables.h"
#include "src/funcs.h"
#include "src/ida_types.h"
#include "sm_map.h"
#include "sm_warp.h"
bool g_debug_flag, g_is_turbo, g_want_dump_memmap_flags, g_new_ppu = true, g_other_image;
struct SpcPlayer *g_spc_player;
int g_got_mismatch_count;
extern Snes *g_snes;
static uint8_t px[256 * 4 * 240];
void NORETURN Die(const char *e) { fprintf(stderr, "Die: %s\n", e); _exit(3); }
void Warning(const char *e) {}
void RtlDrawPpuFrame(uint8 *b, size_t p, uint32 f) {}
void RtlApuLock(void) {} void RtlApuUnlock(void) {} void RtlApuQueueLock(void) {} void RtlApuQueueUnlock(void) {}
int SDL_GetKeyFromName(const char *n) { return 0; }

// The frontend's pad bits: bit i is the SNES button 0x8000 >> i (main.c, RtlRunFrame).
enum { RUN = 0x01, ITEM_CANCEL = 0x02, START = 0x08, DOWN = 0x20, LEFT = 0x40, RIGHT = 0x80, JUMP = 0x100, SHOOT = 0x200 };

static void Step(int in) {
  samus_health = 99;
  debug_invincibility = 7;
  g_snes->disableRender = 1;
  RtlRunFrame(in);
  SmWarp_AfterFrame();
}


static int g_hooks, g_map_before, g_map_at_hook;
static void Used(void) { g_hooks++; g_map_at_hook = SmMap_HasMapStation(area_index); }

static int Station(void) {   // the PLM slot of the room's map station, or -1
  for (int i = 0; i < 40; i++)
    if (plm_header_ptr[i] == 0xB6D3) return i;
  return -1;
}

// One visit: whether the pause came, the frames until play is back, Samus's handlers after it and how far she walks away.
typedef struct { int area, used, paused, frames, alfa, beta, walked, before, after, back; } Result;

static Result Run(const SmRoom *room, bool hook) {
  Result r = { .area = -1 };
  g_rtl_map_station_hook = hook ? Used : NULL;
  boss_bits_for_area[3] |= 1;   // the Wrecked Ship with its power on
  if (SmWarp_ToRoom(room, 0) != kWarp_Ok) {
    // Norfair's: its door comes after an elevator in the Business Center's list, where sm_warp.c stops looking.
    g_rtl_warp_load.active = true;
    g_rtl_warp_load.warp_room = room->header;
    g_rtl_warp_load.warp_door = 0x9306;
    g_rtl_warp_load.warp_screen_x = g_rtl_warp_load.warp_screen_y = 0;
    g_rtl_warp_load.warp_samus_x = 9 * 16 + 8, g_rtl_warp_load.warp_samus_y = 10 * 16 + 11;
    load_station_index = 0;
    loading_game_state = 5;
    game_state = 6;
  }
  for (int k = 0, s8 = 0; k < 900; k++) {
    Step(0);
    if (game_state == 8 && frame_handler_beta == 0xE725) { if (++s8 > 40) break; } else s8 = 0;   // she can move: the fanfare is over
  }
  if (room_ptr != room->header || game_state != 8 || Station() < 0) return r;
  r.area = area_index;
  const int block = plm_block_indices[Station()] / 2, bx = block % room_width_in_blocks, by = block / room_width_in_blocks;
  // From the side its open space is on: the blocks beside it are air (type 0) there.
  const int side = (level_data[block + 4] >> 12) == 0 ? 1 : -1, toward = side > 0 ? LEFT : RIGHT, away = side > 0 ? RIGHT : LEFT;
  samus_x_pos = (bx + (side > 0 ? 4 : -4)) * 16 + 8, samus_y_pos = by * 16 + 11;
  for (int k = 0; k < 60; k++) Step(0);
  int k;
  for (k = 0; k < 300 && queued_message_box_index != 0x14; k++) Step(toward);
  if (queued_message_box_index != 0x14) return r;
  r.used = 1;
  r.before = SmMap_HasMapStation(area_index);
  const int x = samus_x_pos;
  for (k = 0; k < 400 && queued_message_box_index; k++) Step(k > 60 && (k & 8) ? JUMP : 0);
  for (r.frames = 0; r.frames < 900; r.frames++) {
    if (game_state != 8) r.paused = 1;
    if (game_state == 8 && (hook || r.paused)) break;
    Step(game_state == 15 && (r.frames & 8) ? START : 0);
  }
  r.after = SmMap_HasMapStation(area_index);
  r.back = game_state == 8 && has_area_map != 0;
  for (k = 0; k < 20; k++) Step(0);
  r.alfa = frame_handler_alfa, r.beta = frame_handler_beta;
  for (k = 0; k < 40; k++) { Step(away); if (game_state != 8) r.paused = 1; }
  r.walked = ((int)samus_x_pos - x) * side;
  return r;
}

typedef struct { int fd; pid_t pid; } Visit;

static Visit Start(const SmRoom *room, bool hook) {
  int fd[2];
  if (pipe(fd)) _exit(2);
  fflush(stdout);
  const pid_t pid = fork();
  if (pid == 0) {
    alarm(120);
    g_hooks = 0;
    Result r = Run(room, hook);
    if (hook) r.used = g_hooks * 10 + g_map_at_hook;   // 10 or 11: the hook ran once
    if (write(fd[1], &r, sizeof(r)) != sizeof(r)) _exit(2);
    _exit(0);
  }
  close(fd[1]);
  return (Visit){ fd[0], pid };
}

static Result Finish(Visit v) {
  Result r;
  int st;
  if (read(v.fd, &r, sizeof(r)) != sizeof(r)) r = (Result){ .area = -2 };
  waitpid(v.pid, &st, 0);
  close(v.fd);
  return r;
}

int main(int argc, char **argv) {
  ParseConfigFile(NULL);
  Snes *snes = SnesInit(argv[1]);
  g_spc_player = SpcPlayer_Create();
  SpcPlayer_Initialize(g_spc_player);
  PpuBeginDrawing(snes->snes_ppu, px, 256 * 4, 0);
  RtlReadSram();
  for (int i = 0; i < 20000; i++) {
    Step((i % 60 < 6) ? (i % 120 < 60 ? START : 0x100) : 0);
    if (game_state == 8 && i > 100) break;
  }
  for (int i = 0; i < 120; i++) Step(0);
  SmMap_Init();
  SmWarp_Init();
  int n, fails = 0, seen = 0;
  const SmRoom *rooms = SmMap_Rooms(&n);
  static const uint16 kRooms[5] = { 0x9994, 0x9C35, 0xB0B4, 0xCCCB, 0xD3B6 };
  for (int m = 0; m < 5; m++)
    for (int i = 0; i < n; i++) {
      if (rooms[i].header != kRooms[m]) continue;
      const Visit va = Start(&rooms[i], false), vb = Start(&rooms[i], true);   // at the same time
      const Result a = Finish(va), b = Finish(vb);
      const bool ok = a.area >= 0 && a.area == b.area && a.used && a.paused && a.back && b.used / 10 == 1 && !b.paused && b.back &&
                      !b.before && b.after && a.alfa == b.alfa && a.beta == b.beta && a.walked > 8 && b.walked > 8;
      printf("room %04X, area %d: pause %d (%d frames), walks %d px; hook %d, pause %d (%d frames), walks %d px, map %d then %d, handlers %04X %04X / %04X %04X: %s\n",
             kRooms[m], a.area, a.paused, a.frames, a.walked, b.used, b.paused, b.frames, b.walked, b.before, b.after, a.alfa, a.beta, b.alfa, b.beta, ok ? "ok" : "FAILED");
      fails += !ok, seen++;
      break;
    }
  if (seen != 5) printf("%d of 5 rooms found\n", seen), fails++;
  printf(fails ? "map_station_test: %d FAILED\n" : "map_station_test: OK\n", fails);
  return fails != 0;
}
