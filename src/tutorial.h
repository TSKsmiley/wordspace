// The guided tutorial: you build a living room with Claude, one skill per
// step. A panel floats beside you, says what to try (read aloud too) and
// ticks the step off when you have done it, judged from what you said, where
// you pointed, which tools Claude used and whether a switch or button in the
// world changed. Skip and Lobby buttons on the panel.
//
// Steps: push to talk (a rug), "there" (the sofa), "this ... there" (move it),
// sizes with your hands (coffee table), the wrist panels, a lamp with a switch
// that really lights it, flipping it, a TV with a power button, turning it
// on, "save that", undo.
#pragma once

#include "lobby.h"

#include <deque>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>

namespace wordspace {

class Tutorial {
public:
	struct Setup {
		Node3D *root = nullptr; // the Wordspace node; the panel goes under it, outside Objects
		Node3D *head = nullptr;
		Node3D *left_hand = nullptr; // controller aim poses: the talk-button hint goes on them (VR)
		Node3D *right_hand = nullptr;
		Node3D *objects = nullptr; // watched for switches and lights changing
		Node3D *status_panel = nullptr; // right wrist (VR) / bottom of the view (flatscreen)
		Node3D *reply_panel = nullptr; // left wrist / top of the view
		bool xr = false;
		std::function<void(const String &)> say;
		std::function<bool()> speaking; // any voice audio playing right now (Claude's replies too)
		std::function<void()> hush; // stop talking now
		bool narrate = true; // read the steps aloud (the Voice button on the panel)
		std::function<void(bool)> save_narrate;
		std::function<void()> to_lobby;
	};

	enum class Check {
		Reply, // the user talked to Claude and Claude answered
		AnyChange, // Claude changed the world
		There, // ... after "there"/"here" with pointing
		This, // ... after "this"/"that" pointing at an object
		Hands, // ... with a hand size (VR), any change on flatscreen
		Wrists, // looked at both wrist panels (VR), Next on flatscreen
		Tool, // Claude used one of the given tools ("a|b")
		Interact, // a switch, button, TV or light in the world changed state
		Finish, // last step: nothing to do
	};
	struct Step {
		const char *id;
		const char *title;
		const char *vr_text;
		const char *flat_text;
		Check check;
		const char *tool = ""; // for Check::Tool
	};
	static const std::vector<Step> &steps();

	void setup(const Setup &p_setup);
	void start(int p_step = 0);
	void stop();
	bool active() const { return panel != nullptr; }
	void process(double p_delta);

	// Hooks from Wordspace.
	void on_request(const String &p_text, const nlohmann::json &p_pointing, const nlohmann::json &p_hands);
	void on_tool(const std::string &p_name); // a tool call that succeeded
	void on_turn_done(bool p_error);

	// For Claude's <context>: what the user is practising.
	nlohmann::json context() const;
	nlohmann::json state() const;
	// --test-tools: test_tutorial {action: "start"|"stop"|"state"|"request"|"tool"|"turn_done"|"skip"|"look", ...}
	ToolResult test_tool(const nlohmann::json &p_args);

	void skip(); // go to the next step without doing this one
	void set_narrate(bool p_on);
	bool narrating() const { return links.narrate; }

private:
	void build_panel();
	void show_step(bool p_speak);
	void complete();
	void place_panel(bool p_snap);
	bool check_turn() const;
	void speak_step();
	void update_speech();
	bool voice_busy() const;
	void update_voice_button();
	void build_talk_hints();
	void update_talk_hints(double p_delta);
	String step_text(const Step &p_s) const;

	Setup links;
	Node3D *panel = nullptr;
	godot::Label3D *counter = nullptr;
	godot::Label3D *title = nullptr;
	godot::Label3D *body = nullptr;
	godot::Ref<godot::StandardMaterial3D> accent_mat;
	std::vector<godot::Ref<godot::StandardMaterial3D>> dots;
	MenuCards buttons;
	// A blue ring over the talk button and a label on a springy line, per controller.
	struct TalkHint {
		Node3D *root = nullptr; // on the controller, at the button
		Node3D *hand = nullptr;
		godot::MeshInstance3D *dot = nullptr; // where the button should be, until the real one is found
		godot::MeshInstance3D *button = nullptr; // the controller model's own B/Y part, glowing
		uint64_t button_id = 0;
		double next_search = 0.0;
		godot::MeshInstance3D *line = nullptr;
		Node3D *badge = nullptr; // top level: moved by the spring
		Vector3 pos, vel;
		bool settled = false;
		bool left = false;
		bool absent = false; // the controller model has loaded and has no such button (the Steam Frame's left controller has no Y)
		bool logged = false;
		Vector3 anchor; // where the line starts: the button's centre, or the guessed spot
	};
	std::vector<TalkHint> talk_hints;
	godot::Ref<godot::StandardMaterial3D> hint_mat;
	godot::Ref<godot::StandardMaterial3D> glow_mat;
	godot::Ref<godot::StandardMaterial3D> button_glow;
	bool logged_model_parts = false;
	godot::MeshInstance3D *find_button(Node3D *p_hand, bool p_left, bool &r_model_loaded);
	bool force_talk_hint = false; // test tool: show the hint on flatscreen too
	bool requested = false; // the user said something this turn
	int step = 0;
	bool done_flash = false; // step completed, moving on shortly
	double next_at = -1.0;
	double done_at = 0.0;
	double t = 0.0;

	// Narration, one sentence at a time with a pause between them, so a first-time
	// user can follow. Nothing new is said while Claude (or the panel) is talking.
	std::deque<String> speech;
	bool awaiting_audio = false; // said something, piper hasn't started playing it yet
	double said_at = -100.0;
	double last_voice = -100.0;

	// What happened in the current turn.
	struct Turn {
		std::set<std::string> words; // pointing words said with a gesture (or with the crosshair)
		bool pointed_at_object = false;
		bool hands = false;
		std::set<std::string> tools;
		bool changed = false;
	};
	Turn turn;
	bool step_pointed = false; // pointed at an object in any turn of this step (the move can come a turn later)
	bool satisfied = false; // set as soon as the step's goal is met; advances when the turn ends

	std::string interact_state() const; // on/off of every switch, button, TV and light
	std::string interact_baseline;
	double next_scan = 0.0;
	double seen_status = 0.0, seen_reply = 0.0;
	Transform3D panel_target;
	bool panel_moving = false;
};

} // namespace wordspace
