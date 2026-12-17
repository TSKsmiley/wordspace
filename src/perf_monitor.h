// Performance tooling for Claude, so "I'm lagging, fix it" can be diagnosed from
// inside the world. Every frame it records a cheap sample (frame time, CPU time
// in scripts / the app / physics / rendering, GPU time, draw calls, triangles,
// node and physics counts, shader compiles) into a 30 s history. The
// profile_performance tool turns a window of that history into a report: frame
// rate and hitches, what the bottleneck is, the costliest behaviors, and the
// objects in the world ranked by what makes them heavy (triangles, lights with
// shadows, particles, awake bodies, trimesh colliders, transparent surfaces,
// node counts, behavior time), plus plain-language hints for the headset.
// With fresh=true the tool waits and measures a new window, so Claude can pause
// a suspect (set_behavior_enabled, hide an object) and compare.
#pragma once

#include "mcp_server.h"

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/viewport.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace godot {
class BehaviorHost;
}

namespace wordspace {

class PerfMonitor {
public:
	struct Setup {
		godot::Node3D *root = nullptr; // the Wordspace node (scenery lives under it)
		godot::Node3D *objects = nullptr; // Claude's objects
		godot::Viewport *viewport = nullptr; // the main (XR) viewport, for GPU timing
		godot::BehaviorHost *behaviors = nullptr;
		McpServer *mcp = nullptr; // to answer fresh=true calls later
		std::function<double()> target_fps;
		std::function<std::string()> quality; // current graphics quality name
		std::function<std::string()> foveation; // "eye", "fixed" or "off" (always "off" flatscreen)
		bool xr = false;
	};

	void setup(const Setup &p_setup);
	~PerfMonitor();
	// Call first thing in the app's _process and last thing in it, to time the app's own work.
	void begin_frame();
	void end_frame();

	static nlohmann::json definitions();
	static std::string instructions();
	static bool handles(const std::string &p_name);
	ToolResult call(const std::string &p_name, const nlohmann::json &p_args);
	// Short summary of the last p_seconds for get_performance.
	nlohmann::json summary(double p_seconds) const;
	// Compact numbers for the development log's perf samples (no scene walk: cheap enough every few seconds).
	nlohmann::json log_sample(double p_seconds) const;

	struct Sample {
		double t = 0.0; // uptime when the frame ended
		float frame_ms = 0.0f; // wall time since the previous frame
		float process_ms = 0.0f; // the process step: every _process, timers, tweens, signals (no drawing)
		float physics_ms = 0.0f; // physics steps incl. _physics_process and body signals
		float app_ms = 0.0f; // Wordspace's own C++ per-frame work, behaviors included
		float behaviors_ms = 0.0f; // all behaviors' _tick()
		float gpu_ms = 0.0f; // render time on the GPU (0: not measured)
		float render_cpu_ms = 0.0f; // drawing on the CPU (waits for the GPU too when it is behind)
		uint32_t draw_calls = 0;
		uint32_t primitives = 0;
		uint32_t visible_objects = 0;
		uint32_t nodes = 0;
		uint32_t orphans = 0;
		uint32_t active_bodies = 0;
		uint64_t pipelines = 0; // cumulative shader pipeline compilations
	};
	// The newest frame's sample, or nullptr.
	const Sample *last_sample() const;

private:
	nlohmann::json report(double p_seconds, int p_top) const;
	nlohmann::json frame_stats(const std::vector<const Sample *> &p_w, double p_budget_ms) const;
	nlohmann::json object_costs(double p_seconds, int p_top, nlohmann::json &r_totals, std::vector<std::string> &r_hints) const;
	std::vector<const Sample *> window(double p_seconds) const;
	int64_t mesh_triangles(godot::Object *p_mesh) const;
	double now() const;

	// Phase marks from engine signals: SceneTree physics_frame and process_frame (start of
	// each physics step and of the process step), RenderingServer frame_pre/post_draw.
	static PerfMonitor *instance;
	static void on_physics_frame();
	static void on_process_frame();
	static void on_pre_draw();
	static void on_post_draw();
	void finish_frame(uint64_t p_now);

	struct Frame {
		uint64_t process_begin = 0;
		uint64_t pre_draw = 0;
		uint64_t post_draw = 0;
		double physics_usec = 0.0;
		double app_usec = 0.0;
		double behaviors_usec = 0.0;
	};
	Frame cur; // the frame in progress
	uint64_t physics_begin = 0; // first physics step before the next process step
	uint64_t app_begin = 0;
	uint64_t start_usec = 0;

	Setup s;
	std::deque<Sample> samples; // the last HISTORY_SECONDS seconds
	double uptime = 0.0;
	bool measuring_gpu = false;
	bool connected = false;

	struct Pending {
		uint64_t token = 0;
		double until = 0.0;
		double seconds = 0.0;
		int top = 8;
	};
	std::vector<Pending> pending;
	uint64_t next_token = (1ull << 62) + 1; // apart from WorldTools tokens (counting up from 1)
	mutable std::map<uint64_t, int64_t> triangle_cache; // non-ArrayMesh meshes by instance id

public:
	static constexpr double HISTORY_SECONDS = 30.0;
};

} // namespace wordspace
