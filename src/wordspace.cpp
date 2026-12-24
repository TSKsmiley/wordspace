#include "wordspace.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/config_file.hpp>
#include <godot_cpp/classes/audio_stream_generator.hpp>
#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/plane_mesh.hpp>
#include <godot_cpp/classes/procedural_sky_material.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/sky.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/classes/xr_interface.hpp>
#include <godot_cpp/classes/xr_server.hpp>

#include "device_info.h"
#include "devlog.h"
#include "json_util.h"
#include "version.h"
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>

using nlohmann::json;
using wordspace::ToolResult;

namespace godot {

namespace {

// "turn foveated rendering off", "disable foveation", also as whisper mishears it ("phogated rendering",
// "this able foveuation"). Returns -1 (not a foveation command), 0 off, 1 on (eye), 2 fixed.
int parse_foveation_speech(const std::string &p_text) {
	std::string t;
	for (char c : p_text) {
		t += (char)std::tolower((unsigned char)c);
	}
	std::vector<std::string> w;
	std::string cur;
	for (char c : t) {
		if (std::isalpha((unsigned char)c)) {
			cur += c;
		} else if (!cur.empty()) {
			w.push_back(cur);
			cur.clear();
		}
	}
	if (!cur.empty()) {
		w.push_back(cur);
	}
	if (w.empty() || w.size() > 8) {
		return -1;
	}
	bool fov = false, rendering = false, misheard = false;
	for (const std::string &x : w) {
		rendering |= x == "rendering";
		bool fo = x.rfind("fo", 0) == 0 || x.rfind("pho", 0) == 0 || x.rfind("fe", 0) == 0;
		if ((fo && (x.find("vat") != std::string::npos || x.find("veat") != std::string::npos || x.find("vuat") != std::string::npos ||
					x.find("veuat") != std::string::npos || x.find("vea") != std::string::npos)) ||
				x.rfind("fovea", 0) == 0 || x.rfind("foveu", 0) == 0) {
			fov = true;
		}
		if (fo && x.size() >= 6 && x.substr(x.size() - 3) == "ted") {
			misheard = true; // "phogated", "fovated": only with "rendering" ("forested hill" is not it)
		}
	}
	fov |= misheard && rendering;
	if (!fov) {
		return -1;
	}
	auto has = [&](const char *a) { return std::find(w.begin(), w.end(), std::string(a)) != w.end(); };
	if (has("fixed")) {
		return 2;
	}
	bool off = has("off") || has("disable") || has("disabl") || has("disabled") || has("stop") || has("no") || has("without") ||
			has("deactivate") || (has("able") && (has("this") || has("dis"))) || has("kill");
	bool on = has("on") || has("enable") || has("enabled") || has("start") || has("activate") || has("eye") || has("back");
	if (off == on) {
		return -1;
	}
	(void)rendering;
	return off ? 0 : 1;
}

const char *SYSTEM_PROMPT =
		"You are the creator of Wordspace, a VR world the user is standing in. "
		"The user talks to you by voice. Change the world only through the mcp__wordspace__ tools. "
		"A user message may end with a <context> JSON block: `pointing` lists the controller rays for words "
		"like 'there' or 'this', each with the hit point, surface normal and object id if the ray hit something "
		"(hit is null if it hit nothing; then use a point about 2 m along the ray). An entry with \"gesture\": false means "
		"the user said the word without holding a hand out, so it is probably not pointing (\"this doesn't look right\"). `head` is the user's head pose. "
		"`hands` (when present) gives both hand positions at size words like 'wide', 'big', 'long', 'tall', 'between', 'hands': "
		"with the distance between the hands (also split into horizontal and vertical) and their midpoint. When the user "
		"shows a size with their hands (\"a table the width of my hands\", \"about this big\", \"this tall\"), use that "
		"distance as the size (the hand positions are controller tips, so the gap is roughly what they mean). "
		"Units are metres, Y is up. When you place an object on a surface, offset it by half its size along the hit "
		"normal so it rests on the surface. The text comes from speech recognition and can contain mishearings: "
		"read it as the closest sensible command for this world (for example \"move this air\" after pointing means "
		"\"move this there\"), and if it still makes no sense, ask in a few words instead of guessing big. "
		"Your text replies are spoken aloud (only the first two sentences) and shown on the user's wrist, so reply in one "
		"short plain sentence of under 20 words, with no markdown, lists or code; add detail only if asked. The user waits while you work and sees each tool call as progress, "
		"so be quick: think briefly, and build anything made of several parts with ONE create_node call that has nested "
		"children (a sofa is one call, not dozens of spawn_cube calls). If a request will take a while, first say in a few "
		"words what you are about to do.";

// The lobby comes first, unless a flag starts straight in a world (--no-lobby, or the
// test flags --say=, --hear=, --seed-cube=, --tutorial).
bool lobby_skipped(const PackedStringArray &p_args) {
	if (p_args.has("--no-lobby") || p_args.has("--tutorial")) {
		return true;
	}
	for (const String &a : p_args) {
		if (a.begins_with("--say=") || a.begins_with("--hear=") || a.begins_with("--seed-cube=")) {
			return true;
		}
	}
	return false;
}

std::string to_std(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

String to_godot(const std::string &s) {
	return String::utf8(s.c_str(), (int)s.size());
}

json vec_json(const Vector3 &v) {
	return json::array({ v.x, v.y, v.z });
}

bool json_vec(const json &j, Vector3 &out) {
	if (!j.is_array() || j.size() != 3) {
		return false;
	}
	for (int i = 0; i < 3; i++) {
		if (!j[i].is_number()) {
			return false;
		}
	}
	out = Vector3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
	return true;
}

json schema_vec3(const char *desc) {
	return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", desc } };
}

} // namespace

Wordspace::Wordspace() = default;

Wordspace::~Wordspace() {
	claude->stop();
	for (std::thread &t : old_claudes) {
		t.join();
	}
	old_claudes.clear();
	mcp.stop();
	behaviors.shutdown();
}

void Wordspace::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_mcp_port", "port"), &Wordspace::set_mcp_port);
	ClassDB::bind_method(D_METHOD("get_mcp_port"), &Wordspace::get_mcp_port);
	ClassDB::bind_method(D_METHOD("set_claude_path", "path"), &Wordspace::set_claude_path);
	ClassDB::bind_method(D_METHOD("get_claude_path"), &Wordspace::get_claude_path);
	ClassDB::bind_method(D_METHOD("send_request", "text", "ray_origin", "ray_dir", "hand"), &Wordspace::send_request);
	ClassDB::bind_method(D_METHOD("on_controller_button", "name", "hand"), &Wordspace::on_controller_button);
	ClassDB::bind_method(D_METHOD("on_controller_button_released", "name", "hand"), &Wordspace::on_controller_button_released);
	ClassDB::bind_method(D_METHOD("log_event", "type", "data"), &Wordspace::log_event, DEFVAL(Dictionary()));
	ClassDB::bind_method(D_METHOD("on_xr_signal", "name"), &Wordspace::on_xr_signal);
	ClassDB::bind_method(D_METHOD("on_xr_refresh_rate", "rate"), &Wordspace::on_xr_refresh_rate);
	ADD_PROPERTY(PropertyInfo(Variant::INT, "mcp_port"), "set_mcp_port", "get_mcp_port");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "claude_path"), "set_claude_path", "get_claude_path");
	ADD_SIGNAL(MethodInfo("claude_event", PropertyInfo(Variant::DICTIONARY, "event")));
}

void Wordspace::_ready() {
	if (Engine::get_singleton()->is_editor_hint()) {
		return;
	}

	// Flatscreen mode for testing without a headset: automatic when OpenXR is not
	// running, or forced with `-- --flat` on the command line.
	PackedStringArray user_args = OS::get_singleton()->get_cmdline_user_args();
	{
		std::vector<std::string> args;
		for (const String &a : user_args) {
			args.push_back(to_std(a));
		}
		wordspace::devlog::start(args);
		devlogger.instantiate();
		OS::get_singleton()->add_logger(devlogger);
	}
	UtilityFunctions::print("[wordspace] Wordspace v", wordspace::version(), " (commit ", wordspace::version_commit(), ")");
	if (!wordspace::devlog::path().empty()) {
		UtilityFunctions::print("[wordspace] session log: ", to_godot(wordspace::devlog::path()),
				wordspace::devlog::dev() ? " (development mode)" : " (errors only; dev_mode = true in " + to_godot(wordspace::devlog::settings_path()) + " logs everything)");
	}
	bool force_flat = user_args.has("--flat");
	{
		// The model picked in the lobby (--claude-model= below still wins).
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		if (cfg->load("user://settings.cfg") == OK) {
			claude_model = cfg->get_value("claude", "model", claude_model);
		}
	}
	for (const String &a : user_args) {
		if (a.begins_with("--claude=")) {
			claude_path = a.substr(9); // e.g. a different Claude Code install
		} else if (a.begins_with("--claude-model=")) {
			claude_model = a.substr(15); // opus, sonnet, ... or a full id (--model= is the whisper model)
		} else if (a.begins_with("--port=")) {
			mcp_port = a.substr(7).to_int(); // MCP server port, default 7878
		} else if (a.begins_with("--graphics=")) {
			graphics_arg = a.substr(11);
		} else if (a.begins_with("--foveation=")) {
			foveation_arg = a.substr(12); // eye|fixed|off (headset only)
		} else if (a.begins_with("--say=")) {
			pending_say = a.substr(6); // test request, pointed from the camera
		} else if (a.begins_with("--world=")) {
			world_res = "user://worlds/" + a.substr(8).validate_filename(); // a separate world folder
		}
	}
	Ref<XRInterface> openxr = XRServer::get_singleton()->find_interface("OpenXR");
	xr_active = !force_flat && openxr.is_valid() && openxr->is_initialized();
	if (xr_active) {
		get_viewport()->set_use_xr(true);
		for (const char *sig : { "session_begun", "session_stopping", "session_synchronized", "session_focussed", "session_visible",
					 "session_loss_pending", "instance_exiting", "pose_recentered" }) {
			openxr->connect(sig, Callable(this, "on_xr_signal").bind(String(sig)));
		}
		openxr->connect("refresh_rate_changed", Callable(this, "on_xr_refresh_rate"));
	} else {
		UtilityFunctions::print("[wordspace] Flatscreen mode: right-drag to look, WASD/QE to move, hold Space to talk; the crosshair is your pointer.");
	}

	build_rig();
	build_world();
	{
		wordspace::RoomTools::Setup rs;
		rs.root = this;
		rs.objects = objects_root;
		rs.head = camera;
		rs.left_hand = left_hand;
		rs.right_hand = right_hand;
		rs.floor = Object::cast_to<Node3D>(get_node_or_null(NodePath("floor")));
		if (WorldEnvironment *we = Object::cast_to<WorldEnvironment>(get_node_or_null(NodePath("WorldEnvironment")))) {
			rs.environment = we->get_environment();
		}
		rs.xr_active = xr_active;
		rs.world_dir = ProjectSettings::get_singleton()->globalize_path(world_res);
		rs.log = [this](const std::string &t, json d) { world_tools.log(t, std::move(d)); };
		rs.status = [this](const String &t) { set_status(t); };
		room.setup(rs);
	}
	behaviors.setup({ this, objects_root, camera, left_hand, right_hand, [this](const String &t) { set_status(t); }, xr_active }, world_res);
	{
		wordspace::WorldTools::Setup ws;
		ws.root = this;
		ws.objects = objects_root;
		ws.head = camera;
		ws.left_hand = left_hand;
		ws.right_hand = right_hand;
		ws.protected_nodes = { origin, camera, left_hand, right_hand, status_label, reply_label, room.visuals() };
		ws.mcp = &mcp;
		ws.hands_tracked = xr_active;
		ws.world_dir = ProjectSettings::get_singleton()->globalize_path(world_res);
		ws.world_res = world_res;
		wordspace::set_world_resource_dir(world_res); // "images/x.png" works as a resource value
		// Saves are shared by the default world; a --world= run keeps its own, so a demo
		// or test never becomes the "last session" the app restores next time.
		ws.saves_dir = ProjectSettings::get_singleton()->globalize_path(world_res == "user://worlds/default" ? String("user://saves") : world_res.path_join("saves"));
		ws.run_tool = [this](const std::string &n, const json &a) { return behaviors.run_tool(n, a, [&]() { return handle_tool(n, a); }); };
		// --fresh: start empty instead of restoring the last session. With the lobby, Continue restores it.
		ws.restore_last = !user_args.has("--fresh") && lobby_skipped(user_args);
		world_tools.setup(ws);
	}
	{
		wordspace::PerfMonitor::Setup ps;
		ps.root = this;
		ps.objects = objects_root;
		ps.viewport = get_viewport();
		ps.behaviors = &behaviors;
		ps.mcp = &mcp;
		ps.target_fps = [this]() { return graphics.target_fps(); };
		ps.quality = [this]() { return std::string(wordspace::Graphics::name(graphics.level())); };
		ps.foveation = [this]() { return std::string(wordspace::Graphics::foveation_name(graphics.foveation_mode())); };
		ps.xr = xr_active;
		perf.setup(ps);
	}
	start_mcp();
	start_claude();
	setup_voice();
	setup_tts(user_args);
	{
		wordspace::VoiceMenu::Setup vs;
		vs.root = this;
		vs.head = camera;
		vs.list = [this]() {
			std::vector<wordspace::VoiceMenu::Voice> out;
			PackedStringArray files = DirAccess::get_files_at(voice_dir);
			for (const String &f : files) {
				if (f.ends_with(".onnx")) {
					out.push_back({ f.get_basename(), voice_dir + String("/") + f });
				}
			}
			std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.name < b.name; });
			return out;
		};
		vs.preview = [this](const String &p) { preview_voice(p); };
		vs.current = [this]() { return voice ? (voice_is_good ? good_model : perf_model) : String(); };
		vs.use = [this](const String &p) { choose_voice(p); };
		vs.status = [this](const String &t) { set_status(t); };
		voice_menu.setup(vs);
	}
	wordspace::Locomotion::origin = origin;
	wordspace::Locomotion::head = camera;
	for (const String &a : user_args) {
		if (a.begins_with("--seed-cube=")) {
			// Test helper: start with a cube in the world, e.g. --seed-cube=0,0.15,-2
			PackedStringArray xyz = a.substr(12).split(",");
			if (xyz.size() == 3) {
				handle_tool("spawn_cube", { { "position", { xyz[0].to_float(), xyz[1].to_float(), xyz[2].to_float() } }, { "color", "green" } });
			}
		}
	}
	if (user_args.has("--passthrough")) {
		json info;
		room.set_passthrough(true, info);
		UtilityFunctions::print("[room] passthrough at start: " + to_godot(info.dump()));
	}
	setup_lobby(user_args);
	set_process(true);
	set_process_unhandled_input(true);
}

