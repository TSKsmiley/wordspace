#include "room_tools.h"

#include "json_util.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/geometry2d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/classes/xr_interface.hpp>
#include <godot_cpp/classes/xr_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

json vec(const Vector3 &v) {
	auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; }; // millimetres are plenty
	return json::array({ r(v.x), r(v.y), r(v.z) });
}

bool get_vec(const json &j, Vector3 &out) {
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

ToolResult err(const std::string &m) {
	return { m, true };
}

json vec3_schema(const char *desc) {
	return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", desc } };
}

String length_text(double m) {
	if (m < 1.0) {
		return vformat("%.1f cm", m * 100.0);
	}
	return vformat("%.2f m", m);
}

Ref<StandardMaterial3D> flat_material(const Color &c) {
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	mat->set_albedo(c);
	if (c.a < 1.0) {
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	}
	mat->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, true); // readable through walls
	return mat;
}

const Color RULER_COLOR(1.0, 0.85, 0.2);
const Color PREVIEW_COLOR(0.4, 1.0, 0.6);

} // namespace

void RoomTools::setup(const Setup &p_setup) {
	s = p_setup;
	vis = memnew(Node3D);
	vis->set_name("Ruler");
	s.root->add_child(vis);

	preview = make_segment(Vector3(), Vector3(0, 0, -0.01), PREVIEW_COLOR, "");
	preview->set_visible(false);
	for (int i = 0; i < 2; i++) {
		// A small dot at the exact point the ruler measures from, so you know what to touch.
		MeshInstance3D *dot = memnew(MeshInstance3D);
		Ref<SphereMesh> m;
		m.instantiate();
		m->set_radius(0.006);
		m->set_height(0.012);
		dot->set_mesh(m);
		dot->set_material_override(flat_material(PREVIEW_COLOR));
		dot->set_visible(false);
		vis->add_child(dot);
		tip_markers[i] = dot;
	}
	mode_label = memnew(Label3D);
	mode_label->set_pixel_size(0.0006);
	mode_label->set_font_size(32);
	mode_label->set_outline_size(8);
	mode_label->set_billboard_mode(BaseMaterial3D::BILLBOARD_ENABLED);
	mode_label->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
	mode_label->set_visible(false);
	vis->add_child(mode_label);
	load();
}

// ---------------------------------------------------------------- definitions

