/* dino_demo - interactive animated T-Rex tech demo.
 *
 * Shows the compiled animated model generated from
 * examples/dino_demo/assets/ (*.glb) through the generic
 * tools/import_model.py --target saturn pipeline:
 *
 *   GLB skin + animation -> host skinning -> baked pose frames
 *     + triangle pairs merged into quads + baked/dedup face textures ->
 *     generated C/H -> upload once -> per-frame pose decode (Slave SH-2)
 *     -> sat_scene_t textured path -> VDP1 distorted sprites.
 *
 * Bounds from the baked poses supply orbit/clip limits; the initial camera
 * is calibrated to the original PS1 Dino's framing. Textures are uploaded
 * once at startup, and every frame only advances animation time,
 * decodes one pose into caller-owned vertices, orbits the camera, and
 * submits the mesh with backface culling + painter sorting.
 *
 * Both SH-2s share the frame. The face list is split in two halves over the
 * same vertices: the Slave prepares one (projection, culling, painter keys)
 * while the Master prepares the other, and the Master merges both into one
 * painter queue. While the Master then sorts and emits, the Slave decodes
 * the next pose into the second pose buffer. Faces whose baked texture is a
 * single colour (teeth and claws) draw as plain polygons: same look, no
 * texture fetch.
 *
 * It runs 640x448 hi-res: VDP1 writes 8-bit palette codes, the model's
 * lookup tables hold codes of one shared palette, and a solid face's
 * "colour" is its palette code.
 *
 * Controls (held state for smooth motion, presses for toggles):
 *   L / R      orbit yaw around the model
 *   UP/DOWN    orbit pitch (clamped)
 *   X / Y      zoom in / zoom out
 *   LEFT/RIGHT select reconstructed walk/roar
 *   A          pause/resume animation
 *   B          reset yaw, pitch, zoom and animation
 *   C          toggle automatic slow orbit
 *   Z          toggle the red light
 *   START      toggle the expanded help overlay
 *
 * The red light (a PS1-style alarm light sweeping over the body) is done by
 * the VDP2, since hi-res VDP1 pixels are palette codes and cannot be Gouraud
 * shaded: the line colour screen holds one red per line (a soft band that
 * moves every frame), is inserted under the sprite layer only (so the
 * background stays black), and sprite colour calculation in add mode adds it
 * to the model. Hi-res mixes palette images only in CRAM mode 0, so the demo
 * selects it (its four banks are enough).
 * examples/vdp2_hires_light is the same technique on its own.
 */
#include <stdint.h>

#include "saturn/anim3d.h"
#include "saturn/app.h"
#include "saturn/asset.h"
#include "saturn/sh2.h"
#include "saturn/audio.h"
#include "saturn/music.h"
#include "saturn/cd_block.h"
#include "saturn/cd_mount.h"
#include "saturn/cdfs.h"
#include "saturn/disc_stream.h"
#include "saturn/color.h"
#include "saturn/font.h"
#include "saturn/fmt.h"
#include "saturn/input.h"
#include "saturn/loader.h"
#include "saturn/math3d.h"
#include "saturn/orbit_camera3d.h"
#include "saturn/mesh3d.h"
#include "saturn/parallel.h"
#include "saturn/model3d.h"
#include "saturn/render3d.h"
#include "saturn/scene.h"
#include "saturn/sound_driver.h"
#include "saturn/vdp1.h"
#include "saturn/vdp2.h"
#include "saturn/vdp2_compose.h"   /* sat_vdp2_cram_mode_set */
#include "saturn/vdp2_layers.h"
#include "example_util.h"

#ifndef DINO_FRAME_ON_SUBMIT
#define DINO_FRAME_ON_SUBMIT 0
#endif

#ifndef DINO_LOADING_SCREEN
#define DINO_LOADING_SCREEN 1
#endif

#ifndef DINO_MUSIC_68K
#define DINO_MUSIC_68K 0
#endif
#ifndef DINO_MUSIC_CDDA
#define DINO_MUSIC_CDDA 0
#endif
#ifndef DINO_HIGH_MATERIAL_PROGRAMS
#define DINO_HIGH_MATERIAL_PROGRAMS 1
#endif
#ifndef DINO_HIGH_TEXTURE_DESCRIPTORS
#define DINO_HIGH_TEXTURE_DESCRIPTORS 0
#endif
#if DINO_PROFILE_HUD && !DINO_PIPELINE_METRICS
#error "DINO_PROFILE_HUD requires DINO_PIPELINE_METRICS=1"
#endif

#if DINO_MUSIC_CDDA
#include "saturn/cdda.h"
#elif !DINO_MUSIC_68K
#include "dino_demo/audio_bone_and_plastic.h"
#else
#include "music_68k.h"
#endif
#include "dino_demo/trex_model.h"

/* 640x448 double-density interlace, with an indexed 8-bit VDP1 framebuffer.
 * HUD axes double; the model projection is calibrated to the PS1 display. */
#define SCREEN_W 640
#define DISPLAY_ASPECT_W 320
#define HUD_X(x) ((x) * SCREEN_W / DISPLAY_ASPECT_W)
#define SCREEN_H 448
#define MODEL_START_YAW_DEG 0

/* Original Dino's default view, observed with view_position=(0,0,-40000).
 * GTE H=1000, X/Z scale=4098/4096, Y scale=1/2, translation Z=42019.
 * These Q16 FOV/aspect values calibrate the shared fixed-point perspective
 * to Pxx=3.125 and Pyy~=4.164633 at the same 4:3 display aspect. The target
 * is the original TMD origin expressed in the unchanged source GLB basis. */
#define PS1_CAMERA_FOV_Y ((sat_fx16_t)1757444)
#define PS1_CAMERA_ASPECT ((sat_fx16_t)87340)
#define PS1_CAMERA_DISTANCE ((sat_fx16_t)688103)
#define PS1_CAMERA_TARGET_Y ((sat_fx16_t)120521)
#define PS1_CAMERA_TARGET_Z ((sat_fx16_t)103396)

/* Default/B-reset distance as a percentage of the calibrated PS1 distance.
 * Closer than the measured endpoint so the model fills more of the screen. */
#ifndef DINO_DEFAULT_ZOOM_PERCENT
#define DINO_DEFAULT_ZOOM_PERCENT 75
#endif
_Static_assert(DINO_DEFAULT_ZOOM_PERCENT >= 40 && DINO_DEFAULT_ZOOM_PERCENT <= 200,
    "Default zoom must be within 40..200 percent of the PS1 distance");

#ifndef DINO_WALK_SPEED_PERCENT
#define DINO_WALK_SPEED_PERCENT 140
#endif
_Static_assert(DINO_WALK_SPEED_PERCENT > 0 && DINO_WALK_SPEED_PERCENT <= 400,
    "Walk playback speed must be within 1..400 percent");

#define FONT_PALETTE 0u

#define MODEL_VERTEX_CAP TREX_VERTEX_COUNT
#define MODEL_FACE_CAP TREX_FACE_COUNT
#define MODEL_TEXTURE_CAP TREX_TEXTURE_COUNT
enum { DINO_CLIP_WALK = 0, DINO_CLIP_ROAR = 1 };
_Static_assert(TREX_ANIMATION_COUNT == 2u, "Expected Walk,Roar clips");

/* Frame scratch and upload handles are writable, zero-initialized data.
 * The large face records live in WRAM-L so the baked model tables and
 * program fit in WRAM-H. Keep the pose buffers and Master projection in
 * High RAM. Sort scratch and Slave projection are always in Low RAM, so
 * either descriptor/program bank can be placed in High independently. */
