#include "tutorial.h"

#include "prefabs.h"
#include "world_tools.h"

#include <godot_cpp/classes/light3d.hpp>
#include <godot_cpp/core/object.hpp>

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>

using namespace godot;
using nlohmann::json;

namespace wordspace {

namespace {

std::string to_std(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

String to_godot(const std::string &s) {
	return String::utf8(s.c_str(), (int)s.size());
}

// Tools that look but do not change the world.
bool is_read_only(const std::string &p_name) {
	static const std::set<std::string> s = { "list_objects", "get_user_pose", "list_behaviors", "check_script", "get_errors",
		"list_prefabs", "save_prefab", "get_scene_tree", "inspect", "query_region", "get_class_info", "capture_view",
		"get_events", "search_models", "get_measurements", "list_worlds" };
	return s.count(p_name) > 0 || p_name.rfind("test_", 0) == 0;
}

const Color AMBER(1.0, 0.7, 0.25);
// Pacing for someone who has never seen the tutorial.
const double SENTENCE_GAP = 0.5; // silence between two narrated sentences
const double DONE_PAUSE = 2.5; // "Nice!" stays up at least this long
const double QUIET_BEFORE_NEXT = 1.0; // the next step waits until the voice has been quiet this long
const double MAX_WAIT = 25.0; // ... but never longer than this after a step is done
const Color GREEN(0.3, 1.0, 0.6);
const Color HINT(0.55, 0.85, 1.0); // the talk-button hint: the pointer ray's blue
const Color HINT_GLOW(0.15, 0.5, 1.0);

} // namespace

const std::vector<Tutorial::Step> &Tutorial::steps() {
	static const std::vector<Step> s = {
		{ "hello", "Say hello",
				"Hold the glowing B or Y button and say \"hello\". Let go when you're done.",
				"Hold Space and say \"hello\". Let go when you're done.", Check::Reply },
		{ "talk", "Ask for something",
				"We're building a living room. Hold the button again and say \"put a cosy rug in the middle of the floor\".",
				"We're building a living room. Hold Space again and say \"put a cosy rug in the middle of the floor\".", Check::AnyChange },
		{ "sofa", "Point and say \"there\"",
				"Point a controller at the floor and say \"put a sofa there\". I see where you point as you say the word.",
				"Aim the crosshair at the floor and say \"put a sofa there\". I see where you aim as you say the word.", Check::There },
		{ "move", "Move things",
				"Point at the sofa and say \"move this\", then point at an empty spot on the floor and say \"there\".",
				"Aim at the sofa and say \"move this\", then aim at an empty spot on the floor and say \"there\".", Check::This },
		{ "table", "Show sizes with your hands",
				"Hold your hands apart and say \"put a coffee table this wide in front of the sofa\". I measure the gap between your hands.",
				"On a headset you show sizes with your hands. Here, say a size: \"put a coffee table one metre wide in front of the sofa\".", Check::Hands },
		{ "wrists", "Your wrist panels",
				"Turn your hands over and look at their backs: the right one shows what I'm doing, the left one shows my replies.",
				"What I'm doing shows at the bottom of the screen, and my replies at the top. Click Next when you've seen them.", Check::Wrists },
		{ "lamp", "A lamp that really works",
				"Point beside the sofa and say \"put a floor lamp there with a switch that turns it on and off\".",
				"Aim beside the sofa and say \"put a floor lamp there with a switch that turns it on and off\".", Check::Tool, "insert_prefab|attach_behavior" },
		{ "lamp_on", "Flip the switch",
				"Point at the switch and pull the trigger, or reach out and poke it. The lamp should light up.",
				"Aim at the switch and click. The lamp should light up.", Check::Interact },
		{ "tv", "An animated TV",
				"Point at the wall across from the sofa and say \"put a TV there with a power button\".",
				"Aim across from the sofa and say \"put a TV there with a power button\".", Check::Tool, "insert_prefab|attach_behavior" },
		{ "tv_on", "Turn it on",
				"Press the TV's power button: point and pull the trigger, or poke it.",
				"Aim at the TV's power button and click.", Check::Interact },
		{ "save", "Save what you make",
				"Point at the TV and say \"save that as my TV\". Saved things can be used in any world.",
				"Aim at the TV and say \"save that as my TV\". Saved things can be used in any world.", Check::Tool, "save_prefab" },
		{ "undo", "Undo",
				"Try a change, like \"paint the sofa pink\", then say \"undo\" to take it back.",
				"Try a change, like \"paint the sofa pink\", then say \"undo\" to take it back.", Check::Tool, "undo" },
		{ "finish", "Your living room is done",
				"Keep building here, or say \"lobby\" any time to go back to the lobby.",
				"Keep building here, or say \"lobby\" any time to go back to the lobby.", Check::Finish },
	};
	return s;
}

void Tutorial::setup(const Setup &p_setup) {
	links = p_setup;
}

String Tutorial::step_text(const Step &p_s) const {
	return String::utf8(links.xr ? p_s.vr_text : p_s.flat_text);
}

void Tutorial::start(int p_step) {
	stop();
	step = CLAMP(p_step, 0, (int)steps().size() - 1);
	build_panel();
	place_panel(true);
	show_step(true);
	UtilityFunctions::print("[tutorial] started");
}

void Tutorial::stop() {
	if (!panel) {
		return;
	}
	buttons.clear();
	dots.clear();
	for (TalkHint &h : talk_hints) {
		if (h.button && ObjectDB::get_instance(h.button_id) == h.button) {
			h.button->set_material_overlay(Ref<Material>());
		}
		if (h.root->get_parent()) {
			h.root->get_parent()->remove_child(h.root);
		}
		h.root->queue_free();
	}
	talk_hints.clear();
	force_talk_hint = false;
	panel->get_parent()->remove_child(panel);
	panel->queue_free();
	panel = nullptr;
	counter = title = body = nullptr;
	speech.clear();
	satisfied = false;
	done_flash = false;
	next_at = -1.0;
	UtilityFunctions::print("[tutorial] stopped");
}

void Tutorial::build_panel() {
	panel = memnew(Node3D);
	panel->set_name("TutorialPanel");
	links.root->add_child(panel);

	const double w = 1.05, h = 0.66;
	Ref<StandardMaterial3D> face;
	face.instantiate();
	face->set_albedo(Color(0.05, 0.055, 0.08));
	face->set_metallic(0.3);
	face->set_roughness(0.35);
	Ref<BoxMesh> fm;
	fm.instantiate();
	fm->set_size(Vector3(w, h, 0.02));
	MeshInstance3D *fmi = memnew(MeshInstance3D);
	fmi->set_name("face");
	fmi->set_mesh(fm);
	fmi->set_material_override(face);
	panel->add_child(fmi);

	accent_mat.instantiate();
	accent_mat->set_albedo(AMBER);
	accent_mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
	accent_mat->set_emission(AMBER);
	accent_mat->set_emission_energy_multiplier(0.7);
	auto strip = [&](const Vector3 &size, const Vector3 &pos) {
		Ref<BoxMesh> b;
		b.instantiate();
		b->set_size(size);
		MeshInstance3D *mi = memnew(MeshInstance3D);
		mi->set_mesh(b);
		mi->set_material_override(accent_mat);
		mi->set_position(pos);
		panel->add_child(mi);
	};
	strip(Vector3(w, 0.03, 0.01), Vector3(0, h / 2 - 0.015, 0.012));
	strip(Vector3(w, 0.006, 0.01), Vector3(0, -h / 2 + 0.003, 0.012));
	strip(Vector3(0.006, h, 0.01), Vector3(-w / 2 + 0.003, 0, 0.012));
	strip(Vector3(0.006, h, 0.01), Vector3(w / 2 - 0.003, 0, 0.012));

	auto label = [&](const char *name, int size, const Vector3 &pos) {
		Label3D *l = memnew(Label3D);
		l->set_name(name);
		l->set_font_size(size);
		l->set_pixel_size(0.0011);
		l->set_outline_size(0);
		l->set_position(pos);
		l->set_draw_flag(Label3D::FLAG_DOUBLE_SIDED, false);
		panel->add_child(l);
		return l;
	};
	counter = label("counter", 28, Vector3(-w / 2 + 0.05, 0.25, 0.02));
	counter->set_horizontal_alignment(HORIZONTAL_ALIGNMENT_LEFT);
	counter->set_modulate(Color(1.0, 0.78, 0.4));
	title = label("title", 64, Vector3(0, 0.15, 0.02));
	title->set_modulate(Color(0.96, 0.97, 1.0));
	body = label("body", 34, Vector3(0, -0.06, 0.02));
	body->set_width((w - 0.1) / 0.0011);
	body->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	body->set_modulate(Color(0.8, 0.83, 0.9));

	// Progress dots along the top right.
	const int n = (int)steps().size();
	Ref<SphereMesh> dm;
	dm.instantiate();
	dm->set_radius(0.011);
	dm->set_height(0.022);
	for (int i = 0; i < n; i++) {
		Ref<StandardMaterial3D> m;
		m.instantiate();
		m->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
		MeshInstance3D *d = memnew(MeshInstance3D);
		d->set_mesh(dm);
		d->set_material_override(m);
		d->set_position(Vector3(w / 2 - 0.05 - (n - 1 - i) * 0.04, 0.255, 0.02));
		panel->add_child(d);
		dots.push_back(m);
	}

	buttons.glow = 0.6;
	buttons.add(panel, "voice", "Voice on", "", Color(0.35, 0.8, 0.75), Vector2(0.3, 0.1), Transform3D(Basis(), Vector3(-0.35, -h / 2 - 0.09, 0)));
	buttons.add(panel, "skip", "Skip", "", Color(0.6, 0.65, 0.8), Vector2(0.3, 0.1), Transform3D(Basis(), Vector3(0, -h / 2 - 0.09, 0)));
	buttons.add(panel, "lobby", "Lobby", "", Color(0.65, 0.4, 1.0), Vector2(0.3, 0.1), Transform3D(Basis(), Vector3(0.35, -h / 2 - 0.09, 0)));
	for (auto &c : buttons.cards) {
		c->title->set_position(Vector3(0, -0.012, 0.02)); // centred: no subtitle
	}
	update_voice_button();
	build_talk_hints();
}

void Tutorial::build_talk_hints() {
	// SteamOS-style callouts: a thin blue ring round the B/Y button, and a label
	// floating beside the controller on a thin blue line. The label hangs on a
	// spring, so when you move the controller it trails behind and the line
	// stretches and shrinks.
	// Where B and Y sit, from the aim pose (fingers forward, -Z): on the top face,
	// a few centimetres back from the tip; the ring covers a centimetre or two of error.
	const Vector3 button(0.0, 0.02, 0.05);
	auto unshaded = [](const Color &c, bool add) {
		Ref<StandardMaterial3D> m;
		m.instantiate();
		m->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
		m->set_albedo(c);
		m->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
		if (add) {
			m->set_blend_mode(BaseMaterial3D::BLEND_MODE_ADD);
		}
		m->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, true); // seen through the controller model
		m->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
		m->set_render_priority(10);
		return m;
	};
	hint_mat = unshaded(HINT, false);
	glow_mat = unshaded(Color(HINT_GLOW, 0.6), true);
	// Over the real button: drawn on top of its own material, adding blue light.
	button_glow = unshaded(Color(HINT_GLOW, 0.6), true);
	button_glow->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, false);
	Ref<StandardMaterial3D> panel_mat = unshaded(Color(0.04, 0.06, 0.1, 0.82), false);
	panel_mat->set_render_priority(11);
	for (Node3D *hand : { links.left_hand, links.right_hand }) {
		if (!hand) {
			continue;
		}
		bool left = hand == links.left_hand;
		TalkHint h;
		h.left = left;
		h.root = memnew(Node3D);
		h.root->set_name("TutorialTalkHint");
		h.root->set_position(button);
		h.root->set_visible(false);
		hand->add_child(h.root);

		// The button itself glows: the controller model's B/Y part gets a glowing
		// overlay once it is found (see update_talk_hints). Until then, or if the
		// runtime's model has no such part, a soft glowing dot sits where it should be.
		h.dot = memnew(MeshInstance3D);
		Ref<SphereMesh> dm;
		dm.instantiate();
		dm->set_radius(0.0075);
		dm->set_height(0.004);
		dm->set_radial_segments(24);
		dm->set_rings(6);
		h.dot->set_mesh(dm);
		h.dot->set_material_override(glow_mat);
		h.dot->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
		h.root->add_child(h.dot);
		h.hand = hand;

		// The line: a unit cylinder stretched between the button and the label each frame.
		h.line = memnew(MeshInstance3D);
		Ref<CylinderMesh> lm;
		lm.instantiate();
		lm->set_top_radius(1.0);
		lm->set_bottom_radius(1.0);
		lm->set_height(1.0);
		lm->set_radial_segments(6);
		lm->set_rings(1);
		h.line->set_mesh(lm);
		h.line->set_material_override(hint_mat);
		h.line->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
		h.line->set_as_top_level(true);
		h.root->add_child(h.line);

		// The floating label: white text on a dark glassy pill with a thin blue edge.
		h.badge = memnew(Node3D);
		h.badge->set_name("badge");
		h.badge->set_as_top_level(true);
		h.root->add_child(h.badge);
		auto pill = [&](double radius, double length, const Ref<StandardMaterial3D> &mat, double z) {
			MeshInstance3D *mi = memnew(MeshInstance3D);
			Ref<CapsuleMesh> pm;
			pm.instantiate();
			pm->set_radius(radius);
			pm->set_height(length);
			pm->set_radial_segments(24);
			pm->set_rings(4);
			mi->set_mesh(pm);
			mi->set_rotation_degrees(Vector3(0, 0, 90));
			mi->set_scale(Vector3(1, 1, 0.02)); // flat
			mi->set_position(Vector3(0, 0, z));
			mi->set_material_override(mat);
			mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
			h.badge->add_child(mi);
		};
		pill(0.0118, 0.132, hint_mat, -0.0004); // the edge, peeking out round the panel
		pill(0.0108, 0.13, panel_mat, 0.0);
		Label3D *l = memnew(Label3D);
		l->set_name("label");
		l->set_text(left ? "Hold Y to talk" : "Hold B to talk");
		l->set_font_size(36);
		l->set_outline_size(0);
		l->set_pixel_size(0.0004);
		l->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
		l->set_draw_flag(Label3D::FLAG_SHADED, false);
		l->set_render_priority(12);
		l->set_position(Vector3(0, 0, 0.0004));
		h.badge->add_child(l);
		talk_hints.push_back(h);
	}
}

