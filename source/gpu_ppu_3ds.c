#include "gpu_ppu_3ds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <3ds.h>
#include <citro3d.h>

#include "debug_tools.h"
#include "gpu_ppu_shbin.h"
#include "stereo_depth.h"

// Two 512x256 RGBA8 targets with depth+stencil: the main screen and the subscreen
// (the SNES colour-math source). Screen pixel (x, y) is target pixel (x + g_off_x,
// y + kTexOffY), so the WIDE margins and extra rows (GpuFrame.x0, y0) fit; g_off_x follows
// each frame's left margin (they lean to one side next to a room edge). Each band is drawn like the CPU renderer composes a
// line (GpuBand in gpu_ppu.h):
//   depth   = priority level; BG quads pass where theirs is greater
//   stencil = bit 0: a sprite already owns the pixel (first in OAM order wins)
//             bit 1: colour math applies to the pixel's current owner
//             bits 2-4: the stereo plane of that owner (only kept while bit 1 is set): the subscreen,
//                       added to it, takes that plane's shift, so an effect drawn over a thing is at its depth
// then colour math as blended passes where stencil bit 1 is set, and the result is
// drawn scaled to the top screen with the brightness as a constant multiply.
//
// Things that cannot be known without running on the GPU are measured once at start-
// up (Calibrate): which depth test means "higher level wins", whether a texture
// rendered to is read back the same way up, and how a display transfer orders rows.

typedef struct {
  float x, y, z, u, v;
} Vtx;

enum { kMaxVerts = (kGpuMaxQuads + 256) * 6 * 2,   // two eyes
       kTexW = 512, kTexH = 256, kTexOffXCalib = 128,
       kTexOffY = kGpuMaxExtraRows };

static bool g_ready, g_failed;
static DVLB_s *g_dvlb;
static shaderProgram_s g_prog;
static int g_uloc_proj;
static C3D_AttrInfo g_attr;
static C3D_BufInfo g_buf;
static C3D_Tex g_main_tex, g_sub_tex;
static C3D_RenderTarget *g_rt_main, *g_rt_sub, *g_rt_top, *g_rt_top_right;
static C3D_Mtx g_proj_tex, g_proj_top;
static int g_off_x = kTexOffXCalib;   // target column of screen column 0

static void SetTexOffset(int off_x) {
  g_off_x = off_x;
  // Screen (x, y) -> target (x + g_off_x, y + kTexOffY).
  Mtx_Ortho(&g_proj_tex, -off_x, kTexW - off_x, kTexH - kTexOffY, -kTexOffY, 1, -1, true);
}
static Vtx *g_vbo;
static int g_nverts;
static GPU_TESTFUNC g_depth_greater = GPU_GREATER;
static bool g_rt_flip_v;          // a rendered texture comes back upside down when sampled
static bool g_readback_flipped;   // display transfer output starts at the bottom row
static char g_calib_text[64] = "not started";
static uint32_t *g_readback;      // 256x256 linear RGBA8

#define DISPLAY_TRANSFER_FLAGS                                                                          \
  (GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) |                      \
   GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8) |       \
   GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

// ---- Textures (GpuBackend_*) --------------------------------------------------------------

// The renderer decodes texels into a copy in ordinary memory (GpuTex.px, the "shadow"); the rows it changed are copied to
// the texture the GPU samples only once the previous frame is done (GpuPpu3ds_DrawAndPresent: C3D_FrameBegin has waited by
// then). Writing the texture in place had the GPU sampling half-rewritten tiles (the A66A statues, #19), and waiting for
// the GPU before the first write cost a whole GPU frame on every frame that decoded anything.
typedef struct {
  C3D_Tex tex;       // first, so (C3D_Tex *)GpuTex.impl works
  uint16_t *px;      // the shadow
  int w;
  int b0, b1;        // 8-row blocks written since the last copy: [b0, b1)
  uint32_t *blocks;  // 8x8 blocks written one by one since the last copy (GpuBackend_TexBlockWritten), a bit each
  int bw0, bw1;      // the words of `blocks` that have bits set: [bw0, bw1)
  bool queued;
} TexImpl;

enum { kMaxDirtyTex = 1024 };
static TexImpl *g_dirty[kMaxDirtyTex];
static int g_dirty_n;

// Blocks this close together (in blocks of 128 bytes) are copied and flushed in one go. Measured on a
// 2DS (perf CSV, 628 scattered tiles): a GSPGPU_FlushDataCache call cost ~0.108 ms whatever its size
// (+ 0.0016 ms/KB) and the memcpy ~0.011 ms/KB, i.e. ~1.4 us per 128-byte block: a clean gap is
// cheaper to copy than to flush around while it is shorter than ~80 blocks. FlushCache (below) costs
// ~0.05 ms a call, so the gap could be ~35 blocks now; not re-tuned.
enum { kRunGap = 80 };

// What the last FlushTextures spent (for the perf recorder): copying to the textures, flushing the
// data cache, the flush calls made and the bytes copied.
static u64 g_tex_copy_ticks, g_tex_flush_ticks;
static int g_tex_runs, g_tex_bytes;

// Writes the CPU's cached data back to memory for the GPU. The kernel call, not GSPGPU_FlushDataCache: that is a
// request to GSP, which runs on core 1 and waits for its turn while the game holds 80 % of that core (MaxCpu 0xD0).
static inline void FlushCache(const void *p, size_t bytes) {
  svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)p, (u32)bytes);
}

static void CopyRun(uint16_t *dst, const uint16_t *src, size_t bytes) {
  const u64 t0 = svcGetSystemTick();
  memcpy(dst, src, bytes);
  const u64 t1 = svcGetSystemTick();
  FlushCache(dst, bytes);
  g_tex_copy_ticks += t1 - t0;
  g_tex_flush_ticks += svcGetSystemTick() - t1;
  g_tex_runs++;
  g_tex_bytes += (int)bytes;
}

// What the GPU itself spent on the last frame it finished (citro3d's counters): drawing, processing the
// command list, and how full the command buffer got (0..1).
void GpuPpu3ds_LastGpuTimes(float *draw_ms, float *proc_ms, float *cmdbuf) {
  *draw_ms = C3D_GetDrawingTime();
  *proc_ms = C3D_GetProcessingTime();
  *cmdbuf = C3D_GetCmdBufUsage();
}

void GpuPpu3ds_LastTexStats(float *copy_ms, float *flush_ms, int *runs, int *kb) {
  *copy_ms = (float)((double)g_tex_copy_ticks * 1000.0 / SYSCLOCK_ARM11);
  *flush_ms = (float)((double)g_tex_flush_ticks * 1000.0 / SYSCLOCK_ARM11);
  *runs = g_tex_runs;
  *kb = g_tex_bytes / 1024;
}

static void CopyBlocks(TexImpl *im) {
  const int words = im->bw1;
  int run0 = -1, last = -1;
  uint16_t *dst = (uint16_t *)im->tex.data;
  for (int wi = im->bw0; wi < words; wi++) {
    uint32_t bits = im->blocks[wi];
    im->blocks[wi] = 0;
    while (bits) {
      const int b = wi * 32 + __builtin_ctz(bits);
      bits &= bits - 1;
      if (run0 >= 0 && b - last > kRunGap) {
        CopyRun(dst + (size_t)run0 * 64, im->px + (size_t)run0 * 64, (size_t)(last - run0 + 1) * 128);
        run0 = -1;
      }
      if (run0 < 0) run0 = b;
      last = b;
    }
  }
  if (run0 >= 0) CopyRun(dst + (size_t)run0 * 64, im->px + (size_t)run0 * 64, (size_t)(last - run0 + 1) * 128);
  im->bw0 = im->bw1 = 0;
}

static void CopyDirty(TexImpl *im) {
  if (im->b1 > im->b0) {
    const size_t off = (size_t)im->b0 * 8 * im->w, n = (size_t)(im->b1 - im->b0) * 8 * im->w;
    CopyRun((uint16_t *)im->tex.data + off, im->px + off, n * 2);
  }
  if (im->bw1 > im->bw0) CopyBlocks(im);
  im->b0 = im->b1 = 0;
  im->queued = false;
}

bool GpuBackend_TexCreate(GpuTex *t, int w, int h) {
  TexImpl *im = (TexImpl *)calloc(1, sizeof(TexImpl));
  uint16_t *shadow = (uint16_t *)calloc((size_t)w * h, 2);
  uint32_t *blocks = (uint32_t *)calloc((size_t)(w >> 3) * (h >> 3) / 32 + 1, 4);
  if (!im || !shadow || !blocks) {
    free(im);
    free(shadow);
    free(blocks);
    return false;
  }
  im->blocks = blocks;
  // Linear memory (not VRAM): the CPU copies the rows into it.
  if (!C3D_TexInit(&im->tex, w, h, GPU_RGBA5551)) {
    free(im->blocks);
    free(im);
    free(shadow);
    return false;
  }
  C3D_TexSetFilter(&im->tex, GPU_NEAREST, GPU_NEAREST);
  C3D_TexSetWrap(&im->tex, GPU_REPEAT, GPU_REPEAT);
  memset(im->tex.data, 0, (size_t)w * h * 2);
  FlushCache(im->tex.data, (size_t)w * h * 2);
  im->px = shadow;
  im->w = w;
  t->px = shadow;
  t->w = w;
  t->h = h;
  t->impl = im;
  return true;
}
void GpuBackend_TexFree(GpuTex *t) {
  if (t->impl) {
    TexImpl *im = (TexImpl *)t->impl;
    for (int i = 0; i < g_dirty_n; i++)
      if (g_dirty[i] == im) g_dirty[i] = g_dirty[--g_dirty_n];
    C3D_TexDelete(&im->tex);
    free(im->blocks);
    free(im);
  }
  free(t->px);
  memset(t, 0, sizeof(*t));
}
static void WaitGpu(void);
static bool g_any_frame;
static u64 g_tex_wait_ticks;   // counted into the frame's "wait for GPU" (a copy forced out of turn)
// Copies every changed row to the textures the GPU samples: only when the GPU is not drawing (after C3D_FrameBegin).
static void FlushTextures(void) {
  g_tex_copy_ticks = g_tex_flush_ticks = 0;
  g_tex_runs = g_tex_bytes = 0;
  for (int i = 0; i < g_dirty_n; i++) CopyDirty(g_dirty[i]);
  g_dirty_n = 0;
}
void GpuBackend_TexBlockWritten(GpuTex *t, int block) {
  TexImpl *im = (TexImpl *)t->impl;
  if (!im || block < 0 || block >= (t->w >> 3) * (t->h >> 3)) return;
  const int wi = block >> 5;
  im->blocks[wi] |= 1u << (block & 31);
  if (im->bw1 <= im->bw0) im->bw0 = wi, im->bw1 = wi + 1;
  else {
    if (wi < im->bw0) im->bw0 = wi;
    if (wi + 1 > im->bw1) im->bw1 = wi + 1;
  }
  if (im->queued) return;
  if (g_dirty_n >= kMaxDirtyTex) {   // see GpuBackend_TexWritten
    WaitGpu();
    CopyDirty(im);
    return;
  }
  im->queued = true;
  g_dirty[g_dirty_n++] = im;
}

