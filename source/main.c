// 3DS-specific main file for Super Metroid port
// Based on snesrev/sm with minimal modifications for 3DS

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <unistd.h>
#include <malloc.h>
#include <3ds.h>

#include "src/snes/ppu.h"
#include "src/types.h"
#include "src/sm_rtl.h"
#include "src/sm_cpu_infra.h"
#include "src/config.h"
#include "src/util.h"
#include "src/spc_player.h"
#include "src/audio_prof.h"
#include "src/variables.h"
#include "src/ida_types.h"

#include "bottom_ui.h"
#include "cheats.h"
#include "intro_skip.h"
#include "modern_controls.h"
#include "auto_bomb.h"
#include "auto_run.h"
#include "audio_gain.h"
#include "game_settings.h"
#include "sm_warp.h"
#include "sm_wide.h"
#include "stereo_depth.h"
#include "sm_planes.h"
#include "debug_tools.h"
#include "scene_rec.h"
#include "gpu_ppu.h"
#include "gpu_ppu_3ds.h"
#include "rom_loader.h"
#include "dsp_firm_ui.h"
#include "ui_draw.h"
#include "retro_ach.h"
#include "game_text.h"
#include "version.h"
#include "updater.h"
#include "states_store.h"
#include "sram_writer.h"
#include "ui_lang.h"
#include "build_config.h"
#include "cia_install.h"
#include "hb_install.h"
#include "ftp_server.h"
#include "scene_art.h"
#if DEBUG_TOOLS
#include "debug_link.h"
#endif

enum Button {
  BTN_A = 0,
  BTN_B = 1,
  BTN_SELECT = 2,
  BTN_START = 3,
  BTN_DPAD_R = 4,
  BTN_DPAD_L = 5,
  BTN_DPAD_U = 6,
  BTN_DPAD_D = 7,
  BTN_R = 8,
  BTN_L = 9,
  BTN_X = 10,
  BTN_Y = 11,
  BTN_ZL = 14,
  BTN_ZR = 15,
};

static void AudioCallback(uint8 *stream, int len);
static void HandleInput(int keyCode, int keyMod, bool pressed);
static void HandleCommand(uint32 j, bool pressed);

bool g_debug_flag;
bool g_is_turbo;
bool g_want_dump_memmap_flags;
bool g_new_ppu = true;
bool g_other_image;
struct SpcPlayer *g_spc_player;

static uint8_t g_pixels[256 * 4 * 240] __attribute__((aligned(16)));
static uint8_t g_my_pixels[256 * 4 * 240];

int g_got_mismatch_count;

static uint8 g_turbo, g_replay_turbo = true;
static uint8 g_gamepad_buttons;
static int g_input1_state;
static bool g_display_perf;
static int g_curr_fps;
static int g_ppu_render_flags = 0;
static int g_snes_width = 256, g_snes_height = 240;
static volatile float g_audio_ms;   // last audio block, written by the audio thread

extern Snes *g_snes;

void NORETURN Die(const char *error) {
  fprintf(stderr, "Error: %s\n", error);
  Debug_Log("FATAL: %s", error);
  exit(1);
}

void Warning(const char *error) {
  fprintf(stderr, "Warning: %s\n", error);
  Debug_Log("warning: %s", error);
}

void RtlDrawPpuFrame(uint8 *pixel_buffer, size_t pitch, uint32 render_flags) {
  uint8 *ppu_pixels = g_pixels; //g_other_image ? g_my_pixels : g_pixels;
  for (size_t y = 0; y < 240; y++)
    memcpy((uint8_t *)pixel_buffer + y * pitch, ppu_pixels + y * 256 * 4, 256 * 4);
}

// Copies the 256x224 PPU output to the top screen, centred, and rotated: the 3DS
// framebuffer is column-major with the origin at the bottom-left. SCALED stretches it
// to 274x240 (nearest, aspect-correct), PIXEL PERFECT copies it 1:1 with 8 black rows
// above and below. Source pixels are 0x00RRGGBB, the framebuffer wants R,G,B,A from
// the high byte down, so one shift does the conversion.
// `clear_sides`: the screen has something outside this layout (a WIDE frame from the GPU).
static void DrawPpuFrame(bool pixel_perfect, bool clear_sides) {
    enum { SRC_W = 256, SRC_H = 224, FB_W = 400, FB_H = 240, SCALED_W = 274 };
    static uint16_t xmap[2][SCALED_W];
    static const uint32_t *rows[2][FB_H];   // source row for each destination row
    static const uint32_t black_row[SRC_W];
    static bool init;
    if (!init) {
        const float scale = (float)FB_H / (float)SRC_H;
        for (int dx = 0; dx < SCALED_W; dx++) {
            xmap[0][dx] = (uint16_t)((int)(dx / scale) % SRC_W);
            xmap[1][dx] = (uint16_t)(dx < SRC_W ? dx : 0);
        }
        for (int dy = 0; dy < FB_H; dy++) {
            int sy = (int)(dy / scale);
            rows[0][dy] = (const uint32_t *)g_pixels + (sy < SRC_H ? sy : SRC_H - 1) * SRC_W;
            sy = dy - (FB_H - SRC_H) / 2;
            rows[1][dy] = sy >= 0 && sy < SRC_H ? (const uint32_t *)g_pixels + sy * SRC_W : black_row;
        }
        init = true;
    }

    // The sides are only drawn by the layout that covers them: clear the whole screen,
    // in both buffers, after a switch (the GPU path clears its own frames).
    static int clear_frames = 2, last_layout = -1;
    const int layout = pixel_perfect;
    if (layout != last_layout || clear_sides) clear_frames = 2;
    last_layout = layout;

    uint32_t *fb = UiDraw_Screen(GFX_TOP).px;   // converted by UiDraw_Present with the swap
    if (clear_frames > 0) {
        clear_frames--;
        for (int i = 0; i < FB_W * FB_H; i++) fb[i] = 0xFFu;
    }
    const int dst_w = pixel_perfect ? SRC_W : SCALED_W;
    const int x_off = (FB_W - dst_w) / 2;
    for (int dx = 0; dx < dst_w; dx++) {
        uint32_t *col = fb + (x_off + dx) * FB_H + (FB_H - 1);   // dy = 0 is the last word
        const int sx = xmap[layout][dx];
        const uint32_t *const *r = rows[layout];
        for (int dy = 0; dy < FB_H; dy++)
            col[-dy] = (r[dy][sx] << 8) | 0xFFu;
    }
}

// The top screen as the player sees it, shrunk for a state's screenshot (states_store.c): what the
// GPU presented last, or what the CPU drew. False when there is nothing to take.
static uint16_t g_state_shot[kStateShotW * kStateShotH];
static bool g_top_by_gpu;   // the GPU presents the top screen (see the main loop)

static void PresentLastFrame(void);

static bool CaptureStateShot(void) {
  if (BottomUi_StartPaused() && g_top_by_gpu) {   // the picture without PAUSED over it
    GpuPpu3ds_SetPrompt(NULL, 0, 0);
    PresentLastFrame();
  }
  const uint32_t *top = g_top_by_gpu ? GpuPpu3ds_ReadTop() : UiDraw_Screen(GFX_TOP).px;
  if (!top) return false;
  States_MakeShot(top, g_state_shot);
  return true;
}

// The top screen as the player sees it, 400x240 column-major 0xRRGGBBAA (debug_link.c, SITE SHOT).
const uint32_t *Main_TopScreenPixels(void) {
  return g_top_by_gpu ? GpuPpu3ds_ReadTop() : UiDraw_Screen(GFX_TOP).px;
}

const uint32_t *Main_TopScreenPixelsRight(void) { return g_top_by_gpu ? GpuPpu3ds_ReadTopRight() : NULL; }

// The 3D slider, with the top screen switched to 3D while it is up (gfxSet3D: 800x240,
// one 400x240 image per eye). The CPU path then shows the same image to both eyes.
// The intro's skip hint or choice at the bottom of the top screen (GPU renderer only).
static void SetTopPrompt(void) {
  static uint32_t prompt_px[kTopPromptW * kTopPromptH];
  int w = 0, h = 0;
  GpuPpu3ds_SetPromptPause(BottomUi_StartPaused());
  GpuPpu3ds_SetPrompt(BottomUi_DrawTopPromptInto(prompt_px, &w, &h) ? prompt_px : NULL, w, h);
}

static float Stereo3dSlider(void) {
  const float slider = osGet3DSliderState();
  const bool want = slider > 0;
  if (want != gfxIs3D()) gfxSet3D(want);
  return slider;
}

// GPU renderer state: the line capture it draws from, its draw list, and whether the
// top screen is currently being presented by citro3d rather than by DrawPpuFrame.
static PpuLineCapture g_line_capture;
static GpuFrame g_gpu_frame;

// The last frame again, with whatever is over it now: no game frame runs.
static void PresentLastFrame(void) {
  GpuPpu3ds_DrawAndPresent(&g_gpu_frame, g_ui.pixel_perfect, Stereo3dSlider(), SmWide_Gameplay(), SmPlanes_Screen());
}

