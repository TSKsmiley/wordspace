#include "world_tools.h"

#include "devlog.h"

#include "json_util.h"

#include <godot_cpp/classes/animation_player.hpp>
#include <godot_cpp/classes/class_db_singleton.hpp>
#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/marshalls.hpp>
#include <godot_cpp/classes/mesh_instance3d.hpp>
#include <godot_cpp/classes/label3d.hpp>
#include <godot_cpp/classes/physics_direct_space_state3d.hpp>
#include <godot_cpp/classes/physics_ray_query_parameters3d.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/visual_instance3d.hpp>
#include <godot_cpp/classes/light3d.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cmath>

using nlohmann::json;
using namespace godot;

namespace wordspace {

namespace {

constexpr int MAX_NODES_PER_CREATE = 500;
constexpr int MAX_OBJECT_NODES = 20000;

json vec(const Vector3 &v) {
	auto r = [](double x) { return std::round(x * 1000.0) / 1000.0; };
	return json::array({ r(v.x), r(v.y), r(v.z) });
}

bool get_vec3(const json &j, Vector3 &out) {
	if (!j.is_array() || j.size() != 3 || !j[0].is_number() || !j[1].is_number() || !j[2].is_number()) {
		return false;
	}
	out = Vector3(j[0].get<double>(), j[1].get<double>(), j[2].get<double>());
	return true;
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

ToolResult err(const std::string &msg) {
	return { msg, true };
}

// Node classes Claude may not create: OS windows, network access, and the app's own rig.
bool is_denied_node_class(const String &c) {
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	static const char *denied[] = { "Window", "HTTPRequest", "XROrigin3D", "XRCamera3D", "Wordspace", "MultiplayerSpawner", "MultiplayerSynchronizer" };
	for (const char *d : denied) {
		if (c == d || db->is_parent_class(c, d)) {
			return true;
		}
	}
	return false;
}

String snake(const String &c) {
	return c.to_snake_case();
}

} // namespace

// ---------------------------------------------------------------- definitions

json WorldTools::definitions() {
	json node_spec = {
		{ "type", "object" },
		{ "description", "A node to create. Nested `children` let you build a whole object in one call." },
		{ "properties",
				{ { "type", str_prop("Any Godot node class, e.g. MeshInstance3D, StaticBody3D, RigidBody3D, CollisionShape3D, OmniLight3D, Label3D, GPUParticles3D, Node3D.") },
						{ "name", str_prop("Node name; becomes the object id. Default: class_N.") },
						{ "position", vec_prop("Relative to the parent; under Objects that is world space.") },
						{ "rotation_degrees", vec_prop("Euler angles in degrees.") },
						{ "scale", vec_prop("Scale.") },
						{ "properties", { { "type", "object" }, { "description", "Any other properties: {name: value}. Vectors are [x,y,z], colours \"#rrggbb\" or names, resources {\"type\": \"BoxMesh\", \"size\": [1,1,1]}, e.g. mesh, material_override {\"type\": \"StandardMaterial3D\", \"albedo_color\": \"#ff8800\"}, shape {\"type\": \"SphereShape3D\", \"radius\": 0.5}, a ShaderMaterial {\"type\": \"ShaderMaterial\", \"shader\": {\"type\": \"Shader\", \"code\": \"shader_type spatial; ...\"}}, or custom geometry {\"type\": \"ArrayMesh\", \"surfaces\": [{\"vertices\": [[x,y,z],...], \"indices\": [...], \"normals\"?, \"uvs\"?, \"colors\"?, \"primitive\"?: \"triangles\", \"material\"?: {...}}]} with counter-clockwise front faces as in glTF." } } },
						{ "collision", { { "type", "string" }, { "enum", json::array({ "convex", "trimesh" }) }, { "description", "MeshInstance3D only: a static collider from the mesh so the user can point at it. For physics (things that collide, fall, can be pushed or thrown) use add_physics instead." } } },
						{ "children", { { "type", "array" }, { "items", { { "type", "object" } } }, { "description", "Child node specs, same shape as this one." } } } } },
		{ "required", json::array({ "type" }) },
	};

	json defs = json::array({
			{ { "name", "get_scene_tree" },
					{ "description", "The scene tree: every node with its path, class, world position and a short summary. Objects you create live under `Objects`; the user's head and hands are under `XROrigin3D`. Paths from here work in every other tool." },
					{ "inputSchema", obj_schema({ { "root", str_prop("Path to start from. Default: the whole world.") },
											 { "max_depth", num_prop("How deep to go. Default 4.") },
											 { "max_nodes", num_prop("Stop after this many nodes. Default 300.") } }) } },
			{ { "name", "inspect" },
					{ "description", "Everything about one node: class, world transform and bounding box, every property that differs from its class default (or the ones you name), sub-resources such as mesh and material, groups, metadata and children." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Node path or object id, e.g. \"cube_1\", \"Objects/lamp/OmniLight3D\", \"floor\".") },
														{ "properties", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "Only these properties (sub-paths like \"mesh:size\" work)." } } },
														{ "all", bool_prop("Include properties still at their default. Default false.") } },
										  json::array({ "path" })) } },
			{ { "name", "query_region" },
					{ "description", "What is inside a sphere or box: objects whose bounding box overlaps it, nearest first, with their size." },
					{ "inputSchema", obj_schema({ { "center", vec_prop("Sphere centre.") }, { "radius", num_prop("Sphere radius in metres.") },
											 { "min", vec_prop("Box corner (use with max instead of a sphere).") }, { "max", vec_prop("Opposite box corner.") },
											 { "deep", bool_prop("List every visible part, not just top-level objects. Default false.") },
											 { "include_user", bool_prop("Include the user's head and hands. Default false.") } }) } },
			{ { "name", "get_class_info" },
					{ "description", "What a Godot class can do: its parents, settable properties with types and enum values, and subclasses. Use it before setting properties on a class you don't know well." },
					{ "inputSchema", obj_schema({ { "class", str_prop("e.g. \"GPUParticles3D\" or \"StandardMaterial3D\".") },
														{ "inherited", bool_prop("Also list properties from parent classes. Default false.") },
														{ "filter", str_prop("Only properties whose name contains this.") } },
										  json::array({ "class" })) } },
			{ { "name", "create_node" },
					{ "description", "Create any node (with children and resources such as meshes, materials, shaders and shapes) in one call. Returns the new id and path. Put things under Objects (the default) so undo covers them." },
					{ "inputSchema", obj_schema({ { "node", node_spec }, { "parent", str_prop("Parent path. Default \"Objects\".") } }, json::array({ "node" })) } },
			{ { "name", "set_properties" },
					{ "description", "Change any properties of any node, including sub-resources via paths like \"material_override:albedo_color\" or \"mesh:size\". Same value formats as create_node. Also works on the sky, sun and floor." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Node path or object id.") },
														{ "properties", { { "type", "object" }, { "description", "{name: value}" } } } },
										  json::array({ "path", "properties" })) } },
			{ { "name", "delete_node" },
					{ "description", "Remove a node and everything under it." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Node path or object id.") } }, json::array({ "path" })) } },
			{ { "name", "reparent_node" },
					{ "description", "Move a node under another parent, e.g. to group parts or attach something to another object." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Node to move.") }, { "new_parent", str_prop("New parent path.") },
														{ "keep_global_transform", bool_prop("Stay where it is in the world. Default true.") } },
										  json::array({ "path", "new_parent" })) } },
			{ { "name", "capture_view" },
					{ "description", "Take a screenshot so you can see the world, by default from the user's eyes. Use it to check your work or to understand what the user sees." },
					{ "inputSchema", obj_schema({ { "from", { { "type", "string" }, { "enum", json::array({ "user", "left_hand", "right_hand", "custom" }) }, { "description", "Viewpoint. Default user." } } },
														{ "position", vec_prop("Camera position for from=custom.") },
														{ "look_at", vec_prop("Point the camera looks at (custom), or overrides the direction for other viewpoints.") },
														{ "fov", num_prop("Vertical field of view in degrees. Default 75.") },
														{ "width", num_prop("Pixels, max 1280. Default 768.") },
														{ "height", num_prop("Pixels, max 1280. Default 512.") },
														{ "include_hud", bool_prop("Also show the user's status and wrist panels. Default false.") } }) } },
			{ { "name", "import_model" },
					{ "description", "Bring any 3D model into the world: a library model from search_models, or glTF/GLB (with materials, textures, animations) or OBJ (with MTL colours/textures) from a URL, a file path, or text you write yourself (OBJ text, or glTF JSON with embedded data: URIs). It is scaled and placed for you, and gets colliders so the user can point at it. Downloads are saved under models/ in the world folder so you can reuse them by path." },
					{ "inputSchema", obj_schema({ { "library_id", str_prop("Id of a model from search_models (real-world scale, textured, CC0).") },
														{ "resolution", str_prop("Texture resolution for library models, e.g. \"1k\" (default) or \"2k\".") },
														{ "url", str_prop("http(s) URL of a .glb, .gltf (self-contained) or .obj file.") },
														{ "path", str_prop("File path; relative paths are inside the world folder (e.g. models/chair.glb).") },
														{ "obj_text", str_prop("Wavefront OBJ source (v/vt/vn/f lines, optional `v x y z r g b` vertex colours).") },
														{ "gltf_text", str_prop("glTF 2.0 JSON with buffers as data: URIs.") },
														{ "format", { { "type", "string" }, { "enum", json::array({ "glb", "gltf", "obj" }) }, { "description", "Only needed when it can't be told from the name or content." } } },
														{ "name", str_prop("Object id. Default model_N.") },
														{ "parent", str_prop("Default \"Objects\".") },
														{ "position", vec_prop("Where the model goes (world space under Objects).") },
														{ "rotation_degrees", vec_prop("Rotation in degrees.") },
														{ "fit_size", num_prop("Scale so the largest side is this many metres. Default: keep the file's own size, but anything over 50 m or under 1 cm is fitted to 1 m.") },
														{ "align", { { "type", "string" }, { "enum", json::array({ "bottom", "center", "origin" }) }, { "description", "Which point of the model sits at position: bottom centre (default, rests on a surface), centre, or the file's own origin." } } },
														{ "collision", { { "type", "string" }, { "enum", json::array({ "convex", "trimesh", "none" }) }, { "description", "Colliders per mesh. Default convex." } } } }) } },
			{ { "name", "search_models" },
					{ "description", "Search Poly Haven's CC0 library: kind \"model\" (default) for ready-made, textured, real-size 3D models of real things (furniture, plants, rocks, props, food, tools, decor) for import_model; \"sky\" for photographic 360° skies (HDRIs: sunset, forest, studio, night city...) for set_environment sky.library_id; \"ground\" for ground and floor textures (grass, sand, wood floor, tiles, rock...) for set_environment floor.library_id." },
					{ "inputSchema", obj_schema({ { "query", str_prop("What you want, e.g. \"armchair\", \"sunset beach\", \"grass\".") },
														{ "kind", { { "type", "string" }, { "enum", json::array({ "model", "sky", "ground" }) }, { "description", "Default model." } } },
														{ "limit", num_prop("Most results. Default 10.") } },
										  json::array({ "query" })) } },
			{ { "name", "set_environment" },
					{ "description", "Change the ground and lighting in one call; every part is optional and the rest stays. time_of_day sets the sun angle and colour, sky colours and ambient light together (6 sunrise, 12 noon, 18 sunset, 22 night). Returns the resulting sky, sun, fog and floor. For anything not covered here, set_properties works on WorldEnvironment (its environment), Sun and floor directly. Saved with the world." },
					{ "inputSchema", obj_schema({
											 { "time_of_day", num_prop("Hours, 0-24.") },
											 { "sun", { { "type", "object" }, { "description", "elevation (degrees above the horizon), azimuth (compass degrees the light comes from: 0 = ahead of the user at start (-Z), 90 = their right (+X)), color, energy (1 = bright day), shadows (bool), enabled (bool)." } } },
											 { "sky", { { "type", "object" }, { "description", "top_color, horizon_color, ground_color (gradient sky); or color (plain background); or library_id (a photographic sky from search_models kind sky, optional resolution \"2k\"/\"4k\"); rotation_degrees turns it; energy brightens it." } } },
											 { "ambient", { { "type", "object" }, { "description", "color, energy: fill light in the shadows; ground_fill (bool, default true) keeps the ground lit when the sun is low, false for a truly dark scene." } } },
											 { "fog", { { "type", "object" }, { "description", "enabled, density (0.001 light haze .. 0.1 thick), color. Without it, distant ground still fades into the sky at the horizon." } } },
											 { "floor", { { "type", "object" }, { "description", "color, roughness, size (metres, square), visible (bool), edge_fade (bool, default true: the floor fades into the sky at its edge), tile_metres (texture repeat, default 2), library_id (a ground texture from search_models kind ground), or material (a resource spec like create_node's)." } } } }) } },
			{ { "name", "save_world" },
					{ "description", "Save the whole world (objects, models, materials, sky/sun/floor, behaviors with their scripts and params) under a name, e.g. when the user says \"save this as living room\". Without a name it saves over the current world's name. With a new name the world is renamed: it autosaves under that name from then on (the old name keeps its last save). Every world already saves itself into its own slot every 30 s and on exit, so only call this when the user names or renames the world." },
					{ "inputSchema", obj_schema({ { "name", str_prop("e.g. \"living room\".") } }) } },
			{ { "name", "load_world" },
					{ "description", "Replace the current world with a saved one (\"load living room\"). The current world is saved into its own slot first, so nothing is lost." },
					{ "inputSchema", obj_schema({ { "name", str_prop("Saved world name; close spellings match.") } }, json::array({ "name" })) } },
			{ { "name", "new_world" },
					{ "description", "Start an empty world (default sky, sun and floor) in a new slot. The current world is saved into its own slot first. Without a name it is called \"World 2\" and so on; a taken name gets a number." },
					{ "inputSchema", obj_schema({ { "name", str_prop("Optional name for the new world.") } }) } },
			{ { "name", "list_worlds" },
					{ "description", "Saved worlds with when they were saved and how many objects they hold, and the current world's name." },
					{ "inputSchema", obj_schema(json::object()) } },
			{ { "name", "world_notes" },
					{ "description", "Your memory of this world, saved with it as CLAUDE.md and shown to you after it is loaded. Keep it short and current: what you built and the ids, what the behaviors do, the user's wishes and names for things, rules of the world, unfinished plans. No arguments reads the notes; text with mode \"append\" (default) adds a line, \"replace\" rewrites them." },
					{ "inputSchema", obj_schema({ { "text", str_prop("Markdown to add, or the whole new notes for replace.") },
														{ "mode", { { "type", "string" }, { "enum", json::array({ "append", "replace" }) } } } }) } },
			{ { "name", "add_physics" },
					{ "description", "Give an object physics the approved way: it becomes a body (static, rigid or kinematic) with colliders fitted to its meshes. Fitting runs off the main thread, so the headset doesn't stutter; prefer this to building CollisionShape3D or RigidBody3D nodes yourself. Use the simplest shape that works: box for most things, sphere or capsule for round things, convex for odd shapes, parts for shapes with holes or arms (chairs, tables, L shapes), exact only for big static scenery the user walks on or around. Run it again to change the body or shape." },
					{ "inputSchema", obj_schema({ { "path", str_prop("Object id or path (the whole top-level object gets the physics).") },
														{ "body", { { "type", "string" }, { "enum", json::array({ "static", "rigid", "kinematic", "none" }) }, { "description", "static (default): doesn't move, things hit it. rigid: falls, can be pushed and thrown. kinematic: moved by behaviors and pushes rigid things. none: remove physics." } } },
														{ "shape", { { "type", "string" }, { "enum", json::array({ "box", "sphere", "capsule", "cylinder", "convex", "parts", "exact" }) }, { "description", "Default box. box/sphere/capsule/cylinder are fitted to the bounds (capsule and cylinder stand upright), convex is one hull around everything, parts one hull per mesh part, exact the real triangles (static only, slowest)." } } },
														{ "mass", num_prop("Kilograms, rigid only. Default 1.") },
														{ "friction", num_prop("0 (ice) to 1 (default).") },
														{ "bounce", num_prop("0 (default) to 1 (super ball).") },
														{ "detail", num_prop("Most points per hull for convex and parts, 8-200. Default 48.") } },
										  json::array({ "path" })) } },
			{ { "name", "get_events" },
					{ "description", "What the user did recently: speech, what they looked at and pointed at (after a short dwell), button presses, grabs, and events that behaviors logged. Newest last." },
					{ "inputSchema", obj_schema({ { "since_id", num_prop("Only events after this id (from an earlier call's last_id).") },
														{ "last_seconds", num_prop("Only events from the last N seconds.") },
														{ "types", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "e.g. [\"speech\", \"look\", \"point\", \"button\", \"grab\", \"release\"] or a behavior's own type." } } },
														{ "limit", num_prop("Most events to return. Default 50.") } }) } },
	});
	for (const json &t : image_tool_definitions()) {
		defs.push_back(t);
	}
	return defs;
}

