// Ground and lighting: one tool (set_environment) for the sky, sun, time of day,
// ambient light, fog and floor, including photographic skies (HDRIs) and ground
// textures from the library. The sky and sun nodes are edited in place, never
// replaced, because the graphics settings code keeps pointers to them.
#include "world_tools.h"

#include "json_util.h"

#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/panorama_sky_material.hpp>
#include <godot_cpp/classes/plane_mesh.hpp>
#include <godot_cpp/classes/procedural_sky_material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/sky.hpp>
#include <godot_cpp/classes/surface_tool.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/world_environment.hpp>

#include <algorithm>
#include <cmath>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

ToolResult fail(const std::string &m) {
	return { m, true };
}

bool get_color(const json &o, const char *key, Color &r) {
	if (!o.is_object() || !o.contains(key)) {
		return false;
	}
	Variant v;
	std::string e;
	if (!json_to_variant(o[key], Variant::COLOR, "", v, e)) {
		return false;
	}
	r = v;
	return true;
}

bool get_num(const json &o, const char *key, double &r) {
	if (!o.is_object() || !o.contains(key) || !o[key].is_number()) {
		return false;
	}
	r = o[key].get<double>();
	return true;
}

Color mix(const Color &a, const Color &b, double t) {
	return a.lerp(b, (float)std::clamp(t, 0.0, 1.0));
}

// Properties the graphics tier owns (quality settings per device); saved worlds don't carry them.
bool graphics_owned(const String &p) {
	static const char *prefixes[] = { "sdfgi_", "ssao_", "ssil_", "ssr_", "glow_", "volumetric_fog_", "tonemap_", "shadow_", "directional_shadow_" };
	for (const char *x : prefixes) {
		if (p.begins_with(x)) {
			return true;
		}
	}
	return false;
}

void copy_props(Object *p_from, Object *p_to) {
	TypedArray<Dictionary> plist = p_from->get_property_list();
	for (int i = 0; i < plist.size(); i++) {
		Dictionary d = plist[i];
		int usage = d["usage"];
		String name = d["name"];
		if (!(usage & PROPERTY_USAGE_STORAGE) || (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP)) ||
				name == "script" || name == "environment" || name.begins_with("resource_") || graphics_owned(name)) {
			continue;
		}
		p_to->set(name, p_from->get(name));
	}
}

} // namespace

Node *WorldTools::scenery_node(const char *p_class, const char *p_name) const {
	Node *by_class = nullptr;
	for (Node *n : scenery_nodes()) {
		if (p_name && String(n->get_name()) == p_name) {
			return n;
		}
		if (p_class && !by_class && n->is_class(p_class)) {
			by_class = n;
		}
	}
	return by_class;
}

void WorldTools::copy_scenery_into(Node *p_saved, Node *p_live) const {
	if (WorldEnvironment *saved = Object::cast_to<WorldEnvironment>(p_saved)) {
		WorldEnvironment *live = Object::cast_to<WorldEnvironment>(p_live);
		Ref<Environment> from = saved->get_environment();
		Ref<Environment> to = live ? live->get_environment() : Ref<Environment>();
		if (from.is_valid() && to.is_valid()) {
			copy_props(from.ptr(), to.ptr());
		}
		return;
	}
	copy_props(p_saved, p_live);
}

