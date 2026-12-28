# HOME Menu sound variants

The other versions of the HOME Menu sound, kept in case one of them replaces the one in use (the "Beyond The Final
Gate" track was generated with AI, Gemini). None of this folder goes into the build: only the files in `resources/`
do (see the Makefile).

## In use (`resources/`)

- `banner.png` and `icon.png`: plain letters, the game's name and SM, nothing from the game.
- `audio/audio.wav`: "Beyond The Final Gate", a 2.93 s cut (44.1 kHz, 16-bit stereo PCM); its source is
  `audio/Beyond_The_Final_Gate_trimmed_2.9s.mp3`.

Two things seen on the console (also noted by the Makefile): the banner sound must stay under about 3 s (the 3.5 s
cut did not play), and the HOME Menu only shows a new icon, banner or sound once the installed title's version goes
up, so try a change with a CIA built as the next version (`make VERSION=vX.Y.Z+1-test cia`).

## Variants (`audio/`)

- `Beyond_The_Final_Gate_trimmed_2.9s.mp3`: the source of the cut in use.
- `Beyond_The_Final_Gate_trimmed_3.5s.mp3`: an earlier cut, too long to play on the HOME Menu.
- `Beyond_The_Final_Gate_full.mp3`: the whole track.
- `audio_original_chimes.wav`: the earlier banner sound (tubular bells with the Metroid motif).
- `audio_long_original.wav`: a longer version of it.

A sound has to be a WAV for bannertool: convert the MP3 (for example
`ffmpeg -i in.mp3 -ar 44100 -ac 2 -c:a pcm_s16le resources/audio/audio.wav`) and keep it under 3 s.
