// Runs the live behaviors Claude writes (milestone 2):
//  - the sandbox: behavior scripts live in <world>/behaviors/*.gd, which Claude
//    writes with its own file tools; the world folder is a git repo the app
//    commits to after each change
//  - static check (script_check.h) and compile (GDScript::reload) before load,
//    with errors handed back to Claude
//  - hot reload: changed files are picked up and attached instances replaced
//  - a watchdog that times every _tick() and switches off behaviors that are
//    too slow or keep erroring, plus a hang marker for loops that never return
//  - undo: one snapshot of the world (Objects and WorldBehaviors subtrees plus
//    the behavior files) at the start of each user turn
//  - the MCP tools for all of the above
#pragma once

#include "mcp_server.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <godot_cpp/classes/gd_script.hpp>
#include <godot_cpp/classes/logger.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/script_backtrace.hpp>

namespace godot {

class Behavior;

// Catches engine errors (OS.add_logger) so script errors can be tied to the
// behavior file they came from. Called from any thread.
class BehaviorErrorLogger : public Logger {
	GDCLASS(BehaviorErrorLogger, Logger)

public:
	struct Entry {
		std::string file; // resource path of the script, if one was found
		int line = 0;
		std::string message;
		bool warning = false;
	};

	void _log_error(const String &p_function, const String &p_file, int32_t p_line, const String &p_code,
			const String &p_rationale, bool p_editor_notify, int32_t p_error_type,
			const TypedArray<Ref<ScriptBacktrace>> &p_script_backtraces) override;
	void _log_message(const String &p_message, bool p_error) override {}

	void set_prefix(const std::string &p_prefix);
	std::vector<Entry> take();

protected:
	static void _bind_methods() {}

private:
	std::mutex mutex;
	std::string prefix; // only errors from scripts under this path are kept
	std::vector<Entry> entries;
};

class BehaviorHost {
public:
	struct Links {
		Node3D *root = nullptr; // the Wordspace node; WorldBehaviors is added under it
		Node3D *objects_root = nullptr;
		Node3D *head = nullptr;
		Node3D *left_hand = nullptr;
		Node3D *right_hand = nullptr;
		std::function<void(const String &)> set_status;
		bool xr = false; // false: flatscreen, input comes from mouse and keys
	};

	BehaviorHost();
	~BehaviorHost();

	static BehaviorHost *get_singleton() { return singleton; }

	// world_res: resource path of the world folder, e.g. "user://worlds/default".
	void setup(const Links &p_links, const String &p_world_res);
	void shutdown();
	void process(double p_delta);

	// MCP
	nlohmann::json tool_definitions() const;
	bool handles(const std::string &p_name) const;
	// Runs a tool call. Calls outside a user turn get a turn of their own so undo sees them.
	wordspace::ToolResult run_tool(const std::string &p_name, const nlohmann::json &p_args,
			const std::function<wordspace::ToolResult()> &p_other);

	// Turn boundaries: begin when a user request goes to Claude, end on its result.
	void begin_turn(const String &p_label);
	void end_turn();
	bool turn_in_progress() const { return turn_open; }
	// The open turn's number (to end only a turn you began), -1 when none is open.
	int64_t open_turn() const { return turn_open ? (int64_t)turn_number : -1; }
	// Something outside a tool call changed the world in this turn (e.g. the user moved an object), so undo keeps it.
	void mark_turn_changed() {
		if (turn_open) {
			turn_dirty = true;
		}
	}
	// Behavior events Claude hasn't seen (switched off, errors), for the next <context>.
	nlohmann::json take_unseen_events();

	// Extra system prompt text and the Claude Code permission rules for the sandbox.
	static std::string system_prompt();
	static std::vector<std::string> allowed_tools();
	static std::string claude_settings();

	// Library of prefabs and saved items (library.cpp). Saved items live in user://library/, shared by all worlds.
	// For world save/load: export_behaviors takes the Behavior nodes out of a subtree (call it on a copy)
	// and returns [{node_path, script, params, source, behavior_id, enabled}]; restore_behaviors writes
	// missing scripts into this world's behaviors/ and attaches them again through the checked path.
	nlohmann::json export_behaviors(Node *p_subtree);
	bool restore_behaviors(Node *p_subtree, const nlohmann::json &p_list, std::string &r_error);
	bool is_xr() const { return links.xr; }

