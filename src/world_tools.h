// Scene-awareness and generic world-editing MCP tools, so Claude can see and
// change everything in the world: the scene tree, any node's properties, what
// is in a region, any Godot class, screenshots from the user's view, and a log
// of what the user did. Wordspace owns one and forwards tool calls to it.
#pragma once

#include "event_log.h"
#include "mcp_server.h"
#include "model_import.h"

#include <nlohmann/json.hpp>

#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace wordspace {

class WorldTools {
public:
	// Render layer (1-based bit 20) for HUD things screenshots should leave out.
	static constexpr uint32_t HUD_LAYER = 1u << 19;

	struct Setup {
		godot::Node3D *root = nullptr; // the Wordspace node; paths are relative to it
		godot::Node3D *objects = nullptr; // where Claude's objects live (undo covers this subtree)
		godot::Node3D *head = nullptr;
		godot::Node3D *left_hand = nullptr;
		godot::Node3D *right_hand = nullptr;
		std::vector<godot::Node *> protected_nodes; // can't be deleted or moved
		McpServer *mcp = nullptr;
		bool hands_tracked = false; // false in flatscreen: hands don't move, skip hand events
		godot::String world_dir; // absolute; relative model paths and downloads live here
		godot::String world_res; // the same folder as a resource path (user://worlds/default); images load from it
		godot::String saves_dir; // absolute; named world saves (world_save.cpp)
		// Runs another tool the normal way (used to re-attach behaviors on load).
		std::function<ToolResult(const std::string &, const nlohmann::json &)> run_tool;
		bool restore_last = true; // load the autosave on launch
	};

	void setup(const Setup &p_setup);
	~WorldTools();
	// Saves the world for next launch if it changed. Call while the scene tree is still intact.
	void on_exit();

	// Every world has its own save slot <saves>/<slug>/ that autosaves; the lobby picks one.
	// For a start screen (lobby): Setup.restore_last = false, then these.
	// Saved worlds, most recently played first: [{slug, name, saved_at, objects}]. Hidden slots
	// (names starting with "_", e.g. "_before-load") are left out.
	nlohmann::json saved_worlds() const;
	bool has_last_world() const; // a world to continue?
	nlohmann::json last_world_info() const; // {slug, name, saved_at, objects} or null
	bool load_last_world(std::string &r_error);
	bool open_world(const std::string &p_slug, std::string &r_error); // a slot from saved_worlds()
	// The slot whose name matches a spoken one ("castle", "the castle"), or "" with r_error listing the worlds.
	std::string find_world(const std::string &p_name, std::string &r_error) const { return find_save(p_name, r_error); }
	// World notes for the next request's context once, after a world was loaded or restored ("" = none).
	std::string take_unseen_notes();
	// Empty world with the default sky/sun/floor and its own new slot. An empty name becomes
	// "World 2" and so on; a name that is taken gets a number ("castle 2"). Returns the name used.
	std::string start_new_world(const std::string &p_name);
	const std::string &world_name() const { return current_world; }
	// While off (e.g. the lobby is showing), nothing is autosaved or saved on exit.
	void set_saving_enabled(bool p_enabled) { saving_enabled = p_enabled; }
	// Saves the current world into its slot now if it changed (going back to the lobby).
	bool save_autosave_now(std::string &r_error);

	static nlohmann::json definitions();
	static std::string instructions();
	static bool handles(const std::string &p_name);
	ToolResult call(const std::string &p_name, const nlohmann::json &p_args);

	// After any tool call that may change the world: autosave then sees changes its fingerprint
	// can't (sky, sun colour, materials, ...).
	void note_tool_call(const std::string &p_name);
	static bool is_read_only_tool(const std::string &p_name);

	// Every frame: finishes screenshots, tracks what the user looks and points at.
	void process(double p_delta);

	// Event log hooks.
	void log(const std::string &p_type, nlohmann::json p_data);
	void on_button(const godot::String &p_button, const godot::String &p_hand, bool p_pressed);
	double now() const { return uptime; }

	// The id Claude uses for whatever this node belongs to: the name of its top-level
	// object under Objects, or its path from the root for anything else.
	godot::String object_id_for(godot::Node *p_node) const;

private:
	godot::Node *resolve(const std::string &p_path) const;
	std::string path_of(godot::Node *p_node) const;
	bool is_protected(godot::Node *p_node) const;
	bool in_user_rig(godot::Node *p_node) const;
	nlohmann::json tree_json(godot::Node *p_node, int p_depth, int &r_budget) const;
	nlohmann::json node_summary(godot::Node *p_node) const;
	bool world_aabb(godot::Node *p_node, godot::AABB &r_aabb) const;
	godot::Node *build_node(const nlohmann::json &p_spec, int &r_count, std::string &r_error);
	godot::Dictionary raycast(const godot::Transform3D &p_from) const;
	nlohmann::json hit_json(const godot::Dictionary &p_hit) const;
	void track_target(int p_which, const godot::Transform3D &p_from, double p_delta);

