#include "behavior_host.h"

#include "devlog.h"
#include "behavior.h"
#include "script_check.h"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/xr_controller3d.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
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
		"list_objects", "get_user_pose", "list_behaviors", "check_script", "get_errors", "list_prefabs", "save_prefab",
		"get_performance", "profile_performance",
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
  once, or raise 10 errors within 5 s. Keep `_tick` cheap (the headset draws 90 frames a second): cache
  nodes in `_ready`, don't search the tree, allocate or spawn every frame, and free what you spawn.
  profile_performance shows what each behavior costs.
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

## Background work (worker threads)

For heavy computation (generating meshes or terrain, pathfinding, simulating many things, sorting
big arrays) don't block frames: run it on a worker thread and use the result on the main thread.

- `run_in_background(work: Callable, done: Callable = Callable()) -> int`: `work()` runs on a worker
  thread; its return value is passed to `done(result)`, which runs on the main thread in a later frame.
  Returns a task id (0 if it could not start). At most 4 tasks per behavior at a time.
- `background_busy() -> bool`: a task of this behavior is still running.
- `background_cancelled() -> bool`: the behavior is being removed or reloaded. Long loops in `work`
  must check it and return early (removal waits for the work to end).

Rules for `work`: it must NOT touch nodes in the world (no `target`, `add_child`, positions, input,
find_object, tweens, signals): copy what it needs into local variables first, compute data
(numbers, arrays, PackedVector3Array, Dictionary, or a new ArrayMesh/SurfaceTool resource that isn't
in the world yet) and return it. Apply the result in `done`. Don't write member variables from
`work` that `_tick` reads at the same time; pass data in and out instead.

```gdscript
extends Behavior

func _ready():
	var seed_value := int(params.get("seed", 1))
	run_in_background(func(): return build_terrain(seed_value), func(mesh): $Ground.mesh = mesh)

func build_terrain(seed_value: int) -> ArrayMesh:
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	# ... thousands of vertices, checking background_cancelled() in long loops ...
	return st.commit()
```

profile_performance shows each behavior's background time (`background_ms_per_s`) separately from
its main-thread cost.

## Controller input

hand is "left", "right" or "any" (default). button is "trigger", "grip", "a" (or "x"), "b" (or "y"),
"menu" or "stick" (stick click). Poll these in `_tick()`; "just" means this frame.

- `is_pressed(button="trigger", hand="any") -> bool`
- `just_pressed(button="trigger", hand="any") -> bool`, `just_released(...) -> bool`
- `get_value(button="trigger", hand="any") -> float`: how far trigger/grip is pulled, 0..1.
- `get_stick(hand="any") -> Vector2`: thumbstick, x right, y forward.
- `aim_ray(hand="right") -> {origin: Vector3, direction: Vector3}`: the hand's pointer ray.
- `aim_hit(hand="right", max_distance=20.0) -> Dictionary`: what the ray hits:
  `{position, normal, distance, node, object, object_id}`, or `{}`. `object` is the top-level world object.
- `is_pointing_at(node=target, hand="any") -> bool`: the ray hits the node (its colliders, or its visible
  bounds when it has none) with nothing solid in front.
- `pointing_hand(node=target, hand="any") -> String`: "left", "right" or "".
- `clicked(node=target, button="trigger", hand="any") -> bool`: pressed this frame by a hand pointing at it.
  The usual way to make something clickable: `if clicked(): ...`
- `rumble(hand="any", strength=0.5, seconds=0.1)`: haptic buzz.

The user is in **edit mode** (building: B/Y is talk, grip grabs objects marked grabbable, sticks move them around) or **play
mode** (trying the world: every button belongs to behaviors, no talking or moving; objects marked
grabbable can still be picked up with grip, and behaviors see that grip too). Holding
the menu button for a second switches. In edit mode behaviors only see trigger, A/X and menu (the rest
read as not pressed and the stick as zero); in play mode they see everything. So games and vehicles
work in play mode; use trigger and A/X for things that should also work while building. If a world
should still let the user walk around in play mode, add the `movement` prefab (it gives play mode the
edit-mode stick movement), or read the sticks yourself. A behavior can't switch modes; the
set_mode tool can (switch to play when the user wants to try what you built). In flatscreen tests both hands are the
crosshair: left mouse or Enter = trigger, F = grip, 1 = A/X, 2 = B/Y, Tab = menu, arrows = stick.
Don't use XRServer, XRController3D or Input directly; these helpers work in VR and flatscreen alike.

## Prefabs

Ready-made interactive pieces (built into the app, not scripts): see list_prefabs and insert_prefab.
They are world objects like any other, with signals your behaviors can connect to:

```gdscript
extends Behavior
# Attach to the lamp; params.button is the id insert_prefab returned.
func _ready():
	find_object(params.button).toggled.connect(func(on): target.visible = on)
```

