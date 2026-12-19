#include "prefabs.h"

#include "behavior_host.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/immediate_mesh.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/omni_light3d.hpp>
#include <godot_cpp/classes/interval_tweener.hpp>
#include <godot_cpp/classes/property_tweener.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/core/class_db.hpp>

#include <cmath>

using nlohmann::json;

namespace godot {

// ---------------------------------------------------------------------------
// Prefab base

void Prefab::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_label", "label"), &Prefab::set_label);
	ClassDB::bind_method(D_METHOD("get_label"), &Prefab::get_label);
	ClassDB::bind_method(D_METHOD("set_color", "color"), &Prefab::set_color);
	ClassDB::bind_method(D_METHOD("get_color"), &Prefab::get_color);
	ClassDB::bind_method(D_METHOD("set_size", "size"), &Prefab::set_size);
	ClassDB::bind_method(D_METHOD("get_size"), &Prefab::get_size);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "label"), "set_label", "get_label");
	ADD_PROPERTY(PropertyInfo(Variant::COLOR, "color"), "set_color", "get_color");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "size"), "set_size", "get_size");
}

void Prefab::_ready() {
	if (Engine::get_singleton()->is_editor_hint()) {
		return;
	}
	rebuild();
	set_process(true);
}

void Prefab::rebuild() {
	// Drop parts copied by duplicate() (undo, saved copies) and build fresh ones.
	for (int i = get_child_count() - 1; i >= 0; i--) {
		Node *c = get_child(i);
		if (String(c->get_name()).begins_with("_part_")) {
			remove_child(c);
			c->queue_free();
		}
	}
	build();
	built = true;
}

void Prefab::set_label(const String &p_label) {
	label = p_label;
	if (built) {
		rebuild();
	}
}

void Prefab::set_color(const Color &p_color) {
	color = p_color;
	if (built) {
		rebuild();
	}
}

void Prefab::_process(double p_delta) {
	if (built) {
		interact(p_delta);
	}
}

MeshInstance3D *Prefab::add_mesh(const String &p_name, const Ref<Mesh> &p_mesh, const Color &p_color, Node3D *p_parent, bool p_glow) {
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_name("_part_" + p_name);
	mi->set_mesh(p_mesh);
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_albedo(p_color);
	mat->set_roughness(0.5);
	if (p_glow) {
		mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
		mat->set_emission(p_color);
	}
	mi->set_material_override(mat);
	(p_parent ? p_parent : (Node3D *)this)->add_child(mi);
	return mi;
}

void Prefab::add_box_collider(const Vector3 &p_size, const Vector3 &p_center) {
	CollisionShape3D *cs = memnew(CollisionShape3D);
	cs->set_name("_part_collider");
	Ref<BoxShape3D> shape;
	shape.instantiate();
	shape->set_size(p_size);
	cs->set_shape(shape);
	cs->set_position(p_center);
	add_child(cs);
}

void Prefab::add_label(const Vector3 &p_position) {
	if (label.is_empty()) {
		return;
	}
	Label3D *l = memnew(Label3D);
	l->set_name("_part_label");
	l->set_text(label);
	l->set_font_size(48);
	l->set_outline_size(8);
	l->set_pixel_size(0.0008 * size);
	l->set_position(p_position);
	l->set_rotation(Vector3(-Math_PI / 2.0, 0, 0)); // lies on the surface, readable from the front (+Z)
	add_child(l);
}

void Prefab::emit_world_event(const String &p_type, const Dictionary &p_data) {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		Dictionary d = p_data.duplicate();
		d["object_id"] = get_name();
		if (!label.is_empty()) {
			d["label"] = label;
		}
		h->log_event(p_type, d);
	}
}

void Prefab::buzz(const String &p_hand, double p_strength) {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		h->rumble(p_hand, p_strength, 0.05);
	}
}

String Prefab::clicking_hand(const String &p_button) const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h) {
		return String();
	}
	Node3D *self = const_cast<Prefab *>(this);
	for (const char *side : { "right", "left" }) {
		if (h->input_just_pressed(p_button, side) && !h->pointing_hand(self, side).is_empty()) {
			return side;
		}
	}
	return String();
}

String Prefab::poking_hand(const Vector3 &p_local_point, double p_radius) const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h || !h->is_xr()) {
		return String(); // flatscreen has no hands to poke with
	}
	Vector3 p = get_global_transform().xform(p_local_point);
	for (const char *side : { "right", "left" }) {
		if (h->hand_transform(side).origin.distance_to(p) < p_radius) {
			return side;
		}
	}
	return String();
}

// ---------------------------------------------------------------------------
// Push button

void PrefabPushButton::_bind_methods() {
	ClassDB::bind_method(D_METHOD("is_down"), &PrefabPushButton::is_down);
	ADD_SIGNAL(MethodInfo("pressed"));
	ADD_SIGNAL(MethodInfo("released"));
}

