#include "devlog.h"

#include "version.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <vector>

#if defined(__linux__)
#include <csignal>
#include <sys/utsname.h>
#include <unistd.h>
#endif

using nlohmann::json;
namespace fs = std::filesystem;

namespace wordspace::devlog {

namespace {

std::timed_mutex mutex;
FILE *file = nullptr;
std::string file_path;
bool dev_mode = false;
bool full = false; // past MAX_FILE_BYTES: only always-on lines
size_t bytes = 0;
std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
thread_local bool writing = false; // a write that logs an error must not recurse

struct Repeat {
	uint64_t count = 0;
};
std::map<std::string, Repeat> repeats; // same error again: counted

double now_s() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

std::string env(const char *p_name) {
	const char *v = std::getenv(p_name);
	return v ? std::string(v) : std::string();
}

std::string trim(const std::string &s) {
	size_t a = s.find_first_not_of(" \t\r\n");
	size_t b = s.find_last_not_of(" \t\r\n");
	return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

bool truthy(std::string v) {
	std::transform(v.begin(), v.end(), v.begin(), ::tolower);
	return v == "1" || v == "true" || v == "yes" || v == "on";
}

// KEY = VALUE lines, # comments.
std::map<std::string, std::string> read_settings(const std::string &p_path) {
	std::map<std::string, std::string> out;
	std::ifstream f(p_path);
	std::string line;
	while (std::getline(f, line)) {
		line = trim(line);
		size_t eq = line.find('=');
		if (line.empty() || line[0] == '#' || eq == std::string::npos || eq == 0) {
			continue;
		}
		out[trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
	}
	return out;
}

std::string logs_dir() {
	std::string data = env("XDG_DATA_HOME");
	if (data.empty()) {
		data = env("HOME") + "/.local/share";
	}
	return data + "/wordspace/logs";
}

void write_line_locked(const std::string &p_type, json &p_data, bool p_always) {
	if (!file || (full && !p_always)) {
		return;
	}
	json line = { { "t", std::round(now_s() * 1000.0) / 1000.0 }, { "type", p_type } };
	if (p_data.is_object()) {
		for (auto &kv : p_data.items()) {
			line[kv.key()] = std::move(kv.value());
		}
	} else if (!p_data.is_null()) {
		line["data"] = std::move(p_data);
	}
	std::string s = line.dump(-1, ' ', false, json::error_handler_t::replace);
	s += '\n';
	fwrite(s.data(), 1, s.size(), file);
	fflush(file);
	bytes += s.size();
	if (!full && bytes > MAX_FILE_BYTES) {
		full = true;
		std::string note = "{\"type\":\"log_full\",\"note\":\"file reached its size cap: only errors from here\"}\n";
		fwrite(note.data(), 1, note.size(), file);
		fflush(file);
	}
}

void write_line(const std::string &p_type, json p_data, bool p_always) {
	if (writing) {
		return;
	}
	writing = true;
	// Timed, so a crash inside a write (or a stuck thread) can't deadlock the crash path.
	if (mutex.try_lock_for(std::chrono::milliseconds(200))) {
		write_line_locked(p_type, p_data, p_always);
		mutex.unlock();
	}
	writing = false;
}

// The previous run's last line, to tell whether it ended cleanly.
void check_previous(const std::vector<fs::path> &p_files) {
	if (p_files.empty()) {
		return;
	}
	const fs::path &prev = p_files.back();
	std::ifstream f(prev);
	std::string line, last, before;
	while (std::getline(f, line)) {
		if (!line.empty()) {
			before = last;
			last = line;
		}
	}
	json j = json::parse(last, nullptr, false);
	if (!j.is_discarded() && j.value("type", "") == "session_end") {
		return;
	}
	json d = { { "file", prev.filename().string() }, { "last_line", clip(last, 600) } };
	json jb = json::parse(before, nullptr, false);
	if (!jb.is_discarded() && j.is_discarded()) {
		d["line_before"] = clip(before, 600); // the last line was cut off mid-write
	}
	d["note"] = "the previous run did not write session_end: it crashed, hung and was killed, or lost power";
	write_line("unclean_exit", d, true);
}

#if defined(__linux__)
// Chains in front of the engine's crash handler, which prints the backtrace after us.
struct sigaction previous_handlers[32];
int crash_fd = -1;

void on_crash(int p_sig, siginfo_t *p_info, void *p_ctx) {
	if (crash_fd >= 0) {
		char buf[160];
		int n = snprintf(buf, sizeof(buf), "{\"t\":%.3f,\"type\":\"crash\",\"signal\":%d,\"name\":\"%s\"}\n", now_s(), p_sig,
				p_sig == SIGSEGV ? "SIGSEGV" : p_sig == SIGABRT ? "SIGABRT" : p_sig == SIGFPE ? "SIGFPE" : p_sig == SIGILL ? "SIGILL" : p_sig == SIGBUS ? "SIGBUS" : "?");
		if (n > 0) {
			ssize_t ignored = ::write(crash_fd, buf, (size_t)n);
			(void)ignored;
		}
	}
	struct sigaction &old = previous_handlers[p_sig];
	if (old.sa_flags & SA_SIGINFO) {
		if (old.sa_sigaction) {
			old.sa_sigaction(p_sig, p_info, p_ctx);
			return;
		}
	} else if (old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN) {
		old.sa_handler(p_sig);
		return;
	}
	signal(p_sig, SIG_DFL);
	raise(p_sig);
}

void install_crash_handler() {
	crash_fd = fileno(file);
	for (int sig : { SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS }) {
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_sigaction = on_crash;
		sa.sa_flags = SA_SIGINFO;
		sigemptyset(&sa.sa_mask);
		sigaction(sig, &sa, &previous_handlers[sig]);
	}
}

json device_info() {
	json d;
	struct utsname u;
	if (uname(&u) == 0) {
		d["kernel"] = std::string(u.release);
		d["machine"] = std::string(u.machine);
		d["host"] = std::string(u.nodename);
	}
	std::ifstream os("/etc/os-release");
	std::string line;
	while (std::getline(os, line)) {
		if (line.rfind("PRETTY_NAME=", 0) == 0) {
			std::string v = line.substr(12);
			v.erase(std::remove(v.begin(), v.end(), '"'), v.end());
			d["os"] = v;
		}
	}
	long cores = sysconf(_SC_NPROCESSORS_ONLN);
	d["cpu_cores"] = cores;
	long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGE_SIZE);
	if (pages > 0 && page > 0) {
		d["ram_mb"] = (int64_t)pages * page / 1048576;
	}
	return d;
}
#else
void install_crash_handler() {}
json device_info() { return json::object(); }
#endif

} // namespace

std::string settings_path() {
	std::string cfg = env("XDG_CONFIG_HOME");
	if (cfg.empty()) {
		cfg = env("HOME") + "/.config";
	}
	return cfg + "/wordspace/settings.cfg";
}

void start(const std::vector<std::string> &p_args) {
	{
		std::lock_guard<std::timed_mutex> lock(mutex);
		if (file) {
			return;
		}
	}
	started = std::chrono::steady_clock::now();
	auto settings = read_settings(settings_path());
	dev_mode = settings.count("dev_mode") && truthy(settings["dev_mode"]);
	std::string dir = settings.count("log_dir") && !settings["log_dir"].empty() ? settings["log_dir"] : logs_dir();
	for (const std::string &a : p_args) {
		if (a == "--dev-mode") {
			dev_mode = true;
		} else if (a == "--no-dev-mode") {
			dev_mode = false;
		} else if (a.rfind("--log-dir=", 0) == 0) {
			dir = a.substr(10);
		}
	}

	std::error_code ec;
	fs::create_directories(dir, ec);
	std::vector<fs::path> files;
	for (const auto &e : fs::directory_iterator(dir, ec)) {
		if (e.is_regular_file() && e.path().extension() == ".jsonl") {
			files.push_back(e.path());
		}
	}
	std::sort(files.begin(), files.end());
	while ((int)files.size() >= KEEP_SESSIONS) {
		fs::remove(files.front(), ec);
		files.erase(files.begin());
	}

	char stamp[32];
	std::time_t t = std::time(nullptr);
	std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&t));
	std::string p = dir + "/" + stamp + ".jsonl";
	for (int i = 2; fs::exists(p, ec); i++) {
		p = dir + "/" + stamp + "-" + std::to_string(i) + ".jsonl";
	}
	{
		std::lock_guard<std::timed_mutex> lock(mutex);
		file = std::fopen(p.c_str(), "w");
		if (!file) {
			return;
		}
		file_path = p;
		bytes = 0;
		full = false;
	}
	char iso[40];
	std::strftime(iso, sizeof(iso), "%Y-%m-%dT%H:%M:%S%z", std::localtime(&t));
	json args = json::array();
	for (const std::string &a : p_args) {
		args.push_back(a);
	}
	always("session_start", { { "version", version() }, { "commit", version_commit() }, { "local_time", iso },
									{ "unix", (int64_t)t }, { "dev_mode", dev_mode }, { "args", args }, { "device", device_info() },
									{ "settings_file", settings_path() } });
	check_previous(files);
	install_crash_handler();
}

