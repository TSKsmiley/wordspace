#include "json_util.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/resource.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>

using nlohmann::json;
using namespace godot;

namespace wordspace {

std::string to_std(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

String to_godot(const std::string &s) {
	return String::utf8(s.c_str(), (int)s.size());
}

namespace {

double round4(double x) {
	if (!std::isfinite(x)) {
		return 0.0;
	}
	return std::round(x * 10000.0) / 10000.0;
}

json v2(const Vector2 &v) { return json::array({ round4(v.x), round4(v.y) }); }
json v3(const Vector3 &v) { return json::array({ round4(v.x), round4(v.y), round4(v.z) }); }

Vector3 rad_to_deg3(const Vector3 &r) {
	return Vector3(Math::rad_to_deg(r.x), Math::rad_to_deg(r.y), Math::rad_to_deg(r.z));
}

json basis_json(const Basis &b) {
	return { { "euler_degrees", v3(rad_to_deg3(b.get_euler())) }, { "scale", v3(b.get_scale()) } };
}

bool num_array(const json &j, size_t n, double *out) {
	if (!j.is_array() || j.size() != n) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (!j[i].is_number()) {
			return false;
		}
		out[i] = j[i].get<double>();
	}
	return true;
}

bool json_vec3(const json &j, Vector3 &r) {
	double d[3];
	if (j.is_number()) {
		double s = j.get<double>();
		r = Vector3(s, s, s);
		return true;
	}
	if (!num_array(j, 3, d)) {
		return false;
	}
	r = Vector3(d[0], d[1], d[2]);
	return true;
}

bool json_basis(const json &j, Basis &r) {
	Vector3 euler, scale(1, 1, 1);
	if (j.is_array()) {
		if (!json_vec3(j, euler)) {
			return false;
		}
	} else if (j.is_object()) {
		if (j.contains("euler_degrees") && !json_vec3(j["euler_degrees"], euler)) {
			return false;
		}
		if (j.contains("scale") && !json_vec3(j["scale"], scale)) {
			return false;
		}
	} else {
		return false;
	}
	r = Basis::from_euler(Vector3(Math::deg_to_rad(euler.x), Math::deg_to_rad(euler.y), Math::deg_to_rad(euler.z)));
	r.scale(scale);
	return true;
}

bool json_color(const json &j, Color &r) {
	if (j.is_string()) {
		String s = to_godot(j.get<std::string>());
		Color bad(-1, -1, -1, -1);
		Color c = Color::from_string(s, bad);
		if (c == bad) {
			c = Color::named(s.to_upper().replace(" ", "_"), bad);
		}
		if (c == bad) {
			return false;
		}
		r = c;
		return true;
	}
	double d[4] = { 0, 0, 0, 1 };
	if (num_array(j, 3, d) || num_array(j, 4, d)) {
		r = Color(d[0], d[1], d[2], d[3]);
		return true;
	}
	return false;
}

std::string type_name(int t) {
	return to_std(Variant::get_type_name((Variant::Type)t));
}

// Hint class names for an OBJECT property, e.g. "Mesh" or "BaseMaterial3D,ShaderMaterial".
bool class_matches_hint(const String &p_class, const String &p_hint) {
	if (p_hint.is_empty()) {
		return true;
	}
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	PackedStringArray parts = p_hint.split(",");
	for (const String &h : parts) {
		String hs = h.strip_edges();
		if (!db->class_exists(hs) || p_class == hs || db->is_parent_class(p_class, hs)) {
			return true;
		}
	}
	return false;
}

bool build_array_mesh(const json &surfaces, Ref<ArrayMesh> mesh, std::string &r_error) {
	if (!surfaces.is_array()) {
		r_error = "surfaces must be an array";
		return false;
	}
	for (const json &s : surfaces) {
		static const std::pair<const char *, Mesh::PrimitiveType> prims[] = {
			{ "points", Mesh::PRIMITIVE_POINTS }, { "lines", Mesh::PRIMITIVE_LINES },
			{ "line_strip", Mesh::PRIMITIVE_LINE_STRIP }, { "triangles", Mesh::PRIMITIVE_TRIANGLES },
			{ "triangle_strip", Mesh::PRIMITIVE_TRIANGLE_STRIP },
		};
		std::string pname = s.value("primitive", std::string("triangles"));
		Mesh::PrimitiveType prim = Mesh::PRIMITIVE_TRIANGLES;
		bool found = false;
		for (auto &p : prims) {
			if (pname == p.first) {
				prim = p.second;
				found = true;
			}
		}
		if (!found) {
			r_error = "unknown primitive " + pname;
			return false;
		}
		const json verts = s.value("vertices", json::array());
		if (!verts.is_array() || verts.empty() || verts.size() > 200000) {
			r_error = "each surface needs 1 to 200000 vertices as [[x,y,z], ...]";
			return false;
		}
		const json normals = s.value("normals", json());
		const json uvs = s.value("uvs", json());
		const json colors = s.value("colors", json());
		const json indices = s.value("indices", json());
		Ref<SurfaceTool> st;
		st.instantiate();
		st->begin(prim);
		for (size_t i = 0; i < verts.size(); i++) {
			Vector3 v;
			if (normals.is_array() && i < normals.size() && json_vec3(normals[i], v)) {
				st->set_normal(v);
			}
			double uv[2];
			if (uvs.is_array() && i < uvs.size() && num_array(uvs[i], 2, uv)) {
				st->set_uv(Vector2(uv[0], uv[1]));
			}
			Color c;
			if (colors.is_array() && i < colors.size() && json_color(colors[i], c)) {
				st->set_color(c);
			}
			if (!json_vec3(verts[i], v)) {
				r_error = "vertex " + std::to_string(i) + " is not [x, y, z]";
				return false;
			}
			st->add_vertex(v);
		}
		// Front faces are counter-clockwise, as in glTF and OBJ; Godot's are clockwise, so
		// triangles are flipped here.
		std::vector<int32_t> idx;
		if (indices.is_array()) {
			for (const json &ix : indices) {
				if (!ix.is_number_integer() || ix.get<int64_t>() < 0 || ix.get<int64_t>() >= (int64_t)verts.size()) {
					r_error = "index out of range";
					return false;
				}
				idx.push_back((int32_t)ix.get<int64_t>());
			}
		} else if (prim == Mesh::PRIMITIVE_TRIANGLES) {
			for (size_t i = 0; i < verts.size(); i++) {
				idx.push_back((int32_t)i);
			}
		}
		if (prim == Mesh::PRIMITIVE_TRIANGLES) {
			if (idx.size() % 3 != 0) {
				r_error = "triangles need a multiple of 3 indices (or vertices)";
				return false;
			}
			for (size_t i = 0; i + 2 < idx.size(); i += 3) {
				std::swap(idx[i + 1], idx[i + 2]);
			}
		}
		for (int32_t ix : idx) {
			st->add_index(ix);
		}
		if (!normals.is_array() && prim == Mesh::PRIMITIVE_TRIANGLES) {
			st->generate_normals();
		}
		if (s.contains("material")) {
			Variant m;
			if (!json_to_resource(s["material"], "Material", m, r_error)) {
				return false;
			}
			st->set_material(m);
		}
		st->commit(mesh);
	}
	return true;
}

} // namespace

bool is_forbidden_property(const String &p_name) {
	// Scripts go through attach_behavior and its checks, never through generic property setting.
	return p_name == "script" || p_name.begins_with("script:") || p_name.begins_with("script/");
}

json variant_to_json(const Variant &v, int p_depth, int p_max_items) {
	switch (v.get_type()) {
		case Variant::NIL:
			return nullptr;
		case Variant::BOOL:
			return (bool)v;
		case Variant::INT:
			return (int64_t)v;
		case Variant::FLOAT:
			return round4((double)v);
		case Variant::STRING:
		case Variant::STRING_NAME:
		case Variant::NODE_PATH:
			return to_std(String(v));
		case Variant::VECTOR2:
			return v2(v);
		case Variant::VECTOR2I: {
			Vector2i p = v;
			return json::array({ p.x, p.y });
		}
		case Variant::VECTOR3:
			return v3(v);
		case Variant::VECTOR3I: {
			Vector3i p = v;
			return json::array({ p.x, p.y, p.z });
		}
		case Variant::VECTOR4: {
			Vector4 p = v;
			return json::array({ round4(p.x), round4(p.y), round4(p.z), round4(p.w) });
		}
		case Variant::QUATERNION: {
			Quaternion q = v;
			return { { "euler_degrees", v3(rad_to_deg3(q.get_euler())) } };
		}
		case Variant::COLOR: {
			Color c = v;
			return to_std("#" + c.to_html(c.a < 1.0f));
		}
		case Variant::BASIS:
			return basis_json(v);
		case Variant::TRANSFORM3D: {
			Transform3D t = v;
			json j = basis_json(t.basis);
			j["origin"] = v3(t.origin);
			return j;
		}
		case Variant::AABB: {
			AABB a = v;
			return { { "position", v3(a.position) }, { "size", v3(a.size) } };
		}
		case Variant::ARRAY: {
			Array a = v;
			json out = json::array();
			for (int i = 0; i < a.size() && i < p_max_items; i++) {
				out.push_back(variant_to_json(a[i], p_depth - 1, p_max_items));
			}
			if (a.size() > p_max_items) {
				out.push_back("... " + std::to_string(a.size() - p_max_items) + " more");
			}
			return out;
		}
		case Variant::DICTIONARY: {
			Dictionary d = v;
			json out = json::object();
			Array keys = d.keys();
			for (int i = 0; i < keys.size() && i < p_max_items; i++) {
				out[to_std(String(keys[i]))] = variant_to_json(d[keys[i]], p_depth - 1, p_max_items);
			}
			return out;
		}
		case Variant::PACKED_BYTE_ARRAY:
		case Variant::PACKED_INT32_ARRAY:
		case Variant::PACKED_INT64_ARRAY:
		case Variant::PACKED_FLOAT32_ARRAY:
		case Variant::PACKED_FLOAT64_ARRAY:
		case Variant::PACKED_STRING_ARRAY:
		case Variant::PACKED_VECTOR2_ARRAY:
		case Variant::PACKED_VECTOR3_ARRAY:
		case Variant::PACKED_COLOR_ARRAY:
		case Variant::PACKED_VECTOR4_ARRAY: {
			Array a(v);
			if (a.size() > p_max_items) {
				return { { "packed", type_name(v.get_type()) }, { "size", a.size() } };
			}
			return variant_to_json(a, p_depth, p_max_items);
		}
		case Variant::OBJECT: {
			Object *o = v;
			if (!o) {
				return nullptr;
			}
			if (Node *n = Object::cast_to<Node>(o)) {
				return { { "node", to_std(String(n->get_name())) }, { "class", to_std(n->get_class()) } };
			}
			if (Resource *r = Object::cast_to<Resource>(o)) {
				json out = { { "type", to_std(r->get_class()) } };
				String path = r->get_path();
				if (!path.is_empty() && !path.contains("::")) {
					out["path"] = to_std(path);
					return out;
				}
				if (p_depth > 0) {
					json props = object_properties_json(r, p_depth - 1, true);
					out.update(props);
				}
				return out;
			}
			return { { "object", to_std(o->get_class()) } };
		}
		default:
			return to_std(UtilityFunctions::var_to_str(v));
	}
}

json object_properties_json(Object *p_obj, int p_depth, bool p_only_changed) {
	json out = json::object();
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	String cls = p_obj->get_class();
	TypedArray<Dictionary> plist = p_obj->get_property_list();
	for (int i = 0; i < plist.size(); i++) {
		Dictionary p = plist[i];
		int usage = p["usage"];
		if (!(usage & PROPERTY_USAGE_STORAGE) || (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP | PROPERTY_USAGE_INTERNAL))) {
			continue;
		}
		String name = p["name"];
		if (is_forbidden_property(name) || name.begins_with("resource_") || name.begins_with("metadata/")) {
			continue;
		}
		Variant val = p_obj->get(name);
		if (p_only_changed) {
			if (val.get_type() == Variant::NIL) {
				continue;
			}
			Variant def = db->class_get_property_default_value(cls, name);
			if (val == def) {
				continue;
			}
		}
		out[to_std(name)] = variant_to_json(val, p_depth);
	}
	return out;
}