void PrefabPushButton::build() {
	const double s = size;
	Ref<BoxMesh> base;
	base.instantiate();
	base->set_size(Vector3(0.16, 0.04, 0.16) * s);
	add_mesh("base", base, Color(0.18, 0.18, 0.2))->set_position(Vector3(0, 0.02 * s, 0));

	Ref<CylinderMesh> c;
	c.instantiate();
	c->set_top_radius(0.05 * s);
	c->set_bottom_radius(0.05 * s);
	c->set_height(0.03 * s);
	cap = add_mesh("cap", c, color);
	cap_y = 0.055 * s;
	cap->set_position(Vector3(0, down ? cap_y - 0.018 * s : cap_y, 0));

	add_box_collider(Vector3(0.16, 0.08, 0.16) * s, Vector3(0, 0.04 * s, 0));
	add_label(Vector3(0, 0.041 * s, 0.065 * s));
}

void PrefabPushButton::set_down(bool p_down, const String &p_hand) {
	if (down == p_down) {
		return;
	}
	down = p_down;
	if (cap) {
		cap->set_position(Vector3(0, down ? cap_y - 0.018 * size : cap_y, 0));
	}
	if (down) {
		buzz(p_hand, 0.5);
		emit_signal("pressed");
		emit_world_event("button_pressed", Dictionary());
	} else {
		emit_signal("released");
	}
}

void PrefabPushButton::interact(double p_delta) {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h) {
		return;
	}
	Vector3 top(0, cap_y + 0.015 * size, 0);
	if (!down) {
		String hand = clicking_hand("trigger");
		if (!hand.is_empty()) {
			held_by = "trigger:" + hand;
			set_down(true, hand);
			return;
		}
		hand = poking_hand(top, 0.05 * size);
		if (!hand.is_empty()) {
			held_by = "poke:" + hand;
			set_down(true, hand);
		}
		return;
	}
	String hand = held_by.get_slice(":", 1);
	bool still = held_by.begins_with("trigger:") ? h->input_pressed("trigger", hand)
												  : poking_hand(top, 0.08 * size) == hand;
	if (!still) {
		set_down(false, hand);
		held_by = "";
	}
}

// ---------------------------------------------------------------------------
// Toggle switch

void PrefabToggle::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_on", "on"), &PrefabToggle::set_on);
	ClassDB::bind_method(D_METHOD("is_on"), &PrefabToggle::is_on);
	ClassDB::bind_method(D_METHOD("toggle"), &PrefabToggle::toggle);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "on"), "set_on", "is_on");
	ADD_SIGNAL(MethodInfo("toggled", PropertyInfo(Variant::BOOL, "on")));
}

void PrefabToggle::build() {
	const double s = size;
	Ref<BoxMesh> plate;
	plate.instantiate();
	plate->set_size(Vector3(0.14, 0.02, 0.2) * s);
	add_mesh("plate", plate, Color(0.85, 0.85, 0.82))->set_position(Vector3(0, 0.01 * s, 0));

	rocker = memnew(Node3D);
	rocker->set_name("_part_rocker");
	rocker->set_position(Vector3(0, 0.02 * s, 0.01 * s));
	add_child(rocker);
	Ref<BoxMesh> stick;
	stick.instantiate();
	stick->set_size(Vector3(0.035, 0.07, 0.035) * s);
	add_mesh("stick", stick, color, rocker)->set_position(Vector3(0, 0.035 * s, 0));

	Ref<SphereMesh> light;
	light.instantiate();
	light->set_radius(0.012 * s);
	light->set_height(0.024 * s);
	MeshInstance3D *l = add_mesh("light", light, Color(0.2, 0.05, 0.05), nullptr, true);
	l->set_position(Vector3(0, 0.022 * s, -0.07 * s));
	light_mat = l->get_material_override();

	add_box_collider(Vector3(0.14, 0.1, 0.2) * s, Vector3(0, 0.05 * s, 0));
	add_label(Vector3(0, 0.021 * s, 0.075 * s));
	update_look();
}

void PrefabToggle::update_look() {
	if (rocker) {
		rocker->set_rotation(Vector3(Math::deg_to_rad(on ? -25.0 : 25.0), 0, 0)); // on: tipped away from the user
	}
	if (light_mat.is_valid()) {
		Color c = on ? Color(0.2, 1.0, 0.3) : Color(0.25, 0.05, 0.05);
		light_mat->set_albedo(c);
		light_mat->set_emission(c);
		light_mat->set_emission_energy_multiplier(on ? 2.0 : 0.2);
	}
}

void PrefabToggle::set_on(bool p_on) {
	bool changed = (on != p_on);
	on = p_on;
	update_look();
	if (changed && built) {
		emit_signal("toggled", on);
		Dictionary d;
		d["on"] = on;
		emit_world_event("switch_toggled", d);
	}
}

void PrefabToggle::toggle() {
	set_on(!on);
}

void PrefabToggle::interact(double p_delta) {
	String hand = clicking_hand("trigger");
	if (!hand.is_empty()) {
		toggle();
		buzz(hand);
		return;
	}
	String poke = poking_hand(Vector3(0, 0.08 * size, 0.01 * size), 0.045 * size);
	if (!poke.is_empty() && !poked) {
		toggle();
		buzz(poke);
	}
	poked = !poke.is_empty();
}

// ---------------------------------------------------------------------------
// Slider