	// Used by Behavior nodes.
	void register_behavior(Behavior *p_b);
	void unregister_behavior(Behavior *p_b);
	Node3D *find_object(const String &p_id) const;
	Array list_objects() const;
	Transform3D head_transform() const;
	Transform3D hand_transform(const String &p_side) const;
	void add_note(Behavior *p_b, const String &p_text);

	// Edit mode (false): the builder owns B/Y (talk), grip (grab) and the sticks (moving around);
	// behaviors read only trigger, A/X and menu. Play mode (true): behaviors get every button.
	bool play_mode = false;
	bool behavior_may_read(const String &p_button) const;

	// Controller input for behaviors. hand: "left", "right" or "any".
	// button: "trigger", "grip", "a"/"x", "b"/"y", "menu" or "stick" (click).
	bool input_pressed(const String &p_button, const String &p_hand);
	bool input_just_pressed(const String &p_button, const String &p_hand);
	bool input_just_released(const String &p_button, const String &p_hand);
	double input_value(const String &p_button, const String &p_hand);
	Vector2 input_stick(const String &p_hand);
	Dictionary aim_ray(const String &p_hand);
	Dictionary aim_hit(const String &p_hand, double p_max_distance);
	String pointing_hand(Node3D *p_node, const String &p_hand);
	void rumble(const String &p_hand, double p_strength, double p_seconds);
	void log_event(const String &p_type, const Dictionary &p_data);

	// A behavior is waiting for its background tasks to end (before it is freed).
	void set_waiting_for(Behavior *p_b, bool p_on);
	// Totals of background work for profile_performance: {ms_per_s, tasks_finished, running}.
	nlohmann::json background_profile(double p_seconds) const;

	// Profiling (perf_monitor.h). Time all behaviors' _tick() took in the last frame.
	double last_frame_tick_usec = 0.0;
	double now() const { return uptime; }
	// Every attached behavior with its tick cost over the last p_seconds:
	// [{behavior_id, object_id, script, enabled, avg_ms, max_ms, ticks, ms_per_s}], most expensive first.
	nlohmann::json tick_profile(double p_seconds) const;
	// Behaviors under p_node (for per-object costs): sum of their average tick ms over the window.
	double tick_ms_under(Node *p_node, double p_seconds) const;

	// Watchdog limits.
	double budget_usec = 2000.0; // per behavior per frame
	int slow_frames_limit = 45; // consecutive slow ticks before switching off
	double spike_usec = 50000.0; // a single tick this slow switches off at once
	int error_limit = 10; // runtime errors within error_window seconds
	double error_window = 5.0;

private:
	struct Compiled {
		std::string source;
		Ref<GDScript> script; // null if it failed
		nlohmann::json issues; // static check issues and compile errors
		bool ok = false;
	};
	struct Snapshot {
		Node *objects = nullptr;
		Node *world = nullptr;
		std::vector<std::pair<int, Node *>> scenery; // sky, sun, floor...: (index under the root, copy)
		std::map<std::string, std::string> files; // relative path -> source
		std::string label;
	};
	struct ScriptErrors {
		std::deque<double> times; // uptime of recent runtime errors
		nlohmann::json last; // last error
		int total = 0;
	};

	// Paths: rel is relative to the world folder ("behaviors/spin.gd").
	bool valid_rel(const std::string &p_rel, std::string &r_error) const;
	String res_path(const std::string &p_rel) const;
	std::string abs_path(const std::string &p_rel) const;
	std::map<std::string, std::string> read_behavior_files() const;

	Compiled &compile(const std::string &p_rel, const std::string &p_source);
	Behavior *instantiate(const Compiled &p_c, const std::string &p_rel, const String &p_id, const Dictionary &p_params);
	Behavior *find_behavior(const String &p_id) const;
	std::vector<Behavior *> behaviors() const;
	void scan_files(bool p_force);
	void hot_reload(const std::string &p_rel);
	void collect_runtime_errors();
	double finish_background_tasks(Behavior *p_b); // returns main-thread usec spent in done callbacks
	void disable(Behavior *p_b, const std::string &p_reason);
	void push_event(nlohmann::json p_event);
	nlohmann::json describe(Behavior *p_b) const;

