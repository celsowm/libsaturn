# PC sampling

`saturn/pc_sample.h` answers **where** a CPU spends its time on a real Saturn. A timer interrupt on
the SH-2 reads the program counter it interrupted and counts it in a histogram of fixed-size code blocks.
After a few seconds the busiest blocks are where the time goes. Cache misses and bus waits are included,
and the emulators do not model them. `saturn/profile.h` and `saturn/timeline.h` measure the stages you
mark; this measures everything, with no marks.

## Use

1. Give each CPU a `sat_pc_sample_t` and a `uint16_t` array, one count per block, covering the program's
   code. For example, 256-byte blocks from 0x06004000 to the end of `.text`.
2. Each CPU starts its own sampler:
   - the Master: call `sat_pc_sample_start` directly;
   - the Slave: call it from a Slave task (`sat_parallel_register_task` and `sat_parallel_submit`).
3. Read the counts from either CPU with `sat_pc_sample_top`, which returns the n busiest blocks, and
   restart a window with `sat_pc_sample_clear`.
4. Map the blocks back to functions with the link map or the ELF's symbols. Tekken 3's
   `tools/pc_sample_report.py` is one way.

`period` is in 64 CPU clocks, from 16 to 256. 192 gives about 2,300 samples a second; a sample costs about
70 cycles, so the sampler takes about 0.6% of the CPU.

## How it works, and why so

- **Timer: the watchdog timer (WDT) in interval mode, not the FRT.** The FRT's FRC, OCR and ICR share a
  single TEMP latch. Reading FRCH latches FRCL into TEMP, and writing OCRH also writes TEMP. An interrupt
  that rearms OCRA between a program's FRCH and FRCL reads therefore corrupts the clock: the counter
  appears to jump back by up to 255 ticks. Every 16-bit elapsed-time check in the runtime then sees about
  65,000 ticks and times out at once. This happened in Ymir, and the hardware shares the latch the same way.
  The WDT has its own registers and leaves the FRT, and its input-capture flag that the CPUs signal
  through, alone.
- **Byte access to IPRA, VCRWDT and the WDT registers.** These sit on the SH-2's 8-bit peripheral bus,
  where a word read returns the addressed byte twice. A word read of VCRC once gave 0x6464 instead of
  0x6465. The handler was installed on the wrong vector, and the real one stormed into a BIOS `rte` stub.
  The WDT registers are written by word with a key in the upper byte: 0xA5 for WTCSR, 0x5A for WTCNT.
- **The handler runs from the cache-through alias and reads and writes only through it.** It leaves both
  caches as they were, and the other CPU can read or clear the counts at any time.
- **Priority 15, and SR mask 14 on the Slave.** The Slave normally runs at mask 15, polling. While
  sampling it runs at 14, which admits the WDT and nothing else. Code that masks to 15 is sampled at the
  first instruction after it unmasks.
- If the WDT already runs as a watchdog, start returns `SAT_ERR_BUSY`.
- An SCU interrupt setup that clears IPRA afterwards (`sat_irq` start) silences the sampler. Start
  sampling after it.

## Limits

- One count is 16 bits and stops at 0xFFFF. At 2,300 samples a second, a block reaching that would need
  28 s alone; clear each window.
- A block can hold several small functions, so the attribution is to a block, not to a function.
- In an emulator the result shows the emulator's timing, not the console's.

## Evidence

Tekken 3 (`docs/FRAME_TIMELINE_CONSOLE.md` there) runs both samplers through whole fights in Ymir. The
Master's busiest blocks were `sat_skin_rigid_project_sh2` (18%) and `sat_scene3d_screen_cull_sh2` (15%);
the Slave spent about a third of its time in the mailbox wait.
