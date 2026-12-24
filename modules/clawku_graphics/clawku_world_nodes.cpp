/**************************************************************************/
/*  clawku_world_nodes.cpp                                                */
/**************************************************************************/

#include "clawku_world_nodes.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "scene/3d/navigation/navigation_agent_3d.h"

// ---- ClawkuVoxelEdits

namespace {
const int VOXEL_CHANNEL_SDF = 1;
const int VOXEL_MODE_ADD = 0;
const int VOXEL_MODE_REMOVE = 1;

Vector3 vec3_of(const Variant &p_v) {
	if (p_v.get_type() == Variant::ARRAY) {
		const Array a = p_v;
		if (a.size() >= 3) {
			return Vector3(a[0], a[1], a[2]);
		}
	}
	if (p_v.get_type() == Variant::VECTOR3) {
		return p_v;
	}
	return Vector3();
}
} // namespace

Variant ClawkuVoxelEdits::_tool() const {
	Node *terrain = get_parent();
	if (!terrain || !terrain->has_method("get_voxel_tool")) {
		return Variant();
	}
	Variant tool = terrain->call("get_voxel_tool");
	Object *o = tool;
	if (o) {
		o->set("channel", VOXEL_CHANNEL_SDF);
	}
	return tool;
}

void ClawkuVoxelEdits::set_edits(const Array &p_edits) {
	edits = p_edits;
	applied = false;
}

bool ClawkuVoxelEdits::edit(const Dictionary &p_edit) {
	Node3D *terrain = Object::cast_to<Node3D>(get_parent());
	Variant held = _tool();
	Object *tool = held;
	if (!terrain || !tool || !terrain->is_inside_tree()) {
		return false;
	}
	const Transform3D to_voxels = terrain->get_global_transform().affine_inverse();
	const real_t per_metre = to_voxels.basis.get_scale().x;
	const Vector3 at = to_voxels.xform(vec3_of(p_edit.get("at", Variant())));
	const bool sphere = String(p_edit.get("shape", "sphere")) == "sphere";
	Vector3 half;
	if (sphere) {
		const real_t r = real_t(p_edit.get("radius_m", 1.0)) * per_metre;
		half = Vector3(r, r, r);
	} else {
		half = vec3_of(p_edit.get("size_m", Variant())) * per_metre * 0.5;
	}
	// One voxel of margin: an edit changes the values of the voxels just outside its shape too.
	const AABB box(at - half - Vector3(2, 2, 2), half * 2.0 + Vector3(4, 4, 4));
	if (!bool(tool->call("is_area_editable", box))) {
		return false;
	}
	tool->set("mode", String(p_edit.get("op", "dig")) == "fill" ? VOXEL_MODE_ADD : VOXEL_MODE_REMOVE);
	if (sphere) {
		tool->call("do_sphere", at, half.x);
	} else {
		tool->call("do_box", Vector3i((at - half).round()), Vector3i((at + half).round()));
	}
	return true;
}

bool ClawkuVoxelEdits::_apply() {
	// All or nothing: the edits overlap, and their order matters.
	Node3D *terrain = Object::cast_to<Node3D>(get_parent());
	Variant held = _tool();
	Object *tool = held;
	if (!terrain || !tool) {
		return false;
	}
	const Variant bounds = terrain->get("bounds");
	if (bounds.get_type() != Variant::AABB || !bool(tool->call("is_area_editable", AABB(bounds).grow(-1.0)))) {
		return false;
	}
	for (int i = 0; i < edits.size(); i++) {
		if (!edit(edits[i])) {
			return false;
		}
	}
	return true;
}

int64_t ClawkuVoxelEdits::solid_cells(const AABB &p_world_box) const {
	Node3D *terrain = Object::cast_to<Node3D>(get_parent());
	Variant held = _tool();
	Object *tool = held;
	if (!terrain || !tool || !terrain->is_inside_tree()) {
		return -1;
	}
	const Transform3D to_voxels = terrain->get_global_transform().affine_inverse();
	const AABB local = to_voxels.xform(p_world_box);
	if (!bool(tool->call("is_area_editable", local))) {
		return -1;
	}
	const Vector3i lo = Vector3i(local.position.ceil());
	const Vector3i hi = Vector3i((local.position + local.size).floor());
	int64_t solid = 0;
	for (int x = lo.x; x <= hi.x; x++) {
		for (int y = lo.y; y <= hi.y; y++) {
			for (int z = lo.z; z <= hi.z; z++) {
				if (double(tool->call("get_voxel_f", Vector3i(x, y, z))) < 0.0) {
					solid++;
				}
			}
		}
	}
	return solid;
}

