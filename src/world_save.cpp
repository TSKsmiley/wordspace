// Saving and loading whole worlds.
//
// A save is a folder <saves>/<slug>/ holding:
//   objects.scn     everything under Objects (meshes, models, materials, shaders embedded),
//                   with Behavior nodes taken out
//   scenery.scn     the sky, sun, floor and anything else made at the top level
//   behaviors.json  [{object_id, script, params, enabled}] to re-attach through the
//                   behavior host's checked path
//   behaviors/*.gd  copies of the behavior scripts
//   meta.json       {name, saved_at, objects, behaviors, world_name}
//   CLAUDE.md       Claude's notes on this world (world_notes), when it wrote any
// "_autosave" is written every 30 s when something changed and on exit, and is
// loaded on the next launch.
#include "world_tools.h"

#include "json_util.h"

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>

#include <godot_cpp/classes/scene_tree.hpp>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

const char *AUTOSAVE = "_autosave";
const char *SCENERY_META = "wordspace_scenery";
const char *NOTES_FILE = "CLAUDE.md"; // Claude's notes on the world (world_notes)

ToolResult fail(const std::string &m) {
	return { m, true };
}

std::string slugify(const std::string &p_name) {
	std::string out;
	for (char c : p_name) {
		unsigned char u = (unsigned char)c;
		if (std::isalnum(u)) {
			out += (char)std::tolower(u);
		} else if ((c == ' ' || c == '-' || c == '_' || c == '.') && !out.empty() && out.back() != '-') {
			out += '-';
		}
	}
	while (!out.empty() && out.back() == '-') {
		out.pop_back();
	}
	return out.substr(0, 60);
}

std::string special_name(const std::string &slug) {
	if (slug == AUTOSAVE) return "last session";
	if (slug == "_before-load") return "before load";
	if (slug == "_before-new") return "before new";
	return slug;
}

void rm_rf(const String &p_dir) {
	if (!DirAccess::dir_exists_absolute(p_dir)) {
		return;
	}
	for (const String &d : DirAccess::get_directories_at(p_dir)) {
		rm_rf(p_dir.path_join(d));
	}
	for (const String &f : DirAccess::get_files_at(p_dir)) {
		DirAccess::remove_absolute(p_dir.path_join(f));
	}
	DirAccess::remove_absolute(p_dir);
}

bool write_text(const String &p_path, const std::string &p_text) {
	Ref<FileAccess> f = FileAccess::open(p_path, FileAccess::WRITE);
	if (f.is_null()) {
		return false;
	}
	f->store_string(to_godot(p_text));
	f->close();
	return true;
}

json read_json(const String &p_path) {
	if (!FileAccess::file_exists(p_path)) {
		return json();
	}
	return json::parse(to_std(FileAccess::get_file_as_string(p_path)), nullptr, false);
}

void own_all(Node *n, Node *owner) {
	for (int i = 0; i < n->get_child_count(); i++) {
		Node *c = n->get_child(i);
		c->set_owner(owner);
		own_all(c, owner);
	}
}

// Takes Behavior nodes (and what they spawned under themselves) out of a copy.
void strip_behaviors(Node *n) {
	for (int i = n->get_child_count() - 1; i >= 0; i--) {
		Node *c = n->get_child(i);
		if (c->is_class("Behavior")) {
			n->remove_child(c);
			memdelete(c);
		} else {
			strip_behaviors(c);
		}
	}
}

// Packs copies of p_nodes under one holder and saves them as a scene.
bool pack_nodes(const std::vector<Node *> &p_nodes, const String &p_path, std::string &r_error) {
	Node3D *holder = memnew(Node3D);
	holder->set_name("Saved");
	for (Node *n : p_nodes) {
		Node *dup = n->duplicate();
		if (!dup) {
			continue;
		}
		strip_behaviors(dup);
		holder->add_child(dup);
	}
	own_all(holder, holder);
	Ref<PackedScene> ps;
	ps.instantiate();
	Error e = ps->pack(holder);
	if (e == OK) {
		e = ResourceSaver::get_singleton()->save(ps, p_path, ResourceSaver::FLAG_COMPRESS);
	}
	memdelete(holder);
	if (e != OK) {
		r_error = "could not write " + to_std(p_path.get_file()) + " (error " + std::to_string((int)e) + ")";
		return false;
	}
	return true;
}