void GpuBackend_TexWritten(GpuTex *t, int y0, int y1) {
  if (y0 < 0) y0 = 0;
  if (y1 > t->h) y1 = t->h;
  if (y1 <= y0 || !t->impl) return;
  // Texels are stored by 8-row blocks of the whole width.
  TexImpl *im = (TexImpl *)t->impl;
  const int b0 = y0 >> 3, b1 = (y1 + 7) >> 3;
  if (im->queued) {
    if (im->b1 <= im->b0) im->b0 = b0, im->b1 = b1;   // queued by single blocks so far: no row range yet
    else {
      if (b0 < im->b0) im->b0 = b0;
      if (b1 > im->b1) im->b1 = b1;
    }
    return;
  }
  im->b0 = b0, im->b1 = b1;
  if (g_dirty_n >= kMaxDirtyTex) {   // not reachable with the renderer's few dozen textures: be safe anyway
    WaitGpu();
    CopyDirty(im);
    return;
  }
  im->queued = true;
  g_dirty[g_dirty_n++] = im;
  im->b0 = b0, im->b1 = b1;
}
void GpuBackend_BeforeTexWrite(void) {}   // nothing to wait for: the texels go to the shadow


// ---- Drawing helpers ------------------------------------------------------------------------

static inline uint32_t Expand5(int c) { return (uint32_t)((c << 3) | (c >> 2)); }

// citro3d colours are 0xAABBGGRR.
static uint32_t ColorFrom555(uint16_t c, int alpha) {
  return Expand5(c & 31) | Expand5((c >> 5) & 31) << 8 | Expand5((c >> 10) & 31) << 16 | (uint32_t)alpha << 24;
}

static void EnvTexture(void) {
  C3D_TexEnv *e = C3D_GetTexEnv(0);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_Both, GPU_TEXTURE0, 0, 0);
  C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
}

static void EnvSolid(uint32_t rgba) {
  C3D_TexEnv *e = C3D_GetTexEnv(0);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_Both, GPU_CONSTANT, 0, 0);
  C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
  C3D_TexEnvColor(e, rgba);
}

// Colour from the constant, alpha from the texture (to alpha-test on it).
static void EnvConstRgbTexAlpha(uint32_t rgba) {
  C3D_TexEnv *e = C3D_GetTexEnv(0);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_RGB, GPU_CONSTANT, 0, 0);
  C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE0, 0, 0);
  C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE);
  C3D_TexEnvColor(e, rgba);
}

// The texel's colour where its alpha is 1, the constant's where it is 0 (alpha comes from the texture).
static void EnvTexOverConst(uint32_t rgba) {
  C3D_TexEnv *e = C3D_GetTexEnv(0);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, GPU_CONSTANT, GPU_TEXTURE0);
  C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
  C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
  C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE0, 0, 0);
  C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
  C3D_TexEnvColor(e, rgba);
}

static void EnvModulate(uint32_t rgba) {
  C3D_TexEnv *e = C3D_GetTexEnv(0);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_Both, GPU_TEXTURE0, GPU_CONSTANT, 0);
  C3D_TexEnvFunc(e, C3D_Both, GPU_MODULATE);
  C3D_TexEnvColor(e, rgba);
}

// Debug plane tint: the quad's own texel replaced by a flat, opaque colour in a second stage
// (an interpolation with alpha 1: a dark picture over a dark plane must not look the same as
// one on a far plane); the alpha stays the texel's so the alpha test and the silhouettes are unchanged. Stage 1 goes back to a plain init when the pass is over.
static bool g_force_two_eyes;
void GpuPpu3ds_SetForceTwoEyes(bool on) { g_force_two_eyes = on; }
// Debug GPU TEST (kGpuTest*): one pass left out or made cheaper, to see in the perf CSV's gpu_draw_ms what it costs the
// GPU. The picture is wrong while it is on.
static int g_gpu_test;
void GpuPpu3ds_SetGpuTest(int mode) { g_gpu_test = mode; }
static int g_last_eyes;
int GpuPpu3ds_LastEyes(void) { return g_last_eyes; }
static C3D_RenderTarget *g_rt_top_dummy;   // the forced second eye's target: drawn into, never output
static int g_plane_tint;   // kPlaneTint*
void GpuPpu3ds_SetPlaneTint(int mode) { g_plane_tint = mode; }

static void EnvPlaneTint(uint32_t rgb) {
  C3D_TexEnv *e = C3D_GetTexEnv(1);
  C3D_TexEnvInit(e);
  C3D_TexEnvSrc(e, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_CONSTANT);
  C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
  C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
  C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, 0, 0);
  C3D_TexEnvFunc(e, C3D_Alpha, GPU_REPLACE);
  C3D_TexEnvColor(e, (rgb >> 16 & 0xff) | (rgb & 0xff00) | (rgb & 0xff) << 16 | 255u << 24);   // 0xAABBGGRR
}

static void BlendOff(void) {
  C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
}

// Stereo: the eye being drawn, each plane's shift for it in SNES pixels (whole pixels,
// StereoDepth_EyeOffset), and whether the frame is gameplay (StereoFrame).
static int g_eye_dx[kStereoPlaneCount];
static float g_slider;   // the 3D slider while two eyes are drawn, else 0
static int g_eye_sign;   // +1 left eye, -1 right
static StereoFrame g_stereo_frame;

// The plane of a quad, from what the frame builder put in it: its level and flags
// (gpu_ppu.c: kBgLevel, sprites at 4 * priority + 2). `hud`: in the HUD list.
static StereoPlane QuadPlane(const GpuQuad *qd, bool hud) {
  // Without WIDE the HUD stays in its band: SM's HUD is BG3 on the top 32 rows.
  if (g_stereo_frame.gameplay && !(qd->flags & (kGpuQuadObj | kGpuQuadAffine)) && (qd->level == 15 || qd->level == 1) &&
      qd->y + qd->h <= 32)
    hud = true;
  // A plane chosen by hand for this layer of this room (sm_planes.c): never over the HUD or outside gameplay.
  if (qd->plane && !hud && g_stereo_frame.gameplay) return (StereoPlane)(qd->plane - 1);
  const StereoItem it = StereoDepth_ItemOfLevel(qd->level, qd->flags & kGpuQuadObj, qd->flags & kGpuQuadAffine, hud);
  return StereoDepth_Plane(&g_stereo_frame, &it);
}

// Depth for a priority level (0 = backdrop .. 15).
static inline float LevelZ(int level) { return -((float)level + 0.5f) / 16.0f; }

static int g_batch_first;

static void BatchBegin(void) { g_batch_first = g_nverts; }

static void PushQuad(float x0, float y0, float x1, float y1, float z, float u0, float v0, float u1, float v1) {
  if (g_nverts + 6 > kMaxVerts) return;
  Vtx *v = &g_vbo[g_nverts];
  v[0] = (Vtx){ x0, y0, z, u0, v0 };
  v[1] = (Vtx){ x1, y0, z, u1, v0 };
  v[2] = (Vtx){ x0, y1, z, u0, v1 };
  v[3] = (Vtx){ x1, y0, z, u1, v0 };
  v[4] = (Vtx){ x1, y1, z, u1, v1 };
  v[5] = (Vtx){ x0, y1, z, u0, v1 };
  g_nverts += 6;
}

// The GPU reads the vertices only once the frame is submitted, so the cache is flushed
// once per frame (EndFrame) rather than per batch: each flush is a system call, and a
// frame has dozens of batches (2DS: ~3 ms of submit time per frame).
// Like PushQuad, with texture coordinates at each corner: top-left, top-right,
// bottom-left, bottom-right (an affine, mode 7, quad).
static void PushQuad4(float x0, float y0, float x1, float y1, float z, const float uv[4][2]) {
  if (g_nverts + 6 > kMaxVerts) return;
  Vtx *v = &g_vbo[g_nverts];
  v[0] = (Vtx){ x0, y0, z, uv[0][0], uv[0][1] };
  v[1] = (Vtx){ x1, y0, z, uv[1][0], uv[1][1] };
  v[2] = (Vtx){ x0, y1, z, uv[2][0], uv[2][1] };
  v[3] = (Vtx){ x1, y0, z, uv[1][0], uv[1][1] };
  v[4] = (Vtx){ x1, y1, z, uv[3][0], uv[3][1] };
  v[5] = (Vtx){ x0, y1, z, uv[2][0], uv[2][1] };
  g_nverts += 6;
}

