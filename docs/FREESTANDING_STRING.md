# Freestanding string.h

LibSaturn supplies the C99/C11 string API and four useful extensions:
`strnlen`, `strtok_r`, `strlcpy`, and `strlcat`. Include
`<string.h>` in Saturn C or C++ code. The Makefile and the exported
`LibSaturn::Core` / `LibSaturn::Saturn` CMake targets add the target-only
`include/libc` directory automatically. Other build systems must add that
directory and link libsaturn.a. Do not put it on native host include paths.

The standard symbols live in the core archive, not startup syscall stubs.
Existing aligned byte/halfword/word copy and fill kernels are retained.
Overlapping memmove uses direction-safe byte loops; further SH-2 tuning
requires measurements. All routines are for normal RAM, not volatile MMIO,
VRAM or cache-coherency transfers. Standard overlap and buffer-size rules
apply. No heap, DMA, locale service or OS is required.

C locale is the only locale: strcoll is bytewise and strxfrm is an identity
transform. strerror has static, nonmodifiable messages for success, EINVAL
and unknown errors; the SDK has no general errno catalog yet. strtok has
shared state and must not be used concurrently or across interrupt contexts;
use strtok_r with distinct caller-owned state on each SH-2 instead.
The SDK does not promise coexistence with an independently linked full libc.

## Validation

Run `python3 tests/tools/test_libc_string.py` or `make test`. The native
test prefixes all implementation symbols and compares against the system
libc, including all modulo-four alignments, overlap, high-bit bytes,
truncation and tokenizer state. The CMake package-consumer test links real
string symbols from the installed SDK. The existing memory_copy_bench
remains the SH-2 performance baseline. No new hardware performance claim
is made until measured on the console.
