#include "lobby.h"

#include "devlog.h"

#include "behavior_host.h"
#include "prefabs.h"
#include "version.h"
#include "world_tools.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/multi_mesh.hpp>
#include <godot_cpp/classes/multi_mesh_instance3d.hpp>
#include <godot_cpp/classes/omni_light3d.hpp>
#include <godot_cpp/classes/prism_mesh.hpp>
#include <godot_cpp/classes/procedural_sky_material.hpp>
#include <godot_cpp/classes/random_number_generator.hpp>
#include <godot_cpp/classes/sky.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/spot_light3d.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <set>
#include <sstream>
#include <vector>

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

Ref<StandardMaterial3D> glow_material(const Color &p_color, double p_energy) {
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_albedo(p_color);
	m->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
	m->set_emission(p_color);
	m->set_emission_energy_multiplier(p_energy);
	return m;
}

Ref<StandardMaterial3D> solid_material(const Color &p_color, double p_metallic, double p_roughness) {
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_albedo(p_color);
	m->set_metallic(p_metallic);
	m->set_roughness(p_roughness);
	return m;
}

MeshInstance3D *add_mesh(Node3D *p_parent, const String &p_name, const Ref<Mesh> &p_mesh, const Ref<Material> &p_mat, const Vector3 &p_pos = Vector3()) {
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_name(p_name);
	mi->set_mesh(p_mesh);
	mi->set_material_override(p_mat);
	mi->set_position(p_pos);
	p_parent->add_child(mi);
	return mi;
}

Ref<BoxMesh> box(const Vector3 &p_size) {
	Ref<BoxMesh> b;
	b.instantiate();
	b->set_size(p_size);
	return b;
}

Label3D *add_label(Node3D *p_parent, const String &p_name, const String &p_text, int p_font_size, double p_pixel, const Vector3 &p_pos) {
	Label3D *l = memnew(Label3D);
	l->set_name(p_name);
	l->set_text(p_text);
	l->set_font_size(p_font_size);
	l->set_pixel_size(p_pixel);
	l->set_outline_size(0);
	l->set_position(p_pos);
	l->set_draw_flag(Label3D::FLAG_DOUBLE_SIDED, false);
	p_parent->add_child(l);
	return l;
}

} // namespace

bool api_key_in_use() {
	const char *key = std::getenv("ANTHROPIC_API_KEY");
	return key && *key;
}

namespace {

std::vector<std::string> words_of(const std::string &p_text) {
	std::vector<std::string> out;
	std::string w;
	for (char c : p_text) {
		if (std::isalnum((unsigned char)c) || c == '\'') {
			if (c != '\'') {
				w += (char)std::tolower((unsigned char)c);
			}
		} else if (!w.empty()) {
			out.push_back(w);
			w.clear();
		}
	}
	if (!w.empty()) {
		out.push_back(w);
	}
	return out;
}

const double EYE_HEIGHT = 1.6;

} // namespace

// ---------------------------------------------------------------------------
// Spoken commands

const char *choice_name(LobbyChoice p_choice) {
	switch (p_choice) {
		case LobbyChoice::Continue: return "continue";
		case LobbyChoice::New: return "new";
		case LobbyChoice::Tutorial: return "tutorial";
		case LobbyChoice::Exit: return "exit";
		case LobbyChoice::Lobby: return "lobby";
		case LobbyChoice::Worlds: return "worlds";
		case LobbyChoice::Open: return "open";
		case LobbyChoice::Back: return "back";
		case LobbyChoice::More: return "more";
		case LobbyChoice::Settings: return "settings";
		default: return "none";
	}
}