// Mode 7 quad: the GPU samples pixel (i, r) at its centre, so the coordinate at the
// top-left corner is half a step (per pixel and per row) before the position of pixel
// (0, 0). A small bias keeps exact texel boundaries on the right side of the GPU's
// limited precision: with every value a multiple of 64 (identity or simple scales)
// positions are quarter texels and 1/8 texel is safe; otherwise half a unit (1/512).
static void PushAffine(const GpuQuad *qd, int dx) {
  enum { kPlane = 1024 * 256 };
  const double bias = ((qd->ax | qd->ay | qd->adx | qd->ady | qd->ardx | qd->ardy) & 63) == 0 ? 32.0 : 0.5;
  double px = qd->ax, py = qd->ay;
  if (!(qd->flags & kGpuQuadBorder)) {   // it wraps: only the position within the plane matters
    px = (double)((uint32_t)qd->ax % kPlane);
    py = (double)((uint32_t)qd->ay % kPlane);
  }
  float uv[4][2];
  for (int c = 0; c < 4; c++) {
    const double i = (c & 1) ? qd->w - 0.5 : -0.5, r = (c & 2) ? qd->h - 0.5 : -0.5;
    const double tx = px + qd->adx * i + qd->ardx * r + bias, ty = py + qd->ady * i + qd->ardy * r + bias;
    uv[c][0] = (float)(tx / kPlane);
    uv[c][1] = (float)(1.0 - ty / kPlane);
  }
  PushQuad4(qd->x + dx, qd->y, qd->x + qd->w + dx, qd->y + qd->h, LevelZ(qd->level), uv);
}

static void BatchDraw(void) {
  const int n = g_nverts - g_batch_first;
  if (n <= 0) return;
  C3D_DrawArrays(GPU_TRIANGLES, g_batch_first, n);
  g_batch_first = g_nverts;
}

static void EndFrame(void) {
  if (g_nverts) FlushCache(g_vbo, (size_t)g_nverts * sizeof(Vtx));
  C3D_FrameEnd(0);
}

static void SolidRect(int x0, int y0, int x1, int y1, int level) {
  BatchBegin();
  PushQuad((float)x0, (float)y0, (float)x1, (float)y1, LevelZ(level), 0, 0, 0, 0);
  BatchDraw();
}

// v for row `y` of a texture: row 0 is at v = 1 (see GpuTexelIndex and mzm's atlas).
static inline float TexV(const GpuTex *t, int y) { return 1.0f - (float)y / (float)t->h; }

// Screen row `y` of a texture the GPU rendered into.
static inline float RtV(int y) {
  const float t = (float)(y + kTexOffY) / kTexH;
  return g_rt_flip_v ? t : 1.0f - t;
}

// Texture u of screen column x in a render target.
static inline float RtU(int x) { return (float)(x + g_off_x) / kTexW; }

static void SetTarget(C3D_RenderTarget *rt, const C3D_Mtx *proj) {
  C3D_FrameDrawOn(rt);
  C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, g_uloc_proj, proj);
}

// ---- One screen of one band ---------------------------------------------------------------

// Draws the band's quads [first, first+count) over what is already there.
// `over`: plain painting over what is there, no depth or stencil (GpuFrame's HUD list).
static bool g_fx_front;   // drawing a band whose scene is on the subscreen: its main BG3 is the fog added over it
static bool g_flat_sub;   // drawing the subscreen: its quads take no shift, the colour math gives it its owner's

// ---- Strip runs (two eyes) ----------------------------------------------------------------
// A layer with a per-line scroll (the heat rooms' lava surface, water) comes as a run of quads one or two rows high. The GPU
// pays for each quad far more than for its pixels (GPU TEST on the 2DS: ~9 us a quad), and with the 3D on it paid twice. With
// two eyes each run is drawn once a frame, unshifted, into a target of its own, and each eye draws it as one quad moved by the
// run's plane, as mzm does with its haze (one strip per scanline per frame instead of per eye). Same texels: a 1:1 copy.
enum { kMaxRuns = 4, kRunMinStrips = 6, kRunMaxStripH = 4 };
typedef struct { int first, count, x0, y0, x1, y1; } StripRun;
static StripRun g_runs[kMaxRuns];
static int g_run_count;
static uint8_t g_run_at[kGpuMaxQuads];   // run index + 1 for the run's first quad, 0 otherwise
static C3D_Tex g_run_tex[kMaxRuns];
static C3D_RenderTarget *g_run_rt[kMaxRuns];
static int g_run_ready;   // 0 not tried, 1 allocated, -1 failed (no runs then)

static bool RunsInit(void) {
  if (g_run_ready) return g_run_ready > 0;
  g_run_ready = -1;
  for (int i = 0; i < kMaxRuns; i++) {
    // RGBA5551 like the textures they copy: lossless, half the VRAM.
    if (!C3D_TexInitVRAM(&g_run_tex[i], kTexW, kTexH, GPU_RGBA5551)) return false;
    C3D_TexSetFilter(&g_run_tex[i], GPU_NEAREST, GPU_NEAREST);
    g_run_rt[i] = C3D_RenderTargetCreateFromTex(&g_run_tex[i], GPU_TEXFACE_2D, 0, -1);
    if (!g_run_rt[i]) return false;
  }
  g_run_ready = 1;
  return true;
}

static bool SameStripLayer(const GpuQuad *a, const GpuQuad *b) {
  return a->tex == b->tex && a->level == b->level && a->flags == b->flags && a->plane == b->plane;
}

// The runs among quads [first, first+count): consecutive BG quads of one layer, each at most kRunMaxStripH rows, rows going
// down without overlapping, on one plane.
static void FindRuns(const GpuFrame *f, int first, int count) {
  for (int q = first; q < first + count && g_run_count < kMaxRuns;) {
    const GpuQuad *a = &f->quads[q];
    int n = 1;
    if (!(a->flags & (kGpuQuadObj | kGpuQuadAffine)) && a->h <= kRunMaxStripH) {
      const StereoPlane pa = QuadPlane(a, false);
      while (q + n < first + count) {
        const GpuQuad *b = &f->quads[q + n], *p = &f->quads[q + n - 1];
        if (!SameStripLayer(a, b) || b->h > kRunMaxStripH || b->y < p->y + p->h || QuadPlane(b, false) != pa) break;
        n++;
      }
    }
    if (n >= kRunMinStrips) {
      StripRun *r = &g_runs[g_run_count];
      r->first = q, r->count = n;
      r->x0 = a->x, r->x1 = a->x + a->w, r->y0 = a->y, r->y1 = f->quads[q + n - 1].y + f->quads[q + n - 1].h;
      for (int k = 1; k < n; k++) {
        const GpuQuad *b = &f->quads[q + k];
        if (b->x < r->x0) r->x0 = b->x;
        if (b->x + b->w > r->x1) r->x1 = b->x + b->w;
      }
      g_run_at[q] = (uint8_t)(++g_run_count);
    }
    q += n;
  }
}

static void QuadUv(const GpuQuad *qd, float inv_w, float inv_h, float *u0, float *v0, float *u1, float *v1) {
  *u0 = qd->sx * inv_w, *u1 = (qd->sx + qd->w) * inv_w;
  *v0 = 1.0f - qd->sy * inv_h, *v1 = 1.0f - (qd->sy + qd->h) * inv_h;   // TexV
  if (qd->flags & kGpuQuadFlipX) { float s = *u0; *u0 = *u1; *u1 = s; }
  if (qd->flags & kGpuQuadFlipY) { float s = *v0; *v0 = *v1; *v1 = s; }
}

static void ClearRuns(void) {
  for (int i = 0; i < g_run_count; i++) g_run_at[g_runs[i].first] = 0;
  g_run_count = 0;
}

// Finds this frame's runs and draws each into its target. Called once a frame, before the eyes, and only with two.
static void PrepareRuns(const GpuFrame *f) {
  ClearRuns();
  if (g_gpu_test == kGpuTestNoRuns || !RunsInit()) return;
  for (int i = 0; i < f->band_count; i++) {
    const GpuBand *b = &f->bands[i];
    if (b->black) continue;
    FindRuns(f, b->main_first, b->main_count);
    FindRuns(f, b->sub_first, b->sub_count);
  }
  for (int i = 0; i < g_run_count; i++) {
    const StripRun *r = &g_runs[i];
    const GpuQuad *a = &f->quads[r->first];
    const GpuTex *t = f->tex[a->tex];
    C3D_RenderTargetClear(g_run_rt[i], C3D_CLEAR_COLOR, 0, 0);
    SetTarget(g_run_rt[i], &g_proj_tex);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    BlendOff();
    EnvTexture();
    C3D_Tex *tex = (C3D_Tex *)t->impl;
    C3D_TexSetWrap(tex, GPU_REPEAT, GPU_REPEAT);
    C3D_TexBind(0, tex);
    const float inv_w = 1.0f / t->w, inv_h = 1.0f / t->h;
    BatchBegin();
    for (int k = 0; k < r->count; k++) {
      const GpuQuad *qd = &f->quads[r->first + k];
      float u0, v0, u1, v1;
      QuadUv(qd, inv_w, inv_h, &u0, &v0, &u1, &v1);
      PushQuad(qd->x, qd->y, qd->x + qd->w, qd->y + qd->h, 0, u0, v0, u1, v1);
    }
    BatchDraw();
  }
}

