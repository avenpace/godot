/**************************************************************************/
/*  clawku_world_nodes.h                                                  */
/**************************************************************************/

#pragma once

#include "scene/3d/physics/character_body_3d.h"
#include "scene/main/node.h"

class NavigationAgent3D;

// What a built world carries at run time (every build, like ClawkuScreenPass).

// Child of a VoxelTerrain (Voxel Tools module). Holds the list of digs and fills the scene was described with and
// applies them once the ground around them is loaded. Each edit sets the same voxels whenever it runs, so a scene
// needs no saved voxel file to open with its craters and mounds in place. Edits are in world metres:
// {op: "dig"|"fill", shape: "sphere"|"box", at: Vector3, radius_m | size_m: Vector3}.
class ClawkuVoxelEdits : public Node {
	GDCLASS(ClawkuVoxelEdits, Node);

	Array edits;
	bool applied = false;

	Variant _tool() const;
	bool _apply();

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void set_edits(const Array &p_edits);
	Array get_edits() const { return edits; }
	bool is_applied() const { return applied; }
	// One more edit, now (play-time digging). False while that part of the ground is not loaded.
	bool edit(const Dictionary &p_edit);
	// Voxels that are solid in a world-space box (their corner lattice value is below the surface), and what the
	// engine reads at one position. -1 while the ground is not loaded.
	int64_t solid_cells(const AABB &p_world_box) const;
};

// A body that walks to a target over the navigation mesh, keeping clear of the other walkers (the navigation
// server's avoidance). It expects a NavigationAgent3D child called "Agent".
class ClawkuCrowdAgent : public CharacterBody3D {
	GDCLASS(ClawkuCrowdAgent, CharacterBody3D);

	Vector3 target;
	real_t speed = 3.0;
	bool arrived = false;
	bool started = false;
	int waited = 0;
	double travelled = 0.0;
	real_t fall = 0.0;
	Vector3 checked_at;
	int since_check = 0;
	int push_through = 0;
	NavigationAgent3D *agent = nullptr;

	void _safe_velocity(const Vector3 &p_velocity);
	void _step(const Vector3 &p_flat_velocity);

protected:
	static void _bind_methods();
	void _notification(int p_what);

public:
	void set_target(const Vector3 &p_target);
	Vector3 get_target() const { return target; }
	void set_speed(real_t p_speed) { speed = p_speed; }
	real_t get_speed() const { return speed; }
	bool has_arrived() const { return arrived; }
	double get_travelled() const { return travelled; }
};