	Snapshot capture();
	void restore(Snapshot &p_s);
	void copy_scenery_properties(Node *p_saved, Node *p_live);
	void free_snapshot(Snapshot &p_s);
	void git(const std::string &p_message);
	void git_worker();
	void write_api_doc();
	void hang_watch();

	enum { BTN_TRIGGER, BTN_GRIP, BTN_AX, BTN_BY, BTN_MENU, BTN_STICK, BTN_COUNT };
	struct HandInput {
		bool down[BTN_COUNT] = {};
		float value[BTN_COUNT] = {};
		Vector2 stick;
	};
	struct HitCache {
		uint64_t frame = 0;
		bool hit = false;
		double max_distance = 0.0;
		Vector3 from, to, position, normal;
		uint64_t collider = 0; // ObjectID
	};
	void update_input();
	int button_index(const String &p_button) const;
	int hand_mask(const String &p_hand) const; // bit 0 left, bit 1 right
	Transform3D aim_transform(int p_hand) const;
	const HitCache &raycast(int p_hand, double p_max_distance);
	bool ray_hits_node(int p_hand, Node3D *p_node, double p_max_distance);
	wordspace::ToolResult tool_test_input(const nlohmann::json &p_args);
	wordspace::ToolResult tool_list_prefabs(const nlohmann::json &p_args);
	wordspace::ToolResult tool_insert_prefab(const nlohmann::json &p_args);
	wordspace::ToolResult tool_save_prefab(const nlohmann::json &p_args);
	Transform3D placement(const Vector3 &p_position, const Vector3 &p_normal) const;
	String unique_object_id(const String &p_base) const;

	nlohmann::json attach_script(Node3D *p_target, const std::string &p_rel, const Dictionary &p_params, bool &r_ok);
	wordspace::ToolResult tool_attach(const nlohmann::json &p_args);
	wordspace::ToolResult tool_detach(const nlohmann::json &p_args);
	wordspace::ToolResult tool_set_enabled(const nlohmann::json &p_args);
	wordspace::ToolResult tool_list(const nlohmann::json &p_args);
	wordspace::ToolResult tool_check(const nlohmann::json &p_args);
	wordspace::ToolResult tool_errors(const nlohmann::json &p_args);
	wordspace::ToolResult tool_undo(const nlohmann::json &p_args);

	static BehaviorHost *singleton;

	Links links;
	Node3D *world_root = nullptr; // "WorldBehaviors"
	String world_res; // "user://worlds/default"
	std::string world_abs; // absolute path of the same
	std::string sandbox_prefix; // "user://worlds/default/"
	bool ready = false;
	bool test_tools = false;
	uint64_t frame = 0;
	HandInput input_now[2], input_before[2];
	HitCache hits[2];
	int test_input[2][BTN_COUNT]; // --test-tools overrides: -1 none, 0 up, 1 down
	double uptime = 0.0;
	double next_scan = 0.0;
	int next_behavior_number = 1;

	Ref<BehaviorErrorLogger> logger;
	std::vector<uint64_t> registry; // ObjectIDs of Behavior nodes in the tree
	std::map<std::string, Compiled> compiled; // by rel path
	std::map<std::string, std::string> known_files; // what the last scan saw
	std::map<std::string, ScriptErrors> script_errors;
	std::deque<nlohmann::json> events; // last 100
	size_t unseen_from = 0; // events[unseen_from..] not yet in a <context>
	uint64_t event_counter = 0;

	// Undo
	bool turn_open = false;
	bool turn_auto = false;
	bool turn_dirty = false;
	bool turn_has_pending = false;
	Snapshot pending;
	std::vector<Snapshot> undo_stack; // oldest first
	int max_snapshots = 30;
	int turn_number = 0;

	// git runs on its own thread so commits never stall a frame
	std::thread git_thread;
	std::mutex git_mutex;
	std::condition_variable git_cv;
	std::deque<std::string> git_queue;
	bool git_stop = false;
	bool git_available = false;

	// Hang watchdog: if one _tick() runs for seconds, write a marker file so the
	// next start can tell Claude which script froze the app.
	std::thread hang_thread;
	std::atomic<bool> hang_stop{ false };
	std::atomic<uint64_t> ticking_since_usec{ 0 };
	std::mutex ticking_mutex;
	std::string ticking_script;
	std::vector<std::pair<std::string, uint64_t>> waiting_stack; // set_waiting_for
};

} // namespace godot