#define DINO_WRAM_L __attribute__((section(".wram_l")))
#if DINO_HIGH_MATERIAL_PROGRAMS
#define DINO_PROGRAM_RAM
#else
#define DINO_PROGRAM_RAM DINO_WRAM_L
#endif
#if DINO_HIGH_TEXTURE_DESCRIPTORS
#define DINO_TEXTURE_RAM
#else
#define DINO_TEXTURE_RAM DINO_WRAM_L
#endif

/* Faces [0, MASTER_FACES) are prepared on the Master, the rest on the Slave. */
#define MASTER_FACES (MODEL_FACE_CAP * 3u / 5u)
#define SLAVE_FACES (MODEL_FACE_CAP - MASTER_FACES)

static sat_ascii_font_t g_font DINO_WRAM_L;
static sat_scene3d_instance_t g_instance DINO_WRAM_L;
static sat_mat4_t g_dino_world DINO_WRAM_L;
static uint32_t g_intro_start DINO_WRAM_L;
static uint32_t g_intro_active DINO_WRAM_L;
static uint32_t g_intro_gain DINO_WRAM_L;

/* Two pose buffers: the Master draws one while the Slave decodes the next. */
static sat_vec3_t g_pose[2][MODEL_VERTEX_CAP];
static uint16_t g_mesh_indices[MODEL_FACE_CAP * 4u] DINO_WRAM_L;
static sat_mesh_t g_mesh DINO_WRAM_L;
static sat_vdp1_texture_t g_model_textures[MODEL_TEXTURE_CAP] DINO_TEXTURE_RAM;
static sat_projected_vertex_t g_mesh_screen[MODEL_VERTEX_CAP];
static sat_scene3d_face_t g_scene_faces[MODEL_FACE_CAP] DINO_WRAM_L;
#if DINO_PROJECTED_FACE_QUEUE
static sat_scene3d_projected_face_t g_projected_faces[MODEL_FACE_CAP] DINO_WRAM_L;
#endif
/* Common placement across all four material/texture bank experiments.
 * This releases 6 bytes per face without changing any capacities. */
static uint32_t g_scene_keys[MODEL_FACE_CAP] DINO_WRAM_L;
static uint16_t g_scene_order[MODEL_FACE_CAP] DINO_WRAM_L;
/* The two halves: mesh views over the shared index table, each with the
 * window of vertices its faces use. The importer orders faces along the
 * body and vertices by first use, so the windows barely overlap and each
 * CPU projects about half the pose. */
static sat_mesh_t g_half_mesh[2] DINO_WRAM_L;
static sat_scene3d_instance_t g_half[2] DINO_WRAM_L;
static sat_scene3d_instance_binding_t g_half_binding[2] DINO_WRAM_L;
static uint16_t g_half_first[2] DINO_WRAM_L;
/* Slave half: its own projection scratch and prepared-face storage, merged
 * into g_scene after the task completes. */
static sat_projected_vertex_t g_slave_screen[MODEL_VERTEX_CAP] DINO_WRAM_L;
static sat_vec3_t g_master_world[MODEL_VERTEX_CAP] DINO_WRAM_L;
static sat_vec3_t g_slave_world[MODEL_VERTEX_CAP] DINO_WRAM_L;
static sat_scene3d_face_t g_slave_faces[SLAVE_FACES] DINO_WRAM_L;
static uint32_t g_slave_keys[SLAVE_FACES] DINO_WRAM_L;
static sat_scene3d_prepare_item_t g_slave_item DINO_WRAM_L;
static sat_scene3d_material_programs_t g_material_programs DINO_WRAM_L;
static sat_scene3d_material_program_t g_material_program_storage[MODEL_TEXTURE_CAP] DINO_PROGRAM_RAM;
static sat_scene3d_source_plan_t g_slave_sources DINO_WRAM_L;
static sat_scene3d_source_range_t g_slave_source_ranges[MODEL_TEXTURE_CAP + 5u] DINO_WRAM_L;
static sat_scene3d_prepare_batch_t g_slave_batch DINO_WRAM_L;
static sat_parallel_handle_t g_slave_handle DINO_WRAM_L;
static sat_scene_t g_scene DINO_WRAM_L;
static sat_scene3d_material_t g_scene_materials[MODEL_TEXTURE_CAP] DINO_WRAM_L;
static sat_orbit_camera3d_t g_orbit DINO_WRAM_L;
static int g_show_hud DINO_WRAM_L;
static int g_draw_overflow DINO_WRAM_L;
static uint32_t g_tick DINO_WRAM_L;

static sat_anim_state_t g_anim DINO_WRAM_L;
/* The decode job reads its own copy of the state, so advancing g_anim never
 * races the Slave. */
static sat_anim_state_t g_job_state DINO_WRAM_L;
static sat_anim_decode_job_t g_job DINO_WRAM_L;
static sat_parallel_handle_t g_job_handle DINO_WRAM_L;
static int g_job_pending DINO_WRAM_L;
static uint8_t g_pose_read DINO_WRAM_L;
static uint16_t g_render_faces DINO_WRAM_L;
static uint16_t g_vdp1_commands DINO_WRAM_L;
#if !DINO_MUSIC_CDDA
static uint32_t g_music_underruns DINO_WRAM_L;
static uint32_t g_music_events DINO_WRAM_L;
static uint32_t g_music_loops DINO_WRAM_L;
#endif

static sat_cd_block_t g_cd_block;
static sat_cd_device_t g_cd_device;
static sat_cdfs_volume_t g_cd_volume;
#if !DINO_MUSIC_68K && !DINO_MUSIC_CDDA
static sat_cdfs_file_source_t g_music_source;
static sat_cdfs_source_desc_t g_music_source_desc;
static sat_asset_desc_t g_music_asset_desc;
static sat_asset_t g_music_asset;
static sat_music_t g_music;
static sat_disc_stream_t g_music_disc;   /* the scheduler reads the music track from the disc */
static uint8_t g_music_workspace[SAT_MUSIC_WORKSPACE_BYTES(16384u,2u)] __attribute__((section(".wram_l"),aligned(4)));
#endif
static sat_result_t g_music_error;
static int g_music_ready;

/* Runtime counters and completed-frame count for automated panic triage. */
#define DINO_DIAGNOSTICS_MAGIC SAT_FOURCC('D','I','N','1')
volatile struct {
    uint32_t magic,frames,pose_submitted,pose_completed,pose_fallbacks;
    uint32_t geometry_submitted,geometry_merged,draw_overflow,music_error;
    uint32_t slave_tasks,master_tasks,failed_tasks;
} g_dino_diagnostics;

#if DINO_PIPELINE_METRICS
#include "saturn/time.h"
#include "src/graphics/3d/scene/test_metrics.h"
#define DINO_PROFILE_ROWS 64u
typedef struct dino_pipeline_sample {
    uint32_t serial, field, collect, publish, master_geometry, join, merge;
    uint32_t flush, painter, emit, present, work, master_ccr, master_tcr;
    uint32_t worker_valid, join_response;
    sat_scene3d_worker_profile_t worker;
} dino_pipeline_sample_t;
_Static_assert(sizeof(dino_pipeline_sample_t) == 88, "Dino phase telemetry ABI");
volatile struct {
    uint32_t magic, version, frequency, count;
    dino_pipeline_sample_t samples[DINO_PROFILE_ROWS];
} g_dino_pipeline;
static dino_pipeline_sample_t g_pipeline_sample;
static uint32_t pipeline_now(void) { return (uint32_t)sat_time_ticks(); }
#define PIPELINE_BEGIN(name) uint32_t name = pipeline_now()
#define PIPELINE_END(field, name) g_pipeline_sample.field = pipeline_now()-(name)
#else
#define PIPELINE_BEGIN(name)
#define PIPELINE_END(field, name)
#endif

