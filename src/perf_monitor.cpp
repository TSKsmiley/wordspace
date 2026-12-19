#include "perf_monitor.h"

#include "behavior.h"
#include "behavior_host.h"
#include "json_util.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/concave_polygon_shape3d.hpp>
#include <godot_cpp/classes/cpu_particles3d.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/geometry_instance3d.hpp>
#include <godot_cpp/classes/gpu_particles3d.hpp>
#include <godot_cpp/classes/light3d.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/omni_light3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/performance.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/rigid_body3d.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/spot_light3d.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

double r1(double v) {
	return std::round(v * 10.0) / 10.0;
}
double r2(double v) {
	return std::round(v * 100.0) / 100.0;
}
std::string fmt(const char *p_format, double a, double b = 0.0, double c = 0.0) {
	char buf[256];
	snprintf(buf, sizeof(buf), p_format, a, b, c);
	return buf;
}
json num(const std::string &p_desc) {
	return { { "type", "number" }, { "description", p_desc } };
}

// Heuristic limits for a standalone headset (mobile GPU, two eyes at 90 Hz). Only for
// hints: the report always gives the real numbers.
constexpr double TRIS_OBJECT = 300000;
constexpr double TRIS_FRAME = 1500000;
constexpr double DRAW_CALLS = 400;
constexpr double PARTICLES = 5000;
constexpr int SHADOW_LIGHTS = 1; // omni/spot with shadows
constexpr int LIGHTS = 8; // the Mobile renderer lights a mesh with at most 8 omni + 8 spot
constexpr double AWAKE_BODIES = 150;
constexpr double TRANSPARENT = 40;
constexpr double BEHAVIOR_MS = 1.0;

} // namespace

PerfMonitor *PerfMonitor::instance = nullptr;

static uint64_t ticks() {
	return Time::get_singleton()->get_ticks_usec();
}

void PerfMonitor::setup(const Setup &p_setup) {
	s = p_setup;
	start_usec = ticks();
	RenderingServer *rs = RenderingServer::get_singleton();
	if (s.viewport) {
		rs->viewport_set_measure_render_time(s.viewport->get_viewport_rid(), true);
		measuring_gpu = true;
	}
	instance = this;
	if (s.root && s.root->get_tree()) {
		SceneTree *tree = s.root->get_tree();
		tree->connect("physics_frame", callable_mp_static(&PerfMonitor::on_physics_frame));
		tree->connect("process_frame", callable_mp_static(&PerfMonitor::on_process_frame));
		rs->connect("frame_pre_draw", callable_mp_static(&PerfMonitor::on_pre_draw));
		rs->connect("frame_post_draw", callable_mp_static(&PerfMonitor::on_post_draw));
		connected = true;
	}
}

PerfMonitor::~PerfMonitor() {
	if (instance == this) {
		instance = nullptr;
	}
	if (connected) {
		RenderingServer *rs = RenderingServer::get_singleton();
		if (rs) {
			rs->disconnect("frame_pre_draw", callable_mp_static(&PerfMonitor::on_pre_draw));
			rs->disconnect("frame_post_draw", callable_mp_static(&PerfMonitor::on_post_draw));
		}
	}
}

double PerfMonitor::now() const {
	return uptime;
}

void PerfMonitor::on_physics_frame() {
	if (instance && instance->physics_begin == 0) {
		instance->physics_begin = ticks();
	}
}

void PerfMonitor::on_process_frame() {
	if (!instance) {
		return;
	}
	PerfMonitor &m = *instance;
	uint64_t t = ticks();
	double physics = m.physics_begin ? (double)(t - m.physics_begin) : 0.0;
	m.physics_begin = 0;
	if (m.cur.process_begin) {
		m.finish_frame(t);
	}
	m.cur = Frame();
	m.cur.process_begin = t;
	m.cur.physics_usec = physics;
}

void PerfMonitor::on_pre_draw() {
	if (instance) {
		instance->cur.pre_draw = ticks();
	}
}

void PerfMonitor::on_post_draw() {
	if (instance) {
		instance->cur.post_draw = ticks();
	}
}

void PerfMonitor::begin_frame() {
	app_begin = ticks();
}

void PerfMonitor::end_frame() {
	if (app_begin) {
		cur.app_usec = (double)(ticks() - app_begin);
		cur.behaviors_usec = s.behaviors ? s.behaviors->last_frame_tick_usec : 0.0;
	}
}

