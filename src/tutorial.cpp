#include "tutorial.h"

#include "prefabs.h"
#include "world_tools.h"

#include <godot_cpp/classes/light3d.hpp>

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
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
	for (Node3D *h : talk_hints) {
		if (h->get_parent()) {
			h->get_parent()->remove_child(h);
		}
		h->queue_free();
	}
	talk_hints.clear();
	talk_arrows.clear();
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
	// Where B and Y sit on the controller, from its aim pose (fingers forward, -Z):
	// on the top face, a few centimetres back from the tip. The ring is big enough
	// to cover the button even if it is off by a centimetre or two.
	const Vector3 button(0.0, 0.02, 0.05);
	hint_mat.instantiate();
	hint_mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	hint_mat->set_albedo(AMBER);
	hint_mat->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, true); // seen through the controller model
	hint_mat->set_render_priority(10);
	glow_mat.instantiate();
	glow_mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	glow_mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	glow_mat->set_blend_mode(BaseMaterial3D::BLEND_MODE_ADD);
	glow_mat->set_albedo(Color(1.0, 0.75, 0.3, 0.9));
	glow_mat->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, true);
	glow_mat->set_render_priority(10);
	for (Node3D *hand : { links.left_hand, links.right_hand }) {
		if (!hand) {
			continue;
		}
		bool left = hand == links.left_hand;
		Node3D *hint = memnew(Node3D);
		hint->set_name("TutorialTalkHint");
		hint->set_position(button);
		hint->set_visible(false);
		hand->add_child(hint);
		talk_hints.push_back(hint);

		// The glow: a bright ring and a soft disc over the button.
		MeshInstance3D *ring = memnew(MeshInstance3D);
		Ref<TorusMesh> tm;
		tm.instantiate();
		tm->set_inner_radius(0.011);
		tm->set_outer_radius(0.016);
		ring->set_mesh(tm);
		ring->set_material_override(hint_mat);
		hint->add_child(ring);
		MeshInstance3D *disc = memnew(MeshInstance3D);
		Ref<CylinderMesh> dm;
		dm.instantiate();
		dm->set_top_radius(0.012);
		dm->set_bottom_radius(0.012);
		dm->set_height(0.002);
		disc->set_mesh(dm);
		disc->set_material_override(glow_mat);
		hint->add_child(disc);

		// An arrow above it, pointing down at the button, bobbing.
		Node3D *arrow = memnew(Node3D);
		arrow->set_position(Vector3(0, 0.05, 0));
		hint->add_child(arrow);
		talk_arrows.push_back(arrow);
		MeshInstance3D *head = memnew(MeshInstance3D);
		Ref<CylinderMesh> hm;
		hm.instantiate();
		hm->set_top_radius(0.0);
		hm->set_bottom_radius(0.012);
		hm->set_height(0.02);
		head->set_mesh(hm);
		head->set_material_override(hint_mat);
		head->set_rotation_degrees(Vector3(180, 0, 0)); // tip down
		head->set_position(Vector3(0, -0.012, 0));
		arrow->add_child(head);
		MeshInstance3D *shaft = memnew(MeshInstance3D);
		Ref<CylinderMesh> sm;
		sm.instantiate();
		sm->set_top_radius(0.004);
		sm->set_bottom_radius(0.004);
		sm->set_height(0.025);
		shaft->set_mesh(sm);
		shaft->set_material_override(hint_mat);
		shaft->set_position(Vector3(0, 0.01, 0));
		arrow->add_child(shaft);

		Label3D *l = memnew(Label3D);
		l->set_name("label");
		l->set_text(left ? "Hold Y to talk" : "Hold B to talk");
		l->set_font_size(32);
		l->set_outline_size(8);
		l->set_pixel_size(0.0006);
		l->set_billboard_mode(BaseMaterial3D::BILLBOARD_ENABLED);
		l->set_draw_flag(Label3D::FLAG_DISABLE_DEPTH_TEST, true);
		l->set_render_priority(11);
		l->set_modulate(Color(1.0, 0.85, 0.55));
		l->set_position(Vector3(0, 0.04, 0));
		arrow->add_child(l);
	}
}

void Tutorial::update_talk_hints() {
	const Step &s = steps()[step];
	bool show = (links.xr || force_talk_hint) && !done_flash && (std::string(s.id) == "hello" || std::string(s.id) == "talk");
	double pulse = 0.5 + 0.5 * std::sin(t * 5.0);
	for (Node3D *h : talk_hints) {
		h->set_visible(show);
	}
	if (!show) {
		return;
	}
	for (Node3D *a : talk_arrows) {
		a->set_position(Vector3(0, 0.045 + 0.012 * std::sin(t * 4.0), 0));
	}
	glow_mat->set_albedo(Color(1.0, 0.75, 0.3, 0.35 + 0.6 * pulse));
	Color c = AMBER.lerp(Color(1, 1, 0.85), pulse * 0.6);
	hint_mat->set_albedo(c);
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
	update_talk_hints();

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
		j["talk_hint"] = !talk_hints.empty() && talk_hints[0]->is_visible();
		j["talk_hints"] = (int)talk_hints.size();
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
	} else if (action == "show_talk_hint") {
		force_talk_hint = p_args.value("on", true);
		update_talk_hints();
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
