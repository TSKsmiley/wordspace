#include "devlog_godot.h"

#include "devlog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(__linux__)
#include <unistd.h>
#endif

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

std::string to_std(const godot::String &s) {
	godot::CharString c = s.utf8();
	return std::string(c.get_data(), c.length());
}

bool starts_with(const std::string &s, const char *p) {
	return s.rfind(p, 0) == 0;
}

std::string read_first_line(const std::string &p) {
	std::ifstream f(p);
	std::string line;
	std::getline(f, line);
	return line;
}

double wall_s() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

namespace godot {

void DevLogLogger::_log_error(const String &p_function, const String &p_file, int32_t p_line, const String &p_code,
		const String &p_rationale, bool p_editor_notify, int32_t p_error_type,
		const TypedArray<Ref<ScriptBacktrace>> &p_script_backtraces) {
	static const char *kinds[] = { "error", "warning", "script_error", "shader_error" };
	std::string kind = p_error_type >= 0 && p_error_type <= 3 ? kinds[p_error_type] : "error";
	std::string msg = to_std(p_rationale.is_empty() ? p_code : p_rationale);
	if (!p_rationale.is_empty() && !p_code.is_empty()) {
		msg += " (" + to_std(p_code) + ")";
	}
	std::string where = to_std(p_file) + ":" + std::to_string(p_line);
	if (!p_function.is_empty()) {
		where += " " + to_std(p_function);
	}
	json stack = json::array();
	for (int i = 0; i < p_script_backtraces.size() && stack.size() < 8; i++) {
		Ref<ScriptBacktrace> bt = p_script_backtraces[i];
		if (bt.is_null()) {
			continue;
		}
		for (int f = 0; f < bt->get_frame_count() && stack.size() < 8; f++) {
			stack.push_back(to_std(bt->get_frame_file(f)) + ":" + std::to_string(bt->get_frame_line(f)) + " " + to_std(bt->get_frame_function(f)));
		}
	}
	wordspace::devlog::engine_error(kind, msg, where, stack);
}

void DevLogLogger::_log_message(const String &p_message, bool p_error) {
	// Lines the app also logs as structured events are left out here.
	if (p_message.begins_with("[claude] ") || p_message.begins_with("[voice] ") || p_message.begins_with("[wordspace] -> claude")) {
		return;
	}
	wordspace::devlog::engine_message(to_std(p_message), p_error);
}

} // namespace godot