void PrefabSlider::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_value", "value"), &PrefabSlider::set_value);
	ClassDB::bind_method(D_METHOD("get_value"), &PrefabSlider::get_value);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "value", PROPERTY_HINT_RANGE, "0,1,0.001"), "set_value", "get_value");
	ADD_SIGNAL(MethodInfo("value_changed", PropertyInfo(Variant::FLOAT, "value")));
}

void PrefabSlider::build() {
	const double s = size;
	Ref<BoxMesh> track;
	track.instantiate();
	track->set_size(Vector3(length + 0.04, 0.02, 0.05) * s);
	add_mesh("track", track, Color(0.2, 0.2, 0.22))->set_position(Vector3(0, 0.01 * s, 0));
	Ref<BoxMesh> groove;
	groove.instantiate();
	groove->set_size(Vector3(length, 0.004, 0.008) * s);
	add_mesh("groove", groove, Color(0.05, 0.05, 0.05))->set_position(Vector3(0, 0.021 * s, 0));

	knob = memnew(Node3D);
	knob->set_name("_part_knob");
	add_child(knob);
	Ref<BoxMesh> k;
	k.instantiate();
	k->set_size(Vector3(0.035, 0.04, 0.06) * s);
	add_mesh("knob_mesh", k, color, knob);

	add_box_collider(Vector3(length + 0.04, 0.07, 0.07) * s, Vector3(0, 0.035 * s, 0));
	add_label(Vector3(0, 0.021 * s, 0.045 * s));
	update_look();
}

void PrefabSlider::update_look() {
	if (knob) {
		knob->set_position(Vector3((value - 0.5) * length * size, 0.04 * size, 0));
	}
}

void PrefabSlider::drag_line(Vector3 &r_from, Vector3 &r_to) const {
	r_from = Vector3(-0.5 * length * size, 0.04 * size, 0);
	r_to = Vector3(0.5 * length * size, 0.04 * size, 0);
}

void PrefabSlider::set_value(double p_value) {
	double v = CLAMP(p_value, 0.0, 1.0);
	bool changed = std::abs(v - value) > 0.0005;
	value = v;
	update_look();
	if (changed && built) {
		emit_signal("value_changed", value);
	}
}

void PrefabSlider::interact(double p_delta) {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h) {
		return;
	}
	if (dragging_hand.is_empty()) {
		for (const char *button : { "trigger", "grip" }) {
			String hand = clicking_hand(button);
			if (!hand.is_empty()) {
				dragging_hand = hand;
				dragging_button = button;
				buzz(hand, 0.3);
				break;
			}
		}
		if (dragging_hand.is_empty()) {
			return;
		}
	}
	if (!h->input_pressed(dragging_button, dragging_hand)) {
		dragging_hand = "";
		Dictionary d;
		d["value"] = value;
		emit_world_event(prefab_name() + "_set", d);
		return;
	}
	// Closest point on the drag line to the pointer ray, in local space.
	Dictionary ray = h->aim_ray(dragging_hand);
	Transform3D inv = get_global_transform().affine_inverse();
	Vector3 o = inv.xform(Vector3(ray["origin"]));
	Vector3 d = inv.basis.xform(Vector3(ray["direction"])).normalized();
	Vector3 a, b;
	drag_line(a, b);
	Vector3 u = b - a;
	double len2 = u.length_squared();
	if (len2 < 1e-8) {
		return;
	}
	Vector3 w0 = a - o;
	double uu = len2, ud = u.dot(d), dd = d.dot(d), uw = u.dot(w0), dw = d.dot(w0);
	double denom = uu * dd - ud * ud;
	if (std::abs(denom) < 1e-9) {
		return; // ray parallel to the line
	}
	double t = (ud * dw - dd * uw) / denom; // 0 at a, 1 at b
	set_value(t);
}

// ---------------------------------------------------------------------------
// Lever

void PrefabLever::build() {
	const double s = size;
	Ref<BoxMesh> base;
	base.instantiate();
	base->set_size(Vector3(0.12, 0.04, 0.18) * s);
	add_mesh("base", base, Color(0.25, 0.25, 0.27))->set_position(Vector3(0, 0.02 * s, 0));

	knob = memnew(Node3D); // the pivot
	knob->set_name("_part_pivot");
	knob->set_position(Vector3(0, 0.04 * s, 0));
	add_child(knob);
	Ref<CylinderMesh> stick;
	stick.instantiate();
	stick->set_top_radius(0.01 * s);
	stick->set_bottom_radius(0.012 * s);
	stick->set_height(handle_length * s);
	add_mesh("stick", stick, Color(0.7, 0.7, 0.72), knob)->set_position(Vector3(0, handle_length * 0.5 * s, 0));
	Ref<SphereMesh> ball;
	ball.instantiate();
	ball->set_radius(0.03 * s);
	ball->set_height(0.06 * s);
	add_mesh("ball", ball, color, knob)->set_position(Vector3(0, handle_length * s, 0));

	add_box_collider(Vector3(0.12, 0.04 + handle_length + 0.03, 0.22) * s, Vector3(0, (0.04 + handle_length + 0.03) * 0.5 * s, 0));
	add_label(Vector3(0, 0.041 * s, 0.075 * s));
	update_look();
}

