#include "behavior_host.h"

#include "behavior.h"
#include "script_check.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

extern char **environ;

using nlohmann::json;
using wordspace::ToolResult;

namespace godot {

namespace {

std::string to_std(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

String to_godot(const std::string &s) {
	return String::utf8(s.c_str(), (int)s.size());
}

uint64_t now_usec() {
	return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now().time_since_epoch())
			.count();
}

json variant_to_json(const Variant &v) {
	json j = json::parse(to_std(JSON::stringify(v)), nullptr, false);
	return j.is_discarded() ? json() : j;
}

Variant json_to_variant(const json &j) {
	return JSON::parse_string(to_godot(j.dump()));
}

bool starts_with(const std::string &s, const std::string &p) {
	return s.compare(0, p.size(), p) == 0;
}

bool ends_with(const std::string &s, const std::string &p) {
	return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// Runs a program without a shell and waits for it. Returns its exit code, or -1.
int run_program(const std::vector<std::string> &args) {
	std::vector<char *> argv;
	for (const std::string &a : args) {
		argv.push_back(const_cast<char *>(a.c_str()));
	}
	argv.push_back(nullptr);
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
	pid_t pid = 0;
	int rc = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	if (rc != 0) {
		return -1;
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0) {
		return -1;
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Tools that only look at the world; a turn with only these leaves no undo step.
const std::set<std::string> &read_only_tools() {
	static const std::set<std::string> s = {
		"list_objects", "get_user_pose", "list_behaviors", "check_script", "get_errors",
		// scene-awareness tools from the world-tools branch
		"get_scene_tree", "inspect", "query_region", "get_class_info", "capture_view", "get_events",
	};
	return s;
}

json schema_string(const char *desc) {
	return { { "type", "string" }, { "description", desc } };
}

const char *API_DOC = R"DOC(# Wordspace behaviors

You can give objects in the world live behavior by writing GDScript (Godot 4.7).

1. Write a file under `behaviors/` in this folder, e.g. `behaviors/spin.gd`, with your Write tool.
2. Call `attach_behavior` with the object id (or `"world"` for a behavior that belongs to no object),
   the script path and optional `params`.
3. Editing an attached script reloads every instance of it automatically (state resets, `_ready()`
   runs again). Call `check_script` after an edit to see compile errors right away.

Every script must start with `extends Behavior`. A Behavior is a Node3D placed as a child of its
target object, at the object's origin, so anything you add as its child moves with the object.

## Hooks

- `_ready()`: setup, runs when attached, after a hot reload and after undo.
- `_tick(delta)`: per-frame logic. Do NOT define `_process` or `_physics_process`: the watchdog times
  `_tick` and switches off behaviors that take more than about 2 ms per frame for a while, take 50 ms
  once, or raise 10 errors within 5 s.
- `_exit_tree()`: cleanup when detached.
- Signals (`body_entered` on an Area3D you create, Timer timeouts, tweens) work as usual.

## What a Behavior has

- `target: Node3D`: the object this behavior drives (its parent). For world behaviors, the
  WorldBehaviors node at the origin.
- `params: Dictionary`: the `params` given to attach_behavior. Read with defaults:
  `params.get("speed", 1.0)`.
- `behavior_id: String`, `elapsed: float` (seconds since attached).
- `spawn_shape(shape, size: Vector3, color: Color) -> MeshInstance3D`: adds a visual child.
  shape is "box", "sphere", "cylinder", "cone", "capsule", "torus", "plane" or "prism".
- `after(seconds) -> Signal`: `await after(0.5)` waits half a second.
- `user_head() -> Transform3D`, `user_hand("left" | "right") -> Transform3D`: where the user is.
- `find_object(id) -> Node3D` (or null), `list_objects() -> Array[Node3D]`: objects in the world.
- `note(text)`: leaves a message for you in get_errors / the next request's context (use sparingly).
- `log_event(type, data: Dictionary)`: records a world event (e.g. a collision) in the event log.
- Everything a Node3D has: `position`, `rotation`, `create_tween()`, `add_child()`, `look_at()`, ...
  You may create nodes (`MeshInstance3D.new()`, `RigidBody3D.new()`, `Area3D.new()`, `OmniLight3D`
  ...) and add them as children of the behavior. Things you spawn as your own children vanish when
  the behavior is detached, which is usually what you want.

## Not allowed (the script is rejected before it loads)

`OS`, `FileAccess`, `DirAccess`, `ResourceLoader`, networking classes, `Engine`, `ClassDB`,
`ProjectSettings`, `Thread`, `Expression`, `GDScript`, `get_tree()`, `get_viewport()`, paths into
`/root`, `class_name`, `@tool`, and `load()`/`preload()` of anything but a literal path inside this
folder or `res://assets/`. `while true` is allowed but warned about: a loop that never ends freezes
the headset and nothing can stop it.

## Example

```gdscript
extends Behavior
# Spins the target and bobs it up and down.

var base_y := 0.0

func _ready():
	base_y = target.position.y

func _tick(delta):
	target.rotate_y(params.get("speed", 1.5) * delta)
	target.position.y = base_y + 0.1 * sin(elapsed * 2.0)
```

Units are metres, Y is up. Undo restores objects, behaviors and these files to before the last request.
)DOC";

} // namespace

// ---------------------------------------------------------------------------
// Logger

void BehaviorErrorLogger::set_prefix(const std::string &p_prefix) {
	std::lock_guard<std::mutex> lock(mutex);
	prefix = p_prefix;
}

void BehaviorErrorLogger::_log_error(const String &p_function, const String &p_file, int32_t p_line,
		const String &p_code, const String &p_rationale, bool p_editor_notify, int32_t p_error_type,
		const TypedArray<Ref<ScriptBacktrace>> &p_script_backtraces) {
	std::string pre;
	{
		std::lock_guard<std::mutex> lock(mutex);
		pre = prefix;
	}
	if (pre.empty()) {
		return;
	}
	Entry e;
	std::string file = to_std(p_file);
	if (starts_with(file, pre)) {
		e.file = file;
		e.line = p_line;
	} else {
		// An engine error raised from script code: find the sandbox frame.
		for (int i = 0; i < p_script_backtraces.size() && e.file.empty(); i++) {
			Ref<ScriptBacktrace> bt = p_script_backtraces[i];
			if (bt.is_null()) {
				continue;
			}
			for (int f = 0; f < bt->get_frame_count(); f++) {
				std::string ff = to_std(bt->get_frame_file(f));
				if (starts_with(ff, pre)) {
					e.file = ff;
					e.line = bt->get_frame_line(f);
					break;
				}
			}
		}
	}
	if (e.file.empty()) {
		return;
	}
	String msg = p_rationale.is_empty() ? p_code : p_rationale;
	if (!p_rationale.is_empty() && !p_code.is_empty() && p_rationale != p_code) {
		msg = p_rationale + String(" (") + p_code + String(")");
	}
	e.message = to_std(msg);
	e.warning = (p_error_type == 1); // ERROR_TYPE_WARNING
	std::lock_guard<std::mutex> lock(mutex);
	if (entries.size() < 1000) {
		entries.push_back(std::move(e));
	}
}

std::vector<BehaviorErrorLogger::Entry> BehaviorErrorLogger::take() {
	std::lock_guard<std::mutex> lock(mutex);
	std::vector<Entry> out;
	out.swap(entries);
	return out;
}

// ---------------------------------------------------------------------------
// Host setup

BehaviorHost *BehaviorHost::singleton = nullptr;

BehaviorHost::BehaviorHost() = default;

BehaviorHost::~BehaviorHost() {
	shutdown();
}

void BehaviorHost::setup(const Links &p_links, const String &p_world_res) {
	links = p_links;
	world_res = p_world_res.trim_suffix("/");
	world_abs = to_std(ProjectSettings::get_singleton()->globalize_path(world_res));
	sandbox_prefix = to_std(world_res) + "/";
	singleton = this;

	DirAccess::make_dir_recursive_absolute(to_godot(world_abs + "/behaviors"));
	DirAccess::make_dir_recursive_absolute(to_godot(world_abs + "/.wordspace"));
	write_api_doc();

	world_root = memnew(Node3D);
	world_root->set_name("WorldBehaviors");
	links.root->add_child(world_root);

	logger.instantiate();
	logger->set_prefix(sandbox_prefix);
	OS::get_singleton()->add_logger(logger);

	// A script froze the app last time?
	std::string marker = world_abs + "/.wordspace/hung.txt";
	std::ifstream hung(marker);
	if (hung) {
		std::string script((std::istreambuf_iterator<char>(hung)), std::istreambuf_iterator<char>());
		hung.close();
		std::remove(marker.c_str());
		push_event({ { "type", "froze_last_time" }, { "script", script },
				{ "message", "Last session froze inside this script's _tick() (a loop that never ended?). Fix it before attaching it again." } });
	}

	// The world folder is a git repo, so every change Claude makes has history.
	git_available = run_program({ "git", "--version" }) == 0;
	if (git_available) {
		if (!DirAccess::dir_exists_absolute(to_godot(world_abs + "/.git"))) {
			run_program({ "git", "-C", world_abs, "init", "-q" });
		}
		run_program({ "git", "-C", world_abs, "config", "user.name", "Wordspace" });
		run_program({ "git", "-C", world_abs, "config", "user.email", "wordspace@localhost" });
		git_stop = false;
		git_thread = std::thread([this]() { git_worker(); });
		git("session start");
	}

	hang_stop = false;
	hang_thread = std::thread([this]() { hang_watch(); });

	known_files = read_behavior_files();
	// --test-tools adds begin_turn/end_turn tools so tests can act out user turns without Claude.
	test_tools = OS::get_singleton()->get_cmdline_user_args().has("--test-tools");
	ready = true;
}

void BehaviorHost::shutdown() {
	if (!ready) {
		return;
	}
	ready = false;
	hang_stop = true;
	if (hang_thread.joinable()) {
		hang_thread.join();
	}
	{
		std::lock_guard<std::mutex> lock(git_mutex);
		git_stop = true;
	}
	git_cv.notify_all();
	if (git_thread.joinable()) {
		git_thread.join();
	}
	if (logger.is_valid()) {
		OS::get_singleton()->remove_logger(logger);
		logger.unref();
	}
	if (turn_has_pending) {
		free_snapshot(pending);
		turn_has_pending = false;
	}
	for (Snapshot &s : undo_stack) {
		free_snapshot(s);
	}
	undo_stack.clear();
	compiled.clear();
	if (singleton == this) {
		singleton = nullptr;
	}
}

void BehaviorHost::write_api_doc() {
	{
		std::ofstream f(world_abs + "/.wordspace/behavior_api.md", std::ios::trunc);
		f << API_DOC;
	}
	// Claude Code loads CLAUDE.md from its working folder; import the API doc from it.
	const std::string import_line = "@.wordspace/behavior_api.md";
	std::string claude_md = world_abs + "/CLAUDE.md";
	std::string text;
	{
		std::ifstream in(claude_md);
		if (in) {
			text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		}
	}
	if (text.find(import_line) == std::string::npos) {
		std::ofstream out(claude_md, std::ios::app);
		if (text.empty()) {
			out << "# This world\n\nNotes about this world go here.\n\n";
		} else if (text.back() != '\n') {
			out << "\n";
		}
		out << "Behavior scripting API (kept up to date by the app):\n" << import_line << "\n";
	}
}

std::string BehaviorHost::system_prompt() {
	return " You can also give objects live behavior: write a GDScript file under behaviors/ in your working "
		   "folder with your Write tool (it must `extends Behavior`; the API is in .wordspace/behavior_api.md, "
		   "imported by CLAUDE.md), then call attach_behavior. Edits to attached scripts reload automatically; "
		   "call check_script after an edit to see compile errors. The <context> block may hold `behavior_events` "
		   "(errors, behaviors the watchdog switched off): deal with those if they matter for the request. "
		   "\"Undo that\" means the undo tool, which rolls back your whole last turn.";
}

std::vector<std::string> BehaviorHost::allowed_tools() {
	// Reads inside the working folder need no rule; writes only under behaviors/.
	return { "Edit(./behaviors/**)", "Write(./behaviors/**)" };
}

// ---------------------------------------------------------------------------
// Paths and files

bool BehaviorHost::valid_rel(const std::string &p_rel, std::string &r_error) const {
	if (p_rel.empty()) {
		r_error = "script path is empty";
		return false;
	}
	if (p_rel.find("..") != std::string::npos || p_rel.find('\\') != std::string::npos || p_rel[0] == '/') {
		r_error = "script must be a path like behaviors/spin.gd inside the world folder";
		return false;
	}
	if (!starts_with(p_rel, "behaviors/") || !ends_with(p_rel, ".gd")) {
		r_error = "behavior scripts live in behaviors/ and end in .gd, like behaviors/spin.gd";
		return false;
	}
	return true;
}

String BehaviorHost::res_path(const std::string &p_rel) const {
	return world_res + String("/") + to_godot(p_rel);
}

std::string BehaviorHost::abs_path(const std::string &p_rel) const {
	return world_abs + "/" + p_rel;
}

std::map<std::string, std::string> BehaviorHost::read_behavior_files() const {
	std::map<std::string, std::string> out;
	std::function<void(const std::string &, int)> walk = [&](const std::string &rel_dir, int depth) {
		String dir = res_path(rel_dir);
		PackedStringArray files = DirAccess::get_files_at(dir);
		for (const String &f : files) {
			if (f.ends_with(".gd")) {
				std::string rel = rel_dir + "/" + to_std(f);
				out[rel] = to_std(FileAccess::get_file_as_string(res_path(rel)));
			}
		}
		if (depth < 4) {
			for (const String &d : DirAccess::get_directories_at(dir)) {
				if (!d.begins_with(".")) {
					walk(rel_dir + "/" + to_std(d), depth + 1);
				}
			}
		}
	};
	walk("behaviors", 0);
	return out;
}

// Normalises what Claude passes ("spin.gd", "behaviors/spin.gd", an absolute or user:// path).
static std::string normalise_script_arg(std::string p, const std::string &world_abs, const std::string &prefix) {
	if (starts_with(p, world_abs + "/")) {
		p = p.substr(world_abs.size() + 1);
	} else if (starts_with(p, prefix)) {
		p = p.substr(prefix.size());
	}
	if (starts_with(p, "./")) {
		p = p.substr(2);
	}
	if (!starts_with(p, "behaviors/") && p.find('/') == std::string::npos) {
		p = "behaviors/" + p;
	}
	return p;
}

// ---------------------------------------------------------------------------
// Compile and instantiate

BehaviorHost::Compiled &BehaviorHost::compile(const std::string &p_rel, const std::string &p_source) {
	auto it = compiled.find(p_rel);
	if (it != compiled.end() && it->second.source == p_source) {
		return it->second;
	}
	Ref<GDScript> previous;
	if (it != compiled.end() && it->second.ok) {
		previous = it->second.script;
	}

	Compiled c;
	c.source = p_source;
	c.issues = json::array();
	wordspace::ScriptCheckResult check = wordspace::check_behavior_script(p_source, sandbox_prefix);
	for (const wordspace::ScriptIssue &i : check.issues) {
		c.issues.push_back({ { "line", i.line }, { "message", i.message }, { "severity", i.is_error ? "error" : "warning" }, { "stage", "check" } });
	}
	if (check.ok()) {
		collect_runtime_errors(); // so older errors are not mistaken for compile errors
		String path = res_path(p_rel);
		Ref<GDScript> s;
		s.instantiate();
		s->set_source_code(to_godot(p_source));
		s->take_over_path(path);
		Error err = s->reload(false);
		std::string path_std = to_std(path);
		bool got_error = false;
		for (const BehaviorErrorLogger::Entry &e : logger->take()) {
			if (e.file != path_std) {
				continue; // runtime errors from other scripts while compiling: rare, dropped
			}
			got_error = got_error || !e.warning;
			c.issues.push_back({ { "line", e.line }, { "message", e.message }, { "severity", e.warning ? "warning" : "error" }, { "stage", "compile" } });
		}
		bool ok = (err == OK) && s->can_instantiate();
		if (ok && s->get_instance_base_type() != StringName("Behavior")) {
			ok = false;
			c.issues.push_back({ { "line", 1 }, { "message", "the script must extend Behavior" }, { "severity", "error" }, { "stage", "compile" } });
		}
		if (!ok && !got_error) {
			c.issues.push_back({ { "line", 0 }, { "message", "compile failed: " + to_std(UtilityFunctions::error_string(err)) }, { "severity", "error" }, { "stage", "compile" } });
		}
		if (ok) {
			c.script = s;
			c.ok = true;
		} else if (previous.is_valid()) {
			previous->take_over_path(path); // running instances keep reporting under the file's name
		}
	}
	Compiled &slot = compiled[p_rel];
	if (!c.ok && previous.is_valid()) {
		// Keep the last good script for instances that still run it; record the failure.
		c.script = previous;
	}
	slot = std::move(c);
	return slot;
}

Behavior *BehaviorHost::instantiate(const Compiled &p_c, const std::string &p_rel, const String &p_id, const Dictionary &p_params) {
	Behavior *b = memnew(Behavior);
	b->set_name(p_id);
	b->set_behavior_id(p_id);
	b->set_script_path(to_godot(p_rel));
	b->set_params(p_params);
	b->set_script(p_c.script);
	return b;
}

void BehaviorHost::register_behavior(Behavior *p_b) {
	registry.push_back(p_b->get_instance_id());
}

void BehaviorHost::unregister_behavior(Behavior *p_b) {
	uint64_t id = p_b->get_instance_id();
	registry.erase(std::remove(registry.begin(), registry.end(), id), registry.end());
}

std::vector<Behavior *> BehaviorHost::behaviors() const {
	std::vector<Behavior *> out;
	for (uint64_t id : registry) {
		Behavior *b = Object::cast_to<Behavior>(ObjectDB::get_instance(id));
		if (b && b->is_inside_tree()) {
			out.push_back(b);
		}
	}
	return out;
}

Behavior *BehaviorHost::find_behavior(const String &p_id) const {
	for (Behavior *b : behaviors()) {
		if (b->get_behavior_id() == p_id) {
			return b;
		}
	}
	return nullptr;
}

json BehaviorHost::describe(Behavior *p_b) const {
	Node *parent = p_b->get_parent();
	String object_id = (parent == world_root || !parent) ? String("world") : String(parent->get_name());
	return {
		{ "behavior_id", to_std(p_b->get_behavior_id()) },
		{ "object_id", to_std(object_id) },
		{ "script", to_std(p_b->get_script_path()) },
		{ "params", variant_to_json(p_b->get_params()) },
		{ "enabled", p_b->is_enabled() },
		{ "avg_tick_ms", std::round(p_b->avg_usec / 10.0) / 100.0 },
		{ "seconds", std::round(p_b->elapsed * 10.0) / 10.0 },
	};
}

// ---------------------------------------------------------------------------
// Per frame

void BehaviorHost::process(double p_delta) {
	if (!ready) {
		return;
	}
	uptime += p_delta;
	collect_runtime_errors();
	scan_files(false);

	for (Behavior *b0 : behaviors()) {
		uint64_t oid = b0->get_instance_id();
		Behavior *b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid));
		if (!b || !b->is_inside_tree() || !b->is_enabled() || !b->can_process()) {
			continue;
		}
		b->elapsed += p_delta;
		if (b->tick_method_state < 0) {
			b->tick_method_state = b->has_method("_tick") ? 1 : 0;
		}
		if (b->tick_method_state == 0) {
			continue;
		}
		{
			std::lock_guard<std::mutex> lock(ticking_mutex);
			ticking_script = to_std(b->get_script_path());
		}
		uint64_t t0 = now_usec();
		ticking_since_usec = t0;
		b->call("_tick", p_delta);
		uint64_t dt = now_usec() - t0;
		ticking_since_usec = 0;

		b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid)); // the tick may have freed it
		if (!b) {
			continue;
		}
		b->tick_count++;
		b->avg_usec = b->tick_count == 1 ? (double)dt : b->avg_usec * 0.9 + dt * 0.1;
		if (dt > spike_usec) {
			char buf[160];
			snprintf(buf, sizeof(buf), "one _tick() took %.0f ms (limit %.0f ms)", dt / 1000.0, spike_usec / 1000.0);
			disable(b, buf);
		} else if (dt > budget_usec) {
			if (++b->slow_frames >= slow_frames_limit) {
				char buf[160];
				snprintf(buf, sizeof(buf), "_tick() took over %.1f ms for %d frames in a row (average %.1f ms)",
						budget_usec / 1000.0, slow_frames_limit, b->avg_usec / 1000.0);
				disable(b, buf);
			}
		} else {
			b->slow_frames = 0;
		}
	}
}