namespace {
std::string world_res_dir; // std::string: a global godot::String can't be built before the engine is up
} // namespace

void set_world_resource_dir(const String &p_dir) {
	world_res_dir = to_std(p_dir);
}

String world_resource_path(const String &p_relative) {
	String p = p_relative.strip_edges().trim_prefix("./");
	if (world_res_dir.empty() || p.is_empty() || p.contains("..") || p.contains(":") || p.begins_with("/") || p.begins_with("~")) {
		return String();
	}
	return to_godot(world_res_dir).path_join(p);
}

bool json_to_resource(const json &j, const String &p_class_hint, Variant &r_out, std::string &r_error) {
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	if (j.is_null()) {
		r_out = Variant();
		return true;
	}
	if (j.is_string()) {
		String path = to_godot(j.get<std::string>());
		if (!path.begins_with("res://") && !path.begins_with("user://")) {
			String rel = world_resource_path(path);
			if (rel.is_empty()) {
				r_error = "a resource is {\"type\": \"ClassName\", ...properties}, a res:// path, or a world-folder path like images/cat.png";
				return false;
			}
			path = rel;
		}
		Ref<Resource> res = ResourceLoader::get_singleton()->load(path);
		if (res.is_null()) {
			r_error = "could not load " + j.get<std::string>();
			return false;
		}
		if (db->is_parent_class(res->get_class(), "Script")) {
			r_error = "scripts go through attach_behavior, not properties";
			return false;
		}
		if (!class_matches_hint(res->get_class(), p_class_hint)) {
			r_error = to_std(res->get_class()) + " does not fit here, expected " + to_std(p_class_hint);
			return false;
		}
		r_out = res;
		return true;
	}
	if (!j.is_object() || !j.contains("type") || !j["type"].is_string()) {
		r_error = "a resource is {\"type\": \"ClassName\", ...properties}";
		return false;
	}
	String type = to_godot(j["type"].get<std::string>());
	if (!db->class_exists(type) || !db->is_parent_class(type, "Resource")) {
		r_error = j["type"].get<std::string>() + " is not a Resource class";
		return false;
	}
	if (type == "Script" || db->is_parent_class(type, "Script")) {
		r_error = "scripts go through attach_behavior, not properties";
		return false;
	}
	if (!db->can_instantiate(type)) {
		r_error = j["type"].get<std::string>() + " is abstract; use a concrete subclass (get_class_info lists them)";
		return false;
	}
	if (!class_matches_hint(type, p_class_hint)) {
		r_error = j["type"].get<std::string>() + " does not fit here, expected " + to_std(p_class_hint);
		return false;
	}
	Variant made = db->instantiate(type);
	Object *obj = made;
	if (!obj) {
		r_error = "could not create " + j["type"].get<std::string>();
		return false;
	}
	json props = j;
	props.erase("type");
	if (props.contains("surfaces")) {
		Ref<ArrayMesh> am = Object::cast_to<ArrayMesh>(obj);
		if (am.is_null()) {
			r_error = "surfaces only works on ArrayMesh";
			return false;
		}
		if (!build_array_mesh(props["surfaces"], am, r_error)) {
			return false;
		}
		props.erase("surfaces");
	}
	if (!apply_properties(obj, props, r_error)) {
		r_error = j["type"].get<std::string>() + ": " + r_error;
		return false;
	}
	r_out = made;
	return true;
}

