// add_physics: the approved way for Claude to give an object physics. Claude names
// the body (static, rigid, kinematic) and a shape (box ... exact); our C++ builds it.
//
// Building colliders for detailed geometry on the main thread made the headset
// stutter, so the work is split: the mesh triangles are copied on the main thread
// (cheap), fitting boxes/spheres and reducing hulls to a few dozen points runs on a
// worker thread, and only the finished small shapes are added on the main thread.
// The tool answers once they are in.
//
// The object itself becomes the body (a top-level StaticBody3D, RigidBody3D or
// AnimatableBody3D with the same id and children), so grabbing and throwing work.
#include "json_util.h"
#include "world_tools.h"

#include <godot_cpp/classes/animatable_body3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/capsule_shape3d.hpp>
#include <godot_cpp/classes/collision_object3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/convex_polygon_shape3d.hpp>
#include <godot_cpp/classes/cylinder_shape3d.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_material.hpp>
#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/sphere_shape3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/core/object.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <tuple>

using namespace godot;
using json = nlohmann::json;

namespace wordspace {

namespace {

constexpr int MAX_PARTS = 32; // "parts": more meshes than this fall back to one hull
constexpr size_t MAX_EXACT_TRIANGLES = 60000; // "exact" beyond this is refused: it would hitch

ToolResult fail(const std::string &msg) {
	return { msg, true };
}

json vec3(const Vector3 &v) {
	auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; };
	return json::array({ r(v.x), r(v.y), r(v.z) });
}

const char *body_class(const std::string &p_body) {
	if (p_body == "static") return "StaticBody3D";
	if (p_body == "rigid") return "RigidBody3D";
	if (p_body == "kinematic") return "AnimatableBody3D";
	return "Node3D"; // none
}

// Up to p_max points on the hull of p_pts: the furthest point along evenly spread
// directions (a Fibonacci sphere). Every point returned is a real hull vertex, so the
// result fits inside the true hull and touches it in every direction.
std::vector<Vector3> reduce_hull(std::vector<Vector3> p_pts, int p_max) {
	// Triangle lists repeat every corner: drop points closer than 0.5 mm first.
	auto key = [](const Vector3 &v) { return std::make_tuple(std::llround(v.x * 2000.0), std::llround(v.y * 2000.0), std::llround(v.z * 2000.0)); };
	std::sort(p_pts.begin(), p_pts.end(), [&](const Vector3 &l, const Vector3 &r) { return key(l) < key(r); });
	p_pts.erase(std::unique(p_pts.begin(), p_pts.end(), [&](const Vector3 &l, const Vector3 &r) { return key(l) == key(r); }), p_pts.end());
	if ((int)p_pts.size() <= p_max) {
		return p_pts;
	}
	Vector3 c;
	for (const Vector3 &p : p_pts) {
		c += p;
	}
	c /= (double)p_pts.size();
	std::vector<size_t> picked;
	const double golden = M_PI * (3.0 - std::sqrt(5.0));
	for (int i = 0; i < p_max; i++) {
		double y = 1.0 - (i + 0.5) * 2.0 / p_max;
		double r = std::sqrt(std::max(0.0, 1.0 - y * y));
		double th = golden * i;
		Vector3 d(std::cos(th) * r, y, std::sin(th) * r);
		size_t best = 0;
		double best_dot = -1e300;
		for (size_t k = 0; k < p_pts.size(); k++) {
			double dot = (p_pts[k] - c).dot(d);
			if (dot > best_dot) {
				best_dot = dot;
				best = k;
			}
		}
		picked.push_back(best);
	}
	std::sort(picked.begin(), picked.end());
	picked.erase(std::unique(picked.begin(), picked.end()), picked.end());
	std::vector<Vector3> out;
	out.reserve(picked.size());
	for (size_t k : picked) {
		out.push_back(p_pts[k]);
	}
	return out;
}

AABB bounds_of(const std::vector<Vector3> &p_pts) {
	AABB b(p_pts[0], Vector3());
	for (const Vector3 &p : p_pts) {
		b.expand_to(p);
	}
	return b;
}

} // namespace

