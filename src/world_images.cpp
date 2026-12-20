// Pictures in the world. import_image keeps a picture file (from a URL, a file on the device,
// or SVG Claude writes) in images/ of the world folder; ImageFileLoader (image_loader.h) turns
// such files into textures, so they can be used anywhere a texture goes and saved worlds refer
// to them by path. add_image hangs one in the world as a panel or sprite, apply_image puts one
// on an object's material (any map), a Sprite3D or a Decal; set_environment sky.image uses one
// as the sky (world_environment.cpp).
#include "world_tools.h"

#include "image_loader.h"
#include "json_util.h"

#include <godot_cpp/classes/base_material3d.hpp>
#include <godot_cpp/classes/box_shape3d.hpp>
#include <godot_cpp/classes/collision_shape3d.hpp>
#include <godot_cpp/classes/decal.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/hashing_context.hpp>
#include <godot_cpp/classes/marshalls.hpp>
#include <godot_cpp/classes/mesh.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/os.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/resource_loader.hpp>
#include <godot_cpp/classes/sprite3d.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/static_body3d.hpp>

#include <algorithm>
#include <cmath>
#include <map>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

constexpr int64_t MAX_IMAGE_BYTES = 64ll * 1024 * 1024;

ToolResult fail(const std::string &msg) {
	return { msg, true };
}

json obj_schema(json props, json required = json::array()) {
	json j = { { "type", "object" }, { "properties", std::move(props) } };
	if (!required.empty()) {
		j["required"] = std::move(required);
	}
	return j;
}
json str_prop(const char *desc) { return { { "type", "string" }, { "description", desc } }; }
json num_prop(const char *desc) { return { { "type", "number" }, { "description", desc } }; }
json bool_prop(const char *desc) { return { { "type", "boolean" }, { "description", desc } }; }
json vec_prop(const char *desc) {
	return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", desc } };
}
json enum_prop(json values, const char *desc) {
	return { { "type", "string" }, { "enum", std::move(values) }, { "description", desc } };
}

bool get_vec3(const json &j, Vector3 &out) {
	if (!j.is_array() || j.size() != 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number()) {
		return false;
	}
	out = Vector3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
	return true;
}

json vec(const Vector3 &v) {
	auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; };
	return json::array({ r(v.x), r(v.y), r(v.z) });
}

std::string ext_for(const std::string &p_format) {
	return p_format;
}

// "My Cat (1).JPG" -> "my_cat_1"
String clean_stem(const String &p_name) {
	String base = p_name.get_file();
	String ext = base.get_extension().to_lower();
	if (ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "webp" || ext == "bmp" || ext == "tga" || ext == "svg") {
		base = base.get_basename();
	}
	std::string in = to_std(base.to_lower()), out;
	for (char c : in) {
		bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
		if (ok) {
			out += c;
		} else if (!out.empty() && out.back() != '_') {
			out += '_';
		}
	}
	while (!out.empty() && out.back() == '_') {
		out.pop_back();
	}
	if (out.size() > 48) {
		out.resize(48);
	}
	return out.empty() ? String("image") : to_godot(out);
}

String sha256_of(const PackedByteArray &p_bytes) {
	Ref<HashingContext> h;
	h.instantiate();
	h->start(HashingContext::HASH_SHA256);
	h->update(p_bytes);
	return h->finish().hex_encode();
}

void collect_mesh_instances(Node *p_node, std::vector<MeshInstance3D *> &r_out) {
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		if (mi->get_mesh().is_valid()) {
			r_out.push_back(mi);
		}
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		collect_mesh_instances(p_node->get_child(i), r_out);
	}
}

const char *MAPS = "albedo, normal, roughness, metallic, emission, ambient_occlusion, height";

} // namespace

String WorldTools::images_dir() const {
	return s.world_dir.path_join("images");
}

String WorldTools::images_res() const {
	String base = s.world_res.is_empty() ? s.world_dir : s.world_res;
	return base.path_join("images");
}