#define PARALLEL_TIMEOUT 60000u

static void note(sat_result_t st) {
    if (st != SAT_OK && st != SAT_ERR_UNSUPPORTED) {
        g_draw_overflow = 1;
    }
}

static sat_result_t service_audio_during_cd(void *context) {
    (void)context;
    return sat_audio_update();
}

#define LOADING_TOTAL 100u
#define LOADING_CODE_FILL 1u   /* white */
#define LOADING_CODE_TRACK 2u  /* dark blue */

#if DINO_LOADING_SCREEN
static sat_loading_screen_t g_loading;
static uint8_t g_loading_bank;
#endif

static void draw_credit(void *context);

/* Hi-res VDP1 draws palette codes, not RGB, so the stock bar is told which
 * codes to use: the CRAM bank after the model's holds white and a track blue,
 * and the sprite palette points at it until the model's own bank takes over. */
static void loading_begin(void) {
#if DINO_LOADING_SCREEN
    const uint16_t palette[3] = {
        SAT_COLOR_BLACK, SAT_COLOR_WHITE,
        (uint16_t)(0x8000u | (10u << 10) | (2u << 5) | 2u)
    };

    g_loading_bank = (uint8_t)(trex_asset.palette_base + trex_asset.palette_count);
    SAT_PANIC_IF_ERROR(sat_vdp2_palette_upload(
        palette, 3u, (uint16_t)(g_loading_bank * 256u)));
    SAT_PANIC_IF_ERROR(sat_vdp2_sprite_palette_bank_set(g_loading_bank));
    sat_loading_screen_default(&g_loading);
    g_loading.frame = LOADING_CODE_FILL;
    g_loading.fill = LOADING_CODE_FILL;
    g_loading.track = LOADING_CODE_TRACK;
    g_loading.width = 400u;
    g_loading.x = (int16_t)((SCREEN_W - g_loading.width) / 2);
    g_loading.decorate = draw_credit;
    SAT_PANIC_IF_ERROR(sat_wait_vblank());
#endif
}

static void loading_step(uint32_t done) {
#if DINO_LOADING_SCREEN
    /* VDP2 latches the sprite palette bank per frame. */
    (void)sat_vdp2_layers_commit();
    sat_loading_screen_progress(&g_loading, done, LOADING_TOTAL);
#else
    (void)done;
#endif
}

#if DINO_MUSIC_68K && !DINO_MUSIC_CDDA
/* The sample files take most of the load (CD reads): 40..95 of the bar. */
static void music_progress(void* context, uint32_t done, uint32_t total) {
    (void)context;
    loading_step(40u + 55u * done / total);
}
#endif

static sat_result_t init_music(void) {
    sat_result_t st = sat_audio_init();

    if (st != SAT_OK) return st;
    st = sat_cd_mount_default(
        &g_cd_block, service_audio_during_cd, 0, &g_cd_device, 0u, &g_cd_volume);
    if (st != SAT_OK) return st;

#if DINO_MUSIC_CDDA
    /* The mixed-mode disc holds the complete reference soundtrack on track 2. */
    sat_cd_toc_t toc;
    uint32_t music_start, music_length;
    st = sat_cd_read_toc(&g_cd_block, &toc);
    if (st != SAT_OK) return st;
    if (toc.last_track != 2u) return SAT_ERR_INVALID_ARG;
    st = sat_cd_toc_audio_track(&toc, 2u, &music_start, &music_length);
    if (st != SAT_OK) return st;
    st = sat_cdda_play(&g_cd_block, music_start, music_length);
    if (st != SAT_OK) return st;
    /* Full level; no PCM voices are active. */
    sat_cdda_set_level(SAT_CDDA_LEVEL_MAX);
    g_music_ready = 1;
    return SAT_OK;
#elif DINO_MUSIC_68K
    st = dino_music_68k_start(&g_cd_volume, music_progress, 0);
    if (st != SAT_OK) return st;
    g_music_ready = 1;
    return SAT_OK;
#else

    g_music_source_desc = (sat_cdfs_source_desc_t){
        "audio/bone_and_plastic.adpcm",
        "disc/audio/bone_and_plastic.adpcm",
        SAT_AUDIO_BONE_AND_PLASTIC_BYTES
    };
    st = sat_cdfs_register_source_manifest(
        &g_cd_volume, &g_music_source_desc, 1u, &g_music_source);
    if (st != SAT_OK) return st;

    g_music_asset_desc = (sat_asset_desc_t){0};
    g_music_asset_desc.logical_path = "music/bone-and-plastic";
    g_music_asset_desc.source_path = "disc/audio/bone_and_plastic.adpcm";
    g_music_asset_desc.size = g_music_source.file.size;
    g_music_asset_desc.sample_rate = SAT_AUDIO_BONE_AND_PLASTIC_SAMPLE_RATE;
    g_music_asset_desc.sample_count = SAT_AUDIO_BONE_AND_PLASTIC_SAMPLE_COUNT;
    g_music_asset_desc.channels = SAT_AUDIO_BONE_AND_PLASTIC_CHANNELS;
    g_music_asset_desc.format = SAT_AUDIO_BONE_AND_PLASTIC_FORMAT;
    g_music_asset_desc.kind = SAT_ASSET_STREAM;
    st = sat_asset_register(&g_music_asset_desc, &g_music_asset);
    if (st != SAT_OK) return st;

    st = sat_disc_stream_init(&g_music_disc, &g_cd_block);
    if (st != SAT_OK) return st;
    st = sat_music_open(&g_music, &(sat_music_desc_t){g_music_asset_desc.logical_path, &g_music_disc, g_music_workspace, sizeof(g_music_workspace), 16384u});
    if (st != SAT_OK) return st;
    st = sat_music_play(g_music);
    if (st != SAT_OK) return st;
    g_music_ready = 1;
    return SAT_OK;
#endif
}

static void update_music(void) {
#if !DINO_MUSIC_CDDA
    sat_result_t st;
#endif
#if DINO_MUSIC_CDDA
    if (!g_music_ready || g_music_error != SAT_OK) return;
    g_music_error = sat_cd_check_periodic();
#elif DINO_MUSIC_68K
    sat_sound_driver_info_t info;
    if (!g_music_ready || g_music_error != SAT_OK) return;
    st = sat_sound_driver_info(&info);
    if (st == SAT_OK && info.score_running == 0u) st = SAT_ERR_IO;
    if (st == SAT_OK) {
        g_music_events = info.score_executed;
        g_music_loops = info.score_loops;
    } else {
        g_music_error = st;
    }
#else
    sat_audio_stream_stats_t stats;

    if (!g_music_ready || g_music_error != SAT_OK) return;
    st = sat_music_update(g_music);
    if (st == SAT_OK) st = sat_audio_update();
    if (st == SAT_OK) st = sat_music_stats(g_music, &stats);
    if (st == SAT_OK) g_music_underruns = stats.underrun_count;
    if (st == SAT_OK && g_cd_block.progress_error_count != 0u) {
        st = g_cd_block.progress_last_error;
    }
    if (st != SAT_OK) g_music_error = st;
#endif
}

static void update_render_stats(void) {
    sat_scene_stats_t stats;

    if (sat_scene_stats(&g_scene, &stats) == SAT_OK) {
        g_render_faces = stats.flushed_faces;
        g_vdp1_commands = stats.world_commands;
    }
}