// Loads a scene saved by pack_nodes and moves its top-level nodes under p_parent.
int unpack_nodes(const String &p_path, Node *p_parent, bool p_mark_scenery, std::string &r_error) {
	if (!FileAccess::file_exists(p_path)) {
		return 0;
	}
	Ref<PackedScene> ps = ResourceLoader::get_singleton()->load(p_path, "PackedScene", ResourceLoader::CACHE_MODE_IGNORE);
	if (ps.is_null()) {
		r_error = "could not read " + to_std(p_path.get_file());
		return -1;
	}
	Node *holder = ps->instantiate();
	if (!holder) {
		r_error = "could not build " + to_std(p_path.get_file());
		return -1;
	}
	int count = 0;
	while (holder->get_child_count() > 0) {
		Node *c = holder->get_child(0);
		holder->remove_child(c);
		c->set_owner(nullptr);
		own_all(c, c);
		if (p_mark_scenery) {
			c->set_meta(SCENERY_META, true);
		}
		p_parent->add_child(c, true);
		count++;
	}
	memdelete(holder);
	return count;
}

void free_children(Node *n) {
	if (!n) {
		return;
	}
	for (int i = n->get_child_count() - 1; i >= 0; i--) {
		Node *c = n->get_child(i);
		n->remove_child(c);
		c->queue_free();
	}
}

// SIGTERM/SIGINT (the system or a remote tool stopping the app) become a normal quit,
// so the world is saved on the way out.
std::atomic<bool> quit_requested{ false };
void on_quit_signal(int) {
	quit_requested.store(true);
}

} // namespace

void tidy_names(Node *n); // world_tools.cpp

// A copy that shares no resources with the original, so later in-place edits
// (floor colour, sky colours) don't reach it.
static Node *deep_copy(Node *n) {
	Node *c = n->duplicate();
	std::vector<Node *> stack = { c };
	while (!stack.empty()) {
		Node *x = stack.back();
		stack.pop_back();
		TypedArray<Dictionary> plist = x->get_property_list();
		for (int i = 0; i < plist.size(); i++) {
			Dictionary d = plist[i];
			if ((int)d["type"] != Variant::OBJECT || !((int)d["usage"] & PROPERTY_USAGE_STORAGE) || String(d["name"]) == "script") {
				continue;
			}
			Ref<Resource> r = x->get(d["name"]);
			if (r.is_valid()) {
				x->set(d["name"], r->duplicate(true));
			}
		}
		for (int i = 0; i < x->get_child_count(); i++) {
			stack.push_back(x->get_child(i));
		}
	}
	return c;
}

// ---------------------------------------------------------------- setup

void WorldTools::setup(const Setup &p_setup) {
	s = p_setup;
	if (!s.root) {
		return;
	}
	// The starting sky, sun and floor are part of the world: saved, replaced on load,
	// and copied now so new_world can bring them back.
	for (int i = 0; i < s.root->get_child_count(); i++) {
		Node *c = s.root->get_child(i);
		if (Object::cast_to<WorldEnvironment>(c) || Object::cast_to<DirectionalLight3D>(c) || String(c->get_name()) == "floor") {
			c->set_meta(SCENERY_META, true);
			if (String(c->get_name()).begins_with("@")) {
				c->set_name(c->get_class()); // readable path, e.g. "DirectionalLight3D"
			}
			blank_scenery.push_back(deep_copy(c));
		}
	}
	blend_floor_into_sky();
	std::signal(SIGTERM, on_quit_signal);
	std::signal(SIGINT, on_quit_signal);
	if (!s.saves_dir.is_empty()) {
		DirAccess::make_dir_recursive_absolute(s.saves_dir);
		restore_pending = s.restore_last && FileAccess::file_exists(s.saves_dir.path_join(AUTOSAVE).path_join("meta.json"));
	}
	tidy_names(s.root); // names change once on the first tool call otherwise
	saved_signature = world_signature(); // the starting world counts as saved
}

