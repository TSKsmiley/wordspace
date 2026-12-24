// The lobby: the first thing you see when Wordspace starts. Six choices,
// Continue (the world played last), Worlds (every saved world, to pick one),
// New (an empty world in a new slot), Tutorial, Settings (on/off comfort and
// other options, e.g. reduced motion) and Exit, as big
// cards you point at and click, with a real push button on a pedestal in
// front of each one to poke in VR, and the same choices by voice ("continue",
// "new world called castle", "open castle", "tutorial", "exit"). Saying "lobby" or "main
// menu" in a world brings you back here.
//
// The lobby's nodes live under their own "Lobby" node, never under Objects, so
// undo, world save and Claude's scene tools never see them. While it is shown,
// the world (Objects, floor, sun) is hidden, autosave is off, and the
// WorldEnvironment shows the lobby's own night sky.
#pragma once

#include "mcp_server.h"

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>
#include <godot_cpp/classes/world_environment.hpp>

namespace godot {
class PrefabPushButton;
}

namespace wordspace {

using godot::Color;
using godot::Node3D;
using godot::String;
using godot::Transform3D;
using godot::Vector2;
using godot::Vector3;

// One saved world, for the Worlds page.
struct WorldEntry {
	String slug; // its save slot
	String name;
	String detail; // e.g. "saved 2 h ago\n12 objects"
};

// One on/off option on the Settings page (e.g. reduced motion). get/set read and save it.
struct LobbySetting {
	String id; // e.g. "reduced_motion"
	String title; // "Reduced motion"
	String on_text; // what on means, shown on the card
	String off_text;
	std::vector<std::string> words; // spoken names, e.g. {"reduced motion", "comfort mode"}
	std::function<bool()> get;
	std::function<void(bool)> set;
	// A card that opens something instead of switching on/off (e.g. the voice menu):
	// pressing it calls action, and the card shows value() ("Ryan") under its title.
	std::function<void()> action;
	std::function<String()> value;
	// A card that opens a page of choices (e.g. the Claude model), one of which is current().
	// pick(id) switches to one and returns what to tell the user.
	struct Option {
		String id;
		String title;
		String detail;
	};
	std::vector<Option> options;
	std::function<String()> current; // the id of the option in use
	std::function<String(const String &)> pick;
	// Optional: a question to answer with yes before pick(id) ("This will restart Claude.
	// Are you sure?"), or "" to go ahead without asking.
	std::function<String(const String &)> confirm;
	// Spoken text -> an option's id, "?" to show the choices, or "" if it is about something
	// else. The bool is true while this setting's choices are showing.
	std::function<std::string(const std::string &, bool)> parse;
};

// What the lobby needs from world save/load. Each hook may be left empty: the
// lobby then falls back to the world in memory (Continue shows the world you
// left this session, New clears Objects).
struct WorldSlots {
	std::function<bool()> has_last; // is there a world to continue?
	std::function<String()> last_label; // e.g. "living room, saved 2 h ago"
	std::function<bool(std::string &)> load_last; // load it (false + error on failure)
	std::function<bool(const String &, std::string &)> start_new; // fresh empty world, name may be empty
	std::function<bool(std::string &)> save_current; // save before going back to the lobby
	std::function<void(bool)> set_saving; // off while the lobby shows, so it never autosaves over the last world
	std::function<std::vector<WorldEntry>()> list; // saved worlds, the one played last first
	std::function<bool(const String &, std::string &)> open; // open the world in this slot
	std::function<String(const String &, std::string &)> find; // spoken name -> slot ("" + error if none)
	std::function<String()> current_name; // the open world's name (a new world gets "World 2" and so on)
};

// One clickable card: a panel with a coloured accent, title and subtitle,
// optionally with a push button on a pedestal in front of it. Point at it and
// pull the trigger (click on flatscreen), or poke the button.
struct MenuCard {
	String id;
	Color color;
	bool enabled = true;
	godot::StaticBody3D *body = nullptr;
	godot::MeshInstance3D *face = nullptr;
	godot::Ref<godot::StandardMaterial3D> face_mat;
	godot::Ref<godot::StandardMaterial3D> accent_mat;
	godot::Label3D *title = nullptr;
	godot::Label3D *subtitle = nullptr;
	godot::PrefabPushButton *button = nullptr;
	Transform3D rest;
	double hover = 0.0; // 0..1, eased
	bool hovered = false;
	bool button_was_down = false;
};

class MenuCards {
public:
	// A card of p_size metres at p_xform (its front faces +Z), under p_parent.
	MenuCard *add(Node3D *p_parent, const String &p_id, const String &p_title, const String &p_subtitle,
			const Color &p_color, const Vector2 &p_size, const Transform3D &p_xform);
	// A pedestal with a push button, standing at p_floor_pos, for p_card.
	void add_pedestal(MenuCard *p_card, Node3D *p_parent, const Vector3 &p_floor_pos, double p_height);
	void set_enabled(MenuCard *p_card, bool p_enabled);
	// Hover and clicks; returns the id of the card chosen this frame, or "".
	String process(double p_delta);
	void clear() { cards.clear(); }
	MenuCard *find(const String &p_id);
	std::deque<std::unique_ptr<MenuCard>> cards;
	double glow = 1.6; // frame brightness: high in the dark lobby, lower in a daylit world
};

enum class LobbyChoice {
	None,
	Continue,
	New,
	Tutorial,
	Exit,
	Lobby, // back to the lobby from a world
	Worlds, // the page of saved worlds
	Open, // one saved world, by name ("open castle")
	Back, // from the Worlds page to the main cards
	More, // next page of worlds
	Settings, // the Settings page
};

struct LobbyCommand {
	LobbyChoice choice = LobbyChoice::None;
	String name; // for New: "new world called castle" -> "castle"; for Open: "open castle" -> "castle"
};

// Reads a short spoken command. In the lobby every choice counts; in a world only
// clear requests to go back ("lobby", "main menu", "go back to the lobby").
LobbyCommand parse_lobby_speech(const std::string &p_text, bool p_in_lobby);
const char *choice_name(LobbyChoice p_choice);

// True when ANTHROPIC_API_KEY is set, so the Claude Code session the app starts would
// bill that key instead of the Claude subscription. The lobby shows a warning then.
bool api_key_in_use();

class Lobby {
public:
	struct Setup {
		Node3D *root = nullptr; // the Wordspace node
		Node3D *objects = nullptr;
		Node3D *head = nullptr;
		bool xr = false;
		std::function<void(const String &)> status;
		std::function<void(const String &)> say; // spoken aloud
		std::function<void(const String &)> start_tutorial; // after the world is ready
		std::function<void()> stop_tutorial;
		std::function<void()> quit;
		WorldSlots slots;
		std::vector<LobbySetting> settings;
	};