LobbyCommand parse_lobby_speech(const std::string &p_text, bool p_in_lobby) {
	LobbyCommand cmd;
	std::vector<std::string> w = words_of(p_text);
	if (w.empty()) {
		return cmd;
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

	if (!p_in_lobby) {
		// Only a plain request to go back, so "build a lobby with a desk" still goes to Claude.
		static const std::set<std::string> filler = { "go", "back", "to", "the", "take", "me", "return", "open", "exit",
			"please", "can", "you", "now", "lets", "let", "us", "i", "want", "would", "like", "show", "quit", "and", "save" };
		std::vector<std::string> rest;
		for (const std::string &x : w) {
			if (!filler.count(x)) {
				rest.push_back(x);
			}
		}
		if ((rest.size() == 1 && (rest[0] == "lobby" || rest[0] == "menu")) ||
				(rest.size() == 2 && rest[0] == "main" && rest[1] == "menu")) {
			cmd.choice = LobbyChoice::Lobby;
		}
		return cmd;
	}

	// "new world called castle", "make a new one named forest"
	for (size_t i = 0; i + 1 < w.size(); i++) {
		if (w[i] == "called" || w[i] == "named" || (w[i] == "name" && i > 0)) {
			std::string name;
			for (size_t j = i + 1; j < w.size(); j++) {
				name += (j > i + 1 ? " " : "") + w[j];
			}
			cmd.choice = LobbyChoice::New;
			cmd.name = to_godot(name);
			return cmd;
		}
	}
	// "open castle", "load the tower and car world", "play my forest"
	static const std::set<std::string> open_verbs = { "open", "load", "play", "enter", "visit", "join" };
	bool tutorial_words = has({ "tutorial", "tutorials", "teach", "learn", "training", "guide", "help", "how" });
	for (size_t i = 0; i < w.size() && !tutorial_words; i++) {
		if (!open_verbs.count(w[i])) {
			continue;
		}
		size_t j = i + 1;
		while (j < w.size() && (w[j] == "the" || w[j] == "my" || w[j] == "up")) {
			j++;
		}
		std::vector<std::string> rest(w.begin() + j, w.end());
		if (!rest.empty() && rest.back() == "please") {
			rest.pop_back();
		}
		std::string name;
		for (const std::string &x : rest) {
			name += (name.empty() ? "" : " ") + x;
		}
		static const std::set<std::string> last = { "", "last", "last world", "last one", "previous", "previous world", "world", "it" };
		static const std::set<std::string> list = { "worlds", "world list", "saved worlds", "saves", "list", "other worlds" };
		if (last.count(name)) {
			cmd.choice = w[i] == "open" && name.empty() ? LobbyChoice::Worlds : LobbyChoice::Continue;
		} else if (list.count(name)) {
			cmd.choice = LobbyChoice::Worlds;
		} else {
			cmd.choice = LobbyChoice::Open;
			cmd.name = to_godot(name);
		}
		return cmd;
	}
	if (has({ "settings", "setting", "options", "preferences", "comfort" })) {
		cmd.choice = LobbyChoice::Settings;
		return cmd;
	}
	if (!tutorial_words && has({ "worlds", "saves", "saved", "list" })) {
		cmd.choice = LobbyChoice::Worlds;
		return cmd;
	}
	if (has({ "tutorial", "tutorials", "teach", "learn", "training", "guide", "help", "how" })) {
		cmd.choice = LobbyChoice::Tutorial;
	} else if (has({ "continue", "resume", "load", "last", "carry", "keep", "previous", "back" })) {
		cmd.choice = LobbyChoice::Continue;
	} else if (has({ "new", "fresh", "empty", "blank", "create", "start" })) {
		cmd.choice = LobbyChoice::New;
	} else if (has({ "exit", "quit", "goodbye", "bye" }) || (has({ "close" }) && has({ "wordspace", "app", "game" }))) {
		cmd.choice = LobbyChoice::Exit;
	}
	return cmd;
}

// ---------------------------------------------------------------------------
// Cards

MenuCard *MenuCards::add(Node3D *p_parent, const String &p_id, const String &p_title, const String &p_subtitle,
		const Color &p_color, const Vector2 &p_size, const Transform3D &p_xform) {
	cards.push_back(std::make_unique<MenuCard>());
	MenuCard *c = cards.back().get();
	c->id = p_id;
	c->color = p_color;
	c->rest = p_xform;

	StaticBody3D *body = memnew(StaticBody3D);
	body->set_name("card_" + p_id);
	body->set_transform(p_xform);
	p_parent->add_child(body);
	c->body = body;

	const double w = p_size.x, h = p_size.y;
	CollisionShape3D *cs = memnew(CollisionShape3D);
	Ref<BoxShape3D> shape;
	shape.instantiate();
	shape->set_size(Vector3(w, h, 0.06));
	cs->set_shape(shape);
	body->add_child(cs);

	c->face_mat = solid_material(Color(0.055, 0.06, 0.085), 0.3, 0.35);
	c->face_mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
	c->face_mat->set_emission(p_color);
	c->face_mat->set_emission_energy_multiplier(0.04);
	c->face = add_mesh(body, "face", box(Vector3(w, h, 0.025)), c->face_mat);

	// A thin neon frame, brighter along the top.
	c->accent_mat = glow_material(p_color, glow);
	const double t = 0.008, z = 0.014;
	add_mesh(body, "accent_top", box(Vector3(w, 0.03, 0.01)), c->accent_mat, Vector3(0, h / 2 - 0.015, z));
	add_mesh(body, "frame_bottom", box(Vector3(w, t, 0.01)), c->accent_mat, Vector3(0, -h / 2 + t / 2, z));
	add_mesh(body, "frame_left", box(Vector3(t, h, 0.01)), c->accent_mat, Vector3(-w / 2 + t / 2, 0, z));
	add_mesh(body, "frame_right", box(Vector3(t, h, 0.01)), c->accent_mat, Vector3(w / 2 - t / 2, 0, z));

	const double px = 0.0016 * (w / 0.8);
	c->title = add_label(body, "title", p_title, 72, px, Vector3(0, -h * 0.13, 0.02));
	c->title->set_modulate(Color(0.95, 0.97, 1.0));
	c->subtitle = add_label(body, "subtitle", p_subtitle, 34, px, Vector3(0, -h * 0.33, 0.02));
	c->subtitle->set_width((w - 0.08) / px);
	c->subtitle->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	c->subtitle->set_modulate(Color(0.72, 0.76, 0.85));
	return c;
}

void MenuCards::add_pedestal(MenuCard *p_card, Node3D *p_parent, const Vector3 &p_floor_pos, double p_height) {
	Node3D *ped = memnew(Node3D);
	ped->set_name("pedestal_" + p_card->id);
	ped->set_position(p_floor_pos);
	p_parent->add_child(ped);
	Ref<CylinderMesh> col;
	col.instantiate();
	col->set_top_radius(0.13);
	col->set_bottom_radius(0.17);
	col->set_height(p_height);
	add_mesh(ped, "column", col, solid_material(Color(0.09, 0.1, 0.13), 0.7, 0.25), Vector3(0, p_height / 2, 0));
	Ref<TorusMesh> ring;
	ring.instantiate();
	ring->set_inner_radius(0.13);
	ring->set_outer_radius(0.145);
	add_mesh(ped, "ring", ring, p_card->accent_mat, Vector3(0, p_height - 0.01, 0));
	add_mesh(ped, "base_ring", ring, p_card->accent_mat, Vector3(0, 0.02, 0))->set_scale(Vector3(1.2, 1, 1.2));

	PrefabPushButton *b = memnew(PrefabPushButton);
	b->set_name("button_" + p_card->id);
	b->set_size(1.9);
	b->set_color(p_card->color);
	b->set_position(Vector3(0, p_height, 0));
	ped->add_child(b);
	p_card->button = b;
}

MenuCard *MenuCards::find(const String &p_id) {
	for (auto &c : cards) {
		if (c->id == p_id) {
			return c.get();
		}
	}
	return nullptr;
}

void MenuCards::set_enabled(MenuCard *p_card, bool p_enabled) {
	if (!p_card) {
		return;
	}
	p_card->enabled = p_enabled;
	Color c = p_enabled ? p_card->color : Color(0.35, 0.37, 0.42);
	p_card->accent_mat->set_albedo(c);
	p_card->accent_mat->set_emission(c);
	p_card->accent_mat->set_emission_energy_multiplier(p_enabled ? glow : 0.3);
	p_card->title->set_modulate(p_enabled ? Color(0.95, 0.97, 1.0) : Color(0.5, 0.52, 0.58));
	if (p_card->button) {
		p_card->button->set_color(c);
	}
}

String MenuCards::process(double p_delta) {
	BehaviorHost *h = BehaviorHost::get_singleton();
	String chosen;
	for (auto &cp : cards) {
		MenuCard *c = cp.get();
		if (!c->body || !c->body->is_visible_in_tree()) {
			continue;
		}
		String hand = h && c->enabled ? h->pointing_hand(c->body, "any") : String();
		bool hovered = !hand.is_empty();
		if (hovered && !c->hovered && h) {
			h->rumble(hand, 0.15, 0.02);
		}
		c->hovered = hovered;
		if (h && hovered && chosen.is_empty()) {
			for (const char *side : { "right", "left" }) {
				if (h->input_just_pressed("trigger", side) && !h->pointing_hand(c->body, side).is_empty()) {
					chosen = c->id;
					h->rumble(side, 0.5, 0.06);
					break;
				}
			}
		}
		if (c->button) {
			bool down = c->button->is_down();
			if (down && !c->button_was_down && c->enabled && chosen.is_empty()) {
				chosen = c->id;
			}
			c->button_was_down = down;
		}
		double target = hovered ? 1.0 : 0.0;
		c->hover += (target - c->hover) * std::min(1.0, p_delta * 12.0);
		Transform3D xf = c->rest;
		xf.origin += xf.basis.get_column(2).normalized() * (0.05 * c->hover);
		xf.basis.scale(Vector3(1, 1, 1) * (1.0 + 0.05 * c->hover));
		c->body->set_transform(xf);
		if (c->enabled) {
			c->accent_mat->set_emission_energy_multiplier(glow * (1.0 + 1.5 * c->hover));
			c->face_mat->set_emission_energy_multiplier(0.04 + 0.12 * c->hover);
		}
	}
	return chosen;
}

// ---------------------------------------------------------------------------
// Lobby

void Lobby::setup(const Setup &p_setup) {
	links = p_setup;
	// Fade sphere around the head for the switch between lobby and world.
	if (links.head) {
		fade = memnew(MeshInstance3D);
		fade->set_name("LobbyFade");
		Ref<SphereMesh> s;
		s.instantiate();
		s->set_radius(0.3);
		s->set_height(0.6);
		s->set_radial_segments(16);
		s->set_rings(8);
		fade->set_mesh(s);
		fade_mat.instantiate();
		fade_mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
		fade_mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
		fade_mat->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
		fade_mat->set_flag(BaseMaterial3D::FLAG_DISABLE_DEPTH_TEST, true);
		fade_mat->set_render_priority(Material::RENDER_PRIORITY_MAX);
		fade_mat->set_albedo(Color(0.01, 0.01, 0.03, 0.0));
		fade->set_material_override(fade_mat);
		fade->set_layer_mask(WorldTools::HUD_LAYER);
		fade->set_visible(false);
		links.head->add_child(fade);
	}
}

bool Lobby::can_continue() const {
	if (links.slots.has_last) {
		return links.slots.has_last();
	}
	return session_world;
}

void Lobby::show() {
	if (root || busy) {
		return;
	}
	if (!session_world && t == 0.0) {
		build(); // at startup: no fade, the lobby is simply there
		return;
	}
	busy = true;
	start_fade([this]() {
		build();
		busy = false;
	});
}

void Lobby::use_environment(bool p_lobby) {
	if (WorldEnvironment *we = Object::cast_to<WorldEnvironment>(ObjectDB::get_instance(world_env_id))) {
		if (p_lobby) {
			we->set_environment(lobby_environment);
		} else if (we->get_environment() == lobby_environment && world_environment.is_valid()) {
			we->set_environment(world_environment);
		}
	}
}

void Lobby::set_world_visible(bool p_visible) {
	if (links.objects) {
		links.objects->set_visible(p_visible);
	}
	if (p_visible) {
		for (ObjectID id : hidden_scenery) {
			if (Node3D *n = Object::cast_to<Node3D>(ObjectDB::get_instance(id))) {
				n->set_visible(true);
			}
		}
		hidden_scenery.clear();
		if (WorldEnvironment *we = Object::cast_to<WorldEnvironment>(ObjectDB::get_instance(world_env_id))) {
			if (we->get_environment() == lobby_environment) {
				we->set_environment(world_environment);
			}
		}
		world_env_id = ObjectID();
		world_environment.unref();
		if (links.slots.set_saving) {
			links.slots.set_saving(true);
		}
		return;
	}
	if (links.slots.set_saving) {
		links.slots.set_saving(false);
	}
	hidden_scenery.clear();
	for (int i = 0; i < links.root->get_child_count(); i++) {
		Node *c = links.root->get_child(i);
		if (c == root || c == links.objects) {
			continue;
		}
		if (WorldEnvironment *we = Object::cast_to<WorldEnvironment>(c)) {
			if (world_env_id.is_null()) {
				world_env_id = ObjectID(we->get_instance_id());
				world_environment = we->get_environment();
				we->set_environment(lobby_environment);
			}
			continue;
		}
		Node3D *n = Object::cast_to<Node3D>(c);
		bool scenery = n && (Object::cast_to<DirectionalLight3D>(c) || String(c->get_name()) == "floor" || c->has_meta("wordspace_scenery"));
		if (scenery && n->is_visible()) {
			n->set_visible(false);
			hidden_scenery.push_back(ObjectID(n->get_instance_id()));
		}
	}
}

void Lobby::build() {
	if (lobby_environment.is_null()) {
		// A deep blue-violet night with a warm horizon, soft fog and bloom.
		Ref<Environment> env;
		env.instantiate();
		Ref<Sky> sky;
		sky.instantiate();
		Ref<ProceduralSkyMaterial> sm;
		sm.instantiate();
		sm->set_sky_top_color(Color(0.015, 0.02, 0.07));
		sm->set_sky_horizon_color(Color(0.32, 0.14, 0.36));
		sm->set_sky_curve(0.12);
		sm->set_ground_bottom_color(Color(0.01, 0.01, 0.02));
		sm->set_ground_horizon_color(Color(0.2, 0.09, 0.26));
		sm->set_ground_curve(0.05);
		sm->set_sun_angle_max(0.0);
		sm->set_sky_energy_multiplier(0.9);
		sky->set_material(sm);
		env->set_background(Environment::BG_SKY);
		env->set_sky(sky);
		env->set_ambient_source(Environment::AMBIENT_SOURCE_COLOR);
		env->set_ambient_light_color(Color(0.32, 0.33, 0.5));
		env->set_ambient_light_energy(0.7);
		env->set_tonemapper(Environment::TONE_MAPPER_ACES);
		env->set_glow_enabled(true);
		env->set_glow_intensity(0.9);
		env->set_glow_bloom(0.05);
		env->set_glow_hdr_bleed_threshold(1.0);
		env->set_fog_enabled(true);
		env->set_fog_light_color(Color(0.16, 0.08, 0.24));
		env->set_fog_density(0.025);
		env->set_fog_sky_affect(0.25);
		lobby_environment = env;
	}
	set_world_visible(false);

	root = memnew(Node3D);
	root->set_name("Lobby");
	links.root->add_child(root);

	// Recentre on where the user stands now, facing the way they look.
	Vector3 center;
	double yaw = 0.0;
	if (links.head) {
		Transform3D h = links.head->get_global_transform();
		center = Vector3(h.origin.x, 0, h.origin.z);
		Vector3 f = -h.basis.get_column(2);
		if (Vector2(f.x, f.z).length() > 0.1) {
			yaw = std::atan2(-f.x, -f.z);
		}
	}
	root->set_position(center);
	root->set_rotation(Vector3(0, yaw, 0));

	// Platform: a dark glossy disc with glowing rings.
	Ref<CylinderMesh> disc;
	disc.instantiate();
	disc->set_top_radius(3.4);
	disc->set_bottom_radius(3.5);
	disc->set_height(0.1);
	disc->set_radial_segments(96);
	add_mesh(root, "platform", disc, solid_material(Color(0.06, 0.065, 0.09), 0.65, 0.22), Vector3(0, -0.05, 0));
	Ref<TorusMesh> edge;
	edge.instantiate();
	edge->set_inner_radius(3.36);
	edge->set_outer_radius(3.44);
	edge->set_rings(96);
	add_mesh(root, "edge_ring", edge, glow_material(Color(0.3, 0.75, 1.0), 2.2), Vector3(0, 0.0, 0));
	Ref<TorusMesh> inner;
	inner.instantiate();
	inner->set_inner_radius(0.62);
	inner->set_outer_radius(0.66);
	inner->set_rings(64);
	add_mesh(root, "inner_ring", inner, glow_material(Color(0.65, 0.4, 1.0), 1.4), Vector3(0, 0.0, 0));
	Ref<TorusMesh> mid;
	mid.instantiate();
	mid->set_inner_radius(1.9);
	mid->set_outer_radius(1.925);
	mid->set_rings(96);
	add_mesh(root, "mid_ring", mid, glow_material(Color(0.3, 0.5, 1.0), 0.8), Vector3(0, 0.0, 0));

	// Floor that pointing rays hit, so "there" works here too.
	StaticBody3D *floor_body = memnew(StaticBody3D);
	floor_body->set_name("platform_body");
	CollisionShape3D *fcs = memnew(CollisionShape3D);
	Ref<BoxShape3D> fshape;
	fshape.instantiate();
	fshape->set_size(Vector3(7, 0.1, 7));
	fcs->set_shape(fshape);
	fcs->set_position(Vector3(0, -0.05, 0));
	floor_body->add_child(fcs);
	root->add_child(floor_body);

	// Lights: a cool key from above and a violet rim from behind the cards.
	OmniLight3D *key = memnew(OmniLight3D);
	key->set_name("key_light");
	key->set_color(Color(0.7, 0.8, 1.0));
	key->set_param(Light3D::PARAM_ENERGY, 1.4);
	key->set_param(Light3D::PARAM_RANGE, 9.0);
	key->set_position(Vector3(0, 3.6, -0.6));
	root->add_child(key);
	OmniLight3D *rim = memnew(OmniLight3D);
	rim->set_name("rim_light");
	rim->set_color(Color(0.7, 0.35, 1.0));
	rim->set_param(Light3D::PARAM_ENERGY, 2.0);
	rim->set_param(Light3D::PARAM_RANGE, 6.0);
	rim->set_position(Vector3(0, 2.2, -3.6));
	root->add_child(rim);

	// Stars.
	Ref<RandomNumberGenerator> rng;
	rng.instantiate();
	rng->set_seed(20261210);
	{
		Ref<SphereMesh> star;
		star.instantiate();
		star->set_radius(0.09);
		star->set_height(0.18);
		star->set_radial_segments(6);
		star->set_rings(3);
		Ref<StandardMaterial3D> sm;
		sm.instantiate();
		sm->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
		sm->set_albedo(Color(1.6, 1.6, 1.9));
		sm->set_flag(BaseMaterial3D::FLAG_DISABLE_FOG, true);
		star->set_material(sm);
		Ref<MultiMesh> mm;
		mm.instantiate();
		mm->set_transform_format(MultiMesh::TRANSFORM_3D);
		mm->set_mesh(star);
		const int n = 420;
		mm->set_instance_count(n);
		for (int i = 0; i < n; i++) {
			double az = rng->randf_range(0, Math_TAU);
			double el = std::asin(rng->randf_range(0.06, 1.0));
			double r = rng->randf_range(55, 70);
			Vector3 p(std::cos(el) * std::sin(az) * r, std::sin(el) * r, std::cos(el) * std::cos(az) * r);
			double s = rng->randf_range(0.4, 1.3);
			mm->set_instance_transform(i, Transform3D(Basis().scaled(Vector3(s, s, s)), p));
		}
		MultiMeshInstance3D *stars = memnew(MultiMeshInstance3D);
		stars->set_name("stars");
		stars->set_multimesh(mm);
		root->add_child(stars);
	}

	// Floating shapes drifting around the platform.
	floaters.clear();
	const Color palette[] = { Color(0.3, 0.8, 1.0), Color(0.65, 0.4, 1.0), Color(1.0, 0.55, 0.3), Color(0.35, 1.0, 0.7), Color(1.0, 0.35, 0.6) };
	for (int i = 0; i < 16; i++) {
		Ref<Mesh> m;
		int kind = i % 4;
		double s = rng->randf_range(0.25, 0.6);
		if (kind == 0) {
			m = box(Vector3(s, s, s));
		} else if (kind == 1) {
			Ref<TorusMesh> tm;
			tm.instantiate();
			tm->set_inner_radius(s * 0.45);
			tm->set_outer_radius(s * 0.7);
			m = tm;
		} else if (kind == 2) {
			Ref<SphereMesh> sp;
			sp.instantiate();
			sp->set_radius(s * 0.5);
			sp->set_height(s);
			m = sp;
		} else {
			Ref<PrismMesh> pr;
			pr.instantiate();
			pr->set_size(Vector3(s, s, s));
			m = pr;
		}
		double az = rng->randf_range(0, Math_TAU);
		// Keep the space right behind the cards clear.
		if (std::abs(std::remainder(az - Math_PI, Math_TAU)) < 0.9) {
			az += 1.8;
		}
		double r = rng->randf_range(5.0, 11.0);
		Vector3 p(std::sin(az) * r, rng->randf_range(0.6, 5.5), std::cos(az) * r);
		Color c = palette[i % 5];
		Ref<StandardMaterial3D> mat = solid_material(c.darkened(0.6), 0.4, 0.3);
		mat->set_feature(BaseMaterial3D::FEATURE_EMISSION, true);
		mat->set_emission(c);
		mat->set_emission_energy_multiplier(rng->randf_range(0.5, 1.6));
		MeshInstance3D *mi = add_mesh(root, vformat("floater_%d", i), m, mat, p);
		mi->set_rotation(Vector3(rng->randf_range(0, 3), rng->randf_range(0, 3), 0));
		floaters.push_back({ mi, p, Vector3(rng->randf_range(-0.3, 0.3), rng->randf_range(-0.4, 0.4), rng->randf_range(-0.2, 0.2)), rng->randf_range(0, 6) });
	}

	// Title.
	title = add_label(root, "title", "WORDSPACE", 200, 0.0034, Vector3(0, 3.35, -4.4));
	title->set_modulate(Color(1.5, 1.75, 2.1));
	Label3D *tag = add_label(root, "tagline", "Build worlds with your voice", 64, 0.0034, Vector3(0, 2.82, -4.4));
	tag->set_modulate(Color(0.75, 0.7, 0.95));
	// Version, so "is this build up to date?" can be read off the headset (same string as ~/wordspace/VERSION).
	Label3D *ver = add_label(root, "version", String("v") + version(), 42, 0.0034, Vector3(0, 2.6, -4.4));
	ver->set_modulate(Color(0.55, 0.58, 0.7));

	// Claude Code bills ANTHROPIC_API_KEY instead of the Claude subscription when it is
	// set, and the Claude session started by the app inherits this environment. Warn about it.
	if (api_key_in_use()) {
		Label3D *warn = add_label(root, "api_key_warning",
				"Warning: ANTHROPIC_API_KEY is set. Claude will bill that API key, not your Claude subscription.",
				44, 0.0034, Vector3(0, 2.42, -4.4));
		warn->set_width(3.4 / 0.0034); // wrap at 3.4 m
		warn->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
		warn->set_modulate(Color(1.6, 1.0, 0.35));
	}

	rebuild_cards();
	if (links.status) {
		links.status(links.xr ? "Lobby. Hold B or Y and say a choice, or point and pull the trigger."
							  : "Lobby. Click a card, or hold Space and say a choice.");
	}
	UtilityFunctions::print("[lobby] shown");
}

void Lobby::rebuild_cards() {
	if (!root) {
		return;
	}
	cards.clear();
	if (cards_root) {
		root->remove_child(cards_root);
		cards_root->queue_free();
	}
	cards_root = memnew(Node3D);
	cards_root->set_name("cards");
	root->add_child(cards_root);
	if (const LobbySetting *os = open_options()) {
		if (pending_option.is_empty()) {
			build_option_cards(*os);
		} else {
			build_confirm_cards(*os);
		}
	} else if (worlds_page) {
		build_worlds_cards();
	} else if (settings_page) {
		build_settings_cards();
	} else {
		build_menu_cards();
	}
	// The big title would sit behind the Worlds page's heading: only on the main cards.
	for (const char *n : { "title", "tagline", "version", "api_key_warning" }) {
		if (Node3D *l = Object::cast_to<Node3D>(root->get_node_or_null(NodePath(n)))) {
			l->set_visible(!worlds_page && !settings_page);
		}
	}
	refresh_cards();
}

// The six choices in an arc, each card facing your eyes, with a pedestal button in front.
void Lobby::build_menu_cards() {
	struct Opt {
		const char *id;
		const char *title;
		String subtitle;
		Color color;
		const char *say;
	};
	const Opt opts[] = {
		{ "continue", "Continue", "", Color(0.25, 0.95, 0.75), "continue" },
		{ "worlds", "Worlds", "", Color(0.75, 0.45, 1.0), "worlds" },
		{ "new", "New world", "Start an empty world.\nSay \"new world called ...\" to name it.", Color(0.35, 0.65, 1.0), "new world" },
		{ "tutorial", "Tutorial", "Learn the basics in a few minutes.", Color(1.0, 0.7, 0.25), "tutorial" },
		{ "settings", "Settings", "Comfort, voice and Claude's model.", Color(0.6, 0.85, 0.95), "settings" },
		{ "exit", "Exit", "Close Wordspace.", Color(1.0, 0.35, 0.5), "exit" },
	};
	const double angles[] = { -60.0, -36.0, -12.0, 12.0, 36.0, 60.0 };
	const double card_r = 2.4, card_y = 1.5, ped_r = 1.2;
	const Vector3 eye(0, EYE_HEIGHT, 0);
	for (int i = 0; i < 6; i++) {
		double a = Math::deg_to_rad(angles[i]);
		Vector3 pos(std::sin(a) * card_r, card_y, -std::cos(a) * card_r);
		Basis basis = Basis::looking_at(pos - eye, Vector3(0, 1, 0)); // -Z away from you, so the front (+Z) faces you
		MenuCard *c = cards.add(cards_root, opts[i].id, opts[i].title, opts[i].subtitle, opts[i].color, Vector2(0.82, 0.98), Transform3D(basis, pos));
		cards.add_pedestal(c, cards_root, Vector3(std::sin(a) * ped_r, 0, -std::cos(a) * ped_r), 0.92);

		// Icon.
		Node3D *icon = memnew(Node3D);
		icon->set_name("icon");
		icon->set_position(Vector3(0, 0.17, 0.03));
		c->body->add_child(icon);
		Ref<StandardMaterial3D> im = glow_material(opts[i].color, 2.0);
		String id = opts[i].id;
		if (id == "continue") {
			Ref<PrismMesh> tri;
			tri.instantiate();
			tri->set_size(Vector3(0.2, 0.2, 0.03));
			MeshInstance3D *m = add_mesh(icon, "play", tri, im);
			m->set_rotation(Vector3(0, 0, -Math_PI / 2)); // apex to the right: a play symbol
		} else if (id == "worlds") {
			for (int k = 0; k < 4; k++) { // four tiles: a grid of saves
				add_mesh(icon, vformat("tile_%d", k), box(Vector3(0.085, 0.085, 0.03)), im, Vector3((k % 2) ? 0.055 : -0.055, (k / 2) ? -0.055 : 0.055, 0));
			}
		} else if (id == "new") {
			add_mesh(icon, "plus_h", box(Vector3(0.22, 0.05, 0.03)), im);
			add_mesh(icon, "plus_v", box(Vector3(0.05, 0.22, 0.03)), im);
		} else if (id == "tutorial") {
			Label3D *q = add_label(icon, "question", "?", 220, 0.0013, Vector3());
			q->set_modulate(Color(opts[i].color.r * 1.8, opts[i].color.g * 1.8, opts[i].color.b * 1.8));
		} else if (id == "settings") {
			// A gear: a ring with eight teeth.
			Ref<TorusMesh> gear;
			gear.instantiate();
			gear->set_inner_radius(0.045);
			gear->set_outer_radius(0.085);
			MeshInstance3D *g = add_mesh(icon, "gear", gear, im);
			g->set_rotation(Vector3(Math_PI / 2, 0, 0));
			for (int k = 0; k < 8; k++) {
				double ta = k * Math_PI / 4;
				MeshInstance3D *tooth = add_mesh(icon, vformat("tooth_%d", k), box(Vector3(0.04, 0.04, 0.03)), im, Vector3(std::cos(ta), std::sin(ta), 0) * 0.1);
				tooth->set_rotation(Vector3(0, 0, ta));
			}
		} else {
			MeshInstance3D *x1 = add_mesh(icon, "x1", box(Vector3(0.24, 0.05, 0.03)), im);
			x1->set_rotation(Vector3(0, 0, Math_PI / 4));
			MeshInstance3D *x2 = add_mesh(icon, "x2", box(Vector3(0.24, 0.05, 0.03)), im);
			x2->set_rotation(Vector3(0, 0, -Math_PI / 4));
		}
		// Voice hint under each card.
		Label3D *say = add_label(cards_root, "say_" + id, String("say \"") + opts[i].say + "\"", 40, 0.0018,
				pos + Vector3(0, -0.62, 0) + basis.get_column(2) * 0.02);
		say->set_basis(basis);
		say->set_modulate(Color(opts[i].color.r, opts[i].color.g, opts[i].color.b, 0.85));
	}
}

// Saved worlds, six to a page in two rows, with Back on the left and More on the right.
// Pointing and the trigger pick one (no pedestals: there would be too many to reach).
void Lobby::build_worlds_cards() {
	world_list = links.slots.list ? links.slots.list() : std::vector<WorldEntry>();
	if (worlds_offset >= (int)world_list.size()) {
		worlds_offset = 0;
	}
	const Vector3 eye(0, EYE_HEIGHT, 0);
	const double card_r = 2.4;
	auto place = [&](double p_deg, double p_y) {
		double a = Math::deg_to_rad(p_deg);
		Vector3 pos(std::sin(a) * card_r, p_y, -std::cos(a) * card_r);
		return Transform3D(Basis::looking_at(pos - eye, Vector3(0, 1, 0)), pos);
	};
	Label3D *heading = add_label(cards_root, "worlds_heading",
			world_list.size() > (size_t)WORLDS_PER_PAGE
					? vformat("Your worlds  (%d-%d of %d)", worlds_offset + 1, std::min<int>(worlds_offset + WORLDS_PER_PAGE, (int)world_list.size()), (int)world_list.size())
					: String("Your worlds"),
			64, 0.0024, Vector3(0, 2.3, -2.3));
	heading->set_modulate(Color(0.85, 0.8, 1.0));

	const Color palette[] = { Color(0.25, 0.95, 0.75), Color(0.35, 0.65, 1.0), Color(0.75, 0.45, 1.0), Color(1.0, 0.7, 0.25),
		Color(1.0, 0.45, 0.6), Color(0.5, 0.95, 0.35) };
	const double cols[] = { -27.0, 0.0, 27.0 };
	const double rows[] = { 1.8, 1.2 };
	for (int k = 0; k < WORLDS_PER_PAGE && worlds_offset + k < (int)world_list.size(); k++) {
		const WorldEntry &e = world_list[worlds_offset + k];
		Color col = palette[std::abs((int)e.slug.hash()) % 6];
		String title = e.name.length() > 16 ? e.name.substr(0, 15).strip_edges() + "..." : e.name;
		MenuCard *c = cards.add(cards_root, "world:" + e.slug, title, e.detail, col, Vector2(0.76, 0.52), place(cols[k % 3], rows[k / 3]));
		c->title->set_font_size(46);
		c->title->set_position(Vector3(0, -0.02, 0.02));
		c->subtitle->set_position(Vector3(0, -0.15, 0.02));
		// A small glowing planet with a ring.
		Node3D *icon = memnew(Node3D);
		icon->set_name("icon");
		icon->set_position(Vector3(0, 0.14, 0.04));
		c->body->add_child(icon);
		Ref<SphereMesh> planet;
		planet.instantiate();
		planet->set_radius(0.05);
		planet->set_height(0.1);
		add_mesh(icon, "planet", planet, glow_material(col, 1.6));
		Ref<TorusMesh> ring;
		ring.instantiate();
		ring->set_inner_radius(0.07);
		ring->set_outer_radius(0.08);
		MeshInstance3D *rm = add_mesh(icon, "ring", ring, glow_material(col, 2.2));
		rm->set_rotation(Vector3(1.2, 0, 0.3));
	}
	cards.add(cards_root, "back", "Back", "To the main menu.", Color(0.6, 0.65, 0.75), Vector2(0.5, 0.6), place(-56.0, 1.5));
	if ((int)world_list.size() > WORLDS_PER_PAGE) {
		bool wraps = worlds_offset + WORLDS_PER_PAGE >= (int)world_list.size();
		cards.add(cards_root, "more", "More", wraps ? "Back to the first page." : "The next worlds.", Color(0.6, 0.65, 0.75), Vector2(0.5, 0.6), place(56.0, 1.5));
	}
	Label3D *hint = add_label(cards_root, "worlds_hint", "Point at a world and pull the trigger, or say its name. Say \"back\" for the menu.", 40, 0.0018,
			Vector3(0, 0.78, -2.35));
	hint->set_modulate(Color(0.7, 0.72, 0.85, 0.85));
}

// The Settings page: one card per on/off option, with Back on the left.
void Lobby::build_settings_cards() {
	const Vector3 eye(0, EYE_HEIGHT, 0);
	const double card_r = 2.4;
	auto place = [&](double p_deg, double p_y) {
		double a = Math::deg_to_rad(p_deg);
		Vector3 pos(std::sin(a) * card_r, p_y, -std::cos(a) * card_r);
		return Transform3D(Basis::looking_at(pos - eye, Vector3(0, 1, 0)), pos);
	};
	Label3D *heading = add_label(cards_root, "settings_heading", "Settings", 64, 0.0024, Vector3(0, 2.3, -2.3));
	heading->set_modulate(Color(0.8, 0.92, 1.0));
	const std::vector<LobbySetting> &list = links.settings;
	const int n = (int)list.size();
	for (int k = 0; k < n; k++) {
		const LobbySetting &st = list[k];
		double deg = n == 1 ? 0.0 : -24.0 + 48.0 * k / std::max(1, n - 1);
		MenuCard *c = cards.add(cards_root, "setting:" + st.id, st.title, "", Color(0.6, 0.85, 0.95), Vector2(0.9, 0.7), place(deg, 1.5));
		c->title->set_font_size(48);
		c->title->set_position(Vector3(0, 0.18, 0.02));
		c->subtitle->set_position(Vector3(0, -0.07, 0.02)); // up to four lines
	}
	cards.add(cards_root, "back", "Back", "To the main menu.", Color(0.6, 0.65, 0.75), Vector2(0.5, 0.6), place(-56.0, 1.5));
	Label3D *hint = add_label(cards_root, "settings_hint", "Point at a setting and pull the trigger to switch it, or say e.g. \"reduced motion on\". Say \"back\" for the menu.",
			40, 0.0018, Vector3(0, 0.78, -2.35));
	hint->set_modulate(Color(0.7, 0.72, 0.85, 0.85));
}

const LobbySetting *Lobby::open_options() const {
	if (settings_page && !options_page.is_empty()) {
		for (const LobbySetting &st : links.settings) {
			if (st.id == options_page) {
				return &st;
			}
		}
	}
	return nullptr;
}

// The choices of one setting in a row, the one in use marked, with Back on the left.
void Lobby::build_option_cards(const LobbySetting &p_setting) {
	const Vector3 eye(0, EYE_HEIGHT, 0);
	const double card_r = 2.4;
	auto place = [&](double p_deg, double p_y) {
		double a = Math::deg_to_rad(p_deg);
		Vector3 pos(std::sin(a) * card_r, p_y, -std::cos(a) * card_r);
		return Transform3D(Basis::looking_at(pos - eye, Vector3(0, 1, 0)), pos);
	};
	Label3D *heading = add_label(cards_root, "options_heading", p_setting.title, 64, 0.0024, Vector3(0, 2.3, -2.3));
	heading->set_modulate(Color(0.8, 0.92, 1.0));
	const int n = (int)p_setting.options.size();
	const double step = 17.0;
	for (int k = 0; k < n; k++) {
		const LobbySetting::Option &o = p_setting.options[k];
		MenuCard *c = cards.add(cards_root, "option:" + o.id, o.title, "", Color(0.6, 0.85, 0.95), Vector2(0.64, 0.6), place((k - (n - 1) / 2.0) * step, 1.5));
		c->title->set_font_size(64);
		c->title->set_position(Vector3(0, 0.12, 0.02));
		c->subtitle->set_font_size(42);
		c->subtitle->set_position(Vector3(0, -0.09, 0.02));
	}
	cards.add(cards_root, "back", "Back", "To the settings.", Color(0.6, 0.65, 0.75), Vector2(0.5, 0.6), place(-56.0, 1.5));
	Label3D *hint = add_label(cards_root, "options_hint", p_setting.off_text, 40, 0.0018, Vector3(0, 0.78, -2.35));
	hint->set_modulate(Color(0.7, 0.72, 0.85, 0.85));
}

// "Are you sure?" before a choice that costs something, with Yes and No.
void Lobby::build_confirm_cards(const LobbySetting &p_setting) {
	const Vector3 eye(0, EYE_HEIGHT, 0);
	const double card_r = 2.4;
	auto place = [&](double p_deg, double p_y) {
		double a = Math::deg_to_rad(p_deg);
		Vector3 pos(std::sin(a) * card_r, p_y, -std::cos(a) * card_r);
		return Transform3D(Basis::looking_at(pos - eye, Vector3(0, 1, 0)), pos);
	};
	String name = pending_option;
	for (const LobbySetting::Option &o : p_setting.options) {
		if (o.id == pending_option) {
			name = o.title;
		}
	}
	Label3D *heading = add_label(cards_root, "confirm_heading", "Switch to " + name + "?", 64, 0.0024, Vector3(0, 2.4, -2.3));
	heading->set_modulate(Color(0.8, 0.92, 1.0));
	Label3D *question = add_label(cards_root, "confirm_question", pending_question, 44, 0.0022, Vector3(0, 2.08, -2.3));
	question->set_width(2.2 / 0.0022);
	question->set_autowrap_mode(TextServer::AUTOWRAP_WORD_SMART);
	MenuCard *yes = cards.add(cards_root, "yes", "Yes", "Switch to " + name + ".", Color(0.45, 1.0, 0.55), Vector2(0.76, 0.5), place(-11.0, 1.4));
	MenuCard *no = cards.add(cards_root, "no", "No", "Keep it as it is.", Color(1.0, 0.45, 0.5), Vector2(0.76, 0.5), place(11.0, 1.4));
	for (MenuCard *c : { yes, no }) {
		c->title->set_position(Vector3(0, 0.05, 0.02));
		c->subtitle->set_position(Vector3(0, -0.11, 0.02));
	}
	Label3D *hint = add_label(cards_root, "confirm_hint", "Point and pull the trigger, or say \"yes\" or \"no\".", 40, 0.0018, Vector3(0, 0.88, -2.35));
	hint->set_modulate(Color(0.7, 0.72, 0.85, 0.85));
}

void Lobby::show_options(String p_id) {
	settings_page = true;
	worlds_page = false;
	options_page = p_id;
	pending_option = "";
	rebuild_cards();
	if (links.status) {
		links.status(links.xr ? "Point at one and pull the trigger, or say its name." : "Click one, or say its name.");
	}
}

bool Lobby::pick_option(const LobbySetting &p_setting, String p_option, bool p_confirmed) {
	for (const LobbySetting::Option &o : p_setting.options) {
		if (o.id != p_option || !p_setting.pick) {
			continue;
		}
		String question = p_setting.confirm && !p_confirmed ? p_setting.confirm(p_option) : String();
		if (!question.is_empty()) {
			settings_page = true;
			worlds_page = false;
			options_page = p_setting.id;
			pending_option = p_option;
			pending_question = question;
			rebuild_cards();
			if (links.status) {
				links.status("Switch to " + o.title + "?\n" + question);
			}
			if (links.say) {
				links.say("Switch to " + o.title + "? " + question);
			}
			return true;
		}
		if (p_confirmed) {
			show_options(p_setting.id); // back to the choices, the new one marked
		}
		String msg = p_setting.pick(p_option);
		refresh_cards();
		if (links.status) {
			links.status(msg);
		}
		if (links.say) {
			links.say(msg);
		}
		return true;
	}
	return false;
}

bool Lobby::toggle_setting(const String &p_id, int p_on) {
	for (const LobbySetting &st : links.settings) {
		if (st.id == p_id && !st.options.empty()) {
			show_options(p_id);
			return true;
		}
		if (st.id == p_id && st.action) {
			st.action();
			refresh_cards();
			return true;
		}
		if (st.id != p_id || !st.get || !st.set) {
			continue;
		}
		bool on = p_on < 0 ? !st.get() : p_on == 1;
		st.set(on);
		refresh_cards();
		String msg = st.title + String(on ? " is on." : " is off.");
		if (links.status) {
			links.status(msg + "\n" + (on ? st.on_text : st.off_text));
		}
		if (links.say) {
			links.say(msg);
		}
		return true;
	}
	return false;
}

void Lobby::refresh_cards() {
	for (const LobbySetting &st : links.settings) {
		if (MenuCard *sc = cards.find("setting:" + st.id)) {
			if (st.action || !st.options.empty()) {
				String v = st.value ? st.value() : String();
				sc->title->set_text(st.title + (v.is_empty() ? String() : ": " + v));
				sc->subtitle->set_text(st.on_text);
				continue;
			}
			bool on = st.get && st.get();
			sc->title->set_text(st.title + String(on ? ": On" : ": Off"));
			sc->subtitle->set_text(on ? st.on_text : st.off_text);
		}
	}
	if (const LobbySetting *os = open_options()) {
		String now = os->current ? os->current() : String();
		for (const LobbySetting::Option &o : os->options) {
			if (MenuCard *oc = cards.find("option:" + o.id)) {
				oc->subtitle->set_text(o.detail + (o.id == now ? String("\n> in use") : String()));
				oc->title->set_modulate(o.id == now ? Color(1.0, 0.95, 0.6) : Color(0.95, 0.97, 1.0));
			}
		}
	}
	if (MenuCard *w = cards.find("worlds")) {
		size_t n = links.slots.list ? links.slots.list().size() : 0;
		w->subtitle->set_text(n == 0 ? String("No saved worlds yet.") : vformat("%d saved world%s.\nPick one to open.", (int)n, n == 1 ? "" : "s"));
		cards.set_enabled(w, n > 0);
	}
	MenuCard *c = cards.find("continue");
	if (!c) {
		return;
	}
	bool ok = can_continue();
	String sub;
	if (!ok) {
		sub = "No saved world yet.";
	} else if (links.slots.last_label) {
		sub = links.slots.last_label();
	} else {
		sub = current_world.is_empty() ? String("Back to the world you were in.") : "Back to " + current_world + ".";
	}
	c->subtitle->set_text(sub);
	cards.set_enabled(c, ok);
}

void Lobby::teardown() {
	if (!root) {
		return;
	}
	cards.clear();
	cards_root = nullptr;
	worlds_page = false;
	settings_page = false;
	options_page = "";
	pending_option = "";
	floaters.clear();
	title = nullptr;
	root->get_parent()->remove_child(root);
	root->queue_free();
	root = nullptr;
	set_world_visible(true);
	if (!links.xr && links.head) {
		Vector3 r = links.head->get_rotation();
		links.head->set_rotation(Vector3(0, r.y, 0)); // flatscreen: enter the world looking level
	}
}

void Lobby::start_fade(std::function<void()> p_mid) {
	fade_mid = std::move(p_mid);
	if (!fade) {
		std::function<void()> f = std::move(fade_mid);
		fade_mid = nullptr;
		f();
		return;
	}
	fade_dir = 1;
	fade->set_visible(true);
}

void Lobby::update_fade(double p_delta) {
	if (fade_dir == 0) {
		return;
	}
	const double speed = 1.0 / 0.3;
	fade_alpha += fade_dir * p_delta * speed;
	if (fade_dir > 0 && fade_alpha >= 1.0) {
		fade_alpha = 1.0;
		fade_dir = -1;
		if (fade_mid) {
			std::function<void()> f = std::move(fade_mid);
			fade_mid = nullptr;
			f();
		}
	} else if (fade_dir < 0 && fade_alpha <= 0.0) {
		fade_alpha = 0.0;
		fade_dir = 0;
		fade->set_visible(false);
	}
	fade_mat->set_albedo(Color(0.01, 0.01, 0.03, fade_alpha));
}

void Lobby::update_ambient(double p_delta) {
	for (Floater &f : floaters) {
		f.node->rotate_object_local(Vector3(0, 1, 0), f.spin.y * p_delta);
		f.node->rotate_object_local(Vector3(1, 0, 0), f.spin.x * p_delta);
		f.node->set_position(f.base + Vector3(0, std::sin(t * 0.6 + f.phase) * 0.25, 0));
	}
	if (title) {
		title->set_position(Vector3(0, 3.35 + std::sin(t * 0.8) * 0.03, -4.4));
	}
}

void Lobby::process(double p_delta) {
	t += p_delta;
	update_fade(p_delta);
	if (!root) {
		return;
	}
	update_ambient(p_delta);
	String chosen = cards.process(p_delta);
	if (!chosen.is_empty() && !busy) {
		std::string err;
		if (!activate(chosen, err) && links.say) {
			links.say(to_godot(err));
		}
	}
}

bool Lobby::handle_speech(const String &p_text) {
	LobbyCommand cmd = parse_lobby_speech(to_std(p_text), active());
	if (active()) {
		// "reduced motion on" / "turn off comfort mode": on any lobby page.
		std::string low = " ";
		for (const std::string &x : words_of(to_std(p_text))) {
			low += x + " ";
		}
		for (const LobbySetting &st : links.settings) {
			for (const std::string &name : st.words) {
				if (low.find(" " + name + " ") == std::string::npos) {
					continue;
				}
				auto has = [&](const char *x) { return low.find(std::string(" ") + x + " ") != std::string::npos; };
				int on = has("off") || has("disable") || has("stop") || has("no") ? 0 : has("on") || has("enable") || has("start") || has("use") ? 1 : -1;
				if (!settings_page || !options_page.is_empty()) {
					settings_page = true;
					worlds_page = false;
					options_page = "";
					pending_option = "";
					rebuild_cards();
				}
				toggle_setting(st.id, on);
				return true;
			}
		}
		if (const LobbySetting *os = open_options(); os && !pending_option.is_empty() && !busy) {
			// "Are you sure?": yes or no. Naming another choice instead asks about that one.
			std::vector<std::string> w = words_of(to_std(p_text));
			std::set<std::string> ws(w.begin(), w.end());
			auto any = [&](std::initializer_list<const char *> p_any) {
				for (const char *a : p_any) {
					if (ws.count(a)) {
						return true;
					}
				}
				return false;
			};
			String named = os->parse ? to_godot(os->parse(to_std(p_text), true)) : String();
			if (named.is_empty() && any({ "no", "nope", "nah", "cancel", "back", "keep", "stop", "dont", "never", "not" })) {
				std::string err;
				return choose(LobbyChoice::Back, "", err) || true;
			}
			if ((named.is_empty() || named == pending_option) && any({ "yes", "yeah", "yep", "yup", "sure", "ok", "okay", "confirm", "switch", "do" }) &&
					!any({ "no", "dont", "not" })) {
				pick_option(*os, pending_option, true);
				return true;
			}
		}
		// "use sonnet", "change the model"; not "new world called sonnet" or "open opus".
		if (cmd.choice != LobbyChoice::Open && cmd.name.is_empty()) {
			for (const LobbySetting &st : links.settings) {
				std::string picked = st.parse ? st.parse(to_std(p_text), open_options() == &st) : std::string();
				if (picked.empty()) {
					continue;
				}
				if (busy) {
					return true; // already on the way into a world
				}
				if (picked == "?") {
					show_options(st.id);
				} else {
					pick_option(st, to_godot(picked));
				}
				return true;
			}
		}
	}
	if (active() && settings_page) {
		std::vector<std::string> w = words_of(to_std(p_text));
		std::set<std::string> ws(w.begin(), w.end());
		if (ws.count("back") || ws.count("menu") || ws.count("cancel") || ws.count("return") || ws.count("done")) {
			cmd.choice = LobbyChoice::Back;
		}
	}
	if (active() && worlds_page) {
		// On the Worlds page: "back", "more", or just a world's name.
		std::vector<std::string> w = words_of(to_std(p_text));
		std::set<std::string> ws(w.begin(), w.end());
		if (ws.count("back") || ws.count("menu") || ws.count("cancel") || ws.count("return")) {
			cmd.choice = LobbyChoice::Back;
		} else if (ws.count("more") || ws.count("next") || ws.count("others") || ws.count("page")) {
			cmd.choice = LobbyChoice::More;
		} else if (cmd.choice == LobbyChoice::None || cmd.choice == LobbyChoice::Continue) {
			std::string ignored;
			if (links.slots.find && !links.slots.find(p_text.strip_edges().trim_suffix("."), ignored).is_empty()) {
				cmd.choice = LobbyChoice::Open;
				cmd.name = p_text.strip_edges().trim_suffix(".");
			}
		}
	}
	if (!active()) {
		if (cmd.choice != LobbyChoice::Lobby) {
			return false;
		}
	} else if (cmd.choice == LobbyChoice::None && open_options()) {
		if (!pending_option.is_empty()) {
			if (links.status) {
				links.status("\"" + p_text + "\"\nSay \"yes\" or \"no\".");
			}
			if (links.say) {
				links.say("Say yes or no.");
			}
			return true;
		}
		String help = "Say one of the names, or \"back\".";
		if (links.status) {
			links.status("\"" + p_text + "\"\n" + help);
		}
		if (links.say) {
			links.say("Say one of the names, or back.");
		}
		return true;
	} else if (cmd.choice == LobbyChoice::None) {
		if (links.status) {
			links.status("\"" + p_text + "\"\n" + (worlds_page ? String("Say a world's name, \"more\" or \"back\".")
															 : settings_page ? String("Say e.g. \"reduced motion on\", or \"back\".")
																			 : String("Say \"continue\", \"worlds\", \"new world\", \"tutorial\", \"settings\" or \"exit\".")));
		}
		if (links.say) {
			links.say(worlds_page ? "Say the name of a world, more, or back."
					: settings_page ? "Say, for example, reduced motion on, or back."
									: "Say continue, worlds, new world, tutorial, settings, or exit.");
		}
		return true;
	}
	UtilityFunctions::print(devlog::dev() ? "[lobby] heard \"" + p_text + "\": " + String(choice_name(cmd.choice)) : "[lobby] command: " + String(choice_name(cmd.choice)));
	std::string err;
	if (!choose(cmd.choice, cmd.name, err)) {
		if (links.status) {
			links.status(to_godot(err));
		}
		if (links.say) {
			links.say(to_godot(err));
		}
	}
	return true;
}

bool Lobby::choose(LobbyChoice p_choice, const String &p_name, std::string &r_error) {
	if (busy) {
		r_error = "Just a moment.";
		return false;
	}
	UtilityFunctions::print("[lobby] choice: " + String(choice_name(p_choice)) + (p_name.is_empty() ? String() : " \"" + p_name + "\""));
	switch (p_choice) {
		case LobbyChoice::Continue: {
			if (!active()) {
				return true;
			}
			if (!can_continue()) {
				r_error = "There's no saved world yet. Say new world to start one.";
				return false;
			}
			busy = true;
			start_fade([this]() {
				busy = false;
				std::string err;
				use_environment(false);
				if (links.slots.load_last && !links.slots.load_last(err)) {
					use_environment(true);
					if (links.status) links.status("Could not load the last world: " + to_godot(err));
					if (links.say) links.say("Sorry, I couldn't load your last world.");
					return; // stay in the lobby
				}
				teardown();
				session_world = true;
				current_world = links.slots.current_name ? links.slots.current_name() : String();
				if (current_world.is_empty()) {
					current_world = "your last world";
				}
				if (links.status) links.status(links.xr ? "Welcome back. Hold B or Y to talk." : "Welcome back. Hold Space to talk.");
			});
			return true;
		}
		case LobbyChoice::New:
		case LobbyChoice::Tutorial: {
			if (!active()) {
				return true;
			}
			bool tutorial = p_choice == LobbyChoice::Tutorial;
			String name = tutorial ? String("Tutorial") : p_name.strip_edges();
			busy = true;
			start_fade([this, tutorial, name]() {
				busy = false;
				std::string err;
				if (links.slots.start_new) {
					use_environment(false);
					if (!links.slots.start_new(tutorial ? String("tutorial") : name, err)) {
						use_environment(true);
						if (links.status) links.status("Could not start a new world: " + to_godot(err));
						return;
					}
				} else if (links.objects) {
					// No world save yet: just clear what is here.
					for (int i = links.objects->get_child_count() - 1; i >= 0; i--) {
						Node *n = links.objects->get_child(i);
						links.objects->remove_child(n);
						n->queue_free();
					}
				}
				teardown();
				session_world = true;
				String used = links.slots.current_name && !tutorial ? links.slots.current_name() : name;
				current_world = used.is_empty() ? String("your new world") : used;
				if (tutorial) {
					// The tutorial room is practice: never autosave it over your real last world.
					if (links.slots.set_saving) links.slots.set_saving(false);
					if (links.start_tutorial) links.start_tutorial("");
				} else {
					String hello = used.is_empty() ? String("Here's your new world.") : "Here's " + used + ".";
					if (links.say) links.say(hello + (links.xr ? " Hold B or Y and tell me what to build." : " Hold Space and tell me what to build."));
					if (links.status) links.status(links.xr ? "New world. Hold B or Y, point, and speak." : "New world. Hold Space, aim, and speak.");
				}
			});
			return true;
		}
		case LobbyChoice::Exit: {
			busy = true;
			start_fade([this]() {
				UtilityFunctions::print("[lobby] exit");
				if (links.quit) links.quit();
			});
			return true;
		}
		case LobbyChoice::Lobby: {
			if (active()) {
				return true;
			}
			if (links.stop_tutorial) {
				links.stop_tutorial();
			}
			std::string err;
			if (links.slots.save_current && current_world != "Tutorial" && !links.slots.save_current(err)) {
				UtilityFunctions::print("[lobby] could not save before going to the lobby: " + to_godot(err));
			}
			show();
			return true;
		}
		case LobbyChoice::Settings: {
			if (!active()) {
				return true;
			}
			settings_page = true;
			worlds_page = false;
			options_page = "";
			pending_option = "";
			rebuild_cards();
			if (links.status) {
				links.status(links.xr ? "Settings. Point at one and pull the trigger to switch it." : "Settings. Click one to switch it.");
			}
			return true;
		}
		case LobbyChoice::Worlds:
		case LobbyChoice::Back:
		case LobbyChoice::More: {
			if (!active()) {
				return true;
			}
			if (p_choice == LobbyChoice::Back && open_options() && !pending_option.is_empty()) {
				show_options(options_page); // "no": back to the choices, nothing changed
				return true;
			}
			if (p_choice == LobbyChoice::Back && open_options()) {
				return choose(LobbyChoice::Settings, "", r_error); // from the choices to the Settings page
			}
			settings_page = false;
			options_page = "";
			pending_option = "";
			if (p_choice == LobbyChoice::Worlds) {
				if (!links.slots.list || links.slots.list().empty()) {
					r_error = "There are no saved worlds yet. Say new world to start one.";
					return false;
				}
				worlds_page = true;
				worlds_offset = 0;
			} else if (p_choice == LobbyChoice::Back) {
				worlds_page = false;
			} else {
				if (!worlds_page) {
					worlds_page = true;
					worlds_offset = 0;
				} else {
					worlds_offset += WORLDS_PER_PAGE;
				}
			}
			rebuild_cards();
			if (links.status) {
				links.status(worlds_page ? String(links.xr ? "Your worlds. Point at one and pull the trigger, or hold B or Y and say its name."
															 : "Your worlds. Click one, or hold Space and say its name.")
										 : String("Lobby."));
			}
			return true;
		}
		case LobbyChoice::Open: {
			if (!active()) {
				return true;
			}
			std::string err;
			String slug = links.slots.find ? links.slots.find(p_name, err) : String();
			if (slug.is_empty()) {
				r_error = err.empty() ? "I couldn't find that world." : "I couldn't find a world called " + to_std(p_name) + ".";
				return false;
			}
			return open_slot(slug, p_name, r_error);
		}
		default:
			r_error = "Say continue, worlds, new world, tutorial, settings, or exit.";
			return false;
	}
}

bool Lobby::activate(const String &p_id, std::string &r_error) {
	if (p_id.begins_with("world:")) {
		String slug = p_id.substr(6);
		String name = slug;
		for (const WorldEntry &e : world_list) {
			if (e.slug == slug) name = e.name;
		}
		return open_slot(slug, name, r_error);
	}
	if (p_id.begins_with("setting:")) {
		if (!toggle_setting(p_id.substr(8), -1)) {
			r_error = "That setting is not available.";
			return false;
		}
		return true;
	}
	if (p_id.begins_with("option:")) {
		const LobbySetting *os = open_options();
		if (!os || !pick_option(*os, p_id.substr(7))) {
			r_error = "That choice is not available.";
			return false;
		}
		return true;
	}
	if (p_id == "yes" || p_id == "no") {
		const LobbySetting *os = open_options();
		if (!os || pending_option.is_empty()) {
			r_error = "There is nothing to answer.";
			return false;
		}
		return p_id == "yes" ? pick_option(*os, pending_option, true) : choose(LobbyChoice::Back, "", r_error);
	}
	LobbyChoice ch = LobbyChoice::None;
	if (p_id == "continue") ch = LobbyChoice::Continue;
	else if (p_id == "new") ch = LobbyChoice::New;
	else if (p_id == "tutorial") ch = LobbyChoice::Tutorial;
	else if (p_id == "exit") ch = LobbyChoice::Exit;
	else if (p_id == "worlds") ch = LobbyChoice::Worlds;
	else if (p_id == "back") ch = LobbyChoice::Back;
	else if (p_id == "more") ch = LobbyChoice::More;
	else if (p_id == "settings") ch = LobbyChoice::Settings;
	return choose(ch, "", r_error);
}

bool Lobby::open_slot(const String &p_slug, const String &p_name, std::string &r_error) {
	if (busy) {
		r_error = "Just a moment.";
		return false;
	}
	if (!links.slots.open) {
		r_error = "Saved worlds are not available.";
		return false;
	}
	UtilityFunctions::print("[lobby] open world " + p_slug);
	busy = true;
	start_fade([this, p_slug, p_name]() {
		busy = false;
		std::string err;
		use_environment(false);
		if (!links.slots.open(p_slug, err)) {
			use_environment(true);
			if (links.status) links.status("Could not open " + p_name + ": " + to_godot(err));
			if (links.say) links.say("Sorry, I couldn't open " + p_name + ".");
			return; // stay in the lobby
		}
		teardown();
		session_world = true;
		current_world = links.slots.current_name ? links.slots.current_name() : p_name;
		if (links.say) links.say("Here's " + current_world + ".");
		if (links.status) links.status(links.xr ? "Hold B or Y to talk." : "Hold Space to talk.");
	});
	return true;
}

// The lobby's night sky still has its own colours (a load never wrote into it).
bool Lobby::lobby_sky_intact() const {
	if (lobby_environment.is_null() || lobby_environment->get_sky().is_null()) {
		return true;
	}
	Ref<ProceduralSkyMaterial> m = lobby_environment->get_sky()->get_material();
	return m.is_valid() && m->get_sky_top_color().is_equal_approx(Color(0.015, 0.02, 0.07));
}

json Lobby::state() const {
	json cs = json::array();
	for (const auto &c : const_cast<MenuCards &>(cards).cards) {
		cs.push_back({ { "id", to_std(c->id) }, { "enabled", c->enabled }, { "hovered", c->hovered },
				{ "title", to_std(c->title ? c->title->get_text() : String()) }, { "subtitle", to_std(c->subtitle ? c->subtitle->get_text() : String()) } });
	}
	json chosen = json::object(); // e.g. {"model": "opus"}
	for (const LobbySetting &st : links.settings) {
		if (st.current) {
			chosen[to_std(st.id)] = to_std(st.current());
		}
	}
	return { { "active", active() }, { "busy", busy }, { "chosen", chosen }, { "asking", open_options() ? to_std(pending_option) : std::string() }, { "fading", fade_dir != 0 }, { "can_continue", can_continue() },
		{ "world", to_std(current_world) }, { "cards", cs }, { "page", worlds_page ? "worlds" : open_options() ? to_std(options_page) : settings_page ? "settings" : "menu" }, { "worlds_offset", worlds_offset }, { "api_key_warning", api_key_in_use() }, { "version", version() },
		{ "world_visible", links.objects ? links.objects->is_visible() : true }, { "lobby_sky_intact", lobby_sky_intact() } };
}

ToolResult Lobby::test_tool(const json &p_args) {
	std::string action = p_args.value("action", std::string("state"));
	if (action == "state") {
		return { state(), false };
	}
	if (action == "say") {
		bool used = handle_speech(to_godot(p_args.value("text", std::string())));
		return { { { "handled", used }, { "state", state() } }, false };
	}
	if (action == "parse") {
		LobbyCommand c = parse_lobby_speech(p_args.value("text", std::string()), p_args.value("in_lobby", true));
		return { { { "choice", choice_name(c.choice) }, { "name", to_std(c.name) } }, false };
	}
	if (action == "press") {
		// Presses the card's pedestal button, as a poke would.
		MenuCard *c = cards.find(to_godot(p_args.value("option", std::string())));
		if (!c) {
			return { "no such card (is the lobby shown?)", true };
		}
		if (!c->enabled) {
			return { "that card is disabled", true };
		}
		std::string err;
		bool ok = c->id == "new" ? choose(LobbyChoice::New, to_godot(p_args.value("name", std::string())), err) : activate(c->id, err);
		if (!ok) {
			return { err, true };
		}
		return { state(), false };
	}
	if (action == "look_at") {
		// Turns the flatscreen camera to a card, so a test can click it with test_input.
		MenuCard *c = cards.find(to_godot(p_args.value("option", std::string())));
		if (!c || !links.head) {
			return { "no such card", true };
		}
		Vector3 target = c->body->get_global_position();
		if (p_args.value("button", false) && c->button) {
			target = c->button->get_global_position() + Vector3(0, 0.1, 0);
		}
		links.head->look_at(target, Vector3(0, 1, 0));
		return { state(), false };
	}
	return { "action must be state, say, parse, press or look_at", true };
}

} // namespace wordspace
