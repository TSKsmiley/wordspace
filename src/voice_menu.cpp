#include "voice_menu.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>

using namespace godot;

namespace wordspace {

String VoiceMenu::display_name(const String &p_voice) {
	// piper names are <lang>_<REGION>-<speaker>-<quality>
	PackedStringArray parts = p_voice.split("-");
	if (parts.size() < 3) {
		return p_voice;
	}
	String region = parts[0].get_slice("_", 1);
	String speaker = parts[1].replace("_", " ").capitalize();
	String quality = parts[parts.size() - 1];
	String q = quality == "high" ? "high quality" : (quality == "medium" ? "medium" : (quality == "low" || quality == "x_low" ? "light" : quality));
	return vformat("%s (%s, %s)", speaker, region, q);
}

bool VoiceMenu::is_menu_request(const std::string &p_text) {
	std::string t;
	for (char c : p_text) {
		t += std::isalpha((unsigned char)c) ? (char)std::tolower((unsigned char)c) : ' ';
	}
	auto has = [&](const char *w) { return t.find(w) != std::string::npos; };
	if (!has("voice")) {
		return false;
	}
	return has("menu") || has("choose") || has("pick") || has("select") || has("change") || has("switch") ||
			has("other voice") || has("different voice") || has("voices");
}

void VoiceMenu::open() {
	if (root) {
		close();
	}
	voices = links.list ? links.list() : std::vector<Voice>();
	build();
	if (links.status) {
		links.status(voices.empty() ? String("No voices installed (see README)") : String("Point at a voice and pull the trigger to hear it"));
	}
}

void VoiceMenu::close() {
	cards.clear();
	if (root) {
		root->queue_free();
		root = nullptr;
	}
}

// MenuCards are laid out for the lobby's tall cards: move the text up and shrink it for these short ones.
void VoiceMenu::fit(MenuCard *p_card, double p_h) {
	p_card->title->set_font_size(52);
	p_card->title->set_position(Vector3(0, p_h * 0.12, 0.02));
	p_card->subtitle->set_position(Vector3(0, -p_h * 0.25, 0.02));
}

void VoiceMenu::build() {
	details.clear();
	root = memnew(Node3D);
	root->set_name("VoiceMenu");
	links.root->add_child(root);

	// In front of the user, facing them, turned only around the vertical axis.
	Transform3D head = links.head ? links.head->get_global_transform() : Transform3D();
	Vector3 fwd = -head.basis.get_column(2);
	fwd.y = 0;
	fwd = fwd.length() > 0.01 ? fwd.normalized() : Vector3(0, 0, -1);
	Vector3 center = head.origin + fwd * 1.35 + Vector3(0, -0.1, 0);
	root->set_global_transform(Transform3D(Basis::looking_at(fwd, Vector3(0, 1, 0)), center));
	// looking_at(fwd) points -Z away from the user, so the cards' fronts (+Z) face them.

	cards.glow = 1.0;
	const int cols = 3;
	const double w = 0.5, h = 0.24, gap = 0.05;
	const int rows = (int)((voices.size() + cols - 1) / cols);
	const double top = (rows + 1) * (h + gap) / 2.0;
	for (size_t i = 0; i < voices.size(); i++) {
		int r = (int)i / cols, c = (int)i % cols;
		int in_row = std::min(cols, (int)voices.size() - r * cols);
		double x = (c - (in_row - 1) / 2.0) * (w + gap);
		double y = top - (r + 0.5) * (h + gap);
		String name = display_name(voices[i].name);
		int paren = name.find(" (");
		MenuCard *card = cards.add(root, "voice:" + itos((int64_t)i), paren > 0 ? name.substr(0, paren) : name, "", Color(0.35, 0.75, 1.0),
				Vector2(w, h), Transform3D(Basis(), Vector3(x, y, 0)));
		details.push_back(paren > 0 ? name.substr(paren + 2).trim_suffix(")") : String());
		fit(card, h);
	}
	double y = top - (rows + 0.5) * (h + gap) - 0.03;
	const double aw = 0.5;
	fit(cards.add(root, "good", "Good voice", "use on the PC", Color(0.45, 1.0, 0.55), Vector2(aw, h), Transform3D(Basis(), Vector3(-(aw + gap), y, 0))), h);
	fit(cards.add(root, "performance", "Performance", "use on the Frame", Color(1.0, 0.75, 0.3), Vector2(aw, h), Transform3D(Basis(), Vector3(0, y, 0))), h);
	fit(cards.add(root, "close", "Close", "", Color(0.75, 0.75, 0.85), Vector2(aw, h), Transform3D(Basis(), Vector3(aw + gap, y, 0))), h);
	refresh();
}

void VoiceMenu::refresh() {
	String good = links.good ? links.good() : String();
	String perf = links.performance ? links.performance() : String();
	for (size_t i = 0; i < voices.size(); i++) {
		MenuCard *c = cards.find("voice:" + itos((int64_t)i));
		if (!c) {
			continue;
		}
		String role;
		if (voices[i].path == good) {
			role = "good voice";
		}
		if (voices[i].path == perf) {
			role += String(role.is_empty() ? "" : " + ") + "performance voice";
		}
		if (voices[i].path == selected) {
			role = String("> listening") + (role.is_empty() ? String() : " / " + role);
		}
		c->subtitle->set_text(i < details.size() ? details[i] + (role.is_empty() ? String() : "\n" + role) : role);
		c->title->set_modulate(voices[i].path == selected ? Color(1.0, 0.95, 0.6) : Color(0.95, 0.97, 1.0));
	}
	cards.set_enabled(cards.find("good"), !selected.is_empty());
	cards.set_enabled(cards.find("performance"), !selected.is_empty());
}

void VoiceMenu::process(double p_delta) {
	if (!root) {
		return;
	}
	String chosen = cards.process(p_delta);
	if (chosen.is_empty()) {
		return;
	}
	if (chosen == "close") {
		close();
		if (links.status) {
			links.status("Voice menu closed");
		}
		return;
	}
	if (chosen.begins_with("voice:")) {
		int i = chosen.substr(6).to_int();
		if (i >= 0 && i < (int)voices.size()) {
			selected = voices[i].path;
			if (links.preview) {
				links.preview(selected);
			}
			if (links.status) {
				links.status(display_name(voices[i].name) + ": now pick good or performance");
			}
		}
	} else if ((chosen == "good" || chosen == "performance") && !selected.is_empty() && links.assign) {
		links.assign(selected, chosen == "good");
		if (links.status) {
			links.status(vformat("Saved as the %s voice", chosen));
		}
	}
	refresh();
}

} // namespace wordspace
