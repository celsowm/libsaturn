#!/usr/bin/env python3
"""Renders Lion's stage music for the fight demo from a local VF3tb decomp.

    python examples/vf3_fight/prepare_music.py DECOMP_DIR

DECOMP_DIR holds the decomp's tools/vf3music.c, src/ and extract/gamedata/. The
decomp reads which track the stage plays from the game itself (it is not the
bank named after the fighter). The result is generated/lion.wav (Sega material:
it stays out of git), which the build puts on the disc as CD audio. Needs a host
gcc (GCC or CC in the environment).
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIGHTER, LOOPS = "lion", 3
SOURCES = ["tools/vf3music.c", "src/media/stage_music.c", "src/media/dtpk.c",
           "src/media/dtpk_player.c", "src/media/aica_adpcm.c", "src/sys/aica_mixer.c",
           "src/sys/aica_model.c", "src/native/arcade.c"]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    decomp = Path(sys.argv[1])
    if not (decomp / SOURCES[0]).is_file():
        raise SystemExit(f"{decomp} has no {SOURCES[0]}: update the decomp")
    compiler = os.environ.get("CC") or os.environ.get("GCC") or shutil.which("gcc")
    if not compiler:
        raise SystemExit("no host C compiler: set CC")
    out = HERE / "generated"
    out.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        tool = Path(work) / "vf3music.exe"
        env = dict(os.environ)
        env["PATH"] = str(Path(compiler).resolve().parent) + os.pathsep + env.get("PATH", "")
        subprocess.run(
            [compiler, "-O2", "-I", str(decomp / "src"), "-I", str(decomp / "src" / "media"),
             *(str(decomp / source) for source in SOURCES), "-lm", "-o", str(tool)],
            check=True, env=env)
        subprocess.run([str(tool), str(decomp / "extract" / "gamedata"), FIGHTER,
                        str(out / "lion.wav"), str(LOOPS)], check=True, env=env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