json WorldTools::describe_environment() const {
	json out = json::object();
	if (WorldEnvironment *we = Object::cast_to<WorldEnvironment>(scenery_node("WorldEnvironment", nullptr))) {
		Ref<Environment> env = we->get_environment();
		if (env.is_valid()) {
			json sky = { { "background", (int)env->get_background() == Environment::BG_COLOR ? "color" : "sky" } };
			Ref<Sky> sk = env->get_sky();
			if (sk.is_valid() && sk->get_material().is_valid()) {
				Ref<Material> m = sk->get_material();
				sky["type"] = to_std(m->get_class());
				if (ProceduralSkyMaterial *p = Object::cast_to<ProceduralSkyMaterial>(m.ptr())) {
					sky["top_color"] = variant_to_json(p->get_sky_top_color());
					sky["horizon_color"] = variant_to_json(p->get_sky_horizon_color());
				}
				if (m->has_meta("library_id")) {
					sky["library_id"] = to_std(String(m->get_meta("library_id")));
				}
				if (m->has_meta("image")) {
					sky["image"] = to_std(String(m->get_meta("image")));
				}
			}
			if (env->get_background() == Environment::BG_COLOR) {
				sky["color"] = variant_to_json(env->get_bg_color());
			}
			sky["rotation_degrees"] = std::round(Math::rad_to_deg(env->get_sky_rotation().y));
			out["sky"] = sky;
			out["ambient"] = { { "energy", variant_to_json(env->get_ambient_light_energy()) }, { "color", variant_to_json(env->get_ambient_light_color()) } };
			bool user_fog = env->has_meta("user_fog") && (bool)env->get_meta("user_fog");
			out["fog"] = { { "enabled", user_fog && env->is_fog_enabled() }, { "density", variant_to_json(user_fog ? env->get_fog_density() : 0.0) },
				{ "color", variant_to_json(env->get_fog_light_color()) } };
		}
	}
	if (DirectionalLight3D *sun = Object::cast_to<DirectionalLight3D>(scenery_node("DirectionalLight3D", "Sun"))) {
		Vector3 fwd = -sun->get_global_transform().basis.get_column(2);
		double elevation = Math::rad_to_deg(std::asin(std::clamp(-(double)fwd.y, -1.0, 1.0)));
		double yaw = Math::rad_to_deg(std::atan2(-(double)fwd.x, -(double)fwd.z));
		double azimuth = std::fmod(180.0 - yaw + 720.0, 360.0);
		out["sun"] = { { "elevation", std::round(elevation) }, { "azimuth", std::round(azimuth) }, { "color", variant_to_json(sun->get_color()) },
			{ "energy", variant_to_json(sun->get_param(Light3D::PARAM_ENERGY)) }, { "enabled", sun->is_visible() }, { "shadows", sun->has_shadow() } };
	}
	if (Node3D *floor = Object::cast_to<Node3D>(scenery_node(nullptr, "floor"))) {
		json f = { { "visible", floor->is_visible() } };
		for (int i = 0; i < floor->get_child_count(); i++) {
			if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(floor->get_child(i))) {
				if (PlaneMesh *pm = Object::cast_to<PlaneMesh>(mi->get_mesh().ptr())) {
					f["size"] = pm->get_size().x;
				}
				if (StandardMaterial3D *m = Object::cast_to<StandardMaterial3D>(mi->get_material_override().ptr())) {
					f["color"] = variant_to_json(m->get_albedo());
					if (m->has_meta("library_id")) {
						f["library_id"] = to_std(String(m->get_meta("library_id")));
					}
				}
				break;
			}
		}
		out["floor"] = f;
	} else {
		out["floor"] = { { "exists", false } };
	}
	return out;
}