// Called at the start of the next process step, so the frame's wall time covers everything:
// waiting for the headset, physics, process, drawing.
void PerfMonitor::finish_frame(uint64_t p_now) {
	uptime = (p_now - start_usec) / 1e6;
	Performance *p = Performance::get_singleton();
	RenderingServer *rs = RenderingServer::get_singleton();
	const Frame &f = cur;
	Sample x;
	x.t = uptime;
	x.frame_ms = (float)((p_now - f.process_begin) / 1000.0);
	x.physics_ms = (float)(f.physics_usec / 1000.0);
	x.app_ms = (float)(f.app_usec / 1000.0);
	x.behaviors_ms = (float)(f.behaviors_usec / 1000.0);
	// Without drawing (headless) the process step has no end mark: count only the app.
	x.process_ms = f.pre_draw > f.process_begin ? (float)((f.pre_draw - f.process_begin) / 1000.0) : x.app_ms;
	if (f.post_draw > f.pre_draw && f.pre_draw) {
		x.render_cpu_ms = (float)((f.post_draw - f.pre_draw) / 1000.0);
	}
	if (measuring_gpu && s.viewport) {
		x.gpu_ms = (float)rs->viewport_get_measured_render_time_gpu(s.viewport->get_viewport_rid());
	}
	x.draw_calls = (uint32_t)p->get_monitor(Performance::RENDER_TOTAL_DRAW_CALLS_IN_FRAME);
	x.primitives = (uint32_t)p->get_monitor(Performance::RENDER_TOTAL_PRIMITIVES_IN_FRAME);
	x.visible_objects = (uint32_t)p->get_monitor(Performance::RENDER_TOTAL_OBJECTS_IN_FRAME);
	x.nodes = (uint32_t)p->get_monitor(Performance::OBJECT_NODE_COUNT);
	x.orphans = (uint32_t)p->get_monitor(Performance::OBJECT_ORPHAN_NODE_COUNT);
	x.active_bodies = (uint32_t)p->get_monitor(Performance::PHYSICS_3D_ACTIVE_OBJECTS);
	x.pipelines = 0;
	for (Performance::Monitor m : { Performance::PIPELINE_COMPILATIONS_CANVAS, Performance::PIPELINE_COMPILATIONS_MESH,
				 Performance::PIPELINE_COMPILATIONS_SURFACE, Performance::PIPELINE_COMPILATIONS_DRAW,
				 Performance::PIPELINE_COMPILATIONS_SPECIALIZATION }) {
		x.pipelines += (uint64_t)p->get_monitor(m);
	}
	samples.push_back(x);
	while (!samples.empty() && samples.front().t < uptime - HISTORY_SECONDS) {
		samples.pop_front();
	}

	// Fresh measurements that are due.
	for (size_t i = 0; i < pending.size();) {
		if (uptime >= pending[i].until) {
			Pending done = pending[i];
			pending.erase(pending.begin() + i);
			if (s.mcp) {
				json r = report(done.seconds, done.top);
				r["fresh"] = true;
				s.mcp->complete(done.token, { r, false });
			}
		} else {
			i++;
		}
	}
}

std::vector<const PerfMonitor::Sample *> PerfMonitor::window(double p_seconds) const {
	std::vector<const Sample *> out;
	for (auto it = samples.rbegin(); it != samples.rend() && it->t >= uptime - p_seconds; ++it) {
		out.push_back(&*it);
	}
	std::reverse(out.begin(), out.end());
	return out;
}

// ---------------------------------------------------------------------------
// Tools

json PerfMonitor::definitions() {
	return json::array({
			{ { "name", "profile_performance" },
					{ "description",
							"Diagnose lag. Reports the last few seconds of frames: frame rate against the headset's refresh rate, "
							"hitches (frames that missed the refresh), whether the CPU or the GPU is the bottleneck and where CPU time "
							"goes (behaviors' _tick, other scripts/signals/timers/tweens, physics, rendering, the app itself), draw calls, "
							"triangles, node and physics counts, shader compiles, memory; the costliest behaviors (avg/max ms per tick); "
							"and the objects ranked by what makes them heavy (triangles, shadow-casting lights, particles, awake bodies, "
							"trimesh colliders on moving bodies, transparent surfaces, node counts, behavior time), with hints. Use it when "
							"the user says it lags, stutters, is choppy or slow. fresh=true waits `seconds` and measures a new window: "
							"use it after a change (or after pausing a suspect) to compare." },
					{ "inputSchema", { { "type", "object" },
											 { "properties", {
																	 { "seconds", num("Window to report, 1-30 s (fresh: 1-10). Default 5.") },
																	 { "fresh", { { "type", "boolean" }, { "description", "Wait and measure the next `seconds` instead of the recent past." } } },
																	 { "top", num("How many behaviors and objects to list. Default 8.") },
															 } } } } },
	});
}

std::string PerfMonitor::instructions() {
	return "Performance: when the user says it lags, stutters or feels slow, call profile_performance first (the recent "
		   "past already holds the lag they felt; your own thinking also loads the headset, so judge by frame times, not "
		   "only fps). Read `bottleneck` and `hints`, then the costliest behaviors and objects. Confirm a suspect before "
		   "changing it: pause a behavior with set_behavior_enabled or hide an object (set_properties visible=false), "
		   "profile_performance fresh=true, compare, then restore it. Fix the cause: make a slow _tick cheaper (no "
		   "per-frame searches, allocations or spawning; cache nodes; do work every few frames or on signals; move heavy "
		   "computation to a worker thread with run_in_background), free what "
		   "a behavior spawns, replace heavy models (search_models for a lighter one, or a simpler mesh), use "
		   "MultiMeshInstance3D for many copies, turn off shadows on extra lights, lower particle amounts, give moving "
		   "bodies convex or primitive shapes, and lower set_graphics_quality last. Check the result with fresh=true and "
		   "tell the user what you found and changed.";
}

bool PerfMonitor::handles(const std::string &p_name) {
	return p_name == "profile_performance";
}