void ClawkuVoxelEdits::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_READY: {
			set_process(!applied);
		} break;
		case NOTIFICATION_PROCESS: {
			if (!applied && _apply()) {
				applied = true;
				set_process(false);
				emit_signal(SNAME("applied"));
			}
		} break;
	}
}

void ClawkuVoxelEdits::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_edits", "edits"), &ClawkuVoxelEdits::set_edits);
	ClassDB::bind_method(D_METHOD("get_edits"), &ClawkuVoxelEdits::get_edits);
	ClassDB::bind_method(D_METHOD("is_applied"), &ClawkuVoxelEdits::is_applied);
	ClassDB::bind_method(D_METHOD("edit", "edit"), &ClawkuVoxelEdits::edit);
	ClassDB::bind_method(D_METHOD("solid_cells", "world_box"), &ClawkuVoxelEdits::solid_cells);
	ADD_PROPERTY(PropertyInfo(Variant::ARRAY, "edits"), "set_edits", "get_edits");
	ADD_SIGNAL(MethodInfo("applied"));
}

// ---- ClawkuCrowdAgent

void ClawkuCrowdAgent::set_target(const Vector3 &p_target) {
	target = p_target;
	arrived = false;
	started = false;
}

void ClawkuCrowdAgent::_step(const Vector3 &p_flat_velocity) {
	const Vector3 before = get_global_position();
	set_velocity(Vector3(p_flat_velocity.x, fall, p_flat_velocity.z));
	move_and_slide();
	const Vector3 moved = get_global_position() - before;
	travelled += Vector2(moved.x, moved.z).length();
}

void ClawkuCrowdAgent::_safe_velocity(const Vector3 &p_velocity) {
	if (!arrived && started && push_through == 0) {
		_step(p_velocity);
	}
}

void ClawkuCrowdAgent::_notification(int p_what) {
	switch (p_what) {
		case NOTIFICATION_READY: {
			if (Engine::get_singleton()->is_editor_hint()) {
				return;
			}
			agent = Object::cast_to<NavigationAgent3D>(get_node_or_null(NodePath("Agent")));
			if (agent) {
				agent->connect("velocity_computed", callable_mp(this, &ClawkuCrowdAgent::_safe_velocity));
			}
			set_physics_process(agent != nullptr);
		} break;
		case NOTIFICATION_PHYSICS_PROCESS: {
			if (!agent) {
				return;
			}
			const double dt = get_physics_process_delta_time();
			fall = is_on_floor() ? 0.0 : fall - real_t(double(GLOBAL_GET("physics/3d/default_gravity")) * dt);
			if (!started) {
				// The navigation map takes in the scene's mesh on the first physics frames; ask for a path after that.
				if (++waited < 3) {
					return;
				}
				agent->set_target_position(target);
				started = true;
			}
			if (arrived || agent->is_navigation_finished()) {
				arrived = true;
				if (agent->get_avoidance_enabled()) {
					agent->set_velocity(Vector3());
				}
				_step(Vector3());
				return;
			}
			Vector3 dir = agent->get_next_path_position() - get_global_position();
			dir.y = 0.0;
			const Vector3 wanted = dir.length() > 0.001 ? dir.normalized() * speed : Vector3();
			// A walker that avoidance has pinned (against a wall, or in a knot of others) asks for its path again and
			// walks it plainly for half a second, which is enough to come free.
			if (++since_check >= 60) {
				const Vector3 here = get_global_position();
				if (Vector2(here.x - checked_at.x, here.z - checked_at.z).length() < speed * 0.1) {
					agent->set_target_position(target);
					push_through = 30;
				}
				checked_at = here;
				since_check = 0;
			}
			if (push_through > 0) {
				push_through--;
				_step(wanted);
				return;
			}
			if (agent->get_avoidance_enabled()) {
				agent->set_velocity(wanted); // answered through velocity_computed
			} else {
				_step(wanted);
			}
		} break;
	}
}

void ClawkuCrowdAgent::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_target", "target"), &ClawkuCrowdAgent::set_target);
	ClassDB::bind_method(D_METHOD("get_target"), &ClawkuCrowdAgent::get_target);
	ClassDB::bind_method(D_METHOD("set_speed", "speed"), &ClawkuCrowdAgent::set_speed);
	ClassDB::bind_method(D_METHOD("get_speed"), &ClawkuCrowdAgent::get_speed);
	ClassDB::bind_method(D_METHOD("has_arrived"), &ClawkuCrowdAgent::has_arrived);
	ClassDB::bind_method(D_METHOD("get_travelled"), &ClawkuCrowdAgent::get_travelled);
	ADD_PROPERTY(PropertyInfo(Variant::VECTOR3, "target"), "set_target", "get_target");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed"), "set_speed", "get_speed");
}