MeshInstance3D *Tutorial::find_button(Node3D *p_hand, bool p_left, bool &r_model_loaded) {
	// The runtime's controller model (XR_EXT_render_model) is a glTF scene under
	// the hand; its parts are named by the vendor. Look for the B (right) or Y
	// (left) button by name: "b_button", "button_b", "ButtonB", "y", ...
	if (!p_hand) {
		return nullptr;
	}
	r_model_loaded = false;
	Node *model = p_hand->find_child("ControllerModel", false, false);
	if (!model || model->get_child_count() == 0) {
		return nullptr;
	}
	const String want = p_left ? "y" : "b";
	MeshInstance3D *found = nullptr;
	PackedStringArray names;
	std::vector<Node *> stack = { model };
	while (!stack.empty() && names.size() < 200) {
		Node *n = stack.back();
		stack.pop_back();
		for (int i = n->get_child_count() - 1; i >= 0; i--) {
			stack.push_back(n->get_child(i));
		}
		names.push_back(n->get_name());
		if (Object::cast_to<MeshInstance3D>(n)) {
			r_model_loaded = true; // the runtime's model has its parts now
		}
		// Split "ButtonB" / "button_b" / "b-button" into lowercase words.
		String name = n->get_name();
		String spaced;
		for (int i = 0; i < name.length(); i++) {
			char32_t c = name[i];
			if (i > 0 && c >= 'A' && c <= 'Z' && name[i - 1] >= 'a' && name[i - 1] <= 'z') {
				spaced += " ";
			}
			spaced += String::chr(c);
		}
		PackedStringArray words = spaced.to_lower().replace("_", " ").replace("-", " ").replace("/", " ").replace(".", " ").split(" ", false);
		bool letter = words.has(want) || words.has(want + String("button")) || words.has(String("button") + want);
		if (!found && letter) {
			// The part itself, or the first mesh under it.
			Node *m = n;
			std::vector<Node *> sub = { n };
			MeshInstance3D *mesh = nullptr;
			while (!sub.empty() && !mesh) {
				Node *x = sub.back();
				sub.pop_back();
				mesh = Object::cast_to<MeshInstance3D>(x);
				for (int i = x->get_child_count() - 1; i >= 0; i--) {
					sub.push_back(x->get_child(i));
				}
			}
			(void)m;
			found = mesh;
		}
	}
	if (!logged_model_parts) {
		logged_model_parts = true;
		UtilityFunctions::print("[tutorial] controller model parts: " + String(", ").join(names));
	}
	return found;
}

