# Frame timeline

`saturn/timeline.h` records **when** each stage of a frame ran on the Master SH-2, the Slave SH-2 and
the SCU DSP, on one time axis. `saturn/profile.h` answers how much a stage cost; this answers what each
processor was doing meanwhile. `examples/timeline_demo` shows it working.

## Use

1. Give each lane its own span array: `sat_timeline_init`.
2. Once at start, measure the Slave's counter against the Master's with a handshake and
   `sat_timeline_clock_offset`, keeping the sample with the shortest round trip.
3. Each frame, while the Slave is idle, `sat_timeline_reset` every lane with its own counter's value at
   time zero (the Slave's is the Master's plus the offset).
4. Mark stages with `sat_timeline_begin` / `sat_timeline_end` and `sat_time_frc()`.
5. DSP: begin before starting the program, end in the `SAT_IRQ_DSP_END` handler. The program must end
   with `ENDI` (the library's transforms do).
6. Read the spans after joining the Slave; draw them with `sat_timeline_column` or dump them.

## Rules and limits

- One writer per lane; stages do not nest.
- The Slave's lane and spans must be accessed through the cache-through alias by both CPUs.
- 16-bit counters: a frame must be shorter than 65536 ticks (about 0.29 s at /128).
- Resolution is one tick, about 4.5 us at /128. Shorter stages read as 0 or 1.
- The DSP's end is stamped by an interrupt, so it includes the interrupt's latency, and is delayed if
  interrupts are masked.
- Marking has a cost and is part of what is measured.

## Evidence

Host test: `tests/host/test_timeline.cpp` (counter wrap, full lane, misuse, clock offset).

Console run of `examples/timeline_demo` (Saturn with SAROO, NTSC, 2026-12-05, one photo), no failures,
clock handshake round trip 1 tick. Ticks per vector, against the Ymir probe:

| Lane | Work (vectors) | Console | Ymir |
|---|---|---|---|
| Master | 6 x 192 over the same 192 vectors | 798 ticks, 0.69 | 600 ticks, 0.52 |
| Slave | a run of distinct vectors (4096 console, 2048 Ymir) | 3209 ticks, 0.78 | 1041 ticks, 0.51 |
| DSP | 6 runs of 21, DMA | 108 ticks, 0.86 | 72 ticks, 0.57 |

The console was 1.3 to 1.5 times slower than the emulator for this work. A likely reason for the Slave's
higher cost than the Master's is its data not fitting the cache, which was not isolated. The DSP spans
include DMA and interrupt latency. One synthetic workload; do not generalise the ratios.