void Wordspace::setup_lobby(const PackedStringArray &p_args) {
	// --test-tools (tests) or dev mode (the dev bridge, tools/frame_mcp.sh): test_* and dev_* tools answer over
	// MCP. They are never listed in tools/list, so Claude in the app does not see them.
	test_tools = p_args.has("--test-tools") || wordspace::devlog::dev();
	wordspace::Lobby::Setup ls;
	ls.root = this;
	ls.objects = objects_root;
	ls.head = camera;
	ls.xr = xr_active;
	ls.status = [this](const String &t) { set_status(t); };
	ls.say = [this](const String &t) {
		if (voice) {
			voice->say(to_std(t));
		}
	};
	ls.start_tutorial = [this](const String &) { tutorial.start(); };
	ls.stop_tutorial = [this]() { tutorial.stop(); };
	ls.quit = [this]() { get_tree()->quit(); };
	// World save/load (world_save.cpp).
	// "saved 2 h ago" from a meta.json saved_at (local time; compared with local now so time zones cancel out).
	auto saved_ago = [](const std::string &p_saved) {
		if (p_saved.empty()) {
			return String();
		}
		Time *tm = Time::get_singleton();
		int64_t ago = tm->get_unix_time_from_datetime_string(tm->get_datetime_string_from_system(false, true)) - tm->get_unix_time_from_datetime_string(to_godot(p_saved));
		return ago < 90 ? String("saved just now") : ago < 5400 ? vformat("saved %d min ago", (int)(ago / 60)) : ago < 129600 ? vformat("saved %d h ago", (int)(ago / 3600)) : vformat("saved %d days ago", (int)(ago / 86400));
	};
	auto objects_text = [](int n) { return vformat("%d object%s", n, n == 1 ? "" : "s"); };
	ls.slots.has_last = [this]() { return world_tools.has_last_world(); };
	ls.slots.last_label = [this, saved_ago, objects_text]() {
		json info = world_tools.last_world_info();
		if (!info.is_object()) {
			return String("Your last world.");
		}
		String name = to_godot(info.value("name", std::string()));
		String label = name.is_empty() ? String("Your last world") : name;
		String when = saved_ago(info.value("saved_at", std::string()));
		if (!when.is_empty()) {
			label += ", " + when;
		}
		return label + ".\n" + objects_text(info.value("objects", 0)) + ".";
	};
	ls.slots.load_last = [this](std::string &err) { return world_tools.load_last_world(err); };
	ls.slots.start_new = [this](const String &name, std::string &) {
		world_tools.start_new_world(to_std(name));
		return true;
	};
	ls.slots.list = [this, saved_ago, objects_text]() {
		std::vector<wordspace::WorldEntry> out;
		for (const json &w : world_tools.saved_worlds()) {
			wordspace::WorldEntry e;
			e.slug = to_godot(w.value("slug", std::string()));
			e.name = to_godot(w.value("name", std::string()));
			String when = saved_ago(w.value("saved_at", std::string()));
			e.detail = (when.is_empty() ? String() : when + "\n") + objects_text(w.value("objects", 0));
			out.push_back(e);
		}
		return out;
	};
	ls.slots.open = [this](const String &slug, std::string &err) { return world_tools.open_world(to_std(slug), err); };
	ls.slots.find = [this](const String &name, std::string &err) {
		std::string slug = world_tools.find_world(to_std(name), err);
		return slug.empty() || slug[0] == '_' ? String() : to_godot(slug);
	};
	ls.slots.current_name = [this]() { return to_godot(world_tools.world_name()); };
	ls.slots.save_current = [this](std::string &err) { return world_tools.save_autosave_now(err); };
	ls.slots.set_saving = [this](bool on) { world_tools.set_saving_enabled(on); };
	{
		// Comfort: reduced motion (settings.cfg [comfort] reduced_motion).
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		if (cfg->load("user://settings.cfg") == OK) {
			wordspace::Locomotion::reduced_motion = cfg->get_value("comfort", "reduced_motion", false);
		}
		wordspace::LobbySetting rm;
		rm.id = "reduced_motion";
		rm.title = "Reduced motion";
		rm.on_text = "The stick moves a ghost of you.\nLet go and you jump there.";
		rm.off_text = "The stick moves you smoothly.\nTurn on if moving makes you queasy.";
		rm.words = { "reduced motion", "reduce motion", "reduced movement", "comfort mode", "ghost mode" };
		rm.get = []() { return wordspace::Locomotion::reduced_motion; };
		rm.set = [this](bool on) { set_reduced_motion(on); };
		ls.settings.push_back(rm);
	}
	{
		// Claude's voice: opens the voice menu (some voices annoy some people).
		wordspace::LobbySetting vs;
		vs.id = "voice";
		vs.title = "Voice";
		vs.on_text = "Claude's voice.\nPoint here to hear others and pick one.";
		vs.action = [this]() { voice_menu.open(); };
		vs.value = [this]() {
			String m = voice_is_good ? good_model : perf_model;
			String name = wordspace::VoiceMenu::display_name(m.get_file().get_basename());
			int paren = name.find(" (");
			return paren > 0 ? name.substr(0, paren) : name;
		};
		ls.settings.push_back(vs);
	}
	{
		// The Claude model: a page of choices. Switching restarts the Claude session.
		wordspace::LobbySetting ms;
		ms.id = "model";
		ms.title = "Model";
		ms.on_text = "The Claude model that builds for you.\nPoint here to pick another.";
		ms.off_text = "Point at a model and pull the trigger, or say e.g. \"use sonnet\". Claude starts over on the new model; your worlds are kept.";
		for (const wordspace::ClaudeModel &m : wordspace::claude_models()) {
			ms.options.push_back({ m.alias, m.title, m.about });
		}
		ms.current = [this]() { return claude_model; };
		ms.value = [this]() { return to_godot(wordspace::claude_model_title(to_std(claude_model))); };
		ms.confirm = [this](const String &alias) {
			if (alias == claude_model) {
				return String(); // already on it: nothing restarts
			}
			return String("This will restart Claude. Are you sure?") + (turns_pending > 0 ? " Claude is still working on your last request, and that will be lost." : "");
		};
		ms.pick = [this](const String &alias) { return choose_claude_model(alias); };
		ms.parse = [](const std::string &t, bool on_page) { return wordspace::parse_model_speech(t, on_page); };
		ls.settings.push_back(ms);
	}
	lobby.setup(ls);

	wordspace::Tutorial::Setup ts;
	ts.root = this;
	ts.head = camera;
	ts.objects = objects_root;
	ts.left_hand = left_hand;
	ts.right_hand = right_hand;
	ts.status_panel = status_label;
	ts.reply_panel = reply_label;
	ts.xr = xr_active;
	ts.say = [this](const String &t) {
		if (voice) {
			voice->say(to_std(t));
		}
	};
	ts.speaking = [this]() { return voice_speaking; };
	ts.hush = [this]() {
		if (voice) {
			voice->interrupt();
		}
	};
	{
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		if (cfg->load("user://settings.cfg") == OK) {
			ts.narrate = cfg->get_value("tutorial", "narrate", true);
		}
	}
	ts.save_narrate = [](bool on) {
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		cfg->load("user://settings.cfg");
		cfg->set_value("tutorial", "narrate", on);
		cfg->save("user://settings.cfg");
	};
	ts.to_lobby = [this]() {
		std::string err;
		lobby.choose(wordspace::LobbyChoice::Lobby, "", err);
	};
	tutorial.setup(ts);

	if (p_args.has("--tutorial")) {
		tutorial.start();
	} else if (!lobby_skipped(p_args)) {
		lobby.show();
	}
}

void Wordspace::_exit_tree() {
	if (voice) {
		voice->stop();
	}
	if (preview) {
		preview->stop();
	}
	preview_playback.unref();
	// Stop the audio streams and drop our references while the audio server still
	// runs, or the microphone stream and its playback leak at exit.
	for (AudioStreamPlayer *p : { mic_player, voice_player, preview_player }) {
		if (p) {
			p->stop();
			p->set_stream(Ref<AudioStream>());
		}
	}
	voice_playback.unref();
	mic_capture.unref();
	claude->stop();
	for (std::thread &t : old_claudes) {
		t.join();
	}
	old_claudes.clear();
	mcp.stop();
	world_tools.on_exit(); // autosave while the world is still here, before behaviors shut down
	behaviors.shutdown();
	if (devlogger.is_valid()) {
		OS::get_singleton()->remove_logger(devlogger);
		devlogger.unref();
	}
	wordspace::devlog::stop("quit");
}

void Wordspace::on_xr_signal(const String &p_name) {
	std::string name = to_std(p_name);
	if (name.rfind("session_", 0) == 0) {
		xr_state = name.substr(8);
	}
	// Losing the session or tracking is worth knowing about even without development mode.
	if (name == "session_loss_pending" || name == "instance_exiting") {
		wordspace::devlog::always("xr", { { "event", name } });
	} else {
		wordspace::devlog::event("xr", { { "event", name } });
	}
}

void Wordspace::on_xr_refresh_rate(double p_rate) {
	wordspace::devlog::event("xr", { { "event", "refresh_rate_changed" }, { "hz", p_rate } });
}

