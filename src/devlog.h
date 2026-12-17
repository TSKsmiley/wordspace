// Session log for resolving issues and, in development mode, for developing Wordspace
// from what happened while the user played.
//
// Every run writes one JSON-lines file under $XDG_DATA_HOME/wordspace/logs/ (default
// ~/.local/share/wordspace/logs/<YYYYmmdd-HHMMSS>.jsonl); the newest KEEP_SESSIONS are kept.
// Each line: {"t": seconds since start, "type": "...", ...}.
//
// Always (the bare minimum to resolve issues): session_start (version, commit, device,
// renderer, xr), engine errors and warnings (deduplicated), crash backtraces, an
// unclean_exit note about the previous run, session_end.
//
// Development mode adds everything else: what the user said (every whisper transcript),
// push-to-talk and pointing, Claude's requests, replies, tool calls and turn timings,
// every tool the app ran with its duration, world events (the get_events log), XR session
// changes, perf samples every few seconds (fps, frame-time percentiles, CPU phases,
// GPU busy from the kernel), hitches with their causes, and the app's console output.
// It is off by default; turn it on in ~/.config/wordspace/settings.cfg:
//     dev_mode = true
// or for one run with `-- --dev-mode` (`--no-dev-mode` turns it off).
//
// Overhead: one fwrite + fflush per line from any thread, behind a mutex. With dev mode off
// only errors are written.
#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace wordspace::devlog {

constexpr int KEEP_SESSIONS = 30;
constexpr size_t MAX_FILE_BYTES = 64u << 20; // a session stops writing dev lines past this

// Opens this run's file. p_args: the app's user command line arguments.
void start(const std::vector<std::string> &p_args);
// Writes session_end and closes the file (also called at exit).
void stop(const char *p_why);

// True in development mode: check it before building costly lines.
bool dev();
// Path of this run's file ("" when logging could not start).
std::string path();
// Path of the settings file that turns development mode on.
std::string settings_path();

// An always-on line (errors and the like).
void always(const std::string &p_type, nlohmann::json p_data = nlohmann::json::object());
// A development-mode line: dropped unless dev() is true.
void event(const std::string &p_type, nlohmann::json p_data = nlohmann::json::object());

// Engine output from the Logger (any thread). Messages go in only in dev mode; errors and
// warnings always, with repeats of the same error counted instead of written again.
void engine_message(const std::string &p_text, bool p_error);
void engine_error(const std::string &p_kind, const std::string &p_message, const std::string &p_where,
		const nlohmann::json &p_script_stack);

// p_j itself when its JSON is at most p_max bytes, else its JSON text clipped.
nlohmann::json clip_json(const nlohmann::json &p_j, size_t p_max);
// Cuts p_s to at most p_max bytes (UTF-8 safe), noting how much was cut.
std::string clip(const std::string &p_s, size_t p_max);

} // namespace wordspace::devlog