void stop(const char *p_why) {
	always("session_end", { { "why", p_why }, { "seconds", std::round(now_s() * 10.0) / 10.0 } });
	std::lock_guard<std::timed_mutex> lock(mutex);
	if (file) {
		std::fclose(file);
		file = nullptr;
#if defined(__linux__)
		crash_fd = -1;
#endif
	}
}

bool dev() {
	return dev_mode && file && !full;
}

std::string path() {
	return file_path;
}

void always(const std::string &p_type, json p_data) {
	write_line(p_type, std::move(p_data), true);
}

void event(const std::string &p_type, json p_data) {
	if (!dev()) {
		return;
	}
	write_line(p_type, std::move(p_data), false);
}

void engine_message(const std::string &p_text, bool p_error) {
	if (writing) {
		return;
	}
	std::string text = p_text;
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
		text.pop_back();
	}
	if (text.empty()) {
		return;
	}
	// The engine's crash handler prints the backtrace as plain messages: keep those always.
	static bool in_crash = false;
	if (text.find("Program crashed with signal") != std::string::npos || text.find("handle_crash") != std::string::npos) {
		in_crash = true;
	}
	if (in_crash) {
		always("crash_output", { { "text", clip(text, 2000) } });
		return;
	}
	if (!dev()) {
		return;
	}
	event(p_error ? "stderr" : "print", { { "text", clip(text, 2000) } });
}

