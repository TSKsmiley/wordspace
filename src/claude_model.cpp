#include "claude_model.h"

#include <cctype>
#include <initializer_list>

namespace wordspace {

const std::vector<ClaudeModel> &claude_models() {
	static const std::vector<ClaudeModel> models = {
		{ "default", "Default", "What Claude Code\npicks for you." },
		{ "fable", "Fable", "For the hardest,\nlongest jobs." },
		{ "opus", "Opus", "For complex builds\nand behaviors." },
		{ "sonnet", "Sonnet", "For lighter,\neveryday requests." },
		{ "haiku", "Haiku", "Fast, for\nsimple changes." },
	};
	return models;
}

std::string claude_model_title(const std::string &p_alias) {
	if (p_alias.empty()) {
		return "Default";
	}
	for (const ClaudeModel &m : claude_models()) {
		if (p_alias == m.alias) {
			return m.title;
		}
	}
	return p_alias;
}

std::string parse_model_speech(const std::string &p_text, bool p_on_page) {
	std::vector<std::string> w;
	std::string cur;
	for (char c : p_text + " ") {
		if (std::isalnum((unsigned char)c)) {
			cur += (char)std::tolower((unsigned char)c);
		} else if (c != '\'' && !cur.empty()) {
			w.push_back(cur);
			cur.clear();
		}
	}
	auto has = [&](std::initializer_list<const char *> p_any) {
		for (const std::string &x : w) {
			for (const char *a : p_any) {
				if (x == a) {
					return true;
				}
			}
		}
		return false;
	};
	const bool about_model = has({ "model", "models" });
	const bool verb = has({ "use", "switch", "change", "set", "pick", "choose", "select", "try" });
	// The last one named wins: "switch from opus to sonnet".
	std::string named;
	for (const std::string &x : w) {
		for (const ClaudeModel &m : claude_models()) {
			if (x == m.alias) {
				named = x;
			}
		}
	}
	if (named == "default" && !about_model && !p_on_page) {
		return ""; // "default" alone could be about anything
	}
	if (!named.empty() && (about_model || verb || p_on_page || w.size() == 1)) {
		return named;
	}
	// A plain "model", "change the model", "which model are you".
	return about_model && !p_on_page && w.size() <= 6 ? "?" : "";
}

} // namespace wordspace