	ToolResult get_scene_tree(const nlohmann::json &a);
	ToolResult inspect(const nlohmann::json &a);
	ToolResult query_region(const nlohmann::json &a);
	ToolResult get_class_info(const nlohmann::json &a);
	ToolResult create_node(const nlohmann::json &a);
	ToolResult set_properties(const nlohmann::json &a);
	ToolResult delete_node(const nlohmann::json &a);
	ToolResult reparent_node(const nlohmann::json &a);
	ToolResult capture_view(const nlohmann::json &a);
	ToolResult get_events(const nlohmann::json &a);
	ToolResult import_model(const nlohmann::json &a);
	ToolResult place_model(godot::Node3D *p_model, const nlohmann::json &a, const std::string &p_source);
	godot::Node3D *load_model_bytes(const godot::PackedByteArray &p_bytes, const std::string &p_format,
			const godot::String &p_base_dir, std::string &r_error);

	Setup s;
	EventLog events;
	double uptime = 0.0;
	int name_counter = 1;

	struct Capture {
		uint64_t token;
		godot::SubViewport *viewport;
		int frames;
		nlohmann::json info;
	};
	std::vector<Capture> captures;
	// A tool call waiting on downloads (world_tools_models.cpp for the model library).
	struct PendingImport {
		uint64_t token;
		std::unique_ptr<Download> download;
		nlohmann::json args;
		enum Kind { URL, CATALOG, LIBRARY_FILES, LIBRARY_FETCH, IMAGE } kind = URL;
		std::vector<std::pair<std::string, godot::String>> queue; // (url, destination file), front = downloading
		godot::String main_file;
	};
	std::vector<PendingImport> imports;
	void finish_import(PendingImport &p);
	bool step_job(PendingImport &p); // a download finished; false when the job is done

	// Model library (Poly Haven, CC0): catalog fetched once, searched locally.
	struct LibraryAsset {
		std::string id, name, category;
		std::vector<std::string> tags;
		int64_t downloads = 0;
	};
	std::map<std::string, std::vector<LibraryAsset>> catalogs; // by kind: model, sky, ground
	ToolResult search_models(const nlohmann::json &a);
	nlohmann::json run_search(const nlohmann::json &a) const;
	// Starts fetching a library asset's files for p_purpose (model, sky, ground), or answers
	// at once when they are already on disk.
	ToolResult fetch_library(const nlohmann::json &a, const std::string &p_purpose);
	ToolResult finish_library(const nlohmann::json &a, const std::string &p_purpose, const godot::String &p_main);

	// Ground and lighting (world_environment.cpp)
	ToolResult set_environment(const nlohmann::json &a);
	nlohmann::json describe_environment() const;
	ToolResult apply_sky_hdri(const godot::String &p_file, const nlohmann::json &a);
	bool set_sky_panorama(const godot::Ref<godot::Texture2D> &p_texture, const nlohmann::json &a, std::string &r_error);