static void DrawQuads(const GpuFrame *f, int first, int count, bool track_math, bool over) {
  // Sprites: the first one on a pixel wins (stencil bit 0), they take the pixel from
  // anything below whatever their level, as the CPU renderer writes them first.
  EnvTexture();
  C3D_AlphaTest(true, GPU_GREATER, 0);
  int q = first;
  const C3D_Tex *bound = NULL;
  int bound_wrap = -1;   // the texture's wrap mode: 0 repeat, 1 clamp to a transparent border
  float inv_w = 0, inv_h = 0;   // of the bound texture: no divisions per quad
  int state = -1;   // 0 sprites, 1 sprites with math, 2 BG, 3 BG with math
  int state_plane = -1;   // the owner plane the stencil is set to for quads with math
  int tint = -1;    // the plane the debug tint is set to
  BatchBegin();
  for (; q < first + count; q++) {
    const GpuQuad *qd = &f->quads[q];
    const GpuTex *t = f->tex[qd->tex];
    const int run = over ? -1 : (int)g_run_at[q] - 1;   // a strip run drawn into its own target this frame
    C3D_Tex *ct = run >= 0 ? &g_run_tex[run] : (C3D_Tex *)t->impl;
    const bool obj = qd->flags & kGpuQuadObj, math = track_math && (qd->flags & kGpuQuadMath);
    const int st = (obj ? 0 : 2) + math;
    const int wrap = (qd->flags & kGpuQuadBorder) ? 1 : 0;
    StereoPlane plane = QuadPlane(qd, over);
    // The scene on the subscreen and BG3 on the main screen with math: the game adds the scene to the fog, so the fog is
    // drawn over all of it whatever its priority; its plane must be in front of all the scene too (a plane set by hand wins).
    if (g_fx_front && !over && (qd->flags & kGpuQuadMath) && !(qd->flags & (kGpuQuadObj | kGpuQuadAffine)) &&
        (qd->level == 1 || qd->level == 15) && !qd->plane && g_stereo_frame.gameplay)
      plane = kStereoFront;
    const int mplane = math ? (int)plane : 0;
    if (ct != bound || st != state || mplane != state_plane || wrap != bound_wrap) {
      BatchDraw();
      if (ct != bound || wrap != bound_wrap) {
        const GPU_TEXTURE_WRAP_PARAM w = wrap ? GPU_CLAMP_TO_BORDER : GPU_REPEAT;
        ct->border = 0;
        C3D_TexSetWrap(ct, w, w);
        C3D_TexBind(0, ct);
        bound = ct;
        bound_wrap = wrap;
        inv_w = 1.0f / t->w;
        inv_h = 1.0f / t->h;
      }
      if (st != state || mplane != state_plane) {
        state = st;
        state_plane = mplane;
        if (over) {
          C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
          C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
        } else if (obj) {
          C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
          C3D_StencilTest(true, GPU_NOTEQUAL, 1 | (math ? 2 | mplane << 2 : 0), 1, math ? 0x1f : 3);
          C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
        } else {
          C3D_DepthTest(true, g_depth_greater, GPU_WRITE_ALL);
          C3D_StencilTest(true, GPU_ALWAYS, math ? 2 | mplane << 2 : 0, 0, math ? 0x1e : 2);
          C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_REPLACE);
        }
        if (g_gpu_test == kGpuTestBgFlat && !over) {   // BG quads with no texture read: same pixels, depth and stencil
          if (obj) EnvTexture();
          else EnvSolid(0xff808080);
        }
      }
    }
    if (!over && ((g_gpu_test == kGpuTestNoBg && !obj) || (g_gpu_test == kGpuTestNoSprites && obj))) {
      if (run >= 0) q += g_runs[run].count - 1;
      continue;
    }
    const int dx = g_flat_sub ? 0 : g_eye_dx[plane];
    if (g_plane_tint) {
      // What the tint depends on: the plane, the drawing level or the plane's depth.
      const int key = g_plane_tint == kPlaneTintOrder ? 100 + qd->level : (int)plane;
      if (key != tint) {
        BatchDraw();
        EnvPlaneTint(g_plane_tint == kPlaneTintPlanes ? StereoDepth_PlaneColor(plane)
                     : g_plane_tint == kPlaneTintOrder ? StereoDepth_RampColor((float)qd->level / 15.0f, kRampOrder)
                                                       : StereoDepth_RampColor(StereoDepth_PlaneDepth(plane), kRampDepth));
        tint = key;
      }
    }
    if (qd->flags & kGpuQuadAffine) {
      PushAffine(qd, dx);
      continue;
    }
    if (run >= 0) {   // the whole run as one quad: its target holds the strips at their screen places
      const StripRun *r = &g_runs[run];
      PushQuad(r->x0 + dx, r->y0, r->x1 + dx, r->y1, LevelZ(qd->level), RtU(r->x0), RtV(r->y0), RtU(r->x1), RtV(r->y1));
      q += r->count - 1;
      continue;
    }
    float u0, v0, u1, v1;
    QuadUv(qd, inv_w, inv_h, &u0, &v0, &u1, &v1);
    PushQuad(qd->x + dx, qd->y, qd->x + qd->w + dx, qd->y + qd->h, LevelZ(qd->level), u0, v0, u1, v1);
  }
  BatchDraw();
  if (tint >= 0) C3D_TexEnvInit(C3D_GetTexEnv(1));
  C3D_AlphaTest(false, GPU_ALWAYS, 0);
}

// Whether the band's subscreen holds only an effects layer (BG3: ash, fog, water), which is added over the main screen's
// scene and so takes the depth of what it covers. Otherwise the subscreen is the scene itself (and BG3 is on the main
// screen): its quads keep their planes.
static bool SubIsEffect(const GpuFrame *f, const GpuBand *b) {
  for (int q = b->sub_first; q < b->sub_first + b->sub_count; q++) {
    const GpuQuad *qd = &f->quads[q];
    if ((qd->flags & (kGpuQuadObj | kGpuQuadAffine)) || (qd->level != 1 && qd->level != 15)) return false;
  }
  return true;
}

// A plane chosen by hand (sm_planes.c) for a layer of the subscreen: that room's effect keeps the owner's plane, as before
// the effects followed what they cover.
static bool SubByHand(const GpuFrame *f, const GpuBand *b) {
  if (!g_stereo_frame.gameplay) return false;
  for (int q = b->sub_first; q < b->sub_first + b->sub_count; q++)
    if (f->quads[q].plane) return true;
  return false;
}

// The band's rows [*y0, *y1) from *y1 on whose fixed colour is the same (a gradient changes it every few rows); false
// after the last. Start with *y1 = b->y0.
static bool NextFixedRun(const GpuFrame *f, const GpuBand *b, int *y0, int *y1, uint16_t *fixed) {
  if (*y1 >= b->y1) return false;
  *y0 = *y1;
  *fixed = GpuBandFixed(f, b, *y0);
  for (*y1 = *y0 + 1; *y1 < b->y1 && GpuBandFixed(f, b, *y1) == *fixed;) ++*y1;
  return true;
}

static void DrawBandSub(const GpuFrame *f, const GpuBand *b) {
  // Backdrop: the fixed colour, alpha 0 = "no subscreen pixel here".
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
  C3D_StencilTest(true, GPU_ALWAYS, 0, 0, 0xff);
  C3D_StencilOp(GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE);
  uint16_t fixed;
  for (int y0, y1 = b->y0; NextFixedRun(f, b, &y0, &y1, &fixed);) {
    EnvSolid(ColorFrom555(fixed, 0));
    SolidRect(f->x0, y0, f->x1, y1, 0);
  }
  g_flat_sub = SubIsEffect(f, b) && !SubByHand(f, b);
  DrawQuads(f, b->sub_first, b->sub_count, false, false);
  g_flat_sub = false;
}


