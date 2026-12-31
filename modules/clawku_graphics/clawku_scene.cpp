/**************************************************************************/
/*  clawku_scene.cpp                                                      */
/**************************************************************************/

// Whole procedural scenes and their diagnostic views, built natively (ClawkuGraphics::build_scene, apply_view).
//
// A scene description lists assets (each a clawku-plan/1 file placed in the world), materials per slot, a semantic
// lighting rig and an optional ground. Every plan part becomes one ArrayMesh drawn by a MultiMeshInstance3D
// (transform, tint and four shader numbers per instance); collision boxes become a StaticBody3D, plan lights
// OmniLight3D nodes, and the rig a WorldEnvironment with its key, fill and rim lights. Plan space is metres,
// +Y up, front +Z: the engine's own, so nothing is converted.

#include "clawku_graphics.h"
#include "clawku_screen_pass.h"
#include "clawku_world.h"

#include "core/io/file_access.h"
#include "core/io/json.h"
#include "core/io/resource_loader.h"
#include "scene/3d/light_3d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/multimesh_instance_3d.h"
#include "scene/3d/physics/collision_shape_3d.h"
#include "scene/3d/physics/static_body_3d.h"
#include "scene/3d/world_environment.h"
#include "scene/main/viewport.h"
#include "scene/resources/3d/box_shape_3d.h"
#include "scene/resources/compositor.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "scene/resources/3d/sky_material.h"
#include "scene/resources/environment.h"
#include "scene/resources/material.h"
#include "scene/resources/multimesh.h"
#include "scene/resources/shader.h"
#include "scene/resources/sky.h"
#include "servers/rendering/rendering_server.h"

namespace {

const char *SURFACE = "res://addons/clawku/procgen/pg_surface.gdshader";
const char *SURFACE_SOFT = "res://addons/clawku/procgen/pg_surface_soft.gdshader";
const char *WINDOW = "res://addons/clawku/procgen/pg_window.gdshader";
const char *SHEET = "res://addons/clawku/procgen/pg_sheet.gdshader";

Color col(const Variant &p_v, const Color &p_fallback) {
	if (p_v.get_type() == Variant::ARRAY) {
		const Array a = p_v;
		if (a.size() >= 3) {
			return Color(a[0], a[1], a[2]);
		}
	}
	return p_fallback;
}

Vector3 vec(const Variant &p_v, const Vector3 &p_fallback = Vector3()) {
	if (p_v.get_type() == Variant::ARRAY) {
		const Array a = p_v;
		if (a.size() >= 3) {
			return Vector3(a[0], a[1], a[2]);
		}
	}
	return p_fallback;
}

double num(const Dictionary &p_d, const char *p_key, double p_fallback) {
	return p_d.has(p_key) ? double(p_d[p_key]) : p_fallback;
}

Dictionary sub(const Dictionary &p_d, const char *p_key) {
	return p_d.has(p_key) && p_d[p_key].get_type() == Variant::DICTIONARY ? Dictionary(p_d[p_key]) : Dictionary();
}

Variant shader_value(const Variant &p_v) {
	if (p_v.get_type() == Variant::ARRAY && Array(p_v).size() == 3) {
		return col(p_v, Color());
	}
	return p_v;
}

Ref<Texture2D> texture(const Variant &p_path) {
	if (p_path.get_type() == Variant::STRING) {
		const String path = p_path;
		if (path.begins_with("res://") && ResourceLoader::exists(path)) {
			return ResourceLoader::load(path);
		}
	}
	return Ref<Texture2D>();
}

struct SceneBuild {
	const ClawkuGraphics *graphics = nullptr;
	String method;
	Array notes;
	Dictionary counts;
	double uv_min = 1e9;
	double uv_max = 0.0;
	int64_t uv_degenerate = 0;
	int64_t uv_triangles = 0;
	double solid_volume = 0.0;
	HashMap<String, Ref<ShaderMaterial>> mats;

	void count(const char *p_key, int64_t p_add) {
		counts[p_key] = int64_t(counts.get(p_key, 0)) + p_add;
	}

	Ref<Material> material(const String &p_slot) const {
		if (mats.has(p_slot)) {
			return mats[p_slot];
		}
		return mats["_default"];
	}

