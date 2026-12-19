// A report of the hardware and runtime the app is running on, for developers (and Claude threads
// working on Wordspace) who can't put the headset on: the OpenXR runtime and system, refresh rates,
// render size, foveation and eye-tracking support, each controller's interaction profile and the
// real controller model's part names (what the tutorial looks up to light the talk button), the GPU
// and the machine. Served by the dev_device_info MCP tool (dev mode or --test-tools, not listed to
// Claude) and written once to the session log as a "device" event in dev mode.
#pragma once

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/node3d.hpp>

#include <vector>

namespace wordspace {

struct DeviceInfoInputs {
	bool xr_active = false;
	godot::Viewport *viewport = nullptr;
	// The OpenXRRenderModelManager under each controller (left first), if any.
	std::vector<godot::Node3D *> controller_models;
	nlohmann::json graphics; // Graphics::status()
};

nlohmann::json device_info(const DeviceInfoInputs &p_in);

} // namespace wordspace