ToolResult PerfMonitor::call(const std::string &p_name, const json &p_args) {
	if (p_name != "profile_performance") {
		return { "unknown tool: " + p_name, true };
	}
	auto number = [&](const char *k, double d) {
		const json &v = p_args.contains(k) ? p_args[k] : json();
		return v.is_number() ? v.get<double>() : d;
	};
	bool fresh = p_args.value("fresh", false);
	double seconds = number("seconds", 5.0);
	int top = (int)std::clamp(number("top", 8.0), 1.0, 30.0);
	if (fresh) {
		seconds = std::clamp(seconds, 1.0, 10.0);
		if (!s.mcp) {
			return { "fresh measurements are not available here", true };
		}
		Pending p;
		p.token = next_token++;
		p.until = uptime + seconds;
		p.seconds = seconds;
		p.top = top;
		pending.push_back(p);
		ToolResult r;
		r.defer_token = p.token;
		return r;
	}
	return { report(std::clamp(seconds, 1.0, HISTORY_SECONDS), top), false };
}

// ---------------------------------------------------------------------------
// Report

json PerfMonitor::frame_stats(const std::vector<const Sample *> &w, double p_budget_ms) const {
	std::vector<float> ms;
	ms.reserve(w.size());
	for (const Sample *x : w) {
		ms.push_back(x->frame_ms);
	}
	std::vector<float> sorted = ms;
	std::sort(sorted.begin(), sorted.end());
	auto pct = [&](double q) { return sorted.empty() ? 0.0 : (double)sorted[std::min(sorted.size() - 1, (size_t)(q * sorted.size()))]; };
	double sum = 0.0;
	int missed = 0;
	double worst = 0.0, worst_t = 0.0;
	for (const Sample *x : w) {
		sum += x->frame_ms;
		if (x->frame_ms > p_budget_ms * 1.5) {
			missed++;
		}
		if (x->frame_ms > worst) {
			worst = x->frame_ms;
			worst_t = x->t;
		}
	}
	double span = w.empty() ? 0.0 : std::max(1e-3, sum / 1000.0);
	return {
		{ "fps", w.empty() ? 0.0 : r1(w.size() / span) },
		{ "avg_ms", w.empty() ? 0.0 : r2(sum / w.size()) },
		{ "p50_ms", r2(pct(0.5)) },
		{ "p95_ms", r2(pct(0.95)) },
		{ "p99_ms", r2(pct(0.99)) },
		{ "max_ms", r2(worst) },
		{ "worst_seconds_ago", r1(uptime - worst_t) },
		{ "missed_frames", missed },
		{ "missed_percent", w.empty() ? 0.0 : r1(100.0 * missed / w.size()) },
	};
}

json PerfMonitor::summary(double p_seconds) const {
	std::vector<const Sample *> w = window(p_seconds);
	double target = s.target_fps ? s.target_fps() : 60.0;
	json f = frame_stats(w, 1000.0 / target);
	f["seconds"] = p_seconds;
	f["note"] = "profile_performance gives the full breakdown (bottleneck, costly behaviors and objects)";
	return f;
}

const PerfMonitor::Sample *PerfMonitor::last_sample() const {
	return samples.empty() ? nullptr : &samples.back();
}

json PerfMonitor::log_sample(double p_seconds) const {
	std::vector<const Sample *> w = window(p_seconds);
	const double target = s.target_fps ? s.target_fps() : 60.0;
	const double budget = 1000.0 / target;
	json out = frame_stats(w, budget);
	out.erase("worst_seconds_ago");
	out["target_fps"] = target;
	out["frames"] = w.size();
	double process = 0, physics = 0, app = 0, beh = 0, rcpu = 0, gpu = 0, draws = 0, prims = 0, objs = 0;
	int gpu_n = 0, hitches = 0;
	for (const Sample *x : w) {
		process += x->process_ms;
		physics += x->physics_ms;
		app += std::max(0.0f, x->app_ms - x->behaviors_ms);
		beh += x->behaviors_ms;
		rcpu += x->render_cpu_ms;
		if (x->gpu_ms > 0.0f) {
			gpu += x->gpu_ms;
			gpu_n++;
		}
		draws += x->draw_calls;
		prims += x->primitives;
		objs += x->visible_objects;
		if (x->frame_ms > budget * 1.5) {
			hitches++;
		}
	}
	const double n = std::max<size_t>(1, w.size());
	out["cpu_ms_avg"] = { { "behaviors", r2(beh / n) }, { "other_scripts", r2(std::max(0.0, process - app - beh) / n) },
		{ "app", r2(app / n) }, { "physics", r2(physics / n) }, { "render", r2(rcpu / n) } };
	if (gpu_n) {
		out["gpu_ms_avg"] = r2(gpu / gpu_n);
	}
	out["draw_calls"] = (int64_t)(draws / n);
	out["triangles"] = (int64_t)(prims / n);
	out["objects_drawn"] = (int64_t)(objs / n);
	out["hitches"] = hitches;
	if (w.size() >= 2) {
		out["shader_compiles"] = w.back()->pipelines >= w.front()->pipelines ? w.back()->pipelines - w.front()->pipelines : 0;
	}
	if (!w.empty()) {
		out["nodes"] = w.back()->nodes;
		out["active_bodies"] = w.back()->active_bodies;
		out["orphan_nodes"] = w.back()->orphans;
	}
	Performance *p = Performance::get_singleton();
	out["video_mem_mb"] = r1(p->get_monitor(Performance::RENDER_VIDEO_MEM_USED) / 1048576.0);
	out["quality"] = s.quality ? s.quality() : std::string();
	out["foveation"] = s.foveation ? s.foveation() : std::string();
	if (s.behaviors) {
		json all = s.behaviors->tick_profile(p_seconds);
		out["behaviors"] = all.size();
		json top = json::array();
		for (const json &b : all) {
			if (top.size() >= 3 || b.value("ms_per_s", 0.0) < 0.05) {
				break;
			}
			top.push_back({ { "behavior_id", b["behavior_id"] }, { "script", b["script"] }, { "ms_per_s", b["ms_per_s"] }, { "max_ms", b["max_ms"] } });
		}
		if (!top.empty()) {
			out["top_behaviors"] = top;
		}
	}
	return out;
}