	void materials(const Dictionary &p_mats) {
		static const char *window_keys[] = { "room_depth", "energy", "dirt", "outside_view", "curtains", "sky_top", "sky_horizon", "glass_tint" };
		static const char *surface_keys[] = { "base_color", "roughness", "metallic", "normal_strength", "tile_m", "damp_height", "damp", "streaks", "dirt",
			"wear_tone", "wet", "emission", "emission_energy", "use_instance_glow", "crease", "thin" };
		for (const Variant *slot = p_mats.next(nullptr); slot; slot = p_mats.next(slot)) {
			const Dictionary m = p_mats[*slot];
			Ref<ShaderMaterial> sm;
			sm.instantiate();
			if (String(m.get("shader", "surface")) == "window") {
				sm->set_shader(ResourceLoader::load(WINDOW));
				for (const char *k : window_keys) {
					if (m.has(k)) {
						sm->set_shader_parameter(k, shader_value(m[k]));
					}
				}
			} else if (String(m.get("shader", "surface")) == "custom") {
				// A shader the agent wrote for this slot (vertex and pixel stage). One that does not compile is
				// said and the plain surface stands in, so the scene still builds.
				const String code = m.get("code", "");
				const Dictionary verdict = graphics->compile_shader(code, String());
				if (bool(verdict.get("ok", false))) {
					Ref<Shader> sh;
					sh.instantiate();
					sh->set_code(code);
					sm->set_shader(sh);
					const Dictionary params = sub(m, "params");
					for (const Variant *k = params.next(nullptr); k; k = params.next(k)) {
						sm->set_shader_parameter(String(*k), shader_value(params[*k]));
					}
					const Dictionary textures = sub(m, "textures");
					for (const Variant *k = textures.next(nullptr); k; k = textures.next(k)) {
						sm->set_shader_parameter(String(*k), texture(textures[*k]));
					}
					count("custom_shaders", 1);
				} else {
					notes.push_back(vformat("Slot '%s': its custom shader does not compile (line %d: %s); the plain surface stands in.", String(*slot), int(verdict.get("line", 0)), String(verdict.get("message", ""))));
					sm->set_shader(ResourceLoader::load(SURFACE));
				}
			} else if (String(m.get("shader", "surface")) == "sheet") {
				static const char *sheet_keys[] = { "cols", "rows", "energy", "roughness" };
				sm->set_shader(ResourceLoader::load(SHEET));
				sm->set_shader_parameter("sheet", texture(sub(m, "maps").get("albedo", Variant())));
				for (const char *k : sheet_keys) {
					if (m.has(k)) {
						sm->set_shader_parameter(k, double(m[k]));
					}
				}
			} else {
				sm->set_shader(ResourceLoader::load(bool(m.get("soft", false)) ? SURFACE_SOFT : SURFACE));
				const Dictionary maps = sub(m, "maps");
				const Ref<Texture2D> albedo = texture(maps.get("albedo", Variant()));
				sm->set_shader_parameter("use_maps", albedo.is_valid());
				if (albedo.is_valid()) {
					sm->set_shader_parameter("albedo_tex", albedo);
					sm->set_shader_parameter("normal_tex", texture(maps.get("normal", Variant())));
					sm->set_shader_parameter("orm_tex", texture(maps.get("orm", Variant())));
				}
				for (const char *k : surface_keys) {
					if (m.has(k)) {
						sm->set_shader_parameter(k, shader_value(m[k]));
					}
				}
			}
			sm->set_name(String(*slot));
			mats[String(*slot)] = sm;
		}
		if (!mats.has("_default")) {
			Ref<ShaderMaterial> d;
			d.instantiate();
			d->set_shader(ResourceLoader::load(SURFACE));
			mats["_default"] = d;
		}
	}

	void dir_light(Node3D *p_root, const String &p_name, const Dictionary &p_d, bool p_shadows) {
		DirectionalLight3D *l = memnew(DirectionalLight3D);
		l->set_name(p_name);
		l->set_rotation_degrees(Vector3(num(p_d, "pitch", -40.0), num(p_d, "yaw", 30.0), 0));
		l->set_color(col(p_d.get("color", Variant()), Color(1, 1, 1)));
		l->set_param(Light3D::PARAM_ENERGY, num(p_d, "energy", 1.0));
		l->set_shadow(p_shadows && bool(p_d.get("shadows", true)));
		if (!p_shadows) {
			// A fill or rim light is not a second sun: the sky must not draw a disc for it (it showed as a dull smudge).
			l->set_sky_mode(DirectionalLight3D::SKY_MODE_LIGHT_ONLY);
		}
		l->set_param(Light3D::PARAM_SIZE, num(p_d, "softness_deg", 1.0));
		l->set_param(Light3D::PARAM_SHADOW_MAX_DISTANCE, num(p_d, "shadow_distance_m", 160.0));
		p_root->add_child(l);
	}

