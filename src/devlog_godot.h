// Engine side of the session log (devlog.h): a Logger that sends engine errors, warnings,
// crash output and (in development mode) console output into it, and the kernel counters
// the perf samples read (GPU busy time per engine from DRM fdinfo, GPU clock, temperatures,
// the app's CPU use).
#pragma once

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/logger.hpp>
#include <godot_cpp/classes/script_backtrace.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace godot {

class DevLogLogger : public Logger {
	GDCLASS(DevLogLogger, Logger)

public:
	void _log_error(const String &p_function, const String &p_file, int32_t p_line, const String &p_code,
			const String &p_rationale, bool p_editor_notify, int32_t p_error_type,
			const TypedArray<Ref<ScriptBacktrace>> &p_script_backtraces) override;
	void _log_message(const String &p_message, bool p_error) override;

protected:
	static void _bind_methods() {}
};

} // namespace godot

namespace wordspace::devlog {

// Reads kernel counters; each sample() covers the time since the previous one.
class SystemCounters {
public:
	SystemCounters();
	nlohmann::json sample();

private:
	struct Zone {
		std::string type;
		std::string path;
	};
	std::vector<Zone> zones;
	std::string gpu_freq_path;
	std::map<std::string, uint64_t> last_engine_ns; // client id + engine -> ns
	uint64_t last_cpu_ticks = 0;
	double last_wall = 0.0;
	bool first = true;
};

} // namespace wordspace::devlog