json PerfMonitor::report(double p_seconds, int p_top) const {
	std::vector<const Sample *> w = window(p_seconds);
	const double target = s.target_fps ? s.target_fps() : 60.0;
	const double budget = 1000.0 / target;
	json out;
	out["window_seconds"] = p_seconds;
	out["frames"] = w.size();
	out["target_fps"] = target;
	out["frame_budget_ms"] = r2(budget);
	out["frame"] = frame_stats(w, budget);
	std::vector<std::string> hints;

	// Averages and peaks of the per-frame parts.
	struct Acc {
		double sum = 0.0, max = 0.0;
		void add(double v) {
			sum += v;
			max = std::max(max, v);
		}
	};
	Acc process, physics, app, beh, gpu, rcpu, other, draws, prims, objs;
	int gpu_n = 0;
	for (const Sample *x : w) {
		process.add(x->process_ms);
		physics.add(x->physics_ms);
		app.add(std::max(0.0f, x->app_ms - x->behaviors_ms));
		beh.add(x->behaviors_ms);
		other.add(std::max(0.0f, x->process_ms - x->app_ms));  // process_ms has no drawing in it
		rcpu.add(x->render_cpu_ms);
		if (x->gpu_ms > 0.0f) {
			gpu.add(x->gpu_ms);
			gpu_n++;
		}
		draws.add(x->draw_calls);
		prims.add(x->primitives);
		objs.add(x->visible_objects);
	}
	const double n = std::max<size_t>(1, w.size());
	auto am = [&](const Acc &a, double div) { return json{ { "avg", r2(a.sum / div) }, { "max", r2(a.max) } }; };
	out["cpu_ms"] = {
		{ "behaviors_tick", am(beh, n) },
		{ "other_scripts", am(other, n) },
		{ "app", am(app, n) },
		{ "physics", am(physics, n) },
		{ "render", am(rcpu, n) },
		{ "note", "per frame, phases don't overlap. behaviors_tick: all behaviors' _tick(). other_scripts: the rest of the process "
				  "step: every other _process, signal handler, timer and tween (incl. behaviors' signal handlers and nodes they "
				  "made) and engine work. app: Wordspace itself (voice, UI, tools). physics: physics steps incl. body signals. "
				  "render: drawing on the CPU (includes waiting for the GPU when it is behind)." },
	};
	if (s.behaviors) {
		json bg = s.behaviors->background_profile(p_seconds);
		bg["note"] = "behaviors' run_in_background work on worker threads, in ms of CPU per second; it holds up frames only when it "
					 "saturates the CPU cores (see host)";
		out["background"] = bg;
		int cores = OS::get_singleton()->get_processor_count();
		if (bg.value("ms_per_s", 0.0) > 1000.0 * std::max(1, cores - 2) * 0.6) {
			hints.push_back(fmt("Background work uses %.0f ms of CPU per second across worker threads, near what the cores can give: "
								"it competes with the frame. Do less of it or less often.",
					bg.value("ms_per_s", 0.0)));
		}
	}
		out["gpu_ms"] = gpu_n ? am(gpu, gpu_n) : json(nullptr);
	if (!gpu_n) {
		out["gpu_note"] = "GPU time is not measured with this renderer";
	}
	out["rendering"] = {
		{ "draw_calls", { { "avg", (int64_t)(draws.sum / n) }, { "max", (int64_t)draws.max } } },
		{ "triangles", { { "avg", (int64_t)(prims.sum / n) }, { "max", (int64_t)prims.max } } },
		{ "objects_drawn", { { "avg", (int64_t)(objs.sum / n) }, { "max", (int64_t)objs.max } } },
		{ "graphics_quality", s.quality ? s.quality() : std::string() },
	};
	if (s.xr) {
		out["rendering"]["note"] = "counts are for both eyes";
	}

	// Trends and hitches.
	Performance *p = Performance::get_singleton();
	int64_t nodes_now = (int64_t)p->get_monitor(Performance::OBJECT_NODE_COUNT);
	double node_rate = 0.0;
	uint64_t compiles = 0;
	int hitches = 0, hitch_compiles = 0, hitch_behaviors = 0, hitch_physics = 0, hitch_gpu = 0;
	if (w.size() >= 2) {
		double span = std::max(0.5, w.back()->t - w.front()->t);
		node_rate = ((double)w.back()->nodes - (double)w.front()->nodes) / span;
		compiles = w.back()->pipelines >= w.front()->pipelines ? w.back()->pipelines - w.front()->pipelines : 0;
		for (size_t i = 1; i < w.size(); i++) {
			const Sample *x = w[i];
			if (x->frame_ms <= budget * 1.5) {
				continue;
			}
			hitches++;
			// A frame's costs show up in the sample of the frame after it.
			const Sample *a = x;
			const Sample *b = i + 1 < w.size() ? w[i + 1] : x;
			if (b->pipelines > w[i - 1]->pipelines) {
				hitch_compiles++;
			}
			if (std::max(a->behaviors_ms, b->behaviors_ms) > budget * 0.5) {
				hitch_behaviors++;
			}
			if (std::max(a->physics_ms, b->physics_ms) > budget * 0.5) {
				hitch_physics++;
			}
			if (std::max(a->gpu_ms, b->gpu_ms) > budget) {
				hitch_gpu++;
			}
		}
	}
	out["scene"] = {
		{ "nodes", nodes_now },
		{ "nodes_change_per_second", r1(node_rate) },
		{ "orphan_nodes", (int64_t)p->get_monitor(Performance::OBJECT_ORPHAN_NODE_COUNT) },
		{ "objects", (int64_t)p->get_monitor(Performance::OBJECT_COUNT) },
		{ "resources", (int64_t)p->get_monitor(Performance::OBJECT_RESOURCE_COUNT) },
	};
	out["physics"] = {
		{ "active_bodies", (int64_t)p->get_monitor(Performance::PHYSICS_3D_ACTIVE_OBJECTS) },
		{ "collision_pairs", (int64_t)p->get_monitor(Performance::PHYSICS_3D_COLLISION_PAIRS) },
		{ "islands", (int64_t)p->get_monitor(Performance::PHYSICS_3D_ISLAND_COUNT) },
	};
	out["memory_mb"] = {
		{ "cpu", r1(p->get_monitor(Performance::MEMORY_STATIC) / 1048576.0) },
		{ "video", r1(p->get_monitor(Performance::RENDER_VIDEO_MEM_USED) / 1048576.0) },
		{ "textures", r1(p->get_monitor(Performance::RENDER_TEXTURE_MEM_USED) / 1048576.0) },
	};
	out["hitches"] = {
		{ "count", hitches },
		{ "with_shader_compiles", hitch_compiles },
		{ "with_slow_behaviors", hitch_behaviors },
		{ "with_slow_physics", hitch_physics },
		{ "with_slow_gpu", hitch_gpu },
		{ "shader_compiles_in_window", compiles },
	};
	{
		double load[3] = { 0, 0, 0 };
		std::ifstream f("/proc/loadavg");
		if (f >> load[0] >> load[1] >> load[2]) {
			out["host"] = { { "load_1min", load[0] }, { "cpu_cores", OS::get_singleton()->get_processor_count() } };
		}
	}

	// Per second, so Claude can tell steady lag from spikes.
	json timeline = json::array();
	if (!w.empty()) {
		int64_t first = (int64_t)std::floor(uptime - w.front()->t);
		for (int64_t ago = first; ago >= 0; ago--) {
			int frames = 0;
			double worst = 0.0;
			for (const Sample *x : w) {
				double a = uptime - x->t;
				if (a >= ago && a < ago + 1) {
					frames++;
					worst = std::max(worst, (double)x->frame_ms);
				}
			}
			if (frames) {
				timeline.push_back({ { "seconds_ago", ago }, { "frames", frames }, { "worst_ms", r1(worst) } });
			}
		}
	}
	out["per_second"] = timeline;

	// Behaviors.
	json behaviors = json::array();
	if (s.behaviors) {
		json all = s.behaviors->tick_profile(p_seconds);
		int disabled = 0;
		for (const json &b : all) {
			if (!b.value("enabled", true)) {
				disabled++;
			}
			if ((int)behaviors.size() < p_top) {
				behaviors.push_back(b);
			}
		}
		out["behaviors_total"] = all.size();
		if (disabled) {
			out["behaviors_paused_or_switched_off"] = disabled;
		}
		for (const json &b : behaviors) {
			double avg = b.value("avg_ms", 0.0), mx = b.value("max_ms", 0.0);
			std::string id = b.value("behavior_id", "");
			std::string script = b.value("script", "");
			if (avg > BEHAVIOR_MS) {
				hints.push_back("Behavior " + id + " (" + script + ") takes " + fmt("%.2f ms per frame on average", avg) +
						": make its _tick cheaper (cache nodes, avoid per-frame searches/allocations, do heavy work every few frames), "
						"or move heavy computation to run_in_background(work, done).");
			} else if (mx > budget * 0.5) {
				hints.push_back("Behavior " + id + " (" + script + ") spikes to " + fmt("%.1f ms", mx) + " in one tick: look for occasional heavy work (spawning, loading, loops).");
			}
		}
	}
	out["behaviors"] = behaviors;

	// Objects.
	json totals;
	out["objects"] = object_costs(p_seconds, p_top, totals, hints);
	out["object_totals"] = totals;

	// Bottleneck.
	double cpu_avg = (process.sum + physics.sum + rcpu.sum) / n; // the three phases don't overlap
	double gpu_avg = gpu_n ? gpu.sum / gpu_n : 0.0;
	const json &fr = out["frame"];
	double avg_frame = fr.value("avg_ms", 0.0);
	bool slow = avg_frame > budget * 1.1;
	bool spiky = fr.value("missed_percent", 0.0) >= 1.0;
	std::string kind, why;
	if (w.size() < 10) {
		kind = "unknown";
		why = "not enough frames recorded yet";
	} else if (!slow && !spiky) {
		kind = "none";
		why = fmt("running at the target (%.1f ms avg against a %.1f ms budget)", avg_frame, budget);
	} else if (gpu_n && gpu_avg > budget * 0.85 && gpu_avg >= (process.sum + physics.sum) / n) {
		// Drawing on the CPU waits for the GPU when the GPU is behind, so compare against the rest.
		kind = "gpu";
		why = fmt("the GPU needs %.1f ms per frame against a %.1f ms budget: too much to draw (triangles, lights with shadows, "
				  "transparency/overdraw, particles, graphics quality)",
				gpu_avg, budget);
	} else if (slow && cpu_avg > budget * 0.7) {
		struct Part {
			const char *name;
			double ms;
		};
		Part parts[] = { { "behaviors_tick", beh.sum / n }, { "other_scripts", other.sum / n }, { "physics", physics.sum / n },
			{ "render", rcpu.sum / n }, { "app", app.sum / n } };
		const Part *top = std::max_element(std::begin(parts), std::end(parts), [](const Part &a, const Part &b) { return a.ms < b.ms; });
		kind = std::string("cpu_") + top->name;
		why = fmt("the CPU needs %.1f ms per frame against a %.1f ms budget; most of it is ", cpu_avg, budget) + top->name +
				fmt(" (%.1f ms)", top->ms);
	} else if (spiky && !slow) {
		kind = "hitches";
		why = "the average is fine but some frames take far longer (see hitches: shader compiles, behavior spikes, physics, spawning)";
	} else {
		kind = "external";
		why = "frames are slow but neither the app's CPU work nor the GPU explain it: other processes may be loading the "
			  "device (see host.load_1min)";
	}
	out["bottleneck"] = { { "kind", kind }, { "why", why } };

	// General hints.
	if (draws.sum / n > DRAW_CALLS) {
		hints.push_back(fmt("%.0f draw calls per frame: merge static meshes or use MultiMeshInstance3D for many copies of one mesh.", draws.sum / n));
	}
	if (prims.sum / n > TRIS_FRAME) {
		hints.push_back(fmt("%.1f M triangles drawn per frame: use lighter models (see objects).", prims.sum / n / 1e6));
	}
	if (node_rate > 20) {
		hints.push_back(fmt("The node count grows by %.0f per second: something keeps spawning without freeing (queue_free what you spawn, or reuse it).", node_rate));
	}
	int64_t orphans = (int64_t)p->get_monitor(Performance::OBJECT_ORPHAN_NODE_COUNT);
	if (orphans > 500) {
		hints.push_back(fmt("%.0f orphan nodes: nodes removed with remove_child() but never freed; use queue_free().", (double)orphans));
	}
	if (hitch_compiles > 0) {
		hints.push_back(fmt("%.0f hitches came with shader compiles: new materials or shaders compile the first time they are drawn; reuse materials, or show new ones briefly up front.", hitch_compiles));
	}
	if (out["physics"]["active_bodies"].get<int64_t>() > AWAKE_BODIES) {
		hints.push_back("Many awake physics bodies: let them sleep (can_sleep), freeze ones that should not move, remove settled debris.");
	}
	if (other.sum / n > 2.0 && other.sum / n > beh.sum / n) {
		hints.push_back(fmt("%.1f ms per frame goes to scripts outside behaviors' _tick (signal handlers, timers, tweens, _process of nodes): "
							"pause behaviors that use signals one at a time to find it.",
				other.sum / n));
	}
	if (kind == "gpu") {
		std::vector<std::pair<int64_t, std::string>> heavy;
		for (const json &o : out["objects"]) {
			if (o.value("triangles", (int64_t)0) > 20000) {
				heavy.push_back({ o.value("triangles", (int64_t)0), o.value("object_id", "") });
			}
		}
		std::sort(heavy.rbegin(), heavy.rend());
		std::string list;
		for (size_t i = 0; i < heavy.size() && i < 3; i++) {
			list += (i ? ", " : "") + heavy[i].second + fmt(" (%.0fk triangles)", heavy[i].first / 1000.0);
		}
		hints.push_back("GPU-bound." + (list.empty() ? std::string() : " Heaviest geometry: " + list + ".") +
				" Hide a suspect (set_properties visible=false) and measure with fresh=true to see what it costs.");
	}
	if (s.xr && s.foveation && s.foveation() == "off" && kind == "gpu") {
		hints.push_back("Foveated rendering is off: set_graphics_quality foveation=eye renders the periphery lighter, which the user can't see.");
	}
	if (s.quality && s.quality() == "max" && kind == "gpu") {
		hints.push_back("Graphics quality is max: set_graphics_quality balanced or performance as a last step.");
	}
	if (kind == "external") {
		hints.push_back("If you are in the middle of a long turn, your own work (speech, Claude) loads the headset too: measure again with fresh=true once things are quiet.");
	}
	out["hints"] = hints;
	return out;
}

