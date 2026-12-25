/**************************************************************************/
/*  clawku_world.cpp                                                      */
/**************************************************************************/

// The world of a built scene (ClawkuGraphics::build_scene, key "world"): terrain, diggable ground, physics bodies and
// navigation, each made with the engine's own system.
//
//   terrain     a Terrain3D node (modules/terrain_3d) filled from a file of 32-bit float heights in metres
//   voxels      a VoxelTerrain (modules/voxel) with its generator, mesher, viewer and a ClawkuVoxelEdits child
//   physics     RigidBody3D nodes (Jolt Physics when the project selects it; the build says which engine runs)
//   navigation  a NavigationRegion3D baked by the navigation server (Recast) over the scene's colliders and the
//               terrain, and ClawkuCrowdAgent walkers
//
// Terrain3D and Voxel Tools are looked up by class name, so a build without one of them still makes the rest and
// says what it left out. The description is checked by Studio (studio/procgen/world.py); values here are metres.

#include "clawku_world.h"

#include "clawku_world_nodes.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/navigation/navigation_agent_3d.h"
#include "scene/3d/navigation/navigation_region_3d.h"
#include "scene/3d/physics/collision_shape_3d.h"
#include "scene/3d/physics/rigid_body_3d.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"
#include "scene/resources/3d/box_shape_3d.h"
#include "scene/resources/3d/capsule_shape_3d.h"
#include "scene/resources/3d/cylinder_shape_3d.h"
#include "scene/resources/3d/navigation_mesh_source_geometry_data_3d.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "scene/resources/3d/sphere_shape_3d.h"
#include "scene/resources/navigation_mesh.h"
#include "scene/resources/physics_material.h"
#include "scene/resources/shader.h"
#include "scene/resources/texture.h"
#include "servers/navigation_3d/navigation_server_3d.h"

namespace {

Vector3 v3(const Variant &p_v, const Vector3 &p_fallback = Vector3()) {
	if (p_v.get_type() == Variant::ARRAY) {
		const Array a = p_v;
		if (a.size() >= 3) {
			return Vector3(a[0], a[1], a[2]);
		}
	}
	return p_fallback;
}

Dictionary dict(const Dictionary &p_d, const char *p_key) {
	const Variant v = p_d.get(p_key, Variant());
	return v.get_type() == Variant::DICTIONARY ? Dictionary(v) : Dictionary();
}

struct WorldBuild {
	Node3D *root = nullptr;
	String name;
	Dictionary slot_materials;
	Dictionary material_specs;
	Array *notes = nullptr;
	Node3D *terrain = nullptr;
	AABB terrain_box;

	void note(const String &p_text) {
		notes->push_back(p_text);
	}

	void adopt(Node *p_parent, Node *p_child) {
		p_parent->add_child(p_child);
		p_child->set_owner(root);
	}

	Ref<Material> material(const String &p_slot) const {
		if (slot_materials.has(p_slot)) {
			return slot_materials[p_slot];
		}
		return slot_materials.get("_default", Variant());
	}

	Object *make(const char *p_class, const char *p_module) {
		Object *o = ClassDB::class_exists(p_class) ? ClassDB::instantiate(p_class) : nullptr;
		if (!o) {
			note(vformat("this engine build has no %s (%s): that part of the world is left out", p_class, p_module));
		}
		return o;
	}

	// The height file both engines read: little-endian 32-bit floats, rows from -Z to +Z.
	Ref<Image> heights(const Dictionary &p_rec, const char *p_what) {
		const int n = p_rec.get("samples", 0);
		const String path = p_rec.get("path", "");
		const Vector<uint8_t> bytes = FileAccess::get_file_as_bytes(path);
		if (n < 3 || bytes.size() != int64_t(n) * n * 4) {
			note(vformat("%s: %s is not %d x %d 32-bit heights; left out", p_what, path, n, n));
			return Ref<Image>();
		}
		return Image::create_from_data(n, n, false, Image::FORMAT_RF, bytes);
	}