void BehaviorHost::collect_runtime_errors() {
	if (logger.is_null()) {
		return;
	}
	std::vector<BehaviorErrorLogger::Entry> entries = logger->take();
	for (const BehaviorErrorLogger::Entry &e : entries) {
		if (e.warning || !starts_with(e.file, sandbox_prefix)) {
			continue;
		}
		std::string rel = e.file.substr(sandbox_prefix.size());
		ScriptErrors &se = script_errors[rel];
		bool new_message = !se.last.is_object() || se.last.value("message", "") != e.message;
		bool quiet_for_a_while = se.times.empty() || uptime - se.times.back() > error_window;
		se.times.push_back(uptime);
		while (!se.times.empty() && uptime - se.times.front() > error_window) {
			se.times.pop_front();
		}
		se.total++;
		se.last = { { "line", e.line }, { "message", e.message } };
		if (new_message || quiet_for_a_while) {
			push_event({ { "type", "runtime_error" }, { "script", rel }, { "line", e.line }, { "message", e.message } });
		}
		if ((int)se.times.size() >= error_limit) {
			std::string reason = std::to_string(se.times.size()) + " errors in " + std::to_string((int)error_window) +
					" s, last at line " + std::to_string(e.line) + ": " + e.message;
			for (Behavior *b : behaviors()) {
				if (b->is_enabled() && to_std(b->get_script_path()) == rel) {
					disable(b, reason);
				}
			}
			se.times.clear();
		}
	}
}

