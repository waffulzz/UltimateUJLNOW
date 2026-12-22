"""Package explicit game binaries/bundles only; never include ROMs, discs, saves, settings or build inputs."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parent.parent


def licenses(directory):
    directory.mkdir(parents=True, exist_ok=True)
    for name, source in [("SDL", "third_party/SDL/LICENSE.txt"), ("ImGui", "third_party/imgui/LICENSE.txt")]:
        shutil.copyfile(ROOT / source, directory / (name + ".txt"))


def appimage(stage, binary, output, name, revision):
    """Linux: an AppImage (type 2) built with appimagetool (APPIMAGETOOL, default: appimagetool on PATH)."""
    appdir = stage / "UltimateUJLNOW.AppDir"
    (appdir / "usr/bin").mkdir(parents=True)
    shutil.copy2(binary, appdir / "usr/bin/ujlnow")
    (appdir / "usr/bin/ujlnow").chmod(0o755)
    run = appdir / "AppRun"
    run.write_text('#!/bin/sh\nHERE="$(dirname -- "$(readlink -f -- "$0")")"\nexec "$HERE/usr/bin/ujlnow" "$@"\n', encoding="utf-8")
    run.chmod(0o755)
    (appdir / "ujlnow.desktop").write_text(
        "[Desktop Entry]\nType=Application\nName=Ultimate UJL NOW\nComment=Um Jammer Lammy NOW! PC port\n"
        "Exec=ujlnow\nIcon=ujlnow\nCategories=Game;\nTerminal=false\n", encoding="utf-8")
    shutil.copyfile(ROOT / "assets/icon/ujlnow_256.png", appdir / "ujlnow.png")
    shutil.copyfile(ROOT / "assets/icon/ujlnow_256.png", appdir / ".DirIcon")
    licenses(appdir / "usr/share/licenses/ultimateujlnow")
    result = output / (name + ".AppImage")
    env = dict(os.environ, ARCH="x86_64", VERSION=revision[:12])
    subprocess.run([os.environ.get("APPIMAGETOOL", "appimagetool"), "--appimage-extract-and-run", str(appdir), str(result)],
                   check=True, env=env)
    return result


def package(platform, build, output, revision):
    output.mkdir(parents=True, exist_ok=True)
    name = "UltimateUJLNOW-" + platform
    with tempfile.TemporaryDirectory(prefix="ujl-package-") as temp:
        stage = Path(temp)
        if platform == "ios-arm64":
            app = stage / "Payload/UltimateUJLNOW.app"
            shutil.copytree(build / "UltimateUJLNOW.app", app)
            for p in app.rglob("*"):
                if p.suffix.lower() in {".bin", ".iso", ".cue", ".img", ".ccd", ".sub", ".chd", ".mcd", ".zip", ".10c", ".11s", ".2l", ".2p"} or p.name in {"ujlnow.ini", "ujlnow_eeprom.bin", "Documents", "arcade"}:
                    raise ValueError("User data/disc file must not be packaged: " + str(p.relative_to(app)))
            # Sideloading tools apply the user's own signature. Remove the linker's ad-hoc signature too.
            binary = app / "UltimateUJLNOW"
            probe = subprocess.run(["codesign", "-d", str(binary)], capture_output=True)
            if probe.returncode == 0:
                subprocess.run(["codesign", "--remove-signature", str(binary)], check=True)
            shutil.rmtree(app / "_CodeSignature", ignore_errors=True)
            (app / "embedded.mobileprovision").unlink(missing_ok=True)
            licenses(app / "Licenses")
            result = output / (name + ".ipa")
            with zipfile.ZipFile(result, "w", zipfile.ZIP_DEFLATED) as z:
                for p in sorted(stage.rglob("*")):
                    if p.is_file():
                        z.write(p, p.relative_to(stage).as_posix())
        elif platform == "linux-x64":
            result = appimage(stage, build / "ujlnow", output, name, revision)
        else:
            folder = stage / name; folder.mkdir()
            executable = "ujlnow.exe" if platform == "windows-x64" else "ujlnow"
            shutil.copy2(build / executable, folder / executable)
            (folder / executable).chmod(0o755)
            if platform != "windows-x64":
                launcher = folder / ("Play UJL NOW.command" if platform.startswith("macos-") else "play-ujlnow.sh")
                launcher.write_text('#!/bin/sh\ncd -- "$(dirname -- "$0")"\nexec ./ujlnow "$@"\n', encoding="utf-8")
                launcher.chmod(0o755)
            licenses(folder / "Licenses")
            (folder / "README.txt").write_text(
                f"Ultimate Um Jammer Lammy NOW!\nBuild: {revision}\n\n"
                "Run ujlnow and choose your own UJL NOW! arcade ROM set and CD in the setup screen.\n"
                "A PlayStation Um Jammer Lammy disc is optional (L and R button symbols). No game data is included.\n"
                "Keep ujlnow.ini, ujlnow_eeprom.bin and the arcade folder when replacing an older version.\n"
                "The Windows and macOS builds are not signed or notarized.\n\n"
                "This is a fan project. It is not associated with or endorsed by Sony, NanaOn-Sha, Rodney Greenblat\n"
                "or Namco.\n",
                encoding="utf-8")
            if platform == "windows-x64":
                result = output / (name + ".zip")
                with zipfile.ZipFile(result, "w", zipfile.ZIP_DEFLATED) as z:
                    for p in sorted(folder.rglob("*")):
                        if p.is_file():
                            z.write(p, p.relative_to(stage).as_posix())
            else:
                result = output / (name + ".tar.gz")
                with tarfile.open(result, "w:gz") as tar:
                    def permissions(info):
                        executable = info.name.endswith(("/ujlnow", ".command", ".sh"))
                        info.mode = 0o755 if info.isdir() or executable else 0o644
                        return info
                    tar.add(folder, arcname=name, filter=permissions)
    if result.suffix in {".zip", ".ipa"}:
        with zipfile.ZipFile(result) as z:
            if z.testzip() is not None:
                raise ValueError("Packaged archive failed CRC verification")
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("platform", choices=["windows-x64", "linux-x64", "macos-arm64", "macos-x64", "macos-universal", "ios-arm64"])
    p.add_argument("--build", type=Path, required=True)
    p.add_argument("--out", type=Path, default=Path("build/artifacts"))
    p.add_argument("--revision", default="local")
    args = p.parse_args()
    print(package(args.platform, args.build, args.out, args.revision))


if __name__ == "__main__":
    main()
