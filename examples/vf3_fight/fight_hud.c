/* Screen-space VDP1 overlays. The patterns use the fighters' sprite palette. */
#include <saturn/saturn.h>
#include "../common/example_util.h"
#include "fight_hud.h"

enum {
    CLEAR, INK, SHADE, STEEL, SILVER, WHITE, MINT, GREEN, DARK_GREEN,
    GOLD, AMBER, ORANGE, RED, WINE, ICE
};

static const uint16_t colors[16] = {
    0, SAT_RGB555(1, 1, 2), SAT_RGB555(6, 5, 6), SAT_RGB555(13, 13, 15),
    SAT_RGB555(22, 23, 24), SAT_RGB555(31, 31, 31), SAT_RGB555(15, 31, 22),
    SAT_RGB555(0, 26, 9), SAT_RGB555(0, 15, 6), SAT_RGB555(31, 27, 6),
    SAT_RGB555(31, 19, 2), SAT_RGB555(29, 11, 1), SAT_RGB555(25, 4, 2),
    SAT_RGB555(12, 2, 2), SAT_RGB555(21, 27, 31)
};

static const struct {
    char letter;
    uint8_t rows[7];
} alphabet[] = {
    {'0', {14,17,17,17,17,17,14}}, {'1', {4,12,4,4,4,4,14}},
    {'2', {14,17,1,6,8,16,31}},    {'3', {30,1,1,14,1,1,30}},
    {'4', {2,6,10,18,31,2,2}},     {'5', {31,16,16,30,1,1,30}},
    {'6', {14,16,16,30,17,17,14}}, {'7', {31,1,2,4,8,8,8}},
    {'8', {14,17,17,14,17,17,14}}, {'9', {14,17,17,15,1,1,14}},
    {'A', {14,17,17,31,17,17,17}}, {'C', {15,16,16,16,16,16,15}},
    {'D', {30,17,17,17,17,17,30}}, {'H', {17,17,17,31,17,17,17}},
    {'E', {31,16,16,30,16,16,31}}, {'F', {31,16,16,30,16,16,16}},
    {'I', {14,4,4,4,4,4,14}},      {'K', {17,18,20,24,20,18,17}},
    {'L', {16,16,16,16,16,16,31}}, {'M', {17,27,21,21,17,17,17}},
    {'N', {17,25,25,21,19,19,17}}, {'O', {14,17,17,17,17,17,14}},
    {'R', {30,17,17,30,20,18,17}}, {'S', {15,16,16,14,1,1,30}},
    {'T', {31,4,4,4,4,4,4}},       {'W', {17,17,17,21,21,27,17}},
    {'Y', {17,17,10,4,4,4,4}},     {'.', {0,0,0,0,0,6,6}}
};
static sat_vdp1_texture_t glyphs[sizeof alphabet / sizeof alphabet[0]];
static sat_vdp1_texture_t frame, fill, plate, marker;
static uint16_t normal, clock_lut, danger, won;

static void upload(sat_vdp1_texture_t* texture, const uint8_t* dots, int rows) {
    uint8_t packed[4 * 24];
    for (int i = 0; i < rows * 4; ++i)
        packed[i] = (uint8_t)(dots[2*i] << 4 | dots[2*i + 1]);
    sat_example_must(sat_tex_upload_lut4_pixels(texture, packed, 8, rows, normal));
}

static void make_frame(sat_vdp1_texture_t* texture, int columns, int rows, int inside) {
    uint8_t packed[128 * 14 / 2];  /* The life bar is the largest frame. */
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            const int edge = x < columns / 2 ? x : columns - x - 1;
            int color = inside;
            if (!edge || y == 0 || y == rows - 1) color = INK;
            else if (y == 1 || x == 1) color = SILVER;
            else if (y == rows - 2 || x == columns - 2) color = STEEL;
            else if (edge == 2 || y == 2 || y == rows - 3) color = INK;
            const int index = (y * columns + x) / 2;
            if (x & 1) packed[index] |= (uint8_t)color;
            else packed[index] = (uint8_t)(color << 4);
        }
    }
    sat_example_must(sat_tex_upload_lut4_pixels(texture, packed, columns, rows, normal));
}