void Tutorial::update_talk_hints(double p_delta) {
	const Step &s = steps()[step];
	bool show = (links.xr || force_talk_hint) && !done_flash && (std::string(s.id) == "hello" || std::string(s.id) == "talk");
	// Find each controller's own B/Y part. The runtime's model can load late, and
	// can be replaced, so keep looking once a second while the hint is up.
	for (TalkHint &h : talk_hints) {
		if (h.button && ObjectDB::get_instance(h.button_id) != h.button) {
			h.button = nullptr; // the model was replaced: look again
		}
		if (!show || h.button || t < h.next_search) {
			continue;
		}
		h.next_search = t + 1.0;
		bool loaded = false;
		const char *want = h.left ? "Y" : "B";
		h.button = find_button(h.hand, h.left, loaded);
		if (h.button) {
			h.button_id = h.button->get_instance_id();
			h.button->set_material_overlay(button_glow);
			h.absent = false;
			UtilityFunctions::print(vformat("[tutorial] %s button found in the controller model: %s", want, h.button->get_name()));
		} else if (loaded && !h.absent) {
			// A controller without that button (the Steam Frame's left one has a
			// d-pad; A, B, X and Y are all on the right): no hint pointing at nothing.
			h.absent = true;
			UtilityFunctions::print(vformat("[tutorial] the %s controller has no %s button; no hint on it", h.left ? "left" : "right", want));
		} else if (!loaded && !h.logged) {
			UtilityFunctions::print(vformat("[tutorial] no controller model on the %s hand yet; a glowing dot marks the %s button", h.left ? "left" : "right", want));
		}
		h.logged = true;
	}
	// If no controller shows its button (no model, or none matched), keep the
	// guessed dots rather than hiding every hint.
	bool any_found = false;
	for (const TalkHint &h : talk_hints) {
		any_found = any_found || h.button;
	}
	for (size_t i = 0; i < talk_hints.size(); i++) {
		TalkHint &h = talk_hints[i];
		// On flatscreen (tests) both controllers sit in one spot: show one.
		bool vis = show && (links.xr || i + 1 == talk_hints.size());
		if (vis && !h.root->is_visible()) {
			h.settled = false;
		}
		vis = vis && !(h.absent && any_found);
		h.root->set_visible(vis);
		if (!vis && h.button && ObjectDB::get_instance(h.button_id) == h.button) {
			h.button->set_material_overlay(Ref<Material>());
			h.button = nullptr;
		}
	}
	if (!show) {
		return;
	}
	double pulse = 0.5 + 0.5 * std::sin(t * 4.0);
	glow_mat->set_albedo(Color(HINT_GLOW, 0.45 + 0.5 * pulse));
	button_glow->set_albedo(Color(HINT_GLOW, 0.5 + 0.5 * pulse));
	Vector3 eye = links.head ? links.head->get_global_position() : Vector3(0, 1.6, 0);
	double dt = std::min(p_delta, 1.0 / 30.0);
	for (TalkHint &h : talk_hints) {
		if (!h.root->is_visible_in_tree()) {
			continue;
		}
		h.dot->set_visible(h.button == nullptr);

		// The line starts at the real button (the centre of its mesh), not at the
		// guessed spot: on the Steam Frame B sits ~3.5 cm from the guess.
		Transform3D bx = h.root->get_global_transform();
		Vector3 from = bx.origin;
		if (h.button && h.button->get_mesh().is_valid()) {
			from = h.button->get_global_transform().xform(h.button->get_aabb().get_center());
		}
		h.anchor = from;
		// Where the label wants to be: above the controller and out to its side.
		Vector3 side = bx.basis.get_column(0);
		side.y = 0;
		side = side.length() > 0.01 ? side.normalized() : Vector3(1, 0, 0);
		Vector3 target = from + Vector3(0, 0.085, 0) + side * (h.left ? -0.07 : 0.07);
		if (!h.settled) {
			h.pos = target;
			h.vel = Vector3();
			h.settled = true;
		}
		// A soft spring with a little bounce: it trails behind and swings back.
		const double k = 70.0, damping = 9.0;
		Vector3 acc = (target - h.pos) * k - h.vel * damping;
		h.vel += acc * dt;
		h.pos += h.vel * dt;
		if (h.pos.distance_to(target) > 0.5) {
			h.pos = target + (h.pos - target).normalized() * 0.5; // never lost behind you
		}
		// Face the viewer, upright.
		Vector3 away = h.pos - eye;
		Basis facing = (away.length() > 0.01 && std::abs(away.normalized().y) < 0.98) ? Basis::looking_at(away, Vector3(0, 1, 0)) : Basis();
		h.badge->set_global_transform(Transform3D(facing, h.pos));

		// The line runs from the ring's edge to the bottom of the label.
		Vector3 to = h.pos - Vector3(0, 0.0118, 0);
		Vector3 dir = to - from;
		double len = dir.length();
		if (len < 0.02) {
			h.line->set_visible(false);
			continue;
		}
		dir /= len;
		Vector3 start = from + dir * 0.012;
		len -= 0.012;
		Vector3 y = dir;
		Vector3 x = y.cross(std::abs(y.y) < 0.9 ? Vector3(0, 1, 0) : Vector3(1, 0, 0)).normalized();
		Vector3 z = x.cross(y);
		const double r = 0.0006;
		// Basis(a, b, c) takes the columns: the cylinder's own Y runs along the line.
		// (Transposing this drew a long upright stick through the label instead.)
		h.line->set_global_transform(Transform3D(Basis(x * r, y * len, z * r), start + y * (len / 2)));
		h.line->set_visible(true);
	}
}

