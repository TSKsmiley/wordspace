#pragma once
// Moving around the world with the thumbsticks: smooth movement on the left stick (where you
// look, level), snap turns on the right stick (around your head). Edit mode always has it;
// in play mode the world owns the sticks, and a "movement" prefab brings the same movement back.
// Fly (no-clip) mode, edit mode only: the left stick flies where the head looks, up and down
// included, and strafes level left/right. Nothing collides with the rig, so you pass through
// everything. Turning it off lands you back at the height you took off from.
//
// Reduced motion (a comfort setting, settings.cfg [comfort] reduced_motion, in the lobby's
// Settings page): the stick moves a see-through ghost of you instead of your view, and you
// jump to the ghost when you let go of the stick. Turning is always snap then. It applies to
// every Locomotion: edit mode, flying, and the movement prefab in play mode.
//
// teleport_arc() is the classic point-and-teleport arc, for the teleport prefab.

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/core/object_id.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <string>
#include <vector>

namespace wordspace {

struct Locomotion {
	// The rig to move, set once by the app.
	static godot::Node3D *origin;
	static godot::Node3D *head;

	double speed = 2.0; // metres per second at full stick
	double snap_degrees = 30.0;
	bool smooth_turn = false; // true: turn continuously instead of snapping
	double turn_speed = 120.0; // degrees per second for smooth_turn

	static bool reduced_motion;

	~Locomotion();

	double fly_speed = 3.0; // metres per second at full stick while flying

	bool flying() const { return fly; }
	// Starts or stops flying; stopping lands the rig at the height it took off from.
	void set_fly(bool p_on);

	// p_move: left stick, p_turn: right stick (x right, y forward).
	void step(const godot::Vector2 &p_move, const godot::Vector2 &p_turn, double p_delta);
	// Puts the user's feet at p_feet, optionally facing p_face (a point to look at).
	static void teleport(const godot::Vector3 &p_feet, const godot::Vector3 *p_face = nullptr);

	// Spoken fly-mode commands ("no clip", "fly mode", "stop flying", ...): -1 not one,
	// 0 off, 1 on, 2 toggle. Only short utterances count, so longer requests still go to Claude.
	static int parse_fly_speech(const std::string &p_text);

	// The ghost (reduced motion) is out: the stick is held and it has moved from you.
	bool ghosting() const { return ghost_active; }
	godot::Vector3 ghost_offset() const { return pending; }
	// Drops the ghost without moving (mode change, lobby, ...).
	void cancel_ghost();

	// Throws a parabola from p_from along p_dir (about 7 m/s, real gravity) and finds where it
	// lands. r_points gets the arc up to the hit. True if it hit ground you can stand on
	// (surface facing up); r_land is then the spot.
	static bool teleport_arc(godot::World3D *p_world, const godot::Vector3 &p_from, const godot::Vector3 &p_dir,
			std::vector<godot::Vector3> &r_points, godot::Vector3 &r_land);

private:
	bool turn_armed = true;
	bool fly = false;
	double ground_y = 0.0; // origin height when flying started
	godot::Vector3 pending; // reduced motion: how far the ghost is from you
	bool ghost_active = false;
	godot::ObjectID ghost_id;
	godot::Node3D *ghost_node(); // made on first use, beside the rig
	void place_ghost();
};

} // namespace wordspace