// The subscreen added to the pixels whose owner has math on, `dx` columns over (the owner plane's shift): a pixel of the
// effect (ash, fog, water) takes the depth of what it is drawn on. `stencil_ref`/`stencil_mask`: which owners.
static void MathAdd(const GpuFrame *f, const GpuBand *b, int stencil_ref, int stencil_mask, int dx) {
  C3D_StencilTest(true, GPU_EQUAL, stencil_ref, stencil_mask, 0);
  const GPU_BLENDEQUATION eq = b->subtract ? GPU_BLEND_REVERSE_SUBTRACT : GPU_BLEND_ADD;
  const float v0 = RtV(b->y0), v1 = RtV(b->y1);
  C3D_TexBind(0, &g_sub_tex);
  uint16_t fixed;
  if (!b->half) {
    // Subscreen pixels (alpha 1) and its backdrop (alpha 0: the fixed colour) added in one pass: the same sums as the two
    // passes below, which only `half` needs (it halves the pixels and never the backdrop).
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(eq, eq, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
    for (int y0, y1 = b->y0; NextFixedRun(f, b, &y0, &y1, &fixed);) {
      EnvTexOverConst(ColorFrom555(fixed, 255));
      BatchBegin();
      PushQuad(f->x0, y0, f->x1, y1, 0, RtU(f->x0 - dx), RtV(y0), RtU(f->x1 - dx), RtV(y1));
      BatchDraw();
    }
    return;
  }
  // Subscreen pixels (alpha 1): halved.
  EnvTexture();
  C3D_AlphaTest(true, GPU_GREATER, 0);
  if (b->half) C3D_AlphaBlend(eq, eq, GPU_CONSTANT_ALPHA, GPU_CONSTANT_ALPHA, GPU_ZERO, GPU_ONE);
  else C3D_AlphaBlend(eq, eq, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
  BatchBegin();
  PushQuad(f->x0, b->y0, f->x1, b->y1, 0, RtU(f->x0 - dx), v0, RtU(f->x1 - dx), v1);
  BatchDraw();
  // Subscreen backdrop (alpha 0): the fixed colour, never halved.
  C3D_AlphaTest(true, GPU_EQUAL, 0);
  C3D_AlphaBlend(eq, eq, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
  for (int y0, y1 = b->y0; NextFixedRun(f, b, &y0, &y1, &fixed);) {
    EnvConstRgbTexAlpha(ColorFrom555(fixed, 255));
    BatchBegin();
    PushQuad(f->x0, y0, f->x1, y1, 0, RtU(f->x0 - dx), RtV(y0), RtU(f->x1 - dx), RtV(y1));
    BatchDraw();
  }
}

static void MathPass(const GpuFrame *f, const GpuBand *b) {
  // Only pixels whose owner has math on; no depth.
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
  C3D_StencilTest(true, GPU_EQUAL, 2, 2, 0);
  C3D_StencilOp(GPU_STENCIL_KEEP, GPU_STENCIL_KEEP, GPU_STENCIL_KEEP);
  const GPU_BLENDEQUATION eq = b->subtract ? GPU_BLEND_REVERSE_SUBTRACT : GPU_BLEND_ADD;
  C3D_BlendingColor(0x80000000);   // constant alpha 0.5 for the halved cases
  if (b->add_subscreen) {
    if (!SubIsEffect(f, b) || SubByHand(f, b)) {   // the scene, or an effect with its plane: drawn with its planes, added where it is
      MathAdd(f, b, 2, 2, 0);
      C3D_AlphaTest(false, GPU_ALWAYS, 0);
      BlendOff();
      return;
    }
    // The planes of what math applies to (their quads, and the backdrop): the subscreen moves with each.
    bool host[kStereoPlaneCount] = { false };
    for (int q = b->main_first; q < b->main_first + b->main_count; q++)
      if (f->quads[q].flags & (kGpuQuadMath | kGpuQuadObj)) host[QuadPlane(&f->quads[q], false)] = true;   // the sprites always count
    if (b->backdrop_math) host[kStereoFar] = true;
    // One plane, a pixel in front of every plane the effect is added to and of the sprites' (Samus: the game adds the effect to
    // her only some of the time): an effect that followed each pixel's owner jumped in front of her whenever she passed over
    // the layer it was on, and sat behind her otherwise.
    int hmax = StereoDepth_PlanePx(kStereoFar);
    bool any = false;
    for (int p = 0; p < kStereoPlaneCount; p++)
      if (host[p]) {
        const int px = StereoDepth_PlanePx((StereoPlane)p);
        if (!any || px > hmax) hmax = px;
        any = true;
      }
    // ...but behind a layer the effect is not added to that draws over it (BG1's walls): that layer hides the effect, so the
    // effect must be a pixel behind it, or there would be no reason for the layer to cover it. Sprites do not limit it.
    int u = hmax + 1;
    for (int q = b->main_first; q < b->main_first + b->main_count; q++) {
      const GpuQuad *qd = &f->quads[q];
      if (qd->flags & (kGpuQuadMath | kGpuQuadObj)) continue;
      const int px = StereoDepth_PlanePx(QuadPlane(qd, false)) - 1;
      if (px + 1 >= hmax && px < u) u = px;
    }
    // A flat scene (GpuFrame.flat_scene): the effect where the rest is, or its shift shows the colour window's edges (#69).
    MathAdd(f, b, 2, 2, f->flat_scene ? 0 : StereoDepth_EyeOffsetPx(u, g_slider, g_eye_sign));
  } else {
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    if (b->half) C3D_AlphaBlend(eq, eq, GPU_CONSTANT_ALPHA, GPU_CONSTANT_ALPHA, GPU_ZERO, GPU_ONE);
    else C3D_AlphaBlend(eq, eq, GPU_ONE, GPU_ONE, GPU_ZERO, GPU_ONE);
    uint16_t fixed;
    for (int y0, y1 = b->y0; NextFixedRun(f, b, &y0, &y1, &fixed);) {
      EnvSolid(ColorFrom555(fixed, 255));
      SolidRect(f->x0, y0, f->x1, y1, 0);
    }
  }
  C3D_AlphaTest(false, GPU_ALWAYS, 0);
  BlendOff();
}

static void DrawBandMain(const GpuFrame *f, const GpuBand *b) {
  C3D_StencilOp(GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE);
  if (b->black) {
    EnvSolid(0xff000000);
    C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
    C3D_StencilTest(true, GPU_ALWAYS, 0, 0, 0xff);
    SolidRect(f->x0, b->y0, f->x1, b->y1, 0);
    return;
  }
  // Backdrop: level 0, math bit as the backdrop's.
  EnvSolid(ColorFrom555(b->backdrop, 255));
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
  C3D_StencilTest(true, GPU_ALWAYS, b->backdrop_math ? 2 | kStereoFar << 2 : 0, 0, 0xff);
  SolidRect(f->x0, b->y0, f->x1, b->y1, 0);
  g_fx_front = b->math && b->add_subscreen && b->sub_count && !SubIsEffect(f, b);
  DrawQuads(f, b->main_first, b->main_count, true, false);
  g_fx_front = false;
  if (b->clip) {   // colours to black, stencil and depth kept
    EnvSolid(0xff000000);
    C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    SolidRect(f->x0, b->y0, f->x1, b->y1, 0);
  }
  // A colour window that splits lines: clip its rectangles to black (colour only, as
  // above), and clear the "math applies" stencil bit where it prevents math.
  // Each kind in one batch: a power-bomb-like shape is hundreds of rectangles.
  if (b->cw_count) {
    EnvSolid(0xff000000);
    C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    BatchBegin();
    for (int i = b->cw_first; i < b->cw_first + b->cw_count; i++) {
      const GpuCwRect *c = &f->cw[i];
      if (c->clip) PushQuad(c->x, c->y, c->x + c->w, c->y + c->h, LevelZ(0), 0, 0, 0, 0);
    }
    BatchDraw();
    if (b->math) {
      C3D_DepthTest(true, GPU_ALWAYS, 0);   // no colour, no depth
      C3D_StencilTest(true, GPU_ALWAYS, 0, 0, 2);
      C3D_StencilOp(GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE, GPU_STENCIL_REPLACE);
      BatchBegin();
      for (int i = b->cw_first; i < b->cw_first + b->cw_count; i++) {
        const GpuCwRect *c = &f->cw[i];
        if (c->no_math) PushQuad(c->x, c->y, c->x + c->w, c->y + c->h, LevelZ(0), 0, 0, 0, 0);
      }
      BatchDraw();
    }
  }
  if (b->math && g_gpu_test != kGpuTestNoMath) MathPass(f, b);
}

// ---- Frame --------------------------------------------------------------------------------

// The FPS overlay: on the CPU path it is drawn into the framebuffer, here it is a texture
// drawn over the top screen's left margin.
enum { kOverlaySize = 64 };
static C3D_Tex g_overlay_tex;
static bool g_overlay_on;
static int g_overlay_corner = 1;

void GpuPpu3ds_SetOverlay(const uint32_t *px, int corner) {
  g_overlay_on = px && g_ready;
  g_overlay_corner = corner >= 1 && corner <= 4 ? corner : 1;
  if (!g_overlay_on) return;
  uint32_t *dst = (uint32_t *)g_overlay_tex.data;
  for (int x = 0; x < kOverlaySize; x++) {
    const uint32_t *col = px + x * kOverlaySize + (kOverlaySize - 1);   // y = 0 is the last word
    for (int y = 0; y < kOverlaySize; y++) dst[GpuTexelIndex(x, y, kOverlaySize)] = col[-y];
  }
  FlushCache(dst, kOverlaySize * kOverlaySize * 4);
}

// The achievement notice on the top screen: kToastW x kToastH like the overlay, its box in
// the top-left kToastBoxW x kToastBoxH, drawn centred at the top of the screen.
enum { kToastW = 512, kToastH = 64, kToastBoxW = 300, kToastBoxH = 36 };
static C3D_Tex g_toast_tex;
static bool g_toast_on;

void GpuPpu3ds_SetToast(const uint32_t *px) {
  g_toast_on = px && g_ready;
  if (!g_toast_on) return;
  uint32_t *dst = (uint32_t *)g_toast_tex.data;
  for (int x = 0; x < kToastW; x++) {
    const uint32_t *col = px + x * kToastH + (kToastH - 1);
    for (int y = 0; y < kToastH; y++) dst[GpuTexelIndex(x, y, kToastW)] = col[-y];
  }
  FlushCache(dst, kToastW * kToastH * 4);
}

static C3D_Tex g_prompt_tex;
static bool g_prompt_on;
static int g_prompt_w, g_prompt_h;
static bool g_prompt_pause;

void GpuPpu3ds_SetPromptPause(bool on) { g_prompt_pause = on; }

void GpuPpu3ds_SetPrompt(const uint32_t *px, int w, int h) {
  g_prompt_on = px && g_ready;
  if (!g_prompt_on) return;
  g_prompt_w = w, g_prompt_h = h;
  uint32_t *dst = (uint32_t *)g_prompt_tex.data;
  for (int x = 0; x < kGpuPromptW; x++) {
    const uint32_t *col = px + x * kGpuPromptH + (kGpuPromptH - 1);
    for (int y = 0; y < kGpuPromptH; y++) dst[GpuTexelIndex(x, y, kGpuPromptW)] = col[-y];
  }
  FlushCache(dst, kGpuPromptW * kGpuPromptH * 4);
}

// The options menu and the file select (SmWide_MenuView): the game's starfield repeats by itself, so the pattern of one
// margin shows in the other; these stars are drawn over the margins instead, a fixed set (seeded once), with the shapes
// and colours the game's own stars have: a pixel, and a diamond of four steps.
static bool g_menu_stars;
void GpuPpu3ds_SetMenuStars(bool on) { g_menu_stars = on; }

typedef struct { int16_t x, y; uint8_t kind; } MenuStar;   // kind: 0..4 a pixel of kStarDot[kind], 5 a diamond
enum { kMenuStarCount = 30, kStarKinds = 5 };
static const uint16_t kStarDot[kStarKinds] = {   // BGR555 as the game's CGRAM
  27 | 13 << 5 | 27 << 10, 16 | 18 << 10, 22 | 23 << 10, 20 | 22 << 5 | 23 << 10, 4 | 6 << 5 | 15 << 10,
};
static const uint16_t kStarGlow[4] = { 27 | 13 << 5 | 27 << 10, 16 | 18 << 10, 8 | 11 << 10, 3 | 7 << 10 };   // centre out
static MenuStar g_stars[4][kMenuStarCount];   // left, right, then the 8 rows above and below the picture

static uint32_t Rgb555ToAbgr(uint16_t c, int bright) {
  const int r = Expand5(c & 31), g = Expand5((c >> 5) & 31), b = Expand5((c >> 10) & 31);
  return (uint32_t)(r * bright / 255) | (uint32_t)(g * bright / 255) << 8 | (uint32_t)(b * bright / 255) << 16 | 0xff000000u;
}

static void DrawMenuStars(int bright) {
  static bool init;
  if (!init) {
    init = true;
    uint32_t s = 0x5eed1234u;
    for (int side = 0; side < 2; side++)
      for (int i = 0; i < kMenuStarCount; i++) {
        s = s * 1664525u + 1013904223u;
        const int x = (int)((s >> 8) % 72u), y = (int)((s >> 16) % 232u);
        s = s * 1664525u + 1013904223u;
        g_stars[side][i] = (MenuStar){ (int16_t)(side ? 328 + x : x), (int16_t)y, (uint8_t)(i < 3 ? 5 : (s >> 12) % kStarKinds) };
      }
    for (int strip = 2; strip < 4; strip++)   // pixels only: a diamond is taller than the 8 rows
      for (int i = 0; i < kMenuStarCount / 3; i++) {
        s = s * 1664525u + 1013904223u;
        const int x = 72 + (int)((s >> 8) % 256u), y = (int)((s >> 16) % 8u);
        s = s * 1664525u + 1013904223u;
        g_stars[strip][i] = (MenuStar){ (int16_t)x, (int16_t)(strip == 2 ? y : 232 + y), (uint8_t)((s >> 12) % kStarKinds) };
      }
    for (int strip = 2; strip < 4; strip++)
      for (int i = kMenuStarCount / 3; i < kMenuStarCount; i++) g_stars[strip][i] = (MenuStar){ 0, 0, 255 };   // none
  }
  C3D_TexBind(0, &g_main_tex);   // any bound texture: the colour comes from the constant
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
  C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
  for (int side = 0; side < 4; side++)
    for (int i = 0; i < kMenuStarCount; i++) {
      const MenuStar *st = &g_stars[side][i];
      if (st->kind == 255) continue;
      if (st->kind < kStarKinds) {
        EnvSolid(Rgb555ToAbgr(kStarDot[st->kind], bright));
        BatchBegin();
        PushQuad((float)st->x, (float)st->y, (float)st->x + 1, (float)st->y + 1, 0, 0, 0, 0, 0);
        BatchDraw();
        continue;
      }
      for (int r = 3; r >= 0; r--) {   // the diamond, the outer steps first
        EnvSolid(Rgb555ToAbgr(kStarGlow[r], bright));
        BatchBegin();
        for (int dy = -r; dy <= r; dy++) {
          const int w = r - (dy < 0 ? -dy : dy);
          PushQuad((float)(st->x - w), (float)(st->y + dy), (float)(st->x + w + 1), (float)(st->y + dy + 1), 0, 0, 0, 0, 0);
        }
        BatchDraw();
      }
    }
}

static u64 g_wait_ticks, g_submit_ticks;
static u64 g_submit_part_ticks[3];   // of the submit: texture upload, the eyes' commands, EndFrame

void GpuPpu3ds_LastSubmitParts(float *tex_ms, float *eyes_ms, float *end_ms) {
  *tex_ms = (float)((double)g_submit_part_ticks[0] * 1000.0 / SYSCLOCK_ARM11);
  *eyes_ms = (float)((double)g_submit_part_ticks[1] * 1000.0 / SYSCLOCK_ARM11);
  *end_ms = (float)((double)g_submit_part_ticks[2] * 1000.0 / SYSCLOCK_ARM11);
}

void GpuPpu3ds_LastTimes(float *wait_ms, float *submit_ms) {
  *wait_ms = (float)((double)g_wait_ticks * 1000.0 / SYSCLOCK_ARM11);
  *submit_ms = (float)((double)g_submit_ticks * 1000.0 / SYSCLOCK_ARM11);
}

// One eye: the frame into the main (and sub) target with each plane moved by g_eye_dx,
// then onto that eye's top-screen target.
static void DrawEye(const GpuFrame *f, bool pixel_perfect, C3D_RenderTarget *rt_top, bool second_eye) {
  BlendOff();
  bool any_sub = false, sub_flat = true, any_flat = false;
  for (int i = 0; i < f->band_count; i++) {
    const GpuBand *b = &f->bands[i];
    if (b->black || !b->math || !b->add_subscreen) continue;
    any_sub = true;
    const bool flat = SubIsEffect(f, b) && !SubByHand(f, b);
    sub_flat &= flat;
    any_flat |= flat;
  }
  // Each band's backdrop writes colour, depth and stencil over all of its rows from x0 to x1 (DrawBandMain, DrawBandSub):
  // with the bands covering the frame's rows, a target only read inside those needs no clear.
  bool covered = f->band_count > 0;
  for (int i = 1; i < f->band_count; i++) covered &= f->bands[i].y0 == f->bands[i - 1].y1;
  if (g_gpu_test == kGpuTestNoMath) any_sub = false;
  // A subscreen that holds only an effect (rain, fog) is drawn with no eye's shift (g_flat_sub): the first eye's is the
  // second's too. MathAdd moves it per eye when it adds it.
  if (any_sub && !(second_eye && sub_flat)) {
    // A flat effect is added moved by the eye's shift (MathAdd), so it reads columns past x0..x1: cleared. A scene on the
    // subscreen is added where it is.
    if ((any_flat || !covered) && g_gpu_test != kGpuTestNoClears) C3D_RenderTargetClear(g_rt_sub, C3D_CLEAR_ALL, 0, 0);
    SetTarget(g_rt_sub, &g_proj_tex);
    for (int i = 0; i < f->band_count; i++) {
      const GpuBand *b = &f->bands[i];
      if (!b->black && b->math && b->add_subscreen) DrawBandSub(f, b);
    }
  }
  if (!covered && g_gpu_test != kGpuTestNoClears) C3D_RenderTargetClear(g_rt_main, C3D_CLEAR_ALL, 0, 0);
  SetTarget(g_rt_main, &g_proj_tex);
  for (int i = 0; i < f->band_count; i++) DrawBandMain(f, &f->bands[i]);
  if (f->mask_count) {   // the margins: they belong to the screen, not to a plane
    EnvSolid(0xff000000);
    C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
    BatchBegin();
    for (int i = 0; i < f->mask_count; i++) {
      const GpuMaskRect *m = &f->mask[i];
      PushQuad(m->x, m->y, m->x + m->w, m->y + m->h, LevelZ(0), 0, 0, 0, 0);
    }
    BatchDraw();
  }
  if (f->hud_count) DrawQuads(f, f->hud_first, f->hud_count, false, true);

  // Top screen: the 256x224 picture centred, scaled to 274x240 or 1:1, like the CPU path
  // (DrawPpuFrame); WIDE margins at the same scale on each side, cut by the screen edge.
  // The frame's columns centred on the screen (uneven margins: not the 256 px view).
  const float x_scale = pixel_perfect ? 1.0f : 274.0f / 256.0f, mid = (f->show_x0 + f->show_x1) * 0.5f;
  const float x0 = 200 + (f->show_x0 - mid) * x_scale, x1 = 200 + (f->show_x1 - mid) * x_scale;
  const float u0 = RtU(f->show_x0), u1 = RtU(f->show_x1);
  // PIXEL PERFECT: the frame's rows centred (the extra rows may lean to one side).
  const float y_scale = pixel_perfect ? 1.0f : 240.0f / 224.0f,
              y_off = pixel_perfect ? (240 - (f->y1 - f->y0)) / 2 - f->y0 : 0;
  // No clear when the picture covers the whole screen (WIDE with its rows): the top pass uses no depth either.
  const bool fills = covered && x0 <= 0 && x1 >= 400 && y_off + f->bands[0].y0 * y_scale <= 0 &&
                     y_off + f->bands[f->band_count - 1].y1 * y_scale >= 240;
  if (!fills && g_gpu_test != kGpuTestNoClears) C3D_RenderTargetClear(rt_top, C3D_CLEAR_COLOR, 0, 0);
  SetTarget(rt_top, &g_proj_top);
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
  C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
  C3D_AlphaTest(false, GPU_ALWAYS, 0);
  BlendOff();
  C3D_TexBind(0, &g_main_tex);
  for (int i = 0; i < f->band_count && g_gpu_test != kGpuTestNoTop; i++) {
    const GpuBand *b = &f->bands[i];
    const int bright = b->black ? 0 : b->brightness * 255 / 15;
    EnvModulate((uint32_t)bright | (uint32_t)bright << 8 | (uint32_t)bright << 16 | 0xff000000u);
    const float y0 = y_off + b->y0 * y_scale, y1 = y_off + b->y1 * y_scale;
    BatchBegin();
    PushQuad(x0, y0, x1, y1, 0, u0, RtV(b->y0), u1, RtV(b->y1));
    BatchDraw();
  }
  if (g_menu_stars && pixel_perfect && f->band_count > 0 && f->x0 == -72)
    DrawMenuStars(f->bands[0].black ? 0 : f->bands[0].brightness * 255 / 15);
  // The port's own text, on the HUD's plane (screen pixels, whole like the planes').
  const int text_dx = g_eye_dx[kStereoHud];
  if (g_overlay_on) {
    // See-through: the box is translucent black, the rest of the texture transparent.
    C3D_TexBind(0, &g_overlay_tex);
    EnvTexture();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    BatchBegin();
    const int ox = (g_overlay_corner == 2 || g_overlay_corner == 4 ? 400 - kOverlaySize : 0) + text_dx;
    const int oy = g_overlay_corner >= 3 ? 240 - kOverlaySize : 0;
    PushQuad(ox, oy, ox + kOverlaySize, oy + kOverlaySize, 0, 0, 1, 1, 0);
    BatchDraw();
    BlendOff();
  }
  if (g_toast_on) {
    C3D_TexBind(0, &g_toast_tex);
    EnvTexture();
    BlendOff();
    const float x0 = (400 - kToastBoxW) / 2 + text_dx, y0 = 4;
    BatchBegin();
    PushQuad(x0, y0, x0 + kToastBoxW, y0 + kToastBoxH, 0, 0, 1, (float)kToastBoxW / kToastW,
             1.0f - (float)kToastBoxH / kToastH);
    BatchDraw();
  }
  if (g_prompt_on) {
    C3D_TexBind(0, &g_prompt_tex);
    EnvTexture();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    const float x0 = (400 - g_prompt_w) / 2 + text_dx, y0 = g_prompt_pause ? (240 - g_prompt_h) / 2 : 240 - 6 - g_prompt_h;
    BatchBegin();
    if (g_prompt_pause) {   // the texture's last corner is the dimming colour (BottomUi_DrawTopPromptInto)
      const float u = (kGpuPromptW - 2.0f) / kGpuPromptW, v = 2.0f / kGpuPromptH;
      PushQuad(0, 0, 400, 240, 0, u, v, u, v);
    }
    PushQuad(x0, y0, x0 + g_prompt_w, y0 + g_prompt_h, 0, 0, 1, (float)g_prompt_w / kGpuPromptW,
             1.0f - (float)g_prompt_h / kGpuPromptH);
    BatchDraw();
    BlendOff();
  }
}

void GpuPpu3ds_DrawAndPresent(const GpuFrame *f, bool pixel_perfect, float slider, bool gameplay, StereoScreen screen) {
  if (!g_ready) return;
  const u64 t0 = svcGetSystemTick();
  C3D_FrameBegin(0);   // waits for the GPU to finish the previous frame
  const u64 t1 = svcGetSystemTick();
  FlushTextures();   // the GPU is idle now: the texels the renderer decoded this frame go in
  const u64 t2 = svcGetSystemTick();
  g_wait_ticks = t1 - t0 + g_tex_wait_ticks;
  g_tex_wait_ticks = 0;
  g_nverts = 0;
  SetTexOffset(-f->x0);   // at most 512 - 256 - the right margin: GpuPpu_SetMargins
  g_stereo_frame.gameplay = gameplay;
  g_stereo_frame.screen = screen;
  // Two eyes only with the 3D screen on (gfxSet3D, main.c) and the slider up; otherwise
  // one, unshifted (2DS: always).
  const bool forced = g_force_two_eyes && !(slider > 0 && gfxIs3D());
  if (forced) {
    slider = 0.5f;
    if (!g_rt_top_dummy) g_rt_top_dummy = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH16);
  }
  const int eyes = forced && g_rt_top_dummy ? 2 : slider > 0 && gfxIs3D() ? 2 : 1;
  g_last_eyes = eyes;
  if (eyes == 2) PrepareRuns(f);
  else ClearRuns();
  for (int e = 0; e < eyes; e++) {
    g_slider = eyes == 2 ? slider : 0;
    g_eye_sign = e ? -1 : 1;
    for (int p = 0; p < kStereoPlaneCount; p++)
      g_eye_dx[p] = eyes == 2 && (!f->flat_scene || p == kStereoHud) ? StereoDepth_EyeOffset((StereoPlane)p, slider, g_eye_sign) : 0;
    DrawEye(f, pixel_perfect, e ? (forced ? g_rt_top_dummy : g_rt_top_right) : g_rt_top, e > 0);
  }
  const u64 t3 = svcGetSystemTick();
  EndFrame();
  const u64 t4 = svcGetSystemTick();
  g_submit_ticks = t4 - t1;
  g_submit_part_ticks[0] = t2 - t1, g_submit_part_ticks[1] = t3 - t2, g_submit_part_ticks[2] = t4 - t3;
  g_any_frame = true;
}


// An empty frame: C3D_FrameBegin waits until the GPU has finished the previous one.
static void WaitGpu(void) {
  C3D_FrameBegin(0);
  EndFrame();
}

// Detiles the main target into g_readback (blocks until the GPU is done).
static void ReadMain(void) {
  WaitGpu();
  C3D_SyncDisplayTransfer((u32 *)g_main_tex.data, GX_BUFFER_DIM(kTexW, kTexH), (u32 *)g_readback,
                          GX_BUFFER_DIM(kTexW, kTexH), DISPLAY_TRANSFER_FLAGS);
  GSPGPU_InvalidateDataCache(g_readback, kTexW * kTexH * 4);
}

static const uint32_t *ReadTarget(C3D_RenderTarget *rt, uint32_t **buf) {   // 240x400 linear, like the framebuffer
  if (!g_ready || !g_any_frame || !rt) return NULL;
  if (!*buf && !(*buf = (uint32_t *)linearAlloc(240 * 400 * 4))) return NULL;
  WaitGpu();
  C3D_SyncDisplayTransfer((u32 *)rt->frameBuf.colorBuf, GX_BUFFER_DIM(240, 400), (u32 *)*buf,
                          GX_BUFFER_DIM(240, 400), DISPLAY_TRANSFER_FLAGS);
  GSPGPU_InvalidateDataCache(*buf, 240 * 400 * 4);
  return *buf;
}

const uint32_t *GpuPpu3ds_ReadTop(void) {
  static uint32_t *top;
  return ReadTarget(g_rt_top, &top);
}

const uint32_t *GpuPpu3ds_ReadTopRight(void) {
  static uint32_t *top;
  if (g_last_eyes != 2) return NULL;
  return ReadTarget(g_force_two_eyes && g_rt_top_dummy && !gfxIs3D() ? g_rt_top_dummy : g_rt_top_right, &top);
}

void GpuPpu3ds_WaitIdle(void) {
  if (!g_ready || !g_any_frame) return;
  WaitGpu();
}

// Byte order of a readback word, found by Calibrate: 0xRRGGBBAA, or 0xAABBGGRR.
static bool g_readback_abgr;

static void Unpack(uint32_t p, int *r, int *g, int *b) {
  if (g_readback_abgr) *r = p & 0xff, *g = (p >> 8) & 0xff, *b = (p >> 16) & 0xff;
  else *r = p >> 24, *g = (p >> 16) & 0xff, *b = (p >> 8) & 0xff;
}

// Screen pixel (x, y) of the last readback, read as top-down or bottom-up rows.
static inline uint32_t RawPixel(int x, int y, bool flipped) {
  const int row = y + kTexOffY;
  return g_readback[(flipped ? kTexH - 1 - row : row) * kTexW + x + g_off_x];
}

// Screen pixel (x, y) of the last readback.
static inline uint32_t ReadPixel(int x, int y) {
  return RawPixel(x, y, g_readback_flipped);
}

bool GpuPpu3ds_ReadBack(uint8_t *out, int pitch) {
  if (!g_ready || !g_any_frame) return false;
  ReadMain();
  for (int y = 0; y < kGpuRows; y++) {
    uint32_t *dst = (uint32_t *)(out + y * pitch);
    for (int x = 0; x < 256; x++) {
      int r, g, b;
      Unpack(ReadPixel(x, y), &r, &g, &b);
      dst[x] = (uint32_t)b | (uint32_t)g << 8 | (uint32_t)r << 16;
    }
  }
  return true;
}

// ---- Start-up ------------------------------------------------------------------------------

static bool IsRed(uint32_t p) {
  int r, g, b;
  Unpack(p, &r, &g, &b);
  return r > 0xc0 && g < 0x40 && b < 0x40;
}

static bool IsGreen(uint32_t p) {
  int r, g, b;
  Unpack(p, &r, &g, &b);
  return g > 0xc0 && r < 0x40 && b < 0x40;
}

static void CalibFrameBegin(C3D_RenderTarget *rt) {
  C3D_FrameBegin(0);
  g_nverts = 0;
  BlendOff();
  C3D_RenderTargetClear(rt, C3D_CLEAR_ALL, 0, 0);
  SetTarget(rt, &g_proj_tex);
  C3D_StencilTest(false, GPU_ALWAYS, 0, 0, 0);
  C3D_AlphaTest(false, GPU_ALWAYS, 0);
}

// See the comment at the top. Sets g_readback_abgr, g_depth_greater,
// g_readback_flipped and g_rt_flip_v from what the GPU actually did.
static void Calibrate(void) {
  // 1. Byte order: all green.
  CalibFrameBegin(g_rt_main);
  EnvSolid(0xff00ff00);
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
  SolidRect(0, 0, 256, 256, 0);
  EndFrame();
  ReadMain();
  const uint32_t green = RawPixel(128, 128, false);
  g_readback_abgr = ((green >> 8) & 0xff) > 0xc0 && ((green >> 16) & 0xff) < 0x40;

  // 2. Depth: level 5 red, then level 10 green with the "greater" test.
  CalibFrameBegin(g_rt_main);
  EnvSolid(0xff0000ff);
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_ALL);
  SolidRect(0, 0, 256, 256, 5);
  EnvSolid(0xff00ff00);
  C3D_DepthTest(true, GPU_GREATER, GPU_WRITE_ALL);
  SolidRect(0, 0, 256, 256, 10);
  EndFrame();
  ReadMain();
  const uint32_t mid = RawPixel(128, 128, false);
  g_depth_greater = IsGreen(mid) ? GPU_GREATER : GPU_LESS;

  // 3. Orientation: red on rows 0..7 of the main target only. Where the readback has it
  // says how a transfer orders rows; sampling rows 0..7 into the subscreen target and
  // reading that back says whether rendered textures come back upside down.
  CalibFrameBegin(g_rt_main);
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
  EnvSolid(0xff0000ff);
  SolidRect(0, 0, 256, 8, 0);
  EndFrame();
  ReadMain();
  g_readback_flipped = !IsRed(RawPixel(128, 4, false)) && IsRed(RawPixel(128, 4, true));

  CalibFrameBegin(g_rt_sub);
  C3D_DepthTest(true, GPU_ALWAYS, GPU_WRITE_COLOR);
  C3D_TexBind(0, &g_main_tex);
  EnvTexture();
  g_rt_flip_v = false;
  BatchBegin();
  PushQuad(0, 0, 256, 256, 0, 0, RtV(0), 1, RtV(8));   // rows 0..7 stretched over everything
  BatchDraw();
  EndFrame();
  WaitGpu();
  C3D_SyncDisplayTransfer((u32 *)g_sub_tex.data, GX_BUFFER_DIM(kTexW, kTexH), (u32 *)g_readback,
                          GX_BUFFER_DIM(kTexW, kTexH), DISPLAY_TRANSFER_FLAGS);
  GSPGPU_InvalidateDataCache(g_readback, kTexW * kTexH * 4);
  g_rt_flip_v = !IsRed(RawPixel(128, 128, false));
  snprintf(g_calib_text, sizeof(g_calib_text), "%s, depth %s, rt %s, readback %s", g_readback_abgr ? "ABGR" : "RGBA",
           g_depth_greater == GPU_GREATER ? "GREATER" : "LESS", g_rt_flip_v ? "FLIPPED" : "ok",
           g_readback_flipped ? "bottom-up" : "top-down");
}

static aptHookCookie g_apt_cookie;
static void AptHook(APT_HookType type, void *param);

bool GpuPpu3ds_Init(void) {
  if (g_ready) return true;
  if (g_failed) return false;
  g_failed = true;   // until everything below worked
  if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 4)) return false;   // two eyes
  static bool hooked;
  if (!hooked) aptHook(&g_apt_cookie, AptHook, NULL);   // the cookie must be in the list once
  hooked = true;
  g_dvlb = DVLB_ParseFile((u32 *)gpu_ppu_shbin, gpu_ppu_shbin_size);
  if (!g_dvlb) return false;
  shaderProgramInit(&g_prog);
  shaderProgramSetVsh(&g_prog, &g_dvlb->DVLE[0]);
  g_uloc_proj = shaderInstanceGetUniformLocation(g_prog.vertexShader, "projection");

  g_vbo = (Vtx *)linearAlloc(sizeof(Vtx) * kMaxVerts);
  g_readback = (uint32_t *)linearAlloc(kTexW * kTexH * 4);
  if (!g_vbo || !g_readback) return false;

  if (!C3D_TexInitVRAM(&g_main_tex, kTexW, kTexH, GPU_RGBA8) || !C3D_TexInitVRAM(&g_sub_tex, kTexW, kTexH, GPU_RGBA8))
    return false;
  C3D_TexSetFilter(&g_main_tex, GPU_NEAREST, GPU_NEAREST);
  C3D_TexSetFilter(&g_sub_tex, GPU_NEAREST, GPU_NEAREST);
  if (!C3D_TexInit(&g_overlay_tex, kOverlaySize, kOverlaySize, GPU_RGBA8)) return false;
  C3D_TexSetFilter(&g_overlay_tex, GPU_NEAREST, GPU_NEAREST);
  if (!C3D_TexInit(&g_toast_tex, kToastW, kToastH, GPU_RGBA8)) return false;
  C3D_TexSetFilter(&g_toast_tex, GPU_NEAREST, GPU_NEAREST);
  if (!C3D_TexInit(&g_prompt_tex, kGpuPromptW, kGpuPromptH, GPU_RGBA8)) return false;
  C3D_TexSetFilter(&g_prompt_tex, GPU_NEAREST, GPU_NEAREST);
  g_rt_main = C3D_RenderTargetCreateFromTex(&g_main_tex, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24_STENCIL8);
  g_rt_sub = C3D_RenderTargetCreateFromTex(&g_sub_tex, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH24_STENCIL8);
  g_rt_top = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH16);
  g_rt_top_right = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH16);
  if (!g_rt_main || !g_rt_sub || !g_rt_top || !g_rt_top_right) return false;
  // The top screen's framebuffer is 24-bit (gfxInit in main.c): the readbacks keep RGBA8.
  const u32 top_flags = (DISPLAY_TRANSFER_FLAGS & ~GX_TRANSFER_OUT_FORMAT(7)) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8);
  C3D_RenderTargetSetOutput(g_rt_top, GFX_TOP, GFX_LEFT, top_flags);
  C3D_RenderTargetSetOutput(g_rt_top_right, GFX_TOP, GFX_RIGHT, top_flags);

  SetTexOffset(kTexOffXCalib);
  Mtx_OrthoTilt(&g_proj_top, 0, 400, 240, 0, 1, -1, true);

  C3D_BindProgram(&g_prog);
  AttrInfo_Init(&g_attr);
  AttrInfo_AddLoader(&g_attr, 0, GPU_FLOAT, 3);   // v0 = position
  AttrInfo_AddLoader(&g_attr, 1, GPU_FLOAT, 2);   // v1 = texcoord
  C3D_SetAttrInfo(&g_attr);
  BufInfo_Init(&g_buf);
  BufInfo_Add(&g_buf, g_vbo, sizeof(Vtx), 2, 0x10);
  C3D_SetBufInfo(&g_buf);
  C3D_CullFace(GPU_CULL_NONE);
  for (int i = 1; i < 6; i++) C3D_TexEnvInit(C3D_GetTexEnv(i));

  g_ready = true;
  g_failed = false;
  Calibrate();
  return true;
}