void Tutorial::update_voice_button() {
	if (MenuCard *b = buttons.find("voice")) {
		b->title->set_text(links.narrate ? "Voice on" : "Voice off");
	}
}

void Tutorial::set_narrate(bool p_on) {
	if (links.narrate == p_on) {
		return;
	}
	links.narrate = p_on;
	if (links.save_narrate) {
		links.save_narrate(p_on);
	}
	speech.clear();
	if (!p_on) {
		if (links.hush) {
			links.hush();
		}
		awaiting_audio = false;
	} else if (panel && !done_flash) {
		speak_step(); // read out the step you're on
	}
	if (panel) {
		update_voice_button();
	}
	UtilityFunctions::print(vformat("[tutorial] narration %s", p_on ? "on" : "off"));
}

void Tutorial::speak_step() {
	speech.clear();
	if (!links.narrate || !links.say) {
		return;
	}
	const Step &s = steps()[step];
	speech.push_back(String::utf8(s.title).replace("\"", "") + ".");
	for (const String &part : step_text(s).replace("\"", "").split(". ", false)) {
		String p = part.strip_edges();
		if (!p.is_empty()) {
			speech.push_back(p.ends_with(".") || p.ends_with("!") || p.ends_with("?") ? p : p + ".");
		}
	}
}