ToolResult WorldTools::set_environment(const json &a) {
	WorldEnvironment *we = Object::cast_to<WorldEnvironment>(scenery_node("WorldEnvironment", nullptr));
	Ref<Environment> env = we ? we->get_environment() : Ref<Environment>();
	DirectionalLight3D *sun = Object::cast_to<DirectionalLight3D>(scenery_node("DirectionalLight3D", "Sun"));
	Node3D *floor = Object::cast_to<Node3D>(scenery_node(nullptr, "floor"));
	ProceduralSkyMaterial *psky = nullptr;
	if (env.is_valid() && env->get_sky().is_valid()) {
		psky = Object::cast_to<ProceduralSkyMaterial>(env->get_sky()->get_material().ptr());
	}
	auto set_sun_angle = [&](double elevation, double azimuth) {
		if (sun) {
			sun->set_rotation_degrees(Vector3(-elevation, 180.0 - azimuth, 0));
		}
	};

	// Time of day first, so explicit sun/sky values below win over it.
	double hour;
	if (get_num(a, "time_of_day", hour)) {
		hour = std::fmod(std::fmod(hour, 24.0) + 24.0, 24.0);
		double elevation = 70.0 * std::sin(Math_PI * (hour - 6.0) / 12.0);
		double azimuth = 90.0 + (hour - 6.0) / 12.0 * 180.0;
		double day = std::clamp((elevation + 2.0) / 14.0, 0.0, 1.0); // 0 night .. 1 full day
		double golden = 1.0 - std::clamp(elevation / 20.0, 0.0, 1.0); // warm near the horizon
		bool dusk_or_day = elevation > -4.0;
		if (sun) {
			if (dusk_or_day) {
				set_sun_angle(std::max(elevation, 2.0), azimuth);
				sun->set_color(mix(Color(1.0, 0.97, 0.92), Color(1.0, 0.6, 0.36), golden));
				// A low sun still lights things well (the ground went black at sunset with 0.05 + 0.95 day).
				sun->set_param(Light3D::PARAM_ENERGY, 0.35 + 0.65 * day);
			} else {
				// Moonlight from the other side of the sky.
				set_sun_angle(std::max(-elevation, 20.0), std::fmod(azimuth + 180.0, 360.0));
				sun->set_color(Color(0.55, 0.65, 1.0));
				sun->set_param(Light3D::PARAM_ENERGY, 0.08);
			}
		}
		if (psky) {
			Color top_day(0.22, 0.42, 0.78), hor_day(0.66, 0.74, 0.86);
			Color top_gold(0.35, 0.42, 0.68), hor_gold(0.95, 0.6, 0.38);
			Color top_night(0.01, 0.015, 0.045), hor_night(0.04, 0.05, 0.1);
			Color top = mix(top_day, top_gold, golden), hor = mix(hor_day, hor_gold, golden);
			// The horizon keeps its glow through sunset and dusk; the top darkens sooner.
			top = mix(top_night, top, std::clamp((elevation + 3.0) / 12.0, 0.0, 1.0));
			hor = mix(hor_night, hor, std::clamp((elevation + 7.0) / 9.0, 0.0, 1.0));
			psky->set_sky_top_color(top);
			psky->set_sky_horizon_color(hor);
			psky->set_ground_horizon_color(hor);
			psky->set_ground_bottom_color(mix(Color(0.02, 0.02, 0.025), Color(0.18, 0.17, 0.16), day));
		} else if (env.is_valid() && env->get_sky().is_valid()) {
			if (PanoramaSkyMaterial *pan = Object::cast_to<PanoramaSkyMaterial>(env->get_sky()->get_material().ptr())) {
				pan->set_energy_multiplier(dusk_or_day ? 0.3 + 0.7 * day : 0.1);
			}
		}
		if (env.is_valid()) {
			// Fill light keeps shadows readable at sunset: warm sky bounce near the horizon, dim blue at night.
			env->set_ambient_light_energy(dusk_or_day ? 0.6 + 0.4 * day : 0.25);
			env->set_ambient_light_color(dusk_or_day ? mix(Color(0.85, 0.88, 0.95), Color(1.0, 0.72, 0.52), golden) : Color(0.35, 0.42, 0.65));
			env->set_ambient_light_sky_contribution(dusk_or_day ? 0.6 : 0.4);
		}
	}

	if (a.contains("sun") && a["sun"].is_object()) {
		const json &o = a["sun"];
		if (!sun) {
			return fail("there is no sun in this world");
		}
		Vector3 rot = sun->get_rotation_degrees();
		double elevation = -rot.x, azimuth = 180.0 - rot.y;
		get_num(o, "elevation", elevation);
		get_num(o, "azimuth", azimuth);
		set_sun_angle(elevation, azimuth);
		Color c;
		if (get_color(o, "color", c)) sun->set_color(c);
		double energy;
		if (get_num(o, "energy", energy)) sun->set_param(Light3D::PARAM_ENERGY, std::clamp(energy, 0.0, 16.0));
		if (o.contains("shadows") && o["shadows"].is_boolean()) sun->set_shadow(o["shadows"].get<bool>());
		if (o.contains("enabled") && o["enabled"].is_boolean()) sun->set_visible(o["enabled"].get<bool>());
	}

	if (a.contains("ambient") && a["ambient"].is_object() && env.is_valid()) {
		const json &o = a["ambient"];
		Color c;
		if (get_color(o, "color", c)) {
			env->set_ambient_light_color(c);
			env->set_ambient_light_sky_contribution(0.5);
		}
		double energy;
		if (get_num(o, "energy", energy)) env->set_ambient_light_energy(std::clamp(energy, 0.0, 16.0));
		if (o.contains("ground_fill") && o["ground_fill"].is_boolean()) env->set_meta("ground_fill", o["ground_fill"].get<bool>());
	}

	if (a.contains("fog") && a["fog"].is_object() && env.is_valid()) {
		const json &o = a["fog"];
		double density;
		bool on = o.value("enabled", json(true)).is_boolean() ? o.value("enabled", true) : true;
		env->set_meta("user_fog", on); // off: the horizon haze comes back (blend_floor_into_sky)
		if (on) {
			bool was_user = env->has_meta("user_fog_density");
			env->set_fog_enabled(true);
			env->set_fog_mode(Environment::FOG_MODE_EXPONENTIAL);
			env->set_fog_aerial_perspective(0.0);
			env->set_fog_sky_affect(1.0);
			if (!get_num(o, "density", density)) {
				density = was_user ? (double)env->get_meta("user_fog_density") : 0.01;
			}
			env->set_fog_density(std::clamp(density, 0.0, 1.0));
			env->set_meta("user_fog_density", env->get_fog_density());
		}
		Color c;
		if (get_color(o, "color", c)) env->set_fog_light_color(c);
	}

	std::string library_purpose;
	json library_args;
	if (a.contains("sky") && a["sky"].is_object()) {
		const json &o = a["sky"];
		if (!env.is_valid()) {
			return fail("there is no sky in this world");
		}
		double rot;
		if (get_num(o, "rotation_degrees", rot)) env->set_sky_rotation(Vector3(0, Math::deg_to_rad(rot), 0));
		Color c;
		if (get_color(o, "color", c)) {
			env->set_background(Environment::BG_COLOR);
			env->set_bg_color(c);
		}
		bool gradient = o.contains("top_color") || o.contains("horizon_color") || o.contains("ground_color");
		if (gradient) {
			if (!psky) {
				// Back from a photographic sky to a gradient one.
				Ref<ProceduralSkyMaterial> m;
				m.instantiate();
				Ref<Sky> sk = env->get_sky();
				if (sk.is_null()) {
					sk.instantiate();
					env->set_sky(sk);
				}
				sk->set_material(m);
				psky = m.ptr();
			}
			env->set_background(Environment::BG_SKY);
			if (get_color(o, "top_color", c)) psky->set_sky_top_color(c);
			if (get_color(o, "horizon_color", c)) {
				psky->set_sky_horizon_color(c);
				psky->set_ground_horizon_color(c);
			}
			if (get_color(o, "ground_color", c)) psky->set_ground_bottom_color(c);
		}
		double energy;
		if (get_num(o, "energy", energy) && env->get_sky().is_valid() && env->get_sky()->get_material().is_valid()) {
			env->get_sky()->get_material()->set("energy_multiplier", std::clamp(energy, 0.0, 16.0));
		}
		if (o.contains("library_id")) {
			library_purpose = "sky";
			library_args = o;
		}
		if (o.contains("image") && o["image"].is_string()) {
			std::string e;
			Ref<Texture2D> tex = load_world_image(o["image"].get<std::string>(), e);
			if (tex.is_null() || !set_sky_panorama(tex, o, e)) {
				return fail("sky.image: " + e);
			}
		}
	}

	if (a.contains("floor") && a["floor"].is_object()) {
		const json &o = a["floor"];
		if (!floor) {
			return fail("there is no floor in this world (it was deleted); create one with create_node");
		}
		MeshInstance3D *mi = nullptr;
		CollisionShape3D *cs = nullptr;
		for (int i = 0; i < floor->get_child_count(); i++) {
			if (!mi) mi = Object::cast_to<MeshInstance3D>(floor->get_child(i));
			if (!cs) cs = Object::cast_to<CollisionShape3D>(floor->get_child(i));
		}
		if (o.contains("visible") && o["visible"].is_boolean()) floor->set_visible(o["visible"].get<bool>());
		if (o.contains("edge_fade") && o["edge_fade"].is_boolean()) floor->set_meta("edge_fade", o["edge_fade"].get<bool>());
		double size;
		if (get_num(o, "size", size) && mi) {
			size = std::clamp(size, 1.0, 2000.0);
			Ref<PlaneMesh> pm = mi->get_mesh();
			if (pm.is_valid()) pm->set_size(Vector2(size, size));
			Ref<StandardMaterial3D> fm = mi->get_material_override();
			if (fm.is_valid() && fm->get_texture(BaseMaterial3D::TEXTURE_ALBEDO).is_valid()) {
				double tile = fm->has_meta("tile_metres") ? (double)fm->get_meta("tile_metres") : 2.0;
				fm->set_uv1_scale(Vector3(size / tile, size / tile, 1)); // keep the texture's real size
			}
			if (cs) {
				Ref<BoxShape3D> bs = cs->get_shape();
				if (bs.is_valid()) bs->set_size(Vector3(size, 2.0, size)); // thick, so fast bodies can't tunnel through
				cs->set_position(Vector3(0, -1.0, 0));
			}
		}
		if (mi && o.contains("material")) {
			Variant m;
			std::string e;
			if (!json_to_resource(o["material"], "Material", m, e)) {
				return fail("floor.material: " + e);
			}
			mi->set_material_override(m);
		}
		if (mi) {
			Ref<StandardMaterial3D> m = mi->get_material_override();
			Color c;
			double rough;
			if (m.is_valid() && get_color(o, "color", c)) m->set_albedo(c);
			if (m.is_valid() && get_num(o, "roughness", rough)) m->set_roughness(std::clamp(rough, 0.0, 1.0));
			double tile;
			if (m.is_valid() && get_num(o, "tile_metres", tile) && m->get_texture(BaseMaterial3D::TEXTURE_ALBEDO).is_valid()) {
				Ref<PlaneMesh> pm = mi->get_mesh();
				double s = pm.is_valid() ? pm->get_size().x : 20.0;
				m->set_uv1_scale(Vector3(s / std::max(tile, 0.05), s / std::max(tile, 0.05), 1));
				m->set_meta("tile_metres", std::max(tile, 0.05));
			}
		}
		if (o.contains("library_id")) {
			if (library_purpose == "sky") {
				library_args["then_ground"] = o; // fetched after the sky, in the same call
			} else {
				library_purpose = "ground";
				library_args = o;
			}
		}
	}

	blend_floor_into_sky();
	if (!library_purpose.empty()) {
		return fetch_library(library_args, library_purpose);
	}
	log("environment_changed", json::object());
	return { describe_environment(), false };
}

