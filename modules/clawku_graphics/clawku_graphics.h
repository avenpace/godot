/**************************************************************************/
/*  clawku_graphics.h                                                     */
/**************************************************************************/

#pragma once

#include "core/object/object.h"
#include "core/variant/dictionary.h"
#include "scene/resources/mesh.h"

class Node;
class Viewport;

// Native graphics construction for the Clawku agent (engine singleton "ClawkuGraphics", editor builds).
// The agent gives numbers and gets engine resources back: meshes from raw buffers, measured parts with
// bevelled edges and UVs in real metres, what a mesh's UVs actually measure, and the shader compiler's
// own verdict with the line at fault. Nothing here draws; it builds what the renderer is then given.
class ClawkuGraphics : public Object {
	GDCLASS(ClawkuGraphics, Object);

protected:
	static void _bind_methods();

public:
	// One surface from raw buffers. `p_indices` empty: every three vertices are a triangle.
	// Tangents are derived from the UVs when `p_tangents` (needs normals and UVs).
	Ref<ArrayMesh> mesh_from_buffers(const PackedVector3Array &p_vertices, const PackedVector3Array &p_normals, const PackedVector2Array &p_uvs, const PackedInt32Array &p_indices, const PackedVector2Array &p_uv2, const PackedColorArray &p_colors, bool p_tangents) const;
	// A box centred on its origin. p_segments 0: plain; 1: chamfered edges and corners; 2+: rounded.
	Ref<ArrayMesh> box(const Vector3 &p_size, real_t p_bevel, int p_segments) const;
	// A cylinder along Y: p_size.x is its diameter, p_size.y its height. p_bevel chamfers both rims.
	Ref<ArrayMesh> cylinder(const Vector3 &p_size, real_t p_bevel, int p_sides) const;
	// A flat pane facing +Z: UV 0-1 across it, its real width and height in UV2.
	Ref<ArrayMesh> pane(const Vector3 &p_size) const;
	// What a mesh measures: vertices, triangles, bounds, and UV area over real area per triangle
	// (1.0 when one unit of UV is one metre; a wide range means stretching).
	Dictionary mesh_stats(const Ref<Mesh> &p_mesh) const;
	// Compile shader code with the engine's own shader compiler: {ok, mode, line, message, include, include_line, uniforms}.
	Dictionary compile_shader(const String &p_code, const String &p_path) const;
	// A closed shape cut and joined from simple solids by the engine's own solid geometry (see clawku_solid.cpp):
	// {mesh, triangles, volume_m3, area_m2, bounds_min, bounds_max} or {error}.
	Dictionary solid(const Dictionary &p_tree) const;
	// Compile a full-screen pass (see ClawkuScreenPass): {ok, line, message}; the line is counted in the given code.
	Dictionary check_screen_pass(const String &p_code) const;
	// A whole scene from a description (assets as clawku-plan/1 files, materials per slot, a lighting rig, a ground):
	// {root: Node3D (the caller owns it), counts, uv, notes, method}. See clawku_scene.cpp.
	Dictionary build_scene(const Dictionary &p_scene) const;
	// Turn a built scene into one diagnostic view (final, clay, wireframe, uv, normals, depth, albedo, roughness,
	// lighting), optionally showing one material slot alone: {view, isolated, hidden, shown} or {error}.
	Dictionary apply_view(Viewport *p_viewport, Node *p_root, const String &p_view, const String &p_isolate, real_t p_far_m) const;
};