bool Tutorial::voice_busy() const {
	return awaiting_audio || (links.speaking && links.speaking()) || t - last_voice < QUIET_BEFORE_NEXT;
}

void Tutorial::update_speech() {
	bool playing = links.speaking && links.speaking();
	if (playing) {
		awaiting_audio = false;
		last_voice = t;
	} else if (awaiting_audio && t - said_at > 4.0) {
		awaiting_audio = false; // no audio came (no voice installed, or piper is slow): don't hang
	}
	if (speech.empty() || playing || awaiting_audio || t - last_voice < SENTENCE_GAP) {
		return;
	}
	String next = speech.front();
	speech.pop_front();
	links.say(next);
	awaiting_audio = links.speaking != nullptr;
	said_at = t;
}

void Tutorial::show_step(bool p_speak) {
	const Step &s = steps()[step];
	satisfied = false;
	done_flash = false;
	turn = Turn();
	step_pointed = false;
	seen_status = seen_reply = 0.0;
	interact_baseline = interact_state();
	counter->set_text(vformat("TUTORIAL   %d / %d", step + 1, (int)steps().size()));
	title->set_text(String::utf8(s.title));
	body->set_text(step_text(s));
	accent_mat->set_albedo(AMBER);
	accent_mat->set_emission(AMBER);
	for (int i = 0; i < (int)dots.size(); i++) {
		Color c = i < step ? GREEN : (i == step ? AMBER : Color(0.3, 0.32, 0.38));
		dots[i]->set_albedo(c);
		dots[i]->set_emission(c);
		dots[i]->set_emission_energy_multiplier(i <= step ? 0.8 : 0.1);
	}
	bool manual = s.check == Check::Wrists && !links.xr;
	if (MenuCard *b = buttons.find("skip")) {
		b->title->set_text(s.check == Check::Finish ? "Done" : (manual ? "Next" : "Skip"));
	}
	UtilityFunctions::print(vformat("[tutorial] step %d: %s", step + 1, String::utf8(s.id)));
	if (p_speak) {
		speak_step();
	}
}

