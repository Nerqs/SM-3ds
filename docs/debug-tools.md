# On-device debug tools

What the bottom screen offers for debugging, where its files land and how to read
them. Modelled on `../mzm/docs/3ds-debug-tools.md`.

## Builds

Everything below except the save states exists only in a `DEBUG_TOOLS=1` build:

```sh
./build_3ds.sh                          # asks; debug is the default
make -j FULL_NATIVE=1 DEBUG_TOOLS=1 cia
```

`DEBUG_TOOLS` reaches the code through `build/build_config.h`, which the Makefile
rewrites only when the value changes, so switching it rebuilds `bottom_ui.c` and
nothing else; no `make clean` needed. A plain `make` is a production build. The CI
release workflow passes `DEBUG_TOOLS=1` for Beta builds (tag not reachable from `main`)
and 0 for Release ones, so stable CIAs have none of this.

## Bottom screen (debug build)

| Tab | Debug extras |
|---|---|
| MAP | Tap a cell to pick a room, WARP HERE loads it (DOOR n/m picks which door into it). See the decisions log for how the warp works. |
| STATUS (SAMUS page -> CHEATS, on the bottom edge of its frame) | With FN on, tap an item or beam to add/remove it; ALL (the free cell after the items) gives every item and beam, and lights up when they are all there. GOD = energy refilled every frame. MAX = capacities to the maximum and ammo kept full; off gives the old capacities back. MAP STATIONS boxes: each tap cycles real -> map station used (all cells show) -> every cell explored -> real (restored exactly). Unlocking a map is what makes its rooms visible for a warp. |
| STATES | 10 save-state slots (all builds). |
| DEBUG | Timings, game state, raw boss bits, and the DEBUG TOOLS window. |

DEBUG TOOLS window: SCREEN DUMP, FRAME DUMP, LOG TO SD (below), LOG MARK, SCENE REC
(below), PERF RECORDER, RENDERER
(GPU by default, CPU for the session; see docs/gpu-ppu-design.md), PLANE TINT (below) and GPU CHECK (draws the next frame with both
renderers: a dump set whose `-top.rgb` is the CPU's and `-gpu.rgb` the GPU's, and a
toast with how many pixels differ). Dumps and frame captures are always drawn by the
CPU renderer, even with RENDERER on GPU. FORCE 3D (not saved) makes a console without the 3D
screen (2DS) also draw the second eye, into a target that is never shown, with the slider at
half and the 3D's edge columns: the CPU cost an Old 3DS pays with the slider up, to measure it
with the PERF RECORDER on a 2DS. What is shown is the left eye, shifted like the real 3D's.
On a console with the 3D screen the slider decides and the cell does nothing.
The GPU renderer spreads its tile decodes (no cell any more: the owner saw no difference, 2026-10-08): BG tiles whose char data
changed (an animated tile set: 628 tilemap entries every 10 frames in the Landing Site) or whose palette row changed in at
most 6 colours (a cycle: `AF14`'s lava turns 5; the Landing Site's lightning turns 8 and is never spread, or it lit the screen a
band of rows at a time) are decoded at most 224 a frame, from the tilemap row where the last frame stopped, the rest a
few frames later: the animation lags up to ~3 frames instead of one frame growing by ~5-18 ms. New tiles, tilemap and plane
changes are never deferred. The host test takes `DEFER=n` (`DEFER=40 tools/gpu-ppu-test/run.sh ROM rooms 60`, `DEFER_PAL=1`
adds the palette changes: every room, compared with the CPU renderer once no tile is waiting).
The perf CSV has `tiles_deferred` (put off this frame) and `tiles_pending` (still waiting after it).