void Wordspace::log_perf() {
	const wordspace::PerfMonitor::Sample *x = perf.last_sample();
	if (!x) {
		return;
	}
	double budget = 1000.0 / std::max(1.0, graphics.target_fps());
	if (hitch_pending) {
		hitch_pending = false;
		// A frame's costs show in the sample of the frame after it, so both go in.
		auto parts = [](const wordspace::PerfMonitor::Sample &f) {
			return json{ { "frame_ms", std::round(f.frame_ms * 10) / 10 }, { "process_ms", std::round(f.process_ms * 10) / 10 },
				{ "physics_ms", std::round(f.physics_ms * 10) / 10 }, { "app_ms", std::round(f.app_ms * 10) / 10 },
				{ "behaviors_ms", std::round(f.behaviors_ms * 10) / 10 }, { "render_cpu_ms", std::round(f.render_cpu_ms * 10) / 10 },
				{ "gpu_ms", std::round(f.gpu_ms * 10) / 10 }, { "triangles", f.primitives }, { "nodes", f.nodes } };
		};
		std::vector<std::string> causes;
		if (x->pipelines > hitch_frame.pipelines) {
			causes.push_back("shader_compile");
		}
		if (std::max(hitch_frame.behaviors_ms, x->behaviors_ms) > budget * 0.5) {
			causes.push_back("behaviors");
		}
		if (std::max(hitch_frame.physics_ms, x->physics_ms) > budget * 0.5) {
			causes.push_back("physics");
		}
		if (std::max(hitch_frame.app_ms - hitch_frame.behaviors_ms, x->app_ms - x->behaviors_ms) > budget * 0.5) {
			causes.push_back("app");
		}
		if (std::max(hitch_frame.render_cpu_ms, x->render_cpu_ms) > budget) {
			causes.push_back("render");
		}
		if (causes.empty()) {
			causes.push_back("unknown (outside the app: OS, runtime or the GPU)");
		}
		wordspace::devlog::event("hitch", { { "frame", parts(hitch_frame) }, { "next_frame", parts(*x) }, { "causes", causes },
												  { "talking", talking }, { "claude_working", turns_pending > 0 } });
	}
	// 3x budget, at most one a second, and not while the headset is in standby (capped at 1 fps).
	if (x->frame_ms > budget * 3.0 && uptime - last_hitch_log > 1.0 && uptime > 5.0 && (!xr_active || xr_state == "focussed")) {
		hitch_pending = true;
		hitch_frame = *x;
		last_hitch_log = uptime;
	}
	// Wall clock, not uptime: the engine caps a frame's delta, so at 1 fps (headset in standby) uptime runs slow.
	double wall = Time::get_singleton()->get_ticks_msec() / 1000.0;
	if (wall >= next_perf_log) {
		next_perf_log = wall + 5.0;
		json d = perf.log_sample(5.0);
		d.update(sys_counters.sample());
		d["xr"] = xr_active ? xr_state : "flat";
		d["mode"] = lobby.active() ? "lobby" : behaviors.play_mode ? "play" : "edit";
		d["flying"] = locomotion.flying();
		d["objects"] = objects_root ? objects_root->get_child_count() : 0;
		wordspace::devlog::event("perf", std::move(d));
	}
}

void Wordspace::build_rig() {
	origin = memnew(XROrigin3D);
	origin->set_name("XROrigin3D");
	add_child(origin);

	camera = memnew(XRCamera3D);
	camera->set_name("XRCamera3D");
	if (!xr_active) {
		camera->set_position(Vector3(0, 1.6, 0));
	}
	origin->add_child(camera);

	auto make_hand = [&](const char *name, const char *tracker) {
		XRController3D *c = memnew(XRController3D);
		c->set_name(name);
		c->set_tracker(tracker);
		c->set_pose_name("aim");
		origin->add_child(c);

		// A thin pointer so you can see where the controller points.
		MeshInstance3D *ray = memnew(MeshInstance3D);
		Ref<BoxMesh> m;
		m.instantiate();
		m->set_size(Vector3(0.004, 0.004, 2.0));
		ray->set_mesh(m);
		ray->set_position(Vector3(0, 0, -1.0));
		Ref<StandardMaterial3D> mat;
		mat.instantiate();
		mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
		mat->set_albedo(Color(0.6, 0.9, 1.0, 0.6));
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
		ray->set_material_override(mat);
		c->add_child(ray);

		// The real controller model, if the runtime offers one (XR_EXT_render_model).
		if (xr_active && ClassDB::class_exists("OpenXRRenderModelManager")) {
			Node3D *models = Object::cast_to<Node3D>(ClassDB::instantiate("OpenXRRenderModelManager"));
			if (models) {
				models->set_name("ControllerModel");
				models->set("tracker", String(tracker) == "left_hand" ? 2 : 3);
				models->set("make_local_to_pose", "aim");
				c->add_child(models);
				render_model_managers.push_back(models);
			}
		}
		// A simple stand-in controller: a grip angled down from the aim point and a
		// ring around the top, so you can see your hands until a real model loads.
		Ref<StandardMaterial3D> body_mat;
		body_mat.instantiate();
		body_mat->set_albedo(Color(0.16, 0.17, 0.2));
		body_mat->set_roughness(0.9); // matte plastic: a shiny controller glares in the headset
		body_mat->set_metallic(0.0);
		body_mat->set_specular(0.25);
		Node3D *body = memnew(Node3D);
		body->set_name("ControllerStandIn");
		c->add_child(body);
		MeshInstance3D *grip = memnew(MeshInstance3D);
		Ref<CapsuleMesh> grip_mesh;
		grip_mesh.instantiate();
		grip_mesh->set_radius(0.018);
		grip_mesh->set_height(0.13);
		grip->set_mesh(grip_mesh);
		grip->set_material_override(body_mat);
		grip->set_position(Vector3(0, -0.045, 0.06));
		grip->set_rotation_degrees(Vector3(-35, 0, 0));
		body->add_child(grip);
		MeshInstance3D *ring = memnew(MeshInstance3D);
		Ref<TorusMesh> ring_mesh;
		ring_mesh.instantiate();
		ring_mesh->set_inner_radius(0.03);
		ring_mesh->set_outer_radius(0.042);
		ring->set_mesh(ring_mesh);
		Ref<StandardMaterial3D> ring_mat = body_mat->duplicate();
		ring_mat->set_albedo(String(tracker) == "left_hand" ? Color(0.35, 0.6, 1.0) : Color(1.0, 0.55, 0.3));
		ring->set_material_override(ring_mat);
		ring->set_position(Vector3(0, 0.0, 0.02));
		ring->set_rotation_degrees(Vector3(60, 0, 0));
		body->add_child(ring);
		fallback_controller_meshes.push_back(body);

		c->connect("button_pressed", Callable(this, "on_controller_button").bind(String(tracker)));
		c->connect("button_released", Callable(this, "on_controller_button_released").bind(String(tracker)));
		return c;
	};
	left_hand = make_hand("LeftHand", "left_hand");
	right_hand = make_hand("RightHand", "right_hand");

	if (!xr_active) {
		// Crosshair: in flatscreen mode the pointing ray comes from the centre of the camera.
		CanvasLayer *hud = memnew(CanvasLayer);
		Label *cross = memnew(Label);
		cross->set_text("+");
		cross->set_anchors_and_offsets_preset(Control::PRESET_CENTER);
		cross->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_CENTER);
		cross->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
		cross->add_theme_font_size_override("font_size", 28);
		hud->add_child(cross);
		add_child(hud);
	}

	// Two small panels. In VR they sit on the wrists: status (listening, thinking,
	// working...) on the right, Claude's reply on the left, so they stay out of the
	// way until you glance at them. On flatscreen they sit in the camera view.
	auto make_panel = [&](const char *name, Node3D *parent, const Vector3 &pos, double pixel, int width) {
		Label3D *l = memnew(Label3D);
		l->set_name(name);
		l->set_position(pos);
		l->set_pixel_size(pixel);
		l->set_font_size(32);
		l->set_outline_size(10);
		l->set_width(width);
		l->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
		l->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
		l->set_billboard_mode(BaseMaterial3D::BILLBOARD_DISABLED);
		l->set_draw_flag(Label3D::FLAG_DOUBLE_SIDED, false); // readable only from the front
		l->set_layer_mask(wordspace::WorldTools::HUD_LAYER); // left out of capture_view screenshots
		parent->add_child(l);
		return l;
	};
	if (xr_active) {
		// Lying on the back of each hand, read like a watch: the text faces out of the
		// back of the hand and its top points towards the fingers. The panels follow
		// the grip pose, which is fixed to the hand (+X is to the right for both hands,
		// so the back of the left hand faces -X and the back of the right hand +X).
		auto make_wrist = [&](const char *name, const char *tracker) {
			XRController3D *w = memnew(XRController3D);
			w->set_name(name);
			w->set_tracker(tracker);
			w->set_pose_name("grip");
			origin->add_child(w);
			return w;
		};
		XRController3D *left_wrist = make_wrist("LeftWrist", "left_hand");
		XRController3D *right_wrist = make_wrist("RightWrist", "right_hand");
		const Vector3 up(0, 0, -1); // towards the fingers
		auto back_of_hand = [&](Label3D *l, float side) {
			Vector3 normal(side, 0, 0);
			Vector3 right = up.cross(normal);
			l->set_basis(Basis(right, up, normal)); // columns: x = right, y = up, z = facing
			l->set_position(normal * 0.045 + Vector3(0, 0, 0.03));
		};
		status_label = make_panel("Status", right_wrist, Vector3(), 0.00025, 520);
		back_of_hand(status_label, 1.0f);
		reply_label = make_panel("Reply", left_wrist, Vector3(), 0.00025, 560);
		back_of_hand(reply_label, -1.0f);
	} else {
		status_label = make_panel("Status", camera, Vector3(0, -0.25, -1.0), 0.0012, 900);
		reply_label = make_panel("Reply", camera, Vector3(0, 0.32, -1.0), 0.0010, 1100);
		reply_label->set_modulate(Color(0.85, 0.95, 1.0));
	}
	// The mode tag (EDIT / PLAY) sits under the status text.
	wrist_mode = memnew(Label3D);
	wrist_mode->set_name("Mode");
	wrist_mode->set_text("EDIT");
	wrist_mode->set_pixel_size(status_label->get_pixel_size() * 1.3);
	wrist_mode->set_font_size(40);
	wrist_mode->set_outline_size(10);
	wrist_mode->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
	wrist_mode->set_billboard_mode(BaseMaterial3D::BILLBOARD_DISABLED);
	wrist_mode->set_draw_flag(Label3D::FLAG_DOUBLE_SIDED, false);
	wrist_mode->set_layer_mask(wordspace::WorldTools::HUD_LAYER);
	wrist_mode->set_modulate(Color(0.45, 0.85, 1.0));
	wrist_mode->set_position(Vector3(0, -status_label->get_pixel_size() * 300, 0));
	status_label->add_child(wrist_mode);
	set_status("Starting...");
}

void Wordspace::build_world() {
	WorldEnvironment *we = memnew(WorldEnvironment);
	we->set_name("WorldEnvironment");
	Ref<Environment> env;
	env.instantiate();
	Ref<Sky> sky;
	sky.instantiate();
	Ref<ProceduralSkyMaterial> sky_mat;
	sky_mat.instantiate();
	sky->set_material(sky_mat);
	env->set_background(Environment::BG_SKY);
	env->set_sky(sky);
	env->set_ambient_source(Environment::AMBIENT_SOURCE_SKY);
	we->set_environment(env);
	add_child(we);

	DirectionalLight3D *sun = memnew(DirectionalLight3D);
	sun->set_name("Sun");
	sun->set_rotation_degrees(Vector3(-50, 30, 0));
	add_child(sun);
	sky_mat->set_sky_top_color(Color(0.22, 0.42, 0.78));
	sky_mat->set_sky_horizon_color(Color(0.66, 0.74, 0.86));
	sky_mat->set_ground_horizon_color(Color(0.66, 0.74, 0.86));
	sky_mat->set_ground_bottom_color(Color(0.18, 0.17, 0.16));
	graphics.setup(get_viewport(), env.ptr(), sun, xr_active, graphics_arg, foveation_arg);

	StaticBody3D *floor = memnew(StaticBody3D);
	floor->set_name("floor");
	MeshInstance3D *floor_mesh = memnew(MeshInstance3D);
	Ref<PlaneMesh> pm;
	pm.instantiate();
	pm->set_size(Vector2(20, 20));
	floor_mesh->set_mesh(pm);
	Ref<StandardMaterial3D> fm;
	fm.instantiate();
	fm->set_albedo(Color(0.35, 0.38, 0.42));
	fm->set_roughness(0.85);
	floor_mesh->set_material_override(fm);
	floor->add_child(floor_mesh);
	CollisionShape3D *floor_shape = memnew(CollisionShape3D);
	Ref<BoxShape3D> fs;
	fs.instantiate();
	// 2 m thick: a thin floor lets fast physics bodies (a car) tunnel through it.
	fs->set_size(Vector3(20, 2.0, 20));
	floor_shape->set_shape(fs);
	floor_shape->set_position(Vector3(0, -1.0, 0));
	floor->add_child(floor_shape);
	add_child(floor);

	objects_root = memnew(Node3D);
	objects_root->set_name("Objects");
	add_child(objects_root);
}