void Tutorial::complete() {
	if (done_flash) {
		return;
	}
	done_flash = true;
	title->set_text("Nice!");
	accent_mat->set_albedo(GREEN);
	accent_mat->set_emission(GREEN);
	if (step < (int)dots.size()) {
		dots[step]->set_albedo(GREEN);
		dots[step]->set_emission(GREEN);
	}
	next_at = t + DONE_PAUSE;
	done_at = t;
	speech.clear(); // don't keep reading out a step that's done
	UtilityFunctions::print(vformat("[tutorial] step %d done", step + 1));
}

void Tutorial::skip() {
	if (!panel) {
		return;
	}
	if (steps()[step].check == Check::Finish) {
		stop(); // "Done": keep building without the panel
		return;
	}
	step++;
	if (links.hush && links.narrate) {
		links.hush(); // stop reading the old step
	}
	awaiting_audio = false;
	show_step(true);
}

void Tutorial::place_panel(bool p_snap) {
	if (!links.head || !panel) {
		return;
	}
	Transform3D h = links.head->get_global_transform();
	Vector3 f = -h.basis.get_column(2);
	f.y = 0;
	if (f.length() < 0.1) {
		f = Vector3(0, 0, -1);
	}
	f.normalize();
	// To the left of where you look, so it doesn't cover what you build.
	double side = links.xr ? 0.42 : 0.55;
	Vector3 dir = f.rotated(Vector3(0, 1, 0), side);
	Vector3 pos = h.origin + dir * (links.xr ? 1.4 : 1.6);
	pos.y = h.origin.y - (links.xr ? 0.12 : 0.02);
	Vector3 look = pos - h.origin;
	look.y = 0;
	panel_target = Transform3D(Basis::looking_at(look, Vector3(0, 1, 0)), pos);
	if (p_snap) {
		panel->set_global_transform(panel_target);
		panel_moving = false;
	} else {
		panel_moving = true;
	}
}

void Tutorial::process(double p_delta) {
	t += p_delta;
	if (!panel) {
		return;
	}
	// Follow lazily: only move when the panel is well out of view or too far.
	if (links.head) {
		Transform3D h = links.head->get_global_transform();
		Vector3 f = -h.basis.get_column(2);
		Vector3 to = panel->get_global_position() - h.origin;
		Vector2 f2(f.x, f.z), to2(to.x, to.z);
		if (f2.length() > 0.1 && to2.length() > 0.01) {
			double ang = std::abs(f2.angle_to(to2));
			if (ang > Math::deg_to_rad(70.0) || to2.length() > 2.8 || to2.length() < 0.5) {
				place_panel(false);
			}
		}
		if (panel_moving) {
			Transform3D cur = panel->get_global_transform();
			double k = std::min(1.0, p_delta * 4.0);
			Transform3D next = cur.interpolate_with(panel_target, k);
			panel->set_global_transform(next);
			if (next.origin.distance_to(panel_target.origin) < 0.01) {
				panel_moving = false;
			}
		}
	}

	update_speech();
	update_talk_hints(p_delta);

	String chosen = buttons.process(p_delta);
	if (chosen == "voice") {
		set_narrate(!links.narrate);
		return;
	}
	if (chosen == "skip") {
		skip();
		return;
	}
	if (chosen == "lobby") {
		if (links.to_lobby) {
			links.to_lobby();
		}
		return;
	}

	// Move on once "Nice!" has shown for a while and Claude has finished talking.
	if (done_flash && t >= next_at && (!voice_busy() || t - done_at > MAX_WAIT)) {
		next_at = -1.0;
		step = std::min(step + 1, (int)steps().size() - 1);
		show_step(true);
		return;
	}

	// Switches, buttons, TVs and lights: done when any of them changes.
	if (steps()[step].check == Check::Interact && !done_flash && t >= next_scan) {
		next_scan = t + 0.2;
		std::string now = interact_state();
		if (now != interact_baseline) {
			if (interact_baseline.empty() || now.size() < interact_baseline.size()) {
				interact_baseline = now; // something was added or removed, not switched
			} else {
				complete();
			}
		}
	}

	// Wrist panels: count the time each one is in front of your eyes.
	const Step &s = steps()[step];
	if (s.check == Check::Wrists && links.xr && !done_flash && links.head) {
		Transform3D h = links.head->get_global_transform();
		Vector3 fwd = -h.basis.get_column(2);
		auto looking_at = [&](Node3D *p) {
			if (!p || !p->is_visible_in_tree()) {
				return false;
			}
			Vector3 to = p->get_global_position() - h.origin;
			return to.length() < 0.9 && fwd.angle_to(to) < 0.45 && p->get_global_transform().basis.get_column(2).dot(-to) > 0.0;
		};
		if (looking_at(links.status_panel)) seen_status += p_delta;
		if (looking_at(links.reply_panel)) seen_reply += p_delta;
		if (seen_status > 0.5 && seen_reply > 0.5) {
			complete();
		}
	}
}