json RoomTools::definitions() {
	json style = { { "type", "string" }, { "enum", json::array({ "ghost", "solid", "hidden" }) },
		{ "description", "ghost (default): see-through, so the real thing shows behind it in passthrough. solid: opaque. "
						 "hidden: invisible but still solid, so pointing rays and placed objects stop at the real surface." } };
	return json::array({
			{ { "name", "passthrough" },
					{ "description", "Show the user's real surroundings (the headset's camera view) behind the virtual world, or go back "
									 "to the virtual sky and floor. Leave out `on` to just ask whether passthrough is available. While it "
									 "is on, the virtual sky and floor are hidden (the floor still stops rays) and the real floor is y = 0." },
					{ "inputSchema", { { "type", "object" }, { "properties", { { "on", { { "type", "boolean" } } } } } } } },
			{ { "name", "ruler" },
					{ "description", "Turn the measuring ruler on or off. points: each trigger press marks a point, two points make a "
									 "measurement (a line with its length). hands: shows the live distance between the two controller "
									 "tips; a trigger press saves it. The user measures real things in passthrough by touching them with "
									 "a controller tip. `mark` places a point as if the user pressed the trigger there (needs points mode)." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "mode", { { "type", "string" }, { "enum", json::array({ "off", "points", "hands" }) } } },
																	 { "from", { { "type", "string" }, { "enum", json::array({ "tip", "ray" }) }, { "description", "tip (default): the controller's tip, for touching real things. ray: where the controller's ray hits virtual geometry." } } },
																	 { "tip_offset", { { "type", "number" }, { "description", "Metres forward of the controller's aim point to measure from. Default 0." } } },
																	 { "mark", vec3_schema("A point to mark, world space.") } } } } } },
			{ { "name", "get_measurements" },
					{ "description", "The user's ruler measurements: each with id, its two end points a and b, length, horizontal and "
									 "vertical parts, and label. Also the live reading if the ruler is on." },
					{ "inputSchema", { { "type", "object" }, { "properties", json::object() } } } },
			{ { "name", "edit_measurements" },
					{ "description", "Label or delete measurements, or add one from two points." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "delete", { { "description", "Measurement ids to delete, or \"all\"." } } },
																	 { "labels", { { "type", "object" }, { "description", "{\"id\": \"label\"}, e.g. {\"3\": \"kitchen wall\"}" } } },
																	 { "add", { { "type", "object" }, { "description", "{\"a\": [x,y,z], \"b\": [x,y,z], \"label\": \"...\"}" } } } } } } } },
			{ { "name", "build_room_part" },
					{ "description", "Build part of the user's real room from measurements, so virtual things can sit on, hang on and hide "
									 "behind real surfaces. kind wall: a wall along the floor line from -> to (y of those points is ignored; "
									 "it stands on y = base), with height and thickness; align says which side of the line the thickness goes "
									 "(center, left or right looking from `from` to `to`; use the side away from the user so the wall's face is "
									 "on the measured line). kind floor (or ceiling): a flat polygon through `points` at height y. kind box: a "
									 "block for furniture or a fixture, by center, size [x, y, z] and yaw_degrees. Parts go under Objects "
									 "with ids like wall_1." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "kind", { { "type", "string" }, { "enum", json::array({ "wall", "floor", "ceiling", "box" }) } } },
																	 { "name", { { "type", "string" }, { "description", "Optional id, e.g. kitchen_wall." } } },
																	 { "from", vec3_schema("wall: start of the floor line") },
																	 { "to", vec3_schema("wall: end of the floor line") },
																	 { "height", { { "type", "number" }, { "description", "wall: metres, default 2.5" } } },
																	 { "thickness", { { "type", "number" }, { "description", "wall: metres, default 0.1" } } },
																	 { "base", { { "type", "number" }, { "description", "wall: bottom y, default 0" } } },
																	 { "align", { { "type", "string" }, { "enum", json::array({ "center", "left", "right" }) } } },
																	 { "points", { { "type", "array" }, { "description", "floor/ceiling: corner points [[x,y,z], ...] in order around the edge" } } },
																	 { "y", { { "type", "number" }, { "description", "floor/ceiling: height; default the points' average y (floor: 0)" } } },
																	 { "center", vec3_schema("box: centre") },
																	 { "size", vec3_schema("box: width, height, depth") },
																	 { "yaw_degrees", { { "type", "number" } } },
																	 { "style", style },
																	 { "color", { { "type", "string" }, { "description", "#rrggbb or a colour name" } } } } },
											 { "required", json::array({ "kind" }) } } } },
			{ { "name", "set_room_style" },
					{ "description", "Change how room parts look: ghost, solid or hidden. Leave out ids for every room part." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", { { "style", style }, { "ids", { { "type", "array" }, { "items", { { "type", "string" } } } } } } },
											 { "required", json::array({ "style" }) } } } },
	});
}

bool RoomTools::handles(const std::string &n) {
	return n == "passthrough" || n == "ruler" || n == "get_measurements" || n == "edit_measurements" ||
			n == "build_room_part" || n == "set_room_style";
}

std::string RoomTools::system_prompt() {
	return " Mixed reality: the user can see their real room (passthrough tool) and measure it with the ruler (ruler tool; "
		   "they touch real corners and edges with a controller tip and press the trigger). New measurements come in the "
		   "<context> block as `measurements`; get_measurements lists all of them. To model their real room, turn on "
		   "passthrough and the ruler, ask them to measure along the bottom of each wall (corner to corner) and the "
		   "furniture they care about, then build it with build_room_part from those points (walls on the measured lines, "
		   "floor through the corners, furniture as boxes), so virtual things can rest on real tables and hang on real walls. "
		   "Real-world positions only line up while the headset keeps the same room setup.";
}

ToolResult RoomTools::call(const std::string &n, const json &a) {
	if (n == "passthrough") {
		return passthrough_tool(a);
	}
	if (n == "ruler") {
		return ruler_tool(a);
	}
	if (n == "get_measurements") {
		return get_measurements(a);
	}
	if (n == "edit_measurements") {
		return edit_measurements(a);
	}
	if (n == "build_room_part") {
		return build_room_part(a);
	}
	if (n == "set_room_style") {
		return set_room_style(a);
	}
	return err("unknown tool");
}

// ---------------------------------------------------------------- passthrough