WorldTools::~WorldTools() {
	for (Node *n : blank_scenery) {
		if (n) {
			memdelete(n);
		}
	}
	blank_scenery.clear();
}

std::vector<Node *> WorldTools::scenery_nodes() const {
	std::vector<Node *> out;
	for (int i = 0; s.root && i < s.root->get_child_count(); i++) {
		Node *c = s.root->get_child(i);
		if (c->has_meta(SCENERY_META)) {
			out.push_back(c);
		}
	}
	return out;
}

Node *WorldTools::world_behaviors() const {
	return s.root ? s.root->get_node_or_null(NodePath("WorldBehaviors")) : nullptr;
}

json WorldTools::collect_behaviors() const {
	json out = json::array();
	std::vector<std::pair<Node *, bool>> stack;
	if (s.objects) stack.push_back({ s.objects, false });
	if (Node *wb = world_behaviors()) stack.push_back({ wb, true });
	while (!stack.empty()) {
		auto [n, is_world] = stack.back();
		stack.pop_back();
		for (int i = 0; i < n->get_child_count(); i++) {
			Node *c = n->get_child(i);
			if (c->is_class("Behavior")) {
				std::string target = is_world ? "world" : to_std(object_id_for(c->get_parent()));
				out.push_back({ { "object_id", target }, { "script", to_std(String(c->get("script_path"))) },
						{ "params", variant_to_json(c->get("params"), 8, 10000) }, { "enabled", (bool)c->get("enabled") } });
			} else {
				stack.push_back({ c, is_world });
			}
		}
	}
	return out;
}

uint64_t WorldTools::world_signature() const {
	// Cheap fingerprint of the world: names, classes and local transforms.
	uint64_t h = 1469598103934665603ull;
	auto mix = [&](uint64_t v) {
		h ^= v;
		h *= 1099511628211ull;
	};
	std::vector<Node *> stack = scenery_nodes();
	if (s.objects) stack.push_back(s.objects);
	if (Node *wb = world_behaviors()) stack.push_back(wb);
	while (!stack.empty()) {
		Node *n = stack.back();
		stack.pop_back();
		mix(String(n->get_name()).hash());
		mix(n->get_class().hash());
		if (Node3D *n3 = Object::cast_to<Node3D>(n)) {
			Transform3D t = n3->get_transform();
			for (int i = 0; i < 3; i++) {
				mix((uint64_t)(int64_t)std::llround(t.origin[i] * 1000.0));
				Vector3 col = t.basis.get_column(i);
				for (int k = 0; k < 3; k++) {
					mix((uint64_t)(int64_t)std::llround(col[k] * 1000.0));
				}
			}
		}
		for (int i = 0; i < n->get_child_count(); i++) {
			stack.push_back(n->get_child(i));
		}
	}
	for (unsigned char c : notes) {
		mix(c);
	}
	mix(change_count);
	return h;
}

// ---------------------------------------------------------------- write / read