void PrefabLever::update_look() {
	if (knob) {
		// value 0: pulled back toward the user (+Z), 1: pushed forward (-Z)
		double angle = Math::deg_to_rad(40.0 - 80.0 * value);
		knob->set_rotation(Vector3(angle, 0, 0));
	}
}

void PrefabLever::drag_line(Vector3 &r_from, Vector3 &r_to) const {
	double r = handle_length * size;
	double y = 0.04 * size + r * std::cos(Math::deg_to_rad(40.0));
	double z = r * std::sin(Math::deg_to_rad(40.0));
	r_from = Vector3(0, y, z);
	r_to = Vector3(0, y, -z);
}

// ---------------------------------------------------------------------------
// TV

namespace {
const double CRT_LINE_Y = 0.01;
const double CRT_DOT_X = 0.012;
const double SMART_ZOOM = 0.92;
} // namespace

void PrefabTV::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_on", "on"), &PrefabTV::set_on);
	ClassDB::bind_method(D_METHOD("is_on"), &PrefabTV::is_on);
	ClassDB::bind_method(D_METHOD("toggle"), &PrefabTV::toggle);
	ClassDB::bind_method(D_METHOD("set_power_style", "style"), &PrefabTV::set_power_style);
	ClassDB::bind_method(D_METHOD("get_power_style"), &PrefabTV::get_power_style);
	ClassDB::bind_method(D_METHOD("set_cabinet", "cabinet"), &PrefabTV::set_cabinet);
	ClassDB::bind_method(D_METHOD("has_cabinet"), &PrefabTV::has_cabinet);
	ClassDB::bind_method(D_METHOD("set_glow", "energy"), &PrefabTV::set_glow);
	ClassDB::bind_method(D_METHOD("get_glow"), &PrefabTV::get_glow);
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "on"), "set_on", "is_on");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "power_style", PROPERTY_HINT_ENUM, "crt,smart"), "set_power_style", "get_power_style");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "cabinet"), "set_cabinet", "has_cabinet");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "glow"), "set_glow", "get_glow");
	ADD_SIGNAL(MethodInfo("toggled", PropertyInfo(Variant::BOOL, "on")));
}

void PrefabTV::set_cabinet(bool p_cabinet) {
	cabinet = p_cabinet;
	if (built) {
		rebuild();
	}
}

void PrefabTV::build() {
	const double s = size;
	const double lift = cabinet ? 0.0 : -0.5; // without the cabinet the stand foot sits on the surface
	auto box = [&](const char *name, const Vector3 &dims, const Vector3 &at, const Color &c, double metallic, double rough) {
		Ref<BoxMesh> m;
		m.instantiate();
		m->set_size(dims * s);
		MeshInstance3D *mi = add_mesh(name, m, c);
		Ref<StandardMaterial3D> mat = mi->get_material_override();
		mat->set_metallic(metallic);
		mat->set_roughness(rough);
		mi->set_position(at * s);
		return mi;
	};
	if (cabinet) {
		box("stand", Vector3(1.6, 0.5, 0.42), Vector3(0, 0.25, 0), Color::html("#2e2420"), 0.0, 0.55);
	}
	box("foot", Vector3(0.36, 0.02, 0.2), Vector3(0, 0.51 + lift, 0), Color::html("#1a1a1a"), 0.6, 0.3);
	box("neck", Vector3(0.08, 0.12, 0.03), Vector3(0, 0.57 + lift, -0.02), Color::html("#1a1a1a"), 0.6, 0.3);
	box("frame", Vector3(1.25, 0.73, 0.05), Vector3(0, 0.96 + lift, 0), Color::html("#111111"), 0.3, 0.4);

	Ref<QuadMesh> q;
	q.instantiate();
	q->set_size(Vector2(1.2, 0.68) * s);
	MeshInstance3D *screen = memnew(MeshInstance3D);
	screen->set_name("_part_screen");
	screen->set_mesh(q);
	screen->set_position(Vector3(0, 0.965 + lift, 0.0255) * s);
	Ref<Shader> shader = ResourceLoader::get_singleton()->load("res://assets/shaders/tv_screen.gdshader");
	screen_mat.instantiate();
	screen_mat->set_shader(shader);
	screen->set_material_override(screen_mat);
	add_child(screen);

	OmniLight3D *light = memnew(OmniLight3D);
	light->set_name("_part_glow");
	light->set_color(Color::html("#d060b0"));
	light->set_param(Light3D::PARAM_RANGE, 2.5 * s);
	light->set_position(Vector3(0, 0.96 + lift, 0.4) * s);
	add_child(light);
	glow = light;

	double top = 0.96 + lift + 0.365;
	add_box_collider(Vector3(cabinet ? 1.6 : 1.25, top, cabinet ? 0.42 : 0.2) * s, Vector3(0, top * 0.5, 0) * s);
	show_now();
}