bool WorldTools::set_sky_panorama(const Ref<Texture2D> &p_texture, const json &a, std::string &r_error) {
	WorldEnvironment *we = Object::cast_to<WorldEnvironment>(scenery_node("WorldEnvironment", nullptr));
	Ref<Environment> env = we ? we->get_environment() : Ref<Environment>();
	if (env.is_null()) {
		r_error = "there is no sky in this world";
		return false;
	}
	Ref<PanoramaSkyMaterial> m;
	m.instantiate();
	m->set_panorama(p_texture);
	if (a.contains("library_id")) {
		m->set_meta("library_id", to_godot(a.value("library_id", std::string())));
	}
	if (a.contains("image") && a["image"].is_string()) {
		m->set_meta("image", to_godot(a["image"].get<std::string>()));
	}
	double energy;
	if (get_num(a, "energy", energy)) {
		m->set_energy_multiplier(std::clamp(energy, 0.0, 16.0));
	}
	Ref<Sky> sk = env->get_sky();
	if (sk.is_null()) {
		sk.instantiate();
		env->set_sky(sk);
	}
	sk->set_material(m);
	env->set_background(Environment::BG_SKY);
	env->set_ambient_source(Environment::AMBIENT_SOURCE_SKY);
	env->set_reflection_source(Environment::REFLECTION_SOURCE_SKY);
	return true;
}

