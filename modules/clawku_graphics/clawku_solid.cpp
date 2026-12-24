/**************************************************************************/
/*  clawku_solid.cpp                                                      */
/**************************************************************************/

// ClawkuGraphics::solid: a closed shape cut and joined from simple solids, worked out by the engine's own solid
// geometry (the manifold library the CSG nodes use), not by the caller.
//
// A tree node is one of (plan space: metres, +Y up):
//   {"box": [x, y, z], "at": [x, y, z], "yaw": degrees}                         centred on `at`
//   {"cyl": [diameter, length], "sides": n, "axis": "x"|"y"|"z", "at": [...]}   centred on `at`
//   {"prism": [[x, y], ...], "depth": d, "at": [...], "yaw": degrees}           an outline in the XY plane (x across,
//                                                                               y up), pushed `depth` along Z, centred
//   {"op": "union"|"difference"|"intersection", "of": [node, node, ...]}        difference: the first minus the rest
// The result has hard edges where faces meet at more than 40 degrees, soft shading elsewhere, and UVs laid flat
// along each face's main axis in metres.

#include "clawku_graphics.h"

#include "core/templates/local_vector.h"

#include <manifold/manifold.h>

namespace {

using manifold::Manifold;

Vector3 node_at(const Dictionary &p_node) {
	const Array a = p_node.get("at", Array());
	return a.size() == 3 ? Vector3(a[0], a[1], a[2]) : Vector3();
}

Manifold placed(const Manifold &p_shape, const Dictionary &p_node) {
	const Vector3 at = node_at(p_node);
	return p_shape.Rotate(0.0, double(p_node.get("yaw", 0.0)), 0.0).Translate(manifold::vec3(at.x, at.y, at.z));
}

bool build_node(const Variant &p_value, Manifold &r_out, String &r_error, int p_depth = 0) {
	if (p_value.get_type() != Variant::DICTIONARY || p_depth > 32) {
		r_error = "A solid node must be a dictionary (and trees at most 32 deep).";
		return false;
	}
	const Dictionary node = p_value;
	if (node.has("box")) {
		const Array s = node["box"];
		if (s.size() != 3 || double(s[0]) <= 0.0 || double(s[1]) <= 0.0 || double(s[2]) <= 0.0) {
			r_error = "box needs three sizes above zero.";
			return false;
		}
		r_out = placed(Manifold::Cube(manifold::vec3(double(s[0]), double(s[1]), double(s[2])), true), node);
		return true;
	}
	if (node.has("cyl")) {
		const Array s = node["cyl"];
		if (s.size() != 2 || double(s[0]) <= 0.0 || double(s[1]) <= 0.0) {
			r_error = "cyl needs a diameter and a length above zero.";
			return false;
		}
		const int sides = CLAMP(int(node.get("sides", 24)), 3, 256);
		Manifold c = Manifold::Cylinder(double(s[1]), double(s[0]) * 0.5, double(s[0]) * 0.5, sides, true); // along Z
		const String axis = node.get("axis", "y");
		if (axis == "y") {
			c = c.Rotate(-90.0, 0.0, 0.0);
		} else if (axis == "x") {
			c = c.Rotate(0.0, 90.0, 0.0);
		} else if (axis != "z") {
			r_error = "cyl axis is x, y or z.";
			return false;
		}
		r_out = placed(c, node);
		return true;
	}
	if (node.has("prism")) {
		const Array pts = node["prism"];
		const double depth = node.get("depth", 0.0);
		if (pts.size() < 3 || depth <= 0.0) {
			r_error = "prism needs at least three outline points and a depth above zero.";
			return false;
		}
		manifold::SimplePolygon outline;
		double area = 0.0;
		for (int i = 0; i < pts.size(); i++) {
			const Array p = pts[i];
			if (p.size() != 2) {
				r_error = "prism points are [x, y] pairs.";
				return false;
			}
			outline.push_back(manifold::vec2(double(p[0]), double(p[1])));
		}
		for (size_t i = 0; i < outline.size(); i++) {
			const manifold::vec2 &a = outline[i];
			const manifold::vec2 &b = outline[(i + 1) % outline.size()];
			area += a.x * b.y - b.x * a.y;
		}
		if (area < 0.0) { // the library wants the outline anticlockwise
			manifold::SimplePolygon turned(outline.rbegin(), outline.rend());
			outline = turned;
		}
		const Manifold m = Manifold::Extrude(manifold::Polygons{ outline }, depth).Translate(manifold::vec3(0.0, 0.0, -depth * 0.5));
		if (m.IsEmpty()) {
			r_error = "prism outline makes no solid (does it cross itself?).";
			return false;
		}
		r_out = placed(m, node);
		return true;
	}
	if (node.has("op")) {
		const String op = node["op"];
		const Array of = node.get("of", Array());
		if (of.is_empty()) {
			r_error = "op needs a list 'of' nodes.";
			return false;
		}
		manifold::OpType kind;
		if (op == "union") {
			kind = manifold::OpType::Add;
		} else if (op == "difference") {
			kind = manifold::OpType::Subtract;
		} else if (op == "intersection") {
			kind = manifold::OpType::Intersect;
		} else {
			r_error = "op is union, difference or intersection.";
			return false;
		}
		Manifold acc;
		for (int i = 0; i < of.size(); i++) {
			Manifold next;
			if (!build_node(of[i], next, r_error, p_depth + 1)) {
				return false;
			}
			acc = i == 0 ? next : acc.Boolean(next, kind);
		}
		r_out = acc;
		return true;
	}
	r_error = "A solid node has box, cyl, prism or op.";
	return false;
}

} // namespace

