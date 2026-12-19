// The voice menu: a panel of cards, one per installed piper voice. Point at a
// voice and pull the trigger (click on flatscreen) to hear it; then press "Use
// this voice". The chosen voice replaces both the good (PC) and performance
// (Frame) voice, so switching quality never brings back a voice the user
// disliked. Open it by saying "voice menu" / "change your voice" / "I don't like
// your voice", from the lobby too, or Claude opens it with open_voice_menu.
// The choice is saved in user://settings.cfg. Runs the same on the Frame.
#pragma once

#include "lobby.h" // MenuCards

#include <functional>
#include <string>
#include <vector>

#include <godot_cpp/classes/node3d.hpp>

namespace wordspace {

class VoiceMenu {
public:
	struct Voice {
		godot::String name; // e.g. en_US-ryan-high
		godot::String path; // the .onnx
	};
	struct Setup {
		godot::Node3D *root = nullptr; // the Wordspace node
		godot::Node3D *head = nullptr;
		std::function<std::vector<Voice>()> list;
		std::function<void(const godot::String &)> preview; // speak a sample with this .onnx
		std::function<godot::String()> current; // the .onnx speaking now
		std::function<void(const godot::String &)> use; // make this .onnx Claude's voice
		std::function<void(const godot::String &)> status;
	};

	void setup(const Setup &p_setup) { links = p_setup; }
	void open();
	void close();
	bool is_open() const { return root != nullptr; }
	void process(double p_delta);
	// What pointing at a card and pulling the trigger does (tests press cards with it).
	void activate(const godot::String &p_id);
	const MenuCards &card_list() const { return cards; }

	// Short readable name: en_US-ryan-high -> "Ryan (US, high quality)".
	static godot::String display_name(const godot::String &p_voice);
	// What the voice sounds like, for the curated voices ("woman, American"), else "".
	static godot::String describe(const godot::String &p_voice);
	// "voice menu", "choose a voice", "change your voice", "pick a voice" ...
	static bool is_menu_request(const std::string &p_text);

private:
	void build();
	void fit(MenuCard *p_card, double p_h);
	void refresh();

	Setup links;
	godot::Node3D *root = nullptr;
	MenuCards cards;
	std::vector<Voice> voices;
	std::vector<godot::String> details; // "woman, American" per voice card
	godot::String selected; // path of the voice last previewed
};

} // namespace wordspace