	// Full-screen passes written by the agent (GLSL), in order. A pass that does not compile is left out and said.
	void screen_passes(Node3D *p_root, const Array &p_passes) {
		WorldEnvironment *we = Object::cast_to<WorldEnvironment>(p_root->get_node_or_null(NodePath("Environment")));
		if (!we || p_passes.is_empty()) {
			return;
		}
		if (method != "forward_plus") {
			notes.push_back(vformat("%d screen pass(es) left out: they need the Forward+ renderer.", p_passes.size()));
			return;
		}
		TypedArray<CompositorEffect> effects;
		for (int i = 0; i < p_passes.size(); i++) {
			const Dictionary d = p_passes[i];
			const String name = d.get("name", vformat("pass_%d", i));
			const String code = d.get("glsl", "");
			const Dictionary verdict = ClawkuScreenPass::check(code);
			if (!bool(verdict.get("ok", false))) {
				notes.push_back(vformat("Screen pass '%s' left out: line %d: %s", name, int(verdict.get("line", 0)), String(verdict.get("message", ""))));
				continue;
			}
			Ref<ClawkuScreenPass> pass;
			pass.instantiate();
			pass->set_name(name);
			pass->set_code(code);
			const Array values = d.get("params", Array());
			for (int k = 0; k < 4 && k < values.size(); k++) {
				const Array v = values[k];
				if (v.size() == 4) {
					pass->set_param(k, Vector4(v[0], v[1], v[2], v[3]));
				}
			}
			if (d.has("time")) {
				pass->set_fixed_time(d["time"]);
			}
			effects.push_back(pass);
			count("screen_passes", 1);
		}
		if (effects.is_empty()) {
			return;
		}
		Ref<Compositor> compositor;
		compositor.instantiate();
		compositor->set_compositor_effects(effects);
		we->set_compositor(compositor);
	}

	void lighting(Node3D *p_root, const Dictionary &p_l) {
		const bool forward = method == "forward_plus";
		WorldEnvironment *we = memnew(WorldEnvironment);
		we->set_name("Environment");
		Ref<Environment> e;
		e.instantiate();
		const Dictionary sky = sub(p_l, "sky");
		Ref<ProceduralSkyMaterial> sm;
		sm.instantiate();
		sm->set_sky_top_color(col(sky.get("top", Variant()), Color(0.3, 0.5, 0.85)));
		sm->set_sky_horizon_color(col(sky.get("horizon", Variant()), Color(0.7, 0.8, 0.9)));
		sm->set_ground_horizon_color(col(sky.get("horizon", Variant()), Color(0.7, 0.8, 0.9)));
		sm->set_ground_bottom_color(col(sky.get("ground", Variant()), Color(0.2, 0.2, 0.22)));
		sm->set_energy_multiplier(num(sky, "energy", 1.0));
		Ref<Sky> s;
		s.instantiate();
		s->set_material(sm);
		e->set_sky(s);
		e->set_background(Environment::BG_SKY);
		const Dictionary amb = sub(p_l, "ambient");
		// A colour, not the sky, lights the shadows: on the Compatibility renderer the sky's own energy is ignored.
		e->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
		e->set_ambient_light_color(col(amb.get("color", Variant()), Color(0.5, 0.55, 0.65)));
		e->set_ambient_light_energy(num(amb, "energy", 0.5));
		e->set_reflection_source(Environment::REFLECTION_SOURCE_SKY);
		const String tonemap = p_l.get("tonemap", "aces");
		e->set_tonemapper(tonemap == "filmic" ? Environment::TONE_MAPPER_FILMIC : (tonemap == "linear" ? Environment::TONE_MAPPER_LINEAR : Environment::TONE_MAPPER_ACES));
		e->set_tonemap_white(num(p_l, "white", 6.0));
		e->set_tonemap_exposure(Math::pow(2.0, num(p_l, "exposure_ev", 0.0)));
		const Dictionary fog = sub(p_l, "fog");
		if (num(fog, "density", 0.0) > 0.0) {
			e->set_fog_enabled(true);
			e->set_fog_light_color(col(fog.get("color", Variant()), Color(0.5, 0.6, 0.7)));
			e->set_fog_density(num(fog, "density", 0.01));
			e->set_fog_sky_affect(num(fog, "sky_affect", 0.4));
			e->set_fog_height(num(fog, "height_m", 0.0));
			e->set_fog_height_density(num(fog, "height_density", 0.0));
			if (bool(fog.get("volumetric", false))) {
				if (forward) {
					e->set_volumetric_fog_enabled(true);
					e->set_volumetric_fog_density(num(fog, "density", 0.01) * 1.5);
					e->set_volumetric_fog_albedo(col(fog.get("color", Variant()), Color(0.5, 0.6, 0.7)));
				} else {
					notes.push_back("Volumetric fog needs the Forward+ renderer; depth fog is used instead.");
				}
			}
		}
		const Dictionary glow = sub(p_l, "glow");
		if (num(glow, "intensity", 0.0) > 0.0) {
			e->set_glow_enabled(true);
			e->set_glow_intensity(num(glow, "intensity", 0.5));
			e->set_glow_hdr_bleed_threshold(num(glow, "threshold", 1.0));
			e->set_glow_bloom(num(glow, "bloom", 0.05));
		}
		if (bool(p_l.get("ssao", false))) {
			e->set_ssao_enabled(true);
			e->set_ssao_radius(num(p_l, "ssao_radius_m", 1.0));
			e->set_ssao_intensity(num(p_l, "ssao_intensity", 2.0));
			if (method == "mobile") {
				notes.push_back("Ambient occlusion is not available on the Mobile renderer.");
			}
		}
		if (bool(p_l.get("ssr", false))) {
			if (forward) {
				e->set_ssr_enabled(true);
			} else {
				notes.push_back("Screen-space reflections need the Forward+ renderer; sky reflections are used instead.");
			}
		}
		if (String(p_l.get("gi", "none")) == "sdfgi") {
			if (forward) {
				e->set_sdfgi_enabled(true);
				// How strongly bounced light counts: once settled it can lift shade well past what the other engine shows.
				e->set_sdfgi_energy(num(p_l, "gi_energy", 1.0));
			} else {
				notes.push_back("SDFGI needs the Forward+ renderer; ambient colour and fill lights stand in for bounced light.");
			}
		}
		const Dictionary grade = sub(p_l, "grade");
		if (!grade.is_empty()) {
			e->set_adjustment_enabled(true);
			e->set_adjustment_saturation(num(grade, "saturation", 1.0));
			e->set_adjustment_contrast(num(grade, "contrast", 1.0));
			e->set_adjustment_brightness(num(grade, "brightness", 1.0));
		}
		we->set_environment(e);
		p_root->add_child(we);
		static const char *lights[] = { "key", "fill", "rim" };
		for (int i = 0; i < 3; i++) {
			if (p_l.has(lights[i]) && p_l[lights[i]].get_type() == Variant::DICTIONARY) {
				dir_light(p_root, String(lights[i]).capitalize(), p_l[lights[i]], i == 0);
			}
		}
	}

