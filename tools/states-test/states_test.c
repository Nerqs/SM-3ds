// Host test of the save-state store (source/states_store.c): the list, the ids, the info file,
// the screenshot and the removal of a state's files, in a scratch folder. No ROM needed.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "states_store.h"

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static void Touch(const char *path) { FILE *f = fopen(path, "wb"); if (f) fclose(f); }
static bool Exists(const char *path) { struct stat st; return stat(path, &st) == 0; }

int main(int argc, char **argv) {
  if (argc < 2 || chdir(argv[1])) return 2;
  mkdir("saves", 0777);
  static StateInfo list[8];
  CHECK(States_Scan(list, 8) == 0);
  CHECK(States_NextId() == 0);

  // States 0, 3 and 12345 with dates out of id order; one without a .txt (an old state).
  const int ids[] = { 0, 3, 12345, 7 };
  for (int k = 0; k < 4; k++) {
    char p[48];
    snprintf(p, sizeof(p), "saves/save%d.sav", ids[k]);
    Touch(p);
    if (ids[k] == 7) continue;
    StateInfo si = { .id = ids[k], .has_info = true, .saved_at = 1000 + (ids[k] == 3 ? 500 : ids[k]), .area = 2, .room = 0x1A,
                     .health = 99, .max_health = 299, .reserve = 40, .max_reserve = 100, .missiles = 5, .max_missiles = 10, .hours = 1, .minutes = 2, .mark = ids[k] % 8 };
    snprintf(si.version, sizeof(si.version), "v0.2.3-dev.1+abc");
    CHECK(States_WriteInfo(&si));
  }
  CHECK(States_NextId() == 12346);
  CHECK(States_Scan(list, 8) == 4);
  CHECK(list[0].id == 12345 && list[1].id == 7 && list[2].id == 3 && list[3].id == 0);   // by creation (id), not by date
  CHECK(list[2].has_info && list[2].health == 99 && list[2].max_reserve == 100 && list[2].mark == 3 && !strcmp(list[2].version, "v0.2.3-dev.1+abc"));
  CHECK(!list[1].has_info);
  CHECK(States_Scan(list, 2) == 4);   // the total, with the list cut

  // The screenshot round trip and its size check.
  static uint16_t shot[kStateShotW * kStateShotH], back[kStateShotW * kStateShotH];
  for (int i = 0; i < kStateShotW * kStateShotH; i++) shot[i] = (uint16_t)(i * 7);
  CHECK(States_WriteShot(3, shot));
  CHECK(States_ReadShot(3, back) && !memcmp(shot, back, sizeof(shot)));
  CHECK(!States_ReadShot(0, back));
  States_ReadInfo(3, &list[0]);
  CHECK(list[0].has_shot);

  // Shrinking: a white screen stays white, and the corner pixel is the bottom-left of the framebuffer's layout.
  static uint32_t top[400 * 240];
  for (int i = 0; i < 400 * 240; i++) top[i] = 0xFFFFFFFFu;
  top[0] = 0xFF0000FFu;   // x 0, y 239 (the bottom-left): red
  States_MakeShot(top, back);
  CHECK(back[0] == 0xFFFF);
  CHECK(back[(kStateShotH - 1) * kStateShotW] != 0xFFFF);

  // Removing a state takes every file of it, and only its.
  Touch("saves/save3.rap");
  States_Delete(3);
  CHECK(!Exists("saves/save3.sav") && !Exists("saves/save3.txt") && !Exists("saves/save3.rap") && !Exists("saves/save3.img"));
  CHECK(Exists("saves/save0.sav"));
  CHECK(States_Scan(list, 8) == 3);

  // A state written with States_WriteAsync (here at once: the thread is the console's): the bytes in place, no .tmp left,
  // and over an old state the new bytes replace the old ones.
  {
    uint8_t *a = malloc(1000), *b2 = malloc(500);
    for (int i = 0; i < 1000; i++) a[i] = (uint8_t)i;
    for (int i = 0; i < 500; i++) b2[i] = (uint8_t)(255 - i);
    CHECK(States_WriteAsync(0, a, 1000));
    States_WaitWrites();
    CHECK(States_TakeFailed() == -1 && !Exists("saves/save0.sav.tmp"));
    CHECK(States_WriteAsync(0, b2, 500));
    States_WaitWrites();
    FILE *f = fopen("saves/save0.sav", "rb");
    uint8_t got[600];
    const size_t n = f ? fread(got, 1, sizeof(got), f) : 0;
    if (f) fclose(f);
    CHECK(n == 500 && got[0] == 255 && got[499] == (uint8_t)(255 - 499) && !Exists("saves/save0.sav.tmp"));
    CHECK(States_Scan(list, 8) == 3);
  }

  // States_SaveAsync: the .txt and the picture come from the writer too (the game's thread touches no file).
  {
    uint8_t *a = malloc(300);
    memset(a, 7, 300);
    StateInfo info = { 0 };
    info.id = 0, info.has_info = true, info.saved_at = 4242, info.health = 123, info.mark = 2;
    snprintf(info.version, sizeof(info.version), "vtest");
    static uint16_t shot[kStateShotW * kStateShotH];
    for (int i = 0; i < kStateShotW * kStateShotH; i++) shot[i] = (uint16_t)i;
    CHECK(States_SaveAsync(0, a, 300, &info, shot));
    States_WaitWrites();
    StateInfo got;
    CHECK(States_ReadInfo(0, &got) && got.health == 123 && got.mark == 2 && got.saved_at == 4242 && got.has_shot);
    static uint16_t back[kStateShotW * kStateShotH];
    CHECK(States_ReadShot(0, back) && !memcmp(back, shot, sizeof(shot)));
    char times[200];
    States_LastWriteTimes(times, sizeof(times));
    CHECK(strstr(times, "sav_write=") != NULL);
  }

  // Saving over the oldest, a middle and the newest state keeps the order (and so the numbers): the list read again
  // from the card, as after a restart, is still by creation; each one has its new date.
  {
    for (int k = 0; k < 4; k++) {
      char p[48];
      snprintf(p, sizeof(p), "saves/save%d.sav", 20 + k);
      Touch(p);
      StateInfo si = { .id = 20 + k, .has_info = true, .saved_at = 5000 + k };
      CHECK(States_WriteInfo(&si));
    }
    static const int over[3] = { 0, 21, 23 };   // the oldest, a middle one, the newest
    for (int k = 0; k < 3; k++) {
      uint8_t *a = malloc(100);
      memset(a, k, 100);
      StateInfo info = { 0 };
      info.id = over[k], info.has_info = true, info.saved_at = 9000 + k;
      CHECK(States_SaveAsync(over[k], a, 100, &info, NULL));
      States_WaitWrites();
      static StateInfo l[16];
      const int n = States_Scan(l, 16);
      CHECK(n == 7);
      static const int order[7] = { 12345, 23, 22, 21, 20, 7, 0 };
      for (int i = 0; i < n && i < 7; i++) CHECK(l[i].id == order[i]);
      for (int i = 0; i < n; i++)
        if (l[i].id == over[k]) CHECK(l[i].saved_at == 9000 + k);
    }
  }

  if (!g_fail) printf("states_test: OK\n");
  return g_fail != 0;
}