void engine_error(const std::string &p_kind, const std::string &p_message, const std::string &p_where,
		const json &p_script_stack) {
	if (writing || !file) {
		return;
	}
	uint64_t count = 0;
	{
		std::string key = p_kind + "|" + p_where + "|" + p_message.substr(0, 200);
		if (mutex.try_lock_for(std::chrono::milliseconds(200))) {
			count = ++repeats[key].count;
			mutex.unlock();
		}
	}
	// The first 3, then every 100th: one script erroring every frame must not fill the log.
	if (count > 3 && count % 100 != 0) {
		return;
	}
	json d = { { "kind", p_kind }, { "message", clip(p_message, 2000) }, { "where", p_where } };
	if (!p_script_stack.empty()) {
		d["script_stack"] = p_script_stack;
	}
	if (count > 1) {
		d["repeat"] = count;
	}
	always(p_kind == "warning" ? "warning" : "error", std::move(d));
}

json clip_json(const json &p_j, size_t p_max) {
	std::string s = p_j.dump(-1, ' ', false, json::error_handler_t::replace);
	if (s.size() <= p_max) {
		return p_j;
	}
	return clip(s, p_max);
}

std::string clip(const std::string &p_s, size_t p_max) {
	if (p_s.size() <= p_max) {
		return p_s;
	}
	size_t cut = p_max;
	while (cut > 0 && ((unsigned char)p_s[cut] & 0xC0) == 0x80) {
		cut--;
	}
	return p_s.substr(0, cut) + "…[+" + std::to_string(p_s.size() - cut) + " bytes]";
}

} // namespace wordspace::devlog