	// Terrain3D's own shader with a slot's surface code added: `globals` (uniforms and functions) before its pixel
	// stage, `fragment` as the last statements of that stage, where `v_vertex` is the place in the world (metres) and
	// `w_normal` the ground's normal there. Returns what was done; a shader that does not compile is said and
	// Terrain3D's own surface stays.
	String own_terrain_surface(Object *p_material, const Dictionary &p_spec, const String &p_slot) {
		if (!p_material) {
			note("terrain: Terrain3D gave no material; the slot's own surface is left out");
			return "none";
		}
		p_material->set("shader_override_enabled", true);
		Ref<Shader> shader = p_material->get("shader_override");
		if (shader.is_null()) {
			note("terrain: Terrain3D gave no shader to add to; the slot's own surface is left out");
			return "none";
		}
		const String base = shader->get_code();
		const int stage = base.find("void fragment()");
		const int end = base.rfind("}");
		if (stage < 0 || end < stage) {
			p_material->set("shader_override_enabled", false);
			note("terrain: Terrain3D's shader has no pixel stage to add to; the slot's own surface is left out");
			return "none";
		}
		const String code = base.substr(0, stage) + String(p_spec.get("globals", "")) + "\n" + base.substr(stage, end - stage) +
				"\n\t{\n" + String(p_spec.get("fragment", "")) + "\n\t}\n}\n";
		Ref<Shader> probe;
		probe.instantiate();
		probe->set_code(code);
		List<PropertyInfo> uniforms;
		probe->get_shader_uniform_list(&uniforms);
		const bool compiled = !uniforms.is_empty(); // a shader that fails to compile has none
		if (!compiled) {
			p_material->set("shader_override_enabled", false);
			note(vformat("terrain: the surface code of slot '%s' does not compile inside Terrain3D's shader; its own surface stays", p_slot));
			return "none";
		}
		shader->set_code(code);
		p_material->set("show_checkered", false); // Terrain3D's "no textures yet" view would be drawn over the slot's surface
		const Dictionary params = dict(p_spec, "params");
		for (const Variant *k = params.next(nullptr); k; k = params.next(k)) {
			Variant v = params[*k];
			if (v.get_type() == Variant::ARRAY && Array(v).size() == 3) {
				const Array a = v;
				v = Color(a[0], a[1], a[2]);
			}
			p_material->call("set_shader_param", StringName(String(*k)), v);
		}
		const Dictionary textures = dict(p_spec, "textures");
		for (const Variant *k = textures.next(nullptr); k; k = textures.next(k)) {
			const String path = textures[*k];
			Ref<Texture2D> tex = ResourceLoader::exists(path) ? ResourceLoader::load(path) : Ref<Resource>();
			if (tex.is_valid()) {
				p_material->call("set_shader_param", StringName(String(*k)), tex);
			} else {
				note(vformat("terrain: texture '%s' of slot '%s' is not in the project (%s)", String(*k), p_slot, path));
			}
		}
		return String(p_spec.get("name", p_slot));
	}

