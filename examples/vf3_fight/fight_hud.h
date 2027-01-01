#pragma once

enum { FULL_LIFE = 100, ROUND_SECONDS = 30, MATCH_WINS = 3 };

typedef struct {
    unsigned life[2], wins[2];
    unsigned fields_left, result_fields;
} match_t;

void setup_hud(const unsigned char* palette_codes, unsigned bank);
void draw_hud(const match_t* match, unsigned refresh_hz);