void BehaviorHost::disable(Behavior *p_b, const std::string &p_reason) {
	p_b->set_enabled(false);
	p_b->slow_frames = 0;
	push_event({ { "type", "switched_off" }, { "behavior_id", to_std(p_b->get_behavior_id()) },
			{ "script", to_std(p_b->get_script_path()) }, { "reason", p_reason } });
	UtilityFunctions::push_warning(to_godot("[wordspace] switched off " + to_std(p_b->get_behavior_id()) + ": " + p_reason));
	if (links.set_status) {
		links.set_status("Switched off " + p_b->get_behavior_id() + ": " + to_godot(p_reason));
	}
}

void BehaviorHost::push_event(json p_event) {
	p_event["n"] = ++event_counter;
	p_event["t"] = std::round(uptime * 10.0) / 10.0;
	events.push_back(std::move(p_event));
	while (events.size() > 100) {
		events.pop_front();
	}
}

json BehaviorHost::take_unseen_events() {
	json out = json::array();
	for (const json &e : events) {
		if (e.value("n", (uint64_t)0) > unseen_from && e.value("type", "") != "reloaded") {
			out.push_back(e);
		}
	}
	unseen_from = event_counter;
	if (out.size() > 10) {
		json last = json::array();
		for (size_t i = out.size() - 10; i < out.size(); i++) {
			last.push_back(out[i]);
		}
		return last;
	}
	return out;
}

