// The root node of the Wordspace app. Builds the XR rig and a starter world,
// runs the MCP server Claude uses to see and change the world, and runs the
// Claude Code process. Milestone 0: press a controller trigger (or Space on
// desktop) to ask Claude to put a cube where you are pointing.
#pragma once

#include "claude_session.h"
#include "mcp_server.h"

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/xr_camera3d.hpp>
#include <godot_cpp/classes/xr_controller3d.hpp>
#include <godot_cpp/classes/xr_origin3d.hpp>

namespace godot {

class Wordspace : public Node3D {
	GDCLASS(Wordspace, Node3D)

public:
	Wordspace();
	~Wordspace() override;

	void _ready() override;
	void _process(double p_delta) override;
	void _unhandled_input(const Ref<InputEvent> &p_event) override;
	void _exit_tree() override;

	void set_mcp_port(int p_port) { mcp_port = p_port; }
	int get_mcp_port() const { return mcp_port; }
	void set_claude_path(const String &p_path) { claude_path = p_path; }
	String get_claude_path() const { return claude_path; }

	// Sends a spoken (for now typed) request to Claude, with pointing info from the given ray.
	void send_request(const String &p_text, const Vector3 &p_ray_origin, const Vector3 &p_ray_dir, const String &p_hand);

protected:
	static void _bind_methods();

private:
	void build_rig();
	void build_world();
	void start_mcp();
	void start_claude();
	void poll_claude();
	void set_status(const String &p_text);
	void on_controller_button(const String &p_name, const String &p_hand);

	wordspace::ToolResult handle_tool(const std::string &p_name, const nlohmann::json &p_args);
	nlohmann::json tool_definitions() const;
	nlohmann::json describe_object(Node3D *p_obj) const;
	Node3D *find_object(const String &p_id) const;

	int mcp_port = 7878;
	String claude_path = "claude";
	bool xr_active = false;
	int next_object_id = 1;
	String pending_say; // --say="..." sends this once at startup (for automated tests)
	double uptime = 0.0;

	XROrigin3D *origin = nullptr;
	XRCamera3D *camera = nullptr;
	XRController3D *left_hand = nullptr;
	XRController3D *right_hand = nullptr;
	Label3D *status_label = nullptr;
	Node3D *objects_root = nullptr;

	wordspace::McpServer mcp;
	wordspace::ClaudeSession claude;
};

} // namespace godot