void Wordspace::start_mcp() {
	mcp.set_tools(tool_definitions());
	mcp.set_instructions(wordspace::WorldTools::instructions() + " " + wordspace::PerfMonitor::instructions());
	if (!mcp.start("127.0.0.1", mcp_port)) {
		set_status(vformat("MCP server could not open port %d", mcp_port));
		UtilityFunctions::push_error(vformat("[wordspace] MCP server could not bind 127.0.0.1:%d", mcp_port));
		return;
	}
	UtilityFunctions::print(vformat("[wordspace] MCP server on http://127.0.0.1:%d/mcp", mcp_port));
}

bool Wordspace::start_claude() {
	// Folder Claude works in: one folder per world.
	String world_dir = ProjectSettings::get_singleton()->globalize_path(world_res);
	DirAccess::make_dir_recursive_absolute(world_dir);

	// One config per port, so two copies of the app (say a test and a demo) can run.
	String config_path = ProjectSettings::get_singleton()->globalize_path(vformat("user://wordspace_mcp_%d.json", mcp_port));
	json config = { { "mcpServers", { { "wordspace", { { "type", "http" }, { "url", "http://127.0.0.1:" + std::to_string(mcp_port) + "/mcp" } } } } } };
	Ref<FileAccess> f = FileAccess::open(config_path, FileAccess::WRITE);
	if (f.is_null()) {
		set_status("Could not write the MCP config file");
		return false;
	}
	f->store_string(to_godot(config.dump(2)));
	f->close();

	// Steam often launches games without ~/.local/bin on PATH.
	String program = claude_path;
	if (program == "claude") {
		String local = OS::get_singleton()->get_environment("HOME") + "/.local/bin/claude";
		if (FileAccess::file_exists(local)) {
			program = local;
		}
	}

	std::vector<std::string> allowed;
	for (const json &t : tool_definitions()) {
		allowed.push_back("mcp__wordspace__" + t["name"].get<std::string>());
	}
	for (const std::string &rule : BehaviorHost::allowed_tools()) {
		allowed.push_back(rule); // Claude writes behavior scripts under behaviors/
	}
	allowed.push_back("WebSearch"); // finding pictures (import_image downloads them) and looking things up
	allowed.push_back("WebFetch");
	std::string allowed_csv;
	for (size_t i = 0; i < allowed.size(); i++) {
		allowed_csv += (i ? "," : "") + allowed[i];
	}

	std::vector<std::string> args = {
		"-p",
		"--input-format", "stream-json",
		"--output-format", "stream-json",
		"--verbose",
		"--mcp-config", to_std(config_path),
		"--strict-mcp-config",
		"--allowedTools", allowed_csv,
		"--disallowedTools", "Bash",
		"--tools", "Read,Glob,Grep,Edit,Write,WebSearch,WebFetch", // files in the world folder, and reading the web
		"--permission-mode", "dontAsk", // anything not allowed above is refused, never prompted
		"--settings", BehaviorHost::claude_settings(), // file tools stay inside the world folder
		"--append-system-prompt", std::string(SYSTEM_PROMPT) + BehaviorHost::system_prompt() + wordspace::RoomTools::system_prompt(),
	};
	if (!claude_model.is_empty() && claude_model != "default") {
		args.push_back("--model");
		args.push_back(to_std(claude_model));
	}

	// On the headset there is no interactive login: `claude setup-token` on a PC makes
	// a long-lived token, saved as CLAUDE_CODE_OAUTH_TOKEN=... in this file. Any
	// KEY=VALUE lines in it go into Claude Code's environment (values never logged).
	{
		String env_path = OS::get_singleton()->get_environment("HOME") + "/.config/wordspace/claude.env";
		Ref<FileAccess> ef = FileAccess::open(env_path, FileAccess::READ);
		if (ef.is_valid()) {
			int n = 0;
			while (!ef->eof_reached()) {
				String line = ef->get_line().strip_edges();
				if (line.is_empty() || line.begins_with("#") || line.find("=") <= 0) {
					continue;
				}
				String key = line.get_slice("=", 0).strip_edges().trim_prefix("export ").strip_edges();
				String value = line.substr(line.find("=") + 1).strip_edges().trim_prefix("\"").trim_suffix("\"");
				OS::get_singleton()->set_environment(key, value);
				n++;
			}
			UtilityFunctions::print(vformat("[wordspace] loaded %d setting%s from %s", n, n == 1 ? "" : "s", env_path));
		}
	}
	std::string error;
	if (!claude->start(to_std(program), args, to_std(world_dir), error)) {
		set_status("Claude Code did not start: " + to_godot(error));
		UtilityFunctions::push_error("[wordspace] " + to_godot(error));
		return false;
	}
	UtilityFunctions::print("[wordspace] Claude Code started: " + program + " (model: " + claude_model + ")");
	set_status(xr_active ? "Ready. Hold B or Y, point, and speak." : "Ready. Hold Space, aim the crosshair, and speak.");
	return true;
}

void Wordspace::restart_claude() {
	// The old process can take a second or more to go: end it on its own thread, so the headset never freezes.
	std::shared_ptr<wordspace::ClaudeSession> old = std::move(claude);
	old_claudes.emplace_back([old]() { old->stop(true); });
	claude = std::make_unique<wordspace::ClaudeSession>();
	if (turns_pending > 0) {
		behaviors.end_turn(); // keep what it built so far as one undo step
	}
	turns_pending = 0;
	queued_requests.clear();
	turn_tool_calls = 0;
	turn_last_tool = "";
	turn_request = "";
	lobby_after_turn = false;
}

String Wordspace::choose_claude_model(const String &p_alias) {
	String name = to_godot(wordspace::claude_model_title(to_std(p_alias)));
	const bool is_default = p_alias.is_empty() || p_alias == "default";
	const bool same = p_alias == claude_model;
	claude_model = p_alias;
	{
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		cfg->load("user://settings.cfg");
		cfg->set_value("claude", "model", p_alias);
		cfg->save("user://settings.cfg");
	}
	if (!same) {
		wordspace::devlog::event("claude_model", { { "model", to_std(p_alias) } });
		restart_claude();
		if (!start_claude()) {
			return "Claude Code did not start.";
		}
	}
	return is_default ? String("Claude Code picks the model.") : "Claude now runs on " + name + ".";
}

void Wordspace::_process(double p_delta) {
	perf.begin_frame();
	uptime += p_delta;
	if (!pending_say.is_empty() && uptime > 2.0) {
		Transform3D t = camera->get_global_transform();
		send_request(pending_say, t.origin, -t.basis.get_column(2), "head");
		pending_say = "";
	}
	if (!xr_active && camera) {
		// Flatscreen fly camera.
		Input *in = Input::get_singleton();
		Vector3 move;
		if (in->is_physical_key_pressed(KEY_W)) move.z -= 1;
		if (in->is_physical_key_pressed(KEY_S)) move.z += 1;
		if (in->is_physical_key_pressed(KEY_A)) move.x -= 1;
		if (in->is_physical_key_pressed(KEY_D)) move.x += 1;
		if (in->is_physical_key_pressed(KEY_E)) move.y += 1;
		if (in->is_physical_key_pressed(KEY_Q)) move.y -= 1;
		if (move != Vector3()) {
			camera->translate(move.normalized() * 2.5 * p_delta);
		}
	}
	mcp.drain([this](const std::string &name, const json &args) {
		uint64_t t0 = Time::get_singleton()->get_ticks_usec();
		ToolResult r = behaviors.run_tool(name, args, [&]() { return handle_tool(name, args); });
		if (wordspace::devlog::dev()) {
			json d = { { "name", name }, { "ms", std::round((Time::get_singleton()->get_ticks_usec() - t0) / 100.0) / 10.0 }, { "is_error", r.is_error },
				{ "args", wordspace::devlog::clip_json(args, 1500) } };
			if (r.is_error || name != "capture_view") {
				d["result"] = wordspace::devlog::clip_json(r.value, r.is_error ? 2000 : 600);
			}
			wordspace::devlog::event("tool", std::move(d));
		}
		world_tools.note_tool_call(name); // before the result, so save_world/load_world set the saved state after it
		if (!r.is_error) {
			tutorial.on_tool(name); // the tutorial ticks steps off by the tools Claude used
		}
		return r;
	});
	behaviors.process(p_delta);
	update_modes(p_delta);
	world_tools.process(p_delta);
	room.process(p_delta);
	lobby.process(p_delta);
	tutorial.process(p_delta);
	record_pose();
	update_voice(p_delta);
	poll_claude();
	update_turn_status();
	update_tts();
	voice_menu.process(p_delta);
	update_controller_models();
	graphics.process(p_delta);
	perf.end_frame();
	if (wordspace::devlog::dev()) {
		log_perf();
	}
}

void Wordspace::poll_claude() {
	for (const std::string &line : claude->take_stderr_lines()) {
		UtilityFunctions::print("[claude stderr] " + to_godot(line));
		wordspace::devlog::always("claude_stderr", { { "text", wordspace::devlog::clip(line, 2000) } });
	}
	for (const std::string &line : claude->take_stdout_lines()) {
		Variant parsed = JSON::parse_string(to_godot(line));
		if (parsed.get_type() != Variant::DICTIONARY) {
			UtilityFunctions::print("[claude] " + to_godot(line));
			wordspace::devlog::event("claude_output", { { "text", wordspace::devlog::clip(line, 2000) } });
			continue;
		}
		Dictionary ev = parsed;
		emit_signal("claude_event", ev);
		String type = ev.get("type", "");

		if (type == "system" && String(ev.get("subtype", "")) == "init") {
			UtilityFunctions::print("[claude] session ", ev.get("session_id", ""), ", MCP servers: ", JSON::stringify(ev.get("mcp_servers", Array())));
			// Always: which Claude Code and model ran, and whether the MCP server connected.
			wordspace::devlog::always("claude_init", { { "session_id", to_std(String(ev.get("session_id", ""))) },
															 { "model", to_std(String(ev.get("model", ""))) },
															 { "claude_code_version", to_std(String(ev.get("claude_code_version", ""))) },
															 { "mcp_servers", wordspace::variant_to_json(ev.get("mcp_servers", Array()), 3) } });
		} else if (type == "assistant") {
			Dictionary msg = ev.get("message", Dictionary());
			Array content = msg.get("content", Array());
			for (int i = 0; i < content.size(); i++) {
				Dictionary block = content[i];
				String btype = block.get("type", "");
				if (btype == "text") {
					String text = block.get("text", "");
					if (wordspace::devlog::dev()) {
						UtilityFunctions::print("[claude] ", text);
						wordspace::devlog::event("claude_reply", { { "text", wordspace::devlog::clip(to_std(text), 4000) },
																		 { "turn_s", std::round((uptime - turn_started) * 100) / 100 } });
					}
					demo_log("reply: " + text.replace("\n", " "));
					if (demo_mode) {
						demo_reply_at = uptime;
					}
					show_reply(text);
				} else if (btype == "tool_use") {
					if (wordspace::devlog::dev()) {
						UtilityFunctions::print("[claude] tool ", block.get("name", ""), " ", JSON::stringify(block.get("input", Dictionary())));
						wordspace::devlog::event("claude_tool_call", { { "name", to_std(String(block.get("name", ""))) },
																			 { "input", wordspace::devlog::clip_json(wordspace::variant_to_json(block.get("input", Dictionary()), 6), 3000) },
																			 { "turn_s", std::round((uptime - turn_started) * 100) / 100 } });
					}
					demo_log("tool " + String(block.get("name", "")).replace("mcp__wordspace__", ""));
					turn_tool_calls++;
					turn_last_tool = String(block.get("name", "")).replace("mcp__wordspace__", "").replace("_", " ");
					next_status_refresh = 0.0;
				}
			}
		} else if (type == "result") {
			UtilityFunctions::print("[claude] turn done in ", ev.get("duration_ms", 0), " ms, error: ", ev.get("is_error", false));
			demo_log("turn done");
			{
				json d = { { "duration_ms", (int64_t)ev.get("duration_ms", 0) }, { "duration_api_ms", (int64_t)ev.get("duration_api_ms", 0) },
					{ "num_turns", (int64_t)ev.get("num_turns", 0) }, { "tool_calls", turn_tool_calls }, { "is_error", (bool)ev.get("is_error", false) },
					{ "subtype", to_std(String(ev.get("subtype", ""))) } };
				if (ev.has("usage")) {
					d["usage"] = wordspace::variant_to_json(ev.get("usage", Dictionary()), 2);
				}
				if ((bool)ev.get("is_error", false)) {
					d["result"] = wordspace::devlog::clip(to_std(String(ev.get("result", ""))), 2000);
					wordspace::devlog::always("claude_turn_error", d);
				} else {
					wordspace::devlog::event("claude_turn_done", d);
				}
			}
			clear_ghosts_at = uptime + 1.5;
			behaviors.end_turn();
			tutorial.on_turn_done(ev.get("is_error", false));
			if (lobby_after_turn) {
				lobby_after_turn = false;
				std::string err;
				if (!lobby.choose(wordspace::LobbyChoice::Lobby, String(), err)) {
					set_status(wordspace::to_godot(err));
				}
			}
			turns_pending = std::max(0, turns_pending - 1);
			if (ev.get("is_error", false)) {
				set_status("Something went wrong: " + String(ev.get("result", "")).substr(0, 120));
			} else {
				set_status(turns_pending > 0 ? "Next request..." : String(xr_active ? "Ready. Hold B or Y to talk." : "Ready. Hold Space to talk."));
			}
			turn_started = uptime;
			turn_tool_calls = 0;
			turn_last_tool = "";
			flush_queued_requests();
		}
	}
}