// sm-dump-NN-obj.txt: per OAM entry the raw bytes and the position tags the GPU renderer uses
// (x/y tag; -32768 unknown, 16384 parked on purpose; h = HUD), then every sprite quad of the last
// GPU frame, to see which entries became quads.
static void DumpObjText(FILE *f) {
  const Ppu *p = g_snes->ppu;
  fprintf(f, "# gpu_frame x0 %d show_x0 %d quads %d (this dump's frame may be one later)\n# oam: idx rawx rawy tile attr hi | tagx tagy hud\n",
          g_gpu_frame.x0, g_gpu_frame.show_x0, g_gpu_frame.quad_count);
  for (int i = 0; i < 128; i++) {
    const uint16_t o0 = p->oam[i * 2], o1 = p->oam[i * 2 + 1];
    const int hi = (p->highOam[i >> 2] >> ((i & 3) * 2)) & 3;
    fprintf(f, "%3d %3d %3d %02X %04X %d | %d %d %d\n", i, o0 & 0xff, o0 >> 8, o1 & 0xff, o1 >> 8, hi, g_rtl_oam_shown_x[i],
            g_rtl_oam_shown_y[i], g_rtl_oam_shown_hud[i]);
  }
  fprintf(f, "# sprite quads: x y w h level plane\n");
  for (int q = 0; q < g_gpu_frame.quad_count; q++) {
    const GpuQuad *qd = &g_gpu_frame.quads[q];
    if (qd->flags & kGpuQuadObj) fprintf(f, "%d %d %d %d %d %d\n", qd->x, qd->y, qd->w, qd->h, qd->level, qd->plane);
  }
}
static bool g_top_wide;   // the last frame shown had WIDE margins

// WIDE view margin for the next frame: gameplay only, and the fades into and out of it (and SmWide_TitleMode7,
// SmWide_MenuView, SmWide_GameOverView); the pause map and cutscenes stay 4:3. 60 px when SCALED: 376 px at x1.07
// fill the 400 px screen.
static bool GameplayView(void) {
  switch (game_state) {
  case kGameState_7_MainGameplayFadeIn: case kGameState_8_MainGameplay: case kGameState_9_HitDoorBlock:
  case kGameState_10_LoadingNextRoom: case kGameState_11_LoadingNextRoom: case kGameState_12_Pausing:
  case kGameState_18_Unpausing: case kGameState_27_ReserveTanksAuto: case kGameState_42_PlayingDemo:
  case kGameState_32_MadeItToCeresElevator:   // the elevator rising up the shaft, still the room,
  case kGameState_33_BlackoutFromCeres:       // and its fade to black
  case kGameState_19_SamusNoHealth: case kGameState_20_SamusNoHealth:   // death: the room fading out around Samus
    return true;
  default:
    return false;
  }
}

static int WideMargin(void) {
  if (!g_ui.wide || !(GameplayView() || SmWide_TitleMode7() || SmWide_MenuView() || SmWide_GameOverView())) return 0;
  return g_ui.pixel_perfect ? 72 : 60;
}

// Columns each side the 3D needs while the slider is up (GpuPpu_SetCropToView): a layer
// moved by its plane's offset uncovers that many columns of its edge. Not needed with
// WIDE, whose margins are far wider.
static int StereoEdge(void) {
  return g_ui.gpu_render && GameplayView() && (osGet3DSliderState() > 0 || g_ui.force_3d) ? kStereoMaxPx : 0;
}



// Debug tools -> GPU CHECK: draws the frame just shown by the GPU again with the CPU
// renderer (from the same capture) and compares them. Writes a dump set with the CPU
// image as -top.rgb and the GPU's as -gpu.rgb.
static void GpuCheck(void) {
  static uint8_t gpu_px[256 * 4 * 240];
  memset(gpu_px, 0, sizeof(gpu_px));
  ppu_replayLines(g_snes->ppu, &g_line_capture, 1, g_line_capture.last_line);
  if (!GpuPpu3ds_ReadBack(gpu_px, 256 * 4)) {
    BottomUi_Toast("GPU check: no GPU frame");
    return;
  }
  int differ = 0, far = 0;
  for (int i = 0; i < 256 * 224; i++) {
    int d = 0;
    for (int c = 0; c < 3; c++) {
      const int e = abs((int)g_pixels[i * 4 + c] - (int)gpu_px[i * 4 + c]);
      if (e > d) d = e;
    }
    differ += d > 0;
    far += d > 8;
  }
  BottomUi_Busy();
  const int slot = Debug_DumpScreen(g_pixels);
  if (slot >= 0) Debug_DumpExtraImage(slot, "gpu", gpu_px);
  Debug_Log("GPU check -> set %04d: %d px differ, %d by more than 8; %s", slot, differ, far,
            GpuPpu3ds_CalibrationText());
  char msg[48];
  snprintf(msg, sizeof(msg), "GPU check %04d: %d px off, %d >8", slot, differ, far);
  BottomUi_Toast(msg);
}

uint64_t AudioProf_Now(void) {
  return svcGetSystemTick();
}

static float TicksToMs(u64 ticks) {
  return (float)((double)ticks * 1000.0 / SYSCLOCK_ARM11);
}

// A log of every save state's times (debug/state-timing.txt, read over FTP): this thread's steps, the writer's, and the
// longest frame from the save until 2 s after the writer finished. Written once all is over, so the write itself
// is not in what it measures.
static struct { bool on; int slot; float copy, shot, start, ui, worst; u64 last, done_at; } g_stt;

static void StateTimingStart(int slot, float copy, float shot, float start, float ui) {
  g_stt = (typeof(g_stt)){ true, slot, copy, shot, start, ui, 0, svcGetSystemTick(), 0 };
}

static void StateTimingFrame(void) {
  if (!g_stt.on) return;
  const u64 now = svcGetSystemTick();
  const float ms = TicksToMs(now - g_stt.last);
  if (ms > g_stt.worst) g_stt.worst = ms;
  g_stt.last = now;
  if (States_WriteBusy()) return;
  if (!g_stt.done_at) g_stt.done_at = now;
  if (TicksToMs(now - g_stt.done_at) < 2000) return;
  g_stt.on = false;
  char w[160];
  States_LastWriteTimes(w, sizeof(w));
  mkdir("debug", 0777);
  FILE *f = fopen("debug/state-timing.txt", "a");
  if (!f) return;
  fprintf(f, "%s slot %d: copy=%.1f shot=%.1f start_thread=%.1f list=%.1f | writer: %s | worst frame %.1f ms\n",
          APP_VERSION, g_stt.slot, g_stt.copy, g_stt.shot, g_stt.start, g_stt.ui, w, g_stt.worst);
  fclose(f);
}

#if DEBUG_TOOLS
// One log line per save or load state: where a slow one spends its time (state file, screenshot, RA progress).
static void LogStateTiming(const char *what, int slot, bool ok, const char *state_file, u64 t_state, u64 t_shot,
                           u64 t_ra) {
  struct stat st;
  const long size = stat(state_file, &st) == 0 ? (long)st.st_size : -1;
  Debug_Log("state %s: slot %d ok=%d size=%ld state=%.1fms shot=%.1fms ra=%.1fms", what, slot, ok, size,
            TicksToMs(t_state), TicksToMs(t_shot), TicksToMs(t_ra));
}
#endif

// gfxFlushBuffers without GSP (see FlushCache in gpu_ppu_3ds.c: the GSP request waits for core 1), and only
// for the screens about to be swapped.
static void FlushScreen(gfxScreen_t screen, gfx3dSide_t side) {
  u16 w, h;
  u8 *fb = gfxGetFramebuffer(screen, side, &w, &h);
  svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)fb, (u32)w * h * gspGetBytesPerPixel(gfxGetScreenFormat(screen)));
}

// Scene recorder: one shown frame, with what the game was doing.
static void RecordTop(const uint32_t *top, uint32_t frame, u64 t_logic, u64 t_draw) {
  if (!top) return;
  const SceneRecMeta meta = {
    frame, game_state, room_ptr, samus_x_pos, samus_y_pos, TicksToMs(t_logic), TicksToMs(t_draw),
    g_top_by_gpu, g_top_wide,
  };
  SceneRec_AddFrame(top, &meta);
}

static RecursiveLock g_audio_mutex;
static uint8 *g_audiobuffer, *g_audiobuffer_cur, *g_audiobuffer_end;
static int g_frames_per_block;
static uint8 g_audio_channels;

void RtlApuLock(void) {
  RecursiveLock_Lock(&g_audio_mutex);
}

void RtlApuUnlock(void) {
  RecursiveLock_Unlock(&g_audio_mutex);
}

// Separate from the audio mutex, which the audio callback holds for a whole
// block: see RtlPushApuState.
static RecursiveLock g_apu_queue_mutex;

void RtlApuQueueLock(void) {
  RecursiveLock_Lock(&g_apu_queue_mutex);
}

void RtlApuQueueUnlock(void) {
  RecursiveLock_Unlock(&g_apu_queue_mutex);
}

// Milliseconds since start-up, from the system tick (268 MHz, so no float and no wrap for 49 days).
static u64 g_start_tick;

static uint32 NowMs(void) {
  return (uint32)((svcGetSystemTick() - g_start_tick) / (SYSCLOCK_ARM11 / 1000));
}

static void SleepMs(uint32 ms) {
  svcSleepThread((s64)ms * 1000000);
}

// Audio thread health, for the periodic log line: how long a callback took against the
// time its buffer lasts (a callback slower than that starves the DSP: broken sound), and
// gaps between callbacks (the thread did not get the CPU in time). Reset by the reader.
static volatile float g_cb_max_ms;
static volatile int g_cb_count, g_cb_slow, g_cb_gaps;
static volatile u64 g_cb_last;

// NDSP output: one channel, a ring of wave buffers refilled by a thread that waits for
// the DSP to hand one back. The S-DSP's own rate (32 kHz, 534 frames per game frame) goes
// out as it is and NDSP resamples it in hardware: no resampling on the CPU, and a buffer
// is exactly three of the DSP's blocks (about 50 ms, as before).
enum {
  kAudioRate = 32000, kDspBlockFrames = 534,
  kAudioBufs = 3, kAudioBufFrames = 3 * kDspBlockFrames, kAudioStack = 128 * 1024
};