bool json_to_variant(const json &j, int p_type, const String &p_class_hint, Variant &r_out, std::string &r_error) {
	auto bad = [&](const char *want) {
		r_error = std::string("expected ") + want + ", got " + j.dump();
		if (r_error.size() > 200) {
			r_error = r_error.substr(0, 200) + "...";
		}
		return false;
	};
	double d[4];
	switch ((Variant::Type)p_type) {
		case Variant::NIL:
			// Unknown target type: take the value as it is.
			if (j.is_null()) {
				r_out = Variant();
			} else if (j.is_boolean()) {
				r_out = j.get<bool>();
			} else if (j.is_number_integer()) {
				r_out = j.get<int64_t>();
			} else if (j.is_number()) {
				r_out = j.get<double>();
			} else if (j.is_string()) {
				r_out = to_godot(j.get<std::string>());
			} else if (j.is_object() && j.contains("type")) {
				return json_to_resource(j, "", r_out, r_error);
			} else if (j.is_array()) {
				Array a;
				for (const json &e : j) {
					Variant ev;
					if (!json_to_variant(e, Variant::NIL, "", ev, r_error)) {
						return false;
					}
					a.push_back(ev);
				}
				r_out = a;
			} else {
				Dictionary dict;
				for (auto it = j.begin(); it != j.end(); ++it) {
					Variant ev;
					if (!json_to_variant(it.value(), Variant::NIL, "", ev, r_error)) {
						return false;
					}
					dict[to_godot(it.key())] = ev;
				}
				r_out = dict;
			}
			return true;
		case Variant::BOOL:
			if (!j.is_boolean()) return bad("true or false");
			r_out = j.get<bool>();
			return true;
		case Variant::INT:
			if (!j.is_number()) return bad("an integer");
			r_out = (int64_t)std::llround(j.get<double>());
			return true;
		case Variant::FLOAT:
			if (!j.is_number()) return bad("a number");
			r_out = j.get<double>();
			return true;
		case Variant::STRING:
			if (!j.is_string()) return bad("a string");
			r_out = to_godot(j.get<std::string>());
			return true;
		case Variant::STRING_NAME:
			if (!j.is_string()) return bad("a string");
			r_out = StringName(to_godot(j.get<std::string>()));
			return true;
		case Variant::NODE_PATH:
			if (!j.is_string()) return bad("a node path string");
			r_out = NodePath(to_godot(j.get<std::string>()));
			return true;
		case Variant::VECTOR2:
			if (!num_array(j, 2, d)) return bad("[x, y]");
			r_out = Vector2(d[0], d[1]);
			return true;
		case Variant::VECTOR2I:
			if (!num_array(j, 2, d)) return bad("[x, y]");
			r_out = Vector2i((int)d[0], (int)d[1]);
			return true;
		case Variant::VECTOR3: {
			Vector3 v;
			if (!json_vec3(j, v)) return bad("[x, y, z]");
			r_out = v;
			return true;
		}
		case Variant::VECTOR3I:
			if (!num_array(j, 3, d)) return bad("[x, y, z]");
			r_out = Vector3i((int)d[0], (int)d[1], (int)d[2]);
			return true;
		case Variant::VECTOR4:
			if (!num_array(j, 4, d)) return bad("[x, y, z, w]");
			r_out = Vector4(d[0], d[1], d[2], d[3]);
			return true;
		case Variant::COLOR: {
			Color c;
			if (!json_color(j, c)) return bad("a colour name, \"#rrggbb[aa]\" or [r, g, b(, a)] in 0..1");
			r_out = c;
			return true;
		}
		case Variant::QUATERNION: {
			Basis b;
			if (j.is_object() && j.contains("euler_degrees") && json_basis(j, b)) {
				r_out = b.get_rotation_quaternion();
				return true;
			}
			if (!num_array(j, 4, d)) return bad("[x, y, z, w] or {\"euler_degrees\": [x, y, z]}");
			r_out = Quaternion(d[0], d[1], d[2], d[3]);
			return true;
		}
		case Variant::BASIS: {
			Basis b;
			if (!json_basis(j, b)) return bad("{\"euler_degrees\": [x, y, z], \"scale\": [x, y, z]}");
			r_out = b;
			return true;
		}
		case Variant::TRANSFORM3D: {
			Basis b;
			Vector3 o;
			if (!j.is_object() || !json_basis(j, b) || (j.contains("origin") && !json_vec3(j["origin"], o))) {
				return bad("{\"origin\": [x, y, z], \"euler_degrees\": [x, y, z], \"scale\": [x, y, z]}");
			}
			r_out = Transform3D(b, o);
			return true;
		}
		case Variant::AABB: {
			Vector3 p, s;
			if (!j.is_object() || !json_vec3(j.value("position", json()), p) || !json_vec3(j.value("size", json()), s)) {
				return bad("{\"position\": [x, y, z], \"size\": [x, y, z]}");
			}
			r_out = AABB(p, s);
			return true;
		}
		case Variant::OBJECT:
			return json_to_resource(j, p_class_hint, r_out, r_error);
		case Variant::ARRAY:
		case Variant::DICTIONARY:
			if ((p_type == Variant::ARRAY) != j.is_array()) return bad(p_type == Variant::ARRAY ? "an array" : "an object");
			return json_to_variant(j, Variant::NIL, "", r_out, r_error);
		case Variant::PACKED_FLOAT32_ARRAY:
		case Variant::PACKED_FLOAT64_ARRAY:
		case Variant::PACKED_INT32_ARRAY:
		case Variant::PACKED_INT64_ARRAY:
		case Variant::PACKED_STRING_ARRAY:
		case Variant::PACKED_VECTOR2_ARRAY:
		case Variant::PACKED_VECTOR3_ARRAY:
		case Variant::PACKED_COLOR_ARRAY: {
			if (!j.is_array()) return bad("an array");
			static const std::pair<Variant::Type, Variant::Type> elem[] = {
				{ Variant::PACKED_FLOAT32_ARRAY, Variant::FLOAT }, { Variant::PACKED_FLOAT64_ARRAY, Variant::FLOAT },
				{ Variant::PACKED_INT32_ARRAY, Variant::INT }, { Variant::PACKED_INT64_ARRAY, Variant::INT },
				{ Variant::PACKED_STRING_ARRAY, Variant::STRING }, { Variant::PACKED_VECTOR2_ARRAY, Variant::VECTOR2 },
				{ Variant::PACKED_VECTOR3_ARRAY, Variant::VECTOR3 }, { Variant::PACKED_COLOR_ARRAY, Variant::COLOR },
			};
			Variant::Type et = Variant::NIL;
			for (auto &e : elem) {
				if (e.first == p_type) et = e.second;
			}
			Array a;
			for (const json &e : j) {
				Variant ev;
				if (!json_to_variant(e, et, "", ev, r_error)) {
					return false;
				}
				a.push_back(ev);
			}
			Variant arr = a;
			r_out = UtilityFunctions::type_convert(arr, p_type);
			return true;
		}
		default:
			r_error = "setting " + type_name(p_type) + " values is not supported yet";
			return false;
	}
}

