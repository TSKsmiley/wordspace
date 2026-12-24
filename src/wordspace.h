// The root node of the Wordspace app. Builds the XR rig and a starter world,
// runs the MCP server Claude uses to see and change the world, and runs the
// Claude Code process. Milestone 0: press a controller trigger (or Space on
// desktop) to ask Claude to put a cube where you are pointing.
#pragma once

#include "behavior_host.h"
#include "claude_model.h"
#include "claude_session.h"
#include "lobby.h"
#include "mcp_server.h"
#include "devlog.h"
#include "devlog_godot.h"
#include "perf_monitor.h"
#include "room_tools.h"
#include "speech.h"
#include "tts.h"
#include "voice_menu.h"
#include "locomotion.h"
#include "graphics.h"
#include "tutorial.h"
#include "world_tools.h"

#include <deque>
#include <memory>
#include <thread>
#include <vector>

#include <godot_cpp/classes/input_event.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/xr_camera3d.hpp>
#include <godot_cpp/classes/xr_controller3d.hpp>
#include <godot_cpp/classes/audio_effect_capture.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/audio_stream_generator_playback.hpp>
#include <godot_cpp/classes/xr_origin3d.hpp>

namespace godot {

class Wordspace : public Node3D {
	GDCLASS(Wordspace, Node3D)

public:
	Wordspace();
	~Wordspace() override;

	void _ready() override;
	void _process(double p_delta) override;
	void _unhandled_input(const Ref<InputEvent> &p_event) override;
	void _exit_tree() override;

	void set_mcp_port(int p_port) { mcp_port = p_port; }
	int get_mcp_port() const { return mcp_port; }
	void set_claude_path(const String &p_path) { claude_path = p_path; }
	String get_claude_path() const { return claude_path; }

	// Sends a spoken (for now typed) request to Claude, with pointing info from the given ray.
	void send_request(const String &p_text, const Vector3 &p_ray_origin, const Vector3 &p_ray_dir, const String &p_hand);
	// Adds an event to the log Claude reads with get_events (behaviors can call this).
	void log_event(const String &p_type, const Dictionary &p_data);

protected:
	static void _bind_methods();

private:
	void build_rig();
	void build_world();
	void start_mcp();
	bool start_claude();
	void restart_claude(); // e.g. on another model; what the old session was doing is lost
	String choose_claude_model(const String &p_alias); // from the lobby; saved; returns what to tell the user
	void poll_claude();
	void set_status(const String &p_text);
	// Claude's reply text: spoken aloud and shown on the left wrist.
	void show_reply(const String &p_text);
	void update_turn_status();
	void dispatch_turn(const String &p_spoken, const std::string &p_message);
	void flush_queued_requests();
	void setup_tts(const PackedStringArray &p_args);
	bool set_voice_quality(bool p_good);
	bool choose_voice(const String &p_model); // the user's chosen voice, for both qualities; saved
	void preview_voice(const String &p_model);
	void save_voice_settings();
	String voice_path(const String &p_name) const;
	bool use_voice(std::unique_ptr<wordspace::Voice> p_voice, bool p_good);
	nlohmann::json list_voices() const;
	void update_tts();
	void update_controller_models();
	nlohmann::json device_report();
	void on_controller_button(const String &p_name, const String &p_hand);
	void on_controller_button_released(const String &p_name, const String &p_hand);

	// Voice and pointing (voice.cpp)
	struct PoseSample {
		uint64_t t_usec = 0;
		Transform3D head;
		Transform3D left;
		Transform3D right;
	};
	struct PointingRay {
		String source; // "left_hand", "right_hand" or "crosshair"
		Vector3 origin;
		Vector3 dir;
		bool hit = false;
		Vector3 point;
		Vector3 normal;
		String object_id;
	};
	void send_with_context(const String &p_text, const nlohmann::json &p_pointing, const nlohmann::json &p_hands = nlohmann::json::array());
	bool handle_cancel(const String &p_text); // "..., cancel": true if the request was taken back
	void setup_voice();
	void record_pose();
	void update_voice(double p_delta);
	void talk_begin();
	void talk_end();
	void talk_finish();
	void on_transcript(const wordspace::Transcript &p_t);
	const PoseSample *pose_at(uint64_t p_t_usec) const;
	PointingRay cast_ray(const String &p_source, const Transform3D &p_xform) const;
	nlohmann::json pointing_json(const PointingRay &p_ray) const;
	void clear_ghosts();
	void add_ghost(const PointingRay &p_ray, const String &p_word);
	void apply_aim_script(double p_t);
	void load_demo(const String &p_path);
	void update_demo(double p_delta);
	void demo_log(const String &p_text) const;

	wordspace::ToolResult handle_tool(const std::string &p_name, const nlohmann::json &p_args);
	nlohmann::json tool_definitions() const;
	nlohmann::json describe_object(Node3D *p_obj) const;
	Node3D *find_object(const String &p_id) const;

	int mcp_port = 7878;
	String claude_path = "claude";
	String claude_model = "default"; // a claude_model.h alias, or a full id from --claude-model=
	bool xr_active = false;
	int next_object_id = 1;

	wordspace::SpeechRecognizer speech;
	Ref<AudioEffectCapture> mic_capture;
	AudioStreamPlayer *mic_player = nullptr;
	double mic_rate = 48000.0;
	std::deque<PoseSample> poses; // last 15 s
	bool talking = false;
	double finish_at = -1.0; // after release, keep recording briefly so the last word is not cut off
	uint64_t talk_start_usec = 0;
	std::vector<float> talk_audio; // mono, at talk_audio_rate
	double talk_audio_rate = 48000.0;
	int talk_request = 0;
	double last_live_pass = 0.0;
	std::vector<Node3D *> ghosts;
	double clear_ghosts_at = -1.0;
	String model_path;