bool GpuPpu3ds_Ready(void) { return g_ready; }

const char *GpuPpu3ds_CalibrationText(void) { return g_calib_text; }

// citro3d's teardown, run on a helper thread so that a wait that never ends (closing from the
// HOME menu stops citro3d's vblank handling, see below) costs the exit a timeout and not the
// console: the process ends with the thread still stuck.
extern void ExitStep(const char *what);   // main.c: debug/sm-exit.txt, flushed per line

static void ExitStepLog(const char *what) {
  char line[48];
  snprintf(line, sizeof(line), "gpu %s", what);
  ExitStep(line);
}

// citro3d ends a frame asynchronously: the screen swap is done by a callback when its GPU
// command queue finishes. HOME (or the lid) takes the GPU away, and a frame still in flight is
// then never acknowledged: its swap does not happen (HOME's background was black), and every
// later wait on the queue (C3D_RenderTargetDelete, C3D_Fini: C3Di_WaitAndClearQueue) never
// returns, so closing from the HOME menu hung, and leaving citro3d as it was froze the next
// application (FBI, #20). This hook, called while the GPU is still ours (APT calls hooks newest
// first, so before libctru's own), drains the queue with an empty frame: C3D_FrameBegin waits
// for it. On a thread with a timeout, in case the order is the other one.
static void DrainThread(void *arg) {
  (void)arg;
  if (C3D_FrameBegin(0)) C3D_FrameEnd(0);
}