GPU TEST (not saved, OFF at boot; GPU renderer) leaves one pass of the GPU renderer out, to see in the perf CSV what it costs the GPU itself (`gpu_draw_ms`, the `gpu_test` column says which state each frame had): BG NOT TEXTURED (the BG quads drawn as flat grey: the same pixels, depth and stencil, no texture read), NO BG, NO SPRITES, NO TOP PASS (the frame is not copied to the top screen), NO COLOUR MATH (no subscreen, no math pass), NO CLEARS, NO STRIP RUNS (with two eyes, a per-line layer's strips are drawn once a frame into a target of their own and each eye draws them as one quad; this state draws every strip in each eye, as before). The picture is wrong while it is on. Record one room standing still (with FORCE 3D for two eyes) and step through the states a few seconds each; the tools window is only redrawn on a tap (or for the scene recorder's count), so keeping it open costs nothing. Stopping the perf recorder, the log or the scene recorder shows the WAIT box while the file is written.

A loaded state or a reset turns MAX off without restoring (the state brings its own
values) and forgets the forced maps.

The top bar shows `REC` while the scene recorder runs, `PRF` while the perf recorder
does, and `CHT` while GOD or MAX is on.

## FTP SERVER and remote control

DEBUG TOOLS -> FTP SERVER (the last cell; the side button starts or stops it) runs a small FTP
server inside the game, so files can be fetched or dropped while it keeps running: no closing
the game, no FBI or ftpd. The cell shows the console's IP (the port is always 5000, the same as
FBI and ftpd, so `./build_3ds.sh --ftp` and the usual client bookmarks work) and its title says
`CLIENT ON` while one is connected. It needs Wi-Fi; the cell says why when it cannot start
(`NO WI-FI`, `PORT 5000 BUSY`).

The tools come back at the next launch as they were left (`config.ini`: `debug_log`,
`debug_log_direct`, `debug_ftp`; DEBUG_TOOLS builds only, a plain build neither reads nor
writes them). Debug builds start it on the first run (like the log); an FTP server left on starts again by itself, retrying every ~2 s until Wi-Fi is
up (the cell says `WAITING FOR WI-FI`; tapping its button cancels it). The recorders, GPU
CHECK and the like are one-shot and start off.

- Login `sm3ds` / the password in `source/ftp_credentials.h` (CLAUDE.md has it too); a wrong one
  costs a second. `/` is the root of the SD card; the game's files are in
  `/3ds/Super Metroid 3DS/` (`debug/`, `saves/`, `config.ini`).
- Passive mode only (PASV and EPSV, data ports 5001-5064), one client at a time. FileZilla,
  WinSCP, lftp and curl work:

```sh
curl -u sm3ds:PASSWORD ftp://<3ds-ip>:5000/3ds/Super%20Metroid%203DS/debug/                  # list
curl -u sm3ds:PASSWORD -O ftp://<3ds-ip>:5000/3ds/Super%20Metroid%203DS/debug/sm-perf-00.csv   # fetch
wget -r -nH --cut-dirs=3 --user=sm3ds --password=PASSWORD ftp://<3ds-ip>:5000/3ds/Super%20Metroid%203DS/debug/
```

**Install-only server in a production build.** A build without DEBUG_TOOLS has no tools window, so
a new build could only be installed with FBI. If `dev-ftp.txt` (any content, empty is fine) is in
`/3ds/Super Metroid 3DS/`, a production build starts a reduced server at boot, as soon as Wi-Fi is up:
same login, but only `/3ds/Super Metroid 3DS/update/` can be listed, read or written (any other
path answers `550 Not allowed.`), and the remote control (`SITE` but INSTALL) is off. So
`./build_3ds.sh --install <ip>` works on it as it does on a debug build, with the debug build
installed over it. The bottom screen shows `FTP (INSTALL ONLY)`, the address and a CANCEL button
over every tab: CANCEL stops the server for the rest of the session (leave the game and open it
again to get it back). Create the file once, while a debug build still has its FTP on:
`curl -u sm3ds:PASSWORD -T /dev/null ftp://<ip>:5000/3ds/Super%20Metroid%203DS/dev-ftp.txt`.
Nothing about it is shown to a player or listed in the release notes. Delete the file to turn it off.