void PrefabTV::show_now() {
	if (screen_mat.is_valid()) {
		screen_mat->set_shader_parameter("power_x", on ? 1.0 : CRT_DOT_X);
		screen_mat->set_shader_parameter("power_y", on ? 1.0 : CRT_LINE_Y);
		screen_mat->set_shader_parameter("flash", 0.0);
		screen_mat->set_shader_parameter("brightness", on ? 1.0 : 0.0);
		screen_mat->set_shader_parameter("zoom", 1.0);
		screen_mat->set_shader_parameter("logo", 0.0);
	}
	if (OmniLight3D *l = Object::cast_to<OmniLight3D>(glow)) {
		l->set_param(Light3D::PARAM_ENERGY, on ? glow_energy : 0.0);
	}
}

void PrefabTV::set_on(bool p_on) {
	if (on == p_on) {
		return;
	}
	on = p_on;
	if (!built || !is_inside_tree() || screen_mat.is_null()) {
		show_now();
		return;
	}
	if (anim.is_valid() && anim->is_valid()) {
		anim->kill();
	}
	if (glow_anim.is_valid() && glow_anim->is_valid()) {
		glow_anim->kill();
	}
	anim = create_tween();
	glow_anim = create_tween();
	if (on) {
		play_on();
	} else {
		play_off();
	}
	emit_signal("toggled", on);
	Dictionary d;
	d["on"] = on;
	emit_world_event("tv_toggled", d);
}

void PrefabTV::toggle() {
	set_on(!on);
}

void PrefabTV::play_off() {
	Ref<ShaderMaterial> m = screen_mat;
	if (power_style == "smart") {
		// The picture shrinks a little and fades to black.
		anim->tween_property(m.ptr(), "shader_parameter/zoom", SMART_ZOOM, 0.3)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_IN);
		anim->parallel()->tween_property(m.ptr(), "shader_parameter/brightness", 0.0, 0.3)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_IN);
		glow_anim->tween_property(glow, "light_energy", 0.0, 0.3);
		return;
	}
	// CRT: the picture collapses to a bright horizontal line, the line to a dot, and the dot fades.
	anim->tween_property(m.ptr(), "shader_parameter/flash", 0.7, 0.1);
	anim->parallel()->tween_property(m.ptr(), "shader_parameter/power_y", CRT_LINE_Y, 0.14)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_IN);
	anim->tween_property(m.ptr(), "shader_parameter/flash", 1.0, 0.04);
	anim->tween_property(m.ptr(), "shader_parameter/power_x", CRT_DOT_X, 0.18)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_IN);
	anim->tween_interval(0.1);
	anim->tween_property(m.ptr(), "shader_parameter/brightness", 0.0, 0.4);
	glow_anim->tween_property(glow, "light_energy", 0.0, 0.35);
}

void PrefabTV::play_on() {
	Ref<ShaderMaterial> m = screen_mat;
	if (power_style == "smart") {
		// Logo spinner on black, then the picture zooms in and fades up.
		m->set_shader_parameter("power_x", 1.0);
		m->set_shader_parameter("power_y", 1.0);
		m->set_shader_parameter("flash", 0.0);
		m->set_shader_parameter("brightness", 0.0);
		m->set_shader_parameter("zoom", SMART_ZOOM);
		anim->tween_property(m.ptr(), "shader_parameter/logo", 1.0, 0.25);
		anim->tween_interval(0.9);
		anim->tween_property(m.ptr(), "shader_parameter/logo", 0.0, 0.25);
		anim->tween_property(m.ptr(), "shader_parameter/brightness", 1.0, 0.45)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_OUT);
		anim->parallel()->tween_property(m.ptr(), "shader_parameter/zoom", 1.0, 0.45)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_OUT);
		glow_anim->tween_interval(1.3);
		glow_anim->tween_property(glow, "light_energy", glow_energy, 0.4);
		return;
	}
	// CRT: a dot appears, stretches into a line, and the line opens into the picture.
	m->set_shader_parameter("power_x", CRT_DOT_X);
	m->set_shader_parameter("power_y", CRT_LINE_Y);
	m->set_shader_parameter("flash", 1.0);
	m->set_shader_parameter("zoom", 1.0);
	m->set_shader_parameter("logo", 0.0);
	anim->tween_property(m.ptr(), "shader_parameter/brightness", 1.0, 0.08);
	anim->tween_property(m.ptr(), "shader_parameter/power_x", 1.0, 0.16)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_OUT);
	anim->tween_property(m.ptr(), "shader_parameter/power_y", 1.0, 0.2)->set_trans(Tween::TRANS_QUAD)->set_ease(Tween::EASE_OUT);
	anim->parallel()->tween_property(m.ptr(), "shader_parameter/flash", 0.0, 0.45);
	glow_anim->tween_interval(0.2);
	glow_anim->tween_property(glow, "light_energy", glow_energy, 0.4);
}

// ---------------------------------------------------------------------------
// Power button

void PrefabPowerButton::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_target", "object_id"), &PrefabPowerButton::set_target);
	ClassDB::bind_method(D_METHOD("get_target"), &PrefabPowerButton::get_target);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "target"), "set_target", "get_target");
	ADD_SIGNAL(MethodInfo("pressed"));
}