ToolResult WorldTools::apply_sky_hdri(const String &p_file, const json &a) {
	Ref<Image> img = Image::load_from_file(p_file);
	if (img.is_null() || img->is_empty()) {
		return fail("could not read the sky image " + to_std(p_file.get_file()));
	}
	std::string e;
	if (!set_sky_panorama(ImageTexture::create_from_image(img), a, e)) {
		return fail(e);
	}
	blend_floor_into_sky();
	log("environment_changed", { { "sky", a.value("library_id", std::string()) } });
	json out = describe_environment();
	out["hint"] = "A photographic sky lights the scene too. Turn it with sky.rotation_degrees, and point the sun (sun.azimuth/elevation) where the sky's sun is.";
	return { out, false };
}

void WorldTools::blend_floor_into_sky() {
	// The floor is a square, and its straight edge against the sky looked like a shelf. A wide ring
	// ("Horizon") with the floor's own material carries the ground on almost to the horizon and fades
	// out there, so the floor meets the sky (or a photo sky's own ground) far away without a seam.
	// The UVs continue the floor's, so textures run on without a join.
	Node3D *floor = Object::cast_to<Node3D>(scenery_node(nullptr, "floor"));
	MeshInstance3D *mi = nullptr;
	MeshInstance3D *ring = nullptr;
	for (int i = 0; floor && i < floor->get_child_count(); i++) {
		MeshInstance3D *c = Object::cast_to<MeshInstance3D>(floor->get_child(i));
		if (c && String(c->get_name()) == "Horizon") {
			ring = c;
		} else if (c && !mi) {
			mi = c;
		}
	}
	if (!mi) {
		update_ground_fill();
		return;
	}
	Ref<Material> mat = mi->get_material_override();
	Ref<StandardMaterial3D> m = mat;
	Ref<PlaneMesh> pm = mi->get_mesh();
	bool fade = !floor->has_meta("edge_fade") || (bool)floor->get_meta("edge_fade");
	if (!fade || pm.is_null()) {
		if (ring) {
			floor->remove_child(ring);
			ring->queue_free();
		}
		if (m.is_valid()) {
			m->set_distance_fade(BaseMaterial3D::DISTANCE_FADE_DISABLED);
		}
		update_ground_fill();
		return;
	}
	double size = pm->get_size().x;
	double half = size * 0.5;
	double outer = std::max(600.0, size * 4.0); // half-width of the ring
	if (!ring) {
		ring = memnew(MeshInstance3D);
		ring->set_name("Horizon");
		ring->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
		floor->add_child(ring);
	}
	ring->set_position(mi->get_position());
	if (!ring->has_meta("built_for") || (double)ring->get_meta("built_for") != size) {
		// Four trapezoids around the floor square, facing up. UV (0,0)..(1,1) spans the floor itself.
		Ref<SurfaceTool> st;
		st.instantiate();
		st->begin(Mesh::PRIMITIVE_TRIANGLES);
		auto vert = [&](double x, double z) {
			st->set_normal(Vector3(0, 1, 0));
			st->set_uv(Vector2((x + half) / size, (z + half) / size));
			st->add_vertex(Vector3(x, 0, z));
		};
		const double in[4][2] = { { -half, -half }, { half, -half }, { half, half }, { -half, half } };
		const double out[4][2] = { { -outer, -outer }, { outer, -outer }, { outer, outer }, { -outer, outer } };
		for (int k = 0; k < 4; k++) {
			int n = (k + 1) % 4;
			// Clockwise seen from above (Godot's front face).
			vert(out[k][0], out[k][1]);
			vert(out[n][0], out[n][1]);
			vert(in[n][0], in[n][1]);
			vert(out[k][0], out[k][1]);
			vert(in[n][0], in[n][1]);
			vert(in[k][0], in[k][1]);
		}
		ring->set_mesh(st->commit());
		ring->set_meta("built_for", size);
	}
	if (m.is_valid()) {
		m->set_distance_fade(BaseMaterial3D::DISTANCE_FADE_DISABLED);
	}
	// The ring is the floor (a copy of its material, so it is lit exactly the same) with a second pass
	// on top that fades in what the sky shows in that direction: a photo sky's own ground, or a
	// gradient sky's horizon. So the far ground and the sky meet with no edge at all.
	if (ring_shader.is_null()) {
		ring_shader.instantiate();
		ring_shader->set_code(R"(shader_type spatial;
render_mode unshaded, blend_mix, depth_draw_never, shadows_disabled, fog_disabled;
uniform float blend_start = 10.0;
uniform float blend_end = 150.0;
uniform bool has_panorama = false;
uniform sampler2D panorama : filter_linear, source_color, hint_default_black;
uniform mat3 sky_orientation = mat3(1.0);
uniform vec3 horizon_color : source_color = vec3(0.6, 0.7, 0.8);
uniform float sky_energy = 1.0;
varying vec3 world_pos;
void vertex() {
	world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
}
void fragment() {
	vec3 sky = horizon_color;
	if (has_panorama) {
		vec3 d = sky_orientation * normalize(world_pos - CAMERA_POSITION_WORLD);
		vec2 pc = vec2(atan(d.x, -d.z), acos(clamp(d.y, -1.0, 1.0)));
		if (pc.x < 0.0) {
			pc.x += 2.0 * PI;
		}
		sky = textureLod(panorama, pc / vec2(2.0 * PI, PI), 0.0).rgb;
	}
	ALBEDO = sky * sky_energy;
	ALPHA = smoothstep(blend_start, blend_end, length(world_pos.xz));
}
)");
	}
	Ref<ShaderMaterial> rm;
	Ref<Material> base = ring->get_material_override();
	if (base.is_valid() && base->get_next_pass().is_valid()) {
		rm = base->get_next_pass();
	}
	if (rm.is_null() || rm->get_shader() != ring_shader) {
		rm.instantiate();
		rm->set_shader(ring_shader);
	}
	Ref<Material> copy;
	if (mat.is_valid()) {
		copy = mat->duplicate(false);
	} else {
		Ref<StandardMaterial3D> plain;
		plain.instantiate();
		plain->set_albedo(Color(0.35, 0.38, 0.42));
		copy = plain;
	}
	copy->set_next_pass(rm);
	ring->set_material_override(copy);
	WorldEnvironment *we = Object::cast_to<WorldEnvironment>(scenery_node("WorldEnvironment", nullptr));
	Ref<Environment> env = we ? we->get_environment() : Ref<Environment>();
	bool panorama = false;
	double sky_energy = 1.0;
	if (env.is_valid()) {
		sky_energy = env->get_bg_energy_multiplier();
		if (env->get_sky().is_valid()) {
			Ref<Material> sm = env->get_sky()->get_material();
			if (PanoramaSkyMaterial *pan = Object::cast_to<PanoramaSkyMaterial>(sm.ptr())) {
				panorama = pan->get_panorama().is_valid();
				rm->set_shader_parameter("panorama", pan->get_panorama());
				sky_energy *= pan->get_energy_multiplier();
			} else if (ProceduralSkyMaterial *psky = Object::cast_to<ProceduralSkyMaterial>(sm.ptr())) {
				psky->set_ground_horizon_color(psky->get_sky_horizon_color());
				rm->set_shader_parameter("horizon_color", psky->get_sky_horizon_color());
				sky_energy *= psky->get_energy_multiplier();
			}
		} else {
			rm->set_shader_parameter("horizon_color", env->get_bg_color());
		}
		rm->set_shader_parameter("sky_orientation", Basis::from_euler(env->get_sky_rotation()).inverse());
		// The old depth-fog haze (837d1b5) is gone; fog only when the user asked for it.
		if (!(env->has_meta("user_fog") && (bool)env->get_meta("user_fog"))) {
			env->set_fog_enabled(false);
		}
	}
	rm->set_shader_parameter("has_panorama", panorama);
	// A photo sky's own ground takes over soon after the floor's edge (a wide, soft blend reads as
	// one landscape; a narrow one as a seam). A gradient sky's horizon colour only far away.
	rm->set_shader_parameter("blend_start", half);
	// A textured floor hands over sooner: its far texture shimmers and never matches the photo's ground.
	bool textured = m.is_valid() && m->get_texture(BaseMaterial3D::TEXTURE_ALBEDO).is_valid();
	rm->set_shader_parameter("blend_end", panorama ? std::max(textured ? 25.0 : 40.0, half * (textured ? 1.8 : 2.5)) : std::max(150.0, half * 4.0));
	rm->set_shader_parameter("sky_energy", sky_energy);
	update_ground_fill();
}

