#include "game.h"

enum { SHOT_TICKS = 18, FLASH_TICKS = 5, HURT_TICKS = 20, DOWN_TICKS = 90, OVER_TICKS = 300 };
/* Wide enough for the walls to stay within reach of a textured strip. */
#define RADIUS SAT_FX16(1.35)
#define BODY SAT_FX16(.9)
#define WALK SAT_FX16(.13)
#define SPIN_MAX SAT_FX16(420)
#define SPIN_STEP SAT_FX16(24)
#define SPIN_START SAT_FX16(90)

/* '#' is a wall. A crate, 'o', stops the players but not the shots over it. */
static const char map[MAP_SIZE][MAP_SIZE + 1] = {
    "##############",
    "#............#",
    "#.##..oo..##.#",
    "#.#........#.#",
    "#....#..#....#",
    "#..#......#..#",
    "#.o#..##..#o.#",
    "#.o#..##..#o.#",
    "#..#......#..#",
    "#....#..#....#",
    "#.#........#.#",
    "#.##..oo..##.#",
    "#............#",
    "##############"
};
static const struct { uint8_t column, row; sat_angle16_t yaw; } spawns[] = {
    {1, 1, 0xA000}, {12, 12, 0x2000}, {12, 1, 0x6000}, {1, 12, 0xE000}
};
enum { SPAWNS = sizeof(spawns) / sizeof(spawns[0]) };

Cell map_cell(int column, int row)
{
    if (column < 0 || row < 0 || column >= MAP_SIZE || row >= MAP_SIZE) return WALL;
    const char c = map[row][column];
    return c == '#' ? WALL : c == 'o' ? CRATE : OPEN;
}

int map_index(sat_fx16_t position)
{
    return (position + SAT_FX16(MAP_SIZE * CELL / 2)) >> 18;   /* 4 units a cell */
}

sat_fx16_t map_edge(int index)
{
    return (index * CELL - MAP_SIZE * CELL / 2) * SAT_FX16_ONE;
}

void game_forward(sat_angle16_t yaw, sat_fx16_t *x, sat_fx16_t *z)
{
    sat_fx16_t s, c;
    sat_sincos16(yaw, &s, &c);
    *x = -s;
    *z = -c;
}

sat_fx16_t map_walk(sat_fx16_t x, sat_fx16_t z, sat_fx16_t dx, sat_fx16_t dz, MapVisit visit, void *user)
{
    const sat_fx16_t never = SAT_FX16(1000);
    int column = map_index(x), row = map_index(z);
    const int step_x = dx < 0 ? -1 : 1, step_z = dz < 0 ? -1 : 1;
    const sat_fx16_t size_x = sat_fx16_abs(dx), size_z = sat_fx16_abs(dz);
    /* Directions this close to an axis never leave their column or row. */
    const int moves_x = size_x > SAT_FX16(.005), moves_z = size_z > SAT_FX16(.005);
    const sat_fx16_t cell_x = moves_x ? sat_fx16_div(SAT_FX16(CELL), size_x) : 0;
    const sat_fx16_t cell_z = moves_z ? sat_fx16_div(SAT_FX16(CELL), size_z) : 0;
    sat_fx16_t next_x = moves_x ? sat_fx16_div(sat_fx16_abs(map_edge(column + (step_x > 0)) - x), size_x) : never;
    sat_fx16_t next_z = moves_z ? sat_fx16_div(sat_fx16_abs(map_edge(row + (step_z > 0)) - z), size_z) : never;
    for (;;) {
        sat_fx16_t distance;
        int side;
        if (next_x < next_z) {
            distance = next_x;
            next_x += cell_x;
            column += step_x;
            side = step_x > 0 ? 0 : 1;
        } else {
            distance = next_z;
            next_z += cell_z;
            row += step_z;
            side = step_z > 0 ? 2 : 3;
        }
        const Cell cell = map_cell(column, row);
        if (visit) visit(user, column, row, side, cell);
        if (cell == WALL) return distance;
    }
}

static void spawn(Player *player, unsigned place)
{
    player->at = (sat_vec3_t){map_edge(spawns[place].column) + SAT_FX16(CELL / 2), 0,
                              map_edge(spawns[place].row) + SAT_FX16(CELL / 2)};
    player->yaw = spawns[place].yaw;
    player->spin = 0;
    player->health = FULL_HEALTH;
    player->cooldown = player->flash = player->hurt = player->down = 0;
}

