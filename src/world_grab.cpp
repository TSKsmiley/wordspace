// Grabbing objects by hand: hold grip with a hand touching an object (within 8 cm),
// or pointing at one, and it follows the hand until grip is let go. Only top-level
// objects under Objects move; prefab controls (sliders, levers, buttons) keep their
// own grip handling, and an object with metadata grabbable = false stays put.
// RigidBody3D objects are frozen while held and thrown with the hand's speed.
// Each grab is one undo step, and grab/release go to the event log for Claude.
#include "behavior_host.h"
#include "json_util.h"
#include "world_tools.h"

#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>
#include <limits>

using namespace godot;
using json = nlohmann::json;

namespace wordspace {

namespace {

const char *HAND_NAMES[2] = { "left", "right" };

json vec_of(const Vector3 &v) {
	auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; };
	return json::array({ r(v.x), r(v.y), r(v.z) });
}

// Distance along a ray to an AABB, or -1 when it misses.
double ray_aabb(const Vector3 &o, const Vector3 &d, const AABB &b) {
	double t0 = 0.0, t1 = std::numeric_limits<double>::max();
	for (int i = 0; i < 3; i++) {
		double lo = b.position[i], hi = b.position[i] + b.size[i];
		if (std::abs(d[i]) < 1e-9) {
			if (o[i] < lo || o[i] > hi) {
				return -1.0;
			}
			continue;
		}
		double a = (lo - o[i]) / d[i], c = (hi - o[i]) / d[i];
		if (a > c) {
			std::swap(a, c);
		}
		t0 = std::max(t0, a);
		t1 = std::min(t1, c);
		if (t0 > t1) {
			return -1.0;
		}
	}
	return t0;
}

} // namespace

Transform3D WorldTools::grab_hand_transform(int p_hand) const {
	BehaviorHost *bh = BehaviorHost::get_singleton();
	if (bh && !bh->is_xr()) {
		return s.head ? s.head->get_global_transform() : Transform3D(); // flatscreen: the crosshair is the hand
	}
	Node3D *n = p_hand == 0 ? s.left_hand : s.right_hand;
	return n ? n->get_global_transform() : Transform3D();
}

Node3D *WorldTools::grab_target(int p_hand, const Transform3D &p_hand_t, std::string &r_how) const {
	if (!s.objects) {
		return nullptr;
	}
	auto grabbable = [&](Node *n) -> Node3D * {
		Node3D *o = Object::cast_to<Node3D>(n);
		if (!o || o->get_parent() != s.objects || o->is_class("Prefab")) {
			return nullptr;
		}
		if (o->has_meta("grabbable") && !(bool)o->get_meta("grabbable")) {
			return nullptr;
		}
		for (int h = 0; h < 2; h++) {
			if (h != p_hand && held[h].object == o->get_instance_id()) {
				return nullptr; // the other hand has it
			}
		}
		return o;
	};
	BehaviorHost *bh = BehaviorHost::get_singleton();
	bool xr = bh && bh->is_xr();
	// Touching: the nearest object within 8 cm of the hand (only with real hands).
	if (xr) {
		Vector3 hp = p_hand_t.origin;
		Node3D *best = nullptr;
		double best_d = 0.08;
		for (int i = 0; i < s.objects->get_child_count(); i++) {
			Node3D *o = grabbable(s.objects->get_child(i));
			AABB b;
			if (o && world_aabb(o, b)) {
				double d = (hp.clamp(b.position, b.position + b.size) - hp).length();
				if (d <= best_d) {
					best_d = d;
					best = o;
				}
			}
		}
		if (best) {
			r_how = "touching";
			return best;
		}
	}
	// Pointing: the first collider on the ray, else the nearest object whose bounds the ray passes through.
	Vector3 o = p_hand_t.origin;
	Vector3 d = (-p_hand_t.basis.get_column(2)).normalized();
	const double MAX_RANGE = 20.0;
	Node3D *best = nullptr;
	double best_t = MAX_RANGE;
	Dictionary hit = raycast(p_hand_t);
	if (!hit.is_empty()) {
		Node *n = Object::cast_to<Node>((Object *)hit["collider"]);
		for (; n && n->get_parent() != s.objects; n = n->get_parent()) {
		}
		if (Node3D *g = n ? grabbable(n) : nullptr) {
			best = g;
			best_t = (Vector3(hit["position"]) - o).length();
		}
	}
	for (int i = 0; i < s.objects->get_child_count(); i++) {
		Node3D *c = grabbable(s.objects->get_child(i));
		AABB b;
		if (c && c != best && world_aabb(c, b)) {
			double t = ray_aabb(o, d, b);
			if (t >= 0.0 && t < best_t) {
				best_t = t;
				best = c;
			}
		}
	}
	if (best) {
		r_how = "pointing";
	}
	return best;
}