	Dictionary make_terrain(const Dictionary &p_t) {
		Dictionary out;
		const Dictionary rec = dict(p_t, "heights");
		Ref<Image> img = heights(rec, "terrain");
		if (img.is_null()) {
			return out;
		}
		Node3D *t = Object::cast_to<Node3D>(make("Terrain3D", "module terrain_3d"));
		if (!t) {
			return out;
		}
		const double size = p_t.get("size_m", 0.0);
		const double spacing = rec.get("spacing_m", 1.0);
		const Vector3 at = v3(p_t.get("at", Variant()));
		const String dir = "res://clawku/procgen/terrain/" + name;
		// Regions from an earlier build of this scene would be loaded beside the new ones.
		DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(dir));
		Ref<DirAccess> da = DirAccess::open(dir);
		if (da.is_valid()) {
			for (const String &f : da->get_files()) {
				if (f.begins_with("terrain3d") && f.ends_with(".res")) {
					da->remove(f);
				}
			}
		}
		t->set_name("Terrain");
		t->set("vertex_spacing", spacing);
		// Terrain3D draws rings of ever coarser ground round the camera, sized for an ordinary lens; a scene looked at
		// from far off through a long lens asks for wider rings ("mesh_size", 8-256 points a ring) so distant ground keeps its shape.
		if (p_t.has("mesh_size")) {
			t->set("mesh_size", int(p_t["mesh_size"]));
		}
		adopt(root, t);
		t->set("collision_mode", 3); // Terrain3DCollision::FULL_GAME: the whole terrain is solid when the game starts (set once Terrain3D has started)
		// Outside the editor Terrain3D drops its source textures once they are packed, expecting to reload them from an
		// assets file; this scene keeps its one texture inside itself, so they must stay.
		t->set("free_editor_textures", false);
		// Terrain3D draws flat ground on beyond its own data, out to the horizon; a scene's terrain ends where its
		// heights end (a sea or a sky may lie beyond it).
		Object *terrain_material = t->get("material");
		if (terrain_material) {
			terrain_material->set("world_background", 0);
		}
		t->set("data_directory", dir);
		Object *data = t->get("data");
		if (!data) {
			note("terrain: Terrain3D did not start its data (the scene must be built inside a running tree); left out");
			root->remove_child(t);
			memdelete(t);
			return out;
		}
		Array images;
		images.push_back(img);
		images.push_back(Variant());
		images.push_back(Variant());
		data->call("import_images", images, Vector3(at.x - size * 0.5, 0.0, at.z - size * 0.5), at.y, 1.0);
		data->call("save_directory", dir);
		const String slot = p_t.get("slot", "ground");
		// A slot may carry its own surface for the terrain ({"shader": "terrain", "globals", "fragment", "params",
		// "textures"}): Terrain3D keeps its vertex stage and its height lookups, and the slot's code decides the
		// surface from the place in the world and the ground's slope.
		const Dictionary own = dict(material_specs, slot.utf8().get_data());
		const bool own_surface = String(own.get("shader", "")) == "terrain";
		if (own_surface) {
			out["surface"] = own_terrain_surface(terrain_material, own, slot);
		}
		// Otherwise one ground texture from the slot's own maps. Terrain3D mixes more by painted control maps; none are painted here.
		const Dictionary maps = dict(dict(material_specs, slot.utf8().get_data()), "maps");
		Ref<Texture2D> albedo = maps.has("albedo") ? ResourceLoader::load(maps["albedo"]) : Ref<Resource>();
		Ref<Texture2D> normal = maps.has("normal") ? ResourceLoader::load(maps["normal"]) : Ref<Resource>();
		Object *assets = t->get("assets");
		if (albedo.is_valid() && assets && ClassDB::class_exists("Terrain3DTextureAsset")) {
			Ref<Resource> tex = Object::cast_to<Resource>(ClassDB::instantiate("Terrain3DTextureAsset"));
			tex->set("name", slot);
			tex->set("albedo_texture", albedo);
			if (normal.is_valid()) {
				tex->set("normal_texture", normal);
			}
			const double tile = dict(material_specs, slot.utf8().get_data()).get("tile_m", 2.0);
			tex->set("uv_scale", 1.0 / (10.0 * MAX(tile, 0.01))); // Terrain3D: 0.1 repeats the texture every metre
			assets->call("set_texture_asset", 0, tex);
			if (int(assets->call("get_texture_count")) > 0) {
				out["texture"] = slot;
			} else {
				note(vformat("terrain: Terrain3D did not take the texture of slot '%s'; it shows its own checker", slot));
			}
		} else if (!own_surface) {
			note(vformat("terrain: slot '%s' has no albedo texture; Terrain3D shows its own checker", slot));
		}
		terrain = t;
		terrain_box = AABB(Vector3(at.x - size * 0.5, -10000.0, at.z - size * 0.5), Vector3(size, 20000.0, size));
		out["regions"] = data->call("get_region_count");
		out["region_size"] = t->call("get_region_size");
		out["height_range_m"] = data->call("get_height_range");
		out["data"] = dir;
		Array checks;
		const Array asked = p_t.get("checks", Array());
		for (int i = 0; i < asked.size(); i++) {
			const Array p = asked[i];
			if (p.size() >= 2) {
				checks.push_back(data->call("get_height", Vector3(p[0], 0.0, p[1])));
			}
		}
		out["heights_m"] = checks;
		out["version"] = t->call("get_version");
		return out;
	}