	// Test injection: --hear=clip.wav plays a clip as if spoken; --aim= moves the crosshair.
	std::vector<float> inject_audio;
	double inject_rate = 16000.0;
	size_t inject_pos = 0;
	double inject_start = -1.0;
	std::vector<std::pair<double, Vector3>> aim_script;
	double inject_not_before = 2.5; // the clip starts once uptime passes this
	String pending_say; // --say="..." sends this once at startup (for automated tests)

	// --demo=script.txt: a scripted run for recording videos (voice.cpp, load_demo).
	struct DemoStep {
		String kind; // say, wait, look, move, click, quit
		String wav;
		std::vector<std::pair<double, Vector3>> aims;
		double seconds = 0.0;
		Vector3 point;
	};
	std::deque<DemoStep> demo_steps;
	bool demo_mode = false;
	double demo_idle_since = -1.0;
	double demo_wait_until = -1.0;
	bool demo_has_look = false;
	Vector3 demo_look; // the camera turns smoothly towards this
	double demo_press_at = -1.0; // click step: Enter (the flatscreen trigger) down, then up
	double demo_release_at = -1.0;
	double demo_reply_at = -1.0; // waiting for the spoken reply to start
	String world_res = "user://worlds/default"; // --world=NAME picks user://worlds/NAME
	double uptime = 0.0;

	XROrigin3D *origin = nullptr;
	XRCamera3D *camera = nullptr;
	XRController3D *left_hand = nullptr;
	XRController3D *right_hand = nullptr;
	Label3D *status_label = nullptr; // right wrist in VR (camera HUD on flatscreen)
	Label3D *wrist_mode = nullptr; // "EDIT" / "PLAY" under the status
	Label3D *reply_label = nullptr; // left wrist in VR (camera HUD on flatscreen)
	std::vector<Node3D *> fallback_controller_meshes; // hidden once the runtime gives real models
	std::vector<Node3D *> render_model_managers;
	bool render_model_logged = false;
	double controller_matte_timer = 0.0; // next time to re-check runtime controller materials
	bool device_logged = false;

	// Turn progress, shown while Claude works so a long turn never looks frozen.
	int turns_pending = 0; // requests sent minus results received
	double turn_started = 0.0;
	int turn_tool_calls = 0;
	String turn_last_tool;
	String turn_request;
	double next_status_refresh = 0.0;
	struct QueuedRequest {
		String spoken;
		std::string message; // with its own <context> block
	};
	std::vector<QueuedRequest> queued_requests; // said while Claude was busy

	// Spoken replies (tts.h); --mute turns them off.
	wordspace::Graphics graphics;
	String graphics_arg; // --graphics=max|balanced|performance
	String foveation_arg; // --foveation=eye|fixed|off
	std::unique_ptr<wordspace::Voice> voice;
	std::unique_ptr<wordspace::PiperVoice> preview; // voice menu samples
	AudioStreamPlayer *preview_player = nullptr;
	Ref<AudioStreamGeneratorPlayback> preview_playback;
	wordspace::VoiceMenu voice_menu;
	// Edit mode (building) vs play mode (the world owns every button); hold menu to switch.
	wordspace::Locomotion locomotion;
	double menu_hold[2] = { 0.0, 0.0 };
	bool menu_fired[2] = { false, false };
	bool lobby_after_turn = false; // go_to_lobby: leave once Claude's turn is over
	void set_play_mode(bool p_play, const String &p_why);
	void set_fly(bool p_on, const String &p_why); // no-clip flying, edit mode only
	void set_reduced_motion(bool p_on); // comfort setting, saved in settings.cfg
	void update_modes(double p_delta);
	bool voice_is_good = false;
	bool muted = false; // --mute
	String piper_program, voice_dir, good_model, perf_model;
	AudioStreamPlayer *voice_player = nullptr;
	Ref<AudioStreamGeneratorPlayback> voice_playback;
	std::vector<float> voice_buf;
	bool voice_speaking = false;
	// Speaking pace (piper length scale; above 1 is slower). settings.cfg [voice] length_scale.
	double voice_pace = 1.12;
	double voice_last_audio = 0.0;
	size_t voice_samples = 0;
	Node3D *objects_root = nullptr;

	BehaviorHost behaviors; // live behaviors, error feedback, watchdog, undo (behavior_host.h)
	wordspace::McpServer mcp;
	wordspace::WorldTools world_tools;
	wordspace::PerfMonitor perf; // profile_performance (perf_monitor.h)
	// Session log (devlog.h): engine errors always, everything else in development mode.
	Ref<DevLogLogger> devlogger;
	wordspace::devlog::SystemCounters sys_counters;
	double next_perf_log = 5.0;
	double last_hitch_log = -10.0;
	bool hitch_pending = false; // a slow frame: logged with the next frame's sample, where its costs show
	wordspace::PerfMonitor::Sample hitch_frame;
	std::string xr_state = "none";
	void on_xr_signal(const String &p_name);
	void on_xr_refresh_rate(double p_rate);
	void log_perf();
	wordspace::RoomTools room; // passthrough, ruler, room modelling (room_tools.h)
	std::unique_ptr<wordspace::ClaudeSession> claude = std::make_unique<wordspace::ClaudeSession>();
	std::vector<std::thread> old_claudes; // replaced sessions shutting down off the main thread
	wordspace::Lobby lobby; // start screen: continue, new, tutorial, exit (lobby.h)
	wordspace::Tutorial tutorial; // guided first steps (tutorial.h)
	bool test_tools = false;
	void setup_lobby(const PackedStringArray &p_args);
};

} // namespace godot