	void ground(Node3D *p_root, const Dictionary &p_g) {
		Array size = p_g.get("size", Array());
		if (size.size() < 2) {
			size = Array();
			size.push_back(200);
			size.push_back(200);
		}
		MeshInstance3D *mi = memnew(MeshInstance3D);
		mi->set_name("Ground");
		Ref<PlaneMesh> pm;
		pm.instantiate();
		pm->set_size(Vector2(size[0], size[1]));
		mi->set_mesh(pm);
		mi->set_material_override(material(p_g.get("slot", "ground")));
		p_root->add_child(mi);
		StaticBody3D *body = memnew(StaticBody3D);
		body->set_name("GroundBody");
		CollisionShape3D *cs = memnew(CollisionShape3D);
		Ref<BoxShape3D> shape;
		shape.instantiate();
		shape->set_size(Vector3(size[0], 1.0, size[1]));
		cs->set_shape(shape);
		cs->set_position(Vector3(0, -0.5, 0));
		body->add_child(cs);
		p_root->add_child(body);
	}

	Ref<ArrayMesh> soup(const Dictionary &p_buffers) {
		// Plain triangles from the plan (a folded sheet): three vertices each, faced along their normal.
		const Array pv = p_buffers.get("vertices", Array());
		const Array pn = p_buffers.get("normals", Array());
		const Array pu = p_buffers.get("uv", Array());
		const Array pu2 = p_buffers.get("uv2", Array());
		PackedVector3Array vs, ns;
		PackedVector2Array us, u2s;
		const int n = pv.size() / 9;
		for (int t = 0; t < n; t++) {
			Vector3 v[3], nn[3];
			Vector2 u[3], u2[3];
			for (int k = 0; k < 3; k++) {
				const int i = t * 3 + k;
				v[k] = Vector3(pv[i * 3], pv[i * 3 + 1], pv[i * 3 + 2]);
				nn[k] = Vector3(pn[i * 3], pn[i * 3 + 1], pn[i * 3 + 2]);
				u[k] = Vector2(pu[i * 2], pu[i * 2 + 1]);
				u2[k] = Vector2(pu2[i * 2], pu2[i * 2 + 1]);
			}
			const bool turn = (v[1] - v[0]).cross(v[2] - v[0]).dot(nn[0]) > 0.0; // front faces wind clockwise here
			static const int same[3] = { 0, 1, 2 }, swapped[3] = { 0, 2, 1 };
			const int *order = turn ? swapped : same;
			for (int k = 0; k < 3; k++) {
				vs.push_back(v[order[k]]);
				ns.push_back(nn[order[k]]);
				us.push_back(u[order[k]]);
				u2s.push_back(u2[order[k]]);
			}
		}
		return graphics->mesh_from_buffers(vs, ns, us, PackedInt32Array(), u2s, PackedColorArray(), true);
	}