bool RoomTools::set_passthrough(bool p_on, json &r_info) {
	Ref<XRInterface> xr = XRServer::get_singleton()->find_interface("OpenXR");
	json modes = json::array();
	bool alpha = false;
	if (xr.is_valid() && xr->is_initialized()) {
		Array m = xr->get_supported_environment_blend_modes();
		for (int i = 0; i < m.size(); i++) {
			int v = m[i];
			modes.push_back(v == XRInterface::XR_ENV_BLEND_MODE_OPAQUE ? "opaque" : v == XRInterface::XR_ENV_BLEND_MODE_ADDITIVE ? "additive" : v == XRInterface::XR_ENV_BLEND_MODE_ALPHA_BLEND ? "alpha_blend" : std::to_string(v));
			alpha = alpha || v == XRInterface::XR_ENV_BLEND_MODE_ALPHA_BLEND;
		}
	}
	r_info["runtime_blend_modes"] = modes;
	r_info["available"] = alpha;
	if (!s.xr_active || xr.is_null() || !xr->is_initialized()) {
		r_info["why_not"] = "not in VR (flatscreen mode)";
		r_info["available"] = false;
		if (p_on) {
			r_info["on"] = false;
			return false;
		}
	} else if (!alpha && p_on) {
		r_info["why_not"] = "the OpenXR runtime does not offer the alpha_blend mode. On the Steam Frame streamed from a PC this "
							"needs SteamOS 0.5.8 or newer on the headset and SteamVR 2.19.2 or newer on the PC (beta branches in "
							"late 2026); a native build on the headset has it.";
		r_info["on"] = false;
		return false;
	}
	if (p_on == passthrough) {
		r_info["on"] = passthrough;
		return true;
	}
	Ref<Environment> env = s.environment;
	if (p_on) {
		if (s.xr_active) {
			xr->set_environment_blend_mode(XRInterface::XR_ENV_BLEND_MODE_ALPHA_BLEND);
		}
		s.root->get_viewport()->set_transparent_background(true);
		if (env.is_valid()) {
			saved_background = env->get_background();
			saved_ambient = env->get_ambient_source();
			saved_ambient_color = env->get_ambient_light_color();
			env->set_background(Environment::BG_COLOR);
			env->set_bg_color(Color(0, 0, 0, 0));
			env->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
			env->set_ambient_light_color(Color(0.55, 0.55, 0.6));
		}
	} else {
		if (s.xr_active) {
			xr->set_environment_blend_mode(XRInterface::XR_ENV_BLEND_MODE_OPAQUE);
		}
		s.root->get_viewport()->set_transparent_background(false);
		if (env.is_valid()) {
			env->set_background((Environment::BGMode)saved_background);
			env->set_ambient_source((Environment::AmbientSource)saved_ambient);
			env->set_ambient_light_color(saved_ambient_color);
		}
	}
	if (s.floor) {
		// The floor keeps its collider, so rays still stop at the real floor (y = 0).
		for (int i = 0; i < s.floor->get_child_count(); i++) {
			if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(s.floor->get_child(i))) {
				mi->set_visible(!p_on);
			}
		}
	}
	passthrough = p_on;
	r_info["on"] = passthrough;
	if (s.log) {
		s.log("passthrough", { { "on", passthrough } });
	}
	UtilityFunctions::print(vformat("[room] passthrough %s", passthrough ? "on" : "off"));
	return true;
}

ToolResult RoomTools::passthrough_tool(const json &a) {
	json info;
	if (!a.contains("on") || !a["on"].is_boolean()) {
		set_passthrough(passthrough, info); // only reports
		info["on"] = passthrough;
		return { info, false };
	}
	bool ok = set_passthrough(a["on"].get<bool>(), info);
	return { info, !ok };
}

// ---------------------------------------------------------------- ruler

Vector3 RoomTools::tip(XRController3D *p_hand) const {
	Transform3D t = p_hand->get_global_transform();
	return t.origin - t.basis.get_column(2).normalized() * tip_offset;
}

bool RoomTools::ray_point(const Transform3D &p_from, Vector3 &r_point) const {
	Ref<World3D> w = s.root->get_world_3d();
	if (w.is_null()) {
		return false;
	}
	Vector3 o = p_from.origin;
	Vector3 d = (-p_from.basis.get_column(2)).normalized();
	Dictionary hit = w->get_direct_space_state()->intersect_ray(PhysicsRayQueryParameters3D::create(o, o + d * 50.0));
	if (hit.is_empty()) {
		return false;
	}
	r_point = hit["position"];
	return true;
}

Vector3 RoomTools::measure_point(XRController3D *p_hand) const {
	Vector3 p = tip(p_hand);
	if (point_source == "ray") {
		ray_point(p_hand->get_global_transform(), p);
	}
	return p;
}