/* Display time since the previous call, in 16.16 seconds. Counting real
 * display frames (sat_field_count) rather than loop iterations keeps the
 * walk at its authored speed when a frame takes more than one VBlank to
 * build; (n*65536)/rate on the running total keeps NTSC and PAL drift-free
 * instead of accumulating a truncated constant's bias. */
static sat_fx16_t vblank_dt(void) {
    const uint32_t rate = sat_video_refresh_hz();
    uint32_t n = sat_field_count();
    uint64_t now = (uint64_t)n * 65536u / rate;
    uint64_t prev = (uint64_t)g_tick * 65536u / rate;
    g_tick = n;
    return (sat_fx16_t)(now - prev);
}

/* Bounds over every frame of every clip, straight from the pose encoding
 * (each decoded axis lies within bias +/- scale). The bind pose is no
 * substitute: a rig's rest frame can differ from its animated frame -- this
 * asset's bind pose lies along -Z while every walk frame stands along +Y --
 * and framing the bind bounds aims the camera beside the model. */
static void anim_bounds(const sat_animated_model_asset_t *asset,
                        sat_vec3_t *mn, sat_vec3_t *mx) {
    uint16_t c;

    for (c = 0; c < asset->animation_count; ++c) {
        const sat_anim_position_encoding_t *e = &asset->animations[c].encoding;
        sat_vec3_t lo;
        sat_vec3_t hi;

        lo.x = e->bias_x - sat_fx16_abs(e->scale_x);
        lo.y = e->bias_y - sat_fx16_abs(e->scale_y);
        lo.z = e->bias_z - sat_fx16_abs(e->scale_z);
        hi.x = e->bias_x + sat_fx16_abs(e->scale_x);
        hi.y = e->bias_y + sat_fx16_abs(e->scale_y);
        hi.z = e->bias_z + sat_fx16_abs(e->scale_z);
        if (c == 0 || lo.x < mn->x) { mn->x = lo.x; }
        if (c == 0 || lo.y < mn->y) { mn->y = lo.y; }
        if (c == 0 || lo.z < mn->z) { mn->z = lo.z; }
        if (c == 0 || hi.x > mx->x) { mx->x = hi.x; }
        if (c == 0 || hi.y > mx->y) { mx->y = hi.y; }
        if (c == 0 || hi.z > mx->z) { mx->z = hi.z; }
    }
}

/* Game-specific HUD and animator semantics stay outside camera math. */
static void update_camera_from_inputs(const sat_pad_state_t* pad) {
    sat_pad_state_t camera_pad = *pad;
    /* Adapt the shared viewer controls for the Saturn pad layout requested
     * here: shoulder buttons orbit, X/Y zoom. Keep D-pad pitch and C toggle. */
    camera_pad.held &= (uint16_t)~(SAT_PAD_LEFT | SAT_PAD_RIGHT |
                                   SAT_PAD_L | SAT_PAD_R);
    if ((pad->held & SAT_PAD_L) != 0u) camera_pad.held |= SAT_PAD_LEFT;
    if ((pad->held & SAT_PAD_R) != 0u) camera_pad.held |= SAT_PAD_RIGHT;
    if ((pad->held & SAT_PAD_X) != 0u) camera_pad.held |= SAT_PAD_R;
    if ((pad->held & SAT_PAD_Y) != 0u) camera_pad.held |= SAT_PAD_L;
    sat_example_must(sat_orbit_camera3d_apply_pad(&g_orbit,&camera_pad,SAT_PAD_C));
    if((pad->pressed&SAT_PAD_START)!=0u)
        g_show_hud=!g_show_hud;
    if((pad->pressed&SAT_PAD_B)!=0u) {
        g_orbit.yaw_deg = MODEL_START_YAW_DEG;
        g_orbit.pitch_deg = 0;
        note(sat_orbit_camera3d_update(&g_orbit));
        note(sat_anim_set_clip(&g_anim, &trex_anim_asset, DINO_CLIP_WALK));
        sat_anim_set_paused(&g_anim,0);
    }
}
static void update_animation_from_inputs(const sat_pad_state_t *pad) {
    if ((pad->pressed & SAT_PAD_A) != 0u) {
        sat_anim_set_paused(&g_anim, !sat_anim_is_paused(&g_anim));
    }
    if ((pad->pressed & SAT_PAD_RIGHT) != 0u) {
        note(sat_anim_set_clip(&g_anim, &trex_anim_asset, DINO_CLIP_ROAR));
    }
    if ((pad->pressed & SAT_PAD_LEFT) != 0u) {
        note(sat_anim_set_clip(&g_anim, &trex_anim_asset, DINO_CLIP_WALK));
    }
    sat_fx16_t dt = vblank_dt();
    if (g_anim.clip == DINO_CLIP_WALK) {
        dt = (sat_fx16_t)(((int64_t)dt * DINO_WALK_SPEED_PERCENT) / 100);
    } else {
        /* The reconstructed roar returns to its starting pose, so the
         * importer may classify it as a loop. Play it once and hold. */
        const sat_fx16_t end = sat_anim_clip_duration(
            &trex_anim_asset, DINO_CLIP_ROAR) - 1;
        const sat_fx16_t remaining = end > g_anim.time ? end - g_anim.time : 0;
        if (dt > remaining) dt = remaining;
    }
    note(sat_anim_advance(&g_anim, &trex_anim_asset, dt));
}

/* Waits for a Slave task and reports whether it completed. A task still
 * running after the timeout is stopped before its buffers are reused. */
static sat_result_t finish_task(sat_parallel_handle_t handle) {
    sat_result_t st = sat_parallel_wait(handle, PARALLEL_TIMEOUT);
    if (st == SAT_OK) {
        st = sat_parallel_result(handle, NULL);
    }
    if (sat_parallel_state(handle) == SAT_PARALLEL_RUNNING) {
        (void)sat_parallel_abort(handle, PARALLEL_TIMEOUT);
        st = SAT_ERR_TIMEOUT;
    }
    return st;
}

/* Pose for this frame: the Slave decoded it while the previous frame was
 * being emitted. Falls back to a Master decode whenever the Slave path is
 * unavailable, so the demo never stalls. */
static void collect_pose(void) {
    sat_result_t st = SAT_ERR_UNSUPPORTED;

    if (g_job_pending) {
        st = finish_task(g_job_handle);
        (void)sat_parallel_release(g_job_handle);
        g_job_pending = 0;
    }
    if (st == SAT_OK) {
        ++g_dino_diagnostics.pose_completed;
        g_pose_read = (uint8_t)(g_pose_read ^ 1u);
    } else {
        ++g_dino_diagnostics.pose_fallbacks;
        note(sat_anim_decode(&trex_anim_asset, &g_anim,
            g_pose[g_pose_read], MODEL_VERTEX_CAP));
    }
    g_mesh.vertices = g_pose[g_pose_read];
    g_half_mesh[0].vertices = &g_pose[g_pose_read][g_half_first[0]];
    g_half_mesh[1].vertices = &g_pose[g_pose_read][g_half_first[1]];
}

/* Queue the next frame's pose on the Slave, into the buffer not drawn. */
static void request_pose(void) {
    g_job_state = g_anim;
    g_job.asset = &trex_anim_asset;
    g_job.state = &g_job_state;
    g_job.output = g_pose[g_pose_read ^ 1u];
    g_job.vertex_cap = MODEL_VERTEX_CAP;
    g_job_pending = sat_anim_decode_async(&g_job, &g_job_handle) == SAT_OK;
    if (g_job_pending) ++g_dino_diagnostics.pose_submitted;
}

