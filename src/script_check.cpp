#include "script_check.h"

#include <cctype>
#include <set>

namespace wordspace {

namespace {

enum class TokKind { Ident, String, Punct, Newline };

struct Tok {
	TokKind kind;
	std::string text; // identifier name, string contents, or punctuation char
	int line;
};

bool is_ident_start(char c) {
	return std::isalpha((unsigned char)c) || c == '_';
}

bool is_ident_char(char c) {
	return std::isalnum((unsigned char)c) || c == '_';
}

// Splits GDScript into identifiers, string literals and punctuation, dropping
// comments and numbers. Good enough for the checks below, not a full lexer.
std::vector<Tok> tokenize(const std::string &src) {
	std::vector<Tok> out;
	int line = 1;
	size_t i = 0;
	const size_t n = src.size();
	while (i < n) {
		char c = src[i];
		if (c == '\n') {
			out.push_back({ TokKind::Newline, "\n", line });
			line++;
			i++;
			continue;
		}
		if (c == '#') {
			while (i < n && src[i] != '\n') {
				i++;
			}
			continue;
		}
		// String prefixes: r"raw", &"StringName", ^"NodePath"
		size_t start = i;
		bool raw = false;
		if ((c == 'r' || c == '&' || c == '^') && i + 1 < n && (src[i + 1] == '"' || src[i + 1] == '\'')) {
			raw = (c == 'r');
			i++;
			c = src[i];
		}
		if (c == '"' || c == '\'') {
			int str_line = line;
			bool triple = i + 2 < n && src[i + 1] == c && src[i + 2] == c;
			std::string text;
			i += triple ? 3 : 1;
			while (i < n) {
				if (!raw && src[i] == '\\' && i + 1 < n) {
					text += src[i + 1];
					if (src[i + 1] == '\n') {
						line++;
					}
					i += 2;
					continue;
				}
				if (triple) {
					if (src[i] == c && i + 2 < n && src[i + 1] == c && src[i + 2] == c) {
						i += 3;
						break;
					}
				} else if (src[i] == c) {
					i++;
					break;
				} else if (src[i] == '\n') {
					break; // unterminated; the compiler will report it
				}
				if (src[i] == '\n') {
					line++;
				}
				text += src[i];
				i++;
			}
			out.push_back({ TokKind::String, text, str_line });
			continue;
		}
		i = start;
		c = src[i];
		if (is_ident_start(c)) {
			size_t j = i;
			while (j < n && is_ident_char(src[j])) {
				j++;
			}
			out.push_back({ TokKind::Ident, src.substr(i, j - i), line });
			i = j;
			continue;
		}
		if (std::isdigit((unsigned char)c)) {
			while (i < n && (is_ident_char(src[i]) || src[i] == '.')) {
				i++;
			}
			continue;
		}
		if (c == '\\' && i + 1 < n && src[i + 1] == '\n') {
			i += 2; // line continuation
			line++;
			continue;
		}
		if (!std::isspace((unsigned char)c)) {
			out.push_back({ TokKind::Punct, std::string(1, c), line });
		}
		i++;
	}
	return out;
}

// Classes and singletons a behavior has no business touching.
const std::set<std::string> &denied_identifiers() {
	static const std::set<std::string> s = {
		// files and processes
		"OS", "FileAccess", "DirAccess", "ResourceLoader", "ResourceSaver", "ProjectSettings", "ConfigFile",
		// network
		"HTTPRequest", "HTTPClient", "StreamPeerTCP", "StreamPeerTLS", "TCPServer", "UDPServer", "PacketPeerUDP",
		"PacketPeerDTLS", "DTLSServer", "WebSocketPeer", "WebRTCPeerConnection", "ENetConnection",
		"ENetMultiplayerPeer", "WebSocketMultiplayerPeer", "MultiplayerAPI", "IP", "Crypto", "TLSOptions",
		"JavaScriptBridge", "JNISingleton",
		// engine internals and code loading
		"Engine", "EngineDebugger", "ClassDB", "GDExtensionManager", "GDExtension", "GDScript", "Script",
		"Expression", "ResourceUID", "EditorInterface", "DisplayServer", "RenderingServer", "Performance",
		"Thread", "WorkerThreadPool", "Semaphore",
		// functions that turn data into objects or reach any object
		"str_to_var", "bytes_to_var_with_objects", "dict_to_inst", "inst_to_dict", "instance_from_id",
		"set_script", "get_tree", "get_viewport", "get_window", "get_root", "get_last_exclusive_window",
	};
	return s;
}

std::string hint_for(const std::string &id) {
	if (id == "get_tree") {
		return " Use after(seconds) for timers, create_tween() for tweens, find_object(id) or target for objects.";
	}
	if (id == "get_viewport" || id == "get_window" || id == "get_root") {
		return " Use user_head() and user_hand(\"left\"/\"right\") for where the user is.";
	}
	if (id == "Thread" || id == "WorkerThreadPool" || id == "Semaphore") {
		return " Use run_in_background(work, done) for heavy work on a worker thread, or spread work over frames in _tick().";
	}
	return "";
}

bool starts_with(const std::string &s, const std::string &p) {
	return s.compare(0, p.size(), p) == 0;
}

std::string path_problem(const std::string &path, const std::string &sandbox_prefix) {
	if (path.find("..") != std::string::npos) {
		return "must not contain '..'";
	}
	if (starts_with(path, "res://assets/")) {
		return "";
	}
	if (!sandbox_prefix.empty() && starts_with(path, sandbox_prefix)) {
		return "";
	}
	if (path.find("://") != std::string::npos || starts_with(path, "/") || starts_with(path, "~")) {
		return "must be relative to the script, inside the world folder, or under res://assets/";
	}
	return "";
}

} // namespace

ScriptCheckResult check_behavior_script(const std::string &source, const std::string &sandbox_prefix) {
	ScriptCheckResult r;
	auto err = [&](int line, const std::string &msg) { r.issues.push_back({ line, msg, true }); };
	auto warn = [&](int line, const std::string &msg) { r.issues.push_back({ line, msg, false }); };

	if (source.size() > 64 * 1024) {
		err(0, "Script is over 64 KB; split it into smaller behaviors.");
		return r;
	}

	std::vector<Tok> toks = tokenize(source);
	auto at = [&](size_t i) -> const Tok * { return i < toks.size() ? &toks[i] : nullptr; };
	auto is_punct = [&](size_t i, char c) {
		const Tok *t = at(i);
		return t && t->kind == TokKind::Punct && t->text[0] == c;
	};
	auto is_ident = [&](size_t i, const char *name) {
		const Tok *t = at(i);
		return t && t->kind == TokKind::Ident && t->text == name;
	};

	bool line_start = true;
	int extends_count = 0;
	for (size_t i = 0; i < toks.size(); i++) {
		const Tok &t = toks[i];
		bool was_line_start = line_start;
		line_start = (t.kind == TokKind::Newline);
		if (t.kind == TokKind::Newline) {
			continue;
		}

		if (t.kind == TokKind::Punct && t.text == "@") {
			if (is_ident(i + 1, "tool")) {
				err(t.line, "@tool is not allowed: behaviors only run in the game.");
			}
			continue;
		}
		if (t.kind == TokKind::Punct && t.text == "$") {
			const Tok *nx = at(i + 1);
			if (nx && ((nx->kind == TokKind::Punct && nx->text == "/") ||
							  (nx->kind == TokKind::String && starts_with(nx->text, "/")))) {
				err(t.line, "Absolute node paths ($/root/...) are not allowed. Use target, find_object(id) or your own children.");
			}
			continue;
		}
		if (t.kind == TokKind::String) {
			if (starts_with(t.text, "/root") || t.text.find("/root/") != std::string::npos) {
				err(t.line, "Paths into the scene root (\"/root/...\") are not allowed. Use target, find_object(id) or your own children.");
			}
			continue;
		}
		if (t.kind != TokKind::Ident) {
			continue;
		}

		const std::string &id = t.text;
		bool after_dot = i > 0 && toks[i - 1].kind == TokKind::Punct && toks[i - 1].text == ".";

		if (id == "extends" && !after_dot) {
			extends_count++;
			const Tok *nx = at(i + 1);
			if (!nx || nx->kind != TokKind::Ident || nx->text != "Behavior" || is_punct(i + 2, '.')) {
				err(t.line, "The script must say `extends Behavior` (nothing else).");
			}
			continue;
		}
		if (id == "class_name" && was_line_start) {
			err(t.line, "class_name is not allowed: behaviors are loaded by path, so a global name would clash on reload.");
			continue;
		}
		if (id == "func" && was_line_start) {
			const Tok *nx = at(i + 1);
			if (nx && nx->kind == TokKind::Ident) {
				if (nx->text == "_process" || nx->text == "_physics_process") {
					err(nx->line, "Don't define " + nx->text + "(); put per-frame code in _tick(delta) so the watchdog can time it.");
				} else if (nx->text == "_init") {
					warn(nx->line, "_init() runs before target and params are set; prefer _ready().");
				}
			}
			continue;
		}
		if (id == "load" || id == "preload" || id == "ResourceLoader") {
			if (id == "ResourceLoader") {
				err(t.line, "ResourceLoader is not allowed; use load(\"relative/path\").");
				continue;
			}
			if (after_dot) {
				continue; // someone's own .load() method
			}
			const Tok *arg = at(i + 2);
			if (!is_punct(i + 1, '(') || !arg || arg->kind != TokKind::String || !is_punct(i + 3, ')')) {
				err(t.line, id + "() needs a single literal path, like " + id + "(\"sounds/pop.wav\").");
				continue;
			}
			std::string problem = path_problem(arg->text, sandbox_prefix);
			if (!problem.empty()) {
				err(t.line, id + "(\"" + arg->text + "\"): the path " + problem + ".");
			}
			continue;
		}
		if (id == "while" && was_line_start) {
			const Tok *nx = at(i + 1);
			if (nx && nx->kind == TokKind::Ident && nx->text == "true") {
				warn(t.line, "`while true` freezes the whole headset if it never breaks; the watchdog cannot stop a stuck loop. Prefer doing a little each _tick().");
			}
			continue;
		}
		static const std::set<std::string> denied_methods = { "get_tree", "get_viewport", "get_window", "get_root",
			"get_last_exclusive_window", "set_script" };
		if ((!after_dot || denied_methods.count(id)) && denied_identifiers().count(id)) {
			err(t.line, "`" + id + "` is not allowed in behaviors." + hint_for(id));
		}
	}

	if (extends_count == 0) {
		err(1, "The script must start with `extends Behavior`.");
	} else if (extends_count > 1) {
		err(0, "Only one `extends` line is allowed (inner classes may not extend other types).");
	}
	return r;
}

} // namespace wordspace