void WorldTools::update_ground_fill() {
	// A low sun barely lights flat ground (energy 0.7 at 8 degrees gives 0.1), and a dark sunset sky
	// adds little ambient, so the ground went black at sunset. A shadowless light from straight above
	// tops the ground's light up to a minimum, in every renderer and with or without GI.
	WorldEnvironment *we = Object::cast_to<WorldEnvironment>(scenery_node("WorldEnvironment", nullptr));
	if (!we) {
		return;
	}
	DirectionalLight3D *fill = Object::cast_to<DirectionalLight3D>(we->get_node_or_null(NodePath("GroundFill")));
	if (!fill) {
		fill = memnew(DirectionalLight3D);
		fill->set_name("GroundFill");
		fill->set_shadow(false);
		fill->set_sky_mode(DirectionalLight3D::SKY_MODE_LIGHT_ONLY);
		fill->set_rotation_degrees(Vector3(-90, 0, 0));
		we->add_child(fill);
	}
	Ref<Environment> env = we->get_environment();
	bool wanted = env.is_null() || !env->has_meta("ground_fill") || (bool)env->get_meta("ground_fill");
	DirectionalLight3D *sun = Object::cast_to<DirectionalLight3D>(scenery_node("DirectionalLight3D", "Sun"));
	double elevation = sun ? -sun->get_rotation_degrees().x : 45.0;
	double sun_e = sun && sun->is_visible() ? (double)sun->get_param(Light3D::PARAM_ENERGY) : 0.0;
	double on_ground = sun_e * std::max(0.0, std::sin(elevation * Math_PI / 180.0));
	bool daylight = sun && sun->is_visible() && elevation > -4.0 && sun_e > 0.2;
	double target = daylight ? 0.5 : 0.12;
	double e = wanted ? std::clamp(target - on_ground, 0.0, target) : 0.0;
	fill->set_param(Light3D::PARAM_ENERGY, e);
	fill->set_visible(e > 0.001);
	// Skylight colour: warm when the sun is low, cool at night.
	double golden = 1.0 - std::clamp(elevation / 25.0, 0.0, 1.0);
	fill->set_color(daylight ? mix(Color(0.85, 0.9, 1.0), Color(1.0, 0.8, 0.65), golden) : Color(0.45, 0.55, 0.85));
}