## Pictures

Pictures brought in with import_image live in `images/` of this folder. In a script, load one by the
`resource` path import_image returned (e.g. `load("user://worlds/default/images/cat.png")`, a literal
path) to get a Texture2D: swap textures for animation or slideshows, set `Sprite3D.texture`,
`Decal.texture_albedo`, a material's `albedo_texture`, or a shader uniform.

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

BehaviorHost::BehaviorHost() {
	for (int h = 0; h < 2; h++) {
		for (int b = 0; b < BTN_COUNT; b++) {
			test_input[h][b] = -1;
		}
	}
}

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
	// Dev mode turns them on too, for the dev bridge (tools/frame_mcp.sh); they are never listed to Claude.
	test_tools = OS::get_singleton()->get_cmdline_user_args().has("--test-tools") || wordspace::devlog::dev();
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
	// The API now goes in the system prompt. Older worlds imported it from CLAUDE.md; drop that.
	std::string claude_md = world_abs + "/CLAUDE.md";
	std::string text;
	{
		std::ifstream in(claude_md);
		if (in) {
			text.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		}
	}
	for (const char *old : { "Behavior scripting API (kept up to date by the app):\n", "@.wordspace/behavior_api.md\n" }) {
		size_t at = text.find(old);
		if (at != std::string::npos) {
			text.erase(at, strlen(old));
			std::ofstream out(claude_md, std::ios::trunc);
			out << text;
		}
	}
	if (text.empty()) {
		std::ofstream out(claude_md, std::ios::trunc);
		out << "# This world\n\nNotes about this world go here.\n";
	}
}

std::string BehaviorHost::system_prompt() {
	return std::string("\n\nYou can also give objects live behavior: write a GDScript file under behaviors/ in your working "
					   "folder with your Write tool, then call attach_behavior. `Behavior` is a class built into the app (C++); "
					   "everything it offers is documented below, so there is no source to search for and nothing outside your "
					   "working folder to read. Edits to attached scripts reload automatically; call check_script after an edit "
					   "to see compile errors. The <context> block may hold `behavior_events` (errors, behaviors the watchdog "
					   "switched off): deal with those if they matter for the request. \"Undo that\" means the undo tool, which "
					   "rolls back your whole last turn. When the user wants something interactive and doesn't say exactly how "
					   "it should look, prefer a ready-made prefab (list_prefabs, insert_prefab) and wire it up with a behavior.\n\n") +
		   API_DOC;
}

std::vector<std::string> BehaviorHost::allowed_tools() {
	// File tools only inside the world folder (Claude's working folder); writes only under behaviors/.
	// claude_settings() and --permission-mode dontAsk refuse everything else.
	return { "Read(./**)", "Glob(./**)", "Grep(./**)", "Edit(./behaviors/**)", "Write(./behaviors/**)" };
}