bool WorldTools::write_save(const std::string &p_slug, const std::string &p_display, json &r_info, std::string &r_error) {
	if (s.saves_dir.is_empty()) {
		r_error = "saving is not set up";
		return false;
	}
	String final_dir = s.saves_dir.path_join(to_godot(p_slug));
	String tmp = s.saves_dir.path_join(".tmp-" + to_godot(p_slug));
	rm_rf(tmp);
	DirAccess::make_dir_recursive_absolute(tmp.path_join("behaviors"));

	std::vector<Node *> objects;
	for (int i = 0; s.objects && i < s.objects->get_child_count(); i++) {
		objects.push_back(s.objects->get_child(i));
	}
	if (!pack_nodes(objects, tmp.path_join("objects.scn"), r_error) || !pack_nodes(scenery_nodes(), tmp.path_join("scenery.scn"), r_error)) {
		rm_rf(tmp);
		return false;
	}
	json behaviors = collect_behaviors();
	String scripts = s.world_dir.path_join("behaviors");
	if (DirAccess::dir_exists_absolute(scripts)) {
		for (const String &f : DirAccess::get_files_at(scripts)) {
			if (f.ends_with(".gd")) {
				DirAccess::copy_absolute(scripts.path_join(f), tmp.path_join("behaviors").path_join(f));
			}
		}
	}
	json meta = { { "name", p_display }, { "saved_at", to_std(Time::get_singleton()->get_datetime_string_from_system(false, true)) },
		{ "objects", objects.size() }, { "behaviors", behaviors.size() }, { "world_name", current_world }, { "version", 1 } };
	if (!write_text(tmp.path_join("behaviors.json"), behaviors.dump(1)) || !write_text(tmp.path_join("meta.json"), meta.dump(1)) ||
			(!notes.empty() && !write_text(tmp.path_join(NOTES_FILE), notes))) {
		rm_rf(tmp);
		r_error = "could not write the save files";
		return false;
	}
	rm_rf(final_dir);
	if (DirAccess::rename_absolute(tmp, final_dir) != OK) {
		r_error = "could not move the save into place";
		return false;
	}
	r_info = meta;
	return true;
}

bool WorldTools::read_save(const std::string &p_slug, json &r_info, std::string &r_error) {
	String dir = s.saves_dir.path_join(to_godot(p_slug));
	json meta = read_json(dir.path_join("meta.json"));
	if (!meta.is_object()) {
		r_error = "no saved world \"" + p_slug + "\"";
		return false;
	}
	bool has_scenery = FileAccess::file_exists(dir.path_join("scenery.scn"));
	clear_world(has_scenery);
	int n_objects = unpack_nodes(dir.path_join("objects.scn"), s.objects, false, r_error);
	if (n_objects < 0) {
		return false;
	}
	if (has_scenery) {
		Node *loaded = memnew(Node);
		if (unpack_nodes(dir.path_join("scenery.scn"), loaded, true, r_error) < 0) {
			memdelete(loaded);
			return false;
		}
		merge_scenery(loaded);
		memdelete(loaded);
		blend_floor_into_sky(); // saves from before the floor fade get it too
	}
	// Scripts back into the working folder, then behaviors re-attached through the checked path.
	String saved_scripts = dir.path_join("behaviors");
	String scripts = s.world_dir.path_join("behaviors");
	if (DirAccess::dir_exists_absolute(saved_scripts)) {
		DirAccess::make_dir_recursive_absolute(scripts);
		for (const String &f : DirAccess::get_files_at(saved_scripts)) {
			DirAccess::copy_absolute(saved_scripts.path_join(f), scripts.path_join(f));
		}
	}
	json errors = json::array();
	int attached = 0;
	json behaviors = read_json(dir.path_join("behaviors.json"));
	if (behaviors.is_array()) {
		for (const json &b : behaviors) {
			if (!b.is_object() || !s.run_tool) {
				continue;
			}
			json args = { { "object_id", b.value("object_id", std::string()) }, { "script", b.value("script", std::string()) } };
			if (b.contains("params") && b["params"].is_object()) {
				args["params"] = b["params"];
			}
			ToolResult r = s.run_tool("attach_behavior", args);
			if (r.is_error) {
				errors.push_back({ { "script", args["script"] }, { "object_id", args["object_id"] },
						{ "error", r.value.is_string() ? r.value.get<std::string>() : r.value.dump() } });
			} else {
				attached++;
			}
		}
	}
	notes = FileAccess::file_exists(dir.path_join(NOTES_FILE)) ? to_std(FileAccess::get_file_as_string(dir.path_join(NOTES_FILE))) : std::string();
	notes_unseen = !notes.empty();
	r_info = meta;
	r_info["objects"] = n_objects;
	if (!notes.empty()) {
		r_info["world_notes"] = notes;
	}
	r_info["behaviors_attached"] = attached;
	if (!errors.empty()) {
		r_info["behavior_errors"] = errors;
	}
	return true;
}

