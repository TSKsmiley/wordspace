// Prefabs and saved items (part of BehaviorHost): list_prefabs, insert_prefab,
// save_prefab, and the behavior export/restore used for saving.
//
// Saved items live in user://library/, shared by every world:
//   <name>.tscn  the object as a PackedScene, without its Behavior nodes
//   <name>.json  {name, description, kind: "saved", size: [x,y,z],
//                 behaviors: [{node_path, script, params, source, behavior_id, enabled}]}
// Behaviors are kept as source in the json and attached again through the
// checked path on insert, so a saved item works in a world that has never
// seen its scripts.
#include "behavior_host.h"

#include "behavior.h"
#include "prefabs.h"

#include <cctype>
#include <fstream>
#include <functional>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/packed_scene.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/resource_saver.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using nlohmann::json;
using wordspace::ToolResult;

namespace godot {

namespace {

const char *LIBRARY = "user://library";

std::string to_std(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

String to_godot(const std::string &s) {
	return String::utf8(s.c_str(), (int)s.size());
}

json variant_to_json(const Variant &v) {
	json j = json::parse(to_std(JSON::stringify(v)), nullptr, false);
	return j.is_discarded() ? json() : j;
}

Variant json_to_variant(const json &j) {
	return JSON::parse_string(to_godot(j.dump()));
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

json vec_json(const Vector3 &v) {
	return json::array({ v.x, v.y, v.z });
}

bool valid_name(const std::string &n) {
	if (n.empty() || n.size() > 48) {
		return false;
	}
	for (char c : n) {
		if (!(std::isalnum((unsigned char)c) || c == '_' || c == '-')) {
			return false;
		}
	}
	return true;
}

std::string read_text(const String &p_path) {
	return to_std(FileAccess::get_file_as_string(p_path));
}

// World-space bounds of everything visible under a node.
AABB visual_bounds(Node *p_node) {
	AABB box;
	bool any = false;
	std::function<void(Node *)> walk = [&](Node *n) {
		if (VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(n)) {
			AABB b = vi->get_global_transform().xform(vi->get_aabb());
			box = any ? box.merge(b) : b;
			any = true;
		}
		for (int i = 0; i < n->get_child_count(); i++) {
			walk(n->get_child(i));
		}
	};
	walk(p_node);
	return box;
}

} // namespace

// ---------------------------------------------------------------------------
// Behavior export / restore

json BehaviorHost::export_behaviors(Node *p_subtree) {
	json out = json::array();
	if (!p_subtree) {
		return out;
	}
	std::vector<Behavior *> found;
	std::function<void(Node *)> walk = [&](Node *n) {
		if (Behavior *b = Object::cast_to<Behavior>(n)) {
			found.push_back(b);
			return; // what a behavior spawned goes with it
		}
		for (int i = 0; i < n->get_child_count(); i++) {
			walk(n->get_child(i));
		}
	};
	walk(p_subtree);
	for (Behavior *b : found) {
		Node *parent = b->get_parent();
		std::string rel = to_std(b->get_script_path());
		std::string source;
		auto it = compiled.find(rel);
		if (it != compiled.end() && it->second.ok) {
			source = it->second.source;
		} else {
			source = read_text(res_path(rel));
		}
		out.push_back({
				{ "node_path", to_std(String(p_subtree->get_path_to(parent))) },
				{ "script", rel },
				{ "params", variant_to_json(b->get_params()) },
				{ "source", source },
				{ "behavior_id", to_std(b->get_behavior_id()) },
				{ "enabled", b->is_enabled() },
		});
		parent->remove_child(b);
		memdelete(b);
	}
	return out;
}

bool BehaviorHost::restore_behaviors(Node *p_subtree, const json &p_list, std::string &r_error) {
	if (!p_subtree || !p_list.is_array()) {
		r_error = "nothing to restore";
		return false;
	}
	bool all_ok = true;
	for (const json &e : p_list) {
		std::string rel = e.value("script", std::string());
		std::string source = e.value("source", std::string());
		std::string err;
		if (!valid_rel(rel, err)) {
			r_error += rel + ": " + err + "\n";
			all_ok = false;
			continue;
		}
		Node3D *parent = Object::cast_to<Node3D>(p_subtree->get_node_or_null(NodePath(to_godot(e.value("node_path", std::string("."))))));
		if (!parent) {
			r_error += rel + ": its node " + e.value("node_path", std::string()) + " is missing\n";
			all_ok = false;
			continue;
		}
		// Bring the script into this world. A different file of the same name stays; the copy gets a new name.
		if (!source.empty()) {
			String path = res_path(rel);
			if (FileAccess::file_exists(path) && read_text(path) != source) {
				std::string stem = rel.substr(0, rel.size() - 3);
				for (int n = 2; n < 100; n++) {
					std::string alt = stem + "_" + std::to_string(n) + ".gd";
					if (!FileAccess::file_exists(res_path(alt)) || read_text(res_path(alt)) == source) {
						rel = alt;
						break;
					}
				}
			}
			if (!FileAccess::file_exists(res_path(rel))) {
				DirAccess::make_dir_recursive_absolute(to_godot(abs_path(rel)).get_base_dir());
				std::ofstream f(abs_path(rel), std::ios::trunc | std::ios::binary);
				f << source;
			}
		}
		Dictionary params;
		if (e.contains("params") && e["params"].is_object()) {
			params = json_to_variant(e["params"]);
		}
		bool ok = false;
		json res = attach_script(parent, rel, params, ok);
		if (!ok) {
			r_error += rel + ": " + res.dump() + "\n";
			all_ok = false;
		} else if (!e.value("enabled", true)) {
			if (Behavior *b = find_behavior(to_godot(res.value("behavior_id", std::string())))) {
				b->set_enabled(false);
			}
		}
	}
	return all_ok;
}

// ---------------------------------------------------------------------------
// Placement

Transform3D BehaviorHost::placement(const Vector3 &p_position, const Vector3 &p_normal) const {
	Vector3 up = p_normal.length_squared() > 1e-6 ? p_normal.normalized() : Vector3(0, 1, 0);
	// Front (+Z, where labels go) toward the user within the surface plane; on a wall, downwards,
	// so the label sits under the part and reads upright.
	Vector3 to_user = head_transform().origin - p_position;
	Vector3 front = std::abs(up.y) < 0.7 ? Vector3(0, -1, 0) - up * (-up.y) : to_user - up * to_user.dot(up);
	if (front.length_squared() < 1e-6) {
		// Looking straight down at it (or no head): use the head's forward instead.
		Vector3 fwd = -head_transform().basis.get_column(2);
		front = -(fwd - up * fwd.dot(up));
		if (front.length_squared() < 1e-6) {
			front = std::abs(up.z) < 0.9 ? Vector3(0, 0, 1) : Vector3(1, 0, 0);
			front = front - up * front.dot(up);
		}
	}
	front = front.normalized();
	Vector3 right = up.cross(front).normalized();
	return Transform3D(Basis(right, up, front), p_position);
}

String BehaviorHost::unique_object_id(const String &p_base) const {
	String base = p_base.is_empty() ? String("item") : p_base;
	for (int n = 1; n < 10000; n++) {
		String id = base + "_" + String::num_int64(n);
		if (!links.objects_root->has_node(NodePath(id))) {
			return id;
		}
	}
	return base;
}

// ---------------------------------------------------------------------------
// Tools

ToolResult BehaviorHost::tool_list_prefabs(const json &p_args) {
	json built_in = prefab_library::list();
	json saved = json::array();
	PackedStringArray files;
	if (DirAccess::dir_exists_absolute(LIBRARY)) { // nothing saved yet in a fresh data folder
		files = DirAccess::get_files_at(LIBRARY);
	}
	for (const String &f : files) {
		if (!f.ends_with(".json")) {
			continue;
		}
		json meta = json::parse(read_text(String(LIBRARY) + "/" + f), nullptr, false);
		if (meta.is_discarded() || !meta.is_object()) {
			continue;
		}
		json item = { { "name", meta.value("name", to_std(f.get_basename())) },
			{ "description", meta.value("description", std::string()) },
			{ "kind", "saved" } };
		if (meta.contains("size")) {
			item["size"] = meta["size"];
		}
		json scripts = json::array();
		for (const json &b : meta.value("behaviors", json::array())) {
			scripts.push_back(b.value("script", std::string()));
		}
		if (!scripts.empty()) {
			item["behaviors"] = scripts;
		}
		saved.push_back(item);
	}
	return { { { "built_in", built_in }, { "saved", saved } }, false };
}

ToolResult BehaviorHost::tool_insert_prefab(const json &p_args) {
	std::string name = p_args.value("prefab", std::string());
	Vector3 pos;
	if (!json_vec(p_args.value("position", json()), pos)) {
		return { "position must be [x, y, z]", true };
	}
	Vector3 normal(0, 1, 0);
	if (p_args.contains("normal")) {
		json_vec(p_args["normal"], normal);
	}
	json params = p_args.value("params", json::object());
	if (!params.is_object()) {
		params = json::object();
	}
	double size = p_args.value("size", 1.0);
	if (!(size > 0.05 && size < 20.0)) {
		return { "size must be between 0.05 and 20", true };
	}
	String id = to_godot(p_args.value("id", std::string()));
	if (!id.is_empty() && (links.objects_root->has_node(NodePath(id)) || id.contains("/") || id.contains("."))) {
		return { "that id is taken or not a plain name", true };
	}

	Transform3D place = placement(pos, normal);
	json out;

	if (Prefab *p = prefab_library::create(name)) {
		p->set_name(id.is_empty() ? unique_object_id(p->prefab_name()) : id);
		p->set_size(size);
		if (p_args.contains("label") && p_args["label"].is_string()) {
			p->set_label(to_godot(p_args["label"].get<std::string>()));
		}
		if (p_args.contains("color") && p_args["color"].is_string()) {
			String c = to_godot(p_args["color"].get<std::string>());
			p->set_color(Color::from_string(c, Color::named(c, p->get_color())));
		}
		// Prefab settings are plain properties (on, value, target, power_style, ...).
		for (auto it = params.begin(); it != params.end(); ++it) {
			StringName prop = to_godot(it.key());
			bool exists = false;
			for (const Variant &v : p->get_property_list()) {
				Dictionary d = v;
				if (StringName(d["name"]) == prop) {
					exists = true;
					break;
				}
			}
			if (!exists) {
				memdelete(p);
				return { "unknown setting \"" + it.key() + "\" for " + name + " (see list_prefabs)", true };
			}
			p->set(prop, json_to_variant(it.value()));
		}
		links.objects_root->add_child(p);
		p->set_global_transform(place);
		out = { { "id", to_std(String(p->get_name())) }, { "prefab", to_std(p->prefab_name()) }, { "position", vec_json(pos) } };
		for (const json &item : prefab_library::list()) {
			if (item["name"] == p->prefab_name().utf8().get_data()) {
				out["signals"] = item.value("signals", json::array());
			}
		}
		return { out, false };
	}

	// A saved item?
	if (!valid_name(name)) {
		return { "no prefab called \"" + name + "\" (see list_prefabs)", true };
	}
	String scene_path = String(LIBRARY) + "/" + to_godot(name) + ".tscn";
	if (!FileAccess::file_exists(scene_path)) {
		return { "no prefab or saved item called \"" + name + "\" (see list_prefabs)", true };
	}
	json meta = json::parse(read_text(String(LIBRARY) + "/" + to_godot(name) + ".json"), nullptr, false);
	if (meta.is_discarded()) {
		meta = json::object();
	}
	Ref<PackedScene> scene = ResourceLoader::get_singleton()->load(scene_path, "PackedScene", ResourceLoader::CACHE_MODE_IGNORE);
	if (scene.is_null()) {
		return { "could not load " + name + " from the library", true };
	}
	Node3D *root = Object::cast_to<Node3D>(scene->instantiate());
	if (!root) {
		return { "the saved item is not a 3D object", true };
	}
	root->set_name(id.is_empty() ? unique_object_id(to_godot(name)) : id);
	links.objects_root->add_child(root);
	root->set_global_transform(place); // faces the user, like prefabs
	std::string errors;
	if (meta.contains("behaviors") && !restore_behaviors(root, meta["behaviors"], errors)) {
		out["behavior_errors"] = errors;
	}
	out["id"] = to_std(String(root->get_name()));
	out["prefab"] = name;
	out["position"] = vec_json(pos);
	return { out, false };
}

ToolResult BehaviorHost::tool_save_prefab(const json &p_args) {
	std::string name = p_args.value("name", std::string());
	if (!valid_name(name)) {
		return { "name must be 1-48 letters, digits, _ or -", true };
	}
	if (Prefab *tmp = prefab_library::create(name)) { // built-in names are reserved
		memdelete(tmp);
		return { "\"" + name + "\" is a built-in prefab; pick another name", true };
	}
	Node3D *obj = find_object(to_godot(p_args.value("object_id", std::string())));
	if (!obj) {
		return { "no object with that id (see list_objects)", true };
	}
	AABB bounds = visual_bounds(obj);

	Node3D *copy = Object::cast_to<Node3D>(obj->duplicate());
	json behaviors = export_behaviors(copy);
	copy->set_transform(Transform3D(Basis(), Vector3())); // stored upright at the origin, front = +Z
	std::function<void(Node *)> own = [&](Node *n) {
		for (int i = 0; i < n->get_child_count(); i++) {
			Node *c = n->get_child(i);
			c->set_owner(copy);
			own(c);
		}
	};
	own(copy);
	Ref<PackedScene> scene;
	scene.instantiate();
	Error err = scene->pack(copy);
	memdelete(copy);
	if (err != OK) {
		return { "could not pack the object: " + to_std(UtilityFunctions::error_string(err)), true };
	}
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(LIBRARY));
	String base = String(LIBRARY) + "/" + to_godot(name);
	err = ResourceSaver::get_singleton()->save(scene, base + ".tscn");
	if (err != OK) {
		return { "could not save: " + to_std(UtilityFunctions::error_string(err)), true };
	}
	json meta = {
		{ "name", name },
		{ "description", p_args.value("description", std::string()) },
		{ "kind", "saved" },
		{ "size", vec_json(bounds.size) },
		{ "behaviors", behaviors },
		{ "saved_from", to_std(world_res) },
	};
	{
		std::ofstream f(to_std(ProjectSettings::get_singleton()->globalize_path(base + ".json")), std::ios::trunc);
		f << meta.dump(2);
	}
	return { { { "saved", name }, { "behaviors", behaviors.size() }, { "size", vec_json(bounds.size) } }, false };
}

} // namespace godot
