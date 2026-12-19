// Graphics quality tiers. On a PC (Forward+ renderer) the world gets global
// illumination (SDFGI), screen-space AO/indirect light/reflections, volumetric fog,
// glow, filmic tonemapping, sharp soft shadows and MSAA. On the Steam Frame build
// (Mobile renderer) it stays lean. The tier is picked automatically, can be forced
// with --graphics=max|balanced|performance, and Claude can change it by voice
// ("max graphics", "performance mode") with the set_graphics_quality tool. If the
// frame rate falls below the headset's refresh rate, max steps down by itself.
//
// Foveated rendering (headset only, every tier): the part of the view the user
// looks at is shaded at full rate and the periphery at a lower rate, which the eye
// can't tell apart. "eye" follows the eye tracker (OpenXR eye gaze interaction);
// "fixed" keeps a wider full-rate centre for headsets without eye tracking. Uses
// core Godot only: Viewport VRS_XR + OpenXRInterface vrs_min_radius/strength (a
// fragment shading rate or fragment density map attachment, whichever the GPU
// has), and XR_FB_foveation where a runtime offers it. --foveation=eye|fixed|off.
#pragma once

#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/string.hpp>

#include <nlohmann/json.hpp>

namespace wordspace {

class Graphics {
public:
	enum Level { PERFORMANCE, BALANCED, MAX };
	enum Foveation { FOVEATION_OFF, FOVEATION_FIXED, FOVEATION_EYE };

	void setup(godot::Viewport *viewport, godot::Environment *env, godot::DirectionalLight3D *sun, bool xr, const godot::String &forced, const godot::String &foveation = godot::String());
	// Returns the mode actually used ("eye" falls back to fixed without eye tracking).
	Foveation set_foveation(Foveation mode, const char *why);
	static const char *foveation_name(Foveation f);
	static bool parse_foveation(const std::string &s, Foveation &out);
	nlohmann::json foveation_status() const;
	void apply(Level level, const char *why);
	void process(double delta);

	Level level() const { return current; }
	Foveation foveation_mode() const { return foveation; }
	bool is_forward_plus() const { return forward_plus; }
	nlohmann::json status() const;

	static const char *name(Level l);
	static bool parse(const std::string &s, Level &out);

	double target_fps() const;

private:
	void apply_screen_aa();

	godot::Viewport *viewport = nullptr;
	godot::Environment *env = nullptr;
	godot::DirectionalLight3D *sun = nullptr;
	bool xr = false;
	bool forward_plus = false;
	bool user_chose = false; // never step down a level the user asked for
	Level current = BALANCED;
	Foveation foveation = FOVEATION_OFF;
	bool eye_tracking = false; // the runtime offers eye gaze interaction
	bool fog_wanted = false;
	bool fog_on = false;

	double clock = 0.0;
	double next_log = 10.0;
	double slow_for = 0.0;
	double fps_sum = 0.0;
	int fps_samples = 0;
};

} // namespace wordspace
