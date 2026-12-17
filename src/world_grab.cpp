// Grabbing objects by hand: hold grip with a hand touching an object (within 8 cm),
// or pointing at one, and it follows the hand until grip is let go. Grabbing is opt-in
// per object: only objects with metadata grabbable = true (on the object or an ancestor
// under Objects; the nearest setting wins, so false inside a grabbable object pins that
// part) can be taken, in edit and play mode alike. Everything else stays where Claude
// put it. Top-level objects under Objects move, and so do loose physics pieces inside
// them (a RigidBody3D part of a block tower is taken on its own, not the whole tower).
// Grabbing what the other hand holds passes it over. A prefab (tv, slider...) is taken
// whole when it is marked itself; its inner parts never are.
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
		if (!o) {
			return nullptr;
		}
		bool top = o->get_parent() == s.objects;
		bool piece = !top && Object::cast_to<RigidBody3D>(o) && s.objects->is_ancestor_of(o);
		if (!top && !piece) {
			return nullptr;
		}
		int opt = -1; // nearest grabbable setting from the object up: -1 none, 0 false, 1 true
		for (Node *a = o; a && a != s.objects; a = a->get_parent()) {
			if (opt < 0 && a->has_meta("grabbable")) {
				opt = (bool)a->get_meta("grabbable") ? 1 : 0;
			}
			if (a != o && a->is_class("Prefab")) {
				return nullptr;
			}
		}
		if (opt != 1) {
			return nullptr; // grabbing is opt-in per object
		}
		return o; // may be held by the other hand: grabbing it passes it over
	};
	// The loose physics pieces inside a top-level object (bodies that aren't the object itself).
	auto pieces_of = [&](Node3D *p_top, std::vector<Node3D *> &r_out) {
		std::vector<Node *> stack = { p_top };
		while (!stack.empty() && r_out.size() < 512) {
			Node *n = stack.back();
			stack.pop_back();
			for (int i = 0; i < n->get_child_count(); i++) {
				Node *c = n->get_child(i);
				if (Object::cast_to<RigidBody3D>(c)) {
					if (Node3D *g = grabbable(c)) {
						r_out.push_back(g);
					}
				}
				stack.push_back(c);
			}
		}
	};
	BehaviorHost *bh = BehaviorHost::get_singleton();
	bool xr = bh && bh->is_xr();
	// Touching: the nearest object within 8 cm of the hand (only with real hands).
	if (xr) {
		Vector3 hp = p_hand_t.origin;
		Node3D *best = nullptr;
		double best_d = 0.08;
		std::vector<Node3D *> cands;
		for (int i = 0; i < s.objects->get_child_count(); i++) {
			Node3D *top = Object::cast_to<Node3D>(s.objects->get_child(i));
			if (!top) {
				continue;
			}
			size_t before = cands.size();
			pieces_of(top, cands); // a grabbable piece can sit inside an object that isn't
			if (cands.size() == before && grabbable(top)) {
				cands.push_back(top); // no loose pieces: the whole object
			}
		}
		for (Node3D *o : cands) {
			AABB b;
			if (world_aabb(o, b)) {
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
		Node *piece = nullptr;
		for (; n && n->get_parent() != s.objects; n = n->get_parent()) {
			if (!piece && Object::cast_to<RigidBody3D>(n)) {
				piece = n; // the loose physics piece that was hit, not the whole object
			}
		}
		Node3D *g = piece ? grabbable(piece) : nullptr;
		if (!g && n) {
			g = grabbable(n);
		}
		if (g) {
			best = g;
			best_t = (Vector3(hit["position"]) - o).length();
		}
	}
	for (int i = 0; i < s.objects->get_child_count(); i++) {
		Node3D *top = Object::cast_to<Node3D>(s.objects->get_child(i));
		if (!top) {
			continue;
		}
		std::vector<Node3D *> cands;
		pieces_of(top, cands);
		if (cands.empty() && grabbable(top)) {
			cands.push_back(top); // no loose pieces: the whole object
		}
		for (Node3D *c : cands) {
			AABB b;
			if (c != best && !(best && c->is_ancestor_of(best)) && world_aabb(c, b)) {
				double t = ray_aabb(o, d, b);
				if (t >= 0.0 && t < best_t - 0.01) {
					best_t = t;
					best = c;
				}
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
		Transform3D ht = grab_hand_transform(hand);
		if (h.object) {
			Node3D *o = Object::cast_to<Node3D>(ObjectDB::get_instance(h.object));
			if (!o || !o->is_inside_tree() || !s.objects->is_ancestor_of(o)) {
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
		Held &other = held[1 - hand];
		if (other.object == o->get_instance_id()) {
			// Passed from the other hand: take over its grab (same undo step, still frozen).
			h = other;
			other = Held();
			h.offset = ht.affine_inverse() * o->get_global_transform();
			h.how = how;
			log("pass", { { "to", to_std(hn) }, { "object", to_std(o->get_name()) } });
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
