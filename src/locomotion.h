#pragma once
// Moving around the world with the thumbsticks: smooth movement on the left stick (where you
// look, level), snap turns on the right stick (around your head). Edit mode always has it;
// in play mode the world owns the sticks, and a "movement" prefab brings the same movement back.

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/vector2.hpp>

namespace wordspace {

struct Locomotion {
	// The rig to move, set once by the app.
	static godot::Node3D *origin;
	static godot::Node3D *head;

	double speed = 2.0; // metres per second at full stick
	double snap_degrees = 30.0;
	bool smooth_turn = false; // true: turn continuously instead of snapping
	double turn_speed = 120.0; // degrees per second for smooth_turn

	// p_move: left stick, p_turn: right stick (x right, y forward).
	void step(const godot::Vector2 &p_move, const godot::Vector2 &p_turn, double p_delta);
	// Puts the user's feet at p_feet, optionally facing p_face (a point to look at).
	static void teleport(const godot::Vector3 &p_feet, const godot::Vector3 *p_face = nullptr);

private:
	bool turn_armed = true;
};

} // namespace wordspace
