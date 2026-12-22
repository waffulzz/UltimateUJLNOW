# Playable CI builds

`recomp.tar.gz` holds only the generated C, headers and the CMake source list. No ROM, disc image, overlay binary,
texture, sound, caption or setting is in it; the game reads the player's own ROM set and CD when it runs.

The **Playable builds** workflow (`.github/workflows/builds.yml`) runs on pushes to `main`, `v*` tags, or by hand:

- Windows x64 ZIP (one self-contained exe).
- Linux x64 AppImage (settings go to `~/.local/share/waffulzz/UltimateUJLNOW/`).
- macOS universal tar.gz (arm64 + x86_64 in one build). Not notarized.
- iOS arm64 IPA, unsigned, for a sideloading tool to sign.

Each desktop build opens its setup screen on the runner. **Apple Silicon checks** (`apple-checks.yml`) then does the
same with the packaged Mac build and starts the iOS app in a simulator; it is separate because those runners are often
out of capacity, and a job that never starts would fail the builds. Screenshots and logs are the `check-*` artifacts. Nothing past the setup screen can be tested there without the ROMs.

After changing the generator, seeds or overrides, refresh the bundle and commit it with the change (CI rejects a
stale one):

```sh
bash tools/prepare.sh
python -I tools/ci_recomp_bundle.py pack
```
