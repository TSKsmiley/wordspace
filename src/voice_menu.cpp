#include "voice_menu.h"

#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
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
	// Speaker names that read badly as words.
	static const char *nicer[][2] = { { "hfc_female", "HFC" }, { "hfc_male", "HFC" }, { "libritts_r", "LibriTTS" },
		{ "libritts", "LibriTTS" }, { "northern_english_male", "Northern" }, { "jenny_dioco", "Jenny" } };
	String speaker = parts[1].replace("_", " ").capitalize();
	for (const auto &n : nicer) {
		if (parts[1] == n[0]) {
			speaker = n[1];
		}
	}
	String quality = parts[parts.size() - 1];
	String q = quality == "high" ? "high quality" : (quality == "medium" ? "medium" : (quality == "low" || quality == "x_low" ? "light" : quality));
	return vformat("%s (%s, %s)", speaker, region, q);
}

String VoiceMenu::describe(const String &p_voice) {
	// The curated set tools/download_voices.sh installs: a mix of men and women and accents,
	// all medium quality (or ryan-high) so they run on the Frame's CPU.
	static const char *known[][2] = {
		{ "en_US-amy-medium", "woman, American" },
		{ "en_US-lessac-medium", "woman, American" },
		{ "en_US-kristin-medium", "woman, American" },
		{ "en_US-hfc_female-medium", "woman, American" },
		{ "en_US-joe-medium", "man, American" },
		{ "en_US-john-medium", "man, American" },
		{ "en_US-norman-medium", "man, American" },
		{ "en_US-ryan-high", "man, American" },
		{ "en_US-ryan-medium", "man, American" },
		{ "en_GB-alba-medium", "woman, Scottish" },
		{ "en_GB-cori-medium", "woman, British" },
		{ "en_GB-jenny_dioco-medium", "woman, British" },
		{ "en_GB-alan-medium", "man, British" },
		{ "en_GB-northern_english_male-medium", "man, northern UK" },
	};
	for (const auto &k : known) {
		if (p_voice == k[0]) {
			return k[1];
		}
	}
	return "";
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
			has("other voice") || has("different voice") || has("voices") || has("annoying") || has("hate") ||
			has("don t like") || has("do not like") || has("dislike") || has("new voice") || has("another voice");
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
	p_card->subtitle->set_font_size(40);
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
	// A bigger set (four columns) stands further off, so it all fits in view.
	Vector3 center = head.origin + fwd * (voices.size() > 9 ? 1.8 : 1.35) + Vector3(0, -0.1, 0);
	root->set_global_transform(Transform3D(Basis::looking_at(fwd, Vector3(0, 1, 0)), center));
	// looking_at(fwd) points -Z away from the user, so the cards' fronts (+Z) face them.

	cards.glow = 1.0;
	const int cols = voices.size() > 9 ? 4 : 3;
	const double w = 0.44, h = 0.22, gap = 0.04;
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
		String about = describe(voices[i].name);
		details.push_back(!about.is_empty() ? about : (paren > 0 ? name.substr(paren + 2).trim_suffix(")") : String()));
		fit(card, h);
	}
	double y = top - (rows + 0.5) * (h + gap) - 0.03;

	// A dark backdrop, so whatever stands behind the menu (lobby cards, the world) doesn't show through.
	{
		double bw = cols * (w + gap) + gap * 2, bh = top - y + h / 2.0 + gap * 2;
		Ref<QuadMesh> quad;
		quad.instantiate();
		quad->set_size(Vector2(bw, bh));
		Ref<StandardMaterial3D> mat;
		mat.instantiate();
		mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
		mat->set_albedo(Color(0.02, 0.03, 0.08, 0.92));
		MeshInstance3D *back = memnew(MeshInstance3D);
		back->set_name("Backdrop");
		back->set_mesh(quad);
		back->set_material_override(mat);
		back->set_position(Vector3(0, (top + gap + y - h / 2.0 - gap) / 2.0, -0.06));
		root->add_child(back);
	}
	const double aw = 0.5;
	fit(cards.add(root, "use", "Use this voice", "", Color(0.45, 1.0, 0.55), Vector2(aw, h), Transform3D(Basis(), Vector3(-(aw + gap) / 2.0, y, 0))), h);
	fit(cards.add(root, "close", "Close", "", Color(0.75, 0.75, 0.85), Vector2(aw, h), Transform3D(Basis(), Vector3((aw + gap) / 2.0, y, 0))), h);
	refresh();
}

void VoiceMenu::refresh() {
	String current = links.current ? links.current() : String();
	for (size_t i = 0; i < voices.size(); i++) {
		MenuCard *c = cards.find("voice:" + itos((int64_t)i));
		if (!c) {
			continue;
		}
		String role;
		if (voices[i].path == current) {
			role = "in use";
		}
		if (voices[i].path == selected) {
			role = String("> listening") + (role.is_empty() ? String() : " / " + role);
		}
		c->subtitle->set_text(i < details.size() ? details[i] + (role.is_empty() ? String() : "\n" + role) : role);
		c->title->set_modulate(voices[i].path == selected ? Color(1.0, 0.95, 0.6) : Color(0.95, 0.97, 1.0));
	}
	cards.set_enabled(cards.find("use"), !selected.is_empty() && selected != current);
}

void VoiceMenu::process(double p_delta) {
	if (!root) {
		return;
	}
	String chosen = cards.process(p_delta);
	if (!chosen.is_empty()) {
		activate(chosen);
	}
}

void VoiceMenu::activate(const String &chosen) {
	if (!root) {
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
				links.status(display_name(voices[i].name) + ": press Use this voice to keep it");
			}
		}
	} else if (chosen == "use" && !selected.is_empty() && links.use) {
		links.use(selected);
		if (links.status) {
			links.status("Claude now speaks with " + display_name(selected.get_file().get_basename()));
		}
	}
	refresh();
}

} // namespace wordspace
