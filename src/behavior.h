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

#include <atomic>
#include <vector>

#include <godot_cpp/classes/ref_counted.hpp>

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/signal.hpp>

namespace godot {

// One run_in_background() call: work runs on a WorkerThreadPool thread, the result goes
// to done on the main thread (BehaviorHost::process).
class BehaviorTask : public RefCounted {
	GDCLASS(BehaviorTask, RefCounted)

public:
	Callable work;
	Callable done;
	Variant result;
	int64_t pool_id = -1;
	int64_t id = 0;
	std::atomic<bool> finished{ false };
	double usec = 0.0; // time the work took (written by the worker before finished)
	void run();

protected:
	static void _bind_methods() {}
};

class Behavior : public Node3D {
	GDCLASS(Behavior, Node3D)

public:
	void _enter_tree() override;
	void _exit_tree() override;
	void _notification(int p_what);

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
	// Background work: work() runs on a worker thread, done(result) later on the main thread.
	int64_t run_in_background(const Callable &p_work, const Callable &p_done);
	bool background_busy() const { return !tasks.empty(); }
	bool background_cancelled() const { return bg_cancelled.load(); }
	Signal after(double p_seconds);
	Transform3D user_head() const;
	Transform3D user_hand(const String &p_side) const;
	Node3D *find_object(const String &p_id) const;
	Array list_objects() const;
	void note(const String &p_text);
	void log_event(const String &p_type, const Dictionary &p_data);

	// Controller input (see BehaviorHost). In flatscreen: left mouse/Enter = trigger,
	// F = grip, 1 = a/x, 2 = b/y, Tab = menu, 3 = stick click, arrows = stick, crosshair = aim.
	bool is_pressed(const String &p_button, const String &p_hand) const;
	bool just_pressed(const String &p_button, const String &p_hand) const;
	bool just_released(const String &p_button, const String &p_hand) const;
	double get_value(const String &p_button, const String &p_hand) const;
	Vector2 get_stick(const String &p_hand) const;
	Dictionary aim_ray(const String &p_hand) const;
	Dictionary aim_hit(const String &p_hand, double p_max_distance) const;
	bool is_pointing_at(Node3D *p_node, const String &p_hand) const;
	String pointing_hand(Node3D *p_node, const String &p_hand) const;
	bool clicked(Node3D *p_node, const String &p_button, const String &p_hand) const;
	void rumble(const String &p_hand, double p_strength, double p_seconds);

	// Watchdog bookkeeping (not saved).
	double elapsed = 0.0;
	double avg_usec = 0.0; // smoothed tick time
	int slow_frames = 0; // consecutive ticks over budget
	int tick_count = 0;
	int tick_method_state = -1; // -1 unknown, 0 none, 1 has _tick
	// Tick times per second of uptime, for profile_performance (perf_monitor.h): the last
	// PERF_SECONDS seconds, indexed by second % PERF_SECONDS.
	static constexpr int PERF_SECONDS = 32;
	struct PerfBucket {
		int64_t sec = -1;
		double sum_usec = 0.0;
		double max_usec = 0.0;
		int ticks = 0;
		double bg_usec = 0.0; // background work finished in this second (worker threads)
		int bg_tasks = 0;
		double last = -1.0; // uptime of the newest sample, so a window can skip a second that ended before it
	};
	PerfBucket perf_buckets[PERF_SECONDS];
	void record_tick(double p_uptime, double p_usec) {
		int64_t sec = (int64_t)p_uptime;
		PerfBucket &b = perf_buckets[sec % PERF_SECONDS];
		if (b.sec != sec) {
			b = PerfBucket();
			b.sec = sec;
		}
		b.last = p_uptime;
		b.sum_usec += p_usec;
		b.max_usec = p_usec > b.max_usec ? p_usec : b.max_usec;
		b.ticks++;
	}
	PerfBucket &bucket(double p_uptime) {
		int64_t sec = (int64_t)p_uptime;
		PerfBucket &b = perf_buckets[sec % PERF_SECONDS];
		if (b.sec != sec) {
			b = PerfBucket();
			b.sec = sec;
		}
		b.last = p_uptime;
		return b;
	}
	// Background tasks in flight (main thread only); waited for before the behavior is freed.
	static constexpr int MAX_BACKGROUND_TASKS = 4;
	std::vector<Ref<BehaviorTask>> tasks;
	std::atomic<bool> bg_cancelled{ false };
	int64_t task_counter = 0;
	void wait_for_tasks();

protected:
	static void _bind_methods();

private:
	String behavior_id;
	String script_path;
	Dictionary params;
	bool enabled = true;
};

} // namespace godot