/* Narrows a half's mesh view to the vertices its faces use, rebasing its
 * slice of the index table onto that window. */
static uint16_t bind_vertex_window(sat_mesh_t *half) {
    uint16_t lo = 0xFFFFu;
    uint16_t hi = 0u;
    uint32_t i;

    for (i = 0u; i < (uint32_t)half->face_count * 4u; ++i) {
        if (half->indices[i] < lo) lo = half->indices[i];
        if (half->indices[i] > hi) hi = half->indices[i];
    }
    for (i = 0u; i < (uint32_t)half->face_count * 4u; ++i) {
        half->indices[i] = (uint16_t)(half->indices[i] - lo);
    }
    half->vertex_count = (uint16_t)(hi - lo + 1u);
    half->vertex_cap = half->vertex_count;
    return lo;
}

/* Prepare both face halves, the Slave's concurrently with the Master's.
 * Whatever the Slave cannot do, the Master does, so a frame is never short
 * of faces. */
static void submit_model(void) {
    PIPELINE_BEGIN(publish_start);
    int slave_pending =
        sat_scene_prepare_batch_async(&g_scene, &g_slave_batch, &g_slave_handle) == SAT_OK;
    PIPELINE_END(publish, publish_start);
    int slave_done = 0;
    PIPELINE_BEGIN(master_start);
    if (slave_pending) ++g_dino_diagnostics.geometry_submitted;

    note(sat_scene_submit_instance(&g_scene, &g_half[0],
        SAT_SCENE3D_SLOT_INHERIT, g_mesh_screen, g_master_world));
    PIPELINE_END(master_geometry, master_start);
    if (slave_pending) {
#if DINO_PIPELINE_METRICS
        sat_parallel_stats_t before_join = {0}, after_join = {0};
        (void)sat_parallel_stats(&before_join);
#endif
        PIPELINE_BEGIN(join_start);
        const sat_result_t finished = finish_task(g_slave_handle);
        PIPELINE_END(join, join_start);
#if DINO_PIPELINE_METRICS
        (void)sat_parallel_stats(&after_join);
        g_pipeline_sample.join_response = after_join.master_wait_ticks-before_join.master_wait_ticks;
#endif
        if (finished == SAT_OK) {
#if DINO_PIPELINE_METRICS
            sat_scene3d_test_worker_profile(&g_pipeline_sample.worker);
            g_pipeline_sample.worker_valid = 1u;
#endif
            PIPELINE_BEGIN(merge_start);
            const sat_result_t merged = sat_scene_merge_prepared_batch(
                &g_scene, &g_slave_batch, g_slave_handle);
            PIPELINE_END(merge, merge_start);
            note(merged);
            slave_done = 1;
            if (merged == SAT_OK) ++g_dino_diagnostics.geometry_merged;
        }
        (void)sat_scene_prepare_batch_release(&g_scene, &g_slave_batch, g_slave_handle);
    }
    if (!slave_done) {
        note(sat_scene_submit_instance(&g_scene, &g_half[1],
            SAT_SCENE3D_SLOT_INHERIT, g_slave_screen, g_slave_world));
    }
}

/* The RGB color of a baked texture that is a single color, or 0 when it has
 * detail worth a texture fetch. Code 0 is the transparent texel code, so it
 * never counts as a color. */
static uint16_t solid_texture_color(const sat_model_texture_asset_t *t) {
    const int lut4 = (t->flags & SAT_MODEL_TEXTURE_LUT4) != 0u;
    const uint32_t bytes = lut4 ? t->pixel_count / 2u : t->pixel_count;
    const uint8_t first = t->pixels[0];
    uint32_t i;

    for (i = 1u; i < bytes; ++i) {
        if (t->pixels[i] != first) {
            return 0u;
        }
    }
    if (lut4) {
        const uint8_t code = (uint8_t)(first & 0x0Fu);
        if ((first >> 4) != code || code == 0u) {
            return 0u;
        }
        return trex_asset.luts_rgb555[(uint32_t)t->palette_slot * 16u + code];
    }
    return first != 0u ? trex_asset.palettes_rgb555[first] : 0u;
}

/* Double both glyph axes (16x16) for the 640x448 interlaced picture. */
static void init_font(void) {
    uint16_t palette[256] = {0};
    uint16_t glyph;

    palette[0] = SAT_COLOR_BLACK;
    palette[1] = SAT_COLOR_WHITE;
    for (glyph = 0u; glyph < SAT_ASCII_FONT_GLYPH_COUNT; ++glyph) {
        uint8_t tall[16u * 16u] = {0};

        sat_example_must(sat_font_pack_8x8_glyph_indexed8(tall, 16u, 16u, 0u, 0u,
            sat_font_ascii_8x8_rows((char)(glyph + 32u)), 2u));
        sat_example_must(sat_tex_upload_indexed8(&g_font.glyphs[glyph], tall,
            16u, 16u, palette, FONT_PALETTE));
    }
}

static void draw_text(const char *text, int x, int y) {
    sat_result_t st = sat_ascii_font_draw_text_screen_indexed8(
        &g_font, text, HUD_X(x), y * 2, HUD_X(8), 0, 0);
    (void)st;
}

/* Bottom-of-screen credit, on the loading screen and in the demo itself. */
static void draw_credit(void *context) {
    (void)context;
    draw_text("DINO ASSET (C) SONY / SCE", 64, 198);
    draw_text("made using celsowm/libsaturn", 48, 210);
}

static void draw_hud(void) {
    char line[SAT_FMT_U32_MAX + 16u];
    const int offset = g_show_hud ? 20 : 0;

#if DINO_PROFILE_HUD
    enum { PROFILE_X=176, PROFILE_FRAME_Y=14, PROFILE_FLUSH_Y=24, PROFILE_WORK_Y=34 };
    dino_pipeline_sample_t completed={0};
    if(g_dino_pipeline.count)
        completed=g_dino_pipeline.samples[(g_dino_pipeline.count-1u)%DINO_PROFILE_ROWS];
    if(sat_fmt_label_u32("FRAME ",g_dino_diagnostics.frames+1u,line,sizeof(line),0)==SAT_OK)
        draw_text(line,PROFILE_X,PROFILE_FRAME_Y+offset);
    if(sat_fmt_label_u32("FLUSH ",completed.flush,line,sizeof(line),0)==SAT_OK)
        draw_text(line,PROFILE_X,PROFILE_FLUSH_Y+offset);
    if(sat_fmt_label_u32("WORK ",completed.work,line,sizeof(line),0)==SAT_OK)
        draw_text(line,PROFILE_X,PROFILE_WORK_Y+offset);
#endif

    draw_credit(0);
#if DINO_SHOWCASE_HUD
    return;
#endif
    if (g_show_hud) {
        draw_text("LEFT WALK RIGHT ROAR L/R ROT", 4, 4);
        draw_text("A PAUSE B INTRO C AUTO Z LIGHT", 4, 14);
    } else {
        draw_text("START HELP", 236, 4);
    }
    if (sat_fmt_label_u32("FACES ", g_render_faces,
                          line, sizeof(line), 0) == SAT_OK) {
        draw_text(line, 4, 4 + offset);
    }
    if (sat_fmt_label_u32("WORLD CMD ", g_vdp1_commands,
                          line, sizeof(line), 0) == SAT_OK) {
        draw_text(line, 4, 14 + offset);
    }
#if DINO_MUSIC_CDDA
    draw_text("CD-DA DEMO 1", 4, 24 + offset);
#elif DINO_MUSIC_68K
    if (sat_fmt_label_u32("68K EVENTS ", g_music_events,
                          line, sizeof(line), 0) == SAT_OK) {
        draw_text(line, 4, 24 + offset);
    }
    if (sat_fmt_label_u32("68K LOOPS ", g_music_loops,
                          line, sizeof(line), 0) == SAT_OK) {
        draw_text(line, 4, 34 + offset);
    }
#else
    if (sat_fmt_label_u32("AUDIO UNDERRUNS ", g_music_underruns,
                          line, sizeof(line), 0) == SAT_OK) {
        draw_text(line, 4, 24 + offset);
    }
#endif
    {
        /* Lists that missed their VBlank: the previous picture stayed up. */
        sat_vdp1_frame_stats_t stats;
        if (sat_vdp1_frame_stats(&stats) == SAT_OK &&
            sat_fmt_label_u32("LATE SWAPS ", stats.late_swaps,
                              line, sizeof(line), 0) == SAT_OK) {
            draw_text(line, 4, 44 + offset);
        }
    }
    if (g_draw_overflow) {
        draw_text("RENDER LIMIT", 4, 54 + offset);
    }
    if (g_music_error != SAT_OK) {
        draw_text("MUSIC ERROR", 4, 64 + offset);
    }
}