	Dictionary make_voxels(const Dictionary &p_v) {
		Dictionary out;
		Node3D *v = Object::cast_to<Node3D>(make("VoxelTerrain", "module voxel"));
		if (!v) {
			return out;
		}
		const double voxel = p_v.get("voxel_m", 0.5);
		const Vector3 size = v3(p_v.get("size_m", Variant()));
		const Vector3 at = v3(p_v.get("at", Variant()));
		const Vector3i cells(Math::round(size.x / voxel), Math::round(size.y / voxel), Math::round(size.z / voxel));
		Ref<Resource> gen;
		if (p_v.has("heights")) {
			const Dictionary rec = p_v["heights"];
			Ref<Image> img = heights(rec, "voxels");
			if (img.is_null()) {
				memdelete(v);
				return out;
			}
			const double low = rec.get("low_m", 0.0);
			const double high = MAX(double(rec.get("high_m", 1.0)), low + 0.001);
			// The generator reads the picture as 0-1 of a height range, in voxels.
			for (int y = 0; y < img->get_height(); y++) {
				for (int x = 0; x < img->get_width(); x++) {
					img->set_pixel(x, y, Color((img->get_pixel(x, y).r - low) / (high - low), 0, 0));
				}
			}
			gen = Object::cast_to<Resource>(ClassDB::instantiate("VoxelGeneratorImage"));
			gen->set("image", img);
			gen->set("height_start", low / voxel);
			gen->set("height_range", (high - low) / voxel);
			out["ground"] = "height field";
		} else {
			gen = Object::cast_to<Resource>(ClassDB::instantiate("VoxelGeneratorFlat"));
			gen->set("height", double(p_v.get("ground_m", size.y * 0.5)) / voxel);
			out["ground"] = "flat";
		}
		gen->set("channel", 1); // VoxelBuffer::CHANNEL_SDF: smooth ground, not blocks
		v->set_name("VoxelGround");
		v->set("generator", gen);
		v->set("mesher", ClassDB::instantiate("VoxelMesherTransvoxel"));
		v->set("bounds", AABB(Vector3(), Vector3(cells)));
		const int reach = MIN(1024, MAX(cells.x, MAX(cells.y, cells.z)) + 16);
		v->set("max_view_distance", reach);
		v->set("material_override", material(p_v.get("slot", "ground")));
		v->set_scale(Vector3(voxel, voxel, voxel));
		v->set_position(at + Vector3(-size.x * 0.5, 0.0, -size.z * 0.5));
		adopt(root, v);
		// Loads and keeps the whole block: it is bounded, so nothing streams in and out behind the player.
		Node3D *viewer = Object::cast_to<Node3D>(ClassDB::instantiate("VoxelViewer"));
		viewer->set_name("Viewer");
		viewer->set("view_distance", reach);
		viewer->set_position(Vector3(cells) * 0.5);
		adopt(v, viewer);
		ClawkuVoxelEdits *edits = memnew(ClawkuVoxelEdits);
		edits->set_name("Edits");
		Array list;
		const Array given = p_v.get("edits", Array());
		for (int i = 0; i < given.size(); i++) {
			Dictionary e = given[i];
			e["at"] = v3(e.get("at", Variant()));
			if (e.has("size_m")) {
				e["size_m"] = v3(e["size_m"]);
			}
			list.push_back(e);
		}
		edits->set_edits(list);
		adopt(v, edits);
		out["cells"] = Vector3(cells);
		out["voxel_m"] = voxel;
		out["edits"] = list.size();
		return out;
	}