void BehaviorHost::scan_files(bool p_force) {
	if (!p_force && uptime < next_scan) {
		return;
	}
	next_scan = uptime + 0.5;
	std::map<std::string, std::string> files = read_behavior_files();
	std::vector<std::string> changed;
	for (const auto &kv : files) {
		auto it = known_files.find(kv.first);
		if (it == known_files.end() || it->second != kv.second) {
			changed.push_back(kv.first);
		}
	}
	known_files = std::move(files);
	for (const std::string &rel : changed) {
		hot_reload(rel);
	}
}

void BehaviorHost::hot_reload(const std::string &p_rel) {
	auto f = known_files.find(p_rel);
	if (f == known_files.end()) {
		return;
	}
	auto prev = compiled.find(p_rel);
	if (prev != compiled.end() && prev->second.source == f->second) {
		return; // attach already compiled this version
	}
	Compiled &c = compile(p_rel, f->second);
	if (!c.ok) {
		push_event({ { "type", "compile_error" }, { "script", p_rel }, { "issues", c.issues } });
		if (links.set_status) {
			links.set_status(to_godot("Error in " + p_rel + ", the old version keeps running"));
		}
		return;
	}
	int replaced = 0;
	for (Behavior *b : behaviors()) {
		if (to_std(b->get_script_path()) != p_rel) {
			continue;
		}
		Node *parent = b->get_parent();
		int index = b->get_index();
		String id = b->get_behavior_id();
		Dictionary params = b->get_params();
		parent->remove_child(b);
		b->queue_free();
		Behavior *nb = instantiate(c, p_rel, id, params);
		parent->add_child(nb);
		parent->move_child(nb, index);
		replaced++;
	}
	script_errors.erase(p_rel);
	if (replaced > 0) {
		push_event({ { "type", "reloaded" }, { "script", p_rel }, { "instances", replaced } });
	}
}

