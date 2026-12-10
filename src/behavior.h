// Base class for the GDScript behaviors Claude writes live. A generated script
// says `extends Behavior`; the app attaches it as a child node of the object it
// drives (`target`), or of the WorldBehaviors node for world-wide behaviors.
//
// The script hooks:
//   _ready()        once when attached (and again after a hot reload or undo)
//   _tick(delta)    every frame, timed by the watchdog (don't define _process)
//   _exit_tree()    when detached
// Helpers are listed in _bind_methods() and in the API doc the app writes for
// Claude (BehaviorHost::api_doc()).
#pragma once

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/signal.hpp>

namespace godot {

class Behavior : public Node3D {
	GDCLASS(Behavior, Node3D)

public:
	void _enter_tree() override;
	void _exit_tree() override;

	// Persistent state (storage properties, so Node::duplicate keeps them for undo).
	void set_behavior_id(const String &p_id) { behavior_id = p_id; }
	String get_behavior_id() const { return behavior_id; }
	void set_script_path(const String &p_path) { script_path = p_path; }
	String get_script_path() const { return script_path; }
	void set_params(const Dictionary &p_params) { params = p_params; }
	Dictionary get_params() const { return params; }
	void set_enabled(bool p_enabled);
	bool is_enabled() const { return enabled; }

	// Helpers for scripts.
	Node3D *get_target() const;
	double get_elapsed() const { return elapsed; }
	MeshInstance3D *spawn_shape(const String &p_shape, const Vector3 &p_size, const Color &p_color);
	Signal after(double p_seconds);
	Transform3D user_head() const;
	Transform3D user_hand(const String &p_side) const;
	Node3D *find_object(const String &p_id) const;
	Array list_objects() const;
	void note(const String &p_text);
	void log_event(const String &p_type, const Dictionary &p_data);

	// Watchdog bookkeeping (not saved).
	double elapsed = 0.0;
	double avg_usec = 0.0; // smoothed tick time
	int slow_frames = 0; // consecutive ticks over budget
	int tick_count = 0;
	int tick_method_state = -1; // -1 unknown, 0 none, 1 has _tick

protected:
	static void _bind_methods();

private:
	String behavior_id;
	String script_path;
	Dictionary params;
	bool enabled = true;
};

} // namespace godot