Its thread runs on core 1 (the audio thread's) below the game's priority and naps 10 ms between
polls that do not wait, so it costs next to nothing while idle; a transfer competes with the game
for the SD card. It shares the socket service with the updater and RetroAchievements
(`net_service.c`): libctru sends every socket call of the process through one SOC session, so the
server never blocks inside it (no waiting poll, sends of at most 8 KB), or their downloads would
crawl while it runs. Transfers are written to the SD log.

Stopping it waits up to 3 s for the server thread (a remote-control request waiting for the game
gives up at once). A thread that does not end is left running, with the network service under it
(the cell says `STUCK, RESTART THE GAME` and no server starts until the game is restarted): freeing
them froze the game. The SD log (LOG TO SD; these lines are flushed at once, buffered or not)
records each stop (`ftp stop: server thread <what it was doing>`, `ftp stop: done`, or
`ftp stop: thread did not end in 3 s (...), left running`) and a thread busy in one command for
30 s (`WATCHDOG: ftp server thread busy: command RETR for 30.0 s`; a SITE command is named by its
sub-command, `command PEEK`).

### Installing a build over FTP

`SITE INSTALL <path>` installs a CIA of this game that is already on the SD card over the
running game and relaunches into the new build (the FTP server comes back on with it).
`./build_3ds.sh --install IP` builds, uploads to `/3ds/Super Metroid 3DS/update/dev.cia` and
installs in one go; the interactive menu offers it as "Install into the running game". Any
unsaved progress is lost. While a `.cia` is received and while it installs, the bottom screen
says so on any tab, in a box in the middle (`NEW BUILD`: `RECEIVING THE INSTALLER 42%`, then `INSTALLING 80%`, then `RESTARTING IN 7 S`: a bar under each, and the game relaunches 10 s after the install). The percentages need the client to announce the size with `ALLO` before the upload (`build_3ds.sh --install` does; with plain curl add `-Q "+ALLO <bytes>"`); without it the box says `...` and shows no bar.
A CIA of another title is refused. The first build with this feature has to arrive by FBI or
ftpd as before: there is no server to talk to until it runs once.

The game opened as a `.3dsx` from the Homebrew Launcher takes a `.3dsx` instead (a CIA is refused
there: the installer only sees the launcher's host title). `SITE INSTALL <path>.3dsx` moves it over
the running file (the path the launcher started, `argv[0]`; the old one is kept as `.bak` until the
new one is in place; the romfs, which is that file, is closed first) and the game relaunches 10 s
later through Luma's loader (`hb:ldr`, as the Homebrew Launcher opens an app). Without Luma it quits
to the launcher instead (`CLOSING IN 7 S`). `./build_3ds.sh --3dsx --install IP` builds the 3dsx,
uploads it to `/3ds/Super Metroid 3DS/update/dev.3dsx` and installs it. A file that does not start
with the 3dsx magic is refused.

### Remote control

While the server runs, the PC can drive the game through SITE commands
(`source/debug_link.h`): hold buttons for N logic frames, tap the bottom screen, take
screenshots, save / load / delete save states, take a screen dump, flip an OPTIONS or debug
value, read the game state and read or write memory. `tools/sm-link/sm-link.py` is the client
(standard-library Python). Its `shot` writes `top.png` and `bottom.png`, and with two eyes (the 3D
slider up, or FORCE 3D) `top-right.png`, the right eye (`top.png` is the left one): stereo-only faults
show in one eye.

```sh
tools/sm-link/sm-link.py wait                 # until the game answers (after an install)
tools/sm-link/sm-link.py state                # frame=... state=08 area=0 room=91F8 x=... health=99/99 ...
tools/sm-link/sm-link.py press LEFT 120       # hold LEFT 120 logic frames and wait for them
tools/sm-link/sm-link.py keys A+B 2           # buttons by their 3DS names (ZL and ZR too), joined by +
tools/sm-link/sm-link.py touch 160 120        # a bottom-screen tap
tools/sm-link/sm-link.py savestate            # a new save state; `savestate 2` saves over number 2
tools/sm-link/sm-link.py loadstate            # the newest; `loadstate 3` loads number 3
tools/sm-link/sm-link.py states               # number=area/room for each
tools/sm-link/sm-link.py shot                 # /tmp/sm-shot/top.png and bottom.png
tools/sm-link/sm-link.py peek ram:09C2 2      # SNES WRAM address (energy); or a symbol: peek g_ram+9C2 2
tools/sm-link/sm-link.py switch "FORCE 3D"    # RENDERER, PLANE TINT, GPU TEST, WIDE, PAUSE, ...
tools/sm-link/sm-link.py run tools/sm-link/examples/walk-left.txt
```

Buttons are added to the real ones and counted in logic frames (a paused game does not count),
so a held direction moves Samus exactly as far each time. Touches, screenshots, dumps, states,
switches and writes run on the main thread at the top of a frame; the reply waits for them.
Reads and writes check that the memory is mapped first, so a wrong address answers `550`
instead of crashing. Together with the server coming back after a relaunch,
`./build_3ds.sh --install IP && tools/sm-link/sm-link.py run SCRIPT` installs a build and plays
a scenario on it with nobody at the console.

## REPORT: saying what is wrong

SCREEN DUMP, FRAME DUMP and the stop button of SCENE REC do not write at once: the game
pauses and the bottom screen asks what is wrong. Eight generic reasons (3D DEPTH WRONG, WIDE
VIEW BUG, SPRITE MISSING, SPRITE FLASHES, WRONG COLOURS, GLITCH OR GARBAGE, GAME LOGIC,
PERFORMANCE), WRITE IT... (the 3DS keyboard, any text up to 119 characters) and CANCEL.
A reason writes the capture plus `sm-<kind>-NNNN-note.txt` with it (`Debug_SetNote`, taken by the
capture code through `Debug_WriteNote`); the game goes back to what it was (paused stays
paused after the one frame the dump needs). CANCEL writes nothing, neither file nor note. Stopping a recording
has two exits instead of CANCEL: the play triangle goes back to the game with the recorder still
running, and the cross discards the recording (no file, no note). Nothing else works on the bottom screen while the window is open.
The dump is of the frame after the pause, not of the instant the button was tapped.

## PLANE TINT

GPU renderer only; the cell cycles OFF, PLANES, DRAW ORDER and STEREO DEPTH. PLANES: every quad of the frame is painted in the flat, opaque colour of the
stereo plane it was put on (`StereoDepth_Plane`), keeping its own silhouette (a see-through mix hid the
difference between a dark picture and a far plane); the 3D offsets still apply, so with the slider up each colour also moves by its
own amount. The window shows the legend (nearest first): HUD magenta, FRONT cyan, PLAY
orange, OBJ white, BACK red, MID green, FAR blue (a flat non-gameplay screen is grey).
It is the on-console counterpart of `STEREO_PLANES=a-b` in `tools/gpu-ppu-test`, which
writes one image per plane on the host (`STEREO_QUADS=1` also prints every quad's level
and plane). The setting lasts for the session. The CPU renderer has no planes: the cell
says so.

DRAW ORDER (green) and STEREO DEPTH (blue) each use one colour, dark at the back and bright in front, so
which of the two is on shows at a glance; the window shows the ramp. DRAW ORDER is how the game draws the quad: its compositor level (backdrop 0, BG3 priority 0
1, sprites priority 0 2, sprites priority 1 6, BG2 priority 0 7, BG1 priority 0 8, sprites priority 2 10,
BG2 priority 1 11, BG1 priority 1 12, sprites priority 3 14, BG3 priority 1 and the HUD 15). STEREO DEPTH is
where 3D puts the same quad: the shift of its plane at full slider, far to near, planes set by hand included
(`sm_plane_fixes.inc`). Compare the two: what is brighter in one than in the other is drawn in front but
sits behind in 3D, or the other way round, which is what the depth fixes are about.

## Files

All in `debug/` of the data folder (`sdmc:/3ds/Super Metroid 3DS/debug/`); fetch
them over FTP. Dumps and scene recordings are never overwritten and have no limit: each takes
the number after the last one written (4 digits, `sm-dump-0007-*`, `sm-rec-0003.bin`), which
`sm-<kind>-last.txt` remembers (`dump`, `rec`); the owner clears them out after going through
them. The SD log and the perf recorder still rotate over 10 slots (2 digits). The file times are
not used for any of it: on the console they did not tell slots apart (most likely libctru's
`stat()` leaves `st_mtime` at 0; it has a separate `archive_getmtime`), which is why every dump
once landed in slot 00 (issue #8).

| File | Contents |
|---|---|
| `sm-dump-NNNN-top.rgb` | PPU output, headerless RGB8, 256x240, top to bottom |
| `sm-dump-NNNN-vram.bin`, `-cgram.bin`, `-oam.bin`, `-highoam.bin` | PPU memories |
| `sm-dump-NNNN-wram.bin` | the whole 128 KB of WRAM (`g_ram`) |
| `sm-dump-NNNN-ppu.txt` | PPU register state at the end of the frame |
| `sm-dump-NNNN-obj.txt` | the OAM entries with the position tags the GPU renderer reads (`g_rtl_oam_shown_*`: -32768 unknown, 16384 parked on purpose, h = HUD) and every sprite quad of the last GPU frame: to see which entries did not become quads |
| `sm-dump-NNNN-game.txt` | game state, room, Samus |
| `sm-dump-NNNN-frame.txt` | FRAME DUMP only: every PPU register write of the frame (below) |
| `sm-dump-NNNN-gpu.rgb` | GPU CHECK only: the GPU renderer's output read back, like `-top.rgb` |
| `sm-log-NN.txt` | the SD log. Debug builds start it at boot (one per session; LOG TO SD toggles it): console model, the core-1 time limit granted, every settings change (CPU clock, renderer, audio, display mode, WIDE, pause), and every 5 s the speed, shown fps, work/logic/draw times, the GPU build stages, submit and GPU wait, bands and quads, tiles and mode 7 cells decoded, how many times the title's WIDE scene art was decoded again, and the audio thread's health (block time, callbacks slower than their buffer, late starts); then each exit step |
| `sm-exit.txt` | the steps of the last exit, in every build: if closing hangs, the last line says where |
| `sm-perf-NN.csv` (summarise it with `tools/perf-csv/analyze.py`) | frame-time recorder, one row per game frame: `logic_ms, draw_ms, audio_ms` (the audio thread), `work_ms` (the whole loop iteration), `shown`, `game_state, area, room` (0 right after a save state is loaded), the audio block's parts, then, for a frame that drew: `gpu_build_ms, gpu_wait_ms, gpu_submit_ms`, inside the build `lines_ms, diff_ms, sprites_ms, bg_ms`, `tiles` decoded, `quads`, `bands`, the texture upload (`tex_copy_ms`, `tex_flush_ms`, `tex_runs` = cache-flush calls, `tex_kb` copied), `gpu_draw_ms`, `gpu_proc_ms`, `cmdbuf` (the GPU's own time for the last frame it finished and the command buffer use, citro3d's counters), `dp_ms` (the whole `GpuPpu3ds_DrawAndPresent` call), and for every frame `ui_ms` (`BottomUi_Frame`, the bottom screen's redraw), `present_ms` (both screens' conversion + swap) and `present_wait_ms` (the vblank wait inside it); then `tiles_reused` (of the tiles decoded, copied from an identical one decoded earlier in the frame) and `why_fresh, why_map, why_pal, why_char, why_plane` (why they were decoded: a new surface, the tilemap entry, the palette row, the char data or the plane fix changed); `tiles_deferred`, `tiles_pending` (the spread tile decodes), `gpu_test` (GPU TEST), `eyes` (what the GPU drew: 2 with the 3D on, slider up or FORCE 3D; 0 when it did not draw) and `slider` (the 3D slider, 0-1), so one recording can switch the 3D on and off; `submit_tex_ms, submit_eyes_ms, submit_end_ms` split `gpu_submit_ms` (copying the decoded texels to the textures, building both eyes' commands, `C3D_FrameEnd` with the vertex flush). The GPU sits idle during the submit, so with the 3D on a frame lasts about the GPU's own time plus the submit. `work_ms - logic_ms - draw_ms` is what the bottom screen cost |
| `state-timing.txt` | every build: one line per save state, ms of each step on the game's thread (`copy` the state into memory, `shot` the picture, `start_thread`, `list` the cards) and on the writer's (`sav_open/write/close`, `old_remove`, `rename`, `txt`, `img`), and the longest frame from the save until 2 s after the writer finished |
| `sm-rec-NNNN.bin` | scene recorder (below) |
| `sm-dump-NNNN-note.txt`, `sm-rec-NNNN-note.txt` | what the owner said was wrong when taking it (REPORT, below): one line |
| `sm-crash.txt` | assert / `Unreachable()` notes (all builds) |
| `retroachievements.log` | RetroAchievements, all builds: each server call (URL without its query, which carries the token), login, game load (how many the account has unlocked, the Varia ones' state), unlocks, `achievement tag:` lines (the $0032/$0034 pair written for an event, see PLAN P4.4), errors |
| `ra-set.json` | the RetroAchievements set as downloaded (game data only, no account): `tools/ra-tags/dp_tags.py` checks the table in `retro_ach.c` against it |

Save states are `saves/saveN.sav` with `saves/saveN.txt` (where and when, for the
STATES tab).

Cells for something that runs (LOG TO SD, SCENE REC) work as in mzm: the button on
their right starts it (green triangle) or stops it (red square), and the rest of the
cell changes its option.

## LOG TO SD

Side button: log on/off. The rest of the cell: how the log reaches the card. BUFFERED (the default): lines collect in a 16 KB RAM
buffer and are written a block at a time, when it fills, on a LOG MARK, when the log or
buffering is switched off, at every exit step and on an assert. DIRECT: each line is
written and flushed at once, an SD write per line (slower), so a hang or crash cannot
swallow the last lines. The setting lasts for the session.

## SCENE REC

Records the top screen as it was shown, frame by frame, like a video: what the GPU
renderer presented (read back from its 400x240 target) or what the CPU renderer wrote
to the framebuffer, FPS overlay and WIDE margins included. For glitches that last a
few frames, which a single dump never catches.

- Side button to start. It reserves a RAM ring (the biggest of 32, 24, 16, 8 or 4 MB that leaves
  the game 4 MB of heap); the toast says how many seconds it keeps. Nothing is written
  while recording, and it never stops by itself: the ring keeps the **last** seconds.
- Play until the problem shows, then tap the (now red) side button right after. That writes
  `sm-rec-NNNN.bin` (the game freezes a few seconds while it does) and frees the ring.
- The rest of the cell picks the rate (only while stopped; while recording it shows
  frames held / ring size): 60, 30 or 15 Hz, i.e. every shown frame, one in
  2 or one in 4. Frames the frameskip did not draw are not in the file either; the
  `game_frame` column shows the gaps. 32 MB hold ~170 frames: ~2.8 s at 60 Hz, ~11 s
  at 15 Hz.
- Each recorded frame costs a framebuffer copy and, with the GPU renderer, a wait for
  the GPU plus a readback: expect the frame rate to drop while recording.

On the PC: `tools/scene-rec/decode.py sm-rec-NNNN.bin [OUTDIR] [--crop] [--mp4] [--scale N]`
writes `frame-NNNN.png` and `frames.csv` (game frame, game state, room, Samus x/y,
logic and draw ms, renderer, WIDE) and, with `--mp4`, a video via ffmpeg. `--crop`
drops the black bars of 4:3 frames.

Format (little endian): a 64-byte header (`"SMREC1"` padded to 8 bytes, u16 width 400,
u16 height 240, u32 frames, u32 rate divisor, 44 bytes of build version), then per
frame, oldest first: a 20-byte head (u32 game frame, u16 game_state, u16 room_ptr,
u16 Samus x, u16 Samus y, u16 logic ms x100, u16 draw ms x100, u8 flags: bit 0 GPU
renderer, bit 1 WIDE; 3 pad bytes), a u32 count of 16-bit words and the words. They
run-length pack the 400x240 RGB565 pixels in framebuffer order (column x from the
left, each column from the bottom row up): a word with bit 15 set is a run of
`word & 0x7FFF` copies of the next word; otherwise it is the number of literal pixels
that follow.

## FRAME DUMP

A normal dump set of the frame just drawn plus `sm-dump-NNNN-frame.txt`: every write to
`$2100-$213F` during that frame, stamped with the scanline. It is what the GPU
renderer design (PLAN P2.3) needs: which registers a scene changes per line (HDMA,
IRQ splits) and which stay fixed for the frame.

- Line `-1` is the game logic, which runs in vblank before the frame is drawn.
- Lines `0..224` are written while `DrawFrameToPpu` renders: HDMA writes at the end of
  line N take effect from line N+1; the IRQ handler (the HUD split) runs after its
  line and is stamped with the next one.
- Consecutive writes to a data port (`OAMDATA`, `VMDATAL/H`, `CGDATA`) are folded into
  one entry with `xN`.
- `[hdma]` lists the 8 DMA channels as the frame left them: `hdma=1` means HDMA on,
  `dest` is the B-bus register, `table` the A-bus table address (it does not move).
- `[summary]` has one line per register: writes in vblank, writes during the lines,
  on how many lines, and the first and last line.

Example, Crateria (room `93D5`): channel 7 rewrites BG3 scroll on lines 0-31 and the
IRQ at line 32 switches `BG3SC`, `TM` and colour math, which is the HUD/gameplay split.

### On the PC

`tools/frame-capture/run.sh ROM STATE.sav [FRAMES] [OUTDIR]` loads a save state
copied from the console, runs FRAMES frames and writes the same set plus a PNG. It
builds 32-bit with `-malign-double` (`HOST_CFLAGS` overrides) because a state's size
depends on the emulator struct layout, and that is the x86 layout that matches the
3DS (a 64-bit build refuses console states).

## Black in the WIDE margins (PC only)

`WIDE_SCAN=1` in `tools/gpu-ppu-test` (rooms mode, with `WIDE` and `WIDE_Y`) goes through every room with doors: for
every position on a half-screen grid whose screens are not red on arrival it warps the camera there, runs three frames
and prints a `SCAN` line with how much of the side margins, of the extra rows and of the view below the HUD is black.
A position whose margins or rows are more than 2 % black also writes a half-size `scan-ROOM-NN.ppm`. `SCAN_PART=i/n`
runs every n-th room from the i-th (four parts side by side take a few minutes), `SCAN_ROOMS=9A44,A471` only those
rooms, `SCAN_SAVE_ALL=1` a picture of every position. Black in the view itself means a dark room: compare the margins
against it before calling them a defect. It cannot see scripted scenes (bosses, Ceres, the escape), room states other
than the one on arrival, mode 7 rooms or rooms with no door.

```sh
WIDE=72 WIDE_Y=8 HIDE_HUD=3 WIDE_SCAN=1 SCAN_PART=0/4 tools/gpu-ppu-test/run.sh ROM rooms 1 | grep ^SCAN
```

A console state's exact spot: `STATE_WRAM=save2.sav` (rooms mode, warping into the state's room) puts the state's WRAM
over the game's on the first frame, so the camera, Samus, the room's level and its scroll screens are the console's
(the 64-bit host cannot load the state itself). `HUD_SPREAD=0..100` applies OPTIONS -> HUD SPREAD as `main.c` does.
`SCENERY_LIST=1` prints, for every room, the red scroll screens of one air block beside a screen the camera shows whose
touching row or column is mostly solid: sky against rock in the margins or the extra rows, where a draw-only scenery
patch (`kScenery` in `source/sm_wide.c`) helps; `SCENERY_LIST=2` also lists red screens of mostly air.
