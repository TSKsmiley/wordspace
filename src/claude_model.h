// Which Claude model the app's Claude Code session runs on. Picked in the lobby
// (Settings > Claude model, or "use sonnet"), saved in user://settings.cfg
// ([claude] model) and passed to Claude Code as --model. Aliases, not full model
// ids, so the list stays right when new models come out.
#pragma once

#include <string>
#include <vector>

namespace wordspace {

struct ClaudeModel {
	const char *alias; // for --model; "default" passes no --model at all
	const char *title;
	const char *about;
};

const std::vector<ClaudeModel> &claude_models();

// "Opus" for "opus", "Default" for "default" or ""; a full model id (from the flag) as it is.
std::string claude_model_title(const std::string &p_alias);

// Reads a spoken model choice in the lobby: "use sonnet", "switch model to opus",
// "default model". Returns an alias, "?" for a plain "change the model" (show the
// choices), or "" when the words are about something else. p_on_page: the choices
// are showing, so a bare "opus" or "default" counts too.
std::string parse_model_speech(const std::string &p_text, bool p_on_page);

} // namespace wordspace