Ref<Texture2D> WorldTools::load_world_image(const std::string &p_image, std::string &r_error) const {
	String p = to_godot(p_image).strip_edges();
	if (p.is_empty()) {
		r_error = "image is empty: give \"images/<file>\" from import_image or list_images";
		return Ref<Texture2D>();
	}
	String path;
	if (p.begins_with("res://") || p.begins_with("user://")) {
		path = p;
	} else {
		if (!p.contains("/")) {
			p = "images/" + p; // a bare file name from list_images
		}
		if (p.contains("..") || p.begins_with("/") || p.contains(":")) {
			r_error = "image must be a path in the world folder like images/cat.png (import_image first for other files)";
			return Ref<Texture2D>();
		}
		path = (s.world_res.is_empty() ? s.world_dir : s.world_res).path_join(p);
	}
	if (!ResourceLoader::get_singleton()->exists(path) && !FileAccess::file_exists(path)) {
		r_error = "no image at " + p_image + " (list_images shows what there is; import_image adds one)";
		return Ref<Texture2D>();
	}
	Ref<Texture2D> t = ResourceLoader::get_singleton()->load(path);
	if (t.is_null()) {
		r_error = "could not load " + p_image + " as a picture";
	}
	return t;
}

json WorldTools::image_tool_definitions() {
	return json::array({
			{ { "name", "import_image" },
					{ "description", "Bring a picture into the world folder (images/) so it can be used: from a URL (the direct link to a PNG/JPG/WebP/SVG file, not a web page), a file on the headset, or SVG you write yourself (signs, icons, labels, diagrams, patterns). Returns its image path (images/<name>.<ext>) for add_image, apply_image, set_environment sky.image and any texture property, plus its size. The same picture imported twice is stored once." },
					{ "inputSchema", obj_schema({ { "url", str_prop("http(s) URL of the image file.") },
														{ "path", str_prop("A picture file on the headset (absolute, or ~/...).") },
														{ "svg_text", str_prop("SVG source you write; drawn about 1024 px on its longest side (more with svg_size). <text> is not drawn (no fonts): draw letters as paths, or use a Label3D for words.") },
														{ "svg_size", num_prop("Pixels on the longest side for svg_text, 64-4096. Default 1024.") },
														{ "name", str_prop("File name to keep it under, e.g. \"cat\". Default: from the URL or file.") } }) } },
			{ { "name", "list_images" },
					{ "description", "Pictures in the world folder's images/ (imported ones, and any the user put there), with their image paths and sizes." },
					{ "inputSchema", obj_schema(json::object()) } },
			{ { "name", "add_image" },
					{ "description", "Hang a picture in the world: a flat panel (poster, painting, photo, screen, sign) sized to the picture's shape, or a sprite that always faces the user (billboard). It gets a thin collider so the user can point at it. Returns its object id; move or scale it like any object." },
					{ "inputSchema", obj_schema({ { "image", str_prop("Image path from import_image/list_images, e.g. images/cat.png.") },
														{ "position", vec_prop("Centre of the picture. Default 1.5 m in front of the user at eye height.") },
														{ "rotation_degrees", vec_prop("Rotation in degrees. Default: facing the user.") },
														{ "width", num_prop("Metres. Default 1 (or from height).") },
														{ "height", num_prop("Metres; width follows from the picture's shape. Give one of width/height.") },
														{ "billboard", bool_prop("Always turn to face the user (sprites, icons, markers). Default false.") },
														{ "unshaded", bool_prop("Show the picture's own colours regardless of light (screens, signs, UI). Default false: lit like paper.") },
														{ "double_sided", bool_prop("Visible from behind too (mirrored). Default true.") },
														{ "collision", bool_prop("Thin collider for pointing and physics. Default true.") },
														{ "name", str_prop("Object id. Default image_N.") },
														{ "parent", str_prop("Default \"Objects\".") } },
										  json::array({ "image" })) } },
			{ { "name", "apply_image" },
					{ "description", "Put a picture on an existing object: as a material map on every mesh of the object (albedo = its colour/texture; normal, roughness, metallic, emission, ambient_occlusion, height for detail maps, e.g. from a PBR texture set), or as the texture of a Sprite3D or Decal (Decal: albedo, normal, emission). Call once per map; maps build up on the same material. Use tile to repeat a texture, or tile_metres for real-size textures on any shape (world triplanar). Works on the floor too (path \"floor\")." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Object id or node path.") },
														{ "image", str_prop("Image path, e.g. images/brick.jpg. null clears that map.") },
														{ "map", enum_prop(json::array({ "albedo", "normal", "roughness", "metallic", "emission", "ambient_occlusion", "height" }), "Which map. Default albedo.") },
														{ "tile", { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 2 }, { "maxItems", 2 }, { "description", "UV repeat [u, v], e.g. [4, 4]." } } },
														{ "tile_metres", num_prop("Texture repeats every N metres in world space, on any shape (triplanar). Overrides tile.") },
														{ "keep_color", bool_prop("albedo: keep the material's colour as a tint. Default false (white, true picture colours).") },
														{ "strength", num_prop("normal: bump strength (default 1); emission: brightness (default 1); height: depth (default 5).") },
														{ "surface", num_prop("Only this surface index of each mesh. Default all.") } },
										  json::array({ "path", "image" })) } },
	});
}