	Ref<ArrayMesh> mesh(const Dictionary &p_part, int64_t &r_triangles) {
		const Vector3 size = vec(p_part["size"]);
		const String kind = p_part.get("shape", "box");
		Ref<ArrayMesh> m;
		if (kind == "solid") {
			// A shape cut and joined from simple solids, worked out here by the engine (clawku_solid.cpp).
			const Dictionary made = graphics->solid(p_part.get("tree", Dictionary()));
			m = made.get("mesh", Ref<ArrayMesh>());
			if (m.is_null()) {
				notes.push_back(vformat("A solid part could not be made (%s); a small box stands in.", String(made.get("error", "no mesh"))));
				m = graphics->box(Vector3(0.1, 0.1, 0.1), 0.0, 0);
			} else {
				count("solid_parts", 1);
				solid_volume += double(made.get("volume_m3", 0.0));
			}
		} else if (kind == "mesh") {
			m = soup(p_part);
			if (m.is_null()) {
				notes.push_back("A mesh part's buffers do not make a mesh; a small box stands in.");
				m = graphics->box(Vector3(0.1, 0.1, 0.1), 0.0, 0);
			}
		} else if (kind == "cyl") {
			m = graphics->cylinder(size, num(p_part, "bevel", 0.0), int(num(p_part, "sides", 12)));
		} else if (kind == "pane") {
			r_triangles = 2;
			return graphics->pane(size);
		} else {
			m = graphics->box(size, num(p_part, "bevel", 0.0), int(num(p_part, "segments", 0)));
		}
		const Dictionary st = graphics->mesh_stats(m);
		r_triangles = st["triangles"];
		uv_triangles += r_triangles;
		uv_degenerate += int64_t(st["degenerate_uv"]);
		if (double(st["uv_scale_max"]) > 0.0) {
			uv_min = MIN(uv_min, double(st["uv_scale_min"]));
			uv_max = MAX(uv_max, double(st["uv_scale_max"]));
		}
		count("native_parts", 1);
		return m;
	}