int64_t PerfMonitor::mesh_triangles(Object *p_mesh) const {
	if (ArrayMesh *am = Object::cast_to<ArrayMesh>(p_mesh)) {
		int64_t t = 0;
		for (int i = 0; i < am->get_surface_count(); i++) {
			if (am->surface_get_primitive_type(i) != Mesh::PRIMITIVE_TRIANGLES && am->surface_get_primitive_type(i) != Mesh::PRIMITIVE_TRIANGLE_STRIP) {
				continue;
			}
			int64_t idx = am->surface_get_array_index_len(i);
			t += (idx > 0 ? idx : am->surface_get_array_len(i)) / 3;
		}
		return t;
	}
	Mesh *m = Object::cast_to<Mesh>(p_mesh);
	if (!m) {
		return 0;
	}
	// Primitive meshes (BoxMesh, SphereMesh, ...) build their arrays on demand; their parameters
	// can change, so key the cache by the mesh's id and its face count is recounted when it's new.
	uint64_t id = m->get_instance_id();
	auto it = triangle_cache.find(id);
	if (it != triangle_cache.end()) {
		return it->second;
	}
	int64_t t = m->get_faces().size() / 3;
	triangle_cache[id] = t;
	return t;
}

json PerfMonitor::object_costs(double p_seconds, int p_top, json &r_totals, std::vector<std::string> &r_hints) const {
	struct Cost {
		std::string id;
		std::string kind;
		int64_t nodes = 0, meshes = 0, surfaces = 0, triangles = 0, particles = 0;
		int lights = 0, shadow_lights = 0, rigid_bodies = 0, awake_bodies = 0, trimesh_on_moving = 0, transparent = 0, hidden_nodes = 0;
		double behavior_ms = 0.0;
		double score = 0.0;
	};
	std::vector<Cost> costs;
	triangle_cache.clear(); // primitive meshes may have changed since the last report

	auto transparent_material = [](const Ref<Material> &m) {
		BaseMaterial3D *b = Object::cast_to<BaseMaterial3D>(m.ptr());
		return b && b->get_transparency() != BaseMaterial3D::TRANSPARENCY_DISABLED && b->get_transparency() != BaseMaterial3D::TRANSPARENCY_ALPHA_SCISSOR;
	};

	auto measure = [&](Node *p_top, const std::string &p_id, const std::string &p_kind) {
		Cost c;
		c.id = p_id;
		c.kind = p_kind;
		std::vector<Node *> stack = { p_top };
		while (!stack.empty()) {
			Node *n = stack.back();
			stack.pop_back();
			c.nodes++;
			for (int i = 0; i < n->get_child_count(); i++) {
				stack.push_back(n->get_child(i));
			}
			Node3D *n3 = Object::cast_to<Node3D>(n);
			bool visible = !n3 || n3->is_visible_in_tree();
			if (!visible) {
				c.hidden_nodes++;
			}
			if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(n)) {
				Ref<Mesh> mesh = mi->get_mesh();
				if (visible && mesh.is_valid()) {
					c.meshes++;
					c.surfaces += mesh->get_surface_count();
					c.triangles += mesh_triangles(mesh.ptr());
					bool tr = transparent_material(mi->get_material_override());
					for (int i = 0; !tr && i < mesh->get_surface_count(); i++) {
						Ref<Material> m = mi->get_surface_override_material(i);
						tr = transparent_material(m.is_valid() ? m : mesh->surface_get_material(i));
					}
					if (tr || mi->get_transparency() > 0.0) {
						c.transparent++;
					}
				}
			} else if (MultiMeshInstance3D *mm = Object::cast_to<MultiMeshInstance3D>(n)) {
				Ref<MultiMesh> multi = mm->get_multimesh();
				if (visible && multi.is_valid() && multi->get_mesh().is_valid()) {
					int64_t count = multi->get_visible_instance_count() >= 0 ? multi->get_visible_instance_count() : multi->get_instance_count();
					c.meshes++;
					c.surfaces += multi->get_mesh()->get_surface_count();
					c.triangles += count * mesh_triangles(multi->get_mesh().ptr());
				}
			} else if (Light3D *l = Object::cast_to<Light3D>(n)) {
				if (visible && !Object::cast_to<DirectionalLight3D>(n)) {
					c.lights++;
					if (l->has_shadow()) {
						c.shadow_lights++;
					}
				}
			} else if (GPUParticles3D *gp = Object::cast_to<GPUParticles3D>(n)) {
				if (visible && gp->is_emitting()) {
					c.particles += gp->get_amount();
				}
			} else if (CPUParticles3D *cp = Object::cast_to<CPUParticles3D>(n)) {
				if (visible && cp->is_emitting()) {
					c.particles += cp->get_amount();
				}
			} else if (RigidBody3D *rb = Object::cast_to<RigidBody3D>(n)) {
				c.rigid_bodies++;
				if (!rb->is_sleeping() && !rb->is_freeze_enabled()) {
					c.awake_bodies++;
				}
			} else if (CollisionShape3D *cs = Object::cast_to<CollisionShape3D>(n)) {
				RigidBody3D *body = Object::cast_to<RigidBody3D>(cs->get_parent());
				if (body && !body->is_freeze_enabled() && Object::cast_to<ConcavePolygonShape3D>(cs->get_shape().ptr())) {
					c.trimesh_on_moving++;
				}
			}
		}
		if (s.behaviors) {
			c.behavior_ms = s.behaviors->tick_ms_under(p_top, p_seconds);
		}
		const double budget = 1000.0 / (s.target_fps ? s.target_fps() : 60.0);
		c.score = c.behavior_ms / budget * 4.0 + c.triangles / TRIS_OBJECT + c.shadow_lights * 0.6 + c.lights * 0.1 +
				c.particles / (double)PARTICLES + c.awake_bodies / 50.0 + c.trimesh_on_moving * 0.5 + c.transparent / 20.0 +
				c.surfaces / 200.0 + c.nodes / 3000.0;
		costs.push_back(c);
	};

	if (s.objects) {
		for (int i = 0; i < s.objects->get_child_count(); i++) {
			Node *c = s.objects->get_child(i);
			measure(c, to_std(c->get_name()), "object");
		}
	}
	if (s.root) {
		if (Node *wb = s.root->get_node_or_null(NodePath("WorldBehaviors"))) {
			measure(wb, "world", "world behaviors");
		}
		for (int i = 0; i < s.root->get_child_count(); i++) {
			Node *c = s.root->get_child(i);
			if (c->has_meta("wordspace_scenery")) {
				measure(c, to_std(c->get_name()), "scenery");
			}
		}
	}

	Cost total;
	for (const Cost &c : costs) {
		total.nodes += c.nodes;
		total.meshes += c.meshes;
		total.surfaces += c.surfaces;
		total.triangles += c.triangles;
		total.particles += c.particles;
		total.lights += c.lights;
		total.shadow_lights += c.shadow_lights;
		total.rigid_bodies += c.rigid_bodies;
		total.awake_bodies += c.awake_bodies;
		total.trimesh_on_moving += c.trimesh_on_moving;
		total.transparent += c.transparent;
	}
	r_totals = {
		{ "top_level_objects", costs.size() },
		{ "nodes", total.nodes },
		{ "mesh_instances", total.meshes },
		{ "surfaces", total.surfaces },
		{ "triangles", total.triangles },
		{ "lights", total.lights },
		{ "shadow_lights", total.shadow_lights },
		{ "particles", total.particles },
		{ "rigid_bodies", total.rigid_bodies },
		{ "awake_bodies", total.awake_bodies },
		{ "transparent_meshes", total.transparent },
		{ "note", "the world's own objects, scenery and world behaviors, visible parts only (the user's hands and HUD are not counted)" },
	};

	std::stable_sort(costs.begin(), costs.end(), [](const Cost &a, const Cost &b) { return a.score > b.score; });
	json out = json::array();
	for (const Cost &c : costs) {
		if ((int)out.size() >= p_top || c.score < 0.01) {
			break;
		}
		json j = { { "object_id", c.id }, { "nodes", c.nodes } };
		if (c.kind != "object") j["kind"] = c.kind;
		if (c.triangles) j["triangles"] = c.triangles;
		if (c.meshes) j["mesh_instances"] = c.meshes;
		if (c.surfaces) j["surfaces"] = c.surfaces;
		if (c.lights) j["lights"] = c.lights;
		if (c.shadow_lights) j["shadow_lights"] = c.shadow_lights;
		if (c.particles) j["particles"] = c.particles;
		if (c.rigid_bodies) j["rigid_bodies"] = c.rigid_bodies;
		if (c.awake_bodies) j["awake_bodies"] = c.awake_bodies;
		if (c.trimesh_on_moving) j["trimesh_colliders_on_moving_bodies"] = c.trimesh_on_moving;
		if (c.transparent) j["transparent_meshes"] = c.transparent;
		if (c.hidden_nodes) j["hidden_nodes"] = c.hidden_nodes;
		if (c.behavior_ms > 0.005) j["behavior_ms"] = r2(c.behavior_ms);
		j["weight"] = r2(c.score);
		out.push_back(j);
	}

	for (const Cost &c : costs) {
		if (c.triangles > TRIS_OBJECT) {
			r_hints.push_back(c.id + fmt(" has %.0fk triangles: use a lighter model or a simpler mesh.", c.triangles / 1000.0));
		}
		if (c.trimesh_on_moving) {
			r_hints.push_back(c.id + " moves with a trimesh (concave) collider: use convex or primitive shapes (add_physics shape box/convex/parts).");
		}
		if (c.particles > PARTICLES) {
			r_hints.push_back(c.id + fmt(" emits %.0f particles: lower the amount.", (double)c.particles));
		}
	}
	if (total.shadow_lights > SHADOW_LIGHTS) {
		r_hints.push_back(fmt("%.0f omni/spot lights cast shadows: each one redraws the scene; keep shadows on one at most.", total.shadow_lights));
	}
	if (total.lights > LIGHTS) {
		r_hints.push_back(fmt("%.0f omni/spot lights: the headset's renderer lights each mesh with at most 8 of each; fewer, larger lights look the same and cost less.", total.lights));
	}
	if (total.transparent > TRANSPARENT) {
		r_hints.push_back(fmt("%.0f transparent meshes: transparency is drawn back to front and costs overdraw on the headset; make solid what can be solid.", total.transparent));
	}
	return out;
}

} // namespace wordspace