std::string WorldTools::instructions() {
	return "Tools for seeing and changing the Wordspace VR world, a Godot 4 scene. Units are metres, Y is up, -Z is "
		   "forward at start. You can see everything: get_scene_tree for the whole world, inspect for any node, "
		   "query_region for what is near a point, capture_view for a screenshot from the user's eyes, get_events for what "
		   "the user said, looked at, pointed at and grabbed. You can build anything with create_node (any Godot node class, "
		   "with meshes, materials, shaders, colliders, lights, particles and nested children), bring in any 3D model "
		   "(glTF/GLB/OBJ from a URL, a file, or OBJ you write yourself) with import_model, and change anything with "
		   "set_properties; get_class_info tells you what a class offers. For physics (colliding, falling, throwing) use add_physics "
		   "rather than building bodies and collision shapes yourself. The world is not made of blocks. For a real-world "
		   "thing (furniture, plants, rocks, vehicles, food, tools, props) first search_models and import_model the best match: "
		   "it looks far better than anything built from primitives, and library models are already real size, so leave out "
		   "fit_size unless the user asks for a size. Build with create_node for abstract or simple shapes, for things no model "
		   "fits, and for parts you will animate. Create things under Objects so undo covers them. "
		   "Pictures: import_image brings a PNG/JPG/WebP/SVG into images/ of the world folder from a URL (find one with "
		   "WebSearch/WebFetch: you need the direct link to the image file), a file on the headset, or SVG you write (signs, "
		   "icons, diagrams). Then add_image hangs it in the world as a picture/poster/screen/sprite, apply_image puts it on "
		   "an object as its colour, normal, roughness, metallic, emission, AO or height map (or on a Sprite3D/Decal), and "
		   "set_environment sky.image makes a 360° panorama the sky. Anywhere a texture property takes a resource you can also "
		   "give \"images/x.png\" (Decal, Sprite3D, materials, shaders, UI); behaviors load() it by its resource path. Read "
		   "images/x.png with your Read tool to look at a picture yourself (e.g. a reference photo). "
		   "Ground and lighting are yours too: set_environment changes sky (colours or a photographic sky), sun, time of day, "
		   "fog and the floor (colour or a ground texture like grass); search_models kind sky/ground finds them. "
		   "Saving: \"save this/the world as X\" means save_world; \"load X\" load_world; \"new world\" new_world. "
		   "\"Save that\" (or \"save this\") while pointing at an object means keep that one object as a reusable item: "
		   "use the pointed object_id with save_prefab when that tool exists, naming it from what it is (\"tv\") unless the "
		   "user gave a name. "
		   "Grabbing is opt-in per object: by default nothing can be picked up by hand, so what you build stays put. "
		   "When the user wants something grabbable (\"make this grabbable\", \"let me pick that up\", a ball to throw), set "
		   "metadata/grabbable to true on it with set_properties (or in create_node's properties); null or false turns it off. "
		   "Then the user can grab it with grip by touching or pointing, in edit and play mode, and throw it if it has "
		   "physics (grab/release show in get_events). On a RigidBody3D piece inside an object only that piece is taken; "
		   "false on a part of a grabbable object pins that part. Only mark things the user asked for or that obviously "
		   "should be picked up (a ball in a game). "
		   "World memory: after building something lasting or learning what the user wants in this world, add it to "
		   "world_notes (a line or two, with object ids) so you remember it next session; read them when a world loads. "
		   "After a visual change that matters, capture_view to check it looks right.";
}