	Node3D *asset(const Dictionary &p_plan, const Dictionary &p_lod, bool p_lights) {
		Node3D *node = memnew(Node3D);
		HashMap<String, Vector<int>> rows;
		const Array instances = p_plan.get("instances", Array());
		for (int i = 0; i < instances.size(); i++) {
			rows[String(Array(instances[i])[0])].push_back(i);
		}
		const Dictionary parts = sub(p_plan, "parts");
		int index = 0;
		for (const Variant *key = parts.next(nullptr); key; key = parts.next(key)) {
			if (!rows.has(String(*key))) {
				continue;
			}
			const Dictionary part = parts[*key];
			int64_t triangles = 0;
			const Ref<ArrayMesh> m = mesh(part, triangles);
			const Vector<int> &list = rows[String(*key)];
			const int tier = int(num(part, "tier", 1));
			const String kind = part.get("shape", "box");
			const double end = tier == 0 ? 0.0 : tier == 1 ? num(p_lod, "medium_end_m", 150.0) : num(p_lod, "small_end_m", 60.0);
			// What the part is drawn as, from near to far: its own shape, then a plain stand-in beyond detail_end_m (no
			// bevels, half the sides; small parts end before that matters) or the plan's own far forms.
			struct Form {
				double from = 0.0;
				Ref<ArrayMesh> mesh;
			};
			LocalVector<Form> forms;
			forms.push_back({ 0.0, m });
			const double detail_end = num(p_lod, "detail_end_m", 0.0);
			const Array far_forms = part.get("far", Array());
			if (detail_end > 0.0 && tier < 2 && ((kind == "box" && num(part, "bevel", 0.0) > 0.0) || (kind == "cyl" && (num(part, "bevel", 0.0) > 0.0 || int(num(part, "sides", 12)) > 8)))) {
				const Vector3 size = vec(part["size"]);
				forms.push_back({ detail_end, kind == "cyl" ? graphics->cylinder(size, 0.0, MAX(6, int(num(part, "sides", 12)) / 2)) : graphics->box(size, 0.0, 0) });
			}
			for (int f = 0; f < far_forms.size(); f++) {
				const Dictionary form = far_forms[f];
				const double from = num(form, "from_m", 0.0);
				if (from > forms[forms.size() - 1].from && (end <= 0.0 || from < end)) {
					const Ref<ArrayMesh> made = soup(form);
					if (made.is_valid()) {
						forms.push_back({ from, made });
					}
				}
			}
			// The engine picks a form, and leaves out what is behind the camera, for a whole group at once, by the group's
			// nearest edge. An asset as wide as a valley therefore stands in squares of cell_m, each a group of its own.
			const double cell = num(p_lod, "cell_m", 0.0);
			HashMap<Vector2i, Vector<int>> cells;
			for (int k = 0; k < list.size(); k++) {
				const Array r = instances[list[k]];
				cells[cell > 0.0 ? Vector2i(int(Math::floor(double(r[1]) / cell)), int(Math::floor(double(r[3]) / cell))) : Vector2i()].push_back(list[k]);
			}
			int at_cell = 0;
			for (const KeyValue<Vector2i, Vector<int>> &group : cells) {
				Ref<MultiMesh> mm;
				mm.instantiate();
				mm->set_transform_format(MultiMesh::TRANSFORM_3D);
				mm->set_use_colors(true);
				mm->set_use_custom_data(true);
				mm->set_mesh(m);
				mm->set_instance_count(group.value.size());
				for (int k = 0; k < group.value.size(); k++) {
					const Array r = instances[group.value[k]];
					const Basis b = Basis(Vector3(0, 1, 0), Math::deg_to_rad(double(r[4]))) * Basis(Vector3(1, 0, 0), Math::deg_to_rad(double(r[5])));
					mm->set_instance_transform(k, Transform3D(b, Vector3(r[1], r[2], r[3])));
					mm->set_instance_color(k, Color(r[6], r[7], r[8]));
					mm->set_instance_custom_data(k, Color(r[9], r[10], r[11], r[12]));
				}
				const String where = cells.size() > 1 ? vformat("_c%d", at_cell) : String();
				for (uint32_t f = 0; f < forms.size(); f++) {
					Ref<MultiMesh> drawn = mm;
					if (f > 0) {
						drawn = mm->duplicate();
						drawn->set_mesh(forms[f].mesh);
						count("lod_parts", 1);
					}
					MultiMeshInstance3D *mi = memnew(MultiMeshInstance3D);
					mi->set_name(vformat("%s_%s_%d", String(part["slot"]), kind, index) + where + (f == 0 ? String() : f == 1 ? String("_far") : vformat("_far%d", f)));
					mi->set_multimesh(drawn);
					mi->set_material_override(material(part["slot"]));
					mi->set_meta("clawku_part", *key);
					mi->set_meta("clawku_slot", part["slot"]);
					mi->set_meta("clawku_tier", tier);
					if (f > 0) {
						mi->set_meta("clawku_lod", int(f)); // the same pieces drawn another way: not to be counted again
						mi->set_visibility_range_begin(forms[f].from);
					}
					mi->set_visibility_range_end(f + 1 < forms.size() ? forms[f + 1].from : end);
					if (tier == 2 && !bool(part.get("shadow", false))) { // small parts throw none unless they ask for it (a bush, a trunk)
						mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
					}
					node->add_child(mi);
				}
				at_cell++;
				count("draw_calls", 1);
			}
			index++;
			count("parts", 1);
			count("instances", list.size());
			count("triangles", triangles * list.size());
		}
		const Array solids = p_plan.get("collision", Array());
		if (!solids.is_empty()) {
			// Taking a body with many shapes apart costs the square of their number (20 000: 3 s; in bodies of 500: 0.04 s),
			// and each body keeps its own bounds: "Collision", "Collision2", ...
			const int per_body = 500;
			StaticBody3D *body = nullptr;
			for (int k = 0; k < solids.size(); k++) {
				if (k % per_body == 0) {
					body = memnew(StaticBody3D);
					body->set_name(k == 0 ? String("Collision") : vformat("Collision%d", k / per_body + 1));
					node->add_child(body);
				}
				const Array s = solids[k];
				CollisionShape3D *cs = memnew(CollisionShape3D);
				Ref<BoxShape3D> shape;
				shape.instantiate();
				shape->set_size(Vector3(double(s[3]) - double(s[0]), double(s[4]) - double(s[1]), double(s[5]) - double(s[2])));
				cs->set_shape(shape);
				cs->set_position(Vector3(double(s[0]) + double(s[3]), double(s[1]) + double(s[4]), double(s[2]) + double(s[5])) * 0.5);
				body->add_child(cs);
				count("solids", 1);
			}
		}
		if (p_lights) {
			const Array lamps = p_plan.get("lights", Array());
			for (int k = 0; k < lamps.size(); k++) {
				const Dictionary l = lamps[k];
				OmniLight3D *o = memnew(OmniLight3D);
				o->set_name(vformat("Lamp%d", k));
				o->set_position(vec(l["pos"]));
				o->set_color(col(l["color"], Color(1, 1, 1)));
				o->set_param(Light3D::PARAM_ENERGY, num(l, "energy", 1.0));
				o->set_param(Light3D::PARAM_RANGE, num(l, "range", 6.0));
				o->set_shadow(bool(l.get("shadow", false)));
				node->add_child(o);
				count("lights", 1);
			}
		}
		return node;
	}
};

void own(Node *p_node, Node *p_owner) {
	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *c = p_node->get_child(i);
		c->set_owner(p_owner);
		own(c, p_owner);
	}
}