	Dictionary make_physics(const Dictionary &p_p) {
		Dictionary out;
		const Array bodies = p_p.get("bodies", Array());
		Node3D *holder = memnew(Node3D);
		holder->set_name("Bodies");
		adopt(root, holder);
		for (int i = 0; i < bodies.size(); i++) {
			const Dictionary b = bodies[i];
			RigidBody3D *body = memnew(RigidBody3D);
			body->set_name(String(b.get("id", vformat("body%d", i))));
			body->set_position(v3(b.get("at", Variant())));
			body->set_rotation_degrees(Vector3(0, double(b.get("yaw", 0.0)), 0));
			body->set_mass(double(b.get("mass_kg", 1.0)));
			body->set_linear_velocity(v3(b.get("velocity", Variant())));
			Ref<PhysicsMaterial> pm;
			pm.instantiate();
			pm->set_friction(double(b.get("friction", 0.6)));
			pm->set_bounce(double(b.get("bounce", 0.0)));
			body->set_physics_material_override(pm);
			adopt(holder, body);
			CollisionShape3D *cs = memnew(CollisionShape3D);
			cs->set_name("Shape");
			MeshInstance3D *mi = memnew(MeshInstance3D);
			mi->set_name("Mesh");
			if (b.has("box")) {
				const Vector3 size = v3(b["box"]);
				Ref<BoxShape3D> s;
				s.instantiate();
				s->set_size(size);
				cs->set_shape(s);
				Ref<BoxMesh> m;
				m.instantiate();
				m->set_size(size);
				mi->set_mesh(m);
			} else if (b.has("sphere")) {
				const double r = b["sphere"];
				Ref<SphereShape3D> s;
				s.instantiate();
				s->set_radius(r);
				cs->set_shape(s);
				Ref<SphereMesh> m;
				m.instantiate();
				m->set_radius(r);
				m->set_height(r * 2.0);
				mi->set_mesh(m);
			} else {
				const Array c = b.get("cyl", Array());
				const double d = c.size() > 0 ? double(c[0]) : 1.0;
				const double h = c.size() > 1 ? double(c[1]) : 1.0;
				Ref<CylinderShape3D> s;
				s.instantiate();
				s->set_radius(d * 0.5);
				s->set_height(h);
				cs->set_shape(s);
				Ref<CylinderMesh> m;
				m.instantiate();
				m->set_top_radius(d * 0.5);
				m->set_bottom_radius(d * 0.5);
				m->set_height(h);
				mi->set_mesh(m);
			}
			mi->set_material_override(material(b.get("slot", "ground")));
			adopt(body, cs);
			adopt(body, mi);
		}
		const String engine = GLOBAL_GET("physics/3d/physics_engine");
		const double gravity = GLOBAL_GET("physics/3d/default_gravity");
		out["bodies"] = bodies.size();
		out["engine"] = engine;
		out["gravity"] = gravity;
		if (engine != "Jolt Physics") {
			note(vformat("physics: the project runs '%s', not Jolt Physics (project setting physics/3d/physics_engine)", engine));
		}
		if (Math::abs(gravity - double(p_p.get("gravity", 9.81))) > 0.001) {
			note(vformat("physics: the project's gravity is %.3f, the scene asks for %.3f (project setting physics/3d/default_gravity)", gravity, double(p_p.get("gravity", 9.81))));
		}
		return out;
	}

	Dictionary make_effects(const Array &p_effects) {
		Dictionary out;
		int made = 0;
		Array names;
		for (int i = 0; i < p_effects.size(); i++) {
			const Dictionary e = p_effects[i];
			const String path = e.get("effect", "");
			Ref<Resource> effect = ClassDB::class_exists("EffekseerEffect") ? ResourceLoader::load(path) : Ref<Resource>();
			if (effect.is_null() || !effect->is_class("EffekseerEffect")) {
				note(ClassDB::class_exists("EffekseerEffect") ? vformat("effects: %s could not be read as an Effekseer effect; left out", path) : String("this engine build has no Effekseer (module effekseer): the effects are left out"));
				continue;
			}
			Node3D *emitter = Object::cast_to<Node3D>(ClassDB::instantiate("EffekseerEmitter3D"));
			emitter->set_name(String(e.get("id", vformat("effect%d", i))));
			emitter->set_position(v3(e.get("at", Variant())));
			const double scale = e.get("scale", 1.0);
			emitter->set_scale(Vector3(scale, scale, scale));
			emitter->set("effect", effect);
			emitter->set("autoplay", true);
			Node3D *holder = Object::cast_to<Node3D>(root->get_node_or_null(NodePath("Effects")));
			if (!holder) {
				holder = memnew(Node3D);
				holder->set_name("Effects");
				adopt(root, holder);
			}
			adopt(holder, emitter);
			// What the effect file asks for and the project does not have shows as nothing; say so instead.
			const Dictionary subs = effect->call("get_subresources");
			for (const Variant *k = subs.next(nullptr); k; k = subs.next(k)) {
				if (Variant(subs[*k]).get_type() == Variant::NIL || !Variant(subs[*k]).operator Object *()) {
					note(vformat("effects: %s refers to %s, which is not in the project; that part of the effect will not show", path.get_file(), String(*k)));
				}
			}
			names.push_back(emitter->get_name());
			made++;
		}
		out["emitters"] = made;
		out["ids"] = names;
		return out;
	}