	void setup(const Setup &p_setup);
	void set_slots(const WorldSlots &p_slots) { links.slots = p_slots; }

	void show(); // build the lobby and hide the world (with a short fade when not at startup)
	bool active() const { return root != nullptr; }
	void process(double p_delta);
	// Spoken text, in or out of the lobby. True if it was a lobby command (so it does not go to Claude).
	bool handle_speech(const String &p_text);
	// Does what a card or command asks. Returns false (and sets r_error) if it can't.
	bool choose(LobbyChoice p_choice, const String &p_name, std::string &r_error);
	nlohmann::json state() const;
	bool lobby_sky_intact() const;
	// --test-tools: test_lobby {action: "state" | "press" | "say" | "click", option, text}
	ToolResult test_tool(const nlohmann::json &p_args);

	String world_name() const { return current_world; }
	static constexpr int WORLDS_PER_PAGE = 6;

	// Redraw card texts (e.g. after the voice changed in the voice menu).
	void refresh() {
		if (root) {
			refresh_cards();
		}
	}

private:
	void build();
	void build_menu_cards();
	void build_worlds_cards();
	void build_settings_cards();
	void build_option_cards(const LobbySetting &p_setting);
	const LobbySetting *open_options() const; // the setting whose choices are showing, or null
	void show_options(String p_id); // by value: a godot::String loses its text when assigned to itself
	void build_confirm_cards(const LobbySetting &p_setting);
	bool pick_option(const LobbySetting &p_setting, String p_option, bool p_confirmed = false);
	bool toggle_setting(const String &p_id, int p_on); // p_on: 1 on, 0 off, -1 flip
	void rebuild_cards(); // for the current page
	bool activate(const String &p_card_id, std::string &r_error); // a card was clicked or poked
	bool open_slot(const String &p_slug, const String &p_name, std::string &r_error);
	void teardown();
	void refresh_cards();
	void set_world_visible(bool p_visible);
	// Loads copy the saved sky into the live WorldEnvironment's Environment, so the world's
	// own Environment must be back in it first (or the lobby's night sky gets overwritten).
	void use_environment(bool p_lobby);
	void start_fade(std::function<void()> p_mid);
	void update_fade(double p_delta);
	void update_ambient(double p_delta);
	bool can_continue() const;

	Setup links;
	Node3D *root = nullptr; // "Lobby" while shown
	Node3D *cards_root = nullptr; // the cards of the current page, rebuilt when the page changes
	MenuCards cards;
	bool worlds_page = false; // showing the saved worlds instead of the main cards
	bool settings_page = false; // showing the Settings page
	String options_page; // on the Settings page: id of the setting whose choices are showing
	String pending_option; // on that page: the choice waiting for "are you sure?"
	String pending_question;
	int worlds_offset = 0; // first world shown
	std::vector<WorldEntry> world_list; // as last listed
	// The world's scenery (sky, sun, floor) is found afresh each time, because loading a
	// world replaces those nodes. Hidden nodes are kept by id and only restored if they still exist.
	godot::ObjectID world_env_id;
	godot::Ref<godot::Environment> world_environment; // restored when leaving
	godot::Ref<godot::Environment> lobby_environment;
	std::vector<godot::ObjectID> hidden_scenery;

	struct Floater {
		Node3D *node = nullptr;
		Vector3 base;
		Vector3 spin;
		double phase = 0.0;
	};
	std::vector<Floater> floaters;
	godot::Label3D *title = nullptr;
	double t = 0.0;

	// In-memory world, for when world save is not available.
	bool session_world = false; // a world was entered this session
	String current_world;

	// Fade to black between lobby and world (a sphere around the head).
	godot::MeshInstance3D *fade = nullptr;
	godot::Ref<godot::StandardMaterial3D> fade_mat;
	double fade_alpha = 0.0;
	int fade_dir = 0; // 1 darker, -1 lighter
	std::function<void()> fade_mid;
	bool busy = false; // a choice is in progress
};

} // namespace wordspace