Ref<ShaderMaterial> view_material(const String &p_code) {
	Ref<Shader> sh;
	sh.instantiate();
	sh->set_code(p_code);
	Ref<ShaderMaterial> m;
	m.instantiate();
	m->set_shader(sh);
	return m;
}

const char *UV_VIEW = "shader_type spatial;\nrender_mode unshaded;\nvoid fragment() {\n\tvec2 c = floor(UV * 2.0);\n\tfloat k = mod(c.x + c.y, 2.0);\n\tALBEDO = mix(vec3(0.16), vec3(0.3 + 0.7 * fract(UV.x * 0.125), 0.3 + 0.7 * fract(UV.y * 0.125), 0.9), 0.35 + 0.65 * k);\n}\n";
const char *NORMAL_VIEW = "shader_type spatial;\nrender_mode unshaded;\nvarying vec3 wn;\nvoid vertex() {\n\twn = normalize((MODEL_MATRIX * vec4(NORMAL, 0.0)).xyz);\n}\nvoid fragment() {\n\tALBEDO = normalize(wn) * 0.5 + 0.5;\n}\n";
const char *DEPTH_VIEW = "shader_type spatial;\nrender_mode unshaded;\nuniform float far_m = 120.0;\nvoid fragment() {\n\tALBEDO = vec3(1.0 - clamp(-VERTEX.z / far_m, 0.0, 1.0));\n}\n";

} // namespace

Dictionary ClawkuGraphics::build_scene(const Dictionary &p_scene) const {
	SceneBuild b;
	b.graphics = this;
	b.method = RenderingServer::get_singleton()->get_current_rendering_method();
	static const char *keys[] = { "assets", "parts", "instances", "triangles", "draw_calls", "solids", "lights", "native_parts", "lod_parts", "screen_passes", "solid_parts", "custom_shaders" };
	for (const char *k : keys) {
		b.counts[k] = 0;
	}
	Node3D *root = memnew(Node3D);
	root->set_name(String(p_scene.get("name", "Procgen")));
	b.materials(sub(p_scene, "materials"));
	b.lighting(root, sub(p_scene, "lighting"));
	if (p_scene.has("screen_passes") && p_scene["screen_passes"].get_type() == Variant::ARRAY) {
		b.screen_passes(root, p_scene["screen_passes"]);
	}
	if (p_scene.has("ground") && p_scene["ground"].get_type() == Variant::DICTIONARY) {
		b.ground(root, p_scene["ground"]);
	}
	const Array assets = p_scene.get("assets", Array());
	const Dictionary lod = sub(p_scene, "lod");
	for (int i = 0; i < assets.size(); i++) {
		const Dictionary a = assets[i];
		const String path = a.get("plan", "");
		const Variant parsed = JSON::parse_string(FileAccess::get_file_as_string(path));
		if (parsed.get_type() != Variant::DICTIONARY || String(Dictionary(parsed).get("schema", "")) != "clawku-plan/1") {
			b.notes.push_back(vformat("%s is not a clawku-plan/1 file", path));
			continue;
		}
		const Dictionary plan = parsed;
		Node3D *node = b.asset(plan, lod, bool(a.get("lights", true)));
		node->set_name(String(a.get("id", plan.get("asset", "asset"))));
		node->set_position(vec(a.get("at", Variant())));
		node->set_rotation_degrees(Vector3(0, double(a.get("yaw", 0.0)), 0));
		node->set_meta("clawku_plan", path);
		root->add_child(node);
		b.count("assets", 1);
	}
	own(root, root);
	Dictionary world;
	if (p_scene.has("world") && p_scene["world"].get_type() == Variant::DICTIONARY) {
		Dictionary slot_materials;
		for (const KeyValue<String, Ref<ShaderMaterial>> &kv : b.mats) {
			slot_materials[kv.key] = kv.value;
		}
		world = clawku_build_world(root, root->get_name(), p_scene["world"], slot_materials, sub(p_scene, "materials"), b.notes);
	}
	Dictionary uv;
	uv["scale_min"] = b.uv_max > 0.0 ? b.uv_min : 0.0;
	uv["scale_max"] = b.uv_max;
	uv["degenerate"] = b.uv_degenerate;
	uv["triangles"] = b.uv_triangles;
	Dictionary out;
	out["root"] = root;
	out["counts"] = b.counts;
	out["uv"] = uv;
	out["solid_volume_m3"] = b.solid_volume;
	out["notes"] = b.notes;
	out["world"] = world;
	out["method"] = b.method;
	return out;
}

