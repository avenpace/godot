/**************************************************************************/
/*  clawku_graphics.cpp                                                   */
/**************************************************************************/

#include "clawku_graphics.h"
#include "clawku_screen_pass.h"

#include "core/object/class_db.h"
#include "scene/main/viewport.h"
#include "scene/resources/surface_tool.h"
#include "servers/rendering/rendering_server.h"
#include "servers/rendering/shader_language.h"
#include "servers/rendering/shader_preprocessor.h"
#include "servers/rendering/shader_types.h"

namespace {

// Adds triangles with the engine's winding (front faces clockwise) worked out from the normals,
// and UV1 in real metres, flat on each triangle's main direction and measured from the part's corner.
struct PartBuilder {
	Ref<SurfaceTool> st;
	Vector3 half;

	PartBuilder(const Vector3 &p_half) {
		half = p_half;
		st.instantiate();
		st->begin(Mesh::PRIMITIVE_TRIANGLES);
	}

	void tri(const Vector3 *p_v, const Vector3 *p_n, const Vector2 *p_uv = nullptr) {
		const Vector3 out = (p_n[0] + p_n[1] + p_n[2]).normalized();
		int order[3] = { 0, 1, 2 };
		if ((p_v[1] - p_v[0]).cross(p_v[2] - p_v[0]).dot(out) > 0.0) {
			order[1] = 2;
			order[2] = 1;
		}
		Vector2 uv[3];
		if (p_uv) {
			uv[0] = p_uv[0];
			uv[1] = p_uv[1];
			uv[2] = p_uv[2];
		} else {
			const int a = out.abs().max_axis_index();
			const int ua = (a + 1) % 3;
			const int wa = (a + 2) % 3;
			for (int i = 0; i < 3; i++) {
				uv[i] = Vector2(p_v[i][ua] + half[ua], p_v[i][wa] + half[wa]);
			}
		}
		for (int k = 0; k < 3; k++) {
			const int i = order[k];
			st->set_normal(p_n[i]);
			st->set_uv(uv[i]);
			st->add_vertex(p_v[i]);
		}
	}

	void quad(const Vector3 *p_v, const Vector3 *p_n, const Vector2 *p_uv = nullptr) {
		const Vector3 v2[3] = { p_v[0], p_v[2], p_v[3] };
		const Vector3 n2[3] = { p_n[0], p_n[2], p_n[3] };
		tri(p_v, p_n, p_uv);
		if (p_uv) {
			const Vector2 t2[3] = { p_uv[0], p_uv[2], p_uv[3] };
			tri(v2, n2, t2);
		} else {
			tri(v2, n2);
		}
	}

	Ref<ArrayMesh> done() {
		st->generate_tangents();
		return st->commit();
	}
};

Vector3 axis_vec(int p_axis, real_t p_value) {
	Vector3 v;
	v[p_axis] = p_value;
	return v;
}

} // namespace

Ref<ArrayMesh> ClawkuGraphics::mesh_from_buffers(const PackedVector3Array &p_vertices, const PackedVector3Array &p_normals, const PackedVector2Array &p_uvs, const PackedInt32Array &p_indices, const PackedVector2Array &p_uv2, const PackedColorArray &p_colors, bool p_tangents) const {
	const int count = p_vertices.size();
	ERR_FAIL_COND_V_MSG(count < 3, Ref<ArrayMesh>(), "A mesh needs at least three vertices.");
	ERR_FAIL_COND_V_MSG(!p_normals.is_empty() && p_normals.size() != count, Ref<ArrayMesh>(), "Give one normal per vertex, or none.");
	ERR_FAIL_COND_V_MSG(!p_uvs.is_empty() && p_uvs.size() != count, Ref<ArrayMesh>(), "Give one UV per vertex, or none.");
	ERR_FAIL_COND_V_MSG(!p_uv2.is_empty() && p_uv2.size() != count, Ref<ArrayMesh>(), "Give one UV2 per vertex, or none.");
	ERR_FAIL_COND_V_MSG(!p_colors.is_empty() && p_colors.size() != count, Ref<ArrayMesh>(), "Give one colour per vertex, or none.");
	ERR_FAIL_COND_V_MSG(p_indices.size() % 3 != 0 || (p_indices.is_empty() && count % 3 != 0), Ref<ArrayMesh>(), "Triangles come in threes.");
	for (int i = 0; i < p_indices.size(); i++) {
		ERR_FAIL_COND_V_MSG(p_indices[i] < 0 || p_indices[i] >= count, Ref<ArrayMesh>(), vformat("Index %d points outside the %d vertices.", p_indices[i], count));
	}
	Ref<SurfaceTool> st;
	st.instantiate();
	st->begin(Mesh::PRIMITIVE_TRIANGLES);
	for (int i = 0; i < count; i++) {
		if (!p_normals.is_empty()) {
			st->set_normal(p_normals[i]);
		}
		if (!p_uvs.is_empty()) {
			st->set_uv(p_uvs[i]);
		}
		if (!p_uv2.is_empty()) {
			st->set_uv2(p_uv2[i]);
		}
		if (!p_colors.is_empty()) {
			st->set_color(p_colors[i]);
		}
		st->add_vertex(p_vertices[i]);
	}
	for (int i = 0; i < p_indices.size(); i++) {
		st->add_index(p_indices[i]);
	}
	if (p_normals.is_empty()) {
		st->generate_normals();
	}
	if (p_tangents && !p_uvs.is_empty()) {
		st->generate_tangents();
	}
	return st->commit();
}