void WorldTools::clear_world(bool p_scenery) {
	free_children(s.objects);
	free_children(world_behaviors());
	if (p_scenery) {
		// The sky and sun stay (other code holds pointers to them); loads copy into them.
		for (Node *n : scenery_nodes()) {
			if (n->is_class("WorldEnvironment") || n == scenery_node("DirectionalLight3D", "Sun")) {
				continue;
			}
			s.root->remove_child(n);
			n->queue_free();
		}
	}
}

std::string WorldTools::find_save(const std::string &p_name, std::string &r_error) const {
	std::string want = slugify(p_name);
	std::vector<std::pair<std::string, std::string>> all; // slug, display
	for (const String &d : DirAccess::get_directories_at(s.saves_dir)) {
		std::string slug = to_std(d);
		json meta = read_json(s.saves_dir.path_join(d).path_join("meta.json"));
		if (!meta.is_object() || slug.rfind(".tmp-", 0) == 0) {
			continue;
		}
		std::string display = slug[0] == '_' ? special_name(slug) : meta.value("name", slug);
		if (slug == want || slugify(display) == want) {
			return slug;
		}
		all.push_back({ slug, display });
	}
	std::vector<std::string> close;
	for (auto &[slug, display] : all) {
		std::string ds = slugify(display);
		if (!want.empty() && (ds.find(want) != std::string::npos || want.find(ds) != std::string::npos)) {
			close.push_back(slug);
		}
	}
	if (close.size() == 1) {
		return close[0];
	}
	std::string names;
	for (auto &[slug, display] : all) {
		names += (names.empty() ? "" : ", ") + display;
	}
	r_error = (close.size() > 1 ? "more than one saved world matches \"" : "no saved world called \"") + p_name + "\". Saved: " + (names.empty() ? "none" : names);
	return "";
}

void WorldTools::merge_scenery(Node *p_loaded) {
	// Saved sky and sun go into the live ones; everything else is moved in as it is.
	Node *live_env = scenery_node("WorldEnvironment", nullptr);
	Node *live_sun = scenery_node("DirectionalLight3D", "Sun");
	bool env_used = false, sun_used = false;
	while (p_loaded->get_child_count() > 0) {
		Node *c = p_loaded->get_child(0);
		p_loaded->remove_child(c);
		if (live_env && !env_used && c->is_class("WorldEnvironment")) {
			copy_scenery_into(c, live_env);
			env_used = true;
			memdelete(c);
		} else if (live_sun && !sun_used && c->is_class("DirectionalLight3D") && String(c->get_name()) == String(live_sun->get_name())) {
			copy_scenery_into(c, live_sun);
			sun_used = true;
			memdelete(c);
		} else {
			c->set_meta(SCENERY_META, true);
			s.root->add_child(c, true);
		}
	}
}

// ---------------------------------------------------------------- tools

ToolResult WorldTools::save_world(const json &a) {
	std::string name = a.value("name", json()).is_string() ? a["name"].get<std::string>() : std::string();
	if (name.empty()) {
		name = current_world;
	}
	if (name.empty()) {
		return fail("this world has no name yet; ask the user what to call it");
	}
	std::string slug = slugify(name);
	if (slug.empty()) {
		return fail("use a name with letters or digits");
	}
	json info;
	std::string e;
	current_world = name;
	if (!write_save(slug, name, info, e)) {
		return fail(e);
	}
	saved_signature = world_signature();
	log("world_saved", { { "name", name } });
	info["saved"] = true;
	return { info, false };
}