void RoomTools::set_mode(const std::string &p_mode) {
	mode = p_mode;
	has_first = false;
	preview->set_visible(false);
	for (MeshInstance3D *d : tip_markers) {
		d->set_visible(mode != "off" && s.xr_active);
	}
	mode_label->set_visible(false);
	if (s.status) {
		if (mode == "points") {
			s.status(s.xr_active ? "Ruler: touch a point and pull the trigger, then the second point." : "Ruler: aim and press R to mark a point.");
		} else if (mode == "hands") {
			s.status("Ruler: distance between your hands. Pull a trigger to keep it.");
		} else {
			s.status("Ruler off.");
		}
	}
}

bool RoomTools::on_button(const String &p_button, const String &p_hand, bool p_pressed) {
	if (mode == "off" || p_button != "trigger_click" || !p_pressed) {
		return false;
	}
	XRController3D *hand = p_hand == "left_hand" ? s.left_hand : s.right_hand;
	if (!hand) {
		return false;
	}
	hand->trigger_haptic_pulse("haptic", 0.0, 0.4, 0.04, 0.0);
	if (mode == "hands") {
		add_measurement(tip(s.left_hand), tip(s.right_hand), "hands");
		return true;
	}
	first_hand = p_hand;
	mark(measure_point(hand), "points");
	return true;
}

void RoomTools::mark_from_camera() {
	if (mode != "points" || !s.head) {
		return;
	}
	Vector3 p;
	if (ray_point(s.head->get_global_transform(), p)) {
		mark(p, "points");
	}
}

void RoomTools::mark(const Vector3 &p_point, const std::string &p_how) {
	if (!has_first) {
		has_first = true;
		first = p_point;
		if (s.status) {
			s.status("Ruler: first point marked. Now the second.");
		}
		return;
	}
	has_first = false;
	preview->set_visible(false);
	Measurement &m = add_measurement(first, p_point, p_how);
	if (s.status) {
		s.status(vformat("Ruler: %s (measurement %d)", length_text((m.b - m.a).length()), m.id));
	}
}

RoomTools::Measurement &RoomTools::add_measurement(const Vector3 &p_a, const Vector3 &p_b, const std::string &p_how) {
	Measurement m;
	m.id = next_id++;
	m.a = p_a;
	m.b = p_b;
	m.how = p_how;
	m.time = uptime;
	m.node = make_segment(p_a, p_b, RULER_COLOR, vformat("%s  #%d", length_text((p_b - p_a).length()), m.id));
	measurements.push_back(m);
	if (s.log) {
		s.log("measurement", measurement_json(measurements.back()));
	}
	UtilityFunctions::print(vformat("[room] measurement %d: %s", m.id, length_text((p_b - p_a).length())));
	save();
	return measurements.back();
}

Node3D *RoomTools::make_segment(const Vector3 &p_a, const Vector3 &p_b, const Color &p_color, const String &p_text) {
	Node3D *seg = memnew(Node3D);
	vis->add_child(seg);
	Ref<StandardMaterial3D> mat = flat_material(p_color);
	MeshInstance3D *line = memnew(MeshInstance3D);
	line->set_name("Line");
	Ref<CylinderMesh> cm;
	cm.instantiate();
	cm->set_top_radius(0.003);
	cm->set_bottom_radius(0.003);
	cm->set_height(1.0);
	cm->set_radial_segments(6);
	cm->set_rings(1);
	line->set_mesh(cm);
	line->set_material_override(mat);
	seg->add_child(line);
	for (const char *n : { "A", "B" }) {
		MeshInstance3D *end = memnew(MeshInstance3D);
		end->set_name(n);
		Ref<SphereMesh> sm;
		sm.instantiate();
		sm->set_radius(0.008);
		sm->set_height(0.016);
		end->set_mesh(sm);
		end->set_material_override(mat);
		seg->add_child(end);
	}
	Label3D *label = memnew(Label3D);
	label->set_name("Label");
	label->set_pixel_size(0.0016);
	label->set_font_size(40);
	label->set_outline_size(10);
	label->set_modulate(p_color.lightened(0.5));
	label->set_billboard_mode(BaseMaterial3D::BILLBOARD_ENABLED);
	label->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
	seg->add_child(label);
	update_segment(seg, p_a, p_b, p_text);
	return seg;
}

