/* Renders a VF3tb BGM_*.BIN bank to a 44.1 kHz stereo WAV with the music player
 * of a local decomp (src/media/dtpk_player.c and its AICA mixer), so the game's
 * music never has to enter this repository. prepare_music.py builds and runs it.
 *
 *   render_music BANK.BIN OUT.wav LOOPS
 *
 * The WAV holds the intro and LOOPS passes of the track's loop, so playing it on
 * repeat only repeats the intro every few minutes. A track that ends is rendered
 * to its end. The player's DSP sends (reverb) are not rendered. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dtpk.h"
#include "dtpk_player.h"

/* PCM frame at which the pattern list jumps back for the given time, or 0. */
static uint64_t loop_end_frames(const void* bank, uint32_t size, uint16_t command, int loops) {
    Dtpk pack;
    DtpkTrackReader track;
    if (dtpk_parse(bank, size, &pack) || dtpk_track_open(&pack, command, 0, &track)) return 0;
    uint64_t ticks = 0;
    for (long i = 0; i < 4000000L; ++i) {
        const size_t before = track.list;
        DtpkEvent event;
        if (dtpk_track_next(&track, &event) != 1) return 0;
        if (track.list < before && --loops == 0) return ticks * 44100u / 1000u;    /* 1 ms ticks */
        ticks += event.delay;
    }
    return 0;
}

static void put32(FILE* f, uint32_t v) { fwrite(&v, 4, 1, f); }
static void put16(FILE* f, uint16_t v) { fwrite(&v, 2, 1, f); }

int main(int argc, char** argv) {
    if (argc < 4) return fprintf(stderr, "usage: render_music BANK OUT.wav LOOPS\n"), 2;
    FILE* in = fopen(argv[1], "rb");
    if (!in) return perror(argv[1]), 1;
    fseek(in, 0, SEEK_END);
    const long size = ftell(in);
    rewind(in);
    void* bank = malloc((size_t)size);
    if (!bank || fread(bank, 1, (size_t)size, in) != (size_t)size) return fprintf(stderr, "read failed\n"), 1;
    fclose(in);

    /* A BGM bank holds one track; its command number is the first entry of raw
     * directory slot 3 (the word at 0x2c gives that section's offset). */
    const uint8_t* raw = bank;
    uint32_t section = 0, entry = 0;
    if (size >= 0x60) memcpy(&section, raw + 0x2c, 4);
    if (section && (uint64_t)section + 8u <= (uint64_t)size) memcpy(&entry, raw + section + 4, 4);

    DtpkPlayer* player = dtpk_player_create(bank, (uint32_t)size, (uint16_t)(entry >> 16), 0, 0);
    if (!player) return fprintf(stderr, "the player cannot open %s\n", argv[1]), 1;
    const uint64_t duration = dtpk_player_duration_frames(player);
    uint64_t frames = duration ? duration
                               : loop_end_frames(bank, (uint32_t)size, (uint16_t)(entry >> 16), atoi(argv[3]));
    if (!frames) return fprintf(stderr, "no end and no loop in %s\n", argv[1]), 1;

    int16_t* pcm = malloc(frames * 4u);
    if (!pcm) return fprintf(stderr, "out of memory\n"), 1;
    dtpk_player_render(player, pcm, frames);
    int peak = 0;
    for (uint64_t i = 0; i < frames * 2u; ++i)
        if (abs(pcm[i]) > peak) peak = abs(pcm[i]);

    FILE* out = fopen(argv[2], "wb");
    if (!out) return perror(argv[2]), 1;
    const uint32_t bytes = (uint32_t)(frames * 4u);
    fwrite("RIFF", 1, 4, out); put32(out, 36u + bytes); fwrite("WAVEfmt ", 1, 8, out);
    put32(out, 16u); put16(out, 1); put16(out, 2); put32(out, 44100u); put32(out, 44100u * 4u);
    put16(out, 4); put16(out, 16); fwrite("data", 1, 4, out); put32(out, bytes);
    fwrite(pcm, 4, frames, out);
    fclose(out);
    printf("track end %.2f s, rendered %.2f s, peak %d\n", duration / 44100.0, frames / 44100.0, peak);
    return 0;
}