bool WorldTools::handles(const std::string &n) {
	static const char *names[] = { "get_scene_tree", "inspect", "query_region", "get_class_info", "create_node",
		"set_properties", "delete_node", "reparent_node", "capture_view", "get_events", "import_model", "search_models",
		"save_world", "load_world", "new_world", "list_worlds", "set_environment", "world_notes", "add_physics",
		"import_image", "list_images", "add_image", "apply_image" };
	for (const char *x : names) {
		if (n == x) {
			return true;
		}
	}
	return false;
}

// Nodes added without a name get "@Class@123" names; give them readable, stable ones
// so paths Claude sees (e.g. "Sun", "floor/Mesh") keep working.
void tidy_names(Node *n) {
	for (int i = 0; i < n->get_child_count(); i++) {
		Node *c = n->get_child(i);
		String name = c->get_name();
		if (name.begins_with("@")) {
			String base = c->get_class();
			String fresh = base;
			for (int k = 2; n->has_node(NodePath(fresh)); k++) {
				fresh = vformat("%s_%d", base, k);
			}
			c->set_name(fresh);
		}
		tidy_names(c);
	}
}

ToolResult WorldTools::call(const std::string &n, const json &a) {
	if (!s.root) {
		return err("world not ready");
	}
	tidy_names(s.root);
	if (n == "get_scene_tree") return get_scene_tree(a);
	if (n == "inspect") return inspect(a);
	if (n == "query_region") return query_region(a);
	if (n == "get_class_info") return get_class_info(a);
	if (n == "create_node") return create_node(a);
	if (n == "set_properties") return set_properties(a);
	if (n == "delete_node") return delete_node(a);
	if (n == "reparent_node") return reparent_node(a);
	if (n == "capture_view") return capture_view(a);
	if (n == "get_events") return get_events(a);
	if (n == "import_model") return import_model(a);
	if (n == "search_models") return search_models(a);
	if (n == "save_world") return save_world(a);
	if (n == "load_world") return load_world(a);
	if (n == "new_world") return new_world(a);
	if (n == "list_worlds") return list_worlds(a);
	if (n == "set_environment") return set_environment(a);
	if (n == "world_notes") return world_notes(a);
	if (n == "add_physics") return add_physics(a);
	if (n == "import_image") return import_image(a);
	if (n == "list_images") return list_images(a);
	if (n == "add_image") return add_image(a);
	if (n == "apply_image") return apply_image(a);
	return err("unknown tool: " + n);
}

