// Static check of GDScript that Claude writes for behaviors, run before the
// script is compiled. It rejects scripts that reach for the file system, the
// network, the OS, the engine or the scene root, and scripts that don't follow
// the Behavior rules. This is risk reduction, not a security boundary: GDScript
// is dynamic enough to get around any token check.
//
// Plain C++ (no Godot types) so it can be unit tested without the engine.
#pragma once

#include <string>
#include <vector>

namespace wordspace {

struct ScriptIssue {
	int line = 0; // 1-based, 0 if not tied to a line
	std::string message;
	bool is_error = true; // false: a warning, the script still loads
};

struct ScriptCheckResult {
	std::vector<ScriptIssue> issues;
	bool ok() const {
		for (const ScriptIssue &i : issues) {
			if (i.is_error) {
				return false;
			}
		}
		return true;
	}
};

// sandbox_prefix: resource path of the world folder, e.g. "user://worlds/default/".
// load()/preload() may name files inside it, relative paths, or res://assets/.
ScriptCheckResult check_behavior_script(const std::string &source, const std::string &sandbox_prefix);

} // namespace wordspace