ToolResult WorldTools::apply_ground_textures(const String &p_dir, const json &a) {
	Node3D *floor = Object::cast_to<Node3D>(scenery_node(nullptr, "floor"));
	MeshInstance3D *mi = nullptr;
	for (int i = 0; floor && i < floor->get_child_count() && !mi; i++) {
		mi = Object::cast_to<MeshInstance3D>(floor->get_child(i));
	}
	if (!mi) {
		return fail("there is no floor in this world");
	}
	// Texture maps by Poly Haven's file naming: *_diff_*, *_nor_gl_*, *_rough_*, *_ao_*.
	String diff, nor, rough, ao, arm;
	std::vector<String> stack = { p_dir };
	while (!stack.empty()) {
		String d = stack.back();
		stack.pop_back();
		for (const String &sub : DirAccess::get_directories_at(d)) {
			stack.push_back(d.path_join(sub));
		}
		for (const String &f : DirAccess::get_files_at(d)) {
			String lf = f.to_lower();
			String full = d.path_join(f);
			if (lf.contains("_diff") || lf.contains("_col") || lf.contains("albedo")) diff = full;
			else if (lf.contains("_nor_gl")) nor = full;
			else if (lf.contains("_rough")) rough = full;
			else if (lf.contains("_ao")) ao = full;
			else if (lf.contains("_arm")) arm = full; // glTF packing: R = occlusion, G = roughness, B = metal
		}
	}
	if (diff.is_empty()) {
		return fail("the ground texture has no colour map");
	}
	auto tex = [](const String &path) -> Ref<ImageTexture> {
		Ref<Image> img = Image::load_from_file(path);
		if (img.is_null() || img->is_empty()) {
			return Ref<ImageTexture>();
		}
		img->generate_mipmaps();
		return ImageTexture::create_from_image(img);
	};
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, tex(diff));
	if (!nor.is_empty()) {
		m->set_feature(BaseMaterial3D::FEATURE_NORMAL_MAPPING, true);
		m->set_texture(BaseMaterial3D::TEXTURE_NORMAL, tex(nor));
	}
	if (!rough.is_empty()) {
		m->set_roughness(1.0);
		m->set_texture(BaseMaterial3D::TEXTURE_ROUGHNESS, tex(rough));
	}
	if (!ao.is_empty()) {
		m->set_feature(BaseMaterial3D::FEATURE_AMBIENT_OCCLUSION, true);
		m->set_texture(BaseMaterial3D::TEXTURE_AMBIENT_OCCLUSION, tex(ao));
	}
	if (!arm.is_empty()) {
		Ref<ImageTexture> t = tex(arm);
		if (rough.is_empty()) {
			m->set_roughness(1.0);
			m->set_texture(BaseMaterial3D::TEXTURE_ROUGHNESS, t);
			m->set_roughness_texture_channel(BaseMaterial3D::TEXTURE_CHANNEL_GREEN);
		}
		if (ao.is_empty()) {
			m->set_feature(BaseMaterial3D::FEATURE_AMBIENT_OCCLUSION, true);
			m->set_texture(BaseMaterial3D::TEXTURE_AMBIENT_OCCLUSION, t);
			m->set_ao_texture_channel(BaseMaterial3D::TEXTURE_CHANNEL_RED);
		}
	}
	// Crevices darken under direct light too, which keeps a ground texture from looking flat and washed out.
	m->set_ao_light_affect(0.6);
	if (!nor.is_empty()) {
		m->set_normal_scale(1.5);
	}
	Ref<PlaneMesh> pm = mi->get_mesh();
	double size = pm.is_valid() ? pm->get_size().x : 20.0;
	double tile = std::max(a.value("tile_metres", 2.0), 0.05);
	m->set_uv1_scale(Vector3(size / tile, size / tile, 1));
	m->set_meta("tile_metres", tile);
	m->set_texture_filter(BaseMaterial3D::TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC);
	m->set_meta("library_id", to_godot(a.value("library_id", std::string())));
	mi->set_material_override(m);
	blend_floor_into_sky();
	log("environment_changed", { { "floor", a.value("library_id", std::string()) } });
	return { describe_environment(), false };
}

} // namespace wordspace
