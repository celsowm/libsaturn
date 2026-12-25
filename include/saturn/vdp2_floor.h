#ifndef SATURN_VDP2_FLOOR_H
#define SATURN_VDP2_FLOOR_H

#include <stdint.h>
#include "saturn/core.h"
#include "saturn/math2d.h"
#include "saturn/math3d.h"
#include "saturn/vdp2_layers.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An RBG0 map laid on a horizontal world plane and seen through a 3D camera
 * (look-at times perspective, GL convention: y up, the camera looks down -z).
 * The camera may pitch and yaw but not roll: every screen line is then a
 * floor line at one depth, which a per-line coefficient scales. */
typedef struct sat_vdp2_floor {
    uint16_t width, height;      /* screen size in dots */
    int32_t plane_y;             /* world height of the floor (16.16) */
    int32_t density;             /* map dots per world unit (16.16) */
    int32_t origin_x, origin_y;  /* map dot of world x = z = 0 (16.16) */
    int32_t period;              /* map repeat in dots (16.16), 0 none: keeps mx/my small */
    /* Optional far depth per group of `far_step` lines (16.16 along the view
     * axis, 0 for none), for a floor that ends at walls drawn on another
     * layer. NULL: far_z alone. */
    const sat_fx16_t* far_lines;
    uint16_t far_step;
    /* Optional 2x2 from world x/z to the map, 16.16, times `density`:
     * { map x per world x, map x per world z, map y per world x, map y per
     * world z }. All zero means {1, 0, 0, 1}. For a map drawn turned or
     * mirrored, or with more dots along one axis. */
    sat_fx16_t axes[4];
} sat_vdp2_floor_t;

/* A level camera that turns about the vertical axis only, with its horizon on
 * any screen line (no pitch: moving the horizon shears the view instead). */
typedef struct sat_vdp2_yaw_camera {
    sat_vec3_t eye;          /* 16.16 world, y up */
    sat_angle16_t yaw;       /* 0 looks along -z with +x to the right; grows turning left */
    int16_t horizon;         /* screen line of the horizon, may lie off the screen */
    uint16_t focal;          /* dots: x across at depth z shows x * focal / z dots from the centre */
} sat_vdp2_yaw_camera_t;

/* Rotation parameters and `floor->height` coefficients (as
 * sat_vdp2_rotation_coefficient makes them) that draw world point (x, z) of
 * the plane at map dot origin + density * (x, z). Lines above the horizon or
 * nearer than near_z or farther than far_z (or their far_lines entry) are
 * transparent. The caller sets
 * params->coefficient_address. SAT_ERR_UNSUPPORTED for a rolled camera or
 * one on or below the plane. */
sat_result_t sat_vdp2_floor_from_view(const sat_vdp2_floor_t* floor, const sat_mat4_t* view_proj,
                                      const sat_vec3_t* eye, sat_fx16_t near_z, sat_fx16_t far_z,
                                      sat_vdp2_rotation_params_t* params, uint32_t* coefficients);

/* The same plane seen through a yaw camera, above the eye (a ceiling) or
 * below it (a floor). `params` take a world point (x, z) to map dot
 * origin + density * axes * (x, z), like sat_vdp2_floor_from_view; far_lines
 * and far_step are not used.
 *
 * `coefficients`, when not NULL, gets `floor->height` entries: the lines below
 * the horizon for a floor, above it for a ceiling, the others transparent. The
 * table depends on the focal length, the horizon and the side, not on the
 * height of the plane, so planes on the same side of the eye can share one:
 * write it once and pass NULL for the others. The caller sets
 * params->coefficient_address.
 *
 * SAT_ERR_UNSUPPORTED when the eye is on the plane, or the view does not fit
 * the rotation table: eye height in map dots (density times world units, times
 * the largest of `axes` if that is above 1) below 4000 and at most 4 times
 * `focal`, map origin plus eye within 8000 dots (set `period` for a repeating
 * map). */
sat_result_t sat_vdp2_floor_from_yaw(const sat_vdp2_floor_t* floor, const sat_vdp2_yaw_camera_t* camera,
                                     sat_vdp2_rotation_params_t* params, uint32_t* coefficients);

#ifdef __cplusplus
}
#endif

#endif
