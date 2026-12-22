# Ultimate Um Jammer Lammy NOW!

A PC port of the arcade game Um Jammer Lammy NOW! (Namco System 12, 1999), built by static recompilation. The
arcade program is translated from MIPS to C and compiled against a System 12 hardware layer, with an
OpenGL renderer that goes past the original 320x240 and supports widescreen. Sister project of
[UltimateUJL](https://github.com/waffulzz/UltimateUJL), the PC port of the PlayStation game.

No game data comes with it. The game reads your own arcade ROM set and CD image every time it starts.

> **This is a fan project.** It is not associated with or endorsed by Sony, NanaOn-Sha, Rodney Greenblat or Namco.
> All trademarks and copyrights belong to their owners.

## Status

Playable: attract, title, mode select, Stage 1 and beyond, continue and game over, with
XA music and the arcade's sound effects. Work in progress.

## Downloads

Latest builds from GitHub Actions:
[Windows](https://nightly.link/waffulzz/UltimateUJLNOW/workflows/builds/main/UltimateUJLNOW-windows-x64.zip) ·
[macOS](https://nightly.link/waffulzz/UltimateUJLNOW/workflows/builds/main/UltimateUJLNOW-macos-universal.zip) ·
[Linux](https://nightly.link/waffulzz/UltimateUJLNOW/workflows/builds/main/UltimateUJLNOW-linux-x64.zip) ·
[iOS](https://nightly.link/waffulzz/UltimateUJLNOW/workflows/builds/main/UltimateUJLNOW-ios-arm64-unsigned.zip)
(unsigned IPA: install it with a sideloading tool such as AltStore or Sideloadly)

The macOS build is not notarized: the first time, right-click `Play UJL NOW.command` and choose Open.

## What you need

- The MAME `ujlnow` ROM set: `ujlnow.zip`, or a folder with the `ul1*` board ROMs.
- An image of the arcade CD (`.img` or `.bin`; not the MAME `.chd`).
- Or `UJLNOW-CDMEDIA.zip`, which has both.
- Optional: an image of Um Jammer Lammy for PlayStation, from any region (Japan, USA, Europe). Its L and R button
  symbols then replace the cabinet's J and C.

The setup screen asks for these the first time you start the game; Settings > Files changes them later. Regenerating
the C from the ROMs (`tools/prepare.sh`) needs them extracted to `roms/ujlnow/`.

## Building

Needs CMake, Ninja, Clang and Python 3. SDL3 is a submodule (`git clone --recursive`).

```bash
bash tools/prepare.sh      # from your ROMs; or: python -I tools/ci_recomp_bundle.py unpack --output build/gen
cmake -S . -B build/cmake -G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++
cmake --build build/cmake
build/cmake/ujlnow
```

## Playing

- **Coins:** free play is on by default. Otherwise 5 inserts a coin.
- **Start:** Enter. **J / C** (the guitar's Joe and Chin buttons, L and R on the console): Q / W.
  **Triangle, Circle, Cross, Square:** S, X, Z, A. Controllers work too.
- **Touch (iOS):** on-screen buttons while no controller is connected; the menu button is at the top left.
- **F1 / Esc:** settings (renderer, internal resolution, aspect ratio, volumes, guitar panning for two players, autoplay, credit text).
- **Button symbols:** Settings > Game switches between J / C and the console's L / R (needs the PlayStation disc).
- **Two players:** Settings > Controllers > Player 2 (a second controller by default, the keyboard, or Autoplay as
  a computer partner, which keeps the game off the hi-score list). Player 2's
  coin is Back on their controller or 6.
- **Discord:** shows what you're playing (stage, rating, movies); Settings > Discord.
- **F2:** VRAM viewer. **F3:** the cabinet's operator menu (coin, game and subtitle options; subtitles default to
  English). **F11:** fullscreen.