// ---------------------------------------------------------------- helpers

Node *WorldTools::resolve(const std::string &p_path) const {
	String p = to_godot(p_path).strip_edges();
	if (p.is_empty() || p == "." || p == "/") {
		return s.root;
	}
	if (p.begins_with("/")) {
		p = p.substr(1);
	}
	if (s.objects) {
		if (Node *n = s.objects->get_node_or_null(NodePath(p))) {
			return n;
		}
	}
	return s.root->get_node_or_null(NodePath(p));
}

std::string WorldTools::path_of(Node *p_node) const {
	if (p_node == s.root) {
		return ".";
	}
	return to_std(String(s.root->get_path_to(p_node)));
}

bool WorldTools::is_protected(Node *p_node) const {
	if (p_node == s.root || p_node == s.objects) {
		return true;
	}
	return std::find(s.protected_nodes.begin(), s.protected_nodes.end(), p_node) != s.protected_nodes.end();
}

bool WorldTools::in_user_rig(Node *p_node) const {
	for (Node *n = p_node; n && n != s.root; n = n->get_parent()) {
		if (n->is_class("XROrigin3D") || n->is_class("CanvasLayer")) {
			return true;
		}
	}
	return false;
}

String WorldTools::object_id_for(Node *p_node) const {
	if (!p_node) {
		return String();
	}
	for (Node *n = p_node; n && n != s.root; n = n->get_parent()) {
		if (n->get_parent() == s.objects) {
			return n->get_name();
		}
	}
	return to_godot(path_of(p_node));
}

bool WorldTools::world_aabb(Node *p_node, AABB &r_aabb) const {
	bool any = false;
	if (VisualInstance3D *vi = Object::cast_to<VisualInstance3D>(p_node)) {
		if (!Object::cast_to<Light3D>(p_node)) {
			AABB local = vi->get_aabb();
			if (local.size != Vector3()) {
				r_aabb = vi->get_global_transform().xform(local);
				any = true;
			}
		}
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		AABB c;
		if (world_aabb(p_node->get_child(i), c)) {
			r_aabb = any ? r_aabb.merge(c) : c;
			any = true;
		}
	}
	return any;
}

json WorldTools::node_summary(Node *p_node) const {
	json j = { { "name", to_std(String(p_node->get_name())) }, { "path", path_of(p_node) }, { "class", to_std(p_node->get_class()) } };
	json tags = json::array();
	if (p_node->get_parent() == s.objects) {
		tags.push_back("object");
	}
	if (p_node->is_class("Behavior")) {
		tags.push_back("behavior");
	}
	if (p_node == s.head) {
		tags.push_back("user_head");
	} else if (p_node == s.left_hand) {
		tags.push_back("user_left_hand");
	} else if (p_node == s.right_hand) {
		tags.push_back("user_right_hand");
	}
	if (!tags.empty()) {
		j["tags"] = tags;
	}
	if (Node3D *n3 = Object::cast_to<Node3D>(p_node)) {
		j["position"] = vec(n3->get_global_position());
		if (!n3->is_visible_in_tree()) {
			j["visible"] = false;
		}
	}
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		if (mi->get_mesh().is_valid()) {
			j["mesh"] = to_std(mi->get_mesh()->get_class());
		}
	}
	if (Label3D *l = Object::cast_to<Label3D>(p_node)) {
		j["text"] = to_std(l->get_text().substr(0, 80));
	}
	if (p_node->get_script().get_type() == Variant::OBJECT && (Object *)p_node->get_script()) {
		j["has_script"] = true;
	}
	return j;
}

json WorldTools::tree_json(Node *p_node, int p_depth, int &r_budget) const {
	json j = node_summary(p_node);
	r_budget--;
	int count = p_node->get_child_count();
	if (count == 0) {
		return j;
	}
	if (p_depth <= 0 || r_budget <= 0) {
		j["children_not_shown"] = count;
		return j;
	}
	json kids = json::array();
	for (int i = 0; i < count; i++) {
		if (r_budget <= 0) {
			j["children_not_shown"] = count - i;
			break;
		}
		kids.push_back(tree_json(p_node->get_child(i), p_depth - 1, r_budget));
	}
	j["children"] = kids;
	return j;
}

Dictionary WorldTools::raycast(const Transform3D &p_from) const {
	Vector3 o = p_from.origin;
	Vector3 d = (-p_from.basis.get_column(2)).normalized();
	Ref<World3D> w = s.root->get_world_3d();
	if (w.is_null()) {
		return Dictionary();
	}
	Ref<PhysicsRayQueryParameters3D> q = PhysicsRayQueryParameters3D::create(o, o + d * 50.0);
	return w->get_direct_space_state()->intersect_ray(q);
}

json WorldTools::hit_json(const Dictionary &p_hit) const {
	Node *n = Object::cast_to<Node>((Object *)p_hit["collider"]);
	return { { "object", to_std(object_id_for(n)) }, { "point", vec(p_hit["position"]) } };
}

// ---------------------------------------------------------------- see

ToolResult WorldTools::get_scene_tree(const json &a) {
	Node *start = resolve(a.value("root", std::string()));
	if (!start) {
		return err("no node at that path");
	}
	int depth = std::clamp(a.value("max_depth", 4), 0, 32);
	int budget = std::clamp(a.value("max_nodes", 300), 1, 5000);
	int total = budget;
	json tree = tree_json(start, depth, budget);
	return { { { "tree", tree }, { "nodes_shown", total - budget } }, false };
}