// ---------------------------------------------------------------- import

ToolResult WorldTools::import_image(const json &a) {
	if (a.contains("svg_text") && a["svg_text"].is_string()) {
		std::string text = a["svg_text"].get<std::string>();
		PackedByteArray bytes = to_godot(text).to_utf8_buffer();
		if (sniff_image_format(bytes) != "svg") {
			return fail("svg_text must be SVG source starting with <svg ...> (or an <?xml?> prolog)");
		}
		return store_image(bytes, "drawing.svg", "svg_text", a);
	}
	if (a.contains("path") && a["path"].is_string()) {
		String p = to_godot(a["path"].get<std::string>()).strip_edges();
		if (p.begins_with("~/")) {
			p = OS::get_singleton()->get_environment("HOME").path_join(p.substr(2));
		} else if (!p.is_absolute_path()) {
			p = s.world_dir.path_join(p);
		}
		if (!FileAccess::file_exists(p)) {
			return fail("no file at " + to_std(p));
		}
		Ref<FileAccess> f = FileAccess::open(p, FileAccess::READ);
		if (f.is_null()) {
			return fail("could not open " + to_std(p));
		}
		if ((int64_t)f->get_length() > MAX_IMAGE_BYTES) {
			return fail("that file is over 64 MB; pick a smaller picture");
		}
		PackedByteArray bytes = f->get_buffer(f->get_length());
		return store_image(bytes, p.get_file(), to_std(p), a);
	}
	if (a.contains("url") && a["url"].is_string()) {
		std::string url = a["url"].get<std::string>();
		if (url.rfind("data:", 0) == 0) {
			// data:image/png;base64,....
			size_t comma = url.find(',');
			if (comma == std::string::npos || url.find(";base64") > comma) {
				return fail("only base64 data: URLs are supported");
			}
			PackedByteArray bytes = Marshalls::get_singleton()->base64_to_raw(to_godot(url.substr(comma + 1)));
			return store_image(bytes, "image", "data URL", a);
		}
		ToolResult r = defer_download(url, PendingImport::URL, a);
		if (r.defer_token && !imports.empty() && imports.back().token == r.defer_token) {
			imports.back().kind = PendingImport::IMAGE;
		}
		return r;
	}
	return fail("give url, path or svg_text");
}

void WorldTools::finish_image_download(PendingImport &p) {
	ToolResult r;
	const PackedByteArray &bytes = p.download->body();
	String url = to_godot(p.args.value("url", std::string()));
	r = store_image(bytes, url.get_file().split("?")[0].uri_decode(), to_std(url), p.args);
	if (s.mcp) {
		s.mcp->complete(p.token, r);
	}
}