ToolResult WorldTools::load_world(const json &a) {
	std::string e;
	std::string slug = find_save(a.value("name", std::string()), e);
	if (slug.empty()) {
		return fail(e);
	}
	json keep;
	if (slug != "_before-load" && s.objects && s.objects->get_child_count() > 0) {
		std::string ignored;
		write_save("_before-load", "before load", keep, ignored);
	}
	json info;
	if (!read_save(slug, info, e)) {
		return fail(e);
	}
	current_world = slug[0] == '_' ? info.value("world_name", std::string()) : info.value("name", slug);
	saved_signature = world_signature();
	log("world_loaded", { { "name", current_world } });
	info["loaded"] = current_world.empty() ? special_name(slug) : current_world;
	return { info, false };
}

void WorldTools::start_new_world(const std::string &p_name) {
	clear_world(true);
	Node *fresh = memnew(Node);
	for (Node *b : blank_scenery) {
		Node *c = deep_copy(b);
		c->set_meta(SCENERY_META, true);
		fresh->add_child(c, true);
	}
	merge_scenery(fresh);
	memdelete(fresh);
	blend_floor_into_sky();
	notes.clear();
	notes_unseen = false;
	current_world = p_name;
	restore_pending = false;
	saved_signature = world_signature();
	log("world_new", { { "name", p_name } });
}

ToolResult WorldTools::new_world(const json &a) {
	if (s.objects && s.objects->get_child_count() > 0) {
		json keep;
		std::string ignored;
		write_save("_before-new", "before new", keep, ignored);
	}
	start_new_world(a.value("name", json()).is_string() ? a["name"].get<std::string>() : std::string());
	return { { { "new_world", true }, { "kept_previous_as", "before new" } }, false };
}

bool WorldTools::has_autosave() const {
	return !s.saves_dir.is_empty() && FileAccess::file_exists(s.saves_dir.path_join(AUTOSAVE).path_join("meta.json"));
}

json WorldTools::autosave_info() const {
	if (!has_autosave()) {
		return nullptr;
	}
	json meta = read_json(s.saves_dir.path_join(AUTOSAVE).path_join("meta.json"));
	if (!meta.is_object()) {
		return nullptr;
	}
	return { { "world_name", meta.value("world_name", std::string()) }, { "saved_at", meta.value("saved_at", std::string()) },
		{ "objects", meta.value("objects", 0) } };
}

bool WorldTools::load_autosave(std::string &r_error) {
	json info;
	if (!read_save(AUTOSAVE, info, r_error)) {
		return false;
	}
	current_world = info.value("world_name", std::string());
	restore_pending = false;
	saved_signature = world_signature();
	log("world_restored", { { "name", current_world } });
	return true;
}

ToolResult WorldTools::list_worlds(const json &) {
	json worlds = json::array();
	for (const String &d : DirAccess::get_directories_at(s.saves_dir)) {
		std::string slug = to_std(d);
		json meta = read_json(s.saves_dir.path_join(d).path_join("meta.json"));
		if (!meta.is_object() || slug.rfind(".tmp-", 0) == 0) {
			continue;
		}
		worlds.push_back({ { "name", slug[0] == '_' ? special_name(slug) : meta.value("name", slug) },
				{ "saved_at", meta.value("saved_at", std::string()) }, { "objects", meta.value("objects", 0) },
				{ "automatic", slug[0] == '_' } });
	}
	std::sort(worlds.begin(), worlds.end(), [](const json &x, const json &y) { return x["saved_at"].get<std::string>() > y["saved_at"].get<std::string>(); });
	return { { { "current_world", current_world.empty() ? json(nullptr) : json(current_world) }, { "worlds", worlds } }, false };
}

// ---------------------------------------------------------------- autosave