void Wordspace::show_reply(const String &p_text) {
	if (reply_label) {
		reply_label->set_text(p_text);
	}
	// Speak only the start of a long reply (the wrist panel shows all of it), so a
	// chatty answer does not keep talking for half a minute.
	std::vector<std::string> sentences = wordspace::speakable_sentences(to_std(p_text));
	std::string spoken;
	for (size_t i = 0; i < sentences.size() && i < 2; i++) {
		if (i > 0 && spoken.size() + sentences[i].size() > 220) {
			break;
		}
		spoken += (i ? " " : "") + sentences[i];
	}
	if (voice) {
		voice->say(spoken);
	}
}

void Wordspace::update_turn_status() {
	// While Claude works, keep the status moving so a long turn never looks frozen.
	if (turns_pending <= 0 || talking || finish_at >= 0.0 || uptime < next_status_refresh) {
		return;
	}
	next_status_refresh = uptime + 0.5;
	int secs = (int)(uptime - turn_started);
	String line;
	if (turn_tool_calls == 0) {
		line = vformat("Thinking... %d s", secs);
	} else {
		line = vformat("Working: %d step%s, %d s\nlast: %s", turn_tool_calls, turn_tool_calls == 1 ? "" : "s", secs, turn_last_tool);
	}
	if (turns_pending > 1) {
		line += vformat("\n%d more request%s queued", turns_pending - 1, turns_pending == 2 ? "" : "s");
	}
	for (const QueuedRequest &q : queued_requests) {
		line += "\nNext: \"" + q.spoken + "\"";
	}
	set_status("\"" + turn_request + "\"\n" + line);
}

void Wordspace::set_play_mode(bool p_play, const String &p_why) {
	if (behaviors.play_mode == p_play) {
		return;
	}
	behaviors.play_mode = p_play;
	UtilityFunctions::print("[mode] " + String(p_play ? "play" : "edit") + " (" + p_why + ")");
	world_tools.log("mode", { { "mode", p_play ? "play" : "edit" }, { "why", wordspace::to_std(p_why) } });
	String hold = xr_active ? "hold the menu button" : "hold Tab";
	set_status(p_play ? "PLAY MODE\nThe world has every button. " + hold + " to edit."
					  : "EDIT MODE\nTalk with B/Y, grab with grip, move with the sticks" + String(xr_active ? ", click the left stick to fly" : "") + ". " + hold + " to play.");
	if (p_play) {
		set_fly(false, "play mode");
	}
	if (wrist_mode) {
		wrist_mode->set_text(p_play ? "PLAY" : "EDIT");
		wrist_mode->set_modulate(p_play ? Color(1.0, 0.7, 0.25) : Color(0.45, 0.85, 1.0));
	}
}

void Wordspace::set_reduced_motion(bool p_on) {
	wordspace::Locomotion::reduced_motion = p_on;
	Ref<ConfigFile> cfg;
	cfg.instantiate();
	cfg->load("user://settings.cfg");
	cfg->set_value("comfort", "reduced_motion", p_on);
	cfg->save("user://settings.cfg");
	UtilityFunctions::print("[comfort] reduced motion " + String(p_on ? "on" : "off"));
	wordspace::devlog::event("reduced_motion", { { "on", p_on } });
}

void Wordspace::set_fly(bool p_on, const String &p_why) {
	if (p_on && (behaviors.play_mode || lobby.active())) {
		return; // flying is an edit-mode tool
	}
	if (locomotion.flying() == p_on) {
		return;
	}
	locomotion.set_fly(p_on);
	UtilityFunctions::print("[fly] " + String(p_on ? "on" : "off") + " (" + p_why + ")");
	world_tools.log("fly", { { "on", p_on }, { "why", wordspace::to_std(p_why) } });
	wordspace::devlog::event("fly", { { "on", p_on }, { "why", wordspace::to_std(p_why) } });
	if (p_why != "play mode" && p_why != "lobby") {
		set_status(p_on ? "FLYING (no clip)\nPush the left stick to fly where you look. Click it again to land."
						: "Landed. Click the left stick to fly again.");
	}
	if (wrist_mode && !behaviors.play_mode) {
		wrist_mode->set_text(p_on ? "EDIT · FLY" : "EDIT");
	}
	behaviors.rumble("left", 0.4, 0.08);
}

void Wordspace::update_modes(double p_delta) {
	// Hold the menu button (Tab on a PC) for 0.8 s to switch; a short press still goes to the world.
	for (int h = 0; h < 2; h++) {
		bool down = behaviors.input_pressed("menu", h == 0 ? "left" : "right");
		if (!down) {
			menu_hold[h] = 0.0;
			menu_fired[h] = false;
			continue;
		}
		menu_hold[h] += p_delta;
		if (!menu_fired[h] && menu_hold[h] >= 0.8 && !lobby.active()) {
			menu_fired[h] = true;
			menu_fired[1 - h] = true; // flatscreen: both "hands" are the same key
			menu_hold[1 - h] = menu_hold[h];
			set_play_mode(!behaviors.play_mode, "menu held");
			behaviors.rumble(h == 0 ? "left" : "right", 0.6, 0.12);
		}
	}
	if (locomotion.flying() && lobby.active()) {
		set_fly(false, "lobby");
	}
	// Edit mode moves the user with the sticks; play mode leaves them to the world (see the movement prefab).
	if (xr_active && !behaviors.play_mode && !lobby.active()) {
		locomotion.step(behaviors.input_stick("left"), behaviors.input_stick("right"), p_delta);
	} else if (locomotion.ghosting() && (behaviors.play_mode || lobby.active())) {
		locomotion.cancel_ghost();
	}
}

void Wordspace::set_status(const String &p_text) {
	if (status_label) {
		status_label->set_text(p_text);
	}
}

void Wordspace::on_controller_button(const String &p_name, const String &p_hand) {
	world_tools.on_button(p_name, p_hand, true);
	if (behaviors.play_mode) {
		return; // play mode: the world owns every button
	}
	room.on_button(p_name, p_hand, true); // the ruler uses the trigger while it is on
	// Click the left stick to start or stop flying (no clip).
	if (p_name == "primary_click" && p_hand == "left_hand" && !lobby.active()) {
		set_fly(!locomotion.flying(), "left stick click");
	}
	// Push to talk: hold B or Y on either controller.
	if (p_name == "by_button") {
		talk_begin();
	}
}

void Wordspace::on_controller_button_released(const String &p_name, const String &p_hand) {
	world_tools.on_button(p_name, p_hand, false);
	if (p_name == "by_button") {
		talk_end();
	}
}

void Wordspace::_unhandled_input(const Ref<InputEvent> &p_event) {
	if (!xr_active) {
		const InputEventMouseMotion *mm = Object::cast_to<InputEventMouseMotion>(p_event.ptr());
		if (mm && (mm->get_button_mask().has_flag(MOUSE_BUTTON_MASK_RIGHT))) {
			Vector3 rot = camera->get_rotation();
			rot.y -= mm->get_relative().x * 0.004;
			rot.x = Math::clamp(rot.x - mm->get_relative().y * 0.004, -1.5, 1.5);
			camera->set_rotation(rot);
			return;
		}
	}
	const InputEventKey *key = Object::cast_to<InputEventKey>(p_event.ptr());
	// Flatscreen push to talk: hold Space; the crosshair is your pointer.
	if (key && !xr_active && key->is_pressed() && !key->is_echo() && key->get_keycode() == KEY_R) {
		room.mark_from_camera(); // flatscreen ruler: mark where the crosshair hits
		return;
	}
	if (key && !key->is_echo() && key->get_keycode() == KEY_SPACE) {
		if (key->is_pressed() && behaviors.play_mode) {
			set_status("Play mode: hold Tab to go back to edit mode and talk.");
			return;
		}
		if (key->is_pressed()) {
			talk_begin();
		} else {
			talk_end();
		}
	}
}

void Wordspace::send_request(const String &p_text, const Vector3 &p_ray_origin, const Vector3 &p_ray_dir, const String &p_hand) {
	Vector3 up = std::abs(p_ray_dir.normalized().y) > 0.99f ? Vector3(0, 0, 1) : Vector3(0, 1, 0);
	PointingRay ray = cast_ray(p_hand, Transform3D(Basis::looking_at(p_ray_dir.normalized(), up), p_ray_origin));
	json entry = pointing_json(ray);
	entry["word"] = "there";
	send_with_context(p_text, json::array({ entry }));
}

void Wordspace::log_event(const String &p_type, const Dictionary &p_data) {
	world_tools.log(to_std(p_type), wordspace::variant_to_json(p_data, 1));
}

bool Wordspace::handle_cancel(const String &p_text) {
	using wordspace::Cancel;
	const Cancel c = wordspace::cancel_in_speech(to_std(p_text));
	if (c == Cancel::No || (c == Cancel::Alone && lobby.active())) {
		return false; // in the lobby a plain "cancel" goes back a page
	}
	String shown, spoken;
	if (c == Cancel::Drop) {
		shown = "Dropped: \"" + p_text + "\"";
		spoken = "Cancelled.";
	} else if (voice_menu.is_open()) {
		voice_menu.activate("close");
		shown = "Voice menu closed";
	} else if (!queued_requests.empty()) {
		// Said while Claude was busy, so not sent yet: take back the last one.
		shown = "Dropped: \"" + queued_requests.back().spoken + "\"";
		spoken = "Cancelled.";
		queued_requests.pop_back();
	} else if (turns_pending > 0) {
		shown = "Claude is already on it.\nSay \"undo\" when it is done.";
		spoken = "I'm already on it. Say undo when I'm done.";
	} else {
		shown = "Nothing to cancel.\nSay \"undo\" to take back the last change.";
	}
	clear_ghosts();
	set_status(shown);
	next_status_refresh = uptime + 2.5; // readable for a moment while Claude works on something else
	wordspace::devlog::event("cancelled", { { "heard", to_std(p_text) }, { "shown", to_std(shown) } });
	if (voice && !spoken.is_empty()) {
		voice->say(to_std(spoken));
	}
	return true;
}