static void AptHook(APT_HookType type, void *param) {
  (void)param;
  if ((type != APTHOOK_ONSUSPEND && type != APTHOOK_ONSLEEP) || !g_ready) return;
  ExitStepLog("hook: draining the GPU queue");
  Thread t = threadCreate(DrainThread, NULL, 16 * 1024, 0x30, -2, false);
  if (!t) {
    ExitStepLog("hook: drain thread failed");
    return;
  }
  // A timeout comes back as 0x09401BFE, a positive code: only 0 is the thread having ended.
  const Result r = threadJoin(t, 500ULL * 1000 * 1000);
  ExitStepLog(r == 0 ? "hook: GPU queue drained" : "hook: drain timed out");
  if (r == 0) threadFree(t);
}

// The teardown itself, for the app closing: on a thread with a timeout, so that a wait that
// never ends costs a second at exit and not the console.
static void TeardownThread(void *arg) {
  (void)arg;
  ExitStepLog("targets");
  C3D_RenderTargetDelete(g_rt_top_right);
  C3D_RenderTargetDelete(g_rt_top);
  C3D_RenderTargetDelete(g_rt_sub);
  C3D_RenderTargetDelete(g_rt_main);
  ExitStepLog("textures");
  C3D_TexDelete(&g_main_tex);
  C3D_TexDelete(&g_sub_tex);
  C3D_TexDelete(&g_overlay_tex);
  C3D_TexDelete(&g_toast_tex);
  C3D_TexDelete(&g_prompt_tex);
  ExitStepLog("shader");
  shaderProgramFree(&g_prog);
  DVLB_Free(g_dvlb);
  ExitStepLog("C3D_Fini");
  C3D_Fini();
  ExitStepLog("C3D_Fini returned");
}

void GpuPpu3ds_Exit(void) {
  // Called when the app closes. The queue was drained by AptHook when HOME suspended the app, so
  // the deletes below find nothing to wait for.
  if (!g_ready) return;
  g_ready = false;
  aptUnhook(&g_apt_cookie);
  Thread t = threadCreate(TeardownThread, NULL, 32 * 1024, 0x30, -2, false);
  if (!t) {
    ExitStepLog("teardown thread failed");
    return;
  }
  // A timeout comes back as 0x09401BFE, a positive code: only 0 is the thread having ended.
  const Result r = threadJoin(t, 1000ULL * 1000 * 1000);
  ExitStepLog(r == 0 ? "thread joined" : "teardown timed out, left as is");
  if (r == 0) threadFree(t);
}