bool apply_properties(Object *p_obj, const json &p_props, std::string &r_error) {
	if (!p_props.is_object()) {
		r_error = "properties must be an object of {name: value}";
		return false;
	}
	TypedArray<Dictionary> plist = p_obj->get_property_list();
	for (auto it = p_props.begin(); it != p_props.end(); ++it) {
		String name = to_godot(it.key());
		if (is_forbidden_property(name)) {
			r_error = "\"" + it.key() + "\" can't be set here; use attach_behavior for scripts";
			return false;
		}
		if (name.begins_with("metadata/")) {
			// Free-form metadata (e.g. "metadata/grabbable": false); null removes it.
			StringName key = name.substr(9);
			if (it.value().is_null()) {
				p_obj->remove_meta(key);
				continue;
			}
			Variant val;
			std::string err;
			if (!json_to_variant(it.value(), Variant::NIL, String(), val, err)) {
				r_error = it.key() + ": " + err;
				return false;
			}
			p_obj->set_meta(key, val);
			continue;
		}
		int type = Variant::NIL;
		String hint;
		bool found = false;
		if (name.contains(":")) {
			Variant cur = p_obj->get_indexed(NodePath(name));
			type = cur.get_type();
			found = true;
		} else {
			for (int i = 0; i < plist.size(); i++) {
				Dictionary p = plist[i];
				if (String(p["name"]) == name) {
					type = (int)p["type"];
					hint = p["class_name"];
					if (hint.is_empty() && (int)p["hint"] == PROPERTY_HINT_RESOURCE_TYPE) {
						hint = p["hint_string"];
					}
					found = true;
					break;
				}
			}
		}
		if (!found) {
			r_error = "no property \"" + it.key() + "\" on " + to_std(p_obj->get_class()) + " (get_class_info lists them)";
			return false;
		}
		Variant val;
		std::string err;
		if (!json_to_variant(it.value(), type, hint, val, err)) {
			r_error = it.key() + ": " + err;
			return false;
		}
		if (name.contains(":")) {
			p_obj->set_indexed(NodePath(name), val);
		} else {
			p_obj->set(name, val);
		}
	}
	return true;
}

} // namespace wordspace