void RoomTools::update_segment(Node3D *p_seg, const Vector3 &p_a, const Vector3 &p_b, const String &p_text) {
	Vector3 d = p_b - p_a;
	double len = std::max<double>(d.length(), 0.0001);
	MeshInstance3D *line = Object::cast_to<MeshInstance3D>(p_seg->get_node_or_null("Line"));
	Vector3 y = d / len;
	Vector3 any = std::abs(y.y) < 0.9 ? Vector3(0, 1, 0) : Vector3(1, 0, 0);
	Vector3 x = any.cross(y).normalized();
	Vector3 z = x.cross(y);
	line->set_transform(Transform3D(Basis(x, y * len, z), (p_a + p_b) * 0.5)); // cylinder is 1 m along its Y
	Object::cast_to<Node3D>(p_seg->get_node_or_null("A"))->set_position(p_a);
	Object::cast_to<Node3D>(p_seg->get_node_or_null("B"))->set_position(p_b);
	Label3D *label = Object::cast_to<Label3D>(p_seg->get_node_or_null("Label"));
	label->set_position((p_a + p_b) * 0.5 + Vector3(0, 0.04, 0));
	label->set_text(p_text);
}

void RoomTools::update_live() {
	XRController3D *hands[2] = { s.left_hand, s.right_hand };
	if (mode != "off" && s.xr_active) {
		for (int i = 0; i < 2; i++) {
			tip_markers[i]->set_position(measure_point(hands[i]));
		}
	}
	if (mode == "hands") {
		Vector3 a = tip(s.left_hand), b = tip(s.right_hand);
		preview->set_visible(true);
		update_segment(preview, a, b, length_text((b - a).length()));
	} else if (mode == "points" && has_first) {
		Vector3 b = first;
		if (s.xr_active) {
			b = measure_point(first_hand == "left_hand" ? s.left_hand : s.right_hand);
		} else if (s.head) {
			ray_point(s.head->get_global_transform(), b);
		}
		preview->set_visible(true);
		update_segment(preview, first, b, length_text((b - first).length()));
	}
}

void RoomTools::process(double p_delta) {
	uptime += p_delta;
	update_live();
}

json RoomTools::measurement_json(const Measurement &m) const {
	Vector3 d = m.b - m.a;
	json j = { { "id", m.id }, { "a", vec(m.a) }, { "b", vec(m.b) },
		{ "length", std::round(d.length() * 1000.0) / 1000.0 },
		{ "horizontal", std::round(Vector2(d.x, d.z).length() * 1000.0) / 1000.0 },
		{ "vertical", std::round(d.y * 1000.0) / 1000.0 },
		{ "how", m.how } };
	if (!m.label.empty()) {
		j["label"] = m.label;
	}
	return j;
}

json RoomTools::take_unseen() {
	json out = json::array();
	for (Measurement &m : measurements) {
		if (!m.seen) {
			out.push_back(measurement_json(m));
			m.seen = true;
		}
	}
	return out;
}

ToolResult RoomTools::ruler_tool(const json &a) {
	if (a.contains("from") && a["from"].is_string()) {
		std::string f = a["from"];
		if (f != "tip" && f != "ray") {
			return err("from must be tip or ray");
		}
		point_source = f;
	}
	if (a.contains("tip_offset") && a["tip_offset"].is_number()) {
		tip_offset = std::clamp(a["tip_offset"].get<double>(), -0.3, 0.3);
	}
	if (a.contains("mode") && a["mode"].is_string()) {
		std::string m = a["mode"];
		if (m != "off" && m != "points" && m != "hands") {
			return err("mode must be off, points or hands");
		}
		set_mode(m);
	}
	if (a.contains("mark")) {
		Vector3 p;
		if (!get_vec(a["mark"], p)) {
			return err("mark must be [x, y, z]");
		}
		if (mode != "points") {
			return err("mark needs the ruler in points mode");
		}
		mark(p, "tool");
	}
	json out = { { "mode", mode }, { "from", point_source }, { "tip_offset", tip_offset }, { "measurements", (int)measurements.size() } };
	if (has_first) {
		out["first_point"] = vec(first);
	}
	return { out, false };
}

ToolResult RoomTools::get_measurements(const json &) {
	json list = json::array();
	for (Measurement &m : measurements) {
		list.push_back(measurement_json(m));
		m.seen = true;
	}
	json out = { { "measurements", list }, { "ruler", mode }, { "passthrough", passthrough } };
	if (mode == "hands") {
		Vector3 d = tip(s.right_hand) - tip(s.left_hand);
		out["hands_now"] = std::round(d.length() * 1000.0) / 1000.0;
	}
	if (has_first) {
		out["first_point"] = vec(first);
	}
	return { out, false };
}