// Fills `len` bytes (stereo s16) of the NDSP buffer; runs on the audio thread.
static void AudioCallback(uint8 *stream, int len) {
  const u64 cb_start = svcGetSystemTick();
  uint8 *const stream_start = stream;
  const int stream_len = len;
  const float buffer_ms = len * 1000.0f / (kAudioRate * 4);   // stereo s16
  if (g_cb_last && TicksToMs(cb_start - g_cb_last) > buffer_ms * 1.5f) g_cb_gaps++;
  g_cb_last = cb_start;
  // OPTIONS -> SOUND (#67): the music's and the effects' shares inside the S-DSP's mix, the whole
  // after it (audio_gain.c); the achievement sound is mixed in afterwards, as it was.
  g_dsp_gain_music = AudioGain_FromPercent(g_ui.music_volume);
  g_dsp_gain_sfx = AudioGain_FromPercent(g_ui.sfx_volume);
  RecursiveLock_Lock(&g_audio_mutex);
  while (len != 0) {
    if (g_audiobuffer_end - g_audiobuffer_cur == 0) {
      u64 t0 = svcGetSystemTick();
      RtlRenderAudio((int16 *)g_audiobuffer, g_frames_per_block, g_audio_channels);
      g_audio_ms = TicksToMs(svcGetSystemTick() - t0);
      g_audiobuffer_cur = g_audiobuffer;
      g_audiobuffer_end = g_audiobuffer + g_frames_per_block * g_audio_channels * sizeof(int16);
    }
    int n = IntMin(len, g_audiobuffer_end - g_audiobuffer_cur);
    memcpy(stream, g_audiobuffer_cur, n);
    g_audiobuffer_cur += n;
    stream += n;
    len -= n;
  }
  RecursiveLock_Unlock(&g_audio_mutex);
  AudioGain_Apply((int16_t *)stream_start, stream_len / 2, AudioGain_FromPercent(g_ui.volume));
  RetroAch_MixAudio((int16_t *)stream_start, stream_len / 4, kAudioRate);   // the achievement sound, if playing
  const float cb_ms = TicksToMs(svcGetSystemTick() - cb_start);
  if (cb_ms > g_cb_max_ms) g_cb_max_ms = cb_ms;
  g_cb_slow += cb_ms > buffer_ms;
  g_cb_count++;
}

static ndspWaveBuf g_wave[kAudioBufs];
static uint8 *g_wave_mem;               // linear memory, kAudioBufs blocks
static LightEvent g_wave_done;          // a wave buffer went back to FREE
static Thread g_audio_thread;
static dspHookCookie g_dsp_hook;
static Result g_ndsp_rc;                // ndspInit failed: no dspfirm.cdc dumped
static bool g_audio_ok;                 // NDSP is up and the thread runs
static volatile bool g_audio_quit;
static volatile int g_audio_underruns;  // times the DSP had nothing queued when a buffer was refilled
static volatile bool g_audio_paused = true;   // silence instead of the game's sound

static void AudioFrameFinished(void *arg) {
  for (int i = 0; i < kAudioBufs; i++)
    if (g_wave[i].status == NDSP_WBUF_DONE) g_wave[i].status = NDSP_WBUF_FREE;
  LightEvent_Signal(&g_wave_done);
}

static void AudioDspHook(DSP_HookType hook) {
  if (hook == DSPHOOK_ONCANCEL) {   // the DSP is going away: stop feeding it
    g_audio_quit = true;
    LightEvent_Signal(&g_wave_done);
  }
}

static void AudioThreadMain(void *arg) {
  const int bytes = kAudioBufFrames * 2 * sizeof(int16);
  int next = 0, filled = 0;
  bool started = false;   // the ring has been filled once since the sound last started
  while (!g_audio_quit) {
    ndspWaveBuf *wb = &g_wave[next];
    if (wb->status != NDSP_WBUF_FREE) {
      LightEvent_Wait(&g_wave_done);
      continue;
    }
    // None of the other buffers still queued or playing: the DSP ran dry (a gap in the sound).
    // Not counted while paused, nor in the first refills, when nothing is queued yet.
    if (!g_audio_paused && started) {
      bool queued = false;
      for (int i = 0; i < kAudioBufs; i++)
        queued |= g_wave[i].status == NDSP_WBUF_QUEUED || g_wave[i].status == NDSP_WBUF_PLAYING;
      if (!queued) g_audio_underruns++;
    }
    uint8 *dst = (uint8 *)wb->data_vaddr;
    if (g_audio_paused) memset(dst, 0, bytes);
    else AudioCallback(dst, bytes);
    DSP_FlushDataCache(dst, bytes);
    ndspChnWaveBufAdd(0, wb);
    next = (next + 1) % kAudioBufs;
    if (!g_audio_paused && ++filled >= kAudioBufs) started = true;
    if (g_audio_paused) filled = 0, started = false;
  }
}

// Starts NDSP and the thread. `core1_ok`: the application may use the system core.
static bool AudioStart(bool core1_ok) {
  Result rc = ndspInit();
  if (R_FAILED(rc)) {
    g_ndsp_rc = rc;   // logged once the debug log is up
    return false;
  }
  const size_t block = kAudioBufFrames * 2 * sizeof(int16);
  g_wave_mem = (uint8 *)linearAlloc(block * kAudioBufs);
  if (!g_wave_mem) { ndspExit(); return false; }
  memset(g_wave_mem, 0, block * kAudioBufs);
  DSP_FlushDataCache(g_wave_mem, block * kAudioBufs);

  ndspChnReset(0);
  ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
  ndspChnSetRate(0, kAudioRate);
  ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
  float mix[12] = { 0 };
  mix[0] = mix[1] = 1.0f;
  ndspChnSetMix(0, mix);
  memset(g_wave, 0, sizeof(g_wave));
  for (int i = 0; i < kAudioBufs; i++) {
    g_wave[i].data_vaddr = g_wave_mem + i * block;
    g_wave[i].nsamples = kAudioBufFrames;
  }
  LightEvent_Init(&g_wave_done, RESET_ONESHOT);
  ndspSetCallback(AudioFrameFinished, NULL);
  dspHook(&g_dsp_hook, AudioDspHook);

  // One step above the main thread (0x30, video is 0x18), as SDL placed it.
  s32 prio = 0x30;
  svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
  prio = prio - 1 < 0x19 ? 0x19 : (prio - 1 > 0x2F ? 0x2F : prio - 1);
  g_audio_thread = threadCreate(AudioThreadMain, NULL, kAudioStack, prio, core1_ok ? 1 : -1, false);
  if (!g_audio_thread) {
    dspUnhook(&g_dsp_hook);
    ndspSetCallback(NULL, NULL);
    ndspExit();
    linearFree(g_wave_mem);
    g_wave_mem = NULL;
    return false;
  }
  return true;
}

static void AudioStop(void) {
  if (!g_audio_ok) return;
  g_audio_quit = true;
  LightEvent_Signal(&g_wave_done);
  threadJoin(g_audio_thread, U64_MAX);
  threadFree(g_audio_thread);
  dspUnhook(&g_dsp_hook);
  ndspSetCallback(NULL, NULL);
  ndspChnReset(0);
  ndspExit();
  linearFree(g_wave_mem);
  g_wave_mem = NULL;
  g_audio_ok = false;
}

// sm/src/config.c looks key names up with SDL when it reads a keymap. There is no
// keyboard here and no SDL linked: every name is unknown.
int SDL_GetKeyFromName(const char *name) {
  return 0;
}

int idx_of_btn(enum Button b) {
  switch(b) {
    case BTN_DPAD_U:
      return 0;
    case BTN_DPAD_D:
      return 1;
    case BTN_DPAD_L:
      return 2;
    case BTN_DPAD_R:
      return 3;
    case BTN_SELECT:
      return 4;
    case BTN_START:
      return 5;
    case BTN_A:
      return 6;
    case BTN_B:
      return 7;
    case BTN_X:
      return 8;
    case BTN_Y:
      return 9;
    case BTN_L:
      return 10;
    case BTN_R:
      return 11;
    default:
      // The button numbers are the HID key bits, so anything else (ZL/ZR, the
      // touch screen's KEY_TOUCH, bit 20) can arrive here. They are not game
      // buttons: falling off the end of this function used to return garbage
      // that ended up as "D-pad up" on every tap.
      return -1;
  }
}

// The circle pad acts as the D-pad: SNES joypad bits 4..7 are up, down, left, right.
static int CirclePadAsDpad(void) {
  enum { kDeadZone = 40 };   // of the pad's ~±155 range
  circlePosition cp;
  hidCircleRead(&cp);
  int bits = 0;
  if (cp.dy > kDeadZone) bits |= 1 << 4;
  if (cp.dy < -kDeadZone) bits |= 1 << 5;
  if (cp.dx < -kDeadZone) bits |= 1 << 6;
  if (cp.dx > kDeadZone) bits |= 1 << 7;
  return bits;
}

