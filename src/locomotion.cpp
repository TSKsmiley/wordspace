#include "locomotion.h"

#include <cmath>

using namespace godot;

namespace wordspace {

Node3D *Locomotion::origin = nullptr;
Node3D *Locomotion::head = nullptr;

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
	if (p_move.length() > dead) {
		Basis hb = head->get_global_transform().basis;
		Vector3 fwd = -hb.get_column(2);
		fwd.y = 0;
		Vector3 right = hb.get_column(0);
		right.y = 0;
		if (fwd.length() > 0.01 && right.length() > 0.01) {
			Vector2 m = p_move;
			double len = std::min(1.0, (double)m.length());
			m = m.normalized() * ((len - dead) / (1.0 - dead));
			Vector3 v = fwd.normalized() * m.y + right.normalized() * m.x;
			origin->global_translate(v * speed * p_delta);
		}
	}
	if (smooth_turn) {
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