Dictionary ClawkuGraphics::apply_view(Viewport *p_viewport, Node *p_root, const String &p_view, const String &p_isolate, real_t p_far_m) const {
	static const char *views[] = { "final", "clay", "wireframe", "uv", "normals", "depth", "albedo", "roughness", "lighting" };
	bool known = false;
	for (const char *v : views) {
		known = known || p_view == v;
	}
	Dictionary out;
	if (!known || !p_root || !p_viewport) {
		out["error"] = vformat("unknown view '%s' (one of final, clay, wireframe, uv, normals, depth, albedo, roughness, lighting)", p_view);
		return out;
	}
	int hidden = 0;
	int shown = 0;
	Ref<Material> over;
	if (p_view == "clay") {
		Ref<StandardMaterial3D> s;
		s.instantiate();
		s->set_albedo(Color(0.62, 0.62, 0.62));
		s->set_roughness(0.9);
		over = s;
	} else if (p_view == "uv") {
		over = view_material(UV_VIEW);
	} else if (p_view == "normals") {
		over = view_material(NORMAL_VIEW);
	} else if (p_view == "depth") {
		Ref<ShaderMaterial> d = view_material(DEPTH_VIEW);
		d->set_shader_parameter("far_m", p_far_m);
		over = d;
	} else if (p_view == "wireframe") {
		p_viewport->set_debug_draw(Viewport::DEBUG_DRAW_WIREFRAME);
	}
	const int channel = p_view == "albedo" ? 1 : (p_view == "roughness" ? 2 : (p_view == "lighting" ? 3 : 0));
	const bool flat = p_view == "uv" || p_view == "normals" || p_view == "depth" || p_view == "albedo" || p_view == "roughness" || p_view == "wireframe";
	const TypedArray<Node> geometry = p_root->find_children("*", "GeometryInstance3D", true, false);
	for (int i = 0; i < geometry.size(); i++) {
		GeometryInstance3D *g = Object::cast_to<GeometryInstance3D>(geometry[i]);
		if (!g) {
			continue;
		}
		if (!p_isolate.is_empty() && String(g->get_meta("clawku_slot", g->get_name())) != p_isolate) {
			g->set_visible(false);
			hidden++;
			continue;
		}
		shown++;
		if (over.is_valid()) {
			g->set_material_override(over);
		} else if (channel) {
			Ref<ShaderMaterial> m = g->get_material_override();
			if (m.is_valid() && m->get_shader().is_valid() && m->get_shader()->get_code().contains("pg_surface.gdshaderinc")) {
				m = m->duplicate();
				m->set_shader_parameter("debug_view", channel);
				g->set_material_override(m);
			} else if (channel != 3) {
				Ref<StandardMaterial3D> s;
				s.instantiate();
				s->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
				s->set_albedo(Color(0.05, 0.05, 0.05));
				g->set_material_override(s);
			}
		}
	}
	if (p_view != "final") {
		// A diagnostic view shows the scene itself, without the agent's screen passes.
		const TypedArray<Node> worlds = p_root->find_children("*", "WorldEnvironment", true, false);
		for (int i = 0; i < worlds.size(); i++) {
			WorldEnvironment *we = Object::cast_to<WorldEnvironment>(worlds[i]);
			if (we) {
				we->set_compositor(Ref<Compositor>());
			}
		}
	}
	if (flat) {
		// A flat value view must not be recoloured by the scene's own grade, fog, bloom or lamps.
		const TypedArray<Node> worlds = p_root->find_children("*", "WorldEnvironment", true, false);
		for (int i = 0; i < worlds.size(); i++) {
			WorldEnvironment *we = Object::cast_to<WorldEnvironment>(worlds[i]);
			if (!we || we->get_environment().is_null()) {
				continue;
			}
			Ref<Environment> e = we->get_environment()->duplicate();
			e->set_background(Environment::BG_COLOR);
			e->set_bg_color(Color(0.02, 0.02, 0.03));
			e->set_tonemapper(Environment::TONE_MAPPER_LINEAR);
			e->set_tonemap_exposure(1.0);
			e->set_fog_enabled(false);
			e->set_volumetric_fog_enabled(false);
			e->set_glow_enabled(false);
			e->set_adjustment_enabled(false);
			we->set_environment(e);
		}
		if (channel == 1 || channel == 2) {
			const TypedArray<Node> lights = p_root->find_children("*", "Light3D", true, false);
			for (int i = 0; i < lights.size(); i++) {
				Light3D *l = Object::cast_to<Light3D>(lights[i]);
				if (l) {
					l->set_visible(false);
				}
			}
		}
	}
	out["view"] = p_view;
	out["isolated"] = p_isolate;
	out["hidden"] = hidden;
	out["shown"] = shown;
	out["native"] = true;
	return out;
}
