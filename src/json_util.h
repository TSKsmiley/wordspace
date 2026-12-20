// Conversions between Godot Variants and JSON, for the MCP tools.
// Values Claude sends are plain JSON; we convert them to the Variant type the
// target property expects (Vector3 from [x, y, z], Color from "#rrggbb", a
// Resource from {"type": "BoxMesh", ...properties}, and so on).
#pragma once

#include <nlohmann/json.hpp>

#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/string.hpp>
#include <godot_cpp/variant/variant.hpp>

#include <string>

namespace wordspace {

std::string to_std(const godot::String &s);
godot::String to_godot(const std::string &s);

// Variant -> JSON. Resources are described as {"type": class, ...non-default properties}
// down to p_depth levels; nodes as {"node": path}. Long arrays are cut to p_max_items.
nlohmann::json variant_to_json(const godot::Variant &v, int p_depth = 1, int p_max_items = 64);

// Stored properties of any Object as {name: value}. With p_only_changed, only those that
// differ from the class default, which keeps the output short.
nlohmann::json object_properties_json(godot::Object *p_obj, int p_depth = 1, bool p_only_changed = true);

// JSON -> Variant of type p_type (a godot::Variant::Type). p_class_hint names the class
// for OBJECT properties (e.g. "Mesh"), so {"type": ...} resources can be checked against it.
// Returns false and fills r_error when the value doesn't fit.
bool json_to_variant(const nlohmann::json &j, int p_type, const godot::String &p_class_hint,
		godot::Variant &r_out, std::string &r_error);

// Builds a Resource from {"type": "StandardMaterial3D", "albedo_color": "#ff0000", ...}
// or loads one from a "res://" or "user://" path, or a world-folder path such as
// "images/cat.png" or "models/chair.glb" (see set_world_resource_dir). Script resources are refused.
bool json_to_resource(const nlohmann::json &j, const godot::String &p_class_hint,
		godot::Variant &r_out, std::string &r_error);

// Sets properties on any Object from a JSON object of {name: value}. A name can be a
// sub-property path such as "material_override:albedo_color". Stops at the first error.
bool apply_properties(godot::Object *p_obj, const nlohmann::json &p_props, std::string &r_error);

// The world folder as a resource path (e.g. "user://worlds/default"), so resource values can be
// given relative to it ("images/cat.png"). Empty = relative paths are refused.
void set_world_resource_dir(const godot::String &p_dir);
godot::String world_resource_path(const godot::String &p_relative);

// Properties a client may never set through the generic tools.
bool is_forbidden_property(const godot::String &p_name);

} // namespace wordspace