void Wordspace::send_with_context(const String &p_text, const json &p_pointing, const json &p_hands) {
	if (handle_cancel(p_text)) {
		return;
	}
	// "voice menu" / "choose a voice" opens the voice menu right away, in the lobby too.
	if (wordspace::VoiceMenu::is_menu_request(to_std(p_text))) {
		voice_menu.open();
		return;
	}
	// Foveation on/off by voice, in the lobby too (where Claude is not asked).
	if (int f = parse_foveation_speech(to_std(p_text)); f >= 0) {
		using G = wordspace::Graphics;
		G::Foveation got = graphics.set_foveation(f == 0 ? G::FOVEATION_OFF : f == 2 ? G::FOVEATION_FIXED : G::FOVEATION_EYE, "asked by voice");
		wordspace::devlog::event("foveation_by_voice", { { "heard", to_std(p_text) }, { "mode", G::foveation_name(got) } });
		String msg = got == G::FOVEATION_OFF ? String("Foveated rendering is off.") : vformat("Foveated rendering is on (%s).", G::foveation_name(got));
		set_status(msg);
		if (voice) {
			voice->say(to_std(msg));
		}
		return;
	}
	{
		String t = p_text.to_lower();
		if (t.contains("play mode") || t.contains("test mode")) {
			set_play_mode(true, "asked by voice");
			return;
		}
	}
	// "reduced motion on/off" in a world (the lobby handles it itself, on its Settings page).
	if (!lobby.active()) {
		std::string t = " " + to_std(p_text.to_lower().replace(",", " ").replace(".", " ").replace("!", " ")) + " ";
		for (const char *name : { "reduced motion", "reduce motion", "reduced movement", "comfort mode", "ghost mode" }) {
			if (t.find(name) == std::string::npos || p_text.split(" ", false).size() > 7) {
				continue;
			}
			auto has = [&](const char *x) { return t.find(std::string(" ") + x + " ") != std::string::npos; };
			bool on = has("off") || has("disable") || has("stop") || has("no") ? false : has("on") || has("enable") || has("start") || has("use") ? true : !wordspace::Locomotion::reduced_motion;
			set_reduced_motion(on);
			String msg = on ? "Reduced motion is on: the stick moves a ghost of you, and you jump there when you let go." : "Reduced motion is off: the stick moves you smoothly.";
			set_status(msg);
			if (voice) {
				voice->say(to_std(on ? String("Reduced motion is on.") : String("Reduced motion is off.")));
			}
			return;
		}
	}
	// "no clip", "fly mode", "stop flying": handled here, not by Claude.
	if (!lobby.active() && !behaviors.play_mode) {
		if (int f = wordspace::Locomotion::parse_fly_speech(to_std(p_text)); f >= 0) {
			set_fly(f == 2 ? !locomotion.flying() : f == 1, "asked by voice");
			return;
		}
	}
	// "continue", "new world", ... in the lobby, and "lobby" / "main menu" in a world, are handled here, not by Claude.
	if (lobby.handle_speech(p_text)) {
		return;
	}
	tutorial.on_request(p_text, p_pointing, p_hands);
	Transform3D head = camera->get_global_transform();
	json context = {
		{ "pointing", p_pointing },
		{ "head", { { "position", vec_json(head.origin) }, { "forward", vec_json(-head.basis.get_column(2)) } } },
	};
	if (!p_hands.empty()) {
		context["hands"] = p_hands;
	}
	json measurements = room.take_unseen();
	if (!measurements.empty()) {
		context["measurements"] = measurements; // taken with the ruler since the last message
	}
	if (room.passthrough_on()) {
		context["passthrough"] = true;
	}
	if (tutorial.active()) {
		context["tutorial"] = tutorial.context();
	}
	std::string notes = world_tools.take_unseen_notes();
	if (!notes.empty()) {
		context["world_notes"] = notes; // your notes on the world that was just loaded (world_notes tool)
	}
	json behavior_events = behaviors.take_unseen_events();
	if (!behavior_events.empty()) {
		context["behavior_events"] = behavior_events;
	}
	std::string text = to_std(p_text) + "\n\n<context>" + context.dump() + "</context>";
	{
		json said = json::array();
		for (const json &p : p_pointing) {
			json e = { { "word", p.value("word", std::string()) } };
			if (p.contains("hit") && p["hit"].is_object()) {
				e["object"] = p["hit"].value("object_id", std::string());
				e["point"] = p["hit"].value("point", json());
			}
			said.push_back(e);
		}
		world_tools.log("speech", { { "text", to_std(p_text) }, { "pointing", said } });
	}
	if (turns_pending > 0) {
		// Claude is still working. Hold this until the turn ends, then send everything
		// said meanwhile as ONE message, in order, so requests are not answered out of
		// order or one at a time while the user has already moved on.
		queued_requests.push_back({ p_text, text });
		String list;
		for (const QueuedRequest &q : queued_requests) {
			list += "\n- \"" + q.spoken + "\"";
		}
		set_status("\"" + turn_request + "\"\nStill working. Next:" + list);
		return;
	}
	dispatch_turn(p_text, text);
}

void Wordspace::dispatch_turn(const String &p_spoken, const std::string &p_message) {
	behaviors.begin_turn(p_spoken);
	if (wordspace::devlog::dev()) {
		UtilityFunctions::print("[wordspace] -> claude: ", to_godot(p_message));
		size_t ctx = p_message.find("\n\n<context>");
		wordspace::devlog::event("claude_request", { { "spoken", to_std(p_spoken) },
														  { "context", wordspace::devlog::clip(ctx == std::string::npos ? std::string() : p_message.substr(ctx + 2), 6000) },
														  { "queued_while_busy", turns_pending > 0 } });
	}
	if (!claude->send_user_text(p_message)) {
		set_status("Claude Code is not running");
		return;
	}
	turn_started = uptime;
	turn_tool_calls = 0;
	turn_last_tool = "";
	turn_request = p_spoken;
	turns_pending++;
	set_status("\"" + p_spoken + "\"\nThinking...");
	next_status_refresh = uptime + 1.0;
}

void Wordspace::flush_queued_requests() {
	if (queued_requests.empty() || turns_pending > 0) {
		return;
	}
	if (queued_requests.size() == 1) {
		QueuedRequest q = queued_requests.front();
		queued_requests.clear();
		dispatch_turn(q.spoken, q.message);
		return;
	}
	std::string message = "While you were working, the user said these, in order. Treat them together: a later one can "
						  "correct or replace an earlier one, so do what the user wants now, not each one separately.\n";
	String spoken;
	for (size_t i = 0; i < queued_requests.size(); i++) {
		message += "\n" + std::to_string(i + 1) + ". " + queued_requests[i].message + "\n";
		spoken += (i ? " / " : "") + queued_requests[i].spoken;
	}
	queued_requests.clear();
	dispatch_turn(spoken, message);
}

void Wordspace::setup_tts(const PackedStringArray &p_args) {
	// Two piper voices, both small enough to run on the Steam Frame's CPU.
	// "Good voice": a high-quality model (--good-voice=, default en_US-ryan-high).
	// "Performance voice": a medium model (--voice=, default en_US-libritts_r-medium).
	// Good is used with Forward+ graphics (a PC), performance on the Mobile renderer.
	// --voice-quality=good|performance forces one, --mute turns speech off.
	String home = OS::get_singleton()->get_environment("HOME");
	voice_dir = home + "/.local/share/wordspace-piper";
	String good_name = "en_US-ryan-high", perf_name = "en_US-libritts_r-medium";
	{
		// The choice from the voice menu, if any (flags below still win).
		Ref<ConfigFile> cfg;
		cfg.instantiate();
		if (cfg->load("user://settings.cfg") == OK) {
			good_name = cfg->get_value("voice", "good", good_name);
			perf_name = cfg->get_value("voice", "performance", perf_name);
			voice_pace = cfg->get_value("voice", "length_scale", voice_pace);
		}
	}
	String quality;
	bool mute = false;
	for (const String &a : p_args) {
		if (a == "--mute") {
			mute = true;
			muted = true; // still resolve the voices, so the voice menu shows their roles
		} else if (a.begins_with("--piper=")) {
			piper_program = a.substr(8);
		} else if (a.begins_with("--voice=")) {
			perf_name = a.substr(8);
		} else if (a.begins_with("--good-voice=")) {
			good_name = a.substr(13);
		} else if (a.begins_with("--voice-quality=")) {
			quality = a.substr(16);
		}
	}
	if (piper_program.is_empty()) {
		// Prefer the copy in our own folder; Steam launches often have a minimal PATH.
		piper_program = FileAccess::file_exists(voice_dir + "/venv/bin/piper") ? voice_dir + String("/venv/bin/piper") : String("piper");
	}
	good_model = voice_path(good_name);
	perf_model = voice_path(perf_name);
	if (mute) {
		return;
	}
	bool good = quality.is_empty() ? graphics.is_forward_plus() : quality == "good";
	set_voice_quality(good);
}

String Wordspace::voice_path(const String &p_name) const {
	// A name (looked up in the voice folder, then res://models) or a path to an .onnx.
	if (p_name.ends_with(".onnx")) {
		return p_name;
	}
	String path = voice_dir + String("/") + p_name + String(".onnx");
	if (!FileAccess::file_exists(path)) {
		String local = ProjectSettings::get_singleton()->globalize_path("res://models/" + p_name + ".onnx");
		if (FileAccess::file_exists(local)) {
			return local;
		}
	}
	return path;
}

bool Wordspace::set_voice_quality(bool p_good) {
	// Try the asked-for voice first, then the other one, then the old default.
	std::vector<std::pair<String, bool>> tries = { { p_good ? good_model : perf_model, p_good }, { p_good ? perf_model : good_model, !p_good },
		{ voice_path("en_US-lessac-medium"), false } };
	std::string error;
	for (const auto &t : tries) {
		auto v = std::make_unique<wordspace::PiperVoice>();
		v->length_scale = voice_pace;
		if (v->start(to_std(piper_program), to_std(t.first), error)) {
			return use_voice(std::move(v), t.second);
		}
		UtilityFunctions::print("[tts] " + to_godot(error));
	}
	UtilityFunctions::print("[tts] spoken replies are off (see README)");
	return false;
}

bool Wordspace::use_voice(std::unique_ptr<wordspace::Voice> p_voice, bool p_good) {
	if (voice) {
		voice->stop();
	}
	voice = std::move(p_voice);
	voice_is_good = p_good;
	if (voice_player) {
		voice_player->queue_free();
		voice_player = nullptr;
	}
	Ref<AudioStreamGenerator> gen;
	gen.instantiate();
	gen->set_mix_rate(voice->sample_rate());
	gen->set_buffer_length(0.5);
	voice_player = memnew(AudioStreamPlayer);
	voice_player->set_name("Voice");
	voice_player->set_stream(gen);
	add_child(voice_player);
	voice_player->play();
	voice_playback = voice_player->get_stream_playback();
	UtilityFunctions::print(vformat("[tts] %s voice: %s at %d Hz", p_good ? "good" : "performance", to_godot(voice->describe()), voice->sample_rate()));
	return true;
}

json Wordspace::list_voices() const {
	json out = json::array();
	PackedStringArray files = DirAccess::get_files_at(voice_dir);
	for (const String &f : files) {
		if (f.ends_with(".onnx")) {
			String full = voice_dir + String("/") + f;
			json v = { { "voice", to_std(f.get_basename()) }, { "current", full == (voice_is_good ? good_model : perf_model) } };
			String about = wordspace::VoiceMenu::describe(f.get_basename());
			if (!about.is_empty()) {
				v["sounds_like"] = to_std(about);
			}
			out.push_back(v);
		}
	}
	return out;
}

bool Wordspace::choose_voice(const String &p_model) {
	good_model = p_model;
	perf_model = p_model;
	save_voice_settings();
	bool ok = (!voice && muted) || set_voice_quality(voice_is_good); // --mute: remember it, stay silent
	lobby.refresh(); // the Settings page's Voice card names the voice
	return ok;
}