// ---------------------------------------------------------------------------
// Helpers for Behavior nodes

Node3D *BehaviorHost::find_object(const String &p_id) const {
	if (!links.objects_root || p_id.is_empty() || p_id.contains("/") || p_id.contains(".") || p_id.contains(":")) {
		return nullptr;
	}
	return Object::cast_to<Node3D>(links.objects_root->get_node_or_null(NodePath(p_id)));
}

Array BehaviorHost::list_objects() const {
	Array out;
	if (!links.objects_root) {
		return out;
	}
	for (int i = 0; i < links.objects_root->get_child_count(); i++) {
		if (Node3D *n = Object::cast_to<Node3D>(links.objects_root->get_child(i))) {
			out.push_back(n);
		}
	}
	return out;
}

Transform3D BehaviorHost::head_transform() const {
	return links.head ? links.head->get_global_transform() : Transform3D();
}

Transform3D BehaviorHost::hand_transform(const String &p_side) const {
	Node3D *n = p_side.to_lower().begins_with("l") ? links.left_hand : links.right_hand;
	return n ? n->get_global_transform() : Transform3D();
}

void BehaviorHost::add_note(Behavior *p_b, const String &p_text) {
	push_event({ { "type", "note" }, { "behavior_id", to_std(p_b->get_behavior_id()) }, { "text", to_std(p_text.left(500)) } });
}