	Dictionary make_navigation(const Dictionary &p_n, bool p_has_voxels) {
		Dictionary out;
		const Dictionary agent = dict(p_n, "agent");
		const double radius = agent.get("radius_m", 0.4);
		const double height = agent.get("height_m", 1.8);
		const double cell = p_n.get("cell_m", 0.2);
		Ref<NavigationMesh> mesh;
		mesh.instantiate();
		mesh->set_cell_size(cell);
		mesh->set_cell_height(cell);
		mesh->set_agent_radius(Math::ceil(radius / cell) * cell);
		mesh->set_agent_height(Math::ceil(height / cell) * cell);
		mesh->set_agent_max_climb(Math::floor(double(agent.get("max_step_m", 0.35)) / cell) * cell);
		mesh->set_agent_max_slope(double(agent.get("max_slope_deg", 40.0)));
		mesh->set_parsed_geometry_type(NavigationMesh::PARSED_GEOMETRY_STATIC_COLLIDERS);
		mesh->set_source_geometry_mode(NavigationMesh::SOURCE_GEOMETRY_ROOT_NODE_CHILDREN);
		AABB box;
		const Array bounds = p_n.get("bounds", Array());
		if (bounds.size() == 2) {
			const Vector3 lo = v3(bounds[0]);
			box = AABB(lo, v3(bounds[1]) - lo);
			mesh->set_filter_baking_aabb(box);
		}
		NavigationRegion3D *region = memnew(NavigationRegion3D);
		region->set_name("Navigation");
		adopt(root, region);
		Ref<NavigationMeshSourceGeometryData3D> source;
		source.instantiate();
		NavigationServer3D *ns = NavigationServer3D::get_singleton();
		ns->parse_source_geometry_data(mesh, source, root);
		if (terrain) {
			// Terrain3D makes its collision when the game runs; its surface is handed to the bake directly.
			const AABB area = bounds.size() == 2 ? box : terrain_box;
			const PackedVector3Array faces = terrain->call("generate_nav_mesh_source_geometry", area, false);
			if (!faces.is_empty()) {
				source->add_faces(faces, Transform3D());
			}
			out["terrain_triangles"] = faces.size() / 3;
		}
		if (p_has_voxels) {
			note("navigation: the voxel ground is not part of the navigation mesh (its surface exists only while the game runs)");
		}
		ns->bake_from_source_geometry_data(mesh, source);
		region->set_navigation_mesh(mesh);
		const Vector<Vector3> verts = mesh->get_vertices();
		double area = 0.0;
		for (int i = 0; i < mesh->get_polygon_count(); i++) {
			const Vector<int> poly = mesh->get_polygon(i);
			for (int k = 2; k < poly.size(); k++) {
				area += 0.5 * (verts[poly[k - 1]] - verts[poly[0]]).cross(verts[poly[k]] - verts[poly[0]]).length();
			}
		}
		out["polygons"] = mesh->get_polygon_count();
		out["vertices"] = verts.size();
		out["area_m2"] = area;
		out["cell_m"] = cell;
		if (mesh->get_polygon_count() == 0) {
			note("navigation: the bake found no walkable ground inside the bounds");
		}
		if (Math::abs(double(GLOBAL_GET("navigation/3d/default_cell_size")) - cell) > 0.0001) {
			note(vformat("navigation: the project's navigation cell is %.3f m, the scene's %.3f m (project settings navigation/3d/default_cell_size and default_cell_height)", double(GLOBAL_GET("navigation/3d/default_cell_size")), cell));
		}
		region->set_meta("clawku_paths", p_n.get("paths", Array()));
		const Dictionary crowd = dict(p_n, "crowd");
		const int count = crowd.get("count", 0);
		if (count > 0) {
			Node3D *holder = memnew(Node3D);
			holder->set_name("Crowd");
			adopt(root, holder);
			const Vector3 from = v3(crowd.get("from", Variant()));
			const Vector3 to = v3(crowd.get("to", Variant()));
			const double spread = crowd.get("spread_m", 4.0);
			const double speed = crowd.get("speed", 3.0);
			const int side = int(Math::ceil(Math::sqrt(double(count))));
			const double step = side > 1 ? spread / (side - 1) : 0.0;
			Ref<CapsuleShape3D> shape;
			shape.instantiate();
			shape->set_radius(radius);
			shape->set_height(height);
			Ref<CapsuleMesh> capsule;
			capsule.instantiate();
			capsule->set_radius(radius);
			capsule->set_height(height);
			for (int i = 0; i < count; i++) {
				const Vector3 offset((i % side) * step - spread * 0.5 * (side > 1), 0.0, (i / side) * step - spread * 0.5 * (side > 1));
				ClawkuCrowdAgent *walker = memnew(ClawkuCrowdAgent);
				walker->set_name(vformat("Walker%d", i));
				walker->set_position(from + offset);
				walker->set_target(to + offset);
				walker->set_speed(speed);
				walker->set_collision_layer(2); // walkers stand on the world and keep apart by avoidance, not by pushing
				walker->set_collision_mask(1);
				adopt(holder, walker);
				CollisionShape3D *cs = memnew(CollisionShape3D);
				cs->set_name("Shape");
				cs->set_shape(shape);
				cs->set_position(Vector3(0, height * 0.5, 0));
				adopt(walker, cs);
				MeshInstance3D *mi = memnew(MeshInstance3D);
				mi->set_name("Mesh");
				mi->set_mesh(capsule);
				mi->set_position(Vector3(0, height * 0.5, 0));
				mi->set_material_override(material(crowd.get("slot", "_default")));
				adopt(walker, mi);
				NavigationAgent3D *na = memnew(NavigationAgent3D);
				na->set_name("Agent");
				na->set_radius(radius);
				na->set_height(height);
				na->set_max_speed(speed);
				na->set_avoidance_enabled(true);
				na->set_path_desired_distance(MAX(0.5, radius));
				na->set_target_desired_distance(MAX(0.5, radius));
				adopt(walker, na);
			}
			out["walkers"] = count;
		}
		return out;
	}
};

} // namespace