Dictionary ClawkuGraphics::solid(const Dictionary &p_tree) const {
	Dictionary out;
	Manifold shape;
	String error;
	if (!build_node(p_tree, shape, error)) {
		out["error"] = error;
		return out;
	}
	if (shape.Status() != Manifold::Error::NoError) {
		out["error"] = "The solid geometry library refused the shape.";
		return out;
	}
	if (shape.IsEmpty()) {
		out["error"] = "Nothing is left of the shape.";
		return out;
	}
	const manifold::MeshGL64 mesh = shape.GetMeshGL64();
	const size_t tris = mesh.triVerts.size() / 3;
	const size_t props = mesh.numProp;
	LocalVector<Vector3> points;
	points.resize(mesh.vertProperties.size() / props);
	for (uint32_t i = 0; i < points.size(); i++) {
		points[i] = Vector3(mesh.vertProperties[i * props], mesh.vertProperties[i * props + 1], mesh.vertProperties[i * props + 2]);
	}
	// Face normals, and for every point the faces that meet there.
	LocalVector<Vector3> face_normal;
	face_normal.resize(tris);
	LocalVector<LocalVector<uint32_t>> around;
	around.resize(points.size());
	for (uint32_t t = 0; t < tris; t++) {
		const Vector3 a = points[mesh.triVerts[t * 3]];
		const Vector3 b = points[mesh.triVerts[t * 3 + 1]];
		const Vector3 c = points[mesh.triVerts[t * 3 + 2]];
		const Vector3 n = (b - a).cross(c - a); // the library winds anticlockwise seen from outside; length = 2 * area
		face_normal[t] = n;
		for (int k = 0; k < 3; k++) {
			around[mesh.triVerts[t * 3 + k]].push_back(t);
		}
	}
	const real_t crease = Math::cos(Math::deg_to_rad(real_t(40.0)));
	PackedVector3Array vs, ns;
	PackedVector2Array us;
	vs.resize(tris * 3);
	ns.resize(tris * 3);
	us.resize(tris * 3);
	Vector3 *vw = vs.ptrw();
	Vector3 *nw = ns.ptrw();
	Vector2 *uw = us.ptrw();
	static const int order[3] = { 0, 2, 1 }; // front faces wind clockwise in this engine
	for (uint32_t t = 0; t < tris; t++) {
		const Vector3 flat = face_normal[t].normalized();
		const Vector3 flat_abs = flat.abs();
		for (int k = 0; k < 3; k++) {
			const uint32_t point = mesh.triVerts[t * 3 + order[k]];
			Vector3 n;
			for (const uint32_t other : around[point]) {
				if (face_normal[other].normalized().dot(flat) >= crease) {
					n += face_normal[other]; // area-weighted
				}
			}
			const Vector3 p = points[point];
			vw[t * 3 + k] = p;
			nw[t * 3 + k] = n.length_squared() > 0.0 ? n.normalized() : flat;
			uw[t * 3 + k] = flat_abs.x >= flat_abs.y && flat_abs.x >= flat_abs.z ? Vector2(p.z, -p.y) : (flat_abs.y >= flat_abs.z ? Vector2(p.x, p.z) : Vector2(p.x, -p.y));
		}
	}
	const Ref<ArrayMesh> made = mesh_from_buffers(vs, ns, us, PackedInt32Array(), PackedVector2Array(), PackedColorArray(), true);
	if (made.is_null()) {
		out["error"] = "The shape's triangles do not make a mesh.";
		return out;
	}
	const manifold::Box box = shape.BoundingBox();
	out["mesh"] = made;
	out["triangles"] = int64_t(tris);
	out["volume_m3"] = shape.Volume();
	out["area_m2"] = shape.SurfaceArea();
	out["bounds_min"] = Vector3(box.min.x, box.min.y, box.min.z);
	out["bounds_max"] = Vector3(box.max.x, box.max.y, box.max.z);
	return out;
}
