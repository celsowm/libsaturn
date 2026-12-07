# timeline_demo

Shows `saturn/timeline.h`: three lanes (Master SH-2, Slave SH-2, SCU DSP) over one video field.
Green is work and red is waiting. Left/right change the Slave's load.

Build with `make EXAMPLE=timeline_demo`. The workload is synthetic. `g_timeline_demo` holds the figures
for an emulator probe. Take timing decisions from a console: emulators do not reproduce bus contention.