Dictionary clawku_build_world(Node3D *p_root, const String &p_name, const Dictionary &p_world, const Dictionary &p_slot_materials, const Dictionary &p_material_specs, Array &r_notes) {
	Dictionary out;
	WorldBuild b;
	b.root = p_root;
	b.name = p_name;
	b.slot_materials = p_slot_materials;
	b.material_specs = p_material_specs;
	b.notes = &r_notes;
	// Terrain3D starts its data, and the bake reads node positions, only inside a running tree: the scene is put
	// under the tree's root for the build and taken out again before it is handed back.
	SceneTree *tree = SceneTree::get_singleton();
	if (!tree || !tree->get_root()) {
		r_notes.push_back("world: no scene tree is running, so the world was not built");
		return out;
	}
	tree->get_root()->add_child(p_root);
	if (!p_root->is_inside_tree()) {
		tree->get_root()->remove_child(p_root);
		r_notes.push_back("world: the scene tree has not started yet (build from a running frame, not from a script's start-up), so the world was not built");
		return out;
	}
	if (p_world.has("terrain")) {
		out["terrain"] = b.make_terrain(p_world["terrain"]);
	}
	if (p_world.has("voxels")) {
		out["voxels"] = b.make_voxels(p_world["voxels"]);
	}
	if (p_world.has("physics")) {
		out["physics"] = b.make_physics(p_world["physics"]);
	}
	if (p_world.has("navigation")) {
		out["navigation"] = b.make_navigation(p_world["navigation"], p_world.has("voxels"));
	}
	if (p_world.has("effects")) {
		out["effects"] = b.make_effects(p_world["effects"]);
	}
	tree->get_root()->remove_child(p_root);
	return out;
}