ToolResult RoomTools::edit_measurements(const json &a) {
	json changed = json::array();
	if (a.contains("delete")) {
		const json &d = a["delete"];
		bool all = d.is_string() && d.get<std::string>() == "all";
		std::vector<int> ids;
		if (d.is_array()) {
			for (const json &x : d) {
				if (x.is_number_integer()) {
					ids.push_back(x.get<int>());
				} else if (x.is_string()) {
					ids.push_back(std::atoi(x.get<std::string>().c_str()));
				}
			}
		}
		for (size_t i = measurements.size(); i-- > 0;) {
			if (all || std::find(ids.begin(), ids.end(), measurements[i].id) != ids.end()) {
				changed.push_back({ { "deleted", measurements[i].id } });
				if (measurements[i].node) {
					measurements[i].node->queue_free();
				}
				measurements.erase(measurements.begin() + (long)i);
			}
		}
	}
	if (a.contains("labels") && a["labels"].is_object()) {
		for (auto it = a["labels"].begin(); it != a["labels"].end(); ++it) {
			int id = std::atoi(it.key().c_str());
			for (Measurement &m : measurements) {
				if (m.id == id && it.value().is_string()) {
					m.label = it.value().get<std::string>();
					update_segment(m.node, m.a, m.b, vformat("%s  %s", length_text((m.b - m.a).length()), to_godot(m.label)));
					changed.push_back({ { "labelled", id } });
				}
			}
		}
	}
	if (a.contains("add") && a["add"].is_object()) {
		Vector3 pa, pb;
		if (!get_vec(a["add"].value("a", json()), pa) || !get_vec(a["add"].value("b", json()), pb)) {
			return err("add needs a and b as [x, y, z]");
		}
		Measurement &m = add_measurement(pa, pb, "tool");
		m.seen = true;
		if (a["add"].contains("label") && a["add"]["label"].is_string()) {
			m.label = a["add"]["label"];
			update_segment(m.node, m.a, m.b, vformat("%s  %s", length_text((m.b - m.a).length()), to_godot(m.label)));
		}
		changed.push_back(measurement_json(m));
	}
	save();
	return { { { "changed", changed }, { "count", (int)measurements.size() } }, false };
}

void RoomTools::save() {
	if (s.world_dir.is_empty()) {
		return;
	}
	json list = json::array();
	for (const Measurement &m : measurements) {
		list.push_back(measurement_json(m));
	}
	DirAccess::make_dir_recursive_absolute(s.world_dir);
	Ref<FileAccess> f = FileAccess::open(s.world_dir.path_join("measurements.json"), FileAccess::WRITE);
	if (f.is_valid()) {
		f->store_string(to_godot(json({ { "measurements", list }, { "next_id", next_id } }).dump(1)));
	}
}

void RoomTools::load() {
	if (s.world_dir.is_empty()) {
		return;
	}
	String path = s.world_dir.path_join("measurements.json");
	if (!FileAccess::file_exists(path)) {
		return;
	}
	json j = json::parse(to_std(FileAccess::get_file_as_string(path)), nullptr, false);
	if (!j.is_object()) {
		return;
	}
	for (const json &e : j.value("measurements", json::array())) {
		Measurement m;
		if (!get_vec(e.value("a", json()), m.a) || !get_vec(e.value("b", json()), m.b)) {
			continue;
		}
		m.id = e.value("id", next_id);
		m.label = e.value("label", std::string());
		m.how = e.value("how", std::string("points"));
		m.seen = true;
		String text = length_text((m.b - m.a).length());
		text += m.label.empty() ? vformat("  #%d", m.id) : "  " + to_godot(m.label);
		m.node = make_segment(m.a, m.b, RULER_COLOR, text);
		next_id = std::max(next_id, m.id + 1);
		measurements.push_back(m);
	}
	next_id = std::max(next_id, j.value("next_id", 1));
}

// ---------------------------------------------------------------- room parts

std::string RoomTools::unique_name(const std::string &p_base) const {
	for (int i = 1;; i++) {
		std::string n = p_base + "_" + std::to_string(i);
		if (!s.objects->has_node(NodePath(to_godot(n)))) {
			return n;
		}
	}
}