void PrefabPowerButton::build() {
	const double s = size;
	Ref<CylinderMesh> base;
	base.instantiate();
	base->set_top_radius(0.05 * s);
	base->set_bottom_radius(0.055 * s);
	base->set_height(0.02 * s);
	MeshInstance3D *b = add_mesh("base", base, Color::html("#2a2a2a"));
	b->set_position(Vector3(0, 0.01 * s, 0));
	Ref<CylinderMesh> c;
	c.instantiate();
	c->set_top_radius(0.035 * s);
	c->set_bottom_radius(0.035 * s);
	c->set_height(0.015 * s);
	cap = add_mesh("cap", c, Color(0.6, 0.6, 0.6), nullptr, true);
	cap->set_position(Vector3(0, 0.0275 * s, 0));
	cap_mat = cap->get_material_override();
	add_box_collider(Vector3(0.11, 0.05, 0.11) * s, Vector3(0, 0.025 * s, 0));
	add_label(Vector3(0, 0.001 * s, 0.075 * s));
	shown_state = -2;
	update_cap();
}

void PrefabPowerButton::update_cap() {
	BehaviorHost *h = BehaviorHost::get_singleton();
	Node3D *t = h ? h->find_object(target) : nullptr;
	int state = -1; // no target, or one without is_on()
	if (t && t->has_method("is_on")) {
		state = bool(t->call("is_on")) ? 1 : 0;
	}
	if (state == shown_state || cap_mat.is_null()) {
		return;
	}
	shown_state = state;
	Color col = state == 1 ? Color(0.25, 1.0, 0.4) : (state == 0 ? Color(1.0, 0.15, 0.1) : color);
	cap_mat->set_albedo(col);
	cap_mat->set_emission(col);
	cap_mat->set_emission_energy_multiplier(state == 1 ? 1.2 : 0.6);
}

void PrefabPowerButton::press(const String &p_hand) {
	buzz(p_hand, 0.5);
	if (cap) {
		Ref<Tween> t = create_tween();
		t->tween_property(cap, "position:y", (0.0275 - 0.008) * size, 0.06);
		t->tween_property(cap, "position:y", 0.0275 * size, 0.12);
	}
	BehaviorHost *h = BehaviorHost::get_singleton();
	Node3D *t = h ? h->find_object(target) : nullptr;
	if (t && t->has_method("toggle")) {
		t->call("toggle");
	}
	emit_signal("pressed");
	emit_world_event("button_pressed", Dictionary());
	update_cap();
}

void PrefabPowerButton::interact(double p_delta) {
	update_cap();
	String hand = clicking_hand("trigger");
	if (!hand.is_empty()) {
		press(hand);
		return;
	}
	// Tap with a controller: press within 8 cm, re-arm beyond 14 cm.
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h || !h->is_xr()) {
		return;
	}
	Vector3 p = get_global_transform().xform(Vector3(0, 0.03 * size, 0));
	const char *sides[2] = { "left", "right" };
	for (int i = 0; i < 2; i++) {
		double d = h->hand_transform(sides[i]).origin.distance_to(p);
		if (armed[i] && d < 0.08 * size) {
			armed[i] = false;
			press(sides[i]);
		} else if (d > 0.14 * size) {
			armed[i] = true;
		}
	}
}

// ---------------------------------------------------------------------------
// Movement

void PrefabMovement::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_speed", "speed"), &PrefabMovement::set_speed);
	ClassDB::bind_method(D_METHOD("get_speed"), &PrefabMovement::get_speed);
	ClassDB::bind_method(D_METHOD("set_turn", "turn"), &PrefabMovement::set_turn);
	ClassDB::bind_method(D_METHOD("get_turn"), &PrefabMovement::get_turn);
	ClassDB::bind_method(D_METHOD("set_snap_degrees", "degrees"), &PrefabMovement::set_snap_degrees);
	ClassDB::bind_method(D_METHOD("get_snap_degrees"), &PrefabMovement::get_snap_degrees);
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "speed"), "set_speed", "get_speed");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "turn", PROPERTY_HINT_ENUM, "snap,smooth"), "set_turn", "get_turn");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "snap_degrees"), "set_snap_degrees", "get_snap_degrees");
}

void PrefabMovement::build() {
	// A small glowing ring with arrows' worth of meaning: "movement is on in this world".
	Ref<CylinderMesh> ring;
	ring.instantiate();
	ring->set_top_radius(0.12 * size);
	ring->set_bottom_radius(0.12 * size);
	ring->set_height(0.01);
	marker = add_mesh("marker", ring, Color(0.3, 0.8, 1.0), nullptr, true);
	if (label.is_empty()) {
		label = "movement (play mode)";
	}
	add_label(Vector3(0, 0.08 * size, 0));
}

void PrefabMovement::interact(double p_delta) {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h) {
		return;
	}
	bool play = h->play_mode;
	set_visible(!play);
	if (play && h->is_xr()) {
		loco.step(h->input_stick("left"), h->input_stick("right"), p_delta);
	}
}

// ---------------------------------------------------------------------------
// Teleport

