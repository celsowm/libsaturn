/* Minimal Saturn program that consumes an *installed* LibSaturn package.
 *
 * It only exists to prove the package contract: headers resolve from the
 * install prefix, the runtime links with the installed linker script and the
 * startup objects survive the link. It uses the public umbrella header and
 * nothing from the repository tree. */
#include <saturn/saturn.h>
#include <string.h>
#include <saturn/int_math.h>
#include <saturn/fx_compositor.h>
#include <saturn/profile.h>
#include <saturn/timeline.h>
#include <saturn/water.h>
#include <saturn/water_actor.h>
#include <saturn/water_plane.h>
#include <saturn/water_prepare.h>
#include <saturn/water_regions.h>
#include <saturn/water_sim.h>
#include <saturn/water_view.h>
#include <saturn/water_volume.h>

#if !defined(SATURN_VERSION_STRING) || !defined(SATURN_VERSION_AT_LEAST)
#error "the installed package must provide <saturn/version.h>"
#endif

int main(void) {
    char text[16];
    char *(*volatile copy)(char *, const char *) = strcpy;
    size_t (*volatile length)(const char *) = strlen;
    if (copy(text, "Saturn") != text || length(text) != 6 ||
        memmove(text + 1, text, 7) != text + 1 || strcmp(text, "SSaturn") != 0) {
        for (;;) {}
    }
    sat_pad_state_t pad;
    sat_profile_t profile;
    sat_profile_counter_t counters[1];
    sat_profile_span_t spans[1];
    if (!sat_profile_init(&profile, counters, 1, spans, 1) ||
        !sat_profile_enter(&profile, 0, 1) ||
        !sat_profile_leave(&profile, 0, 3) ||
        !sat_profile_complete(&profile) || counters[0].exclusive != 2) {
        for (;;) {}
    }
    sat_timeline_lane_t lane;
    sat_timeline_span_t lane_spans[1];
    sat_timeline_init(&lane, lane_spans, 1);
    sat_timeline_begin(&lane, 1, 5);
    sat_timeline_end(&lane, 9);
    if (sat_timeline_total(&lane, 1) != 4) {
        for (;;) {}
    }
    volatile int32_t negative_fraction = -4097;
    if (sat_floor_shift_i32(negative_fraction, 12u) != -2 ||
        sat_floor_shift_i64((int64_t)negative_fraction, 12u) != -2) {
        for (;;) {}
    }

    const sat_quad3_t face = {{{0, 0, 0}, {SAT_FX16_ONE, 0, 0},
        {SAT_FX16_ONE, SAT_FX16_ONE, 0}, {0, SAT_FX16_ONE, 0}}};
    sat_water_piece_t pieces[SAT_WATER_SPLIT_PIECES_MAX];
    uint8_t count;
    const sat_water_volume_t water = {.max_x = SAT_FX16_ONE, .max_z = SAT_FX16_ONE,
        .surface = SAT_FX16_ONE / 2};
    sat_water_sample_t sample;
    if (sat_water_split_quad(&face, water.surface, pieces, &count) != SAT_OK ||
        count != 2 || sat_water_volume_sample(&water, face.v, SAT_FX16_ONE, &sample) != SAT_OK ||
        sample.fraction != SAT_FX16_ONE / 2) {
        for (;;) {}
    }
    static sat_fx16_t sim_height[9], sim_velocity[9];
    sat_water_sim_t sim;
    const uint16_t colors[4] = {0, 0x7FFF, 0x7FFF, 0};
    sat_water_shaded_piece_t shaded[SAT_WATER_SPLIT_PIECES_MAX];
    if (sat_water_sim_init(&sim, 3, 256, sim_height, sim_velocity) != SAT_OK ||
        sat_water_sim_bump(&sim, SAT_FX16_ONE, SAT_FX16_ONE, 2 * SAT_FX16_ONE, SAT_FX16_ONE) != SAT_OK ||
        (sat_water_sim_step(&sim), sat_water_sim_volume(&sim)) != SAT_FX16_ONE ||
        sat_water_split_quad_shaded(&face, colors, water.surface, shaded, &count) != SAT_OK ||
        count != 2) {
        for (;;) {}
    }
    /* Big water: regions, the camera-centred plane, level preparation, the
     * actor split and the underwater view, through the installed headers. */
    static sat_water_volume_t region_volume[1];
    static sat_water_regions_t regions;
    region_volume[0] = (sat_water_volume_t){.min_x = -SAT_FX16_ONE, .max_x = SAT_FX16_ONE,
        .min_z = -SAT_FX16_ONE, .max_z = SAT_FX16_ONE, .bottom = -SAT_FX16_ONE, .surface = 0};
    static sat_water_plane_t plane;
    const sat_water_plane_config_t plane_config = {.min_x = -SAT_FX16_ONE, .max_x = SAT_FX16_ONE,
        .min_z = -SAT_FX16_ONE, .max_z = SAT_FX16_ONE, .cell = SAT_FX16_ONE / 4, .cells = 4,
        .rings = 2, .near_color = 0x4210u, .far_color = 0x4210u};
    uint16_t plane_faces;
    static sat_water_view_t water_view;
    const sat_water_view_config_t view_config = {.regions = &regions, .layers = SAT_VDP2_LAYER_SPRITE,
        .tint = {-64, -32, 0}, .fade_frames = 4};
    sat_water_view_state_t view_state;
    const sat_vec3_t eye = {0, -SAT_FX16_ONE / 2, 0};
    if (sat_water_regions_init(&regions, region_volume, 1) != SAT_OK ||
        sat_water_plane_build(&plane, &plane_config, 0, 0) != SAT_OK ||
        sat_water_plane_face_count(&plane, &plane_faces) != SAT_OK || plane_faces == 0 ||
        sat_water_view_init(&water_view, &view_config) != SAT_OK ||
        sat_water_view_update(&water_view, &eye, &view_state) != SAT_OK || !view_state.underwater ||
        sat_water_view_passes(1).above >= sat_water_view_passes(1).below) {
        for (;;) {}
    }
    static sat_fx_compositor_t fx;
    if (sat_fx_compositor_reserve(&fx) != SAT_ERR_NOT_INITIALIZED) {
        for (;;) {}
    }

    if (sat_app_init_default() != SAT_OK) {
        for (;;) {
        }
    }
    volatile uint8_t cache_control = sat_sh2_cache_control();
    (void)cache_control;
    for (;;) {
        if (sat_app_frame_begin(SAT_COLOR_BLUE, SAT_COLOR_BLACK, &pad) != SAT_OK) {
            continue;
        }
        (void)sat_app_frame_end();
    }
}