// Worker thread: plain math on copied data only, no Godot objects.
WorldTools::PhysicsShapes WorldTools::fit_physics_shapes(std::vector<PhysicsMesh> p_meshes, std::string p_shape, int p_detail) {
	auto t0 = std::chrono::steady_clock::now();
	PhysicsShapes out;
	// Triangles into the body's space, per mesh.
	for (PhysicsMesh &m : p_meshes) {
		for (Vector3 &v : m.vertices) {
			v = m.xform.xform(v);
		}
	}
	std::vector<Vector3> all;
	for (const PhysicsMesh &m : p_meshes) {
		all.insert(all.end(), m.vertices.begin(), m.vertices.end());
	}
	if (all.empty()) {
		out.error = "the object has no mesh to fit a shape to";
		return out;
	}

	if (p_shape == "parts" && (int)p_meshes.size() > MAX_PARTS) {
		out.note = "more than " + std::to_string(MAX_PARTS) + " mesh parts, so one hull around all of them";
		p_shape = "convex";
	}

	if (p_shape == "box" || p_shape == "sphere" || p_shape == "capsule" || p_shape == "cylinder") {
		AABB b = bounds_of(all);
		Vector3 c = b.get_center();
		PhysicsShapes::Part part;
		part.center = c;
		part.kind = p_shape;
		if (p_shape == "box") {
			part.size = b.size.max(Vector3(0.01, 0.01, 0.01));
		} else if (p_shape == "sphere") {
			double r2 = 0.0;
			for (const Vector3 &p : all) {
				r2 = std::max(r2, (double)(p - c).length_squared());
			}
			part.radius = std::max(0.005, std::sqrt(r2));
		} else {
			// Upright along Y, as wide as the furthest point from the vertical axis.
			double r2 = 0.0;
			for (const Vector3 &p : all) {
				double dx = p.x - c.x, dz = p.z - c.z;
				r2 = std::max(r2, dx * dx + dz * dz);
			}
			part.radius = std::max(0.005, std::sqrt(r2));
			part.height = std::max(0.01, (double)b.size.y);
			if (p_shape == "capsule") {
				part.height = std::max(part.height, part.radius * 2.0); // the caps are part of the height
			}
		}
		out.parts.push_back(part);
	} else if (p_shape == "convex") {
		PhysicsShapes::Part part;
		part.kind = "convex";
		part.points = reduce_hull(all, p_detail);
		out.parts.push_back(part);
	} else if (p_shape == "parts") {
		for (const PhysicsMesh &m : p_meshes) {
			if (m.vertices.size() < 4) {
				continue;
			}
			PhysicsShapes::Part part;
			part.kind = "convex";
			part.points = reduce_hull(m.vertices, p_detail);
			out.parts.push_back(part);
		}
	} else if (p_shape == "exact") {
		if (all.size() / 3 > MAX_EXACT_TRIANGLES) {
			out.error = "too detailed for exact collision (" + std::to_string(all.size() / 3) +
					" triangles, max " + std::to_string(MAX_EXACT_TRIANGLES) + "); use parts or convex";
			return out;
		}
		PhysicsShapes::Part part;
		part.kind = "exact";
		part.points = std::move(all);
		out.parts.push_back(part);
	}
	out.worker_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	return out;
}

// The top-level object (direct child of Objects) that p_node belongs to.
static Node3D *top_object(Node *p_node, Node *p_objects) {
	for (Node *n = p_node; n; n = n->get_parent()) {
		if (n->get_parent() == p_objects) {
			return Object::cast_to<Node3D>(n);
		}
	}
	return nullptr;
}