std::string Tutorial::interact_state() const {
	// One letter per switch, button, TV and light, in tree order: changes when any is flipped.
	std::string out;
	if (!links.objects) {
		return out;
	}
	std::vector<Node *> stack = { links.objects };
	int visited = 0;
	while (!stack.empty() && visited < 4000) {
		Node *n = stack.back();
		stack.pop_back();
		visited++;
		if (PrefabToggle *p = Object::cast_to<PrefabToggle>(n)) {
			out += p->is_on() ? 'S' : 's';
		} else if (PrefabTV *p = Object::cast_to<PrefabTV>(n)) {
			out += p->is_on() ? 'T' : 't';
		} else if (PrefabPushButton *p = Object::cast_to<PrefabPushButton>(n)) {
			out += p->is_down() ? 'B' : 'b';
		} else if (Light3D *l = Object::cast_to<Light3D>(n)) {
			out += l->is_visible_in_tree() && l->get_param(Light3D::PARAM_ENERGY) > 0.01 ? 'L' : 'l';
		}
		for (int i = n->get_child_count() - 1; i >= 0; i--) {
			stack.push_back(n->get_child(i));
		}
	}
	return out;
}

void Tutorial::on_request(const String &p_text, const json &p_pointing, const json &p_hands) {
	if (!panel) {
		return;
	}
	if (p_pointing.is_array()) {
		for (const json &p : p_pointing) {
			std::string w = p.value("word", std::string());
			if (p.value("gesture", true)) {
				turn.words.insert(w);
				const json &hit = p.contains("hit") ? p["hit"] : json();
				if ((w == "this" || w == "that" || w == "these" || w == "those") && hit.is_object() &&
						!hit.value("object_id", std::string()).empty()) {
					turn.pointed_at_object = true;
					step_pointed = true;
				}
			}
		}
	}
	requested = true;
	if (p_hands.is_array() && !p_hands.empty()) {
		turn.hands = true;
	}
}

bool Tutorial::check_turn() const {
	const Step &s = steps()[step];
	switch (s.check) {
		case Check::Reply:
			return requested;
		case Check::AnyChange:
			return turn.changed;
		case Check::There:
			return turn.changed && (turn.words.count("there") || turn.words.count("here"));
		case Check::This:
			// Any object counts, and Claude may ask where first and move it on the next turn.
			return turn.changed && (turn.pointed_at_object || step_pointed);
		case Check::Hands:
			return turn.changed && (turn.hands || !links.xr);
		case Check::Tool: {
			for (const String &name : String(s.tool).split("|")) {
				if (turn.tools.count(to_std(name))) {
					return true;
				}
			}
			return false;
		}
		default:
			return false;
	}
}

void Tutorial::on_tool(const std::string &p_name) {
	if (!panel || done_flash) {
		return;
	}
	turn.tools.insert(p_name);
	if (!is_read_only(p_name)) {
		turn.changed = true;
	}
	if (check_turn()) {
		satisfied = true;
	}
}

void Tutorial::on_turn_done(bool p_error) {
	if (!panel) {
		return;
	}
	if (!satisfied && !p_error && check_turn()) {
		satisfied = true; // the "hello" step: any answered request
	}
	if (satisfied && !done_flash) {
		complete();
	}
	turn = Turn();
	requested = false;
}

json Tutorial::context() const {
	if (!panel) {
		return json();
	}
	const Step &s = steps()[step];
	return { { "step", s.id },
		{ "goal", to_std(step_text(s)) },
		{ "note", "The user is doing the Wordspace tutorial. Do what they ask simply and quickly, and keep replies to one short sentence." } };
}