// HID buttons as BottomUi_Pad's.
static int UiPadBits(u32 k) {
  static const struct { u32 key; int pad; } kMap[] = {
    { KEY_DUP, kUiPadUp }, { KEY_DDOWN, kUiPadDown }, { KEY_DLEFT, kUiPadLeft }, { KEY_DRIGHT, kUiPadRight },
    { KEY_A, kUiPadA }, { KEY_B, kUiPadB }, { KEY_X, kUiPadX }, { KEY_Y, kUiPadY }, { KEY_L, kUiPadL }, { KEY_R, kUiPadR },
    { KEY_SELECT, kUiPadSelect },
    { KEY_ZL, kUiPadY }, { KEY_ZR, kUiPadX },   // New 3DS: the triggers page through the bottom screen as Y and X do
  };
  int bits = 0;
  for (unsigned i = 0; i < sizeof(kMap) / sizeof(kMap[0]); i++)
    if (k & kMap[i].key) bits |= kMap[i].pad;
  return bits;
}

static const uint8 kKbdRemap[] = { 0, 4, 5, 6, 7, 2, 3, 8, 0, 9, 1, 10, 11 };

// The frontend's pad bit (modern_controls.h: B Y SELECT START Up Down Left Right A X L R) of a HID
// button, or -1 for one that is not a game button.
static int PadBitOfButton(uint32 j) {
  const int idx = idx_of_btn(j);
  if (idx < 0 || 1 + idx > kKeys_Controls_Last) return -1;
  return kKbdRemap[1 + idx];
}

static void HandleCommand(uint32 j, bool pressed) {
  int idx = idx_of_btn(j);
  if (idx < 0) return;
  j = 1 + idx;
  if (j <= kKeys_Controls_Last) {
    if (pressed)
      g_input1_state |= 1 << kKbdRemap[j];
    else
      g_input1_state &= ~(1 << kKbdRemap[j]);
    return;
  }

  // if (j == kKeys_Turbo) {
  //   g_turbo = pressed;
  //   return;
  // }

  // if (!pressed)
  //   return;

  // if (j <= kKeys_Load_Last) {
  //   RtlSaveLoad(kSaveLoad_Load, j - kKeys_Load);
  // } else if (j <= kKeys_Save_Last) {
  //   RtlSaveLoad(kSaveLoad_Save, j - kKeys_Save);
  // } else if (j <= kKeys_Replay_Last) {
  //   RtlSaveLoad(kSaveLoad_Replay, j - kKeys_Replay);
  // } else {
  //   switch (j) {
  //   case kKeys_Reset: RtlReset(1); break;
  //   case kKeys_Pause: g_paused = !g_paused; break;
  //   case kKeys_ReplayTurbo: g_replay_turbo = !g_replay_turbo; break;
  //   default: break;
  //   }
  // }
}

enum {
  kDefaultFullscreen = 0,
  kMaxWindowScale = 10,
  kDefaultFreq = 44100,
  kDefaultChannels = 2,
  kDefaultSamples = 2048,
};

// The ROM is missing or wrong: say so on screen and wait for START.
static void ShowRomError(const RomInfo *info) {
  gfxInitDefault();
  consoleInit(GFX_TOP, NULL);
  printf("Super Metroid 3DS %s\n\n", APP_VERSION_LABEL);
  printf("%s\n\n", RomLoader_StatusText(info->status));
  printf("Put your ROM in:\n  %s\n\n", ROM_DATA_DIR);
  printf("Needed: Super Metroid (Japan, USA)\n  .smc or .sfc, sha1:\n  %s\n", kRomExpectedSha1);
  if (info->status == ROM_BAD_HASH) {
    printf("\nFound: %s\n  sha1: %s\n", info->name, info->sha1);
    if (info->rejected > 1) printf("  (+%d more rejected)\n", info->rejected - 1);
  }
  printf("\nPress START to exit.\n");
  while (aptMainLoop()) {
    hidScanInput();
    if (hidKeysDown() & KEY_START) break;
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
  }
  gfxExit();
}

static const char *g_dspfirm_note = "not checked";   // for the debug log (Debug_Init comes later)

// Notes exit progress (see the cleanup at the end of main). Kept open so a step costs
// one write and a flush.
static FILE *g_exit_file;

// The updater asks to quit after installing, to relaunch the new build (aptSetChainloaderToSelf).
static volatile bool g_quit_request;
void Main_RequestQuit(void) { g_quit_request = true; }

#if DEBUG_TOOLS
// Logic frames run so far (RtlRunFrame calls), for the remote control's KEYS and STATE.
static uint64_t g_logic_frames;
#endif

void ExitStep(const char *what) {
  if (!g_exit_file) {
    mkdir("debug", 0777);
    g_exit_file = fopen("debug/sm-exit.txt", "w");
    if (!g_exit_file) return;
  }
  fprintf(g_exit_file, "%llu ms: %s\n", (unsigned long long)osGetTime(), what);
  fflush(g_exit_file);
  Debug_Log("exit: %s", what);
  Debug_LogFlush();
}

// Debug log, once a second: settings that changed, and every 5 s the timings and the
// audio thread's health (see AudioCallback).
// The bottom screen's cost, worst frame since the last stats line: drawing (BottomUi_Frame), presenting (the
// conversion and the swap) and waiting for a vblank before it; and how many frames went over 8 ms in all three.
static float g_ui_worst_ms, g_pres_worst_ms, g_pres_wait_worst_ms;
static int g_ui_slow_frames, g_ui_redraws;

static void NoteUiCost(float ui_ms, float pres_ms, float wait_ms) {
  if (ui_ms > g_ui_worst_ms) g_ui_worst_ms = ui_ms;
  if (pres_ms > g_pres_worst_ms) g_pres_worst_ms = pres_ms;
  if (wait_ms > g_pres_wait_worst_ms) g_pres_wait_worst_ms = wait_ms;
  if (ui_ms + pres_ms > 8.0f) g_ui_slow_frames++;
  if (pres_ms > 0.0f) g_ui_redraws++;
}

static void LogPeriodic(const UiPerf *p) {
  static int seconds;
  static int last_speedup = -1, last_gpu = -1, last_audio = -1, last_paused = -1, last_wide = -1, last_pp = -1;
  if (g_ui.new3ds_speedup != last_speedup || g_ui.gpu_render != last_gpu || g_ui.audio_on != last_audio ||
      g_ui.paused != last_paused || g_ui.wide != last_wide || g_ui.pixel_perfect != last_pp) {
    last_speedup = g_ui.new3ds_speedup, last_gpu = g_ui.gpu_render, last_audio = g_ui.audio_on;
    last_paused = g_ui.paused, last_wide = g_ui.wide, last_pp = g_ui.pixel_perfect;
    Debug_Log("settings: cpu %s, renderer %s, audio %s, display %s, wide %s%s", g_ui.new3ds_speedup ? "804" : "268",
              g_ui.gpu_render ? "GPU" : "CPU", g_ui.audio_on ? "on" : "off",
              g_ui.pixel_perfect ? "pixel perfect" : "scaled", g_ui.wide ? "on" : "off", g_ui.paused ? ", PAUSED" : "");
  }
  if (++seconds % 5) return;
  Debug_Log("stats: speed %.1f shown %.1f | work %.1f logic %.1f draw %.1f ms | pacing %s | room %04X",
            p->game_fps, p->fps, p->frame_ms, p->logic_ms, p->draw_ms, g_ui.pacing == kPaceAuto ? "auto" : g_ui.pacing == kPaceLock30 ? "lock 30" : "no skip",
            (unsigned)room_ptr);
  if (g_ui.gpu_render)
  {
    const GpuPpuStats *st = GpuPpu_LastStats();
    Debug_Log("gpu: frames %lu fallback %lu (%s) | build %.1f, wait for GPU %.1f, submit %.1f ms | last frame: "
              "%d surfaces, %d tiles decoded, %d sprites, %d rows composed, %d mode 7 cells decoded, scene art decoded %d",
              (unsigned long)p->gpu_frames, (unsigned long)p->gpu_fallbacks, p->gpu_reason ? p->gpu_reason : "-",
              p->gpu_build_ms, p->gpu_wait_ms, p->gpu_submit_ms, st->surfaces, st->tiles_decoded, st->sprites,
              st->screen_rows_composed, st->m7_cells_decoded, st->art_decodes);
    Debug_Log("gpu build, last frame: lines+bands %.2f, vram diff %.2f, sprites %.2f, bg %.2f, shadow copy %.2f ms | "
              "%d bands, %d quads",
              TicksToMs(st->t_lines), TicksToMs(st->t_diff), TicksToMs(st->t_sprites), TicksToMs(st->t_bg),
              TicksToMs(st->t_shadow), g_gpu_frame.band_count, g_gpu_frame.quad_count);
  }
  Debug_Log("memory: heap free %lu KB, linear free %lu KB", (unsigned long)(mallinfo().fordblks >> 10),
            (unsigned long)(linearSpaceFree() >> 10));
  Debug_Log("audio: block %.1f ms (dsp %.1f spc %.1f lock %.1f) | callbacks %d, slowest %.1f ms, slower than "
            "their buffer %d, late starts %d, underruns %d",
            p->audio_ms, p->audio_part_ms[2], p->audio_part_ms[1], p->audio_part_ms[0], g_cb_count, g_cb_max_ms,
            g_cb_slow, g_cb_gaps, g_audio_underruns);
  float map_view_ms, map_parts[4];
  int map_views, map_fulls;
  BottomUi_TakeMapTimes(&map_view_ms, map_parts, &map_views, &map_fulls);
  static u32 vblanks_seen;
  const u32 vblanks = UiDraw_VBlankCount();
  Debug_Log("vblanks: %lu in 5 s", (unsigned long)(vblanks - vblanks_seen));
  vblanks_seen = vblanks;
  Debug_Log("bottom screen: worst draw %.1f, present %.1f (vblank wait %.1f) ms | %d frames presented, %d over 8 ms | "
            "map: %d view redraws (worst step %.1f ms: scan+grid %.1f cells %.1f marks %.1f copy %.1f), %d whole",
            g_ui_worst_ms, g_pres_worst_ms, g_pres_wait_worst_ms, g_ui_redraws, g_ui_slow_frames, map_views, map_view_ms,
            map_parts[0], map_parts[1], map_parts[2], map_parts[3], map_fulls);
  g_ui_worst_ms = g_pres_worst_ms = g_pres_wait_worst_ms = 0;
  g_ui_slow_frames = g_ui_redraws = 0;
  g_audio_underruns = 0;
  g_cb_count = g_cb_slow = g_cb_gaps = 0;
  g_cb_max_ms = 0;
}

