# Night Signal

A compact first-person sci-fi investigation game written in C11. Rendering,
clipping, depth testing, patterns, HUD, and sound synthesis are implemented
in the game. Linux uses native X11 for its window and optional OSS `/dev/dsp`
for audio; no SDL, OpenGL, or other game/audio libraries are used. If OSS audio
is unavailable, gameplay continues silently.

## Build and run (Linux)

Install a C compiler, `make`, and the X11 development headers/library (often
the `libx11-dev` package), then run:

```sh
make
./night_signal
```

`make run` starts the game and `make clean` removes the executable.

## Controls

- **WASD** move; **arrow keys** turn and look; **E** inspect nearby objects.
- **1 / 2** choose an ending after reaching the final console.
- **F5** save to `save.dat`; **F9** load; **Esc** quit.

The map and narrative are loaded from `station.map` and `story.txt` in the
current directory. Start the game from this folder. Progress, clues, and play
statistics are stored in the human-readable `save.dat` file when saved.