ToolResult WorldTools::inspect(const json &a) {
	Node *n = resolve(a.value("path", std::string()));
	if (!n) {
		return err("no node at that path (get_scene_tree lists them)");
	}
	json out = node_summary(n);
	out["object_id"] = to_std(object_id_for(n));
	if (n->get_parent()) {
		out["parent"] = path_of(n->get_parent());
	}
	if (Node3D *n3 = Object::cast_to<Node3D>(n)) {
		out["global_transform"] = variant_to_json(n3->get_global_transform());
		AABB box;
		if (world_aabb(n, box)) {
			out["world_bounds"] = { { "min", vec(box.position) }, { "max", vec(box.position + box.size) }, { "size", vec(box.size) } };
		}
	}
	if (a.contains("properties") && a["properties"].is_array()) {
		json props = json::object();
		for (const json &p : a["properties"]) {
			if (!p.is_string()) {
				continue;
			}
			String name = to_godot(p.get<std::string>());
			props[p.get<std::string>()] = variant_to_json(name.contains(":") ? n->get_indexed(NodePath(name)) : n->get(name), 2);
		}
		out["properties"] = props;
	} else {
		out["properties"] = object_properties_json(n, 2, !a.value("all", false));
	}
	TypedArray<StringName> groups = n->get_groups();
	if (groups.size() > 0) {
		json g = json::array();
		for (int i = 0; i < groups.size(); i++) {
			String gs = groups[i];
			if (!gs.begins_with("_")) {
				g.push_back(to_std(gs));
			}
		}
		out["groups"] = g;
	}
	TypedArray<StringName> metas = n->get_meta_list();
	if (metas.size() > 0) {
		json m = json::object();
		for (int i = 0; i < metas.size(); i++) {
			m[to_std(String(metas[i]))] = variant_to_json(n->get_meta(metas[i]));
		}
		out["meta"] = m;
	}
	json kids = json::array();
	for (int i = 0; i < n->get_child_count() && i < 100; i++) {
		Node *c = n->get_child(i);
		kids.push_back({ { "name", to_std(String(c->get_name())) }, { "class", to_std(c->get_class()) } });
	}
	if (!kids.empty()) {
		out["children"] = kids;
	}
	return { out, false };
}

ToolResult WorldTools::query_region(const json &a) {
	Vector3 center, mn, mx;
	bool sphere = get_vec3(a.value("center", json()), center) && a.value("radius", json()).is_number();
	bool box = get_vec3(a.value("min", json()), mn) && get_vec3(a.value("max", json()), mx);
	if (!sphere && !box) {
		return err("give center + radius, or min + max");
	}
	double radius = sphere ? a["radius"].get<double>() : 0.0;
	AABB region;
	if (box) {
		region = AABB(mn, mx - mn).abs();
		center = region.get_center();
	}
	bool deep = a.value("deep", false);
	bool include_user = a.value("include_user", false);

	std::vector<Node *> candidates;
	std::vector<Node *> stack = { s.root };
	while (!stack.empty()) {
		Node *n = stack.back();
		stack.pop_back();
		for (int i = 0; i < n->get_child_count(); i++) {
			Node *c = n->get_child(i);
			bool user = in_user_rig(c);
			if (user && !include_user) {
				continue;
			}
			bool top = n == s.objects || (n == s.root && c != s.objects && Object::cast_to<Node3D>(c));
			if (user && (c == s.head || c == s.left_hand || c == s.right_hand)) {
				candidates.push_back(c);
			} else if (deep ? (Object::cast_to<VisualInstance3D>(c) != nullptr) : top) {
				candidates.push_back(c);
			}
			if (deep || c == s.objects || user) {
				stack.push_back(c);
			}
		}
	}

	struct Found {
		double dist;
		json j;
	};
	std::vector<Found> found;
	for (Node *n : candidates) {
		Node3D *n3 = Object::cast_to<Node3D>(n);
		if (!n3) {
			continue;
		}
		AABB b;
		if (deep && Object::cast_to<VisualInstance3D>(n)) {
			b = n3->get_global_transform().xform(Object::cast_to<VisualInstance3D>(n)->get_aabb());
		} else if (!world_aabb(n, b)) {
			b = AABB(n3->get_global_position(), Vector3());
		}
		Vector3 closest = center.clamp(b.position, b.position + b.size);
		double dist = (closest - center).length();
		bool inside = sphere ? dist <= radius : (region.intersects(b) || region.has_point(b.position));
		if (!inside) {
			continue;
		}
		json j = { { "id", to_std(object_id_for(n)) }, { "path", path_of(n) }, { "class", to_std(n->get_class()) },
			{ "center", vec(b.get_center()) }, { "size", vec(b.size) }, { "distance", std::round(dist * 1000.0) / 1000.0 } };
		found.push_back({ dist, j });
	}
	std::sort(found.begin(), found.end(), [](const Found &x, const Found &y) { return x.dist < y.dist; });
	json out = json::array();
	for (size_t i = 0; i < found.size() && i < 200; i++) {
		out.push_back(found[i].j);
	}
	return { { { "count", found.size() }, { "nodes", out } }, false };
}

ToolResult WorldTools::get_class_info(const json &a) {
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	String cls = to_godot(a.value("class", std::string()));
	if (!db->class_exists(cls)) {
		return err("no class named " + to_std(cls));
	}
	json parents = json::array();
	for (String p = db->get_parent_class(cls); !p.is_empty(); p = db->get_parent_class(p)) {
		parents.push_back(to_std(p));
	}
	String filter = to_godot(a.value("filter", std::string()));
	json props = json::array();
	TypedArray<Dictionary> plist = db->class_get_property_list(cls, !a.value("inherited", false));
	for (int i = 0; i < plist.size(); i++) {
		Dictionary p = plist[i];
		int usage = p["usage"];
		if (!(usage & (PROPERTY_USAGE_EDITOR | PROPERTY_USAGE_STORAGE)) || (usage & (PROPERTY_USAGE_CATEGORY | PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP | PROPERTY_USAGE_INTERNAL))) {
			continue;
		}
		String name = p["name"];
		if (is_forbidden_property(name) || (!filter.is_empty() && !name.contains(filter))) {
			continue;
		}
		int type = p["type"];
		json e = { { "name", to_std(name) }, { "type", to_std(Variant::get_type_name((Variant::Type)type)) } };
		String class_name = p["class_name"];
		int hint = p["hint"];
		String hs = p["hint_string"];
		if (!class_name.is_empty()) {
			e["class"] = to_std(class_name);
		} else if (hint == PROPERTY_HINT_RESOURCE_TYPE) {
			e["class"] = to_std(hs);
		} else if ((hint == PROPERTY_HINT_ENUM || hint == PROPERTY_HINT_FLAGS) && !hs.is_empty()) {
			e[hint == PROPERTY_HINT_ENUM ? "enum" : "flags"] = to_std(hs.substr(0, 300));
		} else if (hint == PROPERTY_HINT_RANGE && !hs.is_empty()) {
			e["range"] = to_std(hs);
		}
		if (db->can_instantiate(cls)) {
			e["default"] = variant_to_json(db->class_get_property_default_value(cls, name), 0, 8);
		}
		props.push_back(e);
	}
	json out = { { "class", to_std(cls) }, { "parents", parents }, { "can_create", db->can_instantiate(cls) }, { "properties", props } };
	PackedStringArray subs = db->get_inheriters_from_class(cls);
	if (!subs.is_empty()) {
		json sj = json::array();
		for (int i = 0; i < subs.size() && i < 80; i++) {
			sj.push_back(to_std(subs[i]));
		}
		out["subclasses"] = sj;
	}
	return { out, false };
}

// ---------------------------------------------------------------- change