static void collect_physics_meshes(Node *n, std::vector<MeshInstance3D *> &out) {
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(n)) {
		if (mi->get_mesh().is_valid() && mi->is_visible()) {
			out.push_back(mi);
		}
	}
	// Loose physics pieces inside (a RigidBody3D block of a tower) keep their own shapes.
	for (int i = 0; i < n->get_child_count(); i++) {
		Node *c = n->get_child(i);
		if (!Object::cast_to<RigidBody3D>(c) && !(Object::cast_to<Node3D>(c) && !Object::cast_to<Node3D>(c)->is_visible())) {
			collect_physics_meshes(c, out);
		}
	}
}

// Old colliders on this object: the body's own CollisionShape3Ds and the "<mesh>_col"
// StaticBody3Ds that create_node's collision option makes. Loose RigidBody3D pieces stay.
static void remove_old_colliders(Node *p_body, Node *n, int &r_removed) {
	for (int i = n->get_child_count() - 1; i >= 0; i--) {
		Node *c = n->get_child(i);
		bool own_shape = n == p_body && (c->is_class("CollisionShape3D") || c->is_class("CollisionPolygon3D"));
		bool mesh_collider = c->is_class("StaticBody3D") && !c->is_class("AnimatableBody3D") &&
				Object::cast_to<MeshInstance3D>(n) && String(c->get_name()).ends_with("_col");
		if (own_shape || mesh_collider) {
			n->remove_child(c);
			c->queue_free();
			r_removed++;
		} else if (!Object::cast_to<RigidBody3D>(c)) {
			remove_old_colliders(p_body, c, r_removed);
		}
	}
}

static void own_recursive(Node *n, Node *owner) {
	for (int i = 0; i < n->get_child_count(); i++) {
		Node *c = n->get_child(i);
		c->set_owner(owner);
		own_recursive(c, owner);
	}
}

// Makes p_top into a node of p_class (same name, place, metadata and children) and returns
// it. A plain Node3D or another body hands its children over; anything else (a lone
// MeshInstance3D, a Label3D) goes inside the new body.
Node3D *WorldTools::become_body(Node3D *p_top, const String &p_class) {
	if (p_top->get_class() == p_class) {
		return p_top;
	}
	Node *parent = p_top->get_parent();
	int index = p_top->get_index();
	String name = p_top->get_name();
	Transform3D old_xform = p_top->get_transform();
	Variant made = ClassDBSingleton::get_singleton()->instantiate(p_class);
	Node3D *body = Object::cast_to<Node3D>((Object *)made);
	// Bodies don't like scale: the body keeps position and rotation, and the scale moves into its children.
	Transform3D body_xform(old_xform.basis.orthonormalized(), old_xform.origin);
	Transform3D offset = body_xform.affine_inverse() * old_xform;
	body->set_transform(body_xform);
	TypedArray<StringName> metas = p_top->get_meta_list();
	for (int i = 0; i < metas.size(); i++) {
		body->set_meta(metas[i], p_top->get_meta(metas[i]));
	}
	TypedArray<StringName> groups = p_top->get_groups();
	for (int i = 0; i < groups.size(); i++) {
		body->add_to_group(groups[i], true);
	}

	for (int h = 0; h < 2; h++) {
		if (held[h].object == p_top->get_instance_id()) {
			held[h].object = 0; // let go: the object is being rebuilt under the hand
		}
	}
	p_top->set_name(name + "_old");
	body->set_name(name);
	parent->add_child(body, true);
	parent->move_child(body, index);

	bool hand_over = p_top->get_class() == "Node3D" || Object::cast_to<CollisionObject3D>(p_top);
	if (hand_over) {
		while (p_top->get_child_count() > 0) {
			Node *c = p_top->get_child(0);
			p_top->remove_child(c);
			if (Node3D *c3 = Object::cast_to<Node3D>(c)) {
				c3->set_transform(offset * c3->get_transform());
			}
			body->add_child(c, true);
		}
		parent->remove_child(p_top);
		p_top->queue_free();
	} else {
		parent->remove_child(p_top);
		p_top->set_name(name); // inside the body the old name is free again
		p_top->set_transform(offset);
		for (int i = 0; i < metas.size(); i++) {
			p_top->remove_meta(metas[i]); // the body carries them now
		}
		body->add_child(p_top, true);
	}
	own_recursive(body, body);
	return body;
}

