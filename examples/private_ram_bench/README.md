# SH-2 Slave cache / private-RAM microbenchmark

Standalone screening test for the SH7604 two-way cache mode: 2 KiB cache plus
2 KiB on-chip RAM (CCR `TW=1`, data-array addresses `0xC0000000..0xC00007FF`).
It runs entirely on the Slave SH-2 and compares:

| Mode | Cache | 2 KiB buffer |
| --- | --- | --- |
| A `4K_EXT` | 4 KiB four-way (`CCR=0x01`) | Work RAM High |
| B `2K_EXT` | 2 KiB two-way (`CCR=0x09`) | Work RAM High |
| C `2K_PRIV` | 2 KiB two-way (`CCR=0x09`) | on-chip 2 KiB RAM |

The suite times matched 16-bit and 32-bit loads, stores and mixed read/write
loops, loop-overhead controls, and a 2.5 KiB instruction-footprint kernel.
It runs three passes:

1. quiet Master (only the Slave benchmark runs),
2. busy Master (Master does Work RAM stores while polling for completion),
3. repeat after restoring the original 4 KiB mode.

Every timed trial has guard words before and after the data, resets the data
pattern outside the timed region, checks the returned checksum, and verifies
the final data. A corrupt guard/checksum, an unsupported mode readback or a
failed cache-mode restore stops the run and is reported in the telemetry.
The final mode is restored to the original 4 KiB setting.

Build and run on Ymir with the repository's probe:

```sh
python3 harness/scripts/private_ram_bench.py \
    --out harness/build/private-ram-bench-ymir-v1 \
    --bios /path/to/saturn_bios.bin
```

`harness/scripts/private_ram_bench.py` builds the example, captures
`telemetry.bin`, validates all checksums/guards/CCR readbacks, and reports
net ns per step after subtracting the loop-overhead controls. A step is one
access (two in the mixed loops) plus the arithmetic that checks it, so compare
the modes with each other and do not read the figure as a memory latency. The raw
telemetry is kept in the output directory.

**Scope:** Ymir charges writes to the cache-through area and does not model
instruction-fetch miss penalties or bus arbitration. Ymir therefore shows
the private-RAM store path, but not the full 2 KiB-cache penalty or hardware
bus-contention effects. Run the same disc on SAROO/physical hardware for the
A/B/C verdict; the guest FRT is 210,540 Hz (FRT/128) on both.