namespace wordspace::devlog {

SystemCounters::SystemCounters() {
	std::error_code ec;
	for (const auto &e : fs::directory_iterator("/sys/class/thermal", ec)) {
		std::string name = e.path().filename().string();
		if (starts_with(name, "thermal_zone")) {
			std::string type = read_first_line(e.path().string() + "/type");
			zones.push_back({ type, e.path().string() + "/temp" });
		}
	}
	for (const auto &e : fs::directory_iterator("/sys/class/devfreq", ec)) {
		std::string name = e.path().filename().string();
		std::string lower = name;
		std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
		if (lower.find("gpu") != std::string::npos || lower.find("kgsl") != std::string::npos) {
			gpu_freq_path = e.path().string() + "/cur_freq";
			break;
		}
	}
}

json SystemCounters::sample() {
	json out = json::object();
#if defined(__linux__)
	double now = wall_s();
	double span = first ? 0.0 : now - last_wall;

	// GPU busy time per engine, from the DRM driver's per-client fdinfo (msm/freedreno, amdgpu,
	// i915/xe, panfrost...). Summed over this process's DRM clients, so it is the app's own GPU use.
	std::map<std::string, uint64_t> engine_ns;
	uint64_t resident_kib = 0;
	std::string driver;
	std::error_code ec;
	std::map<std::string, bool> seen_clients;
	for (const auto &e : fs::directory_iterator("/proc/self/fdinfo", ec)) {
		std::ifstream f(e.path());
		std::string line, client;
		std::vector<std::pair<std::string, uint64_t>> engines;
		uint64_t resident = 0;
		bool drm = false;
		while (std::getline(f, line)) {
			if (starts_with(line, "drm-driver:")) {
				drm = true;
				std::istringstream(line.substr(11)) >> driver;
			} else if (starts_with(line, "drm-client-id:")) {
				client = line.substr(14);
			} else if (starts_with(line, "drm-engine-") && line.find("capacity") == std::string::npos) {
				size_t colon = line.find(':');
				uint64_t ns = 0;
				std::istringstream(line.substr(colon + 1)) >> ns;
				engines.push_back({ line.substr(11, colon - 11), ns });
			} else if (starts_with(line, "drm-resident-")) {
				size_t colon = line.find(':');
				uint64_t v = 0;
				std::string unit;
				std::istringstream(line.substr(colon + 1)) >> v >> unit;
				resident += unit == "MiB" ? v * 1024 : unit == "KiB" ? v : v / 1024;
			}
		}
		if (!drm || seen_clients[client]) {
			continue;
		}
		seen_clients[client] = true;
		resident_kib += resident;
		for (const auto &en : engines) {
			engine_ns[client + "/" + en.first] = en.second;
		}
	}
	if (!engine_ns.empty()) {
		json busy = json::object();
		double total = 0.0;
		if (span > 0.0) {
			std::map<std::string, double> per_engine;
			for (const auto &kv : engine_ns) {
				auto it = last_engine_ns.find(kv.first);
				if (it != last_engine_ns.end() && kv.second >= it->second) {
					std::string eng = kv.first.substr(kv.first.find('/') + 1);
					per_engine[eng] += (double)(kv.second - it->second) / 1e9;
				}
			}
			for (const auto &kv : per_engine) {
				double pct = std::round(1000.0 * kv.second / span) / 10.0;
				busy[kv.first] = pct;
				total = std::max(total, pct);
			}
			out["gpu_busy_percent"] = total; // the busiest engine
			if (busy.size() > 1) {
				out["gpu_busy_by_engine"] = busy;
			}
		}
		out["gpu_driver"] = driver;
		if (resident_kib) {
			out["gpu_resident_mb"] = std::round(resident_kib / 102.4) / 10.0;
		}
	}
	last_engine_ns = std::move(engine_ns);

	if (!gpu_freq_path.empty()) {
		std::string hz = read_first_line(gpu_freq_path);
		if (!hz.empty()) {
			out["gpu_mhz"] = (int64_t)(std::stoull(hz) / 1000000ull);
		}
	}

	// The app's CPU use (all threads, 100 = one core), from /proc/self/stat utime + stime.
	{
		std::string stat = read_first_line("/proc/self/stat");
		size_t close = stat.rfind(')');
		if (close != std::string::npos) {
			std::istringstream ss(stat.substr(close + 2));
			std::string field;
			uint64_t utime = 0, stime = 0;
			for (int i = 3; i <= 15 && ss >> field; i++) {
				if (i == 14) {
					utime = std::stoull(field);
				} else if (i == 15) {
					stime = std::stoull(field);
				}
			}
			uint64_t ticks = utime + stime;
			long hz = sysconf(_SC_CLK_TCK);
			if (span > 0.0 && hz > 0 && ticks >= last_cpu_ticks) {
				out["cpu_percent"] = std::round(1000.0 * (ticks - last_cpu_ticks) / (double)hz / span) / 10.0;
			}
			last_cpu_ticks = ticks;
		}
	}
	{
		std::ifstream f("/proc/meminfo");
		std::string key;
		uint64_t v;
		std::string unit;
		while (f >> key >> v >> unit) {
			if (key == "MemAvailable:") {
				out["mem_available_mb"] = (int64_t)(v / 1024);
				break;
			}
		}
		std::string rss = read_first_line("/proc/self/statm");
		std::istringstream ss(rss);
		uint64_t size = 0, res = 0;
		if (ss >> size >> res) {
			out["rss_mb"] = (int64_t)(res * (uint64_t)sysconf(_SC_PAGE_SIZE) / 1048576ull);
		}
	}

	// Temperatures: the hottest zone, plus every zone in the first sample so the names are known.
	{
		double hottest = -1000.0;
		std::string hottest_type;
		json all = json::object();
		for (const Zone &z : zones) {
			std::string v = read_first_line(z.path);
			if (v.empty()) {
				continue;
			}
			double c = std::stod(v) / 1000.0;
			if (c > hottest) {
				hottest = c;
				hottest_type = z.type;
			}
			if (first || z.type.find("gpu") != std::string::npos) {
				all[z.type] = std::round(c * 10.0) / 10.0;
			}
		}
		if (hottest > -1000.0) {
			out["temp_max_c"] = std::round(hottest * 10.0) / 10.0;
			out["temp_max_zone"] = hottest_type;
		}
		if (!all.empty()) {
			out[first ? "temps_c" : "gpu_temps_c"] = all;
		}
	}
	last_wall = now;
	first = false;
#endif
	return out;
}

} // namespace wordspace::devlog