/* The red light: a soft horizontal band of red that sweeps up and down the
 * body while it pulses, like a PS1 alarm light. The VDP2 can only vary the
 * line colour per line, so the band is smooth top and bottom and lights the
 * whole width of the model (a window would add hard left/right edges). Its
 * table sits in VDP2 VRAM, which the demo does not otherwise use; its red
 * ramp fills CRAM bank 3 (the model has bank 1, the loading bar bank 2). */
#define LIGHT_LINE_TABLE 0x10000u
#define LIGHT_RED_BANK 3u
#define LIGHT_LEVELS 32u
#define LIGHT_Y_TOP 40
#define LIGHT_Y_BOTTOM 190
#define LIGHT_HALF_HEIGHT 48       /* lines from the band's centre to dark */
#define LIGHT_SWEEP_FRAMES 120u    /* one pass, top to bottom */
#define LIGHT_PULSE_FRAMES 36u     /* one siren pulse */
#define LIGHT_PEAK_MIN 10
#define LIGHT_PEAK_MAX 22

static uint16_t g_light_lines[SCREEN_H] DINO_WRAM_L;
/* (1 - (d/h)^2)^2 in 256ths for d = 0..h-1: a soft bell, no visible step at
 * the edges. Built once, so a frame does no division per line. */
static uint16_t g_light_bell[LIGHT_HALF_HEIGHT] DINO_WRAM_L;
static int g_light_on DINO_WRAM_L;

/* Walk toward the fixed light/camera from behind the viewing target.
 * The model faces +Z. Palette gain supplies distance darkness in hi-res,
 * where VDP1 RGB/Gouraud shading is unavailable. Keep the HUD code white. */
static void intro_palette(uint32_t gain) {
    uint16_t palette[256];
    for (uint32_t i = 0u; i < 256u; ++i) {
        const uint16_t color = trex_asset.palettes_rgb555[i];
        const uint32_t r = (color & 31u) * gain / 256u;
        const uint32_t g = ((color >> 5) & 31u) * gain / 256u;
        const uint32_t b = ((color >> 10) & 31u) * gain / 256u;
        palette[i] = (uint16_t)((color & 0x8000u) | SAT_RGB555(r, g, b));
    }
    palette[1] = SAT_COLOR_WHITE;
    sat_example_must(sat_vdp2_palette_upload(palette, 256u,
        (uint16_t)(trex_asset.palette_base * 256u)));
}

static void intro_begin(void) {
    g_intro_start = sat_field_count();
    g_intro_active = 1u;
    g_intro_gain = 0u;
    g_half[0].world = g_half[1].world = &g_dino_world;
    intro_palette(0u);
}

static void intro_update(const sat_pad_state_t* pad) {
    if ((pad->pressed & SAT_PAD_B) != 0u) intro_begin();
    if (!g_intro_active) return;
    const uint32_t rate = sat_video_refresh_hz();
    const uint32_t elapsed = sat_field_count() - g_intro_start;
    const uint32_t duration = 6u * rate;
    /* Viewer controls immediately take over; B replays the entrance. */
    const uint16_t interrupt = SAT_PAD_A | SAT_PAD_C | SAT_PAD_L | SAT_PAD_R |
        SAT_PAD_UP | SAT_PAD_DOWN | SAT_PAD_X | SAT_PAD_Y | SAT_PAD_LEFT | SAT_PAD_RIGHT;
    uint32_t t = elapsed >= duration || (pad->held & interrupt) ? 256u :
        elapsed * 256u / duration;
    const uint32_t eased = t * t * (768u - 2u * t) / 65536u;
    const sat_fx16_t distance = sat_fx16_mul(g_orbit.default_distance,
        (sat_fx16_t)((256u - eased) * 512u));
    sat_example_must(sat_mat4_translate(&g_dino_world, 0, 0, -distance));
    /* First second stays dark; the following four reveal the skin. */
    uint32_t reveal = elapsed <= rate ? 0u : (elapsed - rate) * 256u / (4u * rate);
    if (reveal > 256u || t == 256u) reveal = 256u;
    const uint32_t gain = reveal * reveal * (768u - 2u * reveal) / 65536u;
    if (gain != g_intro_gain) {
        g_intro_gain = gain;
        intro_palette(gain);
    }
    if (t == 256u) {
        g_intro_active = 0u;
        g_half[0].world = g_half[1].world = NULL;
    }
}

/* The line colour screen under the sprites, added to every sprite dot (the
 * black background has no sprite, so it never lights up). */
static void light_switch(void) {
    SAT_PANIC_IF_ERROR(sat_vdp2_sprite_set_line_color_insert((uint8_t)g_light_on));
    SAT_PANIC_IF_ERROR(sat_vdp2_hires_sprite_color_calc_set(
        g_light_on ? SAT_VDP2_HIRES_SPRITE_CC_ALL : SAT_VDP2_HIRES_SPRITE_CC_OFF, 0u));
}

static void light_init(void) {
    uint16_t red[LIGHT_LEVELS];
    uint32_t i;

    for (i = 0u; i < LIGHT_LEVELS; ++i) {
        red[i] = SAT_RGB555(i, i / 5u, i / 8u);
    }
    SAT_PANIC_IF_ERROR(sat_vdp2_palette_upload(
        red, LIGHT_LEVELS, (uint16_t)(LIGHT_RED_BANK * 256u)));
    for (i = 0u; i < LIGHT_HALF_HEIGHT; ++i) {
        const int32_t h2 = LIGHT_HALF_HEIGHT * LIGHT_HALF_HEIGHT;
        const int32_t t = (h2 - (int32_t)(i * i)) * 256 / h2;   /* 0..256 */
        g_light_bell[i] = (uint16_t)((t * t + 128) >> 8);
    }
    for (i = 0u; i < SCREEN_H; ++i) {
        g_light_lines[i] = (uint16_t)(LIGHT_RED_BANK * 256u);
    }
    /* Once: the table address, add mode and the light's switches. Each frame
     * then rewrites only the table; sat_vdp2_layers_commit() replays the
     * rest. */
    SAT_PANIC_IF_ERROR(sat_vdp2_line_color_screen_set(
        LIGHT_LINE_TABLE, g_light_lines, SCREEN_H));
    SAT_PANIC_IF_ERROR(sat_vdp2_color_calc_set_add(1u));
    /* The baked neutral key light supplies volume; the red sweep starts on and Z toggles it. */
    g_light_on = 1;
    light_switch();
}