static sat_fx16_t gap(const sat_vec3_t *a, sat_fx16_t x, sat_fx16_t z)
{
    return sat_fx16_abs(a->x - x) + sat_fx16_abs(a->z - z);
}

void game_start(Game *game)
{
    *game = (Game){0};
    for (unsigned i = 0; i < PLAYERS; ++i) spawn(&game->players[i], i);
}

/* Back in the corner farthest from the rival. */
static void come_back(Player *player, const Player *rival)
{
    unsigned best = 0;
    sat_fx16_t farthest = -1;
    for (unsigned i = 0; i < SPAWNS; ++i) {
        const sat_fx16_t far = gap(&rival->at, map_edge(spawns[i].column), map_edge(spawns[i].row));
        if (far > farthest) {
            farthest = far;
            best = i;
        }
    }
    spawn(player, best);
}

static int blocked(sat_fx16_t x, sat_fx16_t z, const Player *rival)
{
    for (int corner = 0; corner < 4; ++corner)
        if (map_cell(map_index(x + (corner & 1 ? RADIUS : -RADIUS)),
                     map_index(z + (corner & 2 ? RADIUS : -RADIUS))) != OPEN) return 1;
    return !rival->down && sat_fx16_abs(x - rival->at.x) < SAT_FX16(2) && sat_fx16_abs(z - rival->at.z) < SAT_FX16(2);
}

static void walk(Player *player, const Orders *orders, const Player *rival)
{
    if (!orders->turn) {
        player->spin = 0;
    } else {
        player->spin = SAT_MIN(SPIN_MAX, SAT_MAX(SPIN_START, player->spin) + SPIN_STEP);
        player->yaw += sat_fx16_mul(player->spin, orders->turn) >> 16;
    }
    sat_fx16_t x, z;
    game_forward(player->yaw, &x, &z);
    /* To the right of the view is (-z, x). */
    sat_fx16_t ahead = orders->ahead, side = orders->side;
    if (ahead && side) {
        ahead = sat_fx16_mul(ahead, SAT_FX16(.7071));
        side = sat_fx16_mul(side, SAT_FX16(.7071));
    }
    const sat_fx16_t move_x = sat_fx16_mul(WALK, sat_fx16_mul(x, ahead) - sat_fx16_mul(z, side));
    const sat_fx16_t move_z = sat_fx16_mul(WALK, sat_fx16_mul(z, ahead) + sat_fx16_mul(x, side));
    /* One axis at a time slides along the walls. */
    if (!blocked(player->at.x + move_x, player->at.z, rival)) player->at.x += move_x;
    if (!blocked(player->at.x, player->at.z + move_z, rival)) player->at.z += move_z;
}

static void shoot(Game *game, Player *player, Player *rival)
{
    sat_fx16_t x, z;
    game_forward(player->yaw, &x, &z);
    player->cooldown = SHOT_TICKS;
    player->flash = FLASH_TICKS;
    sat_fx16_t reach = map_walk(player->at.x, player->at.z, x, z, 0, 0);
    const sat_fx16_t away_x = rival->at.x - player->at.x, away_z = rival->at.z - player->at.z;
    const sat_fx16_t along = sat_fx16_mul(away_x, x) + sat_fx16_mul(away_z, z);
    const sat_fx16_t beside = sat_fx16_mul(away_x, z) - sat_fx16_mul(away_z, x);
    if (!rival->down && along > 0 && along < reach && sat_fx16_abs(beside) < BODY) {
        reach = along - SAT_FX16(.5);
        rival->hurt = HURT_TICKS;
        if (!--rival->health) {
            rival->down = DOWN_TICKS;
            if (++player->score == WINNING_SCORE) {
                game->winner = player == &game->players[1];
                game->over = OVER_TICKS;
            }
        }
    }
    reach = SAT_MAX(0, reach - SAT_FX16(.1));
    player->spark = (sat_vec3_t){player->at.x + sat_fx16_mul(x, reach), SAT_FX16(1.5),
                                 player->at.z + sat_fx16_mul(z, reach)};
}

static void count_down(uint8_t *ticks)
{
    if (*ticks) --*ticks;
}