json Tutorial::state() const {
	json j = { { "active", panel != nullptr }, { "narrate", links.narrate } };
	if (panel) {
		j["step"] = steps()[step].id;
		j["index"] = step;
		j["satisfied"] = satisfied;
		j["completed"] = done_flash;
		j["title"] = to_std(title->get_text());
		j["skip_label"] = to_std(const_cast<MenuCards &>(buttons).find("skip")->title->get_text());
		j["voice_label"] = to_std(const_cast<MenuCards &>(buttons).find("voice")->title->get_text());
		j["queued_speech"] = (int)speech.size();
		j["talk_hint"] = !talk_hints.empty() && talk_hints.back().root->is_visible();
		j["talk_hints"] = (int)talk_hints.size();
		if (!talk_hints.empty()) {
			const TalkHint &h = talk_hints.back();
			j["talk_button"] = h.button ? to_std(String(h.button->get_name())) : std::string();
			j["talk_dot"] = h.dot->is_visible();
			if (h.line->is_visible()) {
				// How far the line's two ends are from the button and from the label's bottom.
				Transform3D lx = h.line->get_global_transform();
				Vector3 half = lx.basis.get_column(1) * 0.5;
				j["talk_line_top_error"] = (lx.origin + half).distance_to(h.pos - Vector3(0, 0.0118, 0));
				j["talk_line_bottom_error"] = (lx.origin - half).distance_to(h.anchor);
			}
			if (h.button) {
				// How far the line starts from the glowing button's centre.
				Vector3 c = h.button->get_global_transform().xform(h.button->get_aabb().get_center());
				j["talk_anchor_error"] = h.anchor.distance_to(c);
			}
		}
		json absent = json::array();
		for (const TalkHint &h : talk_hints) {
			if (h.absent) {
				absent.push_back(h.left ? "left" : "right");
			}
		}
		j["talk_absent"] = absent;
		Vector3 p = panel->get_global_position();
		j["panel_position"] = { p.x, p.y, p.z };
	}
	return j;
}

ToolResult Tutorial::test_tool(const json &p_args) {
	std::string action = p_args.value("action", std::string("state"));
	if (action == "start") {
		start(p_args.value("step", 0));
	} else if (action == "stop") {
		stop();
	} else if (action == "request") {
		on_request(to_godot(p_args.value("text", std::string())), p_args.value("pointing", json::array()), p_args.value("hands", json::array()));
	} else if (action == "tool") {
		on_tool(p_args.value("name", std::string()));
	} else if (action == "turn_done") {
		on_turn_done(false);
	} else if (action == "skip") {
		skip();
	} else if (action == "advance") {
		// Skip the "Nice!" pause and the wait for the voice.
		next_at = t;
		done_at = t - MAX_WAIT - 1.0;
	} else if (action == "fake_controller_model") {
		// Stand-ins for the runtime's models, shaped like the Steam Frame's: the
		// right controller has A, B, X and Y; the left one has a d-pad and no Y.
		auto fake = [](Node3D *p_hand, const char *p_root, std::vector<std::pair<const char *, Vector3>> p_parts) {
			if (!p_hand || p_hand->find_child("ControllerModel", false, false)) {
				return;
			}
			Node3D *m = memnew(Node3D);
			m->set_name("ControllerModel");
			p_hand->add_child(m);
			Node3D *root = memnew(Node3D);
			root->set_name(p_root);
			m->add_child(root);
			for (auto &part : p_parts) {
				// Like the real model: every part sits at the model's origin and
				// its vertices say where it is.
				MeshInstance3D *b = memnew(MeshInstance3D);
				b->set_name(part.first);
				Ref<SphereMesh> sm;
				sm.instantiate();
				sm->set_radius(0.006);
				sm->set_height(0.006);
				Ref<ArrayMesh> am;
				am.instantiate();
				Array arrays = sm->get_mesh_arrays();
				PackedVector3Array v = arrays[Mesh::ARRAY_VERTEX];
				for (int64_t i = 0; i < v.size(); i++) {
					v.set(i, v[i] + part.second);
				}
				arrays[Mesh::ARRAY_VERTEX] = v;
				am->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
				b->set_mesh(am);
				root->add_child(b);
			}
		};
		// Measured on the Frame (2026-12-20), in the aim pose: B at (0.025, 0.003, 0.03).
		fake(links.right_hand, "frame_controller_right", { { "body", Vector3(0, -0.01, 0.06) }, { "button_b", Vector3(0.025, 0.003, 0.03) }, { "button_y", Vector3(0.016, 0.005, 0.023) } });
		fake(links.left_hand, "frame_controller_left", { { "body", Vector3(0, -0.01, 0.06) }, { "dpad", Vector3(-0.02, 0.004, 0.03) } });
	} else if (action == "show_talk_hint") {
		force_talk_hint = p_args.value("on", true);
		update_talk_hints(0.0);
	} else if (action == "narrate") {
		set_narrate(p_args.value("on", true));
	} else if (action == "press") {
		// Press a panel button as if clicked: "voice", "skip" or "lobby".
		std::string id = p_args.value("button", std::string());
		if (id == "voice") {
			set_narrate(!links.narrate);
		} else if (id == "skip") {
			skip();
		} else {
			return { "unknown button", true };
		}
	} else if (action != "state") {
		return { "unknown action", true };
	}
	return { state(), false };
}

} // namespace wordspace