Node *WorldTools::build_node(const json &spec, int &r_count, std::string &r_error) {
	ClassDBSingleton *db = ClassDBSingleton::get_singleton();
	if (!spec.is_object() || !spec.contains("type") || !spec["type"].is_string()) {
		r_error = "each node needs a \"type\"";
		return nullptr;
	}
	if (++r_count > MAX_NODES_PER_CREATE) {
		r_error = "too many nodes in one call (max " + std::to_string(MAX_NODES_PER_CREATE) + ")";
		return nullptr;
	}
	String type = to_godot(spec["type"].get<std::string>());
	if (!db->class_exists(type) || !(type == "Node" || db->is_parent_class(type, "Node"))) {
		r_error = spec["type"].get<std::string>() + " is not a Node class";
		return nullptr;
	}
	if (!db->can_instantiate(type)) {
		r_error = spec["type"].get<std::string>() + " is abstract; get_class_info lists its subclasses";
		return nullptr;
	}
	if (is_denied_node_class(type)) {
		r_error = spec["type"].get<std::string>() + " can't be created from here";
		return nullptr;
	}
	Variant made = db->instantiate(type);
	Node *node = Object::cast_to<Node>((Object *)made);
	if (!node) {
		r_error = "could not create " + spec["type"].get<std::string>();
		return nullptr;
	}
	auto fail = [&](const std::string &e) -> Node * {
		r_error = spec["type"].get<std::string>() + ": " + e;
		memdelete(node);
		return nullptr;
	};
	if (spec.contains("name") && spec["name"].is_string()) {
		node->set_name(to_godot(spec["name"].get<std::string>()).validate_node_name());
	}
	json props = spec.value("properties", json::object());
	if (!props.is_object()) {
		return fail("properties must be an object");
	}
	for (const char *k : { "position", "rotation_degrees", "scale" }) {
		if (spec.contains(k)) {
			props[k] = spec[k];
		}
	}
	std::string e;
	if (!apply_properties(node, props, e)) {
		return fail(e);
	}
	if (spec.contains("collision")) {
		MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(node);
		if (!mi || mi->get_mesh().is_null()) {
			return fail("collision needs a MeshInstance3D with a mesh");
		}
		std::string kind = spec.value("collision", std::string());
		if (kind == "convex") {
			mi->create_convex_collision();
		} else if (kind == "trimesh") {
			mi->create_trimesh_collision();
		} else {
			return fail("collision is \"convex\" or \"trimesh\"");
		}
	}
	if (spec.contains("children")) {
		if (!spec["children"].is_array()) {
			return fail("children must be an array");
		}
		for (const json &c : spec["children"]) {
			Node *child = build_node(c, r_count, r_error);
			if (!child) {
				memdelete(node);
				return nullptr;
			}
			node->add_child(child, true);
		}
	}
	return node;
}

static void set_owner_recursive(Node *n, Node *owner) {
	for (int i = 0; i < n->get_child_count(); i++) {
		Node *c = n->get_child(i);
		c->set_owner(owner);
		set_owner_recursive(c, owner);
	}
}

ToolResult WorldTools::create_node(const json &a) {
	Node *parent = a.contains("parent") ? resolve(a.value("parent", std::string())) : s.objects;
	if (!parent) {
		return err("no parent at that path");
	}
	if (in_user_rig(parent) && parent != s.left_hand && parent != s.right_hand && parent != s.head) {
		return err("can't add nodes inside the user's rig except to a hand or the head");
	}
	if (s.objects && s.objects->get_child_count() > MAX_OBJECT_NODES) {
		return err("the world has too many objects; delete some first");
	}
	json spec = a.value("node", json());
	int count = 0;
	std::string e;
	Node *node = build_node(spec, count, e);
	if (!node) {
		return err(e);
	}
	if (!spec.contains("name")) {
		String base = snake(node->get_class());
		String name;
		do {
			name = vformat("%s_%d", base, name_counter++);
		} while (parent->has_node(NodePath(name)));
		node->set_name(name);
	} else if (parent->has_node(NodePath(String(node->get_name())))) {
		String base = node->get_name();
		String name;
		int i = 2;
		do {
			name = vformat("%s_%d", base, i++);
		} while (parent->has_node(NodePath(name)));
		node->set_name(name);
	}
	parent->add_child(node, true);
	if (parent == s.root) {
		node->set_meta("wordspace_scenery", true); // part of the world, saved with it
	}
	// Owner = the top-level object, so duplicate() (undo snapshots) and saving keep the parts.
	set_owner_recursive(node, node);
	json out = { { "id", to_std(object_id_for(node)) }, { "path", path_of(node) }, { "nodes_created", count } };
	if (Node3D *n3 = Object::cast_to<Node3D>(node)) {
		out["position"] = vec(n3->get_global_position());
		AABB b;
		if (world_aabb(node, b)) {
			out["size"] = vec(b.size);
		}
	}
	return { out, false };
}

ToolResult WorldTools::set_properties(const json &a) {
	Node *n = resolve(a.value("path", std::string()));
	if (!n) {
		return err("no node at that path");
	}
	if (n == s.root) {
		return err("the world root itself can't be changed");
	}
	json props = a.value("properties", json());
	std::string e;
	if (!apply_properties(n, props, e)) {
		return err(e);
	}
	json now = json::object();
	for (auto it = props.begin(); it != props.end(); ++it) {
		String name = to_godot(it.key());
		now[it.key()] = variant_to_json(name.contains(":") ? n->get_indexed(NodePath(name)) : n->get(name), 1);
	}
	return { { { "path", path_of(n) }, { "now", now } }, false };
}

ToolResult WorldTools::delete_node(const json &a) {
	Node *n = resolve(a.value("path", std::string()));
	if (!n) {
		return err("no node at that path");
	}
	if (is_protected(n)) {
		return err("that node is part of the app and can't be deleted");
	}
	for (Node *p : s.protected_nodes) {
		if (n->is_ancestor_of(p)) {
			return err("that node holds part of the app and can't be deleted");
		}
	}
	std::string path = path_of(n);
	n->get_parent()->remove_child(n);
	n->queue_free();
	return { { { "deleted", path } }, false };
}

ToolResult WorldTools::reparent_node(const json &a) {
	Node *n = resolve(a.value("path", std::string()));
	Node *p = resolve(a.value("new_parent", std::string()));
	if (!n || !p) {
		return err("no node at that path");
	}
	if (is_protected(n)) {
		return err("that node is part of the app and can't be moved");
	}
	if (n == p || n->is_ancestor_of(p)) {
		return err("can't move a node inside itself");
	}
	n->reparent(p, a.value("keep_global_transform", true));
	return { { { "path", path_of(n) } }, false };
}


// ---------------------------------------------------------------- models

Node3D *WorldTools::load_model_bytes(const PackedByteArray &p_bytes, const std::string &p_format, const String &p_base_dir, std::string &r_error) {
	std::string fmt = p_format;
	if (fmt.empty()) {
		if (p_bytes.size() >= 4 && p_bytes[0] == 'g' && p_bytes[1] == 'l' && p_bytes[2] == 'T' && p_bytes[3] == 'F') {
			fmt = "glb";
		} else {
			// First non-space character: '{' means glTF JSON, else OBJ text.
			for (int i = 0; i < p_bytes.size() && i < 4096; i++) {
				uint8_t c = p_bytes[i];
				if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == 0xEF || c == 0xBB || c == 0xBF) {
					continue;
				}
				fmt = c == '{' ? "gltf" : "obj";
				break;
			}
		}
	}
	if (fmt == "glb" || fmt == "gltf") {
		return import_gltf_buffer(p_bytes, p_base_dir, r_error);
	}
	if (fmt == "obj") {
		return import_obj(p_bytes.get_string_from_utf8(), p_base_dir, r_error);
	}
	r_error = "can't tell the model format; pass format";
	return nullptr;
}

static void collect_meshes(Node *n, std::vector<MeshInstance3D *> &out, std::vector<AnimationPlayer *> &anims) {
	if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(n)) {
		out.push_back(mi);
	}
	if (AnimationPlayer *ap = Object::cast_to<AnimationPlayer>(n)) {
		anims.push_back(ap);
	}
	for (int i = 0; i < n->get_child_count(); i++) {
		collect_meshes(n->get_child(i), out, anims);
	}
}