void BehaviorHost::log_event(const String &p_type, const Dictionary &p_data) {
	// The event log lives on the Wordspace node in the world-tools branch; use it if it is there.
	if (links.root && links.root->has_method("log_event")) {
		links.root->call("log_event", p_type, p_data);
	}
}

// ---------------------------------------------------------------------------
// Undo

BehaviorHost::Snapshot BehaviorHost::capture() {
	Snapshot s;
	s.objects = links.objects_root ? links.objects_root->duplicate() : nullptr;
	s.world = world_root ? world_root->duplicate() : nullptr;
	s.files = read_behavior_files();
	// Behaviors come back fresh: drop what they spawned and their script state, since
	// _ready() runs again on restore and would otherwise spawn everything twice.
	std::function<void(Node *)> reset = [&](Node *n) {
		if (Behavior *b = Object::cast_to<Behavior>(n)) {
			while (b->get_child_count() > 0) {
				Node *c = b->get_child(0);
				b->remove_child(c);
				memdelete(c);
			}
			Variant script = b->get_script();
			b->set_script(Variant());
			b->set_script(script);
			return;
		}
		for (int i = 0; i < n->get_child_count(); i++) {
			reset(n->get_child(i));
		}
	};
	if (s.objects) {
		reset(s.objects);
	}
	if (s.world) {
		reset(s.world);
	}
	return s;
}

void BehaviorHost::free_snapshot(Snapshot &p_s) {
	if (p_s.objects) {
		memdelete(p_s.objects);
		p_s.objects = nullptr;
	}
	if (p_s.world) {
		memdelete(p_s.world);
		p_s.world = nullptr;
	}
	p_s.files.clear();
}

void BehaviorHost::restore(Snapshot &p_s) {
	auto swap_children = [](Node *live, Node *saved) {
		if (!live || !saved) {
			return;
		}
		while (live->get_child_count() > 0) {
			Node *c = live->get_child(0);
			live->remove_child(c);
			c->queue_free();
		}
		while (saved->get_child_count() > 0) {
			Node *c = saved->get_child(0);
			saved->remove_child(c);
			live->add_child(c);
		}
	};
	swap_children(links.objects_root, p_s.objects);
	swap_children(world_root, p_s.world);

	// Files: put back the saved versions, remove files made since.
	std::map<std::string, std::string> now = read_behavior_files();
	for (const auto &kv : now) {
		if (!p_s.files.count(kv.first)) {
			DirAccess::remove_absolute(to_godot(abs_path(kv.first)));
		}
	}
	for (const auto &kv : p_s.files) {
		auto it = now.find(kv.first);
		if (it == now.end() || it->second != kv.second) {
			std::ofstream f(abs_path(kv.first), std::ios::trunc | std::ios::binary);
			f << kv.second;
		}
	}
	known_files = p_s.files;

	// Restored behaviors run the scripts they were saved with; make those the cached ones.
	compiled.clear();
	for (Behavior *b : behaviors()) {
		std::string rel = to_std(b->get_script_path());
		Ref<GDScript> s = b->get_script();
		auto f = p_s.files.find(rel);
		if (s.is_null() || f == p_s.files.end()) {
			continue;
		}
		Compiled c;
		c.source = f->second;
		c.script = s;
		c.ok = true;
		c.issues = json::array();
		s->take_over_path(res_path(rel));
		compiled[rel] = std::move(c);
	}
	script_errors.clear();
	free_snapshot(p_s);
}

void BehaviorHost::begin_turn(const String &p_label) {
	if (!ready) {
		return;
	}
	if (turn_open) {
		end_turn();
	}
	scan_files(true); // file edits made outside a turn belong before it
	turn_open = true;
	turn_auto = false;
	turn_dirty = false;
	pending = capture();
	pending.label = to_std(p_label.left(80));
	turn_has_pending = true;
	turn_number++;
}

void BehaviorHost::end_turn() {
	if (!ready || !turn_open) {
		return;
	}
	turn_open = false;
	if (!turn_has_pending) {
		return; // the turn ran undo
	}
	turn_has_pending = false;
	bool files_changed = read_behavior_files() != pending.files;
	if (!turn_dirty && !files_changed) {
		free_snapshot(pending);
		return;
	}
	std::string label = pending.label;
	undo_stack.push_back(std::move(pending));
	pending = Snapshot();
	while ((int)undo_stack.size() > max_snapshots) {
		free_snapshot(undo_stack.front());
		undo_stack.erase(undo_stack.begin());
	}
	git("turn " + std::to_string(turn_number) + ": " + label);
}