ToolResult WorldTools::store_image(const PackedByteArray &p_bytes, const String &p_name_hint, const std::string &p_source, const json &a) {
	if (p_bytes.is_empty()) {
		return fail("the image is empty");
	}
	if (p_bytes.size() > MAX_IMAGE_BYTES) {
		return fail("the image is over 64 MB");
	}
	std::string format = sniff_image_format(p_bytes, p_name_hint);
	if (format.empty()) {
		std::string head((const char *)p_bytes.ptr(), (size_t)std::min<int64_t>(p_bytes.size(), 512));
		std::string lower = to_std(to_godot(head).to_lower());
		if (lower.find("<html") != std::string::npos || lower.find("<!doctype html") != std::string::npos) {
			return fail("that is a web page, not a picture; use the direct link to the image file (often ends in .jpg/.png; WebFetch the page to find it)");
		}
		return fail("not a picture Wordspace can read (PNG, JPG, WebP, BMP, TGA or SVG)");
	}
	int svg_side = std::clamp(a.value("svg_size", 1024), 64, 4096);
	std::string e;
	Ref<Image> img = decode_image(p_bytes, format, e, svg_side);
	if (img.is_null()) {
		return fail(e);
	}
	int w = img->get_width(), h = img->get_height();
	bool alpha = img->detect_alpha() != Image::ALPHA_NONE;

	String dir = images_dir();
	DirAccess::make_dir_recursive_absolute(dir);
	String stem = clean_stem(a.contains("name") && a["name"].is_string() ? to_godot(a["name"].get<std::string>()) : p_name_hint);
	String ext = to_godot(ext_for(format));
	String hash = sha256_of(p_bytes);
	// Same name and same bytes: reuse it. Same name, other picture: a new name, so textures
	// that already use the old file (and the loader's cache of it) stay as they are.
	String file = stem + "." + ext;
	bool reused = false;
	for (int i = 2; FileAccess::file_exists(dir.path_join(file)); i++) {
		if (sha256_of(FileAccess::get_file_as_bytes(dir.path_join(file))) == hash) {
			reused = true;
			break;
		}
		file = vformat("%s_%d.%s", stem, i, ext);
	}
	if (!reused) {
		Ref<FileAccess> f = FileAccess::open(dir.path_join(file), FileAccess::WRITE);
		if (f.is_null()) {
			return fail("could not write " + to_std(dir.path_join(file)));
		}
		f->store_buffer(p_bytes);
		f->close();
	}
	String rel = "images/" + file;
	json out = { { "image", to_std(rel) }, { "resource", to_std(images_res().path_join(file)) }, { "width", w }, { "height", h },
		{ "has_alpha", alpha }, { "format", format }, { "bytes", p_bytes.size() } };
	if (reused) {
		out["already_there"] = true;
	}
	if (std::max(w, h) > MAX_IMAGE_SIDE) {
		out["note"] = vformat("Shown at most %d px on its longest side.", MAX_IMAGE_SIDE).utf8().get_data();
	}
	log("image_imported", { { "image", to_std(rel) }, { "source", p_source.substr(0, 300) } });
	return { out, false };
}

ToolResult WorldTools::list_images(const json &a) {
	json list = json::array();
	String dir = images_dir();
	Ref<DirAccess> d = DirAccess::open(dir);
	if (d.is_valid()) {
		PackedStringArray files = d->get_files();
		for (const String &f : files) {
			String ext = f.get_extension().to_lower();
			if (ext != "png" && ext != "jpg" && ext != "jpeg" && ext != "webp" && ext != "bmp" && ext != "tga" && ext != "svg") {
				continue;
			}
			json e = { { "image", to_std("images/" + f) } };
			Ref<FileAccess> fa = FileAccess::open(dir.path_join(f), FileAccess::READ);
			if (fa.is_valid()) {
				e["bytes"] = fa->get_length();
			}
			list.push_back(e);
		}
	}
	return { { { "images", list }, { "folder", "images/" } }, false };
}

// ---------------------------------------------------------------- using images