void RoomTools::apply_style(Node3D *p_part, const std::string &p_style, const Color &p_color) {
	MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_part->get_node_or_null("Mesh"));
	if (!mi) {
		return;
	}
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
	if (p_style == "solid") {
		mat->set_albedo(Color(p_color.r, p_color.g, p_color.b, 1.0));
	} else {
		mat->set_albedo(Color(p_color.r, p_color.g, p_color.b, 0.22));
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
		mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	}
	mi->set_material_override(mat);
	mi->set_visible(p_style != "hidden");
	mi->set_cast_shadows_setting(p_style == "solid" ? GeometryInstance3D::SHADOW_CASTING_SETTING_ON : GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
	p_part->set_meta("room_style", to_godot(p_style));
	p_part->set_meta("room_color", "#" + p_color.to_html(false));
}

Node3D *RoomTools::make_part(const std::string &p_kind, const std::string &p_name, const Ref<Mesh> &p_mesh,
		const Ref<Resource> &p_shape, const Transform3D &p_xform, const std::string &p_style, const Color &p_color) {
	StaticBody3D *body = memnew(StaticBody3D);
	body->set_name(to_godot(p_name));
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_name("Mesh");
	mi->set_mesh(p_mesh);
	body->add_child(mi);
	CollisionShape3D *cs = memnew(CollisionShape3D);
	cs->set_name("Shape");
	cs->set_shape(p_shape);
	body->add_child(cs);
	body->set_meta("room_part", to_godot(p_kind));
	s.objects->add_child(body);
	body->set_global_transform(p_xform);
	apply_style(body, p_style, p_color);
	return body;
}