ToolResult BehaviorHost::run_tool(const std::string &p_name, const json &p_args, const std::function<ToolResult()> &p_other) {
	bool auto_turn = ready && !turn_open && !(test_tools && starts_with(p_name, "test_"));
	if (auto_turn) {
		begin_turn(to_godot("tool " + p_name));
		turn_auto = true;
	}
	if (!read_only_tools().count(p_name) && !starts_with(p_name, "test_")) {
		turn_dirty = true;
	}
	ToolResult r;
	if (p_name == "attach_behavior") {
		r = tool_attach(p_args);
	} else if (p_name == "detach_behavior") {
		r = tool_detach(p_args);
	} else if (p_name == "list_behaviors") {
		r = tool_list(p_args);
	} else if (p_name == "check_script") {
		r = tool_check(p_args);
	} else if (p_name == "get_errors") {
		r = tool_errors(p_args);
	} else if (p_name == "undo") {
		r = tool_undo(p_args);
	} else if (test_tools && p_name == "test_begin_turn") {
		begin_turn(to_godot(p_args.value("label", std::string("test turn"))));
		r = { "turn started", false };
	} else if (test_tools && p_name == "test_end_turn") {
		end_turn();
		r = { { { "undo_steps", undo_stack.size() } }, false };
	} else {
		r = p_other();
	}
	if (auto_turn) {
		end_turn();
	}
	return r;
}

// ---------------------------------------------------------------------------
// git (history of the world folder)

void BehaviorHost::git(const std::string &p_message) {
	if (!git_available) {
		return;
	}
	std::lock_guard<std::mutex> lock(git_mutex);
	git_queue.push_back(p_message);
	git_cv.notify_one();
}

void BehaviorHost::git_worker() {
	for (;;) {
		std::string msg;
		{
			std::unique_lock<std::mutex> lock(git_mutex);
			git_cv.wait(lock, [this]() { return git_stop || !git_queue.empty(); });
			if (git_queue.empty()) {
				return; // stopping, nothing left
			}
			msg = git_queue.front();
			git_queue.pop_front();
		}
		run_program({ "git", "-C", world_abs, "add", "-A" });
		run_program({ "git", "-C", world_abs, "commit", "-q", "-m", msg });
	}
}

// ---------------------------------------------------------------------------
// Hang watchdog

void BehaviorHost::hang_watch() {
	bool written = false;
	while (!hang_stop) {
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		uint64_t since = ticking_since_usec.load();
		if (since == 0) {
			written = false;
			continue;
		}
		if (!written && now_usec() - since > 3000000) {
			std::string script;
			{
				std::lock_guard<std::mutex> lock(ticking_mutex);
				script = ticking_script;
			}
			std::ofstream f(world_abs + "/.wordspace/hung.txt", std::ios::trunc);
			f << script;
			written = true;
		}
	}
}

// ---------------------------------------------------------------------------
// MCP tools

json BehaviorHost::tool_definitions() const {
	return json::array({
			{ { "name", "attach_behavior" },
					{ "description", "Attach a behavior script you wrote (under behaviors/, `extends Behavior`) to an object, "
									 "or to \"world\". The script is checked and compiled first; errors come back here. Returns the behavior id." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", {
																	 { "object_id", schema_string("Object id from list_objects, or \"world\" for a behavior tied to no object.") },
																	 { "script", schema_string("Path of the script in your working folder, e.g. behaviors/spin.gd.") },
																	 { "params", { { "type", "object" }, { "description", "Optional values the script reads from `params`." } } },
															 } },
											 { "required", json::array({ "object_id", "script" }) } } } },
			{ { "name", "detach_behavior" },
					{ "description", "Remove a behavior (and everything it spawned) from the world. The script file stays." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "behavior_id", schema_string("Id from attach_behavior or list_behaviors.") } } },
											 { "required", json::array({ "behavior_id" }) } } } },
			{ { "name", "list_behaviors" },
					{ "description", "List attached behaviors (object, script, params, enabled, average tick time) and the behavior script files with their status." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "check_script" },
					{ "description", "Check and compile a behavior script without attaching it. Attached instances of an edited script reload "
									 "automatically when it compiles; call this after an edit to see errors right away." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "script", schema_string("e.g. behaviors/spin.gd") } } },
											 { "required", json::array({ "script" }) } } } },
			{ { "name", "get_errors" },
					{ "description", "Recent behavior events: compile errors, runtime errors with line numbers, behaviors the watchdog switched off and why, and notes scripts left for you." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "clear", { { "type", "boolean" }, { "description", "Forget these events afterwards." } } } } } } } },
			{ { "name", "undo" },
					{ "description", "Undo the effects of earlier requests: objects, behaviors and behavior files go back to how they were before. "
									 "steps=1 (default) undoes the last request that changed something (not counting this one)." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "steps", { { "type", "integer" }, { "minimum", 1 }, { "description", "How many requests to undo. Default 1." } } } } } } } },
	});
}

bool BehaviorHost::handles(const std::string &p_name) const {
	static const std::set<std::string> names = { "attach_behavior", "detach_behavior", "list_behaviors", "check_script", "get_errors", "undo" };
	return names.count(p_name) > 0 || (test_tools && (p_name == "test_begin_turn" || p_name == "test_end_turn"));
}