ToolResult WorldTools::add_image(const json &a) {
	std::string e;
	Ref<Texture2D> tex = load_world_image(a.value("image", std::string()), e);
	if (tex.is_null()) {
		return fail(e);
	}
	Node *parent = a.contains("parent") ? resolve(a.value("parent", std::string())) : s.objects;
	if (!parent) {
		return fail("no parent at that path");
	}
	double aspect = tex->get_height() > 0 ? (double)tex->get_width() / tex->get_height() : 1.0;
	double w = 1.0, h = 1.0 / aspect;
	if (a.value("width", json()).is_number()) {
		w = std::clamp(a["width"].get<double>(), 0.01, 500.0);
		h = w / aspect;
	} else if (a.value("height", json()).is_number()) {
		h = std::clamp(a["height"].get<double>(), 0.01, 500.0);
		w = h * aspect;
	}

	Ref<QuadMesh> quad;
	quad.instantiate();
	quad->set_size(Vector2(w, h));
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_texture(BaseMaterial3D::TEXTURE_ALBEDO, tex);
	m->set_texture_filter(BaseMaterial3D::TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC);
	bool has_alpha = tex->has_meta("has_alpha") && (bool)tex->get_meta("has_alpha");
	if (has_alpha) {
		// Cut-out edges sort correctly and stay cheap on the headset; soft edges get the pre-pass.
		m->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA_DEPTH_PRE_PASS);
	}
	if (a.value("unshaded", false)) {
		m->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	} else {
		m->set_roughness(0.85);
	}
	if (a.value("double_sided", true)) {
		m->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
	}
	bool billboard = a.value("billboard", false);
	if (billboard) {
		m->set_billboard_mode(BaseMaterial3D::BILLBOARD_ENABLED);
		m->set_flag(BaseMaterial3D::FLAG_BILLBOARD_KEEP_SCALE, true);
	}
	quad->set_material(m);

	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_mesh(quad);
	String name = a.contains("name") && a["name"].is_string() ? to_godot(a["name"].get<std::string>()).validate_node_name() : String();
	if (name.is_empty() || parent->has_node(NodePath(name))) {
		String base = name.is_empty() ? String("image") : name;
		int i = 2;
		if (name.is_empty()) {
			i = 1;
		}
		do {
			name = vformat("%s_%d", base, i++);
		} while (parent->has_node(NodePath(name)));
	}
	mi->set_name(name);
	mi->set_meta("source", to_godot(a.value("image", std::string())));

	if (a.value("collision", true)) {
		StaticBody3D *body = memnew(StaticBody3D);
		body->set_name("Body");
		CollisionShape3D *cs = memnew(CollisionShape3D);
		cs->set_name("Shape");
		Ref<BoxShape3D> box;
		box.instantiate();
		box->set_size(Vector3(w, h, 0.02));
		cs->set_shape(box);
		body->add_child(cs);
		mi->add_child(body);
		body->set_owner(mi);
		cs->set_owner(mi);
	}
	parent->add_child(mi, true);

	// Placement: default 1.5 m in front of the head; facing the head unless rotation is given.
	Transform3D head = s.head ? s.head->get_global_transform() : Transform3D();
	Vector3 pos;
	if (!get_vec3(a.value("position", json()), pos)) {
		Vector3 fwd = -head.basis.get_column(2);
		fwd.y = 0;
		fwd = fwd.length() > 0.01 ? fwd.normalized() : Vector3(0, 0, -1);
		pos = head.origin + fwd * 1.5;
	}
	Vector3 rot;
	Basis basis;
	if (get_vec3(a.value("rotation_degrees", json()), rot)) {
		basis = Basis::from_euler(Vector3(Math::deg_to_rad(rot.x), Math::deg_to_rad(rot.y), Math::deg_to_rad(rot.z)));
	} else if (!billboard) {
		Vector3 d = head.origin - pos;
		basis = Basis(Vector3(0, 1, 0), std::atan2(d.x, d.z)); // the quad's front (+Z) toward the user
	}
	if (Object::cast_to<Node3D>(parent)) {
		mi->set_global_transform(Transform3D(basis, pos));
	} else {
		mi->set_transform(Transform3D(basis, pos));
	}

	json out = { { "id", to_std(object_id_for(mi)) }, { "path", path_of(mi) }, { "size", json::array({ std::round(w * 1000) / 1000, std::round(h * 1000) / 1000 }) },
		{ "position", vec(mi->get_global_position()) } };
	log("image_added", { { "object", out["id"] }, { "image", a.value("image", std::string()) } });
	return { out, false };
}