std::string BehaviorHost::claude_settings() {
	// Claude Code settings for the session (passed with --settings): file tools refuse paths outside the
	// working folder in every permission mode (Claude Code 2.1.314+; older versions ignore the keys,
	// and --permission-mode dontAsk still denies anything that would have needed approval).
	return json{ { "permissions", {
								  { "blockReadsOutsideWorkingDirectories", true },
								  { "blockWritesOutsideWorkingDirectories", true },
						  } } }
			.dump();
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

namespace {
struct TickWindow {
	double sum_usec = 0.0;
	double max_usec = 0.0;
	int ticks = 0;
	double bg_usec = 0.0;
	int bg_tasks = 0;
};
TickWindow tick_window(const Behavior *p_b, double p_now, double p_seconds) {
	TickWindow w;
	int64_t now_sec = (int64_t)p_now;
	int64_t first = (int64_t)std::floor(p_now - p_seconds);
	for (const Behavior::PerfBucket &b : p_b->perf_buckets) {
		// Whole-second buckets: one that started before the window counts only if it has samples inside
		// it (a behavior paused just before a fresh measurement must show no ticks).
		if (b.sec >= first && b.sec <= now_sec && b.ticks > 0 && b.last >= p_now - p_seconds) {
			w.sum_usec += b.sum_usec;
			w.max_usec = std::max(w.max_usec, b.max_usec);
			w.ticks += b.ticks;
			w.bg_usec += b.bg_usec;
			w.bg_tasks += b.bg_tasks;
		}
	}
	return w;
}
double round2(double v) {
	return std::round(v * 100.0) / 100.0;
}
} // namespace

json BehaviorHost::tick_profile(double p_seconds) const {
	p_seconds = std::clamp(p_seconds, 1.0, (double)Behavior::PERF_SECONDS - 2);
	std::vector<std::pair<double, json>> rows;
	for (Behavior *b : behaviors()) {
		TickWindow w = tick_window(b, uptime, p_seconds);
		json d = describe(b);
		json row = {
			{ "behavior_id", d["behavior_id"] },
			{ "object_id", d["object_id"] },
			{ "script", d["script"] },
			{ "enabled", d["enabled"] },
			{ "avg_ms", w.ticks ? round2(w.sum_usec / w.ticks / 1000.0) : 0.0 },
			{ "max_ms", round2(w.max_usec / 1000.0) },
			{ "ticks", w.ticks },
			{ "ms_per_s", round2(w.sum_usec / 1000.0 / std::min(p_seconds, std::max(1.0, uptime))) },
		};
		if (w.bg_tasks || !b->tasks.empty()) {
			row["background_ms_per_s"] = round2(w.bg_usec / 1000.0 / std::min(p_seconds, std::max(1.0, uptime)));
			row["background_tasks_finished"] = w.bg_tasks;
			row["background_running"] = (int)b->tasks.size();
		}
		if (b->tick_method_state == 0) {
			row["note"] = "no _tick(): its cost (signals, timers, tweens) is not timed per behavior";
		}
		rows.push_back({ w.sum_usec + w.bg_usec * 0.25, row }); // background work weighs less: it doesn't hold up frames
	}
	std::stable_sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
	json out = json::array();
	for (auto &r : rows) {
		out.push_back(std::move(r.second));
	}
	return out;
}

double BehaviorHost::tick_ms_under(Node *p_node, double p_seconds) const {
	double ms = 0.0;
	for (Behavior *b : behaviors()) {
		if (p_node == b || p_node->is_ancestor_of(b)) {
			TickWindow w = tick_window(b, uptime, p_seconds);
			if (w.ticks) {
				ms += w.sum_usec / w.ticks / 1000.0;
			}
		}
	}
	return ms;
}

// ---------------------------------------------------------------------------
// Per frame

void BehaviorHost::process(double p_delta) {
	if (!ready) {
		return;
	}
	uptime += p_delta;
	update_input();
	collect_runtime_errors();
	scan_files(false);

	double frame_tick_usec = 0.0;
	for (Behavior *b0 : behaviors()) {
		uint64_t oid = b0->get_instance_id();
		Behavior *b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid));
		if (!b || !b->is_inside_tree() || !b->is_enabled() || !b->can_process()) {
			continue;
		}
		b->elapsed += p_delta;
		if (!b->tasks.empty()) {
			frame_tick_usec += finish_background_tasks(b);
			b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid)); // a done callback may have freed it
			if (!b || !b->is_inside_tree() || !b->is_enabled()) {
				continue;
			}
		}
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
		frame_tick_usec += dt;

		b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid)); // the tick may have freed it
		if (!b) {
			continue;
		}
		b->record_tick(uptime, (double)dt);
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
	last_frame_tick_usec = frame_tick_usec;
}

double BehaviorHost::finish_background_tasks(Behavior *p_b) {
	uint64_t oid = p_b->get_instance_id();
	std::vector<Ref<BehaviorTask>> finished;
	for (size_t i = 0; i < p_b->tasks.size();) {
		Ref<BehaviorTask> t = p_b->tasks[i];
		if (t->finished.load()) {
			WorkerThreadPool::get_singleton()->wait_for_task_completion(t->pool_id); // returns at once; frees the pool's slot
			finished.push_back(t);
			p_b->tasks.erase(p_b->tasks.begin() + i);
		} else {
			i++;
		}
	}
	if (finished.empty()) {
		return 0.0;
	}
	Behavior::PerfBucket &bk = p_b->bucket(uptime);
	for (const Ref<BehaviorTask> &t : finished) {
		bk.bg_usec += t->usec;
		bk.bg_tasks++;
	}
	std::string script = to_std(p_b->get_script_path());
	double spent = 0.0;
	for (const Ref<BehaviorTask> &t : finished) {
		if (!t->done.is_valid()) {
			continue;
		}
		if (!ObjectDB::get_instance(oid)) {
			break;
		}
		{
			std::lock_guard<std::mutex> lock(ticking_mutex);
			ticking_script = script;
		}
		uint64_t t0 = now_usec();
		ticking_since_usec = t0;
		if (t->done.get_argument_count() == 0) {
			t->done.call();
		} else {
			t->done.call(t->result);
		}
		ticking_since_usec = 0;
		spent += (double)(now_usec() - t0);
	}
	if (Behavior *b = Object::cast_to<Behavior>(ObjectDB::get_instance(oid))) {
		b->bucket(uptime).sum_usec += spent; // main-thread cost of this behavior, with its _tick
	}
	return spent;
}