ToolResult WorldTools::add_physics(const json &a) {
	Node *n = resolve(a.value("path", std::string()));
	Node3D *top = n && s.objects ? top_object(n, s.objects) : nullptr;
	if (!top) {
		return fail("no object at that path (add_physics works on objects under Objects)");
	}
	std::string body = a.value("body", std::string("static"));
	std::string shape = a.value("shape", std::string("box"));
	if (body != "static" && body != "rigid" && body != "kinematic" && body != "none") {
		return fail("body is static, rigid, kinematic or none");
	}
	static const char *shapes[] = { "box", "sphere", "capsule", "cylinder", "convex", "parts", "exact" };
	if (std::find_if(std::begin(shapes), std::end(shapes), [&](const char *x) { return shape == x; }) == std::end(shapes)) {
		return fail("shape is box, sphere, capsule, cylinder, convex, parts or exact");
	}
	if (shape == "exact" && body != "static") {
		return fail("exact collision only works on static bodies; use parts or convex for moving things");
	}
	for (const char *k : { "mass", "friction", "bounce", "detail" }) {
		if (a.contains(k) && !a[k].is_number()) {
			return fail(std::string(k) + " must be a number");
		}
	}
	if (top->get_class() == "XROrigin3D" || in_user_rig(top)) {
		return fail("the user's rig can't get physics");
	}

	if (body == "none") {
		// Only a body turns back into a plain Node3D; a lone mesh just loses its colliders.
		Node3D *b = Object::cast_to<CollisionObject3D>(top) ? become_body(top, "Node3D") : top;
		int removed = 0;
		remove_old_colliders(b, b, removed);
		change_count++;
		return { { { "id", to_std(object_id_for(b)) }, { "body", "none" }, { "colliders_removed", removed } }, false };
	}

	// Copy the triangles on the main thread; the rest happens on a worker.
	std::vector<MeshInstance3D *> mis;
	collect_physics_meshes(top, mis);
	if (mis.empty()) {
		return fail("the object has no mesh to fit a shape to");
	}
	Transform3D old_xform = top->get_global_transform();
	Transform3D body_inv = Transform3D(old_xform.basis.orthonormalized(), old_xform.origin).affine_inverse();
	std::vector<PhysicsMesh> meshes;
	for (MeshInstance3D *mi : mis) {
		PackedVector3Array faces = mi->get_mesh()->get_faces();
		if (faces.is_empty()) {
			continue;
		}
		PhysicsMesh m;
		m.xform = body_inv * mi->get_global_transform();
		m.vertices.resize(faces.size());
		std::memcpy(m.vertices.data(), faces.ptr(), sizeof(Vector3) * faces.size());
		meshes.push_back(std::move(m));
	}
	int detail = std::clamp((int)a.value("detail", 48.0), 8, 200);

	PhysicsJob job;
	job.token = next_token++;
	job.object = top->get_instance_id();
	job.args = a;
	job.args["body"] = body;
	job.args["shape"] = shape;
	job.result = std::async(std::launch::async, &WorldTools::fit_physics_shapes, std::move(meshes), shape, detail);
	physics_jobs.push_back(std::move(job));
	ToolResult r;
	r.defer_token = physics_jobs.back().token;
	return r;
}

