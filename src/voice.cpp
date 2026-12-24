// Push-to-talk voice, pointing words and ghost controllers.
//
// While you talk, the app records the poses of both hands and the head every
// frame. whisper gives each word a start time in the audio, so for every
// pointing word ("this", "there", ...) we look back to where you were pointing
// when you said it. Transcription can finish later and the positions stay exact.
#include "wordspace.h"

#include "devlog.h"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_microphone.hpp>
#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

using nlohmann::json;

namespace godot {

namespace {

const uint64_t POSE_HISTORY_USEC = 15'000'000;
const int64_t REACTION_USEC = 150'000; // people point a little before the word
const double LIVE_PASS_SECONDS = 0.5;
const float POINTING_REACH_M = 0.25f; // hand at least this far in front of the head to count as pointing
const double RELEASE_TAIL_SECONDS = 0.3; // people let go of the button as the last word ends

std::string to_std_v(const String &s) {
	CharString cs = s.utf8();
	return std::string(cs.get_data(), cs.length());
}

json vjson(const Vector3 &v) {
	return json::array({ v.x, v.y, v.z });
}

bool is_pointing_word(const std::string &raw, std::string &clean) {
	clean.clear();
	for (char c : raw) {
		if (std::isalpha((unsigned char)c)) {
			clean += (char)std::tolower((unsigned char)c);
		}
	}
	static const char *words[] = { "this", "that", "there", "here", "these", "those" };
	for (const char *w : words) {
		if (clean == w) {
			return true;
		}
	}
	return false;
}

// Words that can mean "as big as my hands show": "this wide", "the width of my
// hands", "about this big", "between my hands".
bool is_size_word(const std::string &raw) {
	std::string clean;
	for (char c : raw) {
		if (std::isalpha((unsigned char)c)) {
			clean += (char)std::tolower((unsigned char)c);
		}
	}
	static const char *words[] = { "wide", "width", "big", "size", "long", "length", "tall", "high", "height", "apart",
		"between", "hands", "across", "deep", "thick" };
	for (const char *w : words) {
		if (clean == w) {
			return true;
		}
	}
	return false;
}

// Reads a 16-bit PCM WAV file into mono floats.
bool load_wav_mono(const String &path, std::vector<float> &out, double &rate, String &error) {
	PackedByteArray bytes = FileAccess::get_file_as_bytes(path);
	const uint8_t *d = bytes.ptr();
	const int64_t n = bytes.size();
	auto u32 = [&](int64_t o) { return (uint32_t)d[o] | ((uint32_t)d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24); };
	auto u16 = [&](int64_t o) { return (uint16_t)(d[o] | (d[o + 1] << 8)); };
	if (n < 44 || memcmp(d, "RIFF", 4) != 0 || memcmp(d + 8, "WAVE", 4) != 0) {
		error = "not a WAV file: " + path;
		return false;
	}
	int channels = 0, bits = 0;
	int64_t o = 12;
	while (o + 8 <= n) {
		uint32_t size = u32(o + 4);
		if (memcmp(d + o, "fmt ", 4) == 0) {
			if (u16(o + 8) != 1) {
				error = "WAV must be PCM";
				return false;
			}
			channels = u16(o + 10);
			rate = u32(o + 12);
			bits = u16(o + 22);
		} else if (memcmp(d + o, "data", 4) == 0) {
			if (bits != 16 || channels < 1) {
				error = "WAV must be 16-bit";
				return false;
			}
			int64_t end = std::min<int64_t>(n, o + 8 + (int64_t)size);
			for (int64_t p = o + 8; p + 2 * channels <= end; p += 2 * channels) {
				float sum = 0.0f;
				for (int c = 0; c < channels; c++) {
					sum += (int16_t)u16(p + 2 * c) / 32768.0f;
				}
				out.push_back(sum / channels);
			}
			return true;
		}
		o += 8 + size + (size & 1);
	}
	error = "WAV has no data chunk";
	return false;
}

} // namespace

void Wordspace::setup_voice() {
	PackedStringArray args = OS::get_singleton()->get_cmdline_user_args();
	String hear_path;
	for (const String &a : args) {
		if (a.begins_with("--demo=")) {
			load_demo(a.substr(7));
		} else if (a.begins_with("--model=")) {
			model_path = a.substr(8);
		} else if (a.begins_with("--hear=")) {
			hear_path = a.substr(7);
		} else if (a.begins_with("--aim=")) {
			// --aim=t:x,y,z;t:x,y,z  (seconds from the start of the clip, world point to look at)
			PackedStringArray steps = a.substr(6).split(";", false);
			for (const String &step : steps) {
				PackedStringArray tp = step.split(":");
				if (tp.size() != 2) {
					continue;
				}
				PackedStringArray xyz = tp[1].split(",");
				if (xyz.size() == 3) {
					aim_script.push_back({ tp[0].to_float(), Vector3(xyz[0].to_float(), xyz[1].to_float(), xyz[2].to_float()) });
				}
			}
		}
	}

	// Model: --model=, then user://models/, then the project's models/ folder.
	if (model_path.is_empty()) {
		ProjectSettings *ps = ProjectSettings::get_singleton();
		// small.en hears far better than base.en (rug vs rock) and is still fast on a GPU.
		// On the headset (arm64, speech on the CPU) base.en keeps a pass well under a second.
		String small_user = ps->globalize_path("user://models/ggml-small.en.bin"), small_res = ps->globalize_path("res://models/ggml-small.en.bin");
		String base_user = ps->globalize_path("user://models/ggml-base.en.bin"), base_res = ps->globalize_path("res://models/ggml-base.en.bin");
		bool headset = OS::get_singleton()->has_feature("arm64");
		String candidates[] = { headset ? base_user : small_user, headset ? base_res : small_res, headset ? small_user : base_user, headset ? small_res : base_res };
		for (const String &c : candidates) {
			if (FileAccess::file_exists(c)) {
				model_path = c;
				break;
			}
		}
	}
	std::string err;
	if (model_path.is_empty() || !speech.load_model(to_std_v(model_path), err)) {
		UtilityFunctions::push_warning("[wordspace] Voice is off: no whisper model. Run tools/download_model.sh. " + String(err.c_str()));
	} else {
		UtilityFunctions::print("[wordspace] Whisper model loaded: ", model_path);
	}

	if (demo_mode) {
		return; // the demo script plays its clips; no live mic
	}
	if (!hear_path.is_empty()) {
		String e;
		if (load_wav_mono(hear_path, inject_audio, inject_rate, e)) {
			UtilityFunctions::print(vformat("[wordspace] Will play %s (%.1f s) as speech.", hear_path, inject_audio.size() / inject_rate));
		} else {
			UtilityFunctions::push_error("[wordspace] " + e);
		}
		return; // no live mic while testing with a clip
	}

	// Microphone: AudioStreamMicrophone -> muted bus with a capture effect.
	AudioServer *as = AudioServer::get_singleton();
	int bus = as->get_bus_count();
	as->add_bus(bus);
	as->set_bus_name(bus, "WordspaceMic");
	mic_capture.instantiate();
	mic_capture->set_buffer_length(2.0);
	as->add_bus_effect(bus, mic_capture);
	as->set_bus_mute(bus, true);
	mic_rate = as->get_mix_rate();

	mic_player = memnew(AudioStreamPlayer);
	Ref<AudioStreamMicrophone> mic;
	mic.instantiate();
	mic_player->set_stream(mic);
	mic_player->set_bus("WordspaceMic");
	add_child(mic_player);
	mic_player->play();
}

void Wordspace::record_pose() {
	PoseSample s;
	// A demo runs on game time, so pointing stays right when Movie Maker renders
	// faster or slower than real time.
	s.t_usec = demo_mode ? (uint64_t)(uptime * 1e6) : Time::get_singleton()->get_ticks_usec();
	s.head = camera->get_global_transform();
	s.left = left_hand->get_global_transform();
	s.right = right_hand->get_global_transform();
	poses.push_back(s);
	while (!poses.empty() && s.t_usec - poses.front().t_usec > POSE_HISTORY_USEC) {
		poses.pop_front();
	}
}

const Wordspace::PoseSample *Wordspace::pose_at(uint64_t p_t_usec) const {
	if (poses.empty()) {
		return nullptr;
	}
	auto it = std::lower_bound(poses.begin(), poses.end(), p_t_usec,
			[](const PoseSample &a, uint64_t t) { return a.t_usec < t; });
	if (it == poses.end()) {
		return &poses.back();
	}
	if (it != poses.begin()) {
		auto prev = std::prev(it);
		if (p_t_usec - prev->t_usec < it->t_usec - p_t_usec) {
			return &*prev;
		}
	}
	return &*it;
}

void Wordspace::apply_aim_script(double p_t) {
	if (aim_script.empty() || xr_active) {
		return;
	}
	const Vector3 *target = nullptr;
	for (const auto &step : aim_script) {
		if (step.first <= p_t) {
			target = &step.second;
		}
	}
	if (target) {
		if (demo_mode) {
			demo_look = *target; // update_demo turns the camera smoothly
			demo_has_look = true;
		} else {
			camera->look_at(*target, Vector3(0, 1, 0));
		}
	}
}

// --demo=script.txt runs a scripted session for recording videos (README "Recording a
// demo"). One step per line, '#' starts a comment:
//   say clip.wav [t:x,y,z;t:x,y,z]   play a clip as speech, aiming as with --aim=
//   wait 2.5                          pause before the next step
//   look x,y,z                        turn the camera towards a point
//   move x,y,z                        put the camera at a point
//   click x,y,z                       turn towards a point and pull the trigger (Enter)
//   quit                              close the app
// A step starts once everything is idle: no speech, no Claude turn, no spoken reply.
void Wordspace::load_demo(const String &p_path) {
	Ref<FileAccess> f = FileAccess::open(p_path, FileAccess::READ);
	if (f.is_null()) {
		UtilityFunctions::push_error("[demo] cannot open " + p_path);
		return;
	}
	String base = p_path.get_base_dir();
	auto vec = [](const String &s) {
		PackedStringArray xyz = s.split(",");
		return xyz.size() == 3 ? Vector3(xyz[0].to_float(), xyz[1].to_float(), xyz[2].to_float()) : Vector3();
	};
	while (!f->eof_reached()) {
		String line = f->get_line().get_slice("#", 0).strip_edges();
		if (line.is_empty()) {
			continue;
		}
		PackedStringArray parts = line.split(" ", false);
		DemoStep st;
		st.kind = parts[0];
		if (st.kind == "say" && parts.size() >= 2) {
			st.wav = parts[1].is_absolute_path() ? parts[1] : base.path_join(parts[1]);
			if (parts.size() >= 3) {
				for (const String &step : parts[2].split(";", false)) {
					PackedStringArray tp = step.split(":");
					if (tp.size() == 2) {
						st.aims.push_back({ tp[0].to_float(), vec(tp[1]) });
					}
				}
			}
		} else if (st.kind == "wait" && parts.size() >= 2) {
			st.seconds = parts[1].to_float();
		} else if ((st.kind == "look" || st.kind == "move" || st.kind == "click") && parts.size() >= 2) {
			st.point = vec(parts[1]);
		} else if (st.kind != "quit") {
			UtilityFunctions::push_warning("[demo] skipping line: " + line);
			continue;
		}
		demo_steps.push_back(st);
	}
	demo_mode = true;
	if (!xr_active) {
		// On flatscreen the crosshair is the pointer; the stand-in hands only distract in a video.
		left_hand->set_visible(false);
		right_hand->set_visible(false);
	}
	UtilityFunctions::print(vformat("[demo] %d steps from %s", (int)demo_steps.size(), p_path));
}

void Wordspace::demo_log(const String &p_text) const {
	if (demo_mode) {
		UtilityFunctions::print(vformat("[demo t=%.2f] %s", uptime, p_text));
	}
}

void Wordspace::update_demo(double p_delta) {
	if (demo_has_look && camera) {
		Transform3D cur = camera->get_global_transform();
		if (!cur.origin.is_equal_approx(demo_look)) {
			Basis want = cur.looking_at(demo_look, Vector3(0, 1, 0)).basis.orthonormalized();
			double k = 1.0 - std::exp(-10.0 * p_delta);
			camera->set_global_basis(cur.basis.orthonormalized().slerp(want, k));
		}
	}
	auto enter = [](bool p_down) {
		Ref<InputEventKey> k;
		k.instantiate();
		k->set_keycode(KEY_ENTER);
		k->set_physical_keycode(KEY_ENTER);
		k->set_pressed(p_down);
		Input::get_singleton()->parse_input_event(k);
	};
	if (demo_press_at >= 0.0 && uptime >= demo_press_at) {
		demo_press_at = -1.0;
		enter(true);
		demo_log("click");
	}
	if (demo_press_at < 0.0 && demo_release_at >= 0.0 && uptime >= demo_release_at) {
		demo_release_at = -1.0;
		enter(false);
	}
	if (demo_reply_at >= 0.0 && (voice_speaking || !voice || uptime - demo_reply_at > 8.0)) {
		demo_reply_at = -1.0; // the reply is being spoken (or never will be)
	}
	bool busy = demo_release_at >= 0.0 || demo_reply_at >= 0.0 || talking || finish_at >= 0.0 || !inject_audio.empty() ||
			speech.is_busy() || turns_pending > 0 || !queued_requests.empty() || voice_speaking;
	if (busy) {
		demo_idle_since = -1.0;
		return;
	}
	if (demo_idle_since < 0.0) {
		demo_idle_since = uptime;
	}
	if (uptime < demo_wait_until || uptime - demo_idle_since < 1.5 || uptime < 3.0) {
		return;
	}
	if (demo_steps.empty()) {
		return;
	}
	DemoStep st = demo_steps.front();
	demo_steps.pop_front();
	demo_idle_since = -1.0;
	if (st.kind == "say") {
		String e;
		inject_audio.clear();
		if (!load_wav_mono(st.wav, inject_audio, inject_rate, e)) {
			UtilityFunctions::push_error("[demo] " + e);
			return;
		}
		inject_pos = 0;
		inject_start = -1.0;
		inject_not_before = uptime + 0.2;
		aim_script = st.aims;
		demo_log("say " + st.wav.get_file());
	} else if (st.kind == "wait") {
		demo_wait_until = uptime + st.seconds;
		demo_log(vformat("wait %.1f", st.seconds));
	} else if (st.kind == "look") {
		demo_look = st.point;
		demo_has_look = true;
		demo_log("look");
	} else if (st.kind == "click") {
		demo_look = st.point;
		demo_has_look = true;
		demo_press_at = uptime + 0.8;
		demo_release_at = uptime + 1.1;
	} else if (st.kind == "move") {
		camera->set_global_position(st.point);
		demo_log("move");
	} else if (st.kind == "quit") {
		demo_log("quit");
		get_tree()->quit();
	}
}

void Wordspace::update_voice(double p_delta) {
	if (demo_mode) {
		update_demo(p_delta);
	}
	// Test clip: start 2.5 s after launch and feed it in real time, like a voice.
	if (!inject_audio.empty()) {
		if (inject_start < 0.0 && uptime > inject_not_before) {
			inject_start = uptime;
			talk_audio_rate = inject_rate;
			talk_begin();
		}
		if (inject_start >= 0.0) {
			apply_aim_script(uptime - inject_start);
			if (talking) {
				size_t until = std::min(inject_audio.size(), (size_t)((uptime - inject_start) * inject_rate));
				for (; inject_pos < until; inject_pos++) {
					talk_audio.push_back(inject_audio[inject_pos]);
				}
				if (inject_pos >= inject_audio.size()) {
					inject_audio.clear();
					talk_end();
				}
			}
		}
	}

	// Live microphone.
	if (mic_capture.is_valid()) {
		int n = mic_capture->get_frames_available();
		if ((talking || finish_at >= 0.0) && inject_audio.empty()) {
			PackedVector2Array frames = mic_capture->get_buffer(n);
			for (int i = 0; i < frames.size(); i++) {
				talk_audio.push_back(0.5f * (frames[i].x + frames[i].y));
			}
		} else if (n > 0) {
			mic_capture->clear_buffer();
		}
	}

	if (finish_at >= 0.0 && uptime >= finish_at) {
		finish_at = -1.0;
		talk_finish();
	}

	// Live passes while talking, so ghosts appear as you speak.
	if (talking && speech.is_loaded() && !speech.is_busy() && uptime - last_live_pass > LIVE_PASS_SECONDS &&
			talk_audio.size() > talk_audio_rate * 0.6) {
		last_live_pass = uptime;
		speech.submit(talk_request, wordspace::resample_to_16k(talk_audio, talk_audio_rate), false);
	}

	for (const wordspace::Transcript &t : speech.take_results()) {
		if (t.request_id == talk_request) {
			on_transcript(t);
		}
	}

	if (clear_ghosts_at >= 0.0 && uptime > clear_ghosts_at) {
		clear_ghosts();
		clear_ghosts_at = -1.0;
	}
}

void Wordspace::talk_begin() {
	if (talking) {
		return;
	}
	talking = true;
	finish_at = -1.0;
	if (voice) {
		voice->interrupt(); // stop talking over the user
	}
	{
		// Bias recognition towards the names of things in the world ("the rug", "the TV").
		std::string names;
		for (int i = 0; objects_root && i < objects_root->get_child_count() && names.size() < 300; i++) {
			String n = objects_root->get_child(i)->get_name();
			names += to_std_v(n.replace("_", " ").capitalize()) + ", ";
		}
		if (lobby.active()) {
			names = "Claude model: Opus, Sonnet, Haiku, Fable. "; // names whisper would not expect
		}
		speech.set_vocabulary(names);
	}
	talk_start_usec = demo_mode ? (uint64_t)(uptime * 1e6) : Time::get_singleton()->get_ticks_usec();
	wordspace::devlog::event("talk_begin");
	if (inject_audio.empty()) {
		talk_audio_rate = mic_rate;
	}
	talk_audio.clear();
	talk_request++;
	last_live_pass = uptime;
	clear_ghosts();
	clear_ghosts_at = -1.0;
	if (mic_capture.is_valid()) {
		mic_capture->clear_buffer();
	}
	set_status(speech.is_loaded() ? "Listening...\nEnd with \"cancel\" to drop it." : "Voice is off: no whisper model (see README)");
}

void Wordspace::talk_end() {
	if (!talking) {
		return;
	}
	talking = false;
	finish_at = uptime + RELEASE_TAIL_SECONDS;
	wordspace::devlog::event("talk_end", { { "held_s", std::round((Time::get_singleton()->get_ticks_usec() - talk_start_usec) / 1e5) / 10.0 } });
	if (!mic_capture.is_valid()) {
		// Test clip: the clip has ended, so pad with silence instead of recording.
		talk_audio.resize(talk_audio.size() + (size_t)(talk_audio_rate * RELEASE_TAIL_SECONDS), 0.0f);
	}
}

void Wordspace::talk_finish() {
	if (!speech.is_loaded()) {
		return;
	}
	if (talk_audio.size() < talk_audio_rate * 0.6) {
		wordspace::devlog::event("talk_too_short");
		set_status("Too short, hold the button while you speak");
		return;
	}
	speech.submit(talk_request, wordspace::resample_to_16k(talk_audio, talk_audio_rate), true);
	set_status("Transcribing...");
}

Wordspace::PointingRay Wordspace::cast_ray(const String &p_source, const Transform3D &p_xform) const {
	PointingRay r;
	r.source = p_source;
	r.origin = p_xform.origin;
	r.dir = (-p_xform.basis.get_column(2)).normalized();
	Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(r.origin, r.origin + r.dir * 50.0);
	Dictionary hit = const_cast<Wordspace *>(this)->get_world_3d()->get_direct_space_state()->intersect_ray(q);
	if (!hit.is_empty()) {
		r.hit = true;
		r.point = hit["position"];
		r.normal = hit["normal"];
		Node *n = Object::cast_to<Node>((Object *)hit["collider"]);
		r.object_id = world_tools.object_id_for(n); // the top-level object, even when a part was hit
	}
	return r;
}

json Wordspace::pointing_json(const PointingRay &p_ray) const {
	json hit = nullptr;
	if (p_ray.hit) {
		hit = {
			{ "point", vjson(p_ray.point) },
			{ "normal", vjson(p_ray.normal) },
			{ "object_id", to_std_v(p_ray.object_id) },
			{ "distance", (p_ray.point - p_ray.origin).length() },
		};
	}
	return { { "source", to_std_v(p_ray.source) }, { "ray", { { "origin", vjson(p_ray.origin) }, { "direction", vjson(p_ray.dir) } } }, { "hit", hit } };
}

void Wordspace::on_transcript(const wordspace::Transcript &p_t) {
	struct Found {
		int index;
		std::string word;
		double t0;
		PointingRay ray;
		bool has_alt = false;
		PointingRay alt;
		double confidence = 1.0;
		bool gesture = true; // a hand was actually held out when the word was said
	};
	std::vector<Found> found;

	for (int i = 0; i < (int)p_t.words.size(); i++) {
		std::string clean;
		if (!is_pointing_word(p_t.words[i].text, clean)) {
			continue;
		}
		int64_t t = (int64_t)talk_start_usec + (int64_t)(p_t.words[i].t0 * 1e6) - REACTION_USEC;
		const PoseSample *s = pose_at((uint64_t)std::max<int64_t>(0, t));
		if (!s) {
			continue;
		}
		Found f{ i, clean, p_t.words[i].t0 };
		if (!xr_active) {
			f.ray = cast_ray("crosshair", s->head);
		} else {
			// Which hand is pointing: the one held further out in front of the head and
			// steadiest around the word.
			Vector3 head_fwd = -s->head.basis.get_column(2);
			const PoseSample *before = pose_at((uint64_t)std::max<int64_t>(0, t - 100'000));
			const PoseSample *after = pose_at((uint64_t)(t + 100'000));
			auto score = [&](const Transform3D PoseSample::*hand) {
				double reach = (double)head_fwd.dot((s->*hand).origin - s->head.origin);
				double turn = 0.0;
				if (before && after) {
					turn = (double)(-(before->*hand).basis.get_column(2)).angle_to(-(after->*hand).basis.get_column(2)) / 0.2;
				}
				return reach - 0.05 * turn;
			};
			double l = score(&PoseSample::left), r = score(&PoseSample::right);
			bool right_points = r >= l;
			f.ray = cast_ray(right_points ? "right_hand" : "left_hand", right_points ? s->right : s->left);
			f.alt = cast_ray(right_points ? "left_hand" : "right_hand", right_points ? s->left : s->right);
			f.has_alt = true;
			f.confidence = std::clamp(0.5 + std::abs(r - l) * 2.0, 0.5, 1.0);
			// "this doesn't look like a sofa" uses "this" without pointing. Count it as
			// pointing only if the hand is held out in front of the head.
			const Transform3D &hand = right_points ? s->right : s->left;
			// Measured on the floor plane, so looking down at a hand resting by your side
			// does not count as reaching out.
			Vector3 flat_fwd = Vector3(head_fwd.x, 0, head_fwd.z).normalized();
			Vector3 offset = hand.origin - s->head.origin;
			f.gesture = flat_fwd.dot(Vector3(offset.x, 0, offset.z)) > POINTING_REACH_M;
		}
		found.push_back(f);
	}

	clear_ghosts();
	int gestures = 0;
	for (const Found &f : found) {
		if (f.gesture) {
			add_ghost(f.ray, String(f.word.c_str()));
			gestures++;
		}
	}

	String text = String::utf8(p_t.text.c_str());
	if (wordspace::devlog::dev()) {
		UtilityFunctions::print(vformat("[voice] %s pass in %.2f s: \"%s\" (%d pointing words, %d with a gesture)", p_t.is_final ? "final" : "live", p_t.seconds, text, (int)found.size(), gestures));
		json words = json::array();
		for (const Found &f : found) {
			json w = { { "word", f.word }, { "gesture", f.gesture } };
			if (f.ray.hit) {
				w["object"] = to_std_v(f.ray.object_id);
			}
			words.push_back(w);
		}
		// Every final transcript, also ones the lobby or voice menu handle; live passes only briefly.
		wordspace::devlog::event(p_t.is_final ? "heard" : "heard_live",
				{ { "text", p_t.text }, { "whisper_s", std::round(p_t.seconds * 100.0) / 100.0 }, { "pointing_words", words },
						{ "spoken_s", std::round(talk_audio.size() / std::max(1.0, (double)talk_audio_rate) * 10.0) / 10.0 } });
	}
	if (!p_t.is_final) {
		bool dropping = wordspace::cancel_in_speech(p_t.text) == wordspace::Cancel::Drop;
		set_status("\"" + text + "\"" + (dropping ? String("\nLet go to drop it.") : String()));
		return;
	}
	demo_log("heard: " + text);
	if (p_t.text.empty()) {
		set_status("I didn't catch that");
		return;
	}

	json pointing = json::array();
	for (const Found &f : found) {
		json entry = pointing_json(f.ray);
		entry["word"] = f.word;
		entry["word_index"] = f.index;
		entry["t_ms"] = (int)(f.t0 * 1000.0);
		entry["confidence"] = f.confidence;
		entry["gesture"] = f.gesture;
		if (f.has_alt) {
			entry["other_hand"] = pointing_json(f.alt);
		}
		pointing.push_back(entry);
	}
	// Both hands at each size word, so "a table the width of my hands" can use the
	// distance between them.
	json hands = json::array();
	if (xr_active) {
		for (int i = 0; i < (int)p_t.words.size(); i++) {
			if (!is_size_word(p_t.words[i].text)) {
				continue;
			}
			int64_t t = (int64_t)talk_start_usec + (int64_t)(p_t.words[i].t0 * 1e6) - REACTION_USEC;
			const PoseSample *s = pose_at((uint64_t)std::max<int64_t>(0, t));
			if (!s) {
				continue;
			}
			Vector3 l = s->left.origin, r = s->right.origin, d = r - l;
			hands.push_back({ { "word", p_t.words[i].text },
					{ "word_index", i },
					{ "left", vjson(l) },
					{ "right", vjson(r) },
					{ "distance", d.length() },
					{ "horizontal", Vector2(d.x, d.z).length() },
					{ "vertical", std::abs(d.y) },
					{ "midpoint", vjson((l + r) * 0.5) } });
		}
	}
	send_with_context(text, pointing, hands);
}

void Wordspace::clear_ghosts() {
	for (Node3D *g : ghosts) {
		if (g && g->is_inside_tree()) {
			g->queue_free();
		}
	}
	ghosts.clear();
}

void Wordspace::add_ghost(const PointingRay &p_ray, const String &p_word) {
	Node3D *ghost = memnew(Node3D);
	ghost->set_name("Ghost");
	add_child(ghost);

	Vector3 up = std::abs(p_ray.dir.y) > 0.99f ? Vector3(0, 0, 1) : Vector3(0, 1, 0);
	ghost->set_global_transform(Transform3D(Basis::looking_at(p_ray.dir, up), p_ray.origin));

	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	mat->set_albedo(Color(1.0, 0.85, 0.3, 0.55));

	// The ghost controller (in flatscreen this sits at the camera, so it is skipped).
	if (p_ray.source != "crosshair") {
		MeshInstance3D *body = memnew(MeshInstance3D);
		Ref<BoxMesh> bm;
		bm.instantiate();
		bm->set_size(Vector3(0.05, 0.03, 0.14));
		body->set_mesh(bm);
		body->set_material_override(mat);
		body->set_position(Vector3(0, 0, 0.05));
		ghost->add_child(body);
	}

	float length = p_ray.hit ? (p_ray.point - p_ray.origin).length() : 2.0f;
	MeshInstance3D *line = memnew(MeshInstance3D);
	Ref<BoxMesh> lm;
	lm.instantiate();
	lm->set_size(Vector3(0.006, 0.006, length));
	line->set_mesh(lm);
	line->set_material_override(mat);
	line->set_position(Vector3(0, 0, -length * 0.5f));
	ghost->add_child(line);

	Vector3 end = p_ray.hit ? p_ray.point : p_ray.origin + p_ray.dir * 2.0f;
	MeshInstance3D *dot = memnew(MeshInstance3D);
	Ref<SphereMesh> sm;
	sm.instantiate();
	sm->set_radius(0.03);
	sm->set_height(0.06);
	dot->set_mesh(sm);
	dot->set_material_override(mat);
	ghost->add_child(dot);
	dot->set_global_position(end);

	Label3D *label = memnew(Label3D);
	label->set_text(p_word);
	label->set_billboard_mode(BaseMaterial3D::BILLBOARD_ENABLED);
	label->set_pixel_size(0.002);
	label->set_font_size(48);
	label->set_modulate(Color(1.0, 0.9, 0.5));
	ghost->add_child(label);
	label->set_global_position(end + Vector3(0, 0.12, 0));

	ghosts.push_back(ghost);
}

} // namespace godot