void BehaviorHost::set_waiting_for(Behavior *p_b, bool p_on) {
	std::lock_guard<std::mutex> lock(ticking_mutex);
	if (p_on) {
		waiting_stack.push_back({ ticking_script, ticking_since_usec.load() });
		ticking_script = to_std(p_b->get_script_path());
		ticking_since_usec = now_usec();
	} else if (!waiting_stack.empty()) {
		ticking_script = waiting_stack.back().first;
		ticking_since_usec = waiting_stack.back().second;
		waiting_stack.pop_back();
	}
}

json BehaviorHost::background_profile(double p_seconds) const {
	double usec = 0.0;
	int done = 0, running = 0;
	int64_t first = (int64_t)std::floor(uptime - p_seconds);
	for (Behavior *b : behaviors()) {
		running += (int)b->tasks.size();
		for (const Behavior::PerfBucket &k : b->perf_buckets) {
			if (k.sec >= first && k.sec <= (int64_t)uptime) {
				usec += k.bg_usec;
				done += k.bg_tasks;
			}
		}
	}
	return { { "ms_per_s", std::round(usec / 1000.0 / std::min(p_seconds, std::max(1.0, uptime)) * 100.0) / 100.0 },
		{ "tasks_finished", done }, { "running", running } };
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
// Controller input for behaviors

int BehaviorHost::button_index(const String &p_button) const {
	String b = p_button.to_lower();
	if (b == "trigger") return BTN_TRIGGER;
	if (b == "grip") return BTN_GRIP;
	if (b == "a" || b == "x" || b == "ax" || b == "ax_button") return BTN_AX;
	if (b == "b" || b == "y" || b == "by" || b == "by_button") return BTN_BY;
	if (b == "menu") return BTN_MENU;
	if (b == "stick" || b == "thumbstick" || b == "stick_click") return BTN_STICK;
	UtilityFunctions::push_error("unknown button \"" + p_button + "\": use trigger, grip, a, b, menu or stick");
	return -1;
}

int BehaviorHost::hand_mask(const String &p_hand) const {
	String h = p_hand.to_lower();
	if (h.begins_with("l")) return 1;
	if (h.begins_with("r")) return 2;
	if (h.is_empty() || h == "any" || h == "either" || h == "both") return 3;
	UtilityFunctions::push_error("unknown hand \"" + p_hand + "\": use \"left\", \"right\" or \"any\"");
	return 0;
}

void BehaviorHost::update_input() {
	frame++;
	for (int h = 0; h < 2; h++) {
		input_before[h] = input_now[h];
		HandInput &in = input_now[h];
		const HandInput &was = input_before[h];
		if (links.xr) {
			XRController3D *c = Object::cast_to<XRController3D>(h == 0 ? links.left_hand : links.right_hand);
			if (!c) {
				continue;
			}
			// Analog buttons press at 60 % and release at 40 %, so a resting finger doesn't flicker.
			auto analog = [&](int i, const char *axis, const char *click) {
				float v = (float)c->get_float(axis);
				in.value[i] = v;
				in.down[i] = c->is_button_pressed(click) || v > (was.down[i] ? 0.4f : 0.6f);
			};
			analog(BTN_TRIGGER, "trigger", "trigger_click");
			analog(BTN_GRIP, "grip", "grip_click");
			auto digital = [&](int i, const char *name) {
				in.down[i] = c->is_button_pressed(name);
				in.value[i] = in.down[i] ? 1.0f : 0.0f;
			};
			digital(BTN_AX, "ax_button");
			digital(BTN_BY, "by_button");
			digital(BTN_MENU, "menu_button");
			digital(BTN_STICK, "primary_click");
			in.stick = c->get_vector2("primary");
		} else {
			// Flatscreen: both hands read the same mouse and keys.
			Input *i = Input::get_singleton();
			in.down[BTN_TRIGGER] = i->is_mouse_button_pressed(MOUSE_BUTTON_LEFT) || i->is_physical_key_pressed(KEY_ENTER);
			in.down[BTN_GRIP] = i->is_physical_key_pressed(KEY_F);
			in.down[BTN_AX] = i->is_physical_key_pressed(KEY_1);
			in.down[BTN_BY] = i->is_physical_key_pressed(KEY_2);
			in.down[BTN_MENU] = i->is_physical_key_pressed(KEY_TAB);
			in.down[BTN_STICK] = i->is_physical_key_pressed(KEY_3);
			for (int b = 0; b < BTN_COUNT; b++) {
				in.value[b] = in.down[b] ? 1.0f : 0.0f;
			}
			Vector2 st;
			if (i->is_physical_key_pressed(KEY_LEFT)) st.x -= 1;
			if (i->is_physical_key_pressed(KEY_RIGHT)) st.x += 1;
			if (i->is_physical_key_pressed(KEY_UP)) st.y += 1;
			if (i->is_physical_key_pressed(KEY_DOWN)) st.y -= 1;
			in.stick = st;
		}
		if (test_tools) {
			for (int b = 0; b < BTN_COUNT; b++) {
				if (test_input[h][b] >= 0) {
					in.down[b] = test_input[h][b] == 1;
					in.value[b] = in.down[b] ? 1.0f : 0.0f;
				}
			}
		}
	}
}

bool BehaviorHost::input_pressed(const String &p_button, const String &p_hand) {
	int b = button_index(p_button), m = hand_mask(p_hand);
	if (b < 0) return false;
	return ((m & 1) && input_now[0].down[b]) || ((m & 2) && input_now[1].down[b]);
}

bool BehaviorHost::input_just_pressed(const String &p_button, const String &p_hand) {
	int b = button_index(p_button), m = hand_mask(p_hand);
	if (b < 0) return false;
	for (int h = 0; h < 2; h++) {
		if ((m & (1 << h)) && input_now[h].down[b] && !input_before[h].down[b]) return true;
	}
	return false;
}

bool BehaviorHost::input_just_released(const String &p_button, const String &p_hand) {
	int b = button_index(p_button), m = hand_mask(p_hand);
	if (b < 0) return false;
	for (int h = 0; h < 2; h++) {
		if ((m & (1 << h)) && !input_now[h].down[b] && input_before[h].down[b]) return true;
	}
	return false;
}

double BehaviorHost::input_value(const String &p_button, const String &p_hand) {
	int b = button_index(p_button), m = hand_mask(p_hand);
	if (b < 0) return 0.0;
	double v = 0.0;
	for (int h = 0; h < 2; h++) {
		if (m & (1 << h)) v = std::max(v, (double)input_now[h].value[b]);
	}
	return v;
}

bool BehaviorHost::behavior_may_read(const String &p_button) const {
	if (play_mode) {
		return true;
	}
	int b = button_index(p_button);
	return b == BTN_TRIGGER || b == BTN_AX || b == BTN_MENU;
}

Vector2 BehaviorHost::input_stick(const String &p_hand) {
	int m = hand_mask(p_hand);
	if (m == 3) {
		// "any": the stick pushed furthest
		return input_now[0].stick.length() > input_now[1].stick.length() ? input_now[0].stick : input_now[1].stick;
	}
	return m == 1 ? input_now[0].stick : (m == 2 ? input_now[1].stick : Vector2());
}

Transform3D BehaviorHost::aim_transform(int p_hand) const {
	if (!links.xr) {
		return head_transform(); // flatscreen: the crosshair is every hand's pointer
	}
	Node3D *n = p_hand == 0 ? links.left_hand : links.right_hand;
	return n ? n->get_global_transform() : Transform3D();
}

Dictionary BehaviorHost::aim_ray(const String &p_hand) {
	int m = hand_mask(p_hand);
	int h = (m == 1) ? 0 : 1; // "any" means the right hand here
	Transform3D t = aim_transform(h);
	Dictionary d;
	d["origin"] = t.origin;
	d["direction"] = (-t.basis.get_column(2)).normalized();
	return d;
}

const BehaviorHost::HitCache &BehaviorHost::raycast(int p_hand, double p_max_distance) {
	HitCache &c = hits[p_hand];
	if (c.frame == frame && c.max_distance == p_max_distance) {
		return c;
	}
	c = HitCache();
	c.frame = frame;
	c.max_distance = p_max_distance;
	Transform3D t = aim_transform(p_hand);
	c.from = t.origin;
	c.to = t.origin + (-t.basis.get_column(2)).normalized() * p_max_distance;
	if (!links.root || !links.root->is_inside_tree()) {
		return c;
	}
	Ref<World3D> world = links.root->get_world_3d();
	PhysicsDirectSpaceState3D *space = world.is_valid() ? world->get_direct_space_state() : nullptr;
	if (!space) {
		return c;
	}
	Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(c.from, c.to);
	q->set_collide_with_areas(true);
	Dictionary r = space->intersect_ray(q);
	if (!r.is_empty()) {
		c.hit = true;
		c.position = r["position"];
		c.normal = r["normal"];
		Object *col = r["collider"];
		c.collider = col ? col->get_instance_id() : 0;
	}
	return c;
}

Dictionary BehaviorHost::aim_hit(const String &p_hand, double p_max_distance) {
	int m = hand_mask(p_hand);
	int h = (m == 1) ? 0 : 1;
	const HitCache &c = raycast(h, p_max_distance);
	Dictionary d;
	if (!c.hit) {
		return d;
	}
	d["position"] = c.position;
	d["normal"] = c.normal;
	d["distance"] = c.from.distance_to(c.position);
	Node3D *node = Object::cast_to<Node3D>(ObjectDB::get_instance(c.collider));
	d["node"] = node;
	// The top-level world object the hit belongs to, if any.
	Node *n = node;
	while (n && n->get_parent() && n->get_parent() != links.objects_root) {
		n = n->get_parent();
	}
	if (n && n->get_parent() == links.objects_root) {
		d["object"] = n;
		d["object_id"] = n->get_name();
	}
	return d;
}

bool BehaviorHost::ray_hits_node(int p_hand, Node3D *p_node, double p_max_distance) {
	const HitCache &c = raycast(p_hand, p_max_distance);
	double hit_dist = p_max_distance;
	if (c.hit) {
		Node *col = Object::cast_to<Node>(ObjectDB::get_instance(c.collider));
		if (col && (col == p_node || p_node->is_ancestor_of(col))) {
			return true;
		}
		hit_dist = c.from.distance_to(c.position);
	}
	// No collider on the node? Test its visible bounds, unless something solid is in front.
	std::vector<Node *> stack = { p_node };
	int visited = 0;
	while (!stack.empty() && visited < 256) {
		Node *n = stack.back();
		stack.pop_back();
		visited++;
		if (VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(n)) {
			if (vi->is_visible_in_tree()) {
				AABB box = vi->get_global_transform().xform(vi->get_aabb());
				Vector3 at;
				if (box.intersects_segment(c.from, c.to, &at) && c.from.distance_to(at) <= hit_dist + 0.001) {
					return true;
				}
			}
		}
		for (int i = 0; i < n->get_child_count(); i++) {
			stack.push_back(n->get_child(i));
		}
	}
	return false;
}

String BehaviorHost::pointing_hand(Node3D *p_node, const String &p_hand) {
	if (!p_node) {
		return String();
	}
	int m = hand_mask(p_hand);
	// Right first: in flatscreen both hands are the crosshair.
	if ((m & 2) && ray_hits_node(1, p_node, 20.0)) return "right";
	if ((m & 1) && ray_hits_node(0, p_node, 20.0)) return "left";
	return String();
}

void BehaviorHost::rumble(const String &p_hand, double p_strength, double p_seconds) {
	if (!links.xr) {
		return;
	}
	int m = hand_mask(p_hand);
	for (int h = 0; h < 2; h++) {
		if (m & (1 << h)) {
			if (XRController3D *c = Object::cast_to<XRController3D>(h == 0 ? links.left_hand : links.right_hand)) {
				c->trigger_haptic_pulse("haptic", 0.0, CLAMP(p_strength, 0.0, 1.0), CLAMP(p_seconds, 0.0, 2.0), 0.0);
			}
		}
	}
}

ToolResult BehaviorHost::tool_test_input(const json &p_args) {
	int b = button_index(to_godot(p_args.value("button", std::string("trigger"))));
	int m = hand_mask(to_godot(p_args.value("hand", std::string("right"))));
	if (b < 0 || m == 0) {
		return { "bad button or hand", true };
	}
	int v = p_args.contains("down") ? (p_args["down"].get<bool>() ? 1 : 0) : -1;
	for (int h = 0; h < 2; h++) {
		if (m & (1 << h)) test_input[h][b] = v;
	}
	return { "ok", false };
}

// ---------------------------------------------------------------------------
// Undo

// Node::duplicate() shares resources, so a material or environment edited in place
// would change the snapshot too. Copy the small ones; keep textures, imported
// meshes, sounds and scripts shared (they are big and tools replace, not edit, them).
static Ref<Resource> copy_resource(const Ref<Resource> &p_res, int p_depth);

static void copy_object_resources(Object *p_obj, int p_depth) {
	if (p_depth > 4) {
		return;
	}
	TypedArray<Dictionary> props = p_obj->get_property_list();
	for (int i = 0; i < props.size(); i++) {
		Dictionary d = props[i];
		if (int(d["type"]) != Variant::OBJECT || !(int(d["usage"]) & PROPERTY_USAGE_STORAGE)) {
			continue;
		}
		StringName name = d["name"];
		Ref<Resource> r = p_obj->get(name);
		if (r.is_valid()) {
			Ref<Resource> c = copy_resource(r, p_depth + 1);
			if (c != r) {
				p_obj->set(name, c);
			}
		}
	}
}

static Ref<Resource> copy_resource(const Ref<Resource> &p_res, int p_depth) {
	static const char *shared[] = { "Texture", "ArrayMesh", "ImporterMesh", "AudioStream", "Script", "PackedScene", "Image", "Font", "Animation", "AnimationLibrary", "Skin" };
	for (const char *cls : shared) {
		if (p_res->is_class(cls)) {
			return p_res;
		}
	}
	Ref<Resource> c = p_res->duplicate(false);
	if (c.is_valid()) {
		copy_object_resources(c.ptr(), p_depth);
	}
	return c.is_valid() ? c : p_res;
}

static void copy_tree_resources(Node *p_node) {
	copy_object_resources(p_node, 0);
	for (int i = 0; i < p_node->get_child_count(); i++) {
		copy_tree_resources(p_node->get_child(i));
	}
}

BehaviorHost::Snapshot BehaviorHost::capture() {
	Snapshot s;
	s.objects = links.objects_root ? links.objects_root->duplicate() : nullptr;
	s.world = world_root ? world_root->duplicate() : nullptr;
	// Scenery (sky, sun, floor and anything else made at the top level) is part of the world too.
	for (int i = 0; links.root && i < links.root->get_child_count(); i++) {
		Node *c = links.root->get_child(i);
		if (c->has_meta("wordspace_scenery")) {
			Node *copy = c->duplicate();
			copy->set_meta("wordspace_scenery", true);
			copy_tree_resources(copy);
			s.scenery.push_back({ i, copy });
		}
	}
	if (s.objects) {
		copy_tree_resources(s.objects);
	}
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
	for (auto &sc : p_s.scenery) {
		memdelete(sc.second);
	}
	p_s.scenery.clear();
	p_s.files.clear();
}

// Copies saved storage properties onto a live scenery node (and its Environment), leaving
// out the ones the graphics settings own.
static bool graphics_owned(const String &p_name) {
	static const char *prefixes[] = { "sdfgi_", "ssao_", "ssil_", "ssr_", "glow_", "volumetric_fog_", "tonemap_", "shadow_" };
	for (const char *p : prefixes) {
		if (p_name.begins_with(p)) {
			return true;
		}
	}
	return false;
}

static void copy_storage_properties(Object *p_from, Object *p_to, bool p_skip_environment) {
	TypedArray<Dictionary> props = p_from->get_property_list();
	for (int i = 0; i < props.size(); i++) {
		Dictionary d = props[i];
		String name = d["name"];
		if (!(int(d["usage"]) & PROPERTY_USAGE_STORAGE) || graphics_owned(name) || name == "script" || name == "name" ||
				(p_skip_environment && name == "environment")) {
			continue;
		}
		p_to->set(name, p_from->get(name));
	}
}

void BehaviorHost::copy_scenery_properties(Node *p_saved, Node *p_live) {
	copy_storage_properties(p_saved, p_live, true);
	WorldEnvironment *we_saved = Object::cast_to<WorldEnvironment>(p_saved);
	WorldEnvironment *we_live = Object::cast_to<WorldEnvironment>(p_live);
	if (we_saved && we_live && we_saved->get_environment().is_valid() && we_live->get_environment().is_valid()) {
		copy_storage_properties(we_saved->get_environment().ptr(), we_live->get_environment().ptr(), false);
	}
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

	// Scenery: drop what is there now (including anything made since), put the saved nodes back in place.
	// The WorldEnvironment (and its Environment) and the sun stay: graphics settings hold pointers to
	// them, so the saved properties are copied into the live ones instead.
	if (links.root) {
		auto keep_live = [](Node *n) {
			return Object::cast_to<WorldEnvironment>(n) || Object::cast_to<DirectionalLight3D>(n);
		};
		std::map<String, Node *> live_kept;
		for (int i = links.root->get_child_count() - 1; i >= 0; i--) {
			Node *c = links.root->get_child(i);
			if (!c->has_meta("wordspace_scenery")) {
				continue;
			}
			if (keep_live(c)) {
				live_kept[c->get_name()] = c;
			} else {
				links.root->remove_child(c);
				c->queue_free();
			}
		}
		for (auto &sc : p_s.scenery) {
			Node *saved = sc.second;
			auto it = live_kept.find(saved->get_name());
			if (it != live_kept.end() && it->second->get_class() == saved->get_class()) {
				copy_scenery_properties(saved, it->second);
				live_kept.erase(it);
				continue; // the snapshot copy is freed with the snapshot
			}
			links.root->add_child(saved);
			links.root->move_child(saved, MIN(sc.first, links.root->get_child_count() - 1));
			sc.second = nullptr;
		}
		// A kept node that wasn't in the snapshot was made since: remove it.
		for (auto &kv : live_kept) {
			links.root->remove_child(kv.second);
			kv.second->queue_free();
		}
		for (auto &sc : p_s.scenery) {
			if (sc.second) {
				memdelete(sc.second);
			}
		}
		p_s.scenery.clear();
	}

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
	} else if (p_name == "set_behavior_enabled") {
		r = tool_set_enabled(p_args);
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
	} else if (p_name == "list_prefabs") {
		r = tool_list_prefabs(p_args);
	} else if (p_name == "insert_prefab") {
		r = tool_insert_prefab(p_args);
	} else if (p_name == "save_prefab") {
		r = tool_save_prefab(p_args);
	} else if (test_tools && p_name == "test_input") {
		r = tool_test_input(p_args);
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
		// --allow-empty: when git lags behind, an earlier commit has already swept up this turn's
		// files, and the turn would be missing from the history.
		run_program({ "git", "-C", world_abs, "commit", "-q", "--allow-empty", "-m", msg });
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
			{ { "name", "set_behavior_enabled" },
					{ "description", "Pause (enabled=false) or resume a behavior without removing it. A paused behavior and everything "
									 "under it stop processing (_tick, timers, particles). Also resumes one the watchdog switched off. "
									 "Use it to test whether a behavior causes lag: pause it, profile_performance with fresh=true, compare." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "behavior_id", schema_string("Id from attach_behavior or list_behaviors.") },
																	 { "enabled", { { "type", "boolean" } } } } },
											 { "required", json::array({ "behavior_id", "enabled" }) } } } },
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
			{ { "name", "list_prefabs" },
					{ "description", "Ready-made interactive pieces (push button, toggle switch, slider, lever, TV, power button) and items the user saved, "
									 "with their signals. Prefer these when the user asks for something interactive without saying exactly how it should look." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "insert_prefab" },
					{ "description", "Put a prefab or saved item into the world. It faces the user and stands on the surface given by normal. "
									 "Returns its object id; behaviors connect to its signals via find_object(id)." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", {
																	 { "prefab", schema_string("Name from list_prefabs.") },
																	 { "position", { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", "Where its base goes, metres (e.g. a pointing hit point)." } } },
																	 { "normal", { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", "Surface normal at that point (default up). Use the pointing hit normal to put it on a wall." } } },
																	 { "label", schema_string("Text printed next to buttons, switches, sliders and levers.") },
																	 { "color", schema_string("Colour name or #rrggbb for the part you press.") },
																	 { "size", { { "type", "number" }, { "description", "Scale factor, default 1." } } },
																	 { "params", { { "type", "object" }, { "description", "Prefab settings from list_prefabs, e.g. {\"on\": true} or {\"target\": \"tv_1\"}." } } },
																	 { "id", schema_string("Optional object id to use.") },
															 } },
											 { "required", json::array({ "prefab", "position" }) } } } },
			{ { "name", "save_prefab" },
					{ "description", "Save an object (with its children, materials and behaviors) to the user's library so it can be inserted again "
									 "later, in any world (\"save that\"). Saving with an existing name replaces it." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", {
																	 { "object_id", schema_string("The object to save.") },
																	 { "name", schema_string("Short name, letters, digits and _ (e.g. retro_tv).") },
																	 { "description", schema_string("One line on what it is and does.") },
															 } },
											 { "required", json::array({ "object_id", "name" }) } } } },
			{ { "name", "undo" },
					{ "description", "Undo the effects of earlier requests: objects, behaviors and behavior files go back to how they were before. "
									 "steps=1 (default) undoes the last request that changed something (not counting this one)." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "steps", { { "type", "integer" }, { "minimum", 1 }, { "description", "How many requests to undo. Default 1." } } } } } } } },
	});
}

