# Rigid body 3D: vehicle physics foundation

Status: initial API, pending host CI and physical Saturn qualification.

The existing physics3 world remains unchanged. This standalone, caller-owned
body supports fixed-tick linear motion, quaternion orientation, world-space
impulses at a point and body-space diagonal inverse inertia transformed into
world space. It allocates no memory, touches no hardware and has a C API.
Use +Y up, right-handed Q16.16 coordinates and velocities per fixed tick.
A 60 Hz vehicle lab must convert physical quantities before calling the API.
For example gravity in m/s^2 becomes g/3600 in displacement units per tick
squared; a launch velocity in m/s becomes v/60.

The initial integration is kick-drift with normalized first-order quaternion
Euler integration. No torque-free gyroscopic dynamics, contact manifold,
solver, OBB, suspension or CCD integration is claimed. Angular velocity is
bounded to +/- 0.5 radians/tick per component. Out-of-range state or checked
overflow is refused; there are no silent wrapping/saturation paths.

## Next gates

1. Run the host suite and compile the installed SDK for SH-2; profile cost.
2. Add sphere/OBB and OBB/OBB contact queries with deterministic feature IDs.
3. Implement normal and friction impulses with effective angular mass,
   bounded iterations, position correction and a sphere/OBB CCD policy.
4. Add a fixed-tick vehicle module, four suspension rays and tyre forces.
5. Add vehicle3_lab with debug contact/ray overlays, replay hashes, PAL/NTSC
   timing and Ymir/Mednafen/hardware qualification. Start with Master SH-2.
6. Keep boost, dodge and car-soccer rules in the separate game layer.

Acceptance targets (not measured): 60 Hz simulation, 30 fps presentation,
no cartridge expansion, no regression to existing physics3 users.
