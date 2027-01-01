#ifndef SPLIT_SCREEN_FPS_GAME_H
#define SPLIT_SCREEN_FPS_GAME_H

#include <stdint.h>

#include "saturn/math2d.h"
#include "saturn/math3d.h"

/* The rules of the duel, free of any drawing: one tick is 1/60 s. */

enum { MAP_SIZE = 14, CELL = 4, PLAYERS = 2, FULL_HEALTH = 3, WINNING_SCORE = 5 };
#define WALL_HEIGHT SAT_FX16(4)
#define CRATE_HEIGHT SAT_FX16(1.3)
#define EYE_HEIGHT SAT_FX16(1.7)

typedef enum { OPEN, WALL, CRATE } Cell;
Cell map_cell(int column, int row);          /* WALL outside the map */
int map_index(sat_fx16_t position);          /* column of an x, row of a z */
sat_fx16_t map_edge(int index);              /* the low edge of a column or row */

typedef struct {
    sat_fx16_t ahead, side;                  /* -1 to 1 */
    sat_fx16_t turn;                         /* -1 to 1, positive turns left */
    int fire;
} Orders;

typedef struct {
    sat_vec3_t at;                           /* on the floor */
    sat_angle16_t yaw;                       /* 0 looks along -z, grows turning left */
    sat_fx16_t spin;                         /* turn speed, builds up while turning */
    uint8_t health, score;
    uint8_t cooldown;                        /* ticks until the next shot */
    uint8_t flash;                           /* ticks the muzzle flash stays */
    uint8_t hurt;                            /* ticks the hit warning stays */
    uint8_t down;                            /* ticks until the player is back */
    sat_vec3_t spark;                        /* where the last shot ended */
} Player;

typedef struct {
    uint8_t steps[MAP_SIZE * MAP_SIZE];      /* cells to walk to the target */
    uint8_t age, wait;
    uint16_t ticks;
} Bot;

typedef struct {
    Player players[PLAYERS];
    Bot bot;
    uint16_t over;                           /* ticks left of the winner's message */
    uint8_t winner;
} Game;

void game_start(Game *game);
void game_tick(Game *game, const Orders orders[PLAYERS]);
Orders game_bot(Game *game, unsigned self);
/* World x and z of where a player looks. */
void game_forward(sat_angle16_t yaw, sat_fx16_t *x, sat_fx16_t *z);

/* Walks the map cell by cell along a direction. `visit` gets every cell entered
 * and the side it was entered by (0: -x, 1: +x, 2: -z, 3: +z); the walk ends at
 * the first wall, whose distance along the unit direction is returned. */
typedef void (*MapVisit)(void *user, int column, int row, int side, Cell cell);
sat_fx16_t map_walk(sat_fx16_t x, sat_fx16_t z, sat_fx16_t dx, sat_fx16_t dz, MapVisit visit, void *user);

#endif