bool BehaviorHost::handles(const std::string &p_name) const {
	static const std::set<std::string> names = { "attach_behavior", "detach_behavior", "set_behavior_enabled", "list_behaviors", "check_script", "get_errors", "undo",
		"list_prefabs", "insert_prefab", "save_prefab" };
	return names.count(p_name) > 0 || (test_tools && starts_with(p_name, "test_"));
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
	Dictionary params;
	if (p_args.contains("params") && p_args["params"].is_object()) {
		params = json_to_variant(p_args["params"]);
	}
	bool ok = false;
	json out = attach_script(target, rel, params, ok);
	return { out, !ok };
}

json BehaviorHost::attach_script(Node3D *target, const std::string &rel, const Dictionary &params, bool &r_ok) {
	r_ok = false;
	if (!FileAccess::file_exists(res_path(rel))) {
		return json("no file " + rel + " in the world folder; write it first");
	}
	std::string source = to_std(FileAccess::get_file_as_string(res_path(rel)));
	known_files[rel] = source;
	Compiled &c = compile(rel, source);
	if (!c.ok) {
		return json{ { "error", "the script did not load; fix it and attach again" }, { "script", rel }, { "issues", c.issues } };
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
	r_ok = true;
	return out;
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

ToolResult BehaviorHost::tool_set_enabled(const json &p_args) {
	Behavior *b = find_behavior(to_godot(p_args.value("behavior_id", std::string())));
	if (!b) {
		return { "no behavior with that id (see list_behaviors)", true };
	}
	bool on = p_args.value("enabled", true);
	b->slow_frames = 0;
	b->set_enabled(on);
	return { describe(b), false };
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