// #undef main
int main(int argc, char** argv) {
  // Use default config - no config file on 3DS
  ParseConfigFile(NULL);

  g_ppu_render_flags = kPpuRenderFlags_Height240 
                     | kPpuRenderFlags_NewRenderer
                     | kPpuRenderFlags_4x4Mode7;
  g_config.audio_freq = kAudioRate;
  g_config.audio_channels = kDefaultChannels;
  g_config.audio_samples = kDefaultSamples;

  RomInfo rom;
  if (RomLoader_Find(&rom) != ROM_OK) {
    ShowRomError(&rom);
    return 1;
  }
  // Saves, save states and dumps use paths relative to the data folder.
  chdir(ROM_DATA_DIR);

  g_start_tick = svcGetSystemTick();
  // New 3DS: 804 MHz, always. The Old 3DS build never asks for it, so on a New 3DS it runs at an Old 3DS's 268 MHz with
  // no L2 cache: an approximation of one (the memory, the cores' sharing and the GPU's load still differ).
  osSetSpeedupEnable(!OLD3DS_BUILD);
  // 24-bit framebuffers: HOME shows black instead of the game's screen when they are 32-bit (#20).
  gfxInit(GSP_BGR8_OES, GSP_BGR8_OES, false);
  hidInit();

  Result rc = romfsInit();
  if (rc)
    while(true);

  Snes *snes = SnesInit(rom.path);

  if(snes == NULL) {
    char buf[600];
    snprintf(buf, sizeof(buf), "Unable to load ROM: %s", rom.path);
    Die(buf);
    return 1;
  }

  UiRomInfo ui_rom = { rom.name, rom.sha1, rom.had_header, APP_VERSION_LABEL };
  BottomUi_Init(&ui_rom);
  g_rtl_map_station_hook = BottomUi_MapStationUsed;
  RetroAch_Init();
  // Pre-release builds (the ones with the debug tools) follow the betas, the others the releases.
  Updater_Init(g_ui.auto_update, g_ui.update_beta);
  GameText_Init();

  g_dspfirm_note = DspFirmUi_Ensure();   // before the audio starts: the sound needs the firmware

  // Setup audio
  RecursiveLock_Init(&g_audio_mutex);
  RecursiveLock_Init(&g_apu_queue_mutex);

  g_spc_player = SpcPlayer_Create();
  SpcPlayer_Initialize(g_spc_player);

  g_audio_channels = 2;
  g_frames_per_block = kDspBlockFrames;
  g_audiobuffer = (uint8 *)malloc(g_frames_per_block * g_audio_channels * sizeof(int16));

  // The audio thread and the FTP server run on the system core, which an application only gets a share of: 30 %, in
  // the CIA and the 3dsx alike. More starves the system modules that run there too (GSP, the network, AM): with 80 %
  // (2026-10-16) the 2DS's game FTP crawled at 3-18 KB/s, an install failed in AM, every GSP request waited its turn,
  // and mzm measured audio underruns at 80 % and none at 50 or 30 (decisions log). The 3dsx must ask too: under the
  // launcher it would keep its host's 80 %. The rsf allows up to 80 (MaxCpu 0xD0) only so a test build can try more.
  u32 core1_limit = 0;
  const Result core1_rc = APT_SetAppCpuTimeLimit(30);
  APT_GetAppCpuTimeLimit(&core1_limit);
  g_audio_ok = AudioStart(core1_limit != 0);

  mkdir("saves", 0755);
  Debug_Init(APP_VERSION_LABEL);
  Debug_SetObjDump(DumpObjText);
#if DEBUG_TOOLS
  // Debug builds log from boot (so a playtest always leaves a log behind) unless the DEBUG TOOLS
  // left it off; the FTP server comes back on its own once Wi-Fi is up (the main loop).
  if (BottomUi_DebugLogWanted()) {
    Debug_LogSetBuffered(!BottomUi_DebugLogDirect());
    Debug_LogSetEnabled(true);
  }
#endif
#if OLD3DS_BUILD
  // The Old build writes the debug log (buffered: the stats every 5 s, the settings), so a playtest on any console
  // leaves its frame times behind in debug/.
  Debug_LogSetBuffered(true);
  Debug_LogSetEnabled(true);
#endif
  {
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    Debug_Log("console %s, audio %s (%d Hz, %d frames x %d buffers)", n3ds ? "New 3DS" : "Old 3DS/2DS",
              g_audio_ok ? "open" : "FAILED", kAudioRate, kAudioBufFrames, kAudioBufs);
    if (!g_audio_ok) Debug_Log("audio failed: ndspInit %08lX", (unsigned long)g_ndsp_rc);
    Debug_Log("dsp firmware: %s", g_dspfirm_note);
    Debug_Log("core 1 time limit: asked 30 -> %08lX; granted %lu %%", (unsigned long)core1_rc, (unsigned long)core1_limit);
    Debug_LogStorage();
  }

  PpuBeginDrawing(snes->snes_ppu, g_pixels, 256 * 4, 0);
  // PpuBeginDrawing(snes->my_ppu, g_my_pixels, 256 * 4, 0);

  RtlReadSram();

  bool running = true;
  uint32 lastTick = NowMs();
  uint32 frameCtr = 0;
  bool audio_running = false;

  UiPerf perf = { .is_new3ds = false, .core1_limit = core1_limit };
  g_gpu_ppu_clock = svcGetSystemTick;
  APT_CheckNew3DS(&perf.is_new3ds);
  u64 fps_window_start = svcGetSystemTick(), frame_start = fps_window_start;
  uint32 logic_window = 0, shown_window = 0;
  uint8 is_replay = 0;
  bool skip_render = false;      // this frame is late: run the logic, draw nothing
  int skipped_in_a_row = 0;
  enum { kMaxSkipInARow = 2 };   // never show fewer than 20 fps

  printf("Super Metroid starting...\n");

  while (running) {
    RetroAch_Update();

    hidScanInput();
    FtpServer_Tick();
    HbInstall_MainTick();   // an install of the 3dsx closes the romfs here (hb_install.h)
#if DEBUG_TOOLS
    {   // The FTP server was on when the game last ran (or a start found no Wi-Fi): try again every
        // ~2 s until it serves or the DEBUG TOOLS stop it.
      static unsigned ftp_retry = 120;
      if (BottomUi_DebugFtpWanted() && !FtpServer_Running() && ++ftp_retry >= 120) {
        ftp_retry = 0;
        FtpServer_Start();
      }
    }
#else
    {   // dev-ftp.txt in the data folder: the install-only server, so a new build can be sent over
        // FTP to a production install. Tried every ~2 s until Wi-Fi is up; never after a CANCEL.
      static int marker = -1;
      static unsigned ftp_retry = 120;
      if (marker < 0) marker = access("dev-ftp.txt", F_OK) == 0;
      if (marker && !FtpServer_Running() && ++ftp_retry >= 120) {
        ftp_retry = 0;
        FtpServer_StartInstallOnly();
      }
    }
#endif
    if (FtpServer_TakeRelaunch()) {   // SITE INSTALL put a new build in place: close as usual and let the system start it
      // The chainloader is run by libctru when the process exits (aptExit), after the whole teardown below. Jumping at
      // once (APT_DoApplicationJump) had the system close the game under its feet while the GPU was still in use, and
      // the console froze (2026-10-12). The Homebrew Launcher build goes through Luma's loader (hb_install.h), or
      // back to the launcher without it.
      if (HbInstall_IsHomebrew()) {
        ExitStep(HbInstall_SetRelaunch() ? "relaunching the 3dsx just installed" : "quitting to the Homebrew Launcher after an install");
      } else {
        ExitStep("relaunching into the build just installed");
        aptSetChainloaderToSelf();
      }
      g_quit_request = true;
    }
    {
      float sram_ms;
      if (SramWriter_TakeResult(&sram_ms)) {
        Debug_Log("sram: saves/sm.srm %s in %.0f ms (off the main thread)", sram_ms < 0 ? "FAILED" : "written", sram_ms < 0 ? -sram_ms : sram_ms);
        if (sram_ms < 0) BottomUi_Toast(Tr(kStrSramFailed));
      }
    }
    if (!aptMainLoop() || g_quit_request) {
      ExitStep(g_quit_request ? "quit requested" : "quit event");
      running = false;
      // Not one more frame: the system has taken the GPU (HOME's close), and a frame would wait for it.
      break;
    }
    {
      // The HID key bits are the Button numbers (A = 0 ... Y = 11).
      u32 down = hidKeysDown(), up = hidKeysUp();
#if OLD3DS_BUILD
      // An Old 3DS has no ZL, ZR or C-stick: the Old build ignores them on a New 3DS too, as the console it stands for.
      enum { kNewOnlyKeys = KEY_ZL | KEY_ZR | KEY_CSTICK_RIGHT | KEY_CSTICK_LEFT | KEY_CSTICK_UP | KEY_CSTICK_DOWN };
      down &= ~(u32)kNewOnlyKeys, up &= ~(u32)kNewOnlyKeys;
#endif
#if DEBUG_TOOLS
      DebugLink_Poll(&down, &up, g_logic_frames);   // buttons and requests from the PC (SITE over FTP)
#endif
      // A CONTROLS row of the bottom screen waiting for its new button takes the press, not the game.
      const bool capturing = BottomUi_CapturingButton();
      // START holds the game (BottomUi_StartPaused); the buttons are the bottom screen's until START again.
      static u32 held;
      held = (held | down) & ~up;
      if ((down & KEY_START) && !capturing && (BottomUi_StartPaused() || Pause_Allowed())) {
        BottomUi_SetStartPaused(!BottomUi_StartPaused());
        down &= ~KEY_START;
      }
      if (BottomUi_StartPaused() && !capturing) {
        static int circle_was;
        const int circle = CirclePadAsDpad() >> 4;   // Up Down Left Right, as kUiPad*
        BottomUi_Pad(UiPadBits(down) | (circle & ~circle_was), UiPadBits(held) | circle);
        circle_was = circle;
        down = 0;   // none for the game (what was held when it stopped still is, until released)
      }
      for (int b = 0; b <= BTN_Y; b++) {
        if (down & BIT(b)) {
          if (capturing) BottomUi_ButtonCaptured(PadBitOfButton(b));
          else HandleCommand(b, true);
        }
        if (up & BIT(b)) HandleCommand(b, false);
      }
      // ZL and ZR (New 3DS) are no SNES buttons: the modern scheme's weapons can be put on them (modern_controls.h,
      // the CONTROLS window); a trigger that has none steps through the HUD's weapons, ZL left and ZR right.
      static const struct { int button, pad; } kTriggers[] = { { BTN_ZL, kModernPadZL }, { BTN_ZR, kModernPadZR } };
      for (int t = 0; t < 2; t++) {
        if (down & BIT(kTriggers[t].button)) {
          if (capturing) BottomUi_ButtonCaptured(__builtin_ctz(kTriggers[t].pad));
          else if (!ModernControls_TriggerUsed(t ? kFaceZR : kFaceZL)) { if (game_state == 0x08) BottomUi_HudStep(t ? 1 : -1); }
          else g_input1_state |= kTriggers[t].pad;
        }
        if (up & BIT(kTriggers[t].button)) g_input1_state &= ~kTriggers[t].pad;
      }
      // The touch screen is 320x240, the bottom UI's own coordinates.
      static bool touching;
      touchPosition tp;
      hidTouchRead(&tp);
      const bool pressed = tp.px != 0 || tp.py != 0;
      if (pressed && !touching) BottomUi_TouchDown(tp.px, tp.py);
      else if (pressed) BottomUi_TouchMove(tp.px, tp.py);
      else if (touching) BottomUi_TouchUp();
      touching = pressed;
    }

    if (BottomUi_StartPaused() && (g_ui.req_reset || g_ui.req_load_state || game_state != 0x08)) BottomUi_SetStartPaused(false);
    const bool paused = g_ui.paused || BottomUi_StartPaused();
    // The intro's skip choice holds the game (intro_skip.h): no frame runs and the sound stops.
    const bool intro_hold = IntroSkip_Frame(g_input1_state);
    bool want_audio = g_ui.audio_on && !paused && !intro_hold;
    if (want_audio != audio_running) {
      audio_running = want_audio;
      g_audio_paused = !audio_running;
    }

    if (g_ui.req_reset) {
      RtlReset(1);
      GameSettings_Sync(true);
      BottomUi_GameReset();
      RetroAch_GameReset();
    }
    if (g_ui.req_save_state) {
      // The state is copied here, in a frame; the SD card gets it from another thread while the game goes on
      // (States_WriteAsync), so saving over an old state no longer stops the game.
      GameTextScreens_PutBack();
      char state_file[48];
      snprintf(state_file, sizeof(state_file), "saves/save%d.sav", g_ui.save_slot);
#if DEBUG_TOOLS
      const u64 ts0 = svcGetSystemTick();
#endif
      const u64 ts0_all = svcGetSystemTick();
      ByteArray state = { 0 };
      bool ok = RtlSaveSnapshotToMemory(&state);
      const u64 ts_copy = svcGetSystemTick();
      const bool shot = ok && CaptureStateShot();
      const u64 ts_shot = svcGetSystemTick();
      StateInfo info;
      BottomUi_StateInfoNow(g_ui.save_slot, &info);
      info.has_shot = shot;
      if (ok) {
        // The state, its .txt and its picture: all written by another thread. It frees the bytes.
        ok = States_SaveAsync(g_ui.save_slot, state.data, state.size, &info, shot ? g_state_shot : NULL);
      } else {
        ByteArray_Destroy(&state);
      }
      const u64 ts_start = svcGetSystemTick();
      BottomUi_StateSaved(g_ui.save_slot, ok, ok ? &info : NULL);
      const u64 ts_ui = svcGetSystemTick();
      StateTimingStart(g_ui.save_slot, TicksToMs(ts_copy - ts0_all), TicksToMs(ts_shot - ts_copy),
                       TicksToMs(ts_start - ts_shot), TicksToMs(ts_ui - ts_start));
#if DEBUG_TOOLS
      const u64 ts1 = ts_copy, ts2 = ts_ui;
#endif
      if (ok) RetroAch_StateSaved(g_ui.save_slot);
#if DEBUG_TOOLS
      LogStateTiming("save", g_ui.save_slot, ok, state_file, ts1 - ts0, ts2 - ts1, svcGetSystemTick() - ts2);
      DebugLink_StateDone(ok);
#endif
    }
    {   // a state written in the background that could not be
      const int failed = States_TakeFailed();
      if (failed >= 0) BottomUi_StateSaved(failed, false, NULL);
    }
    if (g_ui.req_load_state) {
      BottomUi_Busy();
      States_WaitWrites();   // the state may be the one being written
      char state_file[48];
      snprintf(state_file, sizeof(state_file), "saves/save%d.sav", g_ui.save_slot);
#if DEBUG_TOOLS
      const u64 tl0 = svcGetSystemTick();
#endif
      const bool ok = RtlSaveLoadFile(kSaveLoad_Load, state_file, g_ui.save_slot);
#if DEBUG_TOOLS
      const u64 tl1 = svcGetSystemTick();
#endif
      if (ok) GameSettings_Sync(true);   // the player's settings, not the ones the state was saved with (#70)
      BottomUi_StateLoaded(g_ui.save_slot, ok);
      if (ok) RetroAch_StateLoaded(g_ui.save_slot);
#if DEBUG_TOOLS
      LogStateTiming("load", g_ui.save_slot, ok, state_file, tl1 - tl0, 0, svcGetSystemTick() - tl1);
      DebugLink_StateDone(ok);
#endif
    }
    // A reset or a loaded state replaces VRAM without going through the PPU's data port,
    // which is how the GPU renderer learns what changed.
    if (g_ui.req_reset || g_ui.req_load_state) {
      GpuPpu_Invalidate();
      GameText_Forget();
    }
    g_ui.req_reset = g_ui.req_save_state = g_ui.req_load_state = false;
    StateTimingFrame();
    u64 t_logic = 0, t_draw = 0, t_ui = 0, t_pres = 0;
    DebugPerfExtra px;   // what the perf recorder writes for this frame
    memset(&px, 0, sizeof(px));
    bool presented = false, gpu_presented = false;
    if (!paused && !intro_hold) {
      // PPU drawing happens inside RtlRunFrame, so decide before running it.
      bool turbo_skip = (g_turbo ^ (is_replay & g_replay_turbo)) && (frameCtr & 0xf) != 0;
      // FRAMES: AUTO and LOCK 30 skip the drawing of a late frame, LOCK 30 also draws one frame in two.
      bool draw = !turbo_skip && !(g_ui.pacing != kPaceNoSkip && skip_render) && !(g_ui.pacing == kPaceLock30 && (frameCtr & 1));
      // Dumps and frame captures need this frame's CPU-rendered pixels, so the frame is
      // drawn, and drawn by the CPU (the GPU check draws it both ways).
      bool capture = false, dump = g_ui.req_dump, gpu_check = g_ui.req_gpu_check && g_ui.gpu_render;
      g_ui.req_dump = g_ui.req_gpu_check = false;
      if (g_ui.req_frame_dump) {
        g_ui.req_frame_dump = false;
        capture = Debug_FrameCaptureBegin();
        if (!capture) BottomUi_Toast(Debug_LastMessage());
      }
      draw |= capture || dump || gpu_check;
      bool gpu = draw && g_ui.gpu_render && !capture && !dump;
      if (gpu && !GpuPpu3ds_Init()) {
        gpu = g_ui.gpu_render = false;
        BottomUi_Toast("GPU renderer failed to start");
      }
      g_snes->disableRender = !draw;
      g_ppu_line_capture = gpu ? &g_line_capture : NULL;
      // Decided before the frame runs, like the game state the margin depends on. Not
      // from `gpu`: the margin changes game logic (which enemies run), and that must not
      // depend on whether this frame happens to be drawn.
      const int wide = g_ui.gpu_render ? WideMargin() : 0;
      const int edge = wide ? 0 : StereoEdge();
      const int margin = wide ? wide : edge;
      // PIXEL PERFECT also has 8 rows above and 8 below the 224 (SCALED fills the height).
      const int extra = wide && g_ui.pixel_perfect ? 8 : 0;

      g_gpu_ppu_obj_x = margin ? g_rtl_oam_shown_x : NULL;
      g_gpu_ppu_obj_y = margin ? g_rtl_oam_shown_y : NULL;
      g_gpu_ppu_obj_hud = margin ? g_rtl_oam_shown_hud : NULL;
      SmWide_SetView(margin, extra, extra, wide > 0);

      u64 t0 = svcGetSystemTick();
      GameSettings_Sync(false);   // before the buttons are translated with the game's assignments
      int inputs = IntroSkip_Filter(AutoBomb_Translate(AutoRun_Translate(ModernControls_Translate(g_input1_state | g_gamepad_buttons | CirclePadAsDpad()))));
      Cheats_BeforeFrame();
      {   // the HUD half the open bottom tab shows is not drawn on the top screen (OPTIONS -> HUD)
        const int hidden = BottomUi_HudHidden();
        SmWide_HideHud(hidden & 1, hidden & 2);
      }
      is_replay = RtlRunFrame(inputs);
#if DEBUG_TOOLS
      g_logic_frames++;
#endif
      RetroAch_DoFrame();
      g_ppu_line_capture = NULL;
      if (capture) {
        BottomUi_Busy();
        Debug_FrameCaptureEnd(g_pixels);
        BottomUi_Toast(Debug_LastMessage());
      }
      if (dump) {
        BottomUi_Busy();
        Debug_DumpScreen(g_pixels);
        BottomUi_Toast(Debug_LastMessage());
      }
      if (g_ui.repause) g_ui.paused = true, g_ui.repause = false;   // the report's frame has been taken
      Cheats_AfterFrame();
      SmWarp_AfterFrame();
      t_logic = svcGetSystemTick() - t0;
      frameCtr++;
      logic_window++;

      if (draw) {
        t0 = svcGetSystemTick();
        const char *why = NULL;
        const u64 t_build = svcGetSystemTick();
        // The margins this frame ended up with (SmWide leans them off room edges).
        int margin_l, margin_r, hud_x, bg2_dx, rows_top, rows_bottom, hud_y;
        SmWide_Margins(&margin_l, &margin_r, &hud_x, &bg2_dx);
        SmWide_Rows(&rows_top, &rows_bottom, &hud_y);
        GpuPpu_SetMargins(margin_l, margin_r);
        GpuPpu_SetMessageBoxMap(SmWide_Gameplay() ? kSmWideMessageBoxMap : -1);
        GpuPpu_SetCropToView(edge > 0);   // only the 3D's edge columns: not shown
        GpuPpu_SetExtraRows(rows_top, rows_bottom);
        GpuPpu_SetHudX(hud_x);
        GpuPpu_SetHudY(hud_y);
        // OPTIONS -> HUD SPREAD (#63): the status part to the left corner, the minimap to the right one,
        // both by the same share of the room there is: the margin each side, the extra rows above.
        const int spread = wide && SmWide_Gameplay() ? g_ui.hud_spread : 0;
        GpuPpu_SetHudSpread(wide * spread / 100, (rows_top + hud_y) * spread / 100);
        GpuPpu_SetSpritePriorityOrder(SmWide_Gameplay() && (osGet3DSliderState() > 0 || g_ui.force_3d));
        GpuPpu_SetLayerShiftX(1, bg2_dx);
        {   // The title's picture whole: generated art in the margins (loaded the first time it is wanted)
          static bool art_tried;
          const bool art = wide > 0 && SmWide_TitleArt();
          if (art && !art_tried) {
            static uint16_t px[kSceneArtPixels];
            art_tried = true;
            if (SceneArt_Read("title", px)) GpuPpu_SetSceneArt(px);
            else Debug_Log("scene art: no title art found");
          }
          GpuPpu_ShowSceneArt(art);
          GpuPpu3ds_SetMenuStars(wide > 0 && g_ui.pixel_perfect && SmWide_MenuView());
        }
        {   // Draygon's body: one copy of its picture (the tilemap repeats every 256 rows)
          int bx0, bx1, by0, by1;
          GpuPpu_SetLayerClip(-1, 0, 0, 0, 0);
          if (SmWide_Bg2Clip(&bx0, &bx1, &by0, &by1)) GpuPpu_SetLayerClip(1, bx0, bx1, by0, by1);
          else if (wide > 0 && SmWide_MenuView()) {   // the menu: its text and its starfield are not repeated
            GpuPpu_SetLayerClip(0, 0, 256, 0, 224);
            GpuPpu_SetLayerClip(1, 0, 256, 0, 224);
          } else if (wide > 0 && SmWide_GameOverView()) {   // game over: only its backdrop goes to the edges
            for (int layer = 0; layer < 3; layer++) GpuPpu_SetLayerClip(layer, 0, 256, 0, 224);
          }
        }
        GpuPpu_SetNarrowBg3Rows(wide ? kSmWideHudRows : 0);   // the HUD over the room: WIDE only
        GpuPpu_SetDeferTiles(224, true);   // animated tiles and palette changes: at most 224 decoded a frame, the rest later
        GpuPpu_SetNoSpriteWrap(margin_l || margin_r);
        GpuPpu_SetNarrowBg3Map(margin_l || margin_r ? kSmWideMessageBoxMap : -1);
        GpuPpu_SetWindow2Extent(margin_l || margin_r ? SmWide_Window2Extent() : NULL);
        int cone_window;
        const int16_t (*cone)[2] = SmWide_WindowCone(&cone_window);
        GpuPpu_SetWindowCone(cone_window, margin_l || margin_r ? cone : NULL);
        // The X-ray scope on (Xray_SetupStage7 sets the angle; time frozen until it is done): the scene flat in 3D (#69).
        GpuPpu_SetFlatScene((time_is_frozen_flag & 0xff) && xray_angle && hdma_ptr_1.bank == 0x98);
        GpuPpu_SetMode7UnderHud(wide && SmWide_Mode7());
        // Layers the owner sent to another stereo plane for this room (source/sm_plane_fixes.inc).
        const bool by_hand = SmWide_Gameplay() && SmPlanes_RoomHasRules();
        GpuPpu_SetPlaneRule(by_hand ? SmPlanes_LayerRule : NULL);
        GpuPpu_SetSlotPlanes(by_hand ? SmPlanes_SlotPlanes : NULL);
        GpuPpu_SetMode7Planes(SmWide_Gameplay() && SmPlanes_Mode7Key() ? SmPlanes_Mode7CellPlane : NULL, SmPlanes_Mode7Key(),
                        SmPlanes_Mode7BasePlane(), SmPlanes_Mode7FillReach(), SmPlanes_Mode7FillMode);
        GpuPpu_SetSpriteCap(SmWide_Gameplay() ? SmPlanes_SpriteCap() : 3);
        static bool was_by_hand;
        if (by_hand != was_by_hand) {   // for the debug log: a room that has planes set by hand
          was_by_hand = by_hand;
          if (by_hand) Debug_Log("planes set by hand in room %04X (%d rules in the file)", (unsigned)room_ptr, SmPlanes_RuleCount());
        }
        const bool built = gpu && GpuPpu_BuildFrame(g_snes->ppu, &g_line_capture, &g_gpu_frame, &why);
        if (built) {
          SmWide_AddMasks(&g_gpu_frame, &g_line_capture);
          px.build_ms = TicksToMs(svcGetSystemTick() - t_build);
          perf.gpu_build_ms += (px.build_ms - perf.gpu_build_ms) * 0.1f;
          {
            const GpuPpuStats *gs = GpuPpu_LastStats();
            px.lines_ms = TicksToMs(gs->t_lines), px.diff_ms = TicksToMs(gs->t_diff);
            px.sprites_ms = TicksToMs(gs->t_sprites), px.bg_ms = TicksToMs(gs->t_bg);
            px.tiles = gs->tiles_decoded, px.quads = g_gpu_frame.quad_count, px.bands = g_gpu_frame.band_count;
            px.tiles_reused = gs->tiles_reused, px.why_fresh = gs->tiles_fresh, px.why_map = gs->tiles_map;
            px.why_pal = gs->tiles_pal, px.why_char = gs->tiles_char, px.why_plane = gs->tiles_plane;
            px.tiles_deferred = gs->tiles_deferred, px.tiles_pending = GpuPpu_PendingTiles();
            px.gpu_test = g_ui.gpu_test;
          }
          static uint32_t overlay_px[64 * 64];
          GpuPpu3ds_SetOverlay(BottomUi_DrawOverlayInto(overlay_px, 64, 64, &perf) ? overlay_px : NULL, g_ui.fps_overlay);
          static uint32_t toast_px[512 * 64];
          GpuPpu3ds_SetToast(BottomUi_DrawTopToastInto(toast_px) ? toast_px : NULL);
          SetTopPrompt();
          GpuPpu3ds_SetPlaneTint(g_ui.plane_tint);
          GpuPpu3ds_SetForceTwoEyes(g_ui.force_3d);
          GpuPpu3ds_SetGpuTest(g_ui.gpu_test);
          const u64 t_dp = svcGetSystemTick();
          GpuPpu3ds_DrawAndPresent(&g_gpu_frame, g_ui.pixel_perfect, Stereo3dSlider(), SmWide_Gameplay(), SmPlanes_Screen());
          px.draw_present_ms = TicksToMs(svcGetSystemTick() - t_dp);
          px.eyes = GpuPpu3ds_LastEyes(), px.slider = osGet3DSliderState();
          GpuPpu3ds_LastSubmitParts(&px.submit_tex_ms, &px.submit_eyes_ms, &px.submit_end_ms);
          GpuPpu3ds_LastGpuTimes(&px.gpu_draw_ms, &px.gpu_proc_ms, &px.cmdbuf);
          float wait_ms, submit_ms;
          GpuPpu3ds_LastTimes(&wait_ms, &submit_ms);
          px.wait_ms = wait_ms, px.submit_ms = submit_ms;
          GpuPpu3ds_LastTexStats(&px.tex_copy_ms, &px.tex_flush_ms, &px.tex_runs, &px.tex_kb);
          perf.gpu_wait_ms += (wait_ms - perf.gpu_wait_ms) * 0.1f;
          perf.gpu_submit_ms += (submit_ms - perf.gpu_submit_ms) * 0.1f;
          gpu_presented = true;
          perf.gpu_frames++;
          if (gpu_check) GpuCheck();
        } else {
          if (gpu) {
            // The GPU path refused this frame: draw it with the CPU from the capture.
            perf.gpu_fallbacks++;
            perf.gpu_reason = why;
            ppu_replayLines(g_snes->ppu, &g_line_capture, 1, g_line_capture.last_line);
            if (gpu_check) BottomUi_Toast(why);
          }
          // The GPU may still be presenting its last frame into the framebuffer.
          if (g_top_by_gpu) GpuPpu3ds_WaitIdle();
          DrawPpuFrame(g_ui.pixel_perfect, g_top_wide);
        }
        g_top_by_gpu = gpu_presented;
        g_top_wide = built && g_gpu_frame.x0 < 0 && g_gpu_frame.show_x0 < 0;
        t_draw = svcGetSystemTick() - t0;
        presented = true;
      }
    } else {
      presented = true;   // keep the bottom screen alive while paused
      if ((intro_hold || BottomUi_StartPaused()) && g_top_by_gpu) {   // the choice, or PAUSED, over the last frame, which stays
        SetTopPrompt();
        PresentLastFrame();
      }
    }

    static uint32_t held_frames;   // the bottom screen's blinks go on while START holds the game
    if (BottomUi_StartPaused()) held_frames++;
    perf.frames = frameCtr + held_frames;
    perf.audio_ms = g_audio_ms;
    perf.audio_part_ms[0] = TicksToMs(g_audio_prof_last[kAudioProf_LockWait]);
    perf.audio_part_ms[1] = TicksToMs(g_audio_prof_last[kAudioProf_SpcLoop]);
    perf.audio_part_ms[2] = TicksToMs(g_audio_prof_last[kAudioProf_DspCycles]);
    perf.audio_part_ms[3] = TicksToMs(g_audio_prof_last[kAudioProf_Resample]);
    perf.gpu_calibration = GpuPpu3ds_CalibrationText();
    if (!paused) {
      // Light smoothing so the numbers are readable.
      perf.logic_ms += (TicksToMs(t_logic) - perf.logic_ms) * 0.1f;
      if (t_draw) perf.draw_ms += (TicksToMs(t_draw) - perf.draw_ms) * 0.1f;
    }

    // A skipped frame must not touch or swap the (double buffered) screens:
    // swapping without drawing would show the frame before last. While the GPU
    // renderer owns the top screen, citro3d swaps it and only the bottom is ours.
    bool swapped = false;
    // Scene recorder: the frame as shown, from the framebuffer before the swap or from
    // the GPU's top target.
    const bool record = presented && !paused && SceneRec_WantFrame();
    if (presented && !g_top_by_gpu) {
      swapped = true;
      BottomUi_DrawTopOverlay(&perf);
      if (record) RecordTop(UiDraw_Screen(GFX_TOP).px, frameCtr, t_logic, t_draw);
      u64 t1 = svcGetSystemTick();
      BottomUi_Frame(&perf);
      t_ui = svcGetSystemTick() - t1;
      t1 = svcGetSystemTick();
      UiDraw_Present(GFX_TOP, gfxIs3D());
      UiDraw_Present(GFX_BOTTOM, false);
      FlushScreen(GFX_TOP, GFX_LEFT);
      if (gfxIs3D()) FlushScreen(GFX_TOP, GFX_RIGHT);
      FlushScreen(GFX_BOTTOM, GFX_LEFT);
      gfxSwapBuffers();
      UiDraw_Swapped();
      t_pres = svcGetSystemTick() - t1;
      shown_window++;
    } else {
      if (presented) {
        swapped = true;
        shown_window++;
      }
      if (record) RecordTop(GpuPpu3ds_ReadTop(), frameCtr, t_logic, t_draw);
      u64 t1 = svcGetSystemTick();
      // The bottom screen's last swap not shown yet (a slow frame before this one): its work waits a frame rather
      // than block here on a vblank (up to 16 ms at 268 MHz, the map's hitch with UiDraw_WaitSwapShown).
      const bool ui_changed = UiDraw_SwapPending() ? false : BottomUi_Frame(&perf);
      t_ui = svcGetSystemTick() - t1;
      if (ui_changed) {
        // Nothing new on the top screen from us (skipped frame, or the
        // GPU presents it), but the UI changed: swap the bottom screen only.
        t1 = svcGetSystemTick();
        Rect part;
        if (BottomUi_PresentRect(&part)) UiDraw_PresentRect(GFX_BOTTOM, part);   // a clock or a blinking mark
        else UiDraw_Present(GFX_BOTTOM, false);
        FlushScreen(GFX_BOTTOM, GFX_LEFT);
        gfxScreenSwapBuffers(GFX_BOTTOM, false);
        UiDraw_Swapped();
        t_pres = svcGetSystemTick() - t1;
        swapped = true;
      }
    }

    // Measure how long the whole iteration took, before the pacing delay.
    u64 now = svcGetSystemTick();
    float work_ms = TicksToMs(now - frame_start);
    perf.frame_ms += (work_ms - perf.frame_ms) * 0.1f;
    px.ui_ms = TicksToMs(t_ui), px.present_ms = TicksToMs(t_pres), px.present_wait_ms = UiDraw_TakeWaitMs();
    NoteUiCost(px.ui_ms, px.present_ms, px.present_wait_ms);
#if DEBUG_TOOLS
    // A frame that took over 100 ms, with where the time went (at most 30 lines per run).
    static int slow_logged;
    if (work_ms > 100.0f && slow_logged < 30) {
      slow_logged++;
      Debug_Log("slow frame: %.0f ms | logic %.1f draw %.1f ui %.1f present %.1f (wait %.1f) | heap free %lu KB, linear free %lu KB",
                work_ms, TicksToMs(t_logic), TicksToMs(t_draw), TicksToMs(t_ui), TicksToMs(t_pres), px.present_wait_ms,
                (unsigned long)(mallinfo().fordblks >> 10), (unsigned long)(linearSpaceFree() >> 10));
    }
#endif
    if (!paused)
      Debug_PerfFrame(TicksToMs(t_logic), TicksToMs(t_draw), perf.audio_ms, work_ms, presented, perf.audio_part_ms, &px);
    float window_ms = TicksToMs(now - fps_window_start);
    if (window_ms >= 1000.0f) {
      perf.fps = shown_window * 1000.0f / window_ms;
      perf.game_fps = logic_window * 1000.0f / window_ms;
      fps_window_start = now;
      logic_window = shown_window = 0;
      LogPeriodic(&perf);
    }

    if (paused) {
      if (swapped) {
        gspWaitForVBlank();
        UiDraw_VBlankSeen();
      } else {
        SleepMs(16);
      }
      frame_start = svcGetSystemTick();
      continue;
    }

    // With time to spare, let the display pace us. Two swaps inside one vblank
    // leave the next draw in the buffer that is being scanned out, which shows
    // as torn, half-painted screens (seen first on the bottom UI).
    if (swapped && work_ms < 15.0f) {
      gspWaitForVBlank();
      UiDraw_VBlankSeen();
      lastTick = NowMs();   // locked to the display: drop accumulated drift
      skip_render = false;
      skipped_in_a_row = 0;
      frame_start = svcGetSystemTick();
      continue;
    }

    // Frame delay for 60 fps
    static const uint8 delays[3] = { 17, 17, 16 };
    lastTick += delays[frameCtr % 3];
    uint32 curTick = NowMs();

    if (lastTick > curTick) {
      uint32 delta = lastTick - curTick;
      if (delta > 500) {
        lastTick = curTick - 500;
        delta = 500;
      }
      SleepMs(delta);
      skip_render = false;
      skipped_in_a_row = 0;
    } else {
      // Already late for the next frame: skip drawing it, but not forever.
      skip_render = (curTick - lastTick) >= 4 && skipped_in_a_row < kMaxSkipInARow;
      skipped_in_a_row = skip_render ? skipped_in_a_row + 1 : 0;
      if (curTick - lastTick > 500) lastTick = curTick;
    }
    frame_start = svcGetSystemTick();
  }

  // Cleanup. Each step is noted in debug/sm-exit.txt first: closing from the HOME menu
  // has been seen to hang on "Closing software", and the file shows the step it hung in.
  ExitStep("loop left");
  States_WaitWrites();
  SramWriter_Flush();
  ExitStep("save file written");
  if (FtpServer_Running()) FtpServer_Stop();
  RetroAch_Shutdown();
  ExitStep("achievements done");
  GpuPpu3ds_Exit();
  ExitStep("gpu done");
  BottomUi_Exit();
  ExitStep("ui done");
  AudioStop();
  ExitStep("audio closed");
  free(g_audiobuffer);
  hidExit();
  gfxExit();
  ExitStep("gfx closed");
  if (!HbInstall_RomfsClosed()) romfsExit();
  ExitStep("returning");
  if (g_exit_file) fclose(g_exit_file);

  return 0;
}