/* Moves the band: rewrites the line colour table, in VBlank. */
static void light_update(void) {
    const uint32_t frame = sat_field_count();
    /* eased sweep: the band lingers at the ends like a turning beam */
    const int32_t s = sat_triangle_wave(frame, 2u * LIGHT_SWEEP_FRAMES, (int32_t)LIGHT_SWEEP_FRAMES);
    const int32_t n = (int32_t)LIGHT_SWEEP_FRAMES;
    const int32_t eased = s * s * (3 * n - 2 * s) / (n * n);   /* 0..n */
    const int32_t cy = LIGHT_Y_TOP + eased * (LIGHT_Y_BOTTOM - LIGHT_Y_TOP) / n;
    const int32_t peak = LIGHT_PEAK_MIN +
        sat_triangle_wave(frame, LIGHT_PULSE_FRAMES, (int32_t)(LIGHT_PULSE_FRAMES / 2u)) * (LIGHT_PEAK_MAX - LIGHT_PEAK_MIN) /
        (int32_t)(LIGHT_PULSE_FRAMES / 2u);
    uint32_t i;

    if (!g_light_on) {
        return;
    }
    for (i = 0u; i < SCREEN_H; ++i) {
        int32_t d = (int32_t)(i / 2u) - cy;
        int32_t level = 0;
        if (d < 0) d = -d;
        if (d < LIGHT_HALF_HEIGHT) {
            level = (peak * (int32_t)g_light_bell[d] + 128) >> 8;
            level = level * (int32_t)g_intro_gain / 256;
        }
        g_light_lines[i] = (uint16_t)(LIGHT_RED_BANK * 256u + (uint32_t)level);
    }
    (void)sat_vdp2_vram_write_words(LIGHT_LINE_TABLE / 2u, g_light_lines, SCREEN_H);
}

