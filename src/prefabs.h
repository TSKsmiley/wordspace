// Ready-made interactive pieces Claude can drop into the world when the user
// doesn't ask for anything specific ("put a button there"): push button,
// toggle switch, slider and lever. Each is a world object (a StaticBody3D under
// Objects) that builds its own parts, handles pointing, trigger and poking
// itself, and emits signals that behaviors connect to:
//
//   PrefabPushButton  pressed(), released()
//   PrefabToggle      toggled(on: bool)
//   PrefabSlider      value_changed(value: float)   value 0..1
//   PrefabLever       value_changed(value: float)   value 0..1 (back..forward)
//
// Parts are children named "_part_*" and are rebuilt in _ready(), so undo
// snapshots (Node::duplicate) and saved copies come back clean. State that
// matters (label, colour, on, value) is a storage property.
#pragma once

#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/tween.hpp>

#include <nlohmann/json.hpp>

#include "locomotion.h"

namespace godot {

class Prefab : public StaticBody3D {
	GDCLASS(Prefab, StaticBody3D)

public:
	void _ready() override;
	void _process(double p_delta) override;

	void set_label(const String &p_label);
	String get_label() const { return label; }
	void set_color(const Color &p_color);
	Color get_color() const { return color; }
	void set_size(double p_size) { size = p_size; }
	double get_size() const { return size; }

	// What the prefab is, for list_objects/inspect.
	virtual String prefab_name() const { return "prefab"; }

protected:
	static void _bind_methods();

	virtual void build() {}
	virtual void interact(double p_delta) {}

	void rebuild();
	MeshInstance3D *add_mesh(const String &p_name, const Ref<Mesh> &p_mesh, const Color &p_color, Node3D *p_parent = nullptr, bool p_glow = false);
	void add_box_collider(const Vector3 &p_size, const Vector3 &p_center);
	void add_label(const Vector3 &p_position);
	void emit_world_event(const String &p_type, const Dictionary &p_data);
	void buzz(const String &p_hand, double p_strength = 0.4);
	// The hand that pressed `button` this frame while pointing at this prefab, or "".
	String clicking_hand(const String &p_button = "trigger") const;
	// A controller close to a point on this prefab (poking it in VR), or "".
	String poking_hand(const Vector3 &p_local_point, double p_radius) const;

	String label;
	Color color = Color(0.85, 0.2, 0.2);
	double size = 1.0;
	bool built = false;
};

class PrefabPushButton : public Prefab {
	GDCLASS(PrefabPushButton, Prefab)

public:
	String prefab_name() const override { return "push_button"; }
	bool is_down() const { return down; }

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;

private:
	void set_down(bool p_down, const String &p_hand);
	MeshInstance3D *cap = nullptr;
	bool down = false;
	String held_by; // "trigger:left", "poke:right", ...
	double cap_y = 0.0;
};

class PrefabToggle : public Prefab {
	GDCLASS(PrefabToggle, Prefab)

public:
	String prefab_name() const override { return "toggle_switch"; }
	void set_on(bool p_on);
	bool is_on() const { return on; }
	void toggle();

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;

private:
	void update_look();
	bool on = false;
	Node3D *rocker = nullptr;
	Ref<StandardMaterial3D> light_mat;
	bool poked = false;
};

// Slider and lever share the drag logic: grab with trigger or grip while
// pointing at it, move the ray, let go.
class PrefabSlider : public Prefab {
	GDCLASS(PrefabSlider, Prefab)

public:
	String prefab_name() const override { return "slider"; }
	void set_value(double p_value);
	double get_value() const { return value; }

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;
	virtual void update_look();
	// Line (in local space) the pointer drags along, and the value at its ends.
	virtual void drag_line(Vector3 &r_from, Vector3 &r_to) const;