ToolResult WorldTools::place_model(Node3D *p_model, const json &a, const std::string &p_source) {
	Node *parent = a.contains("parent") ? resolve(a.value("parent", std::string())) : s.objects;
	if (!parent) {
		memdelete(p_model);
		return err("no parent at that path");
	}
	Node3D *wrap = memnew(Node3D);
	String name = a.contains("name") && a["name"].is_string() ? to_godot(a["name"].get<std::string>()).validate_node_name() : String();
	if (name.is_empty() || parent->has_node(NodePath(name))) {
		String base = name.is_empty() ? String("model") : name;
		int i = name.is_empty() ? name_counter++ : 2;
		do {
			name = vformat("%s_%d", base, i++);
		} while (parent->has_node(NodePath(name)));
	}
	wrap->set_name(name);
	wrap->set_meta("source", to_godot(p_source));
	p_model->set_name("Model");
	wrap->add_child(p_model);
	parent->add_child(wrap, true);

	// Measure at identity, then scale and offset the model inside the wrapper.
	wrap->set_global_transform(Transform3D());
	AABB box;
	bool has_box = world_aabb(p_model, box);
	double factor = 1.0;
	if (has_box) {
		double longest = std::max({ box.size.x, box.size.y, box.size.z });
		if (a.value("fit_size", json()).is_number()) {
			double fit = std::clamp(a["fit_size"].get<double>(), 0.01, 200.0);
			factor = longest > 0 ? fit / longest : 1.0;
		} else if (longest > 50.0 || (longest > 0 && longest < 0.01)) {
			factor = 1.0 / longest;
		}
		std::string align = a.value("align", std::string("bottom"));
		Vector3 anchor = box.get_center();
		if (align == "bottom") {
			anchor.y = box.position.y;
		} else if (align == "origin") {
			anchor = Vector3();
		}
		p_model->set_scale(p_model->get_scale() * factor);
		p_model->set_position(p_model->get_position() * factor - anchor * factor);
	}
	Vector3 pos, rot;
	get_vec3(a.value("position", json()), pos);
	get_vec3(a.value("rotation_degrees", json()), rot);
	Node3D *parent3d = Object::cast_to<Node3D>(parent);
	Transform3D t(Basis::from_euler(Vector3(Math::deg_to_rad(rot.x), Math::deg_to_rad(rot.y), Math::deg_to_rad(rot.z))), pos);
	if (parent3d) {
		wrap->set_transform(t);
	}

	std::vector<MeshInstance3D *> meshes;
	std::vector<AnimationPlayer *> anims;
	collect_meshes(p_model, meshes, anims);
	std::string coll = a.value("collision", std::string("convex"));
	for (MeshInstance3D *mi : meshes) {
		if (mi->get_mesh().is_null()) {
			continue;
		}
		if (coll == "convex") {
			mi->create_convex_collision(true, true);
		} else if (coll == "trimesh") {
			mi->create_trimesh_collision();
		}
	}
	set_owner_recursive(wrap, wrap);

	json out = { { "id", to_std(object_id_for(wrap)) }, { "path", path_of(wrap) }, { "meshes", meshes.size() },
		{ "scale_applied", std::round(factor * 10000.0) / 10000.0 } };
	AABB fin;
	if (world_aabb(wrap, fin)) {
		out["size"] = vec(fin.size);
		out["bounds"] = { { "min", vec(fin.position) }, { "max", vec(fin.position + fin.size) } };
	}
	json anim_names = json::array();
	for (AnimationPlayer *ap : anims) {
		PackedStringArray list = ap->get_animation_list();
		for (const String &an : list) {
			anim_names.push_back({ { "player", path_of(ap) }, { "animation", to_std(an) } });
		}
	}
	if (!anim_names.empty()) {
		out["animations"] = anim_names;
	}
	log("model_imported", { { "object", out["id"] }, { "source", p_source } });
	return { out, false };
}

ToolResult WorldTools::import_model(const json &a) {
	Vector3 unused;
	if (a.contains("position") && !get_vec3(a["position"], unused)) {
		return err("position must be [x, y, z]");
	}
	std::string fmt = a.value("format", std::string());
	std::string e;
	if (a.contains("obj_text") && a["obj_text"].is_string()) {
		Node3D *m = import_obj(to_godot(a["obj_text"].get<std::string>()), s.world_dir, e);
		return m ? place_model(m, a, "obj_text") : err(e);
	}
	if (a.contains("gltf_text") && a["gltf_text"].is_string()) {
		Node3D *m = import_gltf_buffer(to_godot(a["gltf_text"].get<std::string>()).to_utf8_buffer(), s.world_dir, e);
		return m ? place_model(m, a, "gltf_text") : err(e);
	}
	if (a.contains("path") && a["path"].is_string()) {
		String p = to_godot(a["path"].get<std::string>());
		if (!p.is_absolute_path()) {
			p = s.world_dir.path_join(p);
		}
		if (!FileAccess::file_exists(p)) {
			return err("no file at " + to_std(p));
		}
		String ext = p.get_extension().to_lower();
		if (fmt.empty() && (ext == "glb" || ext == "gltf" || ext == "obj")) {
			fmt = to_std(ext);
		}
		Node3D *m = nullptr;
		if (fmt == "glb" || fmt == "gltf") {
			m = import_gltf_file(p, e);
		} else {
			m = load_model_bytes(FileAccess::get_file_as_bytes(p), fmt, p.get_base_dir(), e);
		}
		return m ? place_model(m, a, to_std(p)) : err(e);
	}
	if (a.contains("url") && a["url"].is_string()) {
		return defer_download(a["url"].get<std::string>(), PendingImport::URL, a);
	}
	if (a.contains("library_id") && a["library_id"].is_string()) {
		return import_library_model(a);
	}
	return err("give library_id, url, path, obj_text or gltf_text");
}

void WorldTools::finish_import(PendingImport &p) {
	ToolResult r;
	if (!p.download->ok()) {
		r = err("download failed: " + p.download->error());
	} else {
		const PackedByteArray &bytes = p.download->body();
		std::string fmt = p.args.value("format", std::string());
		String url = to_godot(p.args["url"].get<std::string>());
		String file = url.get_file().split("?")[0].validate_filename();
		String ext = file.get_extension().to_lower();
		if (fmt.empty() && (ext == "glb" || ext == "gltf" || ext == "obj")) {
			fmt = to_std(ext);
		}
		if (file.is_empty()) {
			file = "download";
		}
		// Keep a copy so Claude can load it again by path.
		String dir = s.world_dir.path_join("models");
		DirAccess::make_dir_recursive_absolute(dir);
		Ref<FileAccess> f = FileAccess::open(dir.path_join(file), FileAccess::WRITE);
		if (f.is_valid()) {
			f->store_buffer(bytes);
			f->close();
		}
		std::string e;
		Node3D *m = load_model_bytes(bytes, fmt, String(), e);
		if (!m) {
			r = err(e);
		} else {
			r = place_model(m, p.args, to_std(url));
			if (!r.is_error) {
				r.value["saved_as"] = to_std("models/" + file);
			}
		}
	}
	if (s.mcp) {
		s.mcp->complete(p.token, r);
	}
}

// ---------------------------------------------------------------- screenshots