void Wordspace::preview_voice(const String &p_model) {
	if (voice) {
		voice->interrupt(); // don't talk over the sample
	}
	if (preview) {
		preview->stop();
	}
	auto v = std::make_unique<wordspace::PiperVoice>();
	std::string error;
	v->length_scale = voice_pace;
	if (!v->start(to_std(piper_program), to_std(p_model), error)) {
		set_status("Can't play that voice: " + to_godot(error));
		return;
	}
	if (!preview_player) {
		preview_player = memnew(AudioStreamPlayer);
		preview_player->set_name("VoicePreview");
		add_child(preview_player);
	}
	Ref<AudioStreamGenerator> gen;
	gen.instantiate();
	gen->set_mix_rate(v->sample_rate());
	gen->set_buffer_length(0.5);
	preview_player->stop();
	preview_player->set_stream(gen);
	preview_player->play();
	preview_playback = preview_player->get_stream_playback();
	v->say("Hi! I put a blue sofa where you pointed. Want a lamp next to it?");
	preview = std::move(v);
}

void Wordspace::save_voice_settings() {
	Ref<ConfigFile> cfg;
	cfg.instantiate();
	cfg->load("user://settings.cfg");
	cfg->set_value("voice", "good", good_model.get_file().get_basename());
	cfg->set_value("voice", "performance", perf_model.get_file().get_basename());
	cfg->save("user://settings.cfg");
}

void Wordspace::update_tts() {
	if (preview && preview_playback.is_valid()) {
		int space = preview_playback->get_frames_available();
		size_t n = space > 0 ? preview->take(voice_buf, (size_t)space) : 0;
		if (n > 0) {
			PackedVector2Array frames;
			frames.resize((int64_t)n);
			Vector2 *w = frames.ptrw();
			for (size_t i = 0; i < n; i++) {
				w[i] = Vector2(voice_buf[i], voice_buf[i]);
			}
			preview_playback->push_buffer(frames);
		}
	}
	if (voice_playback.is_null()) {
		return;
	}
	int space = voice_playback->get_frames_available();
	if (space <= 0) {
		return;
	}
	size_t n = voice ? voice->take(voice_buf, (size_t)space) : 0;
	if (n == 0) {
		if (voice_speaking && uptime - voice_last_audio > 0.5) {
			voice_speaking = false;
			UtilityFunctions::print(vformat("[tts] done speaking, %.1f s of audio", voice_samples / (double)voice->sample_rate()));
		}
		return;
	}
	if (!voice_speaking) {
		voice_speaking = true;
		voice_samples = 0;
		UtilityFunctions::print("[tts] speaking");
	}
	voice_samples += n;
	voice_last_audio = uptime;
	PackedVector2Array frames;
	frames.resize((int64_t)n);
	Vector2 *w = frames.ptrw();
	for (size_t i = 0; i < n; i++) {
		w[i] = Vector2(voice_buf[i], voice_buf[i]);
	}
	voice_playback->push_buffer(frames);
}

json Wordspace::device_report() {
	wordspace::DeviceInfoInputs in;
	in.xr_active = xr_active;
	in.viewport = get_viewport();
	in.controller_models = render_model_managers;
	in.graphics = graphics.status();
	return wordspace::device_info(in);
}

namespace {
// The runtime's controller models (glTF) come with glossy, sometimes metallic
// materials that look far too shiny under our sky reflections. Give every surface a
// matte copy of its material once; meshes are marked so each is done only once,
// and models that load later are picked up on the next pass.
void make_controller_matte(Node *p_node) {
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		Ref<Mesh> mesh = mi->get_mesh();
		if (mesh.is_valid() && !mi->has_meta("wordspace_matte")) {
			mi->set_meta("wordspace_matte", true);
			for (int s = 0; s < mesh->get_surface_count(); s++) {
				Ref<BaseMaterial3D> src = mi->get_active_material(s);
				if (src.is_null()) {
					continue;
				}
				Ref<BaseMaterial3D> m = src->duplicate();
				m->set_roughness(std::max(m->get_roughness(), 0.85f));
				m->set_metallic(std::min(m->get_metallic(), 0.1f));
				m->set_specular(std::min(m->get_specular(), 0.25f));
				m->set_feature(BaseMaterial3D::FEATURE_CLEARCOAT, false);
				m->set_texture(BaseMaterial3D::TEXTURE_ROUGHNESS, Ref<Texture2D>());
				m->set_texture(BaseMaterial3D::TEXTURE_METALLIC, Ref<Texture2D>());
				mi->set_surface_override_material(s, m);
			}
		}
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		make_controller_matte(p_node->get_child(i));
	}
}
} // namespace

void Wordspace::update_controller_models() {
	// Dev mode: once the runtime has had time to hand over controller models, log what the
	// hardware is (tools/frame_logs.sh shows it), so threads don't have to guess part names.
	if (!device_logged && uptime > 10.0 && wordspace::devlog::dev()) {
		device_logged = true;
		wordspace::devlog::event("device", device_report());
	}
	// Once the runtime hands us its real controller models (XR_EXT_render_model, the
	// actual Steam Frame controllers), hide the stand-ins. Log what happened, once.
	if (!xr_active) {
		return;
	}
	if (!render_model_logged && uptime > 5.0) {
		render_model_logged = true;
		bool active = false;
		if (Engine::get_singleton()->has_singleton("OpenXRRenderModelExtension")) {
			active = Engine::get_singleton()->get_singleton("OpenXRRenderModelExtension")->call("is_active");
		}
		UtilityFunctions::print(active ? "[controllers] runtime render models are available (XR_EXT_render_model)"
										: "[controllers] the runtime offers no render models (XR_EXT_render_model); using stand-ins");
	}
	for (size_t i = 0; i < render_model_managers.size() && i < fallback_controller_meshes.size(); i++) {
		int n = render_model_managers[i]->get_child_count();
		bool real = n > 0;
		if (real == fallback_controller_meshes[i]->is_visible()) {
			fallback_controller_meshes[i]->set_visible(!real);
			if (real) {
				Node *m = render_model_managers[i]->get_child(0);
				String path = m->has_method("get_top_level_path") ? String(m->call("get_top_level_path")) : String();
				UtilityFunctions::print(vformat("[controllers] %s: showing the runtime's controller model (%s, %d node%s)",
						i == 0 ? "left" : "right", path, n, n == 1 ? "" : "s"));
			}
		}
	}
	if (uptime >= controller_matte_timer) {
		controller_matte_timer = uptime + 1.0;
		for (Node3D *m : render_model_managers) {
			make_controller_matte(m);
		}
	}
}

json Wordspace::tool_definitions() const {
	json tools = json::array({
			{ { "name", "spawn_cube" },
					{ "description", "Create a cube in the world. Returns its id." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "position", schema_vec3("Centre of the cube in world space, metres.") },
																	 { "size", { { "type", "number" }, { "description", "Edge length in metres. Default 0.3." } } },
																	 { "color", { { "type", "string" }, { "description", "Colour name or #rrggbb. Default red." } } } } },
											 { "required", json::array({ "position" }) } } } },
			{ { "name", "move_object" },
					{ "description", "Move an object so its centre is at a new position." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "id", { { "type", "string" } } }, { "position", schema_vec3("New centre, metres.") } } },
											 { "required", json::array({ "id", "position" }) } } } },
			{ { "name", "delete_object" },
					{ "description", "Remove an object from the world." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "id", { { "type", "string" } } } } },
											 { "required", json::array({ "id" }) } } } },
			{ { "name", "list_objects" },
					{ "description", "List every object you created, with id, position, size and colour." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "set_graphics_quality" },
					{ "description", "Set the rendering quality. 'max' (on a PC): global illumination, reflections, volumetric fog, soft 8k shadows, MSAA 4x. "
									 "'balanced': ambient occlusion, glow, soft shadows. 'performance': the lightest. Use when the user asks for "
									 "e.g. \"max graphics\" or \"performance mode\", or when get_performance shows the frame rate below target. "
									 "Optional foveation (headset only, off by default because on the Steam Frame it currently costs more GPU time than it saves): 'eye' renders where the user looks at full detail "
									 "and the periphery lighter (falls back to 'fixed' without eye tracking), 'fixed' keeps a wide sharp centre, "
									 "'off' renders everything at full detail. Turn it off at once if the user says the view looks warped, wobbly or dizzying, or the edges look blurry." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "level", { { "type", "string" }, { "enum", { "max", "balanced", "performance" } } } },
													 { "foveation", { { "type", "string" }, { "enum", { "eye", "fixed", "off" } } } } } } } } },
			{ { "name", "set_voice_quality" },
					{ "description", "Switch between the 'good' voice (a high-quality voice) and the 'performance' voice (lighter), "
									 "e.g. when the user says \"good voice\" or \"performance voice\"." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "quality", { { "type", "string" }, { "enum", { "good", "performance" } } } } } },
											 { "required", json::array({ "quality" }) } } } },
			{ { "name", "set_mode" },
					{ "description", "Switch the user between edit mode (building: talking, grabbing, moving with the sticks) and play mode "
									 "(trying the world: every controller button goes to behaviors; no talking until they hold the menu "
									 "button for a second to come back). Switch to play when the user wants to try or play what you built." },
					{ "inputSchema", { { "type", "object" }, { "properties", { { "mode", { { "type", "string" }, { "enum", json::array({ "edit", "play" }) } } } } }, { "required", json::array({ "mode" }) } } } },
			{ { "name", "set_fly_mode" },
					{ "description", "Turn no-clip flying on or off for the user (edit mode only). While flying, the left stick moves them "
									 "where their head looks, up and down included, straight through anything. Turning it off lands them "
									 "at the height they took off from. They can also click the left stick, or say \"no clip\" / \"stop flying\"." },
					{ "inputSchema", { { "type", "object" }, { "properties", { { "on", { { "type", "boolean" } } } } }, { "required", json::array({ "on" }) } } } },
			{ { "name", "go_to_lobby" },
					{ "description", "Take the user back to the lobby (the start screen) once this turn ends. The world is saved first." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "move_user" },
					{ "description", "Teleport the user: put their feet at position (metres, Y up), optionally turned to look at face_toward. "
									 "Use it for \"take me there\" (the pointing hit point) or \"bring me to the table\"." },
					{ "inputSchema", { { "type", "object" }, { "properties", { { "position", { { "type", "array" }, { "items", { { "type", "number" } } } } }, { "face_toward", { { "type", "array" }, { "items", { { "type", "number" } } } } } } }, { "required", json::array({ "position" }) } } } },
			{ { "name", "open_voice_menu" },
					{ "description", "Show the voice menu in front of the user, where they can hear every installed voice and pick the one you speak with." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "list_voices" },
					{ "description", "List the installed voices. set_voice makes one the voice for the current quality (good or performance)." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "set_voice" },
					{ "description", "Change the voice your replies are spoken in (it replaces the voice for every quality and is remembered), e.g. when the user names one or asks for e.g. a British woman. Use list_voices first. If the user just finds your voice annoying, open_voice_menu so they can listen and pick." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "voice", { { "type", "string" }, { "description", "Voice name from list_voices, e.g. en_US-ryan-high." } } } } },
											 { "required", json::array({ "voice" }) } } } },
			{ { "name", "get_performance" },
					{ "description", "Quick look: frame rate, target refresh rate, renderer, GPU, graphics quality and the last 5 s of frame times. "
									 "For lag, use profile_performance." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "get_user_pose" },
					{ "description", "Where the user's head and hands are right now." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
	});
	for (const json &t : behaviors.tool_definitions()) {
		tools.push_back(t);
	}
	for (const json &d : wordspace::WorldTools::definitions()) {
		tools.push_back(d);
	}
	for (const json &d : wordspace::RoomTools::definitions()) {
		tools.push_back(d);
	}
	for (const json &d : wordspace::PerfMonitor::definitions()) {
		tools.push_back(d);
	}
	return tools;
}

Node3D *Wordspace::find_object(const String &p_id) const {
	return Object::cast_to<Node3D>(objects_root->get_node_or_null(NodePath(p_id)));
}

json Wordspace::describe_object(Node3D *p_obj) const {
	if (!p_obj->has_meta("size")) {
		// Made with create_node or import_model rather than spawn_cube.
		return { { "id", to_std(String(p_obj->get_name())) }, { "type", to_std(p_obj->get_class()) },
			{ "position", vec_json(p_obj->get_global_position()) } };
	}
	return {
		{ "id", to_std(String(p_obj->get_name())) },
		{ "type", "cube" },
		{ "position", vec_json(p_obj->get_global_position()) },
		{ "size", (double)p_obj->get_meta("size", 0.3) },
		{ "color", to_std(String(p_obj->get_meta("color", ""))) },
	};
}

