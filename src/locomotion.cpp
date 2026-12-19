#include "locomotion.h"

#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/core/memory.hpp>

#include <cctype>
#include <cmath>
#include <sstream>
#include <vector>

using namespace godot;

namespace wordspace {

Node3D *Locomotion::origin = nullptr;
Node3D *Locomotion::head = nullptr;
bool Locomotion::reduced_motion = false;

Locomotion::~Locomotion() {
	if (Node3D *g = Object::cast_to<Node3D>(ObjectDB::get_instance(ghost_id))) {
		g->queue_free();
	}
}

Node3D *Locomotion::ghost_node() {
	if (Node3D *g = Object::cast_to<Node3D>(ObjectDB::get_instance(ghost_id))) {
		return g;
	}
	if (!origin || !origin->get_parent()) {
		return nullptr;
	}
	// A see-through you: a body and a head, glowing softly, drawn over nothing else.
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	mat->set_albedo(Color(0.45, 0.85, 1.0, 0.35));
	mat->set_cull_mode(BaseMaterial3D::CULL_BACK);
	Node3D *g = memnew(Node3D);
	g->set_name("LocomotionGhost");
	Ref<CapsuleMesh> body;
	body.instantiate();
	body->set_radius(0.17);
	body->set_height(1.0);
	MeshInstance3D *b = memnew(MeshInstance3D);
	b->set_name("body");
	b->set_mesh(body);
	b->set_material_override(mat);
	g->add_child(b);
	Ref<SphereMesh> hs;
	hs.instantiate();
	hs->set_radius(0.12);
	hs->set_height(0.24);
	MeshInstance3D *h = memnew(MeshInstance3D);
	h->set_name("head");
	h->set_mesh(hs);
	h->set_material_override(mat);
	g->add_child(h);
	g->set_visible(false);
	origin->get_parent()->add_child(g);
	ghost_id = g->get_instance_id();
	return g;
}

void Locomotion::place_ghost() {
	Node3D *g = ghost_node();
	if (!g || !head) {
		return;
	}
	Vector3 h = head->get_global_position();
	double tall = std::max(0.6, (double)(h.y - origin->get_global_position().y)); // head height above the feet
	Vector3 feet = Vector3(h.x, origin->get_global_position().y, h.z) + pending;
	Vector3 fwd = -head->get_global_transform().basis.get_column(2);
	fwd.y = 0;
	Basis yaw = fwd.length() > 0.01 ? Basis::looking_at(fwd.normalized(), Vector3(0, 1, 0)) : Basis();
	g->set_global_transform(Transform3D(yaw, feet));
	if (MeshInstance3D *b = Object::cast_to<MeshInstance3D>(g->get_node_or_null(NodePath("body")))) {
		Ref<CapsuleMesh> cm = b->get_mesh();
		double bh = std::max(0.4, tall - 0.2);
		if (cm.is_valid() && std::abs(cm->get_height() - bh) > 0.02) {
			cm->set_height(bh);
		}
		b->set_position(Vector3(0, bh / 2, 0));
	}
	if (Node3D *hd = Object::cast_to<Node3D>(g->get_node_or_null(NodePath("head")))) {
		hd->set_position(Vector3(0, tall, 0));
	}
	g->set_visible(true);
}

void Locomotion::cancel_ghost() {
	pending = Vector3();
	ghost_active = false;
	if (Node3D *g = Object::cast_to<Node3D>(ObjectDB::get_instance(ghost_id))) {
		g->set_visible(false);
	}
}

static void turn_around_head(double p_radians) {
	if (!Locomotion::origin || !Locomotion::head) {
		return;
	}
	Vector3 pivot = Locomotion::head->get_global_position();
	Transform3D t = Locomotion::origin->get_global_transform();
	Transform3D r = Transform3D(Basis(Vector3(0, 1, 0), p_radians), Vector3());
	// Rotate the rig about the vertical line through the head, so the head stays put.
	t.origin -= pivot;
	t = r * t;
	t.origin += pivot;
	Locomotion::origin->set_global_transform(t);
}

void Locomotion::step(const Vector2 &p_move, const Vector2 &p_turn, double p_delta) {
	if (!origin || !head) {
		return;
	}
	const double dead = 0.15;
	bool moving = false;
	if (p_move.length() > dead) {
		Basis hb = head->get_global_transform().basis;
		Vector3 fwd = -hb.get_column(2);
		Vector3 right = hb.get_column(0);
		right.y = 0; // strafing stays level, whatever the head's tilt
		if (!fly) {
			fwd.y = 0;
		}
		if (fwd.length() > 0.01 && right.length() > 0.01) {
			Vector2 m = p_move;
			double len = std::min(1.0, (double)m.length());
			m = m.normalized() * ((len - dead) / (1.0 - dead));
			Vector3 v = (fwd.normalized() * m.y + right.normalized() * m.x) * (fly ? fly_speed : speed) * p_delta;
			if (reduced_motion) {
				pending += v; // the ghost walks; you stay put
				ghost_active = true;
				moving = true;
			} else {
				origin->global_translate(v);
			}
		}
	}
	if (ghost_active) {
		if (!reduced_motion) {
			cancel_ghost();
		} else if (moving) {
			place_ghost();
		} else {
			// Stick let go: jump to the ghost.
			origin->global_translate(pending);
			cancel_ghost();
		}
	}
	if (smooth_turn && !reduced_motion) {
		if (std::abs(p_turn.x) > dead) {
			turn_around_head(-p_turn.x * turn_speed * M_PI / 180.0 * p_delta);
		}
		return;
	}
	if (turn_armed && std::abs(p_turn.x) > 0.7) {
		turn_armed = false;
		turn_around_head((p_turn.x > 0 ? -1.0 : 1.0) * snap_degrees * M_PI / 180.0);
	} else if (std::abs(p_turn.x) < 0.3) {
		turn_armed = true;
	}
}

void Locomotion::set_fly(bool p_on) {
	if (fly == p_on) {
		return;
	}
	fly = p_on;
	cancel_ghost();
	if (!origin) {
		return;
	}
	Vector3 o = origin->get_global_position();
	if (fly) {
		ground_y = o.y;
	} else {
		origin->global_translate(Vector3(0, ground_y - o.y, 0));
	}
}

int Locomotion::parse_fly_speech(const std::string &p_text) {
	// Lower case, punctuation to spaces ("No-clip." -> "no clip").
	std::string t;
	for (char c : p_text) {
		t += std::isalnum((unsigned char)c) ? (char)std::tolower((unsigned char)c) : ' ';
	}
	std::vector<std::string> w;
	std::istringstream in(t);
	for (std::string x; in >> x;) {
		w.push_back(x);
	}
	if (w.empty() || w.size() > 7) {
		return -1;
	}
	std::string j = " ";
	for (const std::string &x : w) {
		j += x + " ";
	}
	auto has = [&](const char *p) { return j.find(std::string(" ") + p + " ") != std::string::npos; };
	bool off = has("off") || has("stop") || has("disable") || has("exit") || has("leave") || has("end") || has("quit");
	bool on = has("on") || has("start") || has("enable") || has("enter");
	if (has("stop flying") || has("stop fly") || (has("land") && w.size() <= 3) || has("walk mode") || has("walking mode")) {
		return 0;
	}
	if (has("no clip") || has("noclip") || has("know clip") || has("no clipping") || has("fly mode") || has("flying mode") ||
			has("flight mode") || (has("fly") && w.size() <= 2)) {
		return off ? 0 : on ? 1 : 2;
	}
	if (has("let me fly") || has("start flying") || has("i want to fly")) {
		return 1;
	}
	return -1;
}

bool Locomotion::teleport_arc(World3D *p_world, const Vector3 &p_from, const Vector3 &p_dir, std::vector<Vector3> &r_points, Vector3 &r_land) {
	r_points.clear();
	PhysicsDirectSpaceState3D *space = p_world ? p_world->get_direct_space_state() : nullptr;
	Vector3 p = p_from;
	Vector3 v = p_dir.normalized() * 7.0;
	const double dt = 0.025, g = 9.8;
	r_points.push_back(p);
	for (int i = 0; i < 160; i++) { // up to 4 s of flight
		Vector3 next = p + v * dt;
		v.y -= g * dt;
		if (space) {
			Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(p, next);
			Dictionary hit = space->intersect_ray(q);
			if (!hit.is_empty()) {
				Vector3 at = hit["position"];
				Vector3 n = hit["normal"];
				r_points.push_back(at);
				r_land = at;
				return n.y > 0.7; // floors and table tops, not walls
			}
		}
		p = next;
		r_points.push_back(p);
		if (p.y < p_from.y - 30.0) {
			break;
		}
	}
	return false;
}

void Locomotion::teleport(const Vector3 &p_feet, const Vector3 *p_face) {
	if (!origin || !head) {
		return;
	}
	if (p_face) {
		Vector3 hp = head->get_global_position();
		Vector3 want = *p_face - p_feet;
		Vector3 have = -head->get_global_transform().basis.get_column(2);
		want.y = have.y = 0;
		if (want.length() > 0.01 && have.length() > 0.01) {
			double a = std::atan2(have.x, have.z) - std::atan2(want.x, want.z);
			(void)hp;
			turn_around_head(-a);
		}
	}
	// Move so the point under the head lands on p_feet.
	Vector3 h = head->get_global_position();
	Vector3 o = origin->get_global_position();
	Vector3 under_head(h.x, o.y, h.z);
	origin->global_translate(p_feet - under_head);
}

} // namespace wordspace