ToolResult BehaviorHost::tool_attach(const json &p_args) {
	std::string rel = normalise_script_arg(p_args.value("script", std::string()), world_abs, sandbox_prefix);
	std::string error;
	if (!valid_rel(rel, error)) {
		return { error, true };
	}
	String object_id = to_godot(p_args.value("object_id", std::string()));
	Node3D *target = nullptr;
	if (object_id == "world") {
		target = world_root;
	} else {
		target = find_object(object_id);
		if (!target) {
			return { "no object with id \"" + to_std(object_id) + "\" (use list_objects, or \"world\")", true };
		}
	}
	if (!FileAccess::file_exists(res_path(rel))) {
		return { "no file " + rel + " in the world folder; write it first", true };
	}
	std::string source = to_std(FileAccess::get_file_as_string(res_path(rel)));
	known_files[rel] = source;
	Compiled &c = compile(rel, source);
	if (!c.ok) {
		return { json{ { "error", "the script did not load; fix it and attach again" }, { "script", rel }, { "issues", c.issues } }, true };
	}
	Dictionary params;
	if (p_args.contains("params") && p_args["params"].is_object()) {
		params = json_to_variant(p_args["params"]);
	}

	std::string base = rel.substr(rel.rfind('/') + 1);
	base = base.substr(0, base.size() - 3);
	String id;
	do {
		id = to_godot(base + "_" + std::to_string(next_behavior_number++));
	} while (find_behavior(id) || target->has_node(NodePath(id)));

	collect_runtime_errors();
	Behavior *b = instantiate(c, rel, id, params);
	target->add_child(b); // _ready() runs now

	// Errors raised by _ready() go straight back in the result.
	json ready_errors = json::array();
	for (const BehaviorErrorLogger::Entry &e : logger->take()) {
		if (!e.warning && e.file == sandbox_prefix + rel) {
			ready_errors.push_back({ { "line", e.line }, { "message", e.message } });
		}
	}
	json out = describe(b);
	json warnings = json::array();
	for (const json &i : c.issues) {
		if (i.value("severity", "") == "warning") {
			warnings.push_back(i);
		}
	}
	if (!warnings.empty()) {
		out["warnings"] = warnings;
	}
	if (!ready_errors.empty()) {
		out["errors_in_ready"] = ready_errors;
	}
	return { out, false };
}

ToolResult BehaviorHost::tool_detach(const json &p_args) {
	Behavior *b = find_behavior(to_godot(p_args.value("behavior_id", std::string())));
	if (!b) {
		return { "no behavior with that id (see list_behaviors)", true };
	}
	b->get_parent()->remove_child(b);
	b->queue_free();
	return { "detached", false };
}

ToolResult BehaviorHost::tool_list(const json &p_args) {
	scan_files(true);
	json list = json::array();
	for (Behavior *b : behaviors()) {
		list.push_back(describe(b));
	}
	json files = json::array();
	for (const auto &kv : known_files) {
		json f = { { "script", kv.first } };
		auto it = compiled.find(kv.first);
		if (it == compiled.end()) {
			f["status"] = "not loaded yet";
		} else if (it->second.source != kv.second) {
			f["status"] = "changed since last load";
		} else {
			f["status"] = it->second.ok ? "ok" : "has errors";
		}
		files.push_back(f);
	}
	return { { { "behaviors", list }, { "files", files } }, false };
}

ToolResult BehaviorHost::tool_check(const json &p_args) {
	std::string rel = normalise_script_arg(p_args.value("script", std::string()), world_abs, sandbox_prefix);
	std::string error;
	if (!valid_rel(rel, error)) {
		return { error, true };
	}
	if (!FileAccess::file_exists(res_path(rel))) {
		return { "no file " + rel, true };
	}
	scan_files(true); // reloads attached instances if the file changed
	std::string source = to_std(FileAccess::get_file_as_string(res_path(rel)));
	Compiled &c = compile(rel, source);
	int instances = 0;
	for (Behavior *b : behaviors()) {
		instances += to_std(b->get_script_path()) == rel ? 1 : 0;
	}
	return { { { "script", rel }, { "ok", c.ok }, { "issues", c.issues }, { "attached_instances", instances } }, false };
}

ToolResult BehaviorHost::tool_errors(const json &p_args) {
	collect_runtime_errors();
	json list = json::array();
	for (const json &e : events) {
		list.push_back(e);
	}
	json counts = json::object();
	for (const auto &kv : script_errors) {
		counts[kv.first] = { { "total_runtime_errors", kv.second.total }, { "last", kv.second.last } };
	}
	if (p_args.value("clear", false)) {
		events.clear();
		script_errors.clear();
	}
	unseen_from = event_counter;
	return { { { "events", list }, { "scripts", counts } }, false };
}

ToolResult BehaviorHost::tool_undo(const json &p_args) {
	int steps = std::max(1, p_args.value("steps", 1));
	// This turn's own starting point is the current state minus this turn's changes; drop it.
	if (turn_has_pending) {
		free_snapshot(pending);
		turn_has_pending = false;
	}
	if (undo_stack.empty()) {
		return { "nothing to undo", true };
	}
	int n = std::min(steps, (int)undo_stack.size());
	size_t target = undo_stack.size() - n;
	json undone = json::array();
	for (size_t i = undo_stack.size(); i-- > target;) {
		undone.push_back(undo_stack[i].label);
	}
	for (size_t i = target + 1; i < undo_stack.size(); i++) {
		free_snapshot(undo_stack[i]);
	}
	restore(undo_stack[target]);
	undo_stack.resize(target);
	git("undo " + std::to_string(n));
	json out = { { "undone", undone }, { "steps", n } };
	if (n < steps) {
		out["note"] = "only " + std::to_string(n) + " step(s) were available";
	}
	return { out, false };
}

} // namespace godot