Ref<ArrayMesh> ClawkuGraphics::box(const Vector3 &p_size, real_t p_bevel, int p_segments) const {
	const Vector3 h = p_size * 0.5;
	PartBuilder b(h);
	static const int corner_signs[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
	if (p_bevel <= 0.0 || p_segments <= 0) {
		for (int a = 0; a < 3; a++) {
			const int u = (a + 1) % 3;
			const int w = (a + 2) % 3;
			for (int s = -1; s <= 1; s += 2) {
				const Vector3 n = axis_vec(a, s);
				Vector3 c[4];
				for (int k = 0; k < 4; k++) {
					c[k][a] = s * h[a];
					c[k][u] = corner_signs[k][0] * h[u];
					c[k][w] = corner_signs[k][1] * h[w];
				}
				const Vector3 nn[4] = { n, n, n, n };
				b.quad(c, nn);
			}
		}
		return b.done();
	}
	if (p_segments == 1) {
		// Chamfered: every corner has one vertex per face it touches. 44 triangles.
		auto corner = [&](const Vector3 &p_s, int p_face) {
			Vector3 p(p_s.x * (h.x - p_bevel), p_s.y * (h.y - p_bevel), p_s.z * (h.z - p_bevel));
			p[p_face] = p_s[p_face] * h[p_face];
			return p;
		};
		for (int sx = -1; sx <= 1; sx += 2) {
			for (int sy = -1; sy <= 1; sy += 2) {
				for (int sz = -1; sz <= 1; sz += 2) {
					const Vector3 s(sx, sy, sz);
					const Vector3 v[3] = { corner(s, 0), corner(s, 1), corner(s, 2) };
					const Vector3 n[3] = { Vector3(sx, 0, 0), Vector3(0, sy, 0), Vector3(0, 0, sz) };
					b.tri(v, n);
				}
			}
		}
		for (int a = 0; a < 3; a++) {
			const int u = (a + 1) % 3;
			const int w = (a + 2) % 3;
			for (int sgn = -1; sgn <= 1; sgn += 2) {
				const Vector3 n = axis_vec(a, sgn);
				Vector3 c[4];
				for (int k = 0; k < 4; k++) {
					Vector3 s;
					s[a] = sgn;
					s[u] = corner_signs[k][0];
					s[w] = corner_signs[k][1];
					c[k] = corner(s, a);
				}
				const Vector3 nn[4] = { n, n, n, n };
				b.quad(c, nn);
			}
			// The four edges that run along axis a.
			for (int su = -1; su <= 1; su += 2) {
				for (int sw = -1; sw <= 1; sw += 2) {
					Vector3 s0;
					s0[a] = -1;
					s0[u] = su;
					s0[w] = sw;
					Vector3 s1 = s0;
					s1[a] = 1;
					const Vector3 nu = axis_vec(u, su);
					const Vector3 nw = axis_vec(w, sw);
					const Vector3 v[4] = { corner(s0, u), corner(s1, u), corner(s1, w), corner(s0, w) };
					const Vector3 n[4] = { nu, nu, nw, nw };
					b.quad(v, n);
				}
			}
		}
		return b.done();
	}
	// Rounded: a grid on every face, pushed out from the inner box by the bevel radius.
	const Vector3 inner = h - Vector3(p_bevel, p_bevel, p_bevel);
	auto steps = [&](real_t p_half) {
		Vector<real_t> out;
		for (int i = 0; i <= p_segments; i++) {
			out.push_back(-p_half + p_bevel * real_t(i) / p_segments);
		}
		for (int i = 0; i <= p_segments; i++) {
			out.push_back(p_half - p_bevel + p_bevel * real_t(i) / p_segments);
		}
		return out;
	};
	for (int a = 0; a < 3; a++) {
		const int u = (a + 1) % 3;
		const int w = (a + 2) % 3;
		const Vector<real_t> qu = steps(h[u]);
		const Vector<real_t> qw = steps(h[w]);
		const int m = qw.size();
		for (int sgn = -1; sgn <= 1; sgn += 2) {
			Vector<Vector3> pos;
			Vector<Vector3> nor;
			for (int i = 0; i < qu.size(); i++) {
				for (int j = 0; j < m; j++) {
					Vector3 p;
					p[a] = sgn * h[a];
					p[u] = qu[i];
					p[w] = qw[j];
					const Vector3 q = p.clamp(-inner, inner);
					const Vector3 n = (p - q).normalized();
					pos.push_back(q + n * p_bevel);
					nor.push_back(n);
				}
			}
			for (int i = 0; i < qu.size() - 1; i++) {
				for (int j = 0; j < m - 1; j++) {
					const int k[4] = { i * m + j, (i + 1) * m + j, (i + 1) * m + j + 1, i * m + j + 1 };
					const Vector3 v[4] = { pos[k[0]], pos[k[1]], pos[k[2]], pos[k[3]] };
					const Vector3 n[4] = { nor[k[0]], nor[k[1]], nor[k[2]], nor[k[3]] };
					if ((v[1] - v[0]).cross(v[2] - v[0]).length_squared() < 1e-14 && (v[2] - v[0]).cross(v[3] - v[0]).length_squared() < 1e-14) {
						continue; // a cell folded to nothing where two rounded edges meet
					}
					b.quad(v, n);
				}
			}
		}
	}
	return b.done();
}

Ref<ArrayMesh> ClawkuGraphics::cylinder(const Vector3 &p_size, real_t p_bevel, int p_sides) const {
	const real_t r = p_size.x * 0.5;
	const real_t hy = p_size.y * 0.5;
	const int sides = CLAMP(p_sides, 3, 256);
	PartBuilder b(Vector3(r, hy, r));
	struct Ring {
		real_t radius;
		real_t y;
		Vector3 normal;
	};
	Vector<Ring> rings;
	if (p_bevel > 0.0) {
		rings.push_back({ r - p_bevel, -hy, Vector3(1, -1, 0).normalized() });
		rings.push_back({ r, -hy + p_bevel, Vector3(1, 0, 0) });
		rings.push_back({ r, hy - p_bevel, Vector3(1, 0, 0) });
		rings.push_back({ r - p_bevel, hy, Vector3(1, 1, 0).normalized() });
	} else {
		rings.push_back({ r, -hy, Vector3(1, 0, 0) });
		rings.push_back({ r, hy, Vector3(1, 0, 0) });
	}
	for (int i = 0; i < sides; i++) {
		const real_t ang[2] = { real_t(Math::TAU) * i / sides, real_t(Math::TAU) * (i + 1) / sides };
		for (int k = 0; k < rings.size() - 1; k++) {
			const int pick[4][2] = { { k, 0 }, { k, 1 }, { k + 1, 1 }, { k + 1, 0 } };
			Vector3 v[4];
			Vector3 n[4];
			Vector2 t[4];
			for (int q = 0; q < 4; q++) {
				const Ring &ring = rings[pick[q][0]];
				const real_t a = ang[pick[q][1]];
				v[q] = Vector3(Math::cos(a) * ring.radius, ring.y, Math::sin(a) * ring.radius);
				n[q] = Vector3(Math::cos(a) * ring.normal.x, ring.normal.y, Math::sin(a) * ring.normal.x);
				t[q] = Vector2(a * r, ring.y + hy); // unrolled: metres round the side, metres up
			}
			b.quad(v, n, t);
		}
		for (int cap = 0; cap < 2; cap++) {
			const Ring &ring = cap == 0 ? rings[0] : rings[rings.size() - 1];
			const Vector3 cn = cap == 0 ? Vector3(0, -1, 0) : Vector3(0, 1, 0);
			const Vector3 v[3] = { Vector3(0, ring.y, 0), Vector3(Math::cos(ang[0]) * ring.radius, ring.y, Math::sin(ang[0]) * ring.radius), Vector3(Math::cos(ang[1]) * ring.radius, ring.y, Math::sin(ang[1]) * ring.radius) };
			const Vector3 n[3] = { cn, cn, cn };
			b.tri(v, n);
		}
	}
	return b.done();
}

Ref<ArrayMesh> ClawkuGraphics::pane(const Vector3 &p_size) const {
	const real_t w = p_size.x * 0.5;
	const real_t h = p_size.y * 0.5;
	const Vector3 v[4] = { Vector3(-w, -h, 0), Vector3(w, -h, 0), Vector3(w, h, 0), Vector3(-w, h, 0) };
	const Vector2 uv[4] = { Vector2(0, 1), Vector2(1, 1), Vector2(1, 0), Vector2(0, 0) };
	static const int order[6] = { 0, 2, 1, 0, 3, 2 };
	Ref<SurfaceTool> st;
	st.instantiate();
	st->begin(Mesh::PRIMITIVE_TRIANGLES);
	for (int k = 0; k < 6; k++) {
		st->set_normal(Vector3(0, 0, 1));
		st->set_tangent(Plane(1, 0, 0, 1));
		st->set_uv(uv[order[k]]);
		st->set_uv2(Vector2(p_size.x, p_size.y));
		st->add_vertex(v[order[k]]);
	}
	return st->commit();
}

Dictionary ClawkuGraphics::mesh_stats(const Ref<Mesh> &p_mesh) const {
	Dictionary out;
	ERR_FAIL_COND_V_MSG(p_mesh.is_null(), out, "Give a mesh.");
	int64_t vertices = 0;
	int64_t triangles = 0;
	int64_t degenerate = 0;
	int64_t no_uv = 0;
	double lo = 1e30;
	double hi = 0.0;
	bool tangents = true;
	for (int s = 0; s < p_mesh->get_surface_count(); s++) {
		const Array arrays = p_mesh->surface_get_arrays(s);
		const PackedVector3Array v = arrays[Mesh::ARRAY_VERTEX];
		const PackedVector2Array uv = arrays[Mesh::ARRAY_TEX_UV];
		const PackedInt32Array idx = arrays[Mesh::ARRAY_INDEX];
		tangents = tangents && arrays[Mesh::ARRAY_TANGENT].get_type() != Variant::NIL;
		vertices += v.size();
		const int count = idx.is_empty() ? v.size() / 3 : idx.size() / 3;
		for (int t = 0; t < count; t++) {
			const int i0 = idx.is_empty() ? t * 3 : idx[t * 3];
			const int i1 = idx.is_empty() ? t * 3 + 1 : idx[t * 3 + 1];
			const int i2 = idx.is_empty() ? t * 3 + 2 : idx[t * 3 + 2];
			triangles++;
			const double real = (v[i1] - v[i0]).cross(v[i2] - v[i0]).length() * 0.5;
			if (uv.is_empty()) {
				no_uv++;
				continue;
			}
			const double flat = Math::abs((uv[i1] - uv[i0]).cross(uv[i2] - uv[i0])) * 0.5;
			if (real < 1e-10 || flat < 1e-10) {
				degenerate++;
			} else {
				lo = MIN(lo, flat / real);
				hi = MAX(hi, flat / real);
			}
		}
	}
	const AABB box = p_mesh->get_aabb();
	out["surfaces"] = p_mesh->get_surface_count();
	out["vertices"] = vertices;
	out["triangles"] = triangles;
	out["triangles_without_uv"] = no_uv;
	out["degenerate_uv"] = degenerate;
	out["uv_scale_min"] = hi > 0.0 ? lo : 0.0;
	out["uv_scale_max"] = hi;
	out["tangents"] = tangents && triangles > 0;
	out["size"] = box.size;
	return out;
}

static ShaderLanguage::DataType _clawku_global_uniform_type(const StringName &p_name) {
	RSE::GlobalShaderParameterType gvt = RS::get_singleton()->global_shader_parameter_get_type(p_name);
	return (ShaderLanguage::DataType)RS::global_shader_uniform_type_get_shader_datatype(gvt);
}

Dictionary ClawkuGraphics::compile_shader(const String &p_code, const String &p_path) const {
	Dictionary out;
	out["ok"] = false;
	out["line"] = 0;
	out["message"] = "";
	const String type = ShaderLanguage::get_shader_type(p_code);
	out["mode"] = type;
	static const char *names[] = { "spatial", "canvas_item", "particles", "sky", "fog" };
	int mode = -1;
	for (int i = 0; i < 5; i++) {
		if (type == names[i]) {
			mode = i;
		}
	}
	if (mode < 0) {
		out["line"] = 1;
		out["message"] = "The first statement must be shader_type spatial, canvas_item, particles, sky or fog.";
		return out;
	}
	String code;
	String pp_error;
	List<ShaderPreprocessor::FilePosition> pp_at;
	ShaderPreprocessor preprocessor;
	if (preprocessor.preprocess_for_editor(p_code, p_path, code, &pp_error, &pp_at) != OK) {
		out["message"] = pp_error;
		if (!pp_at.is_empty()) {
			out["line"] = pp_at.front()->get().line;
			out["include"] = pp_at.back()->get().file;
		}
		return out;
	}
	ShaderLanguage sl;
	ShaderLanguage::ShaderCompileInfo info;
	info.global_shader_uniform_type_func = _clawku_global_uniform_type;
	info.functions = ShaderTypes::get_singleton()->get_functions(RSE::ShaderMode(mode));
	info.render_modes = ShaderTypes::get_singleton()->get_modes(RSE::ShaderMode(mode));
	info.stencil_modes = ShaderTypes::get_singleton()->get_stencil_modes(RSE::ShaderMode(mode));
	info.shader_types = ShaderTypes::get_singleton()->get_types();
	if (sl.compile(code, info) != OK) {
		const Vector<ShaderLanguage::FilePosition> at = sl.get_include_positions();
		out["message"] = sl.get_error_text();
		if (at.size() > 1) { // the fault is inside an included file
			out["line"] = at[0].line;
			out["include"] = at[at.size() - 1].file;
			out["include_line"] = at[at.size() - 1].line;
		} else {
			out["line"] = sl.get_error_line();
		}
		return out;
	}
	PackedStringArray uniforms;
	for (const KeyValue<StringName, ShaderLanguage::ShaderNode::Uniform> &E : sl.get_shader()->uniforms) {
		uniforms.push_back(E.key);
	}
	uniforms.sort();
	out["uniforms"] = uniforms;
	out["ok"] = true;
	return out;
}

Dictionary ClawkuGraphics::check_screen_pass(const String &p_code) const {
	return ClawkuScreenPass::check(p_code);
}

void ClawkuGraphics::_bind_methods() {
	ClassDB::bind_method(D_METHOD("check_screen_pass", "code"), &ClawkuGraphics::check_screen_pass);
	ClassDB::bind_method(D_METHOD("solid", "tree"), &ClawkuGraphics::solid);
	ClassDB::bind_method(D_METHOD("mesh_from_buffers", "vertices", "normals", "uvs", "indices", "uv2", "colors", "tangents"), &ClawkuGraphics::mesh_from_buffers, DEFVAL(PackedVector3Array()), DEFVAL(PackedVector2Array()), DEFVAL(PackedInt32Array()), DEFVAL(PackedVector2Array()), DEFVAL(PackedColorArray()), DEFVAL(true));
	ClassDB::bind_method(D_METHOD("box", "size", "bevel", "segments"), &ClawkuGraphics::box, DEFVAL(0.0), DEFVAL(0));
	ClassDB::bind_method(D_METHOD("cylinder", "size", "bevel", "sides"), &ClawkuGraphics::cylinder, DEFVAL(0.0), DEFVAL(12));
	ClassDB::bind_method(D_METHOD("pane", "size"), &ClawkuGraphics::pane);
	ClassDB::bind_method(D_METHOD("mesh_stats", "mesh"), &ClawkuGraphics::mesh_stats);
	ClassDB::bind_method(D_METHOD("compile_shader", "code", "path"), &ClawkuGraphics::compile_shader, DEFVAL(String()));
	ClassDB::bind_method(D_METHOD("build_scene", "scene"), &ClawkuGraphics::build_scene);
	ClassDB::bind_method(D_METHOD("apply_view", "viewport", "root", "view", "isolate", "far_m"), &ClawkuGraphics::apply_view, DEFVAL(String()), DEFVAL(120.0));
}