ToolResult WorldTools::finish_physics(PhysicsJob &p_job) {
	PhysicsShapes fit = p_job.result.get();
	if (!fit.error.empty()) {
		return fail(fit.error);
	}
	Node3D *top = Object::cast_to<Node3D>(ObjectDB::get_instance(p_job.object));
	if (!top || !top->is_inside_tree()) {
		return fail("the object was removed before its physics was ready");
	}
	const json &a = p_job.args;
	std::string body_kind = a["body"];
	Node3D *body = become_body(top, body_class(body_kind));
	int removed = 0;
	remove_old_colliders(body, body, removed);

	json shapes = json::array();
	for (size_t i = 0; i < fit.parts.size(); i++) {
		const PhysicsShapes::Part &part = fit.parts[i];
		Ref<Shape3D> shape;
		json info = { { "shape", part.kind } };
		if (part.kind == "box") {
			Ref<BoxShape3D> s3;
			s3.instantiate();
			s3->set_size(part.size);
			shape = s3;
			info["size"] = vec3(part.size);
		} else if (part.kind == "sphere") {
			Ref<SphereShape3D> s3;
			s3.instantiate();
			s3->set_radius(part.radius);
			shape = s3;
			info["radius"] = std::round(part.radius * 1000.0) / 1000.0;
		} else if (part.kind == "capsule" || part.kind == "cylinder") {
			if (part.kind == "capsule") {
				Ref<CapsuleShape3D> s3;
				s3.instantiate();
				s3->set_radius(part.radius);
				s3->set_height(part.height);
				shape = s3;
			} else {
				Ref<CylinderShape3D> s3;
				s3.instantiate();
				s3->set_radius(part.radius);
				s3->set_height(part.height);
				shape = s3;
			}
			info["radius"] = std::round(part.radius * 1000.0) / 1000.0;
			info["height"] = std::round(part.height * 1000.0) / 1000.0;
		} else {
			PackedVector3Array pts;
			pts.resize(part.points.size());
			std::memcpy(pts.ptrw(), part.points.data(), sizeof(Vector3) * part.points.size());
			if (part.kind == "convex") {
				Ref<ConvexPolygonShape3D> s3;
				s3.instantiate();
				s3->set_points(pts);
				shape = s3;
				info["points"] = (int)pts.size();
			} else {
				Ref<ConcavePolygonShape3D> s3;
				s3.instantiate();
				s3->set_faces(pts);
				shape = s3;
				info["triangles"] = (int)pts.size() / 3;
			}
		}
		CollisionShape3D *cs = memnew(CollisionShape3D);
		cs->set_name(i == 0 ? String("Collider") : vformat("Collider%d", (int)i + 1));
		cs->set_shape(shape);
		cs->set_position(part.center);
		body->add_child(cs, true);
		cs->set_owner(body);
		shapes.push_back(info);
	}

	Ref<PhysicsMaterial> mat;
	if (a.contains("friction") || a.contains("bounce")) {
		mat.instantiate();
		mat->set_friction(a.value("friction", 1.0));
		mat->set_bounce(a.value("bounce", 0.0));
	}
	if (RigidBody3D *rb = Object::cast_to<RigidBody3D>(body)) {
		if (a.contains("mass")) {
			rb->set_mass(std::max(0.001, a.value("mass", 1.0)));
		}
		if (mat.is_valid()) {
			rb->set_physics_material_override(mat);
		}
	} else if (StaticBody3D *sb = Object::cast_to<StaticBody3D>(body)) {
		if (mat.is_valid()) {
			sb->set_physics_material_override(mat);
		}
	}
	change_count++;

	json out = { { "id", to_std(object_id_for(body)) }, { "path", path_of(body) }, { "body", body_kind },
		{ "class", to_std(body->get_class()) }, { "shapes", shapes }, { "fit_ms", std::round(fit.worker_ms * 10.0) / 10.0 } };
	if (removed > 0) {
		out["old_colliders_removed"] = removed;
	}
	if (!fit.note.empty()) {
		out["note"] = fit.note;
	}
	return { out, false };
}

void WorldTools::physics_tick() {
	for (size_t i = 0; i < physics_jobs.size();) {
		PhysicsJob &j = physics_jobs[i];
		if (j.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
			i++;
			continue;
		}
		ToolResult r = finish_physics(j);
		uint64_t token = j.token;
		physics_jobs.erase(physics_jobs.begin() + i);
		if (s.mcp) {
			s.mcp->complete(token, std::move(r));
		}
	}
}

} // namespace wordspace
