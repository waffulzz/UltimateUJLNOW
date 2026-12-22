# Playable CI builds

`recomp.tar.gz` holds only the generated C, headers and the CMake source list. No ROM, disc image, overlay binary,
texture, sound, caption or setting is in it; the game reads the player's own ROM set and CD when it runs.

The **Playable builds** workflow (`.github/workflows/builds.yml`) runs on pushes to `main`, `v*` tags, or by hand:

- Windows x64 ZIP (one self-contained exe).
- Linux x64 AppImage (settings go to `~/.local/share/waffulzz/UltimateUJLNOW/`).
- macOS universal tar.gz (arm64 + x86_64 merged with `lipo`; the two parts are uploaded too). Not notarized.
- iOS arm64 IPA, unsigned, for a sideloading tool to sign.

Each desktop build opens its setup screen on the runner, and the iOS app starts in a simulator; the screenshots and
logs are the `check-*` artifacts. Nothing past the setup screen can be tested there without the ROMs.

After changing the generator, seeds or overrides, refresh the bundle and commit it with the change (CI rejects a
stale one):

```sh
bash tools/prepare.sh
python -I tools/ci_recomp_bundle.py pack
```