ToolResult WorldTools::apply_image(const json &a) {
	Node *node = resolve(a.value("path", std::string()));
	if (!node) {
		return fail("no object at " + a.value("path", std::string()));
	}
	if (in_user_rig(node)) {
		return fail("that is part of the user's body/controllers");
	}
	std::string map = a.value("map", std::string("albedo"));
	Ref<Texture2D> tex;
	if (!a.contains("image")) {
		return fail("give image (or null to clear that map)");
	}
	if (!a["image"].is_null()) {
		std::string e;
		tex = load_world_image(a.value("image", std::string()), e);
		if (tex.is_null()) {
			return fail(e);
		}
	}
	double strength = a.value("strength", json()).is_number() ? a["strength"].get<double>() : -1.0;

	// Sprites and decals take the picture directly.
	if (Sprite3D *sp = Object::cast_to<Sprite3D>(node)) {
		if (map != "albedo") {
			return fail("a Sprite3D only has a picture (map albedo)");
		}
		sp->set_texture(tex);
		return { { { "applied", "Sprite3D.texture" }, { "path", path_of(sp) } }, false };
	}
	if (Decal *dc = Object::cast_to<Decal>(node)) {
		Decal::DecalTexture slot;
		if (map == "albedo") slot = Decal::TEXTURE_ALBEDO;
		else if (map == "normal") slot = Decal::TEXTURE_NORMAL;
		else if (map == "emission") slot = Decal::TEXTURE_EMISSION;
		else return fail("a Decal takes albedo, normal or emission");
		dc->set_texture(slot, tex);
		if (map == "emission" && strength >= 0) {
			dc->set_emission_energy(strength);
		}
		return { { { "applied", "Decal " + map }, { "path", path_of(dc) } }, false };
	}

	BaseMaterial3D::TextureParam param;
	if (map == "albedo") param = BaseMaterial3D::TEXTURE_ALBEDO;
	else if (map == "normal") param = BaseMaterial3D::TEXTURE_NORMAL;
	else if (map == "roughness") param = BaseMaterial3D::TEXTURE_ROUGHNESS;
	else if (map == "metallic") param = BaseMaterial3D::TEXTURE_METALLIC;
	else if (map == "emission") param = BaseMaterial3D::TEXTURE_EMISSION;
	else if (map == "ambient_occlusion") param = BaseMaterial3D::TEXTURE_AMBIENT_OCCLUSION;
	else if (map == "height") param = BaseMaterial3D::TEXTURE_HEIGHTMAP;
	else return fail(std::string("map is one of ") + MAPS);

	std::vector<MeshInstance3D *> meshes;
	collect_mesh_instances(node, meshes);
	if (meshes.empty()) {
		return fail("no meshes under " + path_of(node) + " to put a picture on (for a Sprite3D or Decal give its own path)");
	}
	int only_surface = a.value("surface", json()).is_number() ? a["surface"].get<int>() : -1;

	// Each distinct material gets one editable copy, shared again by every surface that used it,
	// so a model's parts keep sharing; copies made by an earlier apply_image are edited in place.
	std::map<uint64_t, Ref<StandardMaterial3D>> copies;
	auto editable = [&](const Ref<Material> &p_src) -> Ref<StandardMaterial3D> {
		if (p_src.is_valid() && p_src->has_meta("wordspace_image_material")) {
			return p_src;
		}
		uint64_t key = p_src.is_valid() ? p_src->get_instance_id() : 0;
		auto it = copies.find(key);
		if (it != copies.end()) {
			return it->second;
		}
		Ref<StandardMaterial3D> m;
		if (Object::cast_to<StandardMaterial3D>(p_src.ptr())) {
			m = p_src->duplicate();
		} else {
			m.instantiate(); // ORM/shader materials are replaced by a plain one
		}
		m->set_meta("wordspace_image_material", true);
		copies[key] = m;
		return m;
	};

	int changed = 0;
	std::vector<Ref<StandardMaterial3D>> touched;
	for (MeshInstance3D *mi : meshes) {
		Ref<Material> over = mi->get_material_override();
		std::vector<std::pair<int, Ref<StandardMaterial3D>>> targets;
		if (over.is_valid() && only_surface < 0) {
			Ref<StandardMaterial3D> m = editable(over);
			mi->set_material_override(m);
			targets.push_back({ -1, m });
		} else {
			int n = mi->get_mesh()->get_surface_count();
			for (int si = 0; si < n; si++) {
				if (only_surface >= 0 && si != only_surface) {
					continue;
				}
				Ref<StandardMaterial3D> m = editable(mi->get_active_material(si));
				mi->set_surface_override_material(si, m);
				targets.push_back({ si, m });
			}
			if (over.is_valid() && !targets.empty()) {
				mi->set_material_override(Ref<Material>()); // the override would hide the surface we changed
			}
		}
		for (auto &t : targets) {
			if (std::find(touched.begin(), touched.end(), t.second) == touched.end()) {
				touched.push_back(t.second);
			}
		}
	}

	for (Ref<StandardMaterial3D> &m : touched) {
		m->set_texture(param, tex);
		bool on = tex.is_valid();
		if (map == "albedo") {
			if (on && !a.value("keep_color", false)) {
				m->set_albedo(Color(1, 1, 1, m->get_albedo().a));
			}
			if (on && tex->has_meta("has_alpha") && (bool)tex->get_meta("has_alpha") && m->get_transparency() == BaseMaterial3D::TRANSPARENCY_DISABLED) {
				m->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA_DEPTH_PRE_PASS);
			}
		} else if (map == "normal") {
			m->set_feature(BaseMaterial3D::FEATURE_NORMAL_MAPPING, on);
			if (strength >= 0) m->set_normal_scale(std::clamp(strength, -16.0, 16.0));
		} else if (map == "roughness") {
			if (on) m->set_roughness(1.0);
		} else if (map == "metallic") {
			if (on) m->set_metallic(1.0);
		} else if (map == "emission") {
			m->set_feature(BaseMaterial3D::FEATURE_EMISSION, on);
			if (on) {
				m->set_emission(Color(1, 1, 1));
				m->set_emission_operator(BaseMaterial3D::EMISSION_OP_MULTIPLY);
			}
			if (strength >= 0) m->set_emission_energy_multiplier(std::clamp(strength, 0.0, 64.0));
		} else if (map == "ambient_occlusion") {
			m->set_feature(BaseMaterial3D::FEATURE_AMBIENT_OCCLUSION, on);
		} else if (map == "height") {
			m->set_feature(BaseMaterial3D::FEATURE_HEIGHT_MAPPING, on);
			if (strength >= 0) m->set_heightmap_scale(std::clamp(strength, -16.0, 16.0));
		}
		if (a.value("tile_metres", json()).is_number()) {
			double tm = std::max(a["tile_metres"].get<double>(), 0.01);
			m->set_flag(BaseMaterial3D::FLAG_UV1_USE_TRIPLANAR, true);
			m->set_flag(BaseMaterial3D::FLAG_UV1_USE_WORLD_TRIPLANAR, true);
			m->set_uv1_scale(Vector3(1.0 / tm, 1.0 / tm, 1.0 / tm));
		} else if (a.value("tile", json()).is_array() && a["tile"].size() == 2 && a["tile"][0].is_number() && a["tile"][1].is_number()) {
			m->set_flag(BaseMaterial3D::FLAG_UV1_USE_TRIPLANAR, false);
			m->set_uv1_scale(Vector3(a["tile"][0].get<double>(), a["tile"][1].get<double>(), 1));
		}
		m->set_texture_filter(BaseMaterial3D::TEXTURE_FILTER_LINEAR_WITH_MIPMAPS_ANISOTROPIC);
		changed++;
	}
	json out = { { "path", path_of(node) }, { "map", map }, { "meshes", meshes.size() }, { "materials", changed } };
	if (tex.is_valid() && tex->has_meta("width")) {
		out["image_size"] = json::array({ (int)tex->get_meta("width"), (int)tex->get_meta("height") });
	}
	log("image_applied", { { "object", to_std(object_id_for(node)) }, { "image", a["image"].is_string() ? a["image"].get<std::string>() : std::string() }, { "map", map } });
	return { out, false };
}

} // namespace wordspace