void WorldTools::grab_release(int p_hand) {
	Held &h = held[p_hand];
	if (!h.object) {
		return;
	}
	Node3D *o = Object::cast_to<Node3D>(ObjectDB::get_instance(h.object));
	BehaviorHost *bh = BehaviorHost::get_singleton();
	if (o) {
		if (RigidBody3D *rb = Object::cast_to<RigidBody3D>(o); rb && h.rigid) {
			rb->set_freeze_enabled(h.was_frozen);
			if (!h.was_frozen) {
				rb->set_linear_velocity(h.velocity); // thrown with the hand's speed
			}
		}
		Vector3 p = o->get_global_position();
		if (bh && (p - h.start).length() > 0.001) {
			bh->mark_turn_changed();
		}
		log("release", { { "hand", HAND_NAMES[p_hand] }, { "object", to_std(o->get_name()) }, { "position", vec_of(p) },
							   { "moved", std::round((p - h.start).length() * 100.0) / 100.0 } });
	}
	if (h.turn >= 0 && bh && bh->open_turn() == h.turn) {
		bh->end_turn();
	}
	h = Held();
}

void WorldTools::grab_tick(double p_delta) {
	BehaviorHost *bh = BehaviorHost::get_singleton();
	if (!bh || !s.objects) {
		return;
	}
	bool xr = bh->is_xr();
	for (int hand = 0; hand < 2; hand++) {
		if (!xr && hand == 0) {
			continue; // flatscreen: both hands read the same key; one grab is enough
		}
		String hn = HAND_NAMES[hand];
		Held &h = held[hand];
		if (bh->play_mode) {
			// Play mode: the grip belongs to the world's behaviors.
			if (h.object) {
				grab_release(hand);
			}
			continue;
		}
		Transform3D ht = grab_hand_transform(hand);
		if (h.object) {
			Node3D *o = Object::cast_to<Node3D>(ObjectDB::get_instance(h.object));
			if (!o || !o->is_inside_tree() || o->get_parent() != s.objects) {
				if (h.turn >= 0 && bh->open_turn() == h.turn) {
					bh->end_turn();
				}
				h = Held(); // deleted or moved away (undo, Claude) while held
				continue;
			}
			if (!bh->input_pressed("grip", hn)) {
				grab_release(hand);
				continue;
			}
			o->set_global_transform(ht * h.offset);
			Vector3 p = o->get_global_position();
			if (p_delta > 0.0) {
				h.velocity = h.velocity.lerp((p - h.last) / p_delta, 0.5);
			}
			h.last = p;
			continue;
		}
		if (!bh->input_just_pressed("grip", hn)) {
			continue;
		}
		std::string how;
		Node3D *o = grab_target(hand, ht, how);
		if (!o) {
			continue;
		}
		if (!bh->turn_in_progress()) {
			bh->begin_turn("move " + o->get_name() + " by hand"); // one undo step per grab
			h.turn = bh->open_turn();
		}
		h.object = o->get_instance_id();
		h.offset = ht.affine_inverse() * o->get_global_transform();
		h.start = h.last = o->get_global_position();
		h.how = how;
		if (RigidBody3D *rb = Object::cast_to<RigidBody3D>(o)) {
			h.rigid = true;
			h.was_frozen = rb->is_freeze_enabled();
			rb->set_freeze_enabled(true);
		}
		log("grab", { { "hand", to_std(hn) }, { "object", to_std(o->get_name()) }, { "how", how }, { "position", vec_of(h.start) } });
	}
}

} // namespace wordspace