void PrefabTeleport::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_hand", "hand"), &PrefabTeleport::set_hand);
	ClassDB::bind_method(D_METHOD("get_hand"), &PrefabTeleport::get_hand);
	ClassDB::bind_method(D_METHOD("set_turn", "turn"), &PrefabTeleport::set_turn);
	ClassDB::bind_method(D_METHOD("get_turn"), &PrefabTeleport::get_turn);
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "hand", PROPERTY_HINT_ENUM, "any,left,right"), "set_hand", "get_hand");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "turn", PROPERTY_HINT_ENUM, "snap,off"), "set_turn", "get_turn");
}

void PrefabTeleport::build() {
	// Edit-mode marker: a small glowing disc with a dot, like a landing spot.
	Ref<CylinderMesh> disc;
	disc.instantiate();
	disc->set_top_radius(0.12 * size);
	disc->set_bottom_radius(0.12 * size);
	disc->set_height(0.01);
	marker = add_mesh("marker", disc, Color(0.55, 0.5, 1.0), nullptr, true);
	if (label.is_empty()) {
		label = "teleport (play mode)";
	}
	add_label(Vector3(0, 0.08 * size, 0));

	// The arc and the landing ring live in world space (top level), hidden until you aim.
	arc_mat.instantiate();
	arc_mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	arc_mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	arc_mat->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
	arc_mat->set_flag(BaseMaterial3D::FLAG_ALBEDO_FROM_VERTEX_COLOR, true);
	Ref<ImmediateMesh> im;
	im.instantiate();
	arc = memnew(MeshInstance3D);
	arc->set_name("_part_arc");
	arc->set_mesh(im);
	arc->set_material_override(arc_mat);
	arc->set_as_top_level(true);
	arc->set_visible(false);
	add_child(arc);
	Ref<TorusMesh> tm;
	tm.instantiate();
	tm->set_inner_radius(0.22);
	tm->set_outer_radius(0.27);
	ring = add_mesh("landing", tm, Color(0.45, 0.85, 1.0), nullptr, true);
	ring->set_as_top_level(true);
	ring->set_visible(false);
}

void PrefabTeleport::hide_arc() {
	if (arc) {
		arc->set_visible(false);
	}
	if (ring) {
		ring->set_visible(false);
	}
}

void PrefabTeleport::draw_arc(const std::vector<Vector3> &p_points, bool p_valid, const Vector3 &p_land) {
	Ref<ImmediateMesh> im = arc->get_mesh();
	im->clear_surfaces();
	if (p_points.size() < 2) {
		return;
	}
	Color c = p_valid ? Color(0.45, 0.85, 1.0, 0.9) : Color(1.0, 0.35, 0.35, 0.7);
	Vector3 eye = wordspace::Locomotion::head ? wordspace::Locomotion::head->get_global_position() : Vector3(0, 1.6, 0);
	// A ribbon that always faces the eye, 2.5 cm wide.
	im->surface_begin(Mesh::PRIMITIVE_TRIANGLE_STRIP, arc_mat);
	for (size_t i = 0; i < p_points.size(); i++) {
		Vector3 a = p_points[i];
		Vector3 seg = p_points[std::min(i + 1, p_points.size() - 1)] - p_points[i > 0 && i + 1 == p_points.size() ? i - 1 : i];
		Vector3 side = seg.cross(eye - a);
		side = side.length() > 1e-5 ? side.normalized() * 0.0125 : Vector3(0.0125, 0, 0);
		Color ci = c;
		ci.a *= 0.3 + 0.7 * (double)i / (double)(p_points.size() - 1); // fades in from the hand
		im->surface_set_color(ci);
		im->surface_add_vertex(a - side);
		im->surface_set_color(ci);
		im->surface_add_vertex(a + side);
	}
	im->surface_end();
	arc->set_global_transform(Transform3D());
	arc->set_visible(true);
	ring->set_visible(p_valid);
	if (p_valid) {
		ring->set_global_transform(Transform3D(Basis(), p_land + Vector3(0, 0.02, 0)));
	}
}

void PrefabTeleport::interact(double p_delta) {
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (!h) {
		return;
	}
	bool play = h->play_mode;
	if (marker) {
		marker->set_visible(!play);
	}
	if (Node3D *l = Object::cast_to<Node3D>(get_node_or_null(NodePath("_part_label")))) {
		l->set_visible(!play);
	}
	if (!play || !h->is_xr()) {
		aiming = -1;
		hide_arc();
		return;
	}
	const char *sides[2] = { "left", "right" };
	if (aiming < 0) {
		for (int i = 0; i < 2; i++) {
			if (hand != "any" && hand != sides[i]) {
				continue;
			}
			Vector2 s = h->input_stick(sides[i]);
			if (s.y > 0.6 && std::abs(s.x) < 0.6) {
				aiming = i;
				break;
			}
		}
	}
	if (aiming >= 0) {
		Vector2 s = h->input_stick(sides[aiming]);
		Dictionary r = h->aim_ray(sides[aiming]);
		std::vector<Vector3> pts;
		Vector3 land;
		Ref<World3D> w = get_world_3d();
		bool ok = wordspace::Locomotion::teleport_arc(w.ptr(), r["origin"], r["direction"], pts, land);
		if (s.length() < 0.3) {
			// Stick let go: go there if the arc ended on ground.
			if (ok) {
				wordspace::Locomotion::teleport(land);
				buzz(sides[aiming], 0.3);
				Dictionary d;
				d["position"] = land;
				emit_world_event("teleported", d);
			}
			aiming = -1;
			hide_arc();
		} else {
			draw_arc(pts, ok, land);
		}
	}
	if (turn) {
		// The stick that isn't aiming turns (with hand "any", the right one when nothing aims).
		int t = aiming == 1 ? 0 : 1;
		if (hand == "right" && aiming < 0) t = 0;
		loco.step(Vector2(), h->input_stick(sides[t]), p_delta);
	}
}