	// Images (world_images.cpp): picture files kept in images/ of the world folder, used as
	// textures, panels, skies, decals and sprites; load_world_image takes "images/x.png" or a resource path.
	static nlohmann::json image_tool_definitions();
	ToolResult import_image(const nlohmann::json &a);
	ToolResult list_images(const nlohmann::json &a);
	ToolResult add_image(const nlohmann::json &a);
	ToolResult apply_image(const nlohmann::json &a);
	ToolResult store_image(const godot::PackedByteArray &p_bytes, const godot::String &p_name_hint, const std::string &p_source, const nlohmann::json &a);
	void finish_image_download(PendingImport &p);
	godot::Ref<godot::Texture2D> load_world_image(const std::string &p_image, std::string &r_error) const;
	godot::String images_dir() const; // absolute
	godot::String images_res() const; // as a resource path
	ToolResult apply_ground_textures(const godot::String &p_dir, const nlohmann::json &a);
	godot::Node *scenery_node(const char *p_class, const char *p_name) const;
	// Fades the floor's edge into the sky and matches a gradient sky's ground to the floor.
	void blend_floor_into_sky();
	// Tops up light on the ground with a shadowless fill from above when the sun is low (WorldEnvironment/GroundFill).
	void update_ground_fill();
	// Copies a saved sky or sun onto the live one (other code holds pointers to those).
	void copy_scenery_into(godot::Node *p_saved, godot::Node *p_live) const;
	ToolResult import_library_model(const nlohmann::json &a);
	godot::String library_dir(const std::string &p_id) const;
	// World save/load (world_save.cpp)
	ToolResult save_world(const nlohmann::json &a);
	ToolResult load_world(const nlohmann::json &a);
	ToolResult new_world(const nlohmann::json &a);
	ToolResult list_worlds(const nlohmann::json &a);
	ToolResult world_notes(const nlohmann::json &a);
	bool write_save(const std::string &p_slug, const std::string &p_display, nlohmann::json &r_info, std::string &r_error);
	bool read_save(const std::string &p_slug, nlohmann::json &r_info, std::string &r_error);
	void clear_world(bool p_scenery);
	void merge_scenery(godot::Node *p_loaded);
	std::vector<godot::Node *> scenery_nodes() const;
	godot::Node *world_behaviors() const;
	nlohmann::json collect_behaviors() const;
	uint64_t world_signature() const;
	std::string find_save(const std::string &p_name, std::string &r_error) const;
	void autosave_tick(double p_delta);
	std::string current_world; // display name of the loaded/saved world, "" = unnamed
	std::string current_slug; // its save slot, "" = none yet (gets one on the first save)
	std::string unique_world_name(const std::string &p_base) const;
	bool save_into_slot(nlohmann::json &r_info, std::string &r_error); // the current world into its own slot
	void remember_last(const std::string &p_slug) const;
	std::string last_slug() const;
	void migrate_old_autosave();
	bool open_slot(const std::string &p_slug, nlohmann::json &r_info, std::string &r_error);
	std::string notes; // Claude's memory of this world (CLAUDE.md in the save folder)
	bool notes_unseen = false; // notes came from a load/restore and Claude has not been shown them yet
	std::vector<godot::Node *> blank_scenery; // copies of the starting sky/sun/floor, for new_world
	bool restore_pending = false;
	bool exited = false;
	bool saving_enabled = true;
	double autosave_timer = 0.0;
	uint64_t saved_signature = 0;
	godot::Ref<godot::Shader> ring_shader; // floor/Horizon: floor fading into the sky (world_environment.cpp)
	uint64_t change_count = 0; // tool calls that may have changed the world, part of world_signature()

	// Physics (world_physics.cpp): add_physics fits shapes on a worker thread and answers
	// once they are added on the main thread.
	struct PhysicsMesh {
		godot::Transform3D xform; // mesh space -> body space
		std::vector<godot::Vector3> vertices; // triangle list
	};
	struct PhysicsShapes {
		struct Part {
			std::string kind; // box, sphere, capsule, cylinder, convex, exact
			godot::Vector3 center, size;
			double radius = 0.0, height = 0.0;
			std::vector<godot::Vector3> points; // hull points, or triangles for exact
		};
		std::vector<Part> parts;
		std::string error, note;
		double worker_ms = 0.0;
	};
	struct PhysicsJob {
		uint64_t token = 0;
		uint64_t object = 0; // instance id of the top-level object
		nlohmann::json args;
		std::future<PhysicsShapes> result;
	};
	std::vector<PhysicsJob> physics_jobs;
	ToolResult add_physics(const nlohmann::json &a);
	static PhysicsShapes fit_physics_shapes(std::vector<PhysicsMesh> p_meshes, std::string p_shape, int p_detail);
	ToolResult finish_physics(PhysicsJob &p_job);
	godot::Node3D *become_body(godot::Node3D *p_top, const godot::String &p_class);
	void physics_tick();

	ToolResult defer_download(const std::string &p_url, PendingImport::Kind p_kind, const nlohmann::json &a);
	uint64_t next_token = 1;

	// What the head (0), left hand (1) and right hand (2) are aimed at, logged after a short dwell.
	struct Target {
		godot::String candidate;
		double held = 0.0;
		godot::String logged;
		nlohmann::json hit;
	};
	Target targets[3];
	double sample_timer = 0.0;

	// Grabbing objects with grip (world_grab.cpp). One held object per hand (0 left, 1 right).
	struct Held {
		uint64_t object = 0; // instance id of the top-level object under Objects, 0 = nothing held
		godot::Transform3D offset; // object relative to the hand
		godot::Vector3 start, last, velocity;
		bool rigid = false, was_frozen = false;
		int64_t turn = -1; // the undo turn this grab opened, -1 = it joined one already open
		std::string how; // "touching" or "pointing"
	};
	Held held[2];
	void grab_tick(double p_delta);
	godot::Node3D *grab_target(int p_hand, const godot::Transform3D &p_hand_t, std::string &r_how) const;
	void grab_release(int p_hand);
	godot::Transform3D grab_hand_transform(int p_hand) const;
};

} // namespace wordspace