void game_tick(Game *game, const Orders orders[PLAYERS])
{
    if (game->over) {
        if (!--game->over) game_start(game);
        return;
    }
    for (unsigned i = 0; i < PLAYERS; ++i) {
        Player *player = &game->players[i], *rival = &game->players[i ^ 1];
        count_down(&player->cooldown);
        count_down(&player->flash);
        count_down(&player->hurt);
        if (player->down) {
            if (!--player->down) come_back(player, rival);
            continue;
        }
        walk(player, &orders[i], rival);
        if (orders[i].fire && !player->cooldown) shoot(game, player, rival);
        if (game->over) return;
    }
}

/* Steps from every open cell to the target's. */
static void find_way(Bot *bot, int column, int row)
{
    enum { UNKNOWN = 255 };
    uint8_t queue[MAP_SIZE * MAP_SIZE];
    unsigned head = 0, tail = 0;
    for (unsigned i = 0; i < sizeof(bot->steps); ++i) bot->steps[i] = UNKNOWN;
    queue[tail++] = row*MAP_SIZE + column;
    bot->steps[queue[0]] = 0;
    while (head < tail) {
        static const int8_t around[4] = {-1, 1, -MAP_SIZE, MAP_SIZE};
        const unsigned at = queue[head++];
        for (unsigned i = 0; i < 4; ++i) {
            /* The border is all wall, so a neighbour never leaves the map. */
            const unsigned next = at + around[i];
            if (bot->steps[next] != UNKNOWN || map_cell(next % MAP_SIZE, next / MAP_SIZE) != OPEN) continue;
            bot->steps[next] = bot->steps[at] + 1;
            queue[tail++] = next;
        }
    }
}

Orders game_bot(Game *game, unsigned self)
{
    enum { REPLAN = 20, AIM_TICKS = 26, STEADY = 700 };
    Orders orders = {0};
    Bot *bot = &game->bot;
    const Player *player = &game->players[self], *rival = &game->players[self ^ 1];
    ++bot->ticks;
    if (player->down || game->over) return orders;
    sat_fx16_t to_x = rival->at.x - player->at.x, to_z = rival->at.z - player->at.z;
    const sat_vec3_t flat = {to_x, 0, to_z};
    const sat_fx16_t distance = sat_vec3_length(&flat);
    const int sees = !rival->down && distance > SAT_FX16(.5) &&
        map_walk(player->at.x, player->at.z, sat_fx16_div(to_x, distance), sat_fx16_div(to_z, distance), 0, 0) > distance;
    if (!sees) {
        bot->wait = AIM_TICKS;
        if (!bot->age--) {
            bot->age = REPLAN;
            find_way(bot, map_index(rival->at.x), map_index(rival->at.z));
        }
        /* Towards the middle of the neighbour that is closer to the rival. */
        const int column = map_index(player->at.x), row = map_index(player->at.z);
        int best_column = column, best_row = row;
        unsigned best = bot->steps[row*MAP_SIZE + column];
        for (unsigned i = 0; i < 4; ++i) {
            const int c = column + (i == 0) - (i == 1), r = row + (i == 2) - (i == 3);
            if (map_cell(c, r) != OPEN || bot->steps[r*MAP_SIZE + c] >= best) continue;
            best = bot->steps[r*MAP_SIZE + c];
            best_column = c;
            best_row = r;
        }
        to_x = map_edge(best_column) + SAT_FX16(CELL / 2) - player->at.x;
        to_z = map_edge(best_row) + SAT_FX16(CELL / 2) - player->at.z;
    }
    /* The aim sways, or nobody could win against it. */
    const int sway = sees ? sat_sin16(bot->ticks * 700u) / 90 : 0;
    const int off = (int16_t)(sat_atan2_16(-to_x, -to_z) + sway - player->yaw);
    orders.turn = SAT_CLAMP(off * 80, -SAT_FX16(.8), SAT_FX16(.8));
    const int facing = off < 4000 && off > -4000;
    if (sees) {
        orders.side = bot->ticks & 64 ? SAT_FX16(.6) : -SAT_FX16(.6);
        orders.ahead = distance > SAT_FX16(12) ? SAT_FX16(.7) : 0;
        if (bot->wait) --bot->wait;
        if (!bot->wait && off < STEADY && off > -STEADY) {
            orders.fire = 1;
            bot->wait = AIM_TICKS;
        }
    } else if (facing) {
        orders.ahead = SAT_FX16_ONE;
    }
    return orders;
}