int main(void) {
    sat_video_config_t video = {SCREEN_W, SCREEN_H, SAT_VIDEO_AUTO, 0u};
    sat_vec3_t mn = {0, 0, 0};
    sat_vec3_t mx = {0, 0, 0};

    SAT_PANIC_IF_ERROR(sat_init(&video));
#if DINO_FRAME_ON_SUBMIT
    /* A frame takes several VBlanks to build: ON_SUBMIT shows each list only
     * once it has fully drawn, instead of letting the 1-cycle VDP1 redraw a
     * table the CPU is still rewriting. */
    SAT_PANIC_IF_ERROR(sat_vdp1_set_frame_mode(SAT_VDP1_FRAME_ON_SUBMIT));
#endif
    /* The red light needs CRAM mode 0 (hi-res colour calculation); set it
     * before any palette goes in. */
    SAT_PANIC_IF_ERROR(sat_vdp2_cram_mode_set(0u));
    /* Everything below takes a couple of seconds: show a bar meanwhile. */
    init_font();
    loading_begin();
    loading_step(0u);

    sat_example_must(sat_model_validate(&trex_asset));
    sat_example_must(sat_anim_validate(&trex_anim_asset));
    sat_example_must(sat_mesh_init(
        &g_mesh, g_pose[0], MODEL_VERTEX_CAP, g_mesh_indices, MODEL_FACE_CAP));
    sat_example_must(sat_model_copy_to_mesh(&trex_asset, &g_mesh));
    loading_step(6u);
    /* One palette upload + one pixel upload per unique texture, once. */
    sat_example_must(sat_model_upload_textures(
        &trex_asset, g_model_textures, MODEL_TEXTURE_CAP));
    {
        /* Every hi-res sprite code indexes the model's palette bank; the
         * importer leaves code 1 free for the font's foreground texel. The
         * sprite palette stays on the loading bank until the bar is done. */
        const uint16_t white = SAT_COLOR_WHITE;
        sat_example_must(sat_vdp2_palette_upload(
            &white, 1u, (uint16_t)(trex_asset.palette_base * 256u + 1u)));
    }
    loading_step(25u);
    sat_example_must(sat_anim_state_init(&g_anim, &trex_anim_asset, DINO_CLIP_WALK));
#if DINO_BENCH_PAUSED
    sat_anim_set_paused(&g_anim,1);
#endif
    sat_example_must(sat_scene_init(&g_scene, g_scene_faces, g_scene_keys,
        g_scene_order, MODEL_FACE_CAP));
#if DINO_PROJECTED_FACE_QUEUE
    sat_example_must(sat_scene3d_faces_use_projected_storage(
        &g_scene.faces,g_projected_faces,MODEL_FACE_CAP));
#endif
    g_instance.mesh = &g_mesh;
    g_instance.materials = g_scene_materials;
    g_instance.material_count = MODEL_TEXTURE_CAP;
    g_instance.face_materials = trex_asset.face_texture_indices;
    sat_example_must(sat_mat4_identity(&g_dino_world));
    g_instance.world = &g_dino_world;
    g_instance.pass = 0u;
    g_instance.cull_backfaces = 1u;
    g_half_mesh[0] = g_mesh;
    g_half_mesh[0].face_count = MASTER_FACES;
    g_half_mesh[1] = g_mesh;
    g_half_mesh[1].indices = &g_mesh_indices[MASTER_FACES * 4u];
    g_half_mesh[1].face_count = SLAVE_FACES;
    g_half_mesh[1].face_cap = SLAVE_FACES;
    g_half_first[0] = bind_vertex_window(&g_half_mesh[0]);
    g_half_first[1] = bind_vertex_window(&g_half_mesh[1]);
    g_half[0] = g_instance;
    g_half[0].mesh = &g_half_mesh[0];
    g_half[1] = g_instance;
    g_half[1].mesh = &g_half_mesh[1];
    g_half[1].face_materials = &trex_asset.face_texture_indices[MASTER_FACES];
    g_slave_item.instance = &g_half[1];
    g_slave_item.screen_scratch = g_slave_screen;
    g_slave_item.world_scratch = g_slave_world;
    g_slave_item.color_calc_slot = SAT_SCENE3D_SLOT_INHERIT;
    sat_example_must(sat_scene3d_prepare_batch_init(&g_slave_batch, &g_slave_item, 1u,
        g_slave_faces, g_slave_keys, SLAVE_FACES));
    g_slave_batch.dispatch = SAT_SCENE3D_PREPARE_DISPATCH_RUNTIME;
    {
        uint16_t f;
        for (f = 0; f < MODEL_TEXTURE_CAP; ++f) {
            const uint16_t solid = solid_texture_color(&trex_asset.textures[f]);
            g_scene_materials[f].color_calc_slot = SAT_INDEXED_SOLID_OPAQUE;
            if (solid != 0u) {
                g_scene_materials[f].kind = SAT_SCENE3D_RGB;
                g_scene_materials[f].rgb555 = solid;
            } else {
                g_scene_materials[f].kind = SAT_SCENE3D_INDEXED_TEXTURED;
                g_scene_materials[f].texture = &g_model_textures[f];
            }
        }
    }
    /* Immutable face/material topology survives alternating decoded poses. */
    sat_example_must(sat_scene3d_material_programs_init(&g_material_programs,
        g_scene_materials,MODEL_TEXTURE_CAP,g_material_program_storage,MODEL_TEXTURE_CAP));
    for (uint8_t half = 0u; half < 2u; ++half) {
        sat_example_must(sat_scene3d_instance_binding_init(
            &g_half_binding[half], g_half[half].mesh, g_half[half].materials,
            g_half[half].material_count, g_half[half].face_materials));
        g_half_binding[half].programs=&g_material_programs;
        g_half[half].validated_binding = &g_half_binding[half];
    }
    sat_example_must(sat_scene3d_source_plan_init(&g_slave_sources, &g_half[1],
        g_slave_source_ranges, MODEL_TEXTURE_CAP + 5u));
    g_slave_item.source_plan = &g_slave_sources;
    loading_step(30u);

    /* Use UNION bounds across all animation clips, not just the bind pose. */
    anim_bounds(&trex_anim_asset, &mn, &mx);
    {
        sat_orbit_camera3d_fit_t fit={0};
        fit.min_extent=SAT_FX16_ONE>>6;
        fit.initial_distance_factor=(SAT_FX16_ONE*3)/4;
        fit.min_distance_factor=SAT_FX16_ONE/3;
        fit.max_distance_factor=sat_fx16_from_int(16);
        fit.near_plane_factor=SAT_FX16_ONE/8;
        fit.near_plane_floor=1;
        fit.fov_y=PS1_CAMERA_FOV_Y;
        fit.aspect=PS1_CAMERA_ASPECT;
        fit.far_z=sat_fx16_from_int(2000);
        fit.pitch_min_deg=-60;
        fit.pitch_max_deg=60;
        sat_example_must(sat_orbit_camera3d_fit_bounds(&g_orbit,&mn,&mx,&fit));
        /* Bounds still supply safe zoom/clipping limits. The authored PS1
         * view supplies the initial framing and the end of the entrance. */
        g_orbit.target = (sat_vec3_t){0, PS1_CAMERA_TARGET_Y, PS1_CAMERA_TARGET_Z};
        g_orbit.default_distance =
            (sat_fx16_t)((int64_t)PS1_CAMERA_DISTANCE * DINO_DEFAULT_ZOOM_PERCENT / 100);
        g_orbit.distance = g_orbit.default_distance;
        g_orbit.yaw_deg = MODEL_START_YAW_DEG;
        g_orbit.pitch_deg = 0;
        sat_example_must(sat_orbit_camera3d_update(&g_orbit));
    }
    loading_step(40u);
    g_show_hud = 0;
    g_draw_overflow = 0;
    g_render_faces = 0u;
    g_vdp1_commands = 0u;
#if !DINO_MUSIC_CDDA
    g_music_underruns = 0u;
#endif
    g_music_error = SAT_OK;
    g_music_ready = 0;
    sat_example_must(init_music());
    loading_step(95u);
    /* The Slave decodes poses; without it every decode runs on the Master. */
    if (sat_anim_parallel_register() == SAT_OK) {
        sat_parallel_config_t config = {SAT_PARALLEL_AUTO, 0, 0u, 0u, PARALLEL_TIMEOUT};
        (void)sat_parallel_init(&config);
    }
    loading_step(LOADING_TOTAL);
    /* Done: every sprite code now indexes the model's palette bank. */
    SAT_PANIC_IF_ERROR(sat_vdp2_sprite_palette_bank_set(
        (uint8_t)trex_asset.palette_base));
    light_init();
    intro_begin();
#if DINO_BENCH_PAUSED
    g_light_on=0;
    light_switch();
    g_intro_active=0u;
    g_intro_gain=256u;
    intro_palette(256u);
    sat_example_must(sat_mat4_identity(&g_dino_world));
    g_half[0].world=g_half[1].world=NULL;
#endif
    g_pose_read = 0u;
    g_job_pending = 0;
    g_tick = sat_field_count();
    g_dino_diagnostics.magic=DINO_DIAGNOSTICS_MAGIC;
#if DINO_PIPELINE_METRICS
    g_dino_pipeline.magic = SAT_FOURCC('D','P','R','1');
    g_dino_pipeline.version = 1u;
    g_dino_pipeline.frequency = sat_time_frequency_hz();
#endif
    while (1) {
        sat_pad_state_t pad = {0};

        SAT_PANIC_IF_ERROR(sat_wait_vblank());
        PIPELINE_BEGIN(work_start);
#if DINO_PIPELINE_METRICS
        g_pipeline_sample = (dino_pipeline_sample_t){0};
        g_pipeline_sample.serial = g_dino_pipeline.count;
        g_pipeline_sample.field = sat_field_count();
        g_pipeline_sample.master_ccr = sat_sh2_cache_control();
        g_pipeline_sample.master_tcr = *(volatile uint8_t*)0xFFFFFE16u;
#endif
        /* VDP2 latches its registers per frame; replay the hi-res sprite
         * type and palette bank inside VBlank. */
        SAT_PANIC_IF_ERROR(sat_vdp2_layers_commit());
        SAT_PANIC_IF_ERROR(sat_vdp2_back_color_set(SAT_COLOR_BLACK));
        SAT_PANIC_IF_ERROR(sat_set_clear_color(SAT_COLOR_BLACK));
        SAT_PANIC_IF_ERROR(sat_begin_frame());
        SAT_PANIC_IF_ERROR(sat_pad_poll(&pad));
        update_music();

        update_camera_from_inputs(&pad);
        update_animation_from_inputs(&pad);
        intro_update(&pad);
        light_update();
        if ((pad.pressed & SAT_PAD_Z) != 0u) {
            g_light_on = !g_light_on;
            light_switch();
        }
        /* Draw the pose the Slave decoded during the previous frame. */
        PIPELINE_BEGIN(collect_start);
        collect_pose();
        PIPELINE_END(collect, collect_start);
        if (!g_draw_overflow) {
            sat_camera3d_t camera = {};
            camera.eye = g_orbit.eye;
            camera.target = g_orbit.target;
            camera.up = (sat_vec3_t){0, SAT_FX16_ONE, 0};
            camera.view_proj = g_orbit.view_proj;
            note(sat_scene_begin(&g_scene, &camera, g_orbit.near_z,
                SCREEN_W, SCREEN_H, 64u));
            submit_model();
            request_pose();
            PIPELINE_BEGIN(flush_start);
            note(sat_scene_flush(&g_scene));
            PIPELINE_END(flush, flush_start);
#if DINO_PIPELINE_METRICS
            g_pipeline_sample.painter = sat_scene3d_test_painter_ticks();
            g_pipeline_sample.emit = sat_scene3d_test_emit_ticks();
#endif
            update_render_stats();
        } else {
            request_pose();
        }
        /* A busy render can cross a VBlank after the first audio service.
         * Observe the SCSP again before waiting for the next display frame. */
#if !DINO_MUSIC_68K && !DINO_MUSIC_CDDA
        if (g_music_ready && g_music_error == SAT_OK) {
            g_music_error = sat_audio_update();
        }
#endif
        draw_hud();

        PIPELINE_BEGIN(present_start);
        SAT_PANIC_IF_ERROR(sat_end_frame());
        PIPELINE_END(present, present_start);
        PIPELINE_END(work, work_start);
#if DINO_PIPELINE_METRICS
        g_dino_pipeline.samples[g_dino_pipeline.count % DINO_PROFILE_ROWS] = g_pipeline_sample;
        __asm__ volatile("" ::: "memory");
        ++g_dino_pipeline.count;
#endif
        ++g_dino_diagnostics.frames;
        g_dino_diagnostics.draw_overflow=(uint32_t)g_draw_overflow;
        g_dino_diagnostics.music_error=(uint32_t)g_music_error;
        sat_parallel_stats_t tasks={0};
        if (sat_parallel_stats(&tasks)==SAT_OK) {
            g_dino_diagnostics.slave_tasks=tasks.slave_tasks;
            g_dino_diagnostics.master_tasks=tasks.master_tasks;
            g_dino_diagnostics.failed_tasks=tasks.failed;
        }
    }

    return 0;
}