void setup_hud(const uint8_t* palette_codes, unsigned bank) {
    uint16_t lut[16];
    for (int i = 0; i < 16; ++i) lut[i] = palette_codes[colors[i] & 0x7fff];
    /* The fighters use 2..251. Reserve two more codes for the HUD accents. */
    const uint16_t accents[] = {colors[GREEN], colors[GOLD]};
    sat_example_must(sat_vdp2_palette_upload(accents, 2, bank * 256 + 252));
    lut[WHITE] = 1;
    lut[GREEN] = 252;
    lut[GOLD] = 253;
    lut[CLEAR] = 0;
    sat_example_must(sat_vdp1_upload_lut(lut, &normal));
    lut[SHADE] = lut[GOLD];
    sat_example_must(sat_vdp1_upload_lut(lut, &won));
    lut[WHITE] = lut[GOLD];
    lut[ICE] = lut[AMBER];
    lut[SILVER] = lut[ORANGE];
    sat_example_must(sat_vdp1_upload_lut(lut, &clock_lut));
    lut[MINT] = lut[WHITE];
    lut[GREEN] = lut[RED];
    lut[DARK_GREEN] = lut[WINE];
    sat_example_must(sat_vdp1_upload_lut(lut, &danger));

    make_frame(&frame, 128, 14, WINE);
    make_frame(&plate, 40, 26, SHADE);
    make_frame(&marker, 16, 10, SHADE);
    uint8_t dots[8 * 10];
    for (int y = 0; y < 8; ++y) {
        const int color = y == 0 ? MINT : y < 6 ? GREEN : DARK_GREEN;
        for (int x = 0; x < 8; ++x) dots[y * 8 + x] = (uint8_t)color;
    }
    upload(&fill, dots, 8);

    for (unsigned i = 0; i < sizeof glyphs / sizeof glyphs[0]; ++i) {
        for (int y = 0; y < 10; ++y) {
            for (int x = 0; x < 8; ++x) {
                const int bit = 1 << (6 - x);
                const int row = y >= 1 && y <= 7 ? alphabet[i].rows[y - 1] : 0;
                const int above = y >= 2 && y <= 8 ? alphabet[i].rows[y - 2] : 0;
                const int below = y <= 6 ? alphabet[i].rows[y] : 0;
                const int edge = (above | row | below) & (bit | bit << 1 | bit >> 1);
                const int ink = y < 3 ? WHITE : y < 6 ? ICE : SILVER;
                dots[y * 8 + x] = row & bit ? ink : edge ? INK : CLEAR;
            }
        }
        upload(&glyphs[i], dots, 10);
    }
}

/* Use the stage's units and round both edges so adjacent elements stay flush. */
static void sprite(const sat_vdp1_texture_t* texture, int x, int y, int w, int h, uint16_t lut) {
    const int left = x * 11 / 5, right = (x + w) * 11 / 5;
    sat_example_must(sat_draw_sprite_scaled_screen(texture, (left + right) / 2, y * 2 + h,
                                                   right - left, h * 2, lut));
}

static void label(const char* text, int x, int y, int advance, int h, uint16_t lut) {
    for (; *text; ++text, x += advance) {
        for (unsigned i = 0; i < sizeof glyphs / sizeof glyphs[0]; ++i) {
            if (*text == alphabet[i].letter) {
                sprite(&glyphs[i], x, y, advance + 2, h, lut);
                break;
            }
        }
    }
}

void draw_hud(const match_t* match, unsigned refresh_hz) {
    /* Mednafen's aspect-corrected window clips the right edge at 704 dots. */
    const int margin = 24;
    const int bar_width = 136 - margin;
    const int interior = bar_width - 6;
    for (int side = 0; side < 2; ++side) {
        const int x = side ? 184 : margin;
        const int length = (interior * match->life[side] + FULL_LIFE - 1) / FULL_LIFE;
        sprite(&frame, x, 13, bar_width, 14, normal);
        if (length)
            sprite(&fill, x + 3 + (side ? 0 : interior - length), 16, length, 8,
                   match->life[side] <= 20 ? danger : normal);
        label(side ? "WOLF" : "AKIRA", side ? 320 - margin - 35 : margin + 1, 28, 8, 12, normal);
        for (int i = 0; i < MATCH_WINS; ++i)
            sprite(&marker, side ? 185 + i * 11 : 125 - i * 11, 29, 10, 10,
                   (unsigned)i < match->wins[side] ? won : normal);
    }

    const unsigned time = match->fields_left * 100 / refresh_hz;
    const char seconds[] = {'0' + time / 1000, '0' + time / 100 % 10, 0};
    const char fraction[] = {'0' + time / 10 % 10, '0' + time % 10, 0};
    sprite(&plate, 140, 7, 40, 26, normal);
    label(seconds, 142, 10, 10, 21, clock_lut);
    label(".", 159, 19, 5, 11, clock_lut);
    label(fraction, 164, 19, 6, 11, clock_lut);

    /* Two of the five seconds: then the win pose has the screen. */
    if (match->result_fields > 3u * refresh_hz) {
        const int winner = match->life[0] < match->life[1];
        const int final = match->wins[winner] == MATCH_WINS;
        const char* result = match->life[0] == match->life[1] ? "DRAW"
                           : final ? "MATCH"
                           : match->fields_left ? "K.O." : "TIME";
        sprite(&plate, 101, 44, 118, 31, normal);
        label(result, final ? 139 : 143, 47, 8, 12, clock_lut);
        if (match->life[0] != match->life[1])
            label(winner ? "WOLF WINS" : "AKIRA WINS", winner ? 123 : 119, 59, 8, 12, normal);
    }
}