ToolResult Wordspace::handle_tool(const std::string &p_name, const json &p_args) {
	if (test_tools && p_name == "dev_device_info") {
		return { device_report(), false };
	}
	if (wordspace::RoomTools::handles(p_name)) {
		return room.call(p_name, p_args);
	}
	if (p_name == "spawn_cube") {
		Vector3 pos;
		if (!json_vec(p_args.value("position", json()), pos)) {
			return { "position must be [x, y, z]", true };
		}
		double size = p_args.value("size", 0.3);
		if (size <= 0.0 || size > 20.0) {
			return { "size must be between 0 and 20 metres", true };
		}
		String color_name = to_godot(p_args.value("color", std::string("#e04040")));
		Color color = Color::from_string(color_name, Color::named(color_name, Color(0.88, 0.25, 0.25)));

		StaticBody3D *body = memnew(StaticBody3D);
		String id = vformat("cube_%d", next_object_id++);
		body->set_name(id);
		MeshInstance3D *mi = memnew(MeshInstance3D);
		Ref<BoxMesh> mesh;
		mesh.instantiate();
		mesh->set_size(Vector3(size, size, size));
		mi->set_mesh(mesh);
		Ref<StandardMaterial3D> mat;
		mat.instantiate();
		mat->set_albedo(color);
		mi->set_material_override(mat);
		body->add_child(mi);
		CollisionShape3D *cs = memnew(CollisionShape3D);
		Ref<BoxShape3D> shape;
		shape.instantiate();
		shape->set_size(Vector3(size, size, size));
		cs->set_shape(shape);
		body->add_child(cs);
		body->set_meta("size", size);
		body->set_meta("color", "#" + color.to_html(false));
		objects_root->add_child(body);
		body->set_global_position(pos);
		return { describe_object(body), false };
	}
	if (p_name == "move_object") {
		Node3D *obj = find_object(to_godot(p_args.value("id", std::string())));
		Vector3 pos;
		if (!obj) {
			return { "no object with that id", true };
		}
		if (!json_vec(p_args.value("position", json()), pos)) {
			return { "position must be [x, y, z]", true };
		}
		obj->set_global_position(pos);
		return { describe_object(obj), false };
	}
	if (p_name == "delete_object") {
		Node3D *obj = find_object(to_godot(p_args.value("id", std::string())));
		if (!obj) {
			return { "no object with that id", true };
		}
		objects_root->remove_child(obj);
		obj->queue_free();
		return { "deleted", false };
	}
	if (p_name == "list_objects") {
		json out = json::array();
		for (int i = 0; i < objects_root->get_child_count(); i++) {
			Node3D *obj = Object::cast_to<Node3D>(objects_root->get_child(i));
			if (obj) {
				out.push_back(describe_object(obj));
			}
		}
		return { out, false };
	}
	if (p_name == "set_graphics_quality") {
		std::string level = p_args.value("level", std::string());
		std::string fov = p_args.value("foveation", std::string());
		wordspace::Graphics::Foveation f;
		if (!fov.empty()) {
			if (!wordspace::Graphics::parse_foveation(fov, f)) {
				return { "foveation must be eye, fixed or off", true };
			}
			graphics.set_foveation(f, "set_graphics_quality");
		}
		if (level.empty() && !fov.empty()) {
			return { graphics.status(), false };
		}
		wordspace::Graphics::Level l;
		if (!wordspace::Graphics::parse(level, l)) {
			return { "level must be max, balanced or performance", true };
		}
		graphics.apply(l, "set_graphics_quality");
		// The good voice runs on the GPU too: performance mode frees it, max brings it back.
		if (l == wordspace::Graphics::PERFORMANCE && voice_is_good) {
			set_voice_quality(false);
		} else if (l == wordspace::Graphics::MAX && voice && !voice_is_good) {
			set_voice_quality(true);
		}
		return { graphics.status(), false };
	}
	if (p_name == "set_mode") {
		std::string m = p_args.value("mode", std::string());
		if (m != "edit" && m != "play") {
			return { { { "error", "mode is \"edit\" or \"play\"" } }, true };
		}
		set_play_mode(m == "play", "set_mode");
		return { { { "mode", m }, { "note", m == "play" ? "The user can't talk to you until they hold the menu button to come back to edit mode." : "" } }, false };
	}
	if (p_name == "set_fly_mode") {
		if (!p_args.contains("on") || !p_args["on"].is_boolean()) {
			return { { { "error", "on is true or false" } }, true };
		}
		bool on = p_args["on"].get<bool>();
		if (on && behaviors.play_mode) {
			return { { { "error", "flying is for edit mode; switch to edit mode first" } }, true };
		}
		set_fly(on, "set_fly_mode");
		return { { { "flying", locomotion.flying() } }, false };
	}
	if (p_name == "go_to_lobby") {
		lobby_after_turn = true;
		return { { { "ok", true }, { "note", "Leaving for the lobby when this turn ends; the world is saved." } }, false };
	}
	if (p_name == "move_user") {
		auto vec = [](const json &a, Vector3 &r) {
			if (!a.is_array() || a.size() != 3) return false;
			r = Vector3(a[0].get<double>(), a[1].get<double>(), a[2].get<double>());
			return true;
		};
		Vector3 pos, face;
		if (!p_args.contains("position") || !vec(p_args["position"], pos)) {
			return { { { "error", "position is [x, y, z]" } }, true };
		}
		bool has_face = p_args.contains("face_toward") && vec(p_args["face_toward"], face);
		if (xr_active) {
			wordspace::Locomotion::teleport(pos, has_face ? &face : nullptr);
		} else {
			camera->set_global_position(pos + Vector3(0, 1.6, 0));
			if (has_face && (face - pos).length() > 0.01) {
				camera->look_at(Vector3(face.x, pos.y + 1.6, face.z), Vector3(0, 1, 0));
			}
		}
		return { { { "feet", vec_json(pos) } }, false };
	}
	if (p_name == "open_voice_menu") {
		voice_menu.open();
		return { { { "opened", true } }, false };
	}
	if (p_name == "list_voices") {
		return { { { "voices", list_voices() }, { "folder", to_std(voice_dir) } }, false };
	}
	if (p_name == "set_voice") {
		std::string v = p_args.value("voice", std::string());
		if (v.empty() || v.find('/') != std::string::npos) {
			return { { { "error", "give a voice name" }, { "voices", list_voices() } }, true };
		}
		String path = voice_path(to_godot(v));
		if (!FileAccess::file_exists(path)) {
			return { { { "error", "no such voice" }, { "voices", list_voices() } }, true };
		}
		// The voice replaces both roles, so a quality switch never brings the old one back.
		if (!choose_voice(path)) {
			return { { { "error", "could not use that voice" }, { "voices", list_voices() } }, true };
		}
		return { { { "voice", v }, { "quality", voice_is_good ? "good" : "performance" } }, false };
	}
	if (p_name == "set_voice_quality") {
		bool good = p_args.value("quality", std::string()) == "good";
		set_voice_quality(good);
		json r = { { "quality", voice_is_good ? "good" : "performance" } };
		if (good && !voice_is_good) {
			r["note"] = "the good voice is not installed, so the performance voice is used";
		}
		return { r, false };
	}
	if (p_name == "get_performance") {
		json r = graphics.status();
		r["last_5_seconds"] = perf.summary(5.0);
		return { r, false };
	}
	if (p_name == "get_user_pose") {
		auto pose = [](Node3D *n) {
			Transform3D t = n->get_global_transform();
			return json{ { "position", vec_json(t.origin) }, { "forward", vec_json(-t.basis.get_column(2)) } };
		};
		return { { { "head", pose(camera) }, { "left_hand", pose(left_hand) }, { "right_hand", pose(right_hand) } }, false };
	}
	if (wordspace::WorldTools::handles(p_name)) {
		return world_tools.call(p_name, p_args);
	}
	if (wordspace::PerfMonitor::handles(p_name)) {
		return perf.call(p_name, p_args);
	}
	if (test_tools && p_name == "test_lobby") {
		return lobby.test_tool(p_args);
	}
	if (test_tools && p_name == "test_voice_menu") {
		// The voice menu without a headset: optional "press" (a card id), then its state.
		if (p_args.contains("press")) {
			voice_menu.activate(to_godot(p_args["press"].get<std::string>()));
		}
		json cards = json::array();
		for (const auto &c : voice_menu.card_list().cards) {
			cards.push_back({ { "id", to_std(c->id) }, { "title", to_std(c->title->get_text()) },
					{ "subtitle", to_std(c->subtitle->get_text()) }, { "enabled", c->enabled } });
		}
		return { { { "open", voice_menu.is_open() }, { "cards", cards }, { "good", to_std(good_model.get_file()) },
						 { "performance", to_std(perf_model.get_file()) } },
			false };
	}
	if (test_tools && p_name == "test_tutorial") {
		return tutorial.test_tool(p_args);
	}
	if (test_tools && p_name == "test_look") {
		// Flatscreen tests: put the head (the crosshair) at position, looking at target.
		auto v = [](const json &j, Vector3 d) {
			return j.is_array() && j.size() == 3 ? Vector3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>()) : d;
		};
		Vector3 pos = v(p_args.value("position", json()), camera->get_global_position());
		Vector3 target = v(p_args.value("target", json()), pos + Vector3(0, 0, -1));
		camera->look_at_from_position(pos, target, Vector3(0, 1, 0));
		return { { { "position", vec_json(camera->get_global_position()) }, { "forward", vec_json(-camera->get_global_basis().get_column(2)) } }, false };
	}
	if (test_tools && p_name == "test_say") {
		// A finished push-to-talk request without a microphone, and what became of it.
		send_with_context(to_godot(p_args.value("text", std::string())), json::array());
		json queued = json::array();
		for (const QueuedRequest &q : queued_requests) {
			queued.push_back(to_std(q.spoken));
		}
		return { { { "status", to_std(status_label ? status_label->get_text() : String()) }, { "turns_pending", turns_pending }, { "queued", queued } }, false };
	}
	if (test_tools && p_name == "test_fly") {
		// Drives fly mode without a headset: optional "say" (a spoken command), "fly" (bool),
		// then "move" [x, y] on the left stick for "seconds" (60 steps a second).
		json out = json::object();
		if (p_args.contains("say")) {
			std::string said = p_args["say"].get<std::string>();
			out["parsed"] = wordspace::Locomotion::parse_fly_speech(said);
			send_with_context(String::utf8(said.c_str()), json::array());
		}
		if (p_args.contains("reduced")) {
			set_reduced_motion(p_args["reduced"].get<bool>());
		}
		if (p_args.contains("fly")) {
			set_fly(p_args["fly"].get<bool>(), "test_fly");
		}
		if (p_args.contains("arc_from")) {
			// The teleport prefab's arc from a point and direction: where it lands.
			auto v3 = [](const json &j) { return Vector3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>()); };
			std::vector<Vector3> pts;
			Vector3 land;
			bool ok = wordspace::Locomotion::teleport_arc(get_world_3d().ptr(), v3(p_args["arc_from"]), v3(p_args["arc_dir"]), pts, land);
			out["arc_ok"] = ok;
			out["arc_land"] = vec_json(land);
			out["arc_points"] = (int)pts.size();
		}
		if (p_args.contains("move")) {
			const json &m = p_args["move"];
			Vector2 mv(m[0].get<double>(), m[1].get<double>());
			int steps = (int)std::lround(p_args.value("seconds", 1.0) * 60.0);
			for (int i = 0; i < steps; i++) {
				locomotion.step(mv, Vector2(), 1.0 / 60.0);
			}
			out["ghosting"] = locomotion.ghosting();
			out["ghost_offset"] = vec_json(locomotion.ghost_offset());
			if (p_args.value("release", false)) {
				locomotion.step(Vector2(), Vector2(), 1.0 / 60.0); // let go of the stick
			}
		}
		out["reduced_motion"] = wordspace::Locomotion::reduced_motion;
		out["flying"] = locomotion.flying();
		out["origin"] = vec_json(origin->get_global_position());
		out["head"] = vec_json(camera->get_global_position());
		return { out, false };
	}
	return { "unknown tool: " + p_name, true };
}

} // namespace godot