ToolResult WorldTools::capture_view(const json &a) {
	std::string from = a.value("from", std::string("user"));
	Transform3D t;
	if (from == "user") {
		t = s.head->get_global_transform();
	} else if (from == "left_hand") {
		t = s.left_hand->get_global_transform();
	} else if (from == "right_hand") {
		t = s.right_hand->get_global_transform();
	} else if (from == "custom") {
		Vector3 pos;
		if (!get_vec3(a.value("position", json()), pos)) {
			return err("from=custom needs position [x, y, z]");
		}
		t.origin = pos;
		if (!a.contains("look_at")) {
			t.basis = s.head->get_global_transform().basis;
		}
	} else {
		return err("from is user, left_hand, right_hand or custom");
	}
	Vector3 target;
	if (get_vec3(a.value("look_at", json()), target)) {
		Vector3 dir = target - t.origin;
		if (dir.length() < 0.001) {
			return err("look_at is at the camera position");
		}
		Vector3 up = std::abs(dir.normalized().y) > 0.99f ? Vector3(0, 0, -1) : Vector3(0, 1, 0);
		t.basis = Basis::looking_at(dir.normalized(), up);
	} else {
		// Drop head roll so the picture is level.
		Vector3 fwd = -t.basis.get_column(2);
		Vector3 up = std::abs(fwd.normalized().y) > 0.99f ? Vector3(0, 0, -1) : Vector3(0, 1, 0);
		t.basis = Basis::looking_at(fwd.normalized(), up);
	}
	int w = std::clamp(a.value("width", 768), 64, 1280);
	int h = std::clamp(a.value("height", 512), 64, 1280);
	double fov = std::clamp(a.value("fov", 75.0), 10.0, 150.0);

	SubViewport *vp = memnew(SubViewport);
	vp->set_name("CaptureView");
	vp->set_size(Vector2i(w, h));
	vp->set_update_mode(SubViewport::UPDATE_ONCE);
	vp->set_msaa_3d(Viewport::MSAA_2X);
	Camera3D *cam = memnew(Camera3D);
	cam->set_fov(fov);
	cam->set_near(0.05);
	cam->set_far(200.0);
	// The status/wrist panels are left out unless asked for (e.g. to check them in tests).
	cam->set_cull_mask(a.value("include_hud", false) ? 0xFFFFF : (0xFFFFF & ~HUD_LAYER));
	vp->add_child(cam);
	s.root->add_child(vp);
	cam->set_global_transform(t);
	cam->set_current(true);

	uint64_t token = next_token++;
	json info = { { "from", from }, { "camera_position", vec(t.origin) }, { "camera_forward", vec(-t.basis.get_column(2)) },
		{ "fov", fov }, { "width", w }, { "height", h } };
	captures.push_back({ token, vp, 0, info });
	ToolResult r;
	r.defer_token = token;
	return r;
}

// ---------------------------------------------------------------- events

ToolResult WorldTools::get_events(const json &a) {
	std::vector<std::string> types;
	if (a.contains("types") && a["types"].is_array()) {
		for (const json &t : a["types"]) {
			if (t.is_string()) {
				types.push_back(t.get<std::string>());
			}
		}
	}
	json since_j = a.value("since_id", json());
	uint64_t since = since_j.is_number() ? (uint64_t)std::max(0.0, since_j.get<double>()) : 0;
	double last = a.value("last_seconds", 0.0);
	size_t limit = (size_t)std::clamp(a.value("limit", 50), 1, 500);
	return { { { "now_t", std::round(uptime * 100.0) / 100.0 }, { "last_id", events.last_id() },
				   { "events", events.query(since, last, types, limit, uptime) } },
		false };
}

void WorldTools::log(const std::string &p_type, json p_data) {
	if (devlog::dev()) {
		devlog::event(p_type, p_data); // the session log gets the same events, between the rest
	}
	events.add(p_type, std::move(p_data), uptime);
}

void WorldTools::on_button(const String &p_button, const String &p_hand, bool p_pressed) {
	if (p_button == "grip_click") {
		return; // grab and release are logged by the grab code (world_grab.cpp), with the object actually taken
	}
	Node3D *hand = p_hand == "left_hand" ? s.left_hand : s.right_hand;
	if (!hand) {
		return;
	}
	json data = { { "hand", to_std(p_hand) }, { "button", to_std(p_button) }, { "pressed", p_pressed } };
	Dictionary hit = raycast(hand->get_global_transform());
	if (!hit.is_empty()) {
		json h = hit_json(hit);
		data["pointing_at"] = h["object"];
		data["point"] = h["point"];
	}
	log("button", data);
}

void WorldTools::track_target(int p_which, const Transform3D &p_from, double p_dt) {
	Target &tg = targets[p_which];
	Dictionary hit = raycast(p_from);
	String id;
	json hj;
	if (!hit.is_empty()) {
		Node *n = Object::cast_to<Node>((Object *)hit["collider"]);
		// Only things in Objects: the floor would fill the log.
		if (n && s.objects && s.objects->is_ancestor_of(n)) {
			hj = hit_json(hit);
			id = object_id_for(n);
		}
	}
	if (id != tg.candidate) {
		tg.candidate = id;
		tg.held = 0.0;
		tg.hit = hj;
		return;
	}
	tg.held += p_dt;
	if (tg.held >= 0.6 && tg.logged != id) {
		tg.logged = id;
		if (!id.is_empty()) {
			static const char *who[] = { "head", "left_hand", "right_hand" };
			json data = { { "by", who[p_which] }, { "object", to_std(id) }, { "point", tg.hit.value("point", json()) } };
			log(p_which == 0 ? "look" : "point", data);
		}
	}
}

void WorldTools::process(double p_delta) {
	uptime += p_delta;
	grab_tick(p_delta);

	for (size_t i = 0; i < captures.size();) {
		Capture &c = captures[i];
		if (++c.frames < 3) {
			i++;
			continue;
		}
		ToolResult r;
		Ref<ViewportTexture> tex = c.viewport->get_texture();
		Ref<Image> img = tex.is_valid() ? tex->get_image() : Ref<Image>();
		if (img.is_null() || img->is_empty()) {
			r = { "no image: rendering is off (headless run?)", true };
		} else {
			PackedByteArray jpg = img->save_jpg_to_buffer(0.85f);
			String b64 = Marshalls::get_singleton()->raw_to_base64(jpg);
			r.value = c.info;
			r.content = json::array({ { { "type", "image" }, { "data", to_std(b64) }, { "mimeType", "image/jpeg" } },
					{ { "type", "text" }, { "text", c.info.dump() } } });
		}
		c.viewport->queue_free();
		uint64_t token = c.token;
		captures.erase(captures.begin() + i);
		if (s.mcp) {
			s.mcp->complete(token, r);
		}
	}

	for (size_t i = 0; i < imports.size();) {
		if (imports[i].download->poll(p_delta) || step_job(imports[i])) {
			i++;
			continue;
		}
		imports.erase(imports.begin() + i);
	}

	physics_tick();
	autosave_tick(p_delta);

	sample_timer += p_delta;
	if (sample_timer >= 0.1) {
		double dt = sample_timer;
		sample_timer = 0.0;
		if (s.head) {
			track_target(0, s.head->get_global_transform(), dt);
		}
		if (s.hands_tracked) {
			track_target(1, s.left_hand->get_global_transform(), dt);
			track_target(2, s.right_hand->get_global_transform(), dt);
		}
	}
}

} // namespace wordspace