void WorldTools::autosave_tick(double p_delta) {
	if (quit_requested.exchange(false) && s.root && s.root->get_tree()) {
		UtilityFunctions::print("[wordspace] Asked to stop: saving and quitting");
		s.root->get_tree()->quit();
		return;
	}
	if (s.saves_dir.is_empty()) {
		return;
	}
	if (restore_pending) {
		// First frame: bring back the last session.
		restore_pending = false;
		json info;
		std::string e;
		if (read_save(AUTOSAVE, info, e)) {
			current_world = info.value("world_name", std::string());
			UtilityFunctions::print(vformat("[wordspace] Restored the last session (%d objects)", (int)info.value("objects", 0)));
			log("world_restored", { { "name", current_world } });
		} else {
			UtilityFunctions::push_warning("[wordspace] Could not restore the last session: " + to_godot(e));
		}
		saved_signature = world_signature();
		return;
	}
	autosave_timer += p_delta;
	if (autosave_timer < 30.0 || !saving_enabled) {
		return;
	}
	autosave_timer = 0.0;
	uint64_t sig = world_signature();
	if (sig == saved_signature) {
		return;
	}
	json info;
	std::string e;
	if (write_save(AUTOSAVE, "last session", info, e)) {
		saved_signature = sig;
	} else {
		UtilityFunctions::push_warning("[wordspace] Autosave failed: " + to_godot(e));
	}
}

bool WorldTools::save_autosave_now(std::string &r_error) {
	if (s.saves_dir.is_empty() || restore_pending || !saving_enabled || world_signature() == saved_signature) {
		return true; // nothing to save
	}
	json info;
	if (!write_save(AUTOSAVE, "last session", info, r_error)) {
		return false;
	}
	saved_signature = world_signature();
	autosave_timer = 0.0;
	return true;
}

void WorldTools::on_exit() {
	if (s.saves_dir.is_empty() || restore_pending || exited || !saving_enabled) {
		return; // never overwrite the last session with a world that wasn't restored yet
	}
	if (world_signature() == saved_signature) {
		return; // nothing changed since the last save or load (e.g. started --fresh and quit)
	}
	exited = true;
	json info;
	std::string e;
	if (write_save(AUTOSAVE, "last session", info, e)) {
		UtilityFunctions::print(vformat("[wordspace] Saved the world for next time (%d objects)", (int)info.value("objects", 0)));
	} else {
		UtilityFunctions::print("[wordspace] Saving on exit failed: " + to_godot(e));
	}
}

// ---------------------------------------------------------------- world notes

std::string WorldTools::take_unseen_notes() {
	if (!notes_unseen) {
		return std::string();
	}
	notes_unseen = false;
	return notes;
}

ToolResult WorldTools::world_notes(const json &a) {
	static const size_t MAX_NOTES = 8000;
	notes_unseen = false;
	if (!a.contains("text") || !a["text"].is_string()) {
		return { { { "world", current_world }, { "notes", notes } }, false };
	}
	std::string text = a["text"].get<std::string>();
	std::string mode = a.value("mode", std::string("append"));
	if (mode != "append" && mode != "replace") {
		return { "mode is \"append\" or \"replace\"", true };
	}
	std::string next = mode == "replace" ? text : (notes.empty() ? text : (notes.back() == '\n' ? notes : notes + "\n") + text);
	if (next.size() > MAX_NOTES) {
		return { "notes would be " + std::to_string(next.size()) + " characters; keep them under " + std::to_string(MAX_NOTES) +
						 ": replace them with a shorter summary",
			true };
	}
	notes = next;
	return { { { "saved_with_world", true }, { "characters", notes.size() }, { "notes", notes } }, false };
}

} // namespace wordspace

namespace wordspace {

bool WorldTools::is_read_only_tool(const std::string &p_name) {
	static const char *names[] = { "get_scene_tree", "inspect", "query_region", "get_class_info", "capture_view", "get_events",
		"search_models", "list_worlds", "list_objects", "list_behaviors", "get_errors", "get_performance", "profile_performance", "get_user_pose",
		"list_prefabs", "check_script", "save_world", "save_prefab", "get_measurements" };
	for (const char *n : names) {
		if (p_name == n) {
			return true;
		}
	}
	return p_name.rfind("test_", 0) == 0;
}

void WorldTools::note_tool_call(const std::string &p_name) {
	if (!is_read_only_tool(p_name)) {
		change_count++;
	}
}

} // namespace wordspace
