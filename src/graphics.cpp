#include "graphics.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/open_xr_interface.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/xr_interface.hpp>
#include <godot_cpp/classes/xr_server.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

using namespace godot;

namespace wordspace {

const char *Graphics::name(Level l) {
	switch (l) {
		case PERFORMANCE:
			return "performance";
		case BALANCED:
			return "balanced";
		default:
			return "max";
	}
}

bool Graphics::parse(const std::string &s, Level &out) {
	if (s == "max" || s == "high" || s == "ultra") {
		out = MAX;
	} else if (s == "balanced" || s == "medium") {
		out = BALANCED;
	} else if (s == "performance" || s == "low" || s == "fast") {
		out = PERFORMANCE;
	} else {
		return false;
	}
	return true;
}

const char *Graphics::foveation_name(Foveation f) {
	switch (f) {
		case FOVEATION_EYE:
			return "eye";
		case FOVEATION_FIXED:
			return "fixed";
		default:
			return "off";
	}
}

bool Graphics::parse_foveation(const std::string &s, Foveation &out) {
	if (s == "eye" || s == "eye_tracked" || s == "dynamic" || s == "on") {
		out = FOVEATION_EYE;
	} else if (s == "fixed") {
		out = FOVEATION_FIXED;
	} else if (s == "off" || s == "none") {
		out = FOVEATION_OFF;
	} else {
		return false;
	}
	return true;
}

static Ref<OpenXRInterface> openxr_interface() {
	return XRServer::get_singleton()->find_interface("OpenXR");
}

Graphics::Foveation Graphics::set_foveation(Foveation p_mode, const char *p_why) {
	Ref<OpenXRInterface> openxr = openxr_interface();
	if (!xr || !viewport || openxr.is_null() || !openxr->is_initialized()) {
		foveation = FOVEATION_OFF;
		return foveation;
	}
	eye_tracking = openxr->is_eye_gaze_interaction_supported();
	if (p_mode == FOVEATION_EYE && !eye_tracking) {
		p_mode = FOVEATION_FIXED;
	}
	foveation = p_mode;
	if (p_mode == FOVEATION_OFF) {
		viewport->set_vrs_mode(Viewport::VRS_DISABLED);
		apply_screen_aa();
		if (openxr->is_foveation_supported()) {
			openxr->set_foveation_level(0);
			openxr->set_foveation_dynamic(false);
		}
	} else {
		// Radius = % of the half view kept at full shading rate; strength = how fast
		// the rate drops outside it. Following the eye, a smaller sharp centre is
		// invisible (the fovea covers a few degrees); a fixed centre has to cover
		// where the eyes wander without turning the head, so it is kept wide and soft.
		const bool eye = p_mode == FOVEATION_EYE;
		openxr->set_vrs_min_radius(eye ? 25.0 : 40.0);
		openxr->set_vrs_strength(eye ? 1.0 : 0.6);
		viewport->set_vrs_mode(Viewport::VRS_XR);
		viewport->set_vrs_update_mode(Viewport::VRS_UPDATE_ALWAYS); // re-centred on the gaze every frame
		apply_screen_aa();
		if (openxr->is_foveation_supported()) {
			// XR_FB_foveation runtimes (SteamVR on the Frame) hand Godot their own density
			// map, eye-tracked through XR_META_foveation_eye_tracked. Subsampled images
			// warp the picture in the Frame's headset (godot#124520) and dynamic
			// foveation does nothing there yet (godot#124811), so both stay off.
			if (openxr->has_method("set_foveation_with_subsampled_images")) { // Godot 4.7+, newer than our godot-cpp
				openxr->call("set_foveation_with_subsampled_images", false);
			}
			openxr->set_foveation_dynamic(false);
			openxr->set_foveation_level(eye ? 3 : 2);
		}
	}
	UtilityFunctions::print(vformat("[graphics] foveation %s (%s), eye tracking %s, runtime foveation %s", foveation_name(foveation), p_why,
			eye_tracking ? "available" : "not available", openxr->is_foveation_supported() ? "yes" : "no"));
	return foveation;
}

void Graphics::apply_screen_aa() {
	// On the Frame's Turnip driver, Godot 4.8's Mobile renderer only applies a density
	// map when render subpasses are off (godot#124141), and with MSAA alone the whole
	// view drops to low resolution (godot#113778). FXAA turns subpasses off, so it is
	// on whenever foveation is.
	if (viewport) {
		viewport->set_screen_space_aa(foveation != FOVEATION_OFF ? Viewport::SCREEN_SPACE_AA_FXAA : Viewport::SCREEN_SPACE_AA_DISABLED);
	}
}

nlohmann::json Graphics::foveation_status() const {
	nlohmann::json f = { { "mode", foveation_name(foveation) }, { "eye_tracking", eye_tracking } };
	if (!xr) {
		f["note"] = "headset only";
	} else if (foveation == FOVEATION_FIXED && !eye_tracking) {
		f["note"] = "no eye tracking from the runtime, so the sharp area stays in the middle of the view";
	}
	return f;
}

void Graphics::setup(Viewport *p_viewport, Environment *p_env, DirectionalLight3D *p_sun, bool p_xr, const String &p_forced, const String &p_foveation) {
	viewport = p_viewport;
	env = p_env;
	sun = p_sun;
	xr = p_xr;
	RenderingServer *rs = RenderingServer::get_singleton();
	forward_plus = rs->get_current_rendering_method() == "forward_plus";
	UtilityFunctions::print(vformat("[graphics] renderer %s on %s", rs->get_current_rendering_method(), rs->get_video_adapter_name()));

	Level l = forward_plus ? MAX : PERFORMANCE; // a PC gets everything; the Frame stays lean
	Level forced;
	if (!p_forced.is_empty() && parse(std::string(p_forced.utf8().get_data()), forced)) {
		l = forced;
		user_chose = true;
	}
	apply(l, user_chose ? "--graphics" : "automatic");

	if (xr) {
		// Off by default. Measured on the Steam Frame (0.4.1, 2026-12-20): the app holds
		// 72 fps without it, and eye foveation cost GPU time (8.0-8.5 ms, 59-62% busy)
		// instead of saving it (3.5-6.2 ms, 27-46% busy off), because on Godot 4.8 +
		// Turnip it needs FXAA and no render subpasses (see apply_screen_aa). Opt in
		// with --foveation=eye|fixed or set_graphics_quality.
		Foveation f = FOVEATION_OFF;
		bool flag = !p_foveation.is_empty() && parse_foveation(std::string(p_foveation.utf8().get_data()), f);
		set_foveation(f, flag ? "--foveation" : "automatic");
	}
}

void Graphics::apply(Level p_level, const char *p_why) {
	current = p_level;
	const bool max = p_level == MAX && forward_plus; // SDFGI, SSR, SSIL and fog need Forward+
	const bool mid = p_level >= BALANCED;
	RenderingServer *rs = RenderingServer::get_singleton();

	if (env) {
		env->set_tonemapper(Environment::TONE_MAPPER_AGX);
		env->set_tonemap_exposure(1.0);
		env->set_glow_enabled(mid);
		env->set_glow_intensity(0.6);
		env->set_glow_bloom(0.05);

		env->set_ssao_enabled(mid && forward_plus);
		env->set_ssao_radius(1.2);
		env->set_ssao_intensity(1.6);
		env->set_ssil_enabled(max);

		env->set_sdfgi_enabled(max);
		env->set_sdfgi_use_occlusion(true);
		env->set_sdfgi_cascades(4);
		env->set_sdfgi_min_cell_size(0.1);
		env->set_sdfgi_energy(1.0);

		env->set_ssr_enabled(max);
		env->set_ssr_max_steps(48);

		fog_wanted = max;
		fog_on = max && env->get_background() == Environment::BG_SKY;
		env->set_volumetric_fog_enabled(fog_on);
		env->set_volumetric_fog_density(0.006);
		env->set_volumetric_fog_albedo(Color(0.92, 0.94, 1.0));
		env->set_volumetric_fog_anisotropy(0.6); // light shafts glow towards the sun
		env->set_volumetric_fog_length(48.0);
	}
	if (sun) {
		sun->set_shadow(true);
		sun->set_shadow_mode(mid ? DirectionalLight3D::SHADOW_PARALLEL_4_SPLITS : DirectionalLight3D::SHADOW_PARALLEL_2_SPLITS);
		sun->set_param(Light3D::PARAM_SHADOW_MAX_DISTANCE, max ? 60.0 : 30.0);
		sun->set_param(Light3D::PARAM_SHADOW_BLUR, max ? 1.5 : 1.0);
		sun->set_param(Light3D::PARAM_ENERGY, 1.1);
		sun->set_param(Light3D::PARAM_VOLUMETRIC_FOG_ENERGY, 1.4);
	}
	rs->directional_shadow_atlas_set_size(max ? 8192 : (mid ? 4096 : 2048), true);
	rs->directional_soft_shadow_filter_set_quality(max ? RenderingServer::SHADOW_QUALITY_SOFT_HIGH
													   : (mid ? RenderingServer::SHADOW_QUALITY_SOFT_LOW : RenderingServer::SHADOW_QUALITY_HARD));
	if (viewport) {
		// MSAA keeps edges clean in a headset, where shimmering is very visible.
		viewport->set_msaa_3d(max ? Viewport::MSAA_4X : Viewport::MSAA_2X);
		apply_screen_aa();
	}
	slow_for = 0.0;
	UtilityFunctions::print(vformat("[graphics] quality %s (%s)%s", name(p_level), p_why,
			(p_level == MAX && !forward_plus) ? ", but the Mobile renderer has no GI, SSR or fog" : ""));
}

double Graphics::target_fps() const {
	if (xr) {
		Ref<XRInterface> openxr = XRServer::get_singleton()->find_interface("OpenXR");
		if (openxr.is_valid()) {
			double r = openxr->call("get_display_refresh_rate");
			if (r > 1.0) {
				return r;
			}
		}
		return 90.0;
	}
	return 60.0;
}

void Graphics::process(double delta) {
	clock += delta;
	double fps = Engine::get_singleton()->get_frames_per_second();
	fps_sum += fps;
	fps_samples++;
	const double target = target_fps();
	// No fog over passthrough (the real room shows through the background).
	if (env) {
		bool want = fog_wanted && env->get_background() == Environment::BG_SKY;
		if (want != fog_on) {
			fog_on = want;
			env->set_volumetric_fog_enabled(fog_on);
		}
	}

	// Missing the headset's refresh rate is far worse than missing some polish: if
	// max can't hold it for 5 s, step down (unless the user asked for max).
	if (clock > 8.0 && current == MAX && !user_chose) {
		slow_for = fps < target * 0.92 ? slow_for + delta : 0.0;
		if (slow_for > 5.0) {
			apply(BALANCED, "max could not hold the refresh rate");
		}
	}
	if (clock >= next_log) {
		next_log = clock + 30.0;
		UtilityFunctions::print(vformat("[perf] %.0f fps average (target %.0f), quality %s", fps_sum / std::max(1, fps_samples), target, name(current)));
		fps_sum = 0.0;
		fps_samples = 0;
	}
}

nlohmann::json Graphics::status() const {
	RenderingServer *rs = RenderingServer::get_singleton();
	return {
		{ "quality", name(current) },
		{ "renderer", std::string(rs->get_current_rendering_method().utf8().get_data()) },
		{ "gpu", std::string(rs->get_video_adapter_name().utf8().get_data()) },
		{ "fps", Engine::get_singleton()->get_frames_per_second() },
		{ "target_fps", target_fps() },
		{ "foveation", foveation_status() },
		{ "features", current == MAX && forward_plus ? "SDFGI global illumination, SSAO, SSIL, SSR, volumetric fog, glow, AgX tonemap, 8k soft shadows, MSAA 4x"
													  : (current == BALANCED ? "SSAO, glow, AgX tonemap, 4k soft shadows, MSAA 2x" : "glow off, basic shadows, MSAA 2x") },
	};
}

} // namespace wordspace
