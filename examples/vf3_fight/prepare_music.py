#!/usr/bin/env python3
"""Renders Lion's stage music for the fight demo from a local VF3tb decomp.

    python examples/vf3_fight/prepare_music.py DECOMP_DIR

DECOMP_DIR holds the decomp's src/ and extract/gamedata/. The result is
generated/lion.wav (Sega material: it stays out of git), which the build puts on
the disc as CD audio. Needs a host gcc (GCC or CC in the environment).

The decomp needs its sample lookup to treat the table's first word as the last
index (src/media/dtpk.c); older copies silence 42% of this theme's notes.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
BANK, LOOPS = "BGM_LEON.BIN", 3


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    decomp = Path(sys.argv[1])
    media, system = decomp / "src" / "media", decomp / "src" / "sys"
    compiler = os.environ.get("CC") or os.environ.get("GCC") or shutil.which("gcc")
    if not compiler:
        raise SystemExit("no host C compiler: set CC")
    out = HERE / "generated"
    out.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory() as work:
        tool = Path(work) / "render_music.exe"
        env = dict(os.environ)
        env["PATH"] = str(Path(compiler).resolve().parent) + os.pathsep + env.get("PATH", "")
        subprocess.run(
            [compiler, "-O2", "-I", str(media), "-I", str(decomp / "src"),
             str(HERE / "host" / "render_music.c"), str(media / "dtpk.c"),
             str(media / "dtpk_player.c"), str(media / "aica_adpcm.c"),
             str(system / "aica_mixer.c"), str(system / "aica_model.c"), "-lm", "-o", str(tool)],
            check=True, env=env)
        subprocess.run([str(tool), str(decomp / "extract" / "gamedata" / BANK),
                        str(out / "lion.wav"), str(LOOPS)], check=True, env=env)
    return 0


if __name__ == "__main__":
    sys.exit(main())
