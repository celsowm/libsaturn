"""Compile and exercise the target string implementation on the native host.

Rename symbols so the native C runtime remains untouched and is available
as an independent differential oracle. No target include paths leak into it.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NAMES = ("memcpy memmove memset memcmp memchr strlen strnlen strcpy strncpy "
         "strcat strncat strcmp strncmp strcoll strxfrm strchr strrchr strstr "
         "strspn strcspn strpbrk strtok strtok_r strlcpy strlcat strerror").split()


def run():
    cc = shlex.split(os.environ.get("HOST_CC", "gcc"))
    cxx = shlex.split(os.environ.get("HOST_CXX", "g++"))
    with tempfile.TemporaryDirectory() as tmp:
        obj = Path(tmp) / "string.o"
        exe = Path(tmp) / "test_string"
        flags = ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-builtin"]
        rename = [f"-D{name}=sat_test_{name}" for name in NAMES]
        subprocess.run(cc + flags + ["-ffreestanding", "-Iinclude/libc", "-I."]
                       + rename + ["-c", "src/core/libc/string.c", "-o", str(obj)],
                       cwd=ROOT, check=True)
        subprocess.run(cc + flags + ["tests/libc/test_string.c", str(obj), "-o", str(exe)],
                       cwd=ROOT, check=True)
        subprocess.run([str(exe)], check=True)
        subprocess.run(cxx + ["-std=c++20", "-ffreestanding", "-fno-builtin",
                              "-Wall", "-Wextra", "-Werror", "-Iinclude/libc",
                              "-fsyntax-only", "tests/libc/test_string_header.cpp"],
                       cwd=ROOT, check=True)


if __name__ == "__main__":
    run()
