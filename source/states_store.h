#pragma once
// The save states on the SD card, any number of them: saves/save<id>.sav is the game's state
// (written by RtlSaveLoadFile), saves/save<id>.txt what the list shows (this file), .rap the
// achievements' progress (retro_ach.c) and .img the screenshot of the top screen. Ids 0-9 are
// the ones the first versions had.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { kStateShotW = 200, kStateShotH = 120, kStateMarks = 8 };

typedef struct {
  int id;
  bool has_info, has_shot;
  long long saved_at;
  unsigned area, room, health, max_health, reserve, max_reserve, missiles, max_missiles, supers, max_supers, pbs, max_pbs;
  unsigned hours, minutes;
  int mark;               // 0 = none, 1..kStateMarks-1 a colour
  char version[32];       // the build that saved it
} StateInfo;

// Scans saves/: fills `out` (up to `max`) newest first by creation (id), not by the last save, returns how many states there are in all.
int States_Scan(StateInfo *out, int max);

// The id a new state takes: one past the largest in use.
int States_NextId(void);

// What a state's .txt holds (a state without one has has_info false). The id is filled in.
bool States_ReadInfo(int id, StateInfo *info);
bool States_WriteInfo(const StateInfo *info);

// The screenshot, kStateShotW x kStateShotH in RGB565 (row-major, top row first).
bool States_WriteShot(int id, const uint16_t *rgb565);
bool States_ReadShot(int id, uint16_t *rgb565);

// Removes the state's every file.
void States_Delete(int id);

// Shrinks a 400x240 column-major 0xRRGGBBAA image (the framebuffer's layout) to the screenshot's
// size and format, averaging 2x2 pixels.
void States_MakeShot(const uint32_t *top_400x240, uint16_t *rgb565);

// A state written in the background (`data`, malloc'ed, `size` bytes, freed once written) to the state `id`: the
// old file is replaced only once the new one is whole. One at a time: a second one waits for the first.
bool States_WriteAsync(int id, uint8_t *data, size_t size);
// The same, and the state's .txt (`info`) and screenshot (`shot`, copied; NULL: none) from that thread too: saving
// touches the SD card only there.
bool States_SaveAsync(int id, uint8_t *data, size_t size, const StateInfo *info, const uint16_t *shot);
// The last background write's times, for a log line: "sav_open=.. sav_write=.. ...", in ms.
void States_LastWriteTimes(char *out, size_t size);
// What the state being written will list as (the list is not rescanned for it), false when none is.
bool States_Writing(StateInfo *out);
// Waits for that write (before a load, a delete, the exit).
void States_WaitWrites(void);
bool States_WriteBusy(void);
// The id of a state whose background write failed since the last call, or -1.
int States_TakeFailed(void);
