#include "device_info.h"

#include "devlog.h"
#include "json_util.h"
#include "version.h"

#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/open_xr_interface.hpp>
#include <godot_cpp/classes/open_xr_render_model_extension.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/xr_positional_tracker.hpp>
#include <godot_cpp/classes/xr_server.hpp>
#include <godot_cpp/variant/typed_array.hpp>

using namespace godot;
using json = nlohmann::json;

namespace wordspace {

namespace {

// Node names under a controller model, indented by depth, with the mesh nodes marked: this is
// what code looks up by name (e.g. the B/Y button), so the exact spelling matters.
void model_tree(Node *n, int depth, json &out) {
	if (!n || out.size() >= 300) {
		return;
	}
	std::string line(depth * 2, ' ');
	line += to_std(String(n->get_name()));
	line += " (" + to_std(n->get_class()) + ")";
	out.push_back(line);
	for (int i = 0; i < n->get_child_count() && depth < 12; i++) {
		model_tree(n->get_child(i), depth + 1, out);
	}
}

json render_models() {
	json r = json::object();
	Engine *e = Engine::get_singleton();
	if (!e->has_singleton("OpenXRRenderModelExtension")) {
		r["extension"] = "missing";
		return r;
	}
	OpenXRRenderModelExtension *ext = Object::cast_to<OpenXRRenderModelExtension>(e->get_singleton("OpenXRRenderModelExtension"));
	if (!ext) {
		r["extension"] = "missing";
		return r;
	}
	r["active"] = ext->is_active();
	json models = json::array();
	if (ext->is_active()) {
		TypedArray<RID> all = ext->render_model_get_all();
		for (int64_t i = 0; i < all.size(); i++) {
			RID rid = all[i];
			json m;
			m["top_level_path"] = to_std(ext->render_model_get_top_level_path(rid));
			json sub = json::array();
			for (const String &s : ext->render_model_get_subaction_paths(rid)) {
				sub.push_back(to_std(s));
			}
			m["subaction_paths"] = sub;
			json nodes = json::array();
			uint32_t n = ext->render_model_get_animatable_node_count(rid);
			for (uint32_t k = 0; k < n && k < 100; k++) {
				nodes.push_back(to_std(ext->render_model_get_animatable_node_name(rid, k)));
			}
			m["animatable_nodes"] = nodes;
			models.push_back(m);
		}
	}
	r["models"] = models;
	return r;
}

} // namespace

json device_info(const DeviceInfoInputs &p_in) {
	json r;
	r["version"] = version();
	r["commit"] = version_commit();
	r["dev_mode"] = devlog::dev();
	r["xr_active"] = p_in.xr_active;

	OS *os = OS::get_singleton();
	json machine;
	machine["os"] = to_std(os->get_name()) + " " + to_std(os->get_distribution_name()) + " " + to_std(os->get_version());
	machine["model"] = to_std(os->get_model_name());
	machine["cpu"] = to_std(os->get_processor_name());
	machine["cpu_count"] = os->get_processor_count();
	machine["memory"] = variant_to_json(os->get_memory_info(), 1);
	machine["locale"] = to_std(os->get_locale());
	r["machine"] = machine;

	RenderingServer *rs = RenderingServer::get_singleton();
	json gpu;
	gpu["adapter"] = to_std(rs->get_video_adapter_name());
	gpu["vendor"] = to_std(rs->get_video_adapter_vendor());
	gpu["api_version"] = to_std(rs->get_video_adapter_api_version());
	gpu["renderer"] = to_std(rs->get_current_rendering_method());
	gpu["driver"] = to_std(rs->get_current_rendering_driver_name());
	json drv = json::array();
	for (const String &s : os->get_video_adapter_driver_info()) {
		drv.push_back(to_std(s));
	}
	gpu["driver_info"] = drv;
	r["gpu"] = gpu;
	r["graphics"] = p_in.graphics;

	if (p_in.viewport) {
		Vector2i size = p_in.viewport->get_visible_rect().size;
		r["viewport_size"] = { size.x, size.y };
	}
	if (DisplayServer *ds = DisplayServer::get_singleton()) {
		r["display"] = { { "name", to_std(ds->get_name()) }, { "refresh_rate", ds->screen_get_refresh_rate() } };
	}

	json xr;
	Ref<XRInterface> iface = XRServer::get_singleton()->find_interface("OpenXR");
	if (iface.is_valid() && iface->is_initialized()) {
		xr["system_info"] = variant_to_json(iface->get_system_info(), 2);
		Vector2 rt = iface->get_render_target_size();
		xr["render_target_size"] = { rt.x, rt.y };
		if (Ref<OpenXRInterface> oxr = iface; oxr.is_valid()) {
			xr["session_state"] = (int)oxr->get_session_state();
			xr["refresh_rate"] = oxr->get_display_refresh_rate();
			xr["available_refresh_rates"] = variant_to_json(oxr->get_available_display_refresh_rates(), 1);
			xr["render_target_size_multiplier"] = oxr->get_render_target_size_multiplier();
			xr["foveation_supported"] = oxr->is_foveation_supported();
			xr["foveation_level"] = oxr->get_foveation_level();
			xr["foveation_dynamic"] = oxr->get_foveation_dynamic();
			xr["vrs_min_radius"] = oxr->get_vrs_min_radius();
			xr["vrs_strength"] = oxr->get_vrs_strength();
			xr["eye_gaze_supported"] = oxr->is_eye_gaze_interaction_supported();
			xr["hand_tracking_supported"] = oxr->is_hand_tracking_supported();
			xr["hand_interaction_supported"] = oxr->is_hand_interaction_supported();
			json sets = json::array();
			Array as = oxr->get_action_sets();
			for (int64_t i = 0; i < as.size(); i++) {
				sets.push_back({ { "name", to_std(String(as[i])) }, { "active", oxr->is_action_set_active(as[i]) } });
			}
			xr["action_sets"] = sets;
		}
		json trackers = json::object();
		for (const char *name : { "head", "left_hand", "right_hand", "/user/eyes_ext" }) {
			Ref<XRPositionalTracker> t = XRServer::get_singleton()->get_tracker(name);
			if (t.is_null()) {
				continue;
			}
			Ref<XRPose> pose = t->get_pose("default");
			trackers[name] = { { "profile", to_std(t->get_tracker_profile()) },
				{ "has_pose", pose.is_valid() && pose->get_has_tracking_data() } };
		}
		xr["trackers"] = trackers;
		xr["render_models"] = render_models();
	} else {
		xr["initialized"] = false;
	}
	r["xr"] = xr;

	json models = json::array();
	for (size_t i = 0; i < p_in.controller_models.size(); i++) {
		json tree = json::array();
		model_tree(p_in.controller_models[i], 0, tree);
		models.push_back({ { "hand", i == 0 ? "left" : "right" }, { "nodes", tree } });
	}
	r["controller_model_nodes"] = models;
	return r;
}

} // namespace wordspace
