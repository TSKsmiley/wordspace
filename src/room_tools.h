// Mixed reality: camera passthrough, a ruler for measuring the real room with the
// controllers, and tools that let Claude read those measurements and build matching
// room geometry (walls, floors, furniture blocks) to anchor virtual things to.
//
// Passthrough uses the OpenXR environment blend mode ALPHA_BLEND: the runtime
// composites its own camera view behind every pixel we leave transparent. Apps never
// see camera frames. The Steam Frame offers it natively and, with SteamOS 0.5.8+ and
// SteamVR 2.19.2+, to PC games streamed to it.
#pragma once

#include "mcp_server.h"

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/xr_controller3d.hpp>

#include <functional>
#include <string>
#include <vector>

namespace wordspace {

class RoomTools {
public:
	struct Setup {
		godot::Node3D *root = nullptr; // the Wordspace node
		godot::Node3D *objects = nullptr; // room parts go here, so undo and saving cover them
		godot::Node3D *head = nullptr;
		godot::XRController3D *left_hand = nullptr;
		godot::XRController3D *right_hand = nullptr;
		godot::Node3D *floor = nullptr; // the virtual floor, hidden while passthrough is on
		godot::Ref<godot::Environment> environment;
		bool xr_active = false;
		godot::String world_dir; // measurements.json is kept here
		std::function<void(const std::string &, nlohmann::json)> log; // event log Claude reads
		std::function<void(const godot::String &)> status; // short line on the status panel
	};

	void setup(const Setup &p_setup);
	godot::Node3D *visuals() const { return vis; } // the ruler's lines and labels (not Claude's)

	static nlohmann::json definitions();
	static bool handles(const std::string &p_name);
	static std::string system_prompt();
	ToolResult call(const std::string &p_name, const nlohmann::json &p_args);

	void process(double p_delta);
	// Controller buttons: returns true when the ruler used the press.
	bool on_button(const godot::String &p_button, const godot::String &p_hand, bool p_pressed);
	// Flatscreen: mark a point where the crosshair hits.
	void mark_from_camera();
	// Measurements taken since the last call, for the next message to Claude.
	nlohmann::json take_unseen();
	bool passthrough_on() const { return passthrough; }
	// Turns passthrough on or off; fills r_info with what the runtime offers.
	bool set_passthrough(bool p_on, nlohmann::json &r_info);

private:
	struct Measurement {
		int id = 0;
		godot::Vector3 a, b;
		std::string label;
		std::string how; // "points", "hands" or "tool"
		double time = 0.0;
		bool seen = false;
		godot::Node3D *node = nullptr;
	};

	godot::Vector3 tip(godot::XRController3D *p_hand) const;
	bool ray_point(const godot::Transform3D &p_from, godot::Vector3 &r_point) const;
	godot::Vector3 measure_point(godot::XRController3D *p_hand) const;
	void mark(const godot::Vector3 &p_point, const std::string &p_how);
	Measurement &add_measurement(const godot::Vector3 &p_a, const godot::Vector3 &p_b, const std::string &p_how);
	godot::Node3D *make_segment(const godot::Vector3 &p_a, const godot::Vector3 &p_b, const godot::Color &p_color, const godot::String &p_text);
	void update_segment(godot::Node3D *p_seg, const godot::Vector3 &p_a, const godot::Vector3 &p_b, const godot::String &p_text);
	void update_live();
	void set_mode(const std::string &p_mode);
	nlohmann::json measurement_json(const Measurement &m) const;
	void save();
	void load();
	std::string unique_name(const std::string &p_base) const;
	godot::Node3D *make_part(const std::string &p_kind, const std::string &p_name, const godot::Ref<godot::Mesh> &p_mesh,
			const godot::Ref<godot::Resource> &p_shape, const godot::Transform3D &p_xform, const std::string &p_style, const godot::Color &p_color);
	void apply_style(godot::Node3D *p_part, const std::string &p_style, const godot::Color &p_color);

	ToolResult passthrough_tool(const nlohmann::json &a);
	ToolResult ruler_tool(const nlohmann::json &a);
	ToolResult get_measurements(const nlohmann::json &a);
	ToolResult edit_measurements(const nlohmann::json &a);
	ToolResult build_room_part(const nlohmann::json &a);
	ToolResult set_room_style(const nlohmann::json &a);

	Setup s;
	godot::Node3D *vis = nullptr;
	double uptime = 0.0;

	// Passthrough, with what it replaced so it can be undone.
	bool passthrough = false;
	int saved_background = 0;
	int saved_ambient = 0;
	godot::Color saved_ambient_color;

	// Ruler.
	std::string mode = "off"; // off, points, hands
	std::string point_source = "tip"; // tip: the controller's tip; ray: where its ray hits
	double tip_offset = 0.0; // metres forward of the aim pose
	bool has_first = false;
	godot::Vector3 first;
	godot::String first_hand;
	godot::Node3D *preview = nullptr; // live line while measuring
	godot::MeshInstance3D *tip_markers[2] = { nullptr, nullptr };
	godot::Label3D *mode_label = nullptr;
	std::vector<Measurement> measurements;
	int next_id = 1;
};

} // namespace wordspace