// ---------------------------------------------------------------------------
// Library

namespace prefab_library {

json list() {
	return json::array({
			{ { "name", "push_button" },
					{ "description", "A round push button on a small base. Click it with the trigger while pointing, or poke it with a hand in VR." },
					{ "signals", json::array({ "pressed()", "released()" }) },
					{ "event", "button_pressed" } },
			{ { "name", "toggle_switch" },
					{ "description", "An on/off switch with a green light when on. Click or poke to flip it." },
					{ "signals", json::array({ "toggled(on: bool)" }) },
					{ "properties", json::array({ "on: bool (set it to switch without a click)" }) },
					{ "event", "switch_toggled" } },
			{ { "name", "slider" },
					{ "description", "A 40 cm slider. Point at it, hold trigger or grip and move the pointer to slide the knob." },
					{ "signals", json::array({ "value_changed(value: float)  # 0..1" }) },
					{ "properties", json::array({ "value: float 0..1" }) },
					{ "event", "slider_set (when let go)" } },
			{ { "name", "lever" },
					{ "description", "A tall lever with a ball handle. Grab it like the slider and push it away (value 1) or pull it back (0)." },
					{ "signals", json::array({ "value_changed(value: float)  # 0..1" }) },
					{ "properties", json::array({ "value: float 0..1" }) },
					{ "event", "lever_set (when let go)" } },
			{ { "name", "tv" },
					{ "description", "A 1.2 m flat TV on a low wooden cabinet, playing a retro neon sunset. Turns on and off with an animation." },
					{ "signals", json::array({ "toggled(on: bool)" }) },
					{ "methods", json::array({ "toggle()", "set_on(on)", "is_on()" }) },
					{ "params", { { "on", "bool, default true" }, { "power_style", "\"crt\" (squeeze to a line and a dot, default) or \"smart\" (fade, then a logo spinner)" },
										{ "cabinet", "bool, default true; false puts the TV's own foot on the surface" }, { "glow", "screen glow light energy, default 0.5" } } },
					{ "event", "tv_toggled" },
					{ "tip", "Add a power_button with params {\"target\": <tv id>} to switch it." } },
			{ { "name", "movement" },
					{ "description", "Lets the user walk around in play mode with the thumbsticks, like in edit mode (left stick moves where they look, right stick turns). Add it when the user wants default movement in their game or world. Invisible in play mode; a small ring marks it in edit mode. One per world is enough." },
					{ "params", { { "speed", "metres per second, default 2" }, { "turn", "\"snap\" (default) or \"smooth\"" }, { "snap_degrees", "default 30" } } },
					{ "tip", "If the user turned on reduced motion (a comfort setting), the stick moves a ghost of them and they jump there on release; turning is snap. Nothing to set here." } },
			{ { "name", "teleport" },
					{ "description", "Classic point-and-teleport for play mode: push a thumbstick forward and an arc comes out of that controller; let go and the user lands where it ends (on floor-like ground; red arc = can't land). The other stick snap-turns. Add it when the user wants teleport movement in their game or world. Invisible in play mode; a small disc marks it in edit mode. One per world is enough." },
					{ "params", { { "hand", "\"any\" (default), \"left\" or \"right\": which stick aims" }, { "turn", "\"snap\" (default) or \"off\"" } } },
					{ "event", "teleported" },
					{ "tip", "With a movement prefab in the same world, set hand \"right\" and turn \"off\" here, so the left stick walks and the right stick teleports." } },
			{ { "name", "power_button" },
					{ "description", "A small round button that toggles another object (a tv, a toggle_switch, anything with toggle()). Its cap glows green while the target is on, red while off." },
					{ "signals", json::array({ "pressed()" }) },
					{ "params", { { "target", "object id to toggle" } } },
					{ "event", "button_pressed" } },
	});
}

Prefab *create(const std::string &p_name) {
	if (p_name == "push_button" || p_name == "button") return memnew(PrefabPushButton);
	if (p_name == "toggle_switch" || p_name == "toggle" || p_name == "switch") return memnew(PrefabToggle);
	if (p_name == "slider") return memnew(PrefabSlider);
	if (p_name == "lever") return memnew(PrefabLever);
	if (p_name == "tv" || p_name == "television") return memnew(PrefabTV);
	if (p_name == "power_button") return memnew(PrefabPowerButton);
	if (p_name == "movement" || p_name == "locomotion" || p_name == "smooth_movement") return memnew(PrefabMovement);
	if (p_name == "teleport" || p_name == "teleporter" || p_name == "point_and_teleport") return memnew(PrefabTeleport);
	return nullptr;
}

} // namespace prefab_library

} // namespace godot