	double value = 0.5;
	Node3D *knob = nullptr;
	String dragging_hand;
	String dragging_button;
	double length = 0.4;
};

class PrefabLever : public PrefabSlider {
	GDCLASS(PrefabLever, PrefabSlider)

public:
	String prefab_name() const override { return "lever"; }

protected:
	static void _bind_methods() {}
	void build() override;
	void update_look() override;
	void drag_line(Vector3 &r_from, Vector3 &r_to) const override;

private:
	double handle_length = 0.3;
};

// A flat TV on a low cabinet, showing the retro sunset shader Claude made in
// the user's first sessions. power_style "crt" (squeeze to a line and a dot)
// or "smart" (zoom-fade off, logo spinner on).
class PrefabTV : public Prefab {
	GDCLASS(PrefabTV, Prefab)

public:
	String prefab_name() const override { return "tv"; }
	void set_on(bool p_on);
	bool is_on() const { return on; }
	void toggle();
	void set_power_style(const String &p_style) { power_style = p_style; }
	String get_power_style() const { return power_style; }
	void set_cabinet(bool p_cabinet);
	bool has_cabinet() const { return cabinet; }
	void set_glow(double p_glow) { glow_energy = p_glow; }
	double get_glow() const { return glow_energy; }

protected:
	static void _bind_methods();
	void build() override;

private:
	void show_now();
	void play_off();
	void play_on();
	bool on = true;
	bool cabinet = true;
	String power_style = "crt";
	double glow_energy = 0.5;
	Ref<ShaderMaterial> screen_mat;
	Node3D *glow = nullptr;
	Ref<Tween> anim;
	Ref<Tween> glow_anim;
};

// A small round button whose cap glows green while its target is on and red
// while off. Pressing it calls toggle() on the target object (a tv, a
// toggle_switch, or anything with a toggle() method) and emits pressed().
class PrefabPowerButton : public Prefab {
	GDCLASS(PrefabPowerButton, Prefab)

public:
	String prefab_name() const override { return "power_button"; }
	void set_target(const String &p_target) { target = p_target; }
	String get_target() const { return target; }

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;

private:
	void press(const String &p_hand);
	void update_cap();
	String target;
	MeshInstance3D *cap = nullptr;
	Ref<StandardMaterial3D> cap_mat;
	bool armed[2] = { false, false }; // start disarmed so a hand resting there doesn't press
	int shown_state = -2;
};

// Thumbstick movement for play mode: the same movement edit mode has (left stick walks where
// you look, right stick turns). Only a small marker shows, and only in edit mode.
class PrefabMovement : public Prefab {
	GDCLASS(PrefabMovement, Prefab)

public:
	String prefab_name() const override { return "movement"; }
	void set_speed(double p_speed) { loco.speed = p_speed; }
	double get_speed() const { return loco.speed; }
	void set_turn(const String &p_turn) { loco.smooth_turn = p_turn == "smooth"; }
	String get_turn() const { return loco.smooth_turn ? "smooth" : "snap"; }
	void set_snap_degrees(double p_deg) { loco.snap_degrees = p_deg; }
	double get_snap_degrees() const { return loco.snap_degrees; }

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;

private:
	wordspace::Locomotion loco;
	Node3D *marker = nullptr;
};

// Classic point-and-teleport for play mode: push a thumbstick forward and an arc comes out of
// that controller; let go and you land where it ends (if it ends on floor-like ground). The
// other stick's sideways push snap-turns, unless turn is "off" (use that next to a movement prefab).
class PrefabTeleport : public Prefab {
	GDCLASS(PrefabTeleport, Prefab)

public:
	String prefab_name() const override { return "teleport"; }
	void set_hand(const String &p_hand) { hand = p_hand; }
	String get_hand() const { return hand; }
	void set_turn(const String &p_turn) { turn = p_turn != "off"; }
	String get_turn() const { return turn ? "snap" : "off"; }

protected:
	static void _bind_methods();
	void build() override;
	void interact(double p_delta) override;

private:
	void hide_arc();
	void draw_arc(const std::vector<Vector3> &p_points, bool p_valid, const Vector3 &p_land);
	wordspace::Locomotion loco; // snap turns
	String hand = "any"; // which stick aims: "any", "left" or "right"
	bool turn = true;
	int aiming = -1; // 0 left, 1 right, -1 not aiming
	MeshInstance3D *marker = nullptr;
	MeshInstance3D *arc = nullptr;
	MeshInstance3D *ring = nullptr;
	Ref<StandardMaterial3D> arc_mat;
};

// The library of built-in prefabs, for the MCP tools.
namespace prefab_library {
nlohmann::json list();
// Creates a built-in prefab by name, or returns nullptr.
Prefab *create(const std::string &p_name);
} // namespace prefab_library

} // namespace godot