ToolResult RoomTools::build_room_part(const json &a) {
	std::string kind = a.value("kind", std::string());
	std::string style = a.value("style", std::string("ghost"));
	if (style != "ghost" && style != "solid" && style != "hidden") {
		return err("style must be ghost, solid or hidden");
	}
	String cname = to_godot(a.value("color", std::string(kind == "wall" ? "#d8d2c4" : kind == "box" ? "#8fb3d9" : "#b8c4a0")));
	Color color = Color::from_string(cname, Color::named(cname, Color(0.8, 0.8, 0.8)));
	std::string name = a.value("name", std::string());
	if (name.empty()) {
		name = unique_name(kind);
	} else if (s.objects->has_node(NodePath(to_godot(name)))) {
		return err("an object named " + name + " already exists");
	}

	Node3D *part = nullptr;
	json info = { { "id", name }, { "kind", kind }, { "style", style } };
	if (kind == "wall") {
		Vector3 from, to;
		if (!get_vec(a.value("from", json()), from) || !get_vec(a.value("to", json()), to)) {
			return err("wall needs from and to as [x, y, z]");
		}
		double height = a.value("height", 2.5), thick = a.value("thickness", 0.1), base = a.value("base", 0.0);
		Vector3 d(to.x - from.x, 0, to.z - from.z);
		double len = d.length();
		if (len < 0.05 || height <= 0.0 || height > 20.0 || thick <= 0.0 || thick > 2.0 || len > 100.0) {
			return err("wall needs a length over 5 cm, height up to 20 m and thickness up to 2 m");
		}
		Vector3 x = d / len;
		Vector3 left = Vector3(0, 1, 0).cross(x); // left of the line looking from -> to
		std::string align = a.value("align", std::string("center"));
		double shift = align == "left" ? thick / 2 : align == "right" ? -thick / 2 : 0.0;
		Vector3 mid(0.5 * (from.x + to.x), base + height / 2, 0.5 * (from.z + to.z));
		Transform3D t(Basis(x, Vector3(0, 1, 0), x.cross(Vector3(0, 1, 0))), mid + left * shift);
		Ref<BoxMesh> m;
		m.instantiate();
		m->set_size(Vector3(len, height, thick));
		Ref<BoxShape3D> sh;
		sh.instantiate();
		sh->set_size(Vector3(len, height, thick));
		part = make_part("wall", name, m, sh, t, style, color);
		info["length"] = std::round(len * 1000.0) / 1000.0;
		info["height"] = height;
		info["center"] = vec(t.origin);
		info["left_normal"] = vec(left); // points to the left of the line, looking from `from` to `to`
	} else if (kind == "floor" || kind == "ceiling") {
		const json &pts = a.value("points", json::array());
		if (!pts.is_array() || pts.size() < 3 || pts.size() > 64) {
			return err("floor needs 3 to 64 points");
		}
		PackedVector2Array poly;
		double ysum = 0.0;
		for (const json &p : pts) {
			Vector3 v;
			if (!get_vec(p, v)) {
				return err("points must be [[x, y, z], ...]");
			}
			poly.push_back(Vector2(v.x, v.z));
			ysum += v.y;
		}
		double y = a.contains("y") && a["y"].is_number() ? a["y"].get<double>() : (kind == "floor" ? 0.0 : ysum / pts.size());
		PackedInt32Array idx = Geometry2D::get_singleton()->triangulate_polygon(poly);
		if (idx.is_empty()) {
			return err("those points do not make a simple polygon; list them in order around the edge");
		}
		PackedVector3Array verts, faces;
		PackedVector3Array normals;
		for (int i = 0; i < idx.size(); i += 3) {
			// Wind each triangle so its front faces up (Godot's front faces are clockwise seen from the front).
			Vector3 p0(poly[idx[i]].x, 0, poly[idx[i]].y), p1(poly[idx[i + 1]].x, 0, poly[idx[i + 1]].y), p2(poly[idx[i + 2]].x, 0, poly[idx[i + 2]].y);
			if ((p1 - p0).cross(p2 - p0).y > 0) {
				std::swap(p1, p2);
			}
			for (const Vector3 &p : { p0, p1, p2 }) {
				verts.push_back(p);
				normals.push_back(Vector3(0, kind == "floor" ? 1 : -1, 0));
			}
		}
		Array arrays;
		arrays.resize(Mesh::ARRAY_MAX);
		arrays[Mesh::ARRAY_VERTEX] = verts;
		arrays[Mesh::ARRAY_NORMAL] = normals;
		Ref<ArrayMesh> m;
		m.instantiate();
		m->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
		Ref<ConcavePolygonShape3D> sh;
		sh.instantiate();
		sh->set_faces(verts);
		sh->set_backface_collision_enabled(true);
		part = make_part(kind, name, m, sh, Transform3D(Basis(), Vector3(0, y, 0)), style, color);
		double area = 0.0;
		for (int i = 0; i < poly.size(); i++) {
			const Vector2 &p = poly[i], &q = poly[(i + 1) % poly.size()];
			area += p.x * q.y - q.x * p.y;
		}
		info["area_m2"] = std::round(std::abs(area) * 500.0) / 1000.0;
		info["y"] = y;
	} else if (kind == "box") {
		Vector3 c, sz;
		if (!get_vec(a.value("center", json()), c) || !get_vec(a.value("size", json()), sz)) {
			return err("box needs center and size as [x, y, z]");
		}
		if (sz.x <= 0 || sz.y <= 0 || sz.z <= 0 || sz.x > 50 || sz.y > 50 || sz.z > 50) {
			return err("box size must be between 0 and 50 m on each side");
		}
		double yaw = a.value("yaw_degrees", 0.0);
		Ref<BoxMesh> m;
		m.instantiate();
		m->set_size(sz);
		Ref<BoxShape3D> sh;
		sh.instantiate();
		sh->set_size(sz);
		part = make_part("box", name, m, sh, Transform3D(Basis(Vector3(0, 1, 0), Math::deg_to_rad(yaw)), c), style, color);
		info["top_y"] = std::round((c.y + sz.y / 2) * 1000.0) / 1000.0;
	} else {
		return err("kind must be wall, floor, ceiling or box");
	}
	if (s.log) {
		s.log("room_part", info);
	}
	return { info, false };
}

ToolResult RoomTools::set_room_style(const json &a) {
	std::string style = a.value("style", std::string());
	if (style != "ghost" && style != "solid" && style != "hidden") {
		return err("style must be ghost, solid or hidden");
	}
	std::vector<std::string> ids;
	if (a.contains("ids") && a["ids"].is_array()) {
		for (const json &x : a["ids"]) {
			if (x.is_string()) {
				ids.push_back(x);
			}
		}
	}
	json changed = json::array();
	for (int i = 0; i < s.objects->get_child_count(); i++) {
		Node3D *n = Object::cast_to<Node3D>(s.objects->get_child(i));
		if (!n || !n->has_meta("room_part")) {
			continue;
		}
		std::string id = to_std(String(n->get_name()));
		if (!ids.empty() && std::find(ids.begin(), ids.end(), id) == ids.end()) {
			continue;
		}
		apply_style(n, style, Color::html(String(n->get_meta("room_color", "#cccccc"))));
		changed.push_back(id);
	}
	return { { { "changed", changed }, { "style", style } }, false };
}

} // namespace wordspace
