#include "behavior.h"

#include "behavior_host.h"

#include <godot_cpp/classes/box_mesh.hpp>
#include <godot_cpp/classes/capsule_mesh.hpp>
#include <godot_cpp/classes/cylinder_mesh.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/plane_mesh.hpp>
#include <godot_cpp/classes/prism_mesh.hpp>
#include <godot_cpp/classes/sphere_mesh.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/timer.hpp>
#include <godot_cpp/classes/torus_mesh.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/worker_thread_pool.hpp>
#include <godot_cpp/variant/callable_method_pointer.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace godot {

void Behavior::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_behavior_id", "id"), &Behavior::set_behavior_id);
	ClassDB::bind_method(D_METHOD("get_behavior_id"), &Behavior::get_behavior_id);
	ClassDB::bind_method(D_METHOD("set_script_path", "path"), &Behavior::set_script_path);
	ClassDB::bind_method(D_METHOD("get_script_path"), &Behavior::get_script_path);
	ClassDB::bind_method(D_METHOD("set_params", "params"), &Behavior::set_params);
	ClassDB::bind_method(D_METHOD("get_params"), &Behavior::get_params);
	ClassDB::bind_method(D_METHOD("set_enabled", "enabled"), &Behavior::set_enabled);
	ClassDB::bind_method(D_METHOD("is_enabled"), &Behavior::is_enabled);
	ClassDB::bind_method(D_METHOD("get_target"), &Behavior::get_target);
	ClassDB::bind_method(D_METHOD("get_elapsed"), &Behavior::get_elapsed);
	ClassDB::bind_method(D_METHOD("spawn_shape", "shape", "size", "color"), &Behavior::spawn_shape, DEFVAL(Vector3(0.3, 0.3, 0.3)), DEFVAL(Color(0.9, 0.9, 0.9)));
	ClassDB::bind_method(D_METHOD("after", "seconds"), &Behavior::after);
	ClassDB::bind_method(D_METHOD("run_in_background", "work", "done"), &Behavior::run_in_background, DEFVAL(Callable()));
	ClassDB::bind_method(D_METHOD("background_busy"), &Behavior::background_busy);
	ClassDB::bind_method(D_METHOD("background_cancelled"), &Behavior::background_cancelled);
	ClassDB::bind_method(D_METHOD("user_head"), &Behavior::user_head);
	ClassDB::bind_method(D_METHOD("user_hand", "side"), &Behavior::user_hand);
	ClassDB::bind_method(D_METHOD("find_object", "id"), &Behavior::find_object);
	ClassDB::bind_method(D_METHOD("list_objects"), &Behavior::list_objects);
	ClassDB::bind_method(D_METHOD("note", "text"), &Behavior::note);
	ClassDB::bind_method(D_METHOD("log_event", "type", "data"), &Behavior::log_event, DEFVAL(Dictionary()));
	ClassDB::bind_method(D_METHOD("is_pressed", "button", "hand"), &Behavior::is_pressed, DEFVAL("trigger"), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("just_pressed", "button", "hand"), &Behavior::just_pressed, DEFVAL("trigger"), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("just_released", "button", "hand"), &Behavior::just_released, DEFVAL("trigger"), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("get_value", "button", "hand"), &Behavior::get_value, DEFVAL("trigger"), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("get_stick", "hand"), &Behavior::get_stick, DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("aim_ray", "hand"), &Behavior::aim_ray, DEFVAL("right"));
	ClassDB::bind_method(D_METHOD("aim_hit", "hand", "max_distance"), &Behavior::aim_hit, DEFVAL("right"), DEFVAL(20.0));
	ClassDB::bind_method(D_METHOD("is_pointing_at", "node", "hand"), &Behavior::is_pointing_at, DEFVAL(Variant()), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("pointing_hand", "node", "hand"), &Behavior::pointing_hand, DEFVAL(Variant()), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("clicked", "node", "button", "hand"), &Behavior::clicked, DEFVAL(Variant()), DEFVAL("trigger"), DEFVAL("any"));
	ClassDB::bind_method(D_METHOD("rumble", "hand", "strength", "seconds"), &Behavior::rumble, DEFVAL("any"), DEFVAL(0.5), DEFVAL(0.1));

	// Storage only: kept by duplicate() (undo snapshots), hidden from the inspector.
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "behavior_id", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_behavior_id", "get_behavior_id");
	ADD_PROPERTY(PropertyInfo(Variant::STRING, "script_path", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_script_path", "get_script_path");
	ADD_PROPERTY(PropertyInfo(Variant::DICTIONARY, "params", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_params", "get_params");
	ADD_PROPERTY(PropertyInfo(Variant::BOOL, "enabled", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_enabled", "is_enabled");
	ADD_PROPERTY(PropertyInfo(Variant::OBJECT, "target", PROPERTY_HINT_NODE_TYPE, "Node3D", PROPERTY_USAGE_NONE), "", "get_target");
	ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "elapsed", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_NONE), "", "get_elapsed");
}

void Behavior::_enter_tree() {
	if (Engine::get_singleton()->is_editor_hint()) {
		return;
	}
	set_process_mode(enabled ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		h->register_behavior(this);
	}
}

void Behavior::_exit_tree() {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		h->unregister_behavior(this);
	}
}

void BehaviorTask::run() {
	uint64_t t0 = Time::get_singleton()->get_ticks_usec();
	result = work.call();
	usec = (double)(Time::get_singleton()->get_ticks_usec() - t0);
	finished.store(true);
}

void Behavior::_notification(int p_what) {
	if (p_what == NOTIFICATION_PREDELETE) {
		// The work may be running this behavior's script code: it must end before the instance goes.
		wait_for_tasks();
	}
}

void Behavior::wait_for_tasks() {
	if (tasks.empty()) {
		return;
	}
	bg_cancelled.store(true);
	BehaviorHost *h = BehaviorHost::get_singleton();
	if (h) {
		h->set_waiting_for(this, true); // a background loop that never ends shows up as a hang of this script
	}
	for (Ref<BehaviorTask> &t : tasks) {
		if (t->pool_id >= 0) {
			WorkerThreadPool::get_singleton()->wait_for_task_completion(t->pool_id);
		}
	}
	if (h) {
		h->set_waiting_for(this, false);
	}
	tasks.clear();
}

int64_t Behavior::run_in_background(const Callable &p_work, const Callable &p_done) {
	if (!p_work.is_valid()) {
		UtilityFunctions::push_error("run_in_background: work is not a valid function");
		return 0;
	}
	if ((int)tasks.size() >= MAX_BACKGROUND_TASKS) {
		UtilityFunctions::push_error(vformat("run_in_background: this behavior already has %d tasks running; wait for one to finish (background_busy())", MAX_BACKGROUND_TASKS));
		return 0;
	}
	bg_cancelled.store(false);
	Ref<BehaviorTask> t;
	t.instantiate();
	t->work = p_work;
	t->done = p_done;
	t->id = ++task_counter;
	tasks.push_back(t);
	// Low priority: the engine's own threaded work (physics, rendering, loading) goes first.
	t->pool_id = WorkerThreadPool::get_singleton()->add_task(callable_mp(t.ptr(), &BehaviorTask::run), false,
			"behavior " + get_behavior_id());
	return t->id;
}

void Behavior::set_enabled(bool p_enabled) {
	enabled = p_enabled;
	if (is_inside_tree()) {
		set_process_mode(enabled ? PROCESS_MODE_INHERIT : PROCESS_MODE_DISABLED);
	}
}

Node3D *Behavior::get_target() const {
	return Object::cast_to<Node3D>(get_parent());
}

MeshInstance3D *Behavior::spawn_shape(const String &p_shape, const Vector3 &p_size, const Color &p_color) {
	Ref<Mesh> mesh;
	const String s = p_shape.to_lower();
	if (s == "sphere") {
		Ref<SphereMesh> m;
		m.instantiate();
		m->set_radius(p_size.x * 0.5);
		m->set_height(p_size.y);
		mesh = m;
	} else if (s == "cylinder") {
		Ref<CylinderMesh> m;
		m.instantiate();
		m->set_top_radius(p_size.x * 0.5);
		m->set_bottom_radius(p_size.x * 0.5);
		m->set_height(p_size.y);
		mesh = m;
	} else if (s == "capsule") {
		Ref<CapsuleMesh> m;
		m.instantiate();
		m->set_radius(p_size.x * 0.5);
		m->set_height(p_size.y);
		mesh = m;
	} else if (s == "cone") {
		Ref<CylinderMesh> m;
		m.instantiate();
		m->set_top_radius(0.0);
		m->set_bottom_radius(p_size.x * 0.5);
		m->set_height(p_size.y);
		mesh = m;
	} else if (s == "torus") {
		Ref<TorusMesh> m;
		m.instantiate();
		m->set_outer_radius(p_size.x * 0.5);
		m->set_inner_radius(p_size.x * 0.5 - p_size.y);
		mesh = m;
	} else if (s == "plane") {
		Ref<PlaneMesh> m;
		m.instantiate();
		m->set_size(Vector2(p_size.x, p_size.z));
		mesh = m;
	} else if (s == "prism") {
		Ref<PrismMesh> m;
		m.instantiate();
		m->set_size(p_size);
		mesh = m;
	} else {
		Ref<BoxMesh> m;
		m.instantiate();
		m->set_size(p_size);
		mesh = m;
	}
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_mesh(mesh);
	Ref<StandardMaterial3D> mat;
	mat.instantiate();
	mat->set_albedo(p_color);
	if (p_color.a < 1.0) {
		mat->set_transparency(BaseMaterial3D::TRANSPARENCY_ALPHA);
	}
	mi->set_material_override(mat);
	add_child(mi);
	return mi;
}

Signal Behavior::after(double p_seconds) {
	// A one-shot Timer child, so it pauses with the behavior and dies with it.
	Timer *t = memnew(Timer);
	t->set_one_shot(true);
	t->set_wait_time(MAX(p_seconds, 0.001));
	t->set_autostart(true);
	add_child(t);
	t->connect("timeout", Callable(t, "queue_free"), Object::CONNECT_ONE_SHOT | Object::CONNECT_DEFERRED);
	return Signal(t, "timeout");
}

Transform3D Behavior::user_head() const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	return h ? h->head_transform() : Transform3D();
}

Transform3D Behavior::user_hand(const String &p_side) const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	return h ? h->hand_transform(p_side) : Transform3D();
}

Node3D *Behavior::find_object(const String &p_id) const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	return h ? h->find_object(p_id) : nullptr;
}

Array Behavior::list_objects() const {
	BehaviorHost *h = BehaviorHost::get_singleton();
	return h ? h->list_objects() : Array();
}

void Behavior::note(const String &p_text) {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		h->add_note(this, p_text);
	}
}

void Behavior::log_event(const String &p_type, const Dictionary &p_data) {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		Dictionary d = p_data.duplicate();
		d["behavior_id"] = behavior_id;
		h->log_event(p_type, d);
	}
}

// --- controller input ---------------------------------------------------

#define HOST_OR(fallback)                         \
	BehaviorHost *h = BehaviorHost::get_singleton(); \
	if (!h) {                                     \
		return fallback;                          \
	}

bool Behavior::is_pressed(const String &p_button, const String &p_hand) const {
	HOST_OR(false);
	if (!h->behavior_may_read(p_button)) {
		return false; // edit mode: the builder owns this button
	}
	return h->input_pressed(p_button, p_hand);
}

bool Behavior::just_pressed(const String &p_button, const String &p_hand) const {
	HOST_OR(false);
	if (!h->behavior_may_read(p_button)) {
		return false; // edit mode: the builder owns this button
	}
	return h->input_just_pressed(p_button, p_hand);
}

bool Behavior::just_released(const String &p_button, const String &p_hand) const {
	HOST_OR(false);
	if (!h->behavior_may_read(p_button)) {
		return false; // edit mode: the builder owns this button
	}
	return h->input_just_released(p_button, p_hand);
}

double Behavior::get_value(const String &p_button, const String &p_hand) const {
	HOST_OR(0.0);
	if (!h->behavior_may_read(p_button)) {
		return 0.0; // edit mode: the builder owns this button
	}
	return h->input_value(p_button, p_hand);
}

Vector2 Behavior::get_stick(const String &p_hand) const {
	HOST_OR(Vector2());
	if (!h->play_mode) {
		return Vector2(); // edit mode: the sticks move the user around
	}
	return h->input_stick(p_hand);
}

Dictionary Behavior::aim_ray(const String &p_hand) const {
	HOST_OR(Dictionary());
	return h->aim_ray(p_hand);
}

Dictionary Behavior::aim_hit(const String &p_hand, double p_max_distance) const {
	HOST_OR(Dictionary());
	return h->aim_hit(p_hand, p_max_distance);
}

String Behavior::pointing_hand(Node3D *p_node, const String &p_hand) const {
	HOST_OR(String());
	return h->pointing_hand(p_node ? p_node : get_target(), p_hand);
}

bool Behavior::is_pointing_at(Node3D *p_node, const String &p_hand) const {
	return !pointing_hand(p_node, p_hand).is_empty();
}

bool Behavior::clicked(Node3D *p_node, const String &p_button, const String &p_hand) const {
	HOST_OR(false);
	if (!h->behavior_may_read(p_button)) {
		return false;
	}
	Node3D *node = p_node ? p_node : get_target();
	// A press counts for the hand that pressed it, and only if that hand points at the node.
	for (const char *side : { "left", "right" }) {
		String hand = side;
		if (p_hand != "any" && !p_hand.to_lower().begins_with(hand.left(1))) {
			continue;
		}
		if (h->input_just_pressed(p_button, hand) && !h->pointing_hand(node, hand).is_empty()) {
			return true;
		}
	}
	return false;
}

void Behavior::rumble(const String &p_hand, double p_strength, double p_seconds) {
	if (BehaviorHost *h = BehaviorHost::get_singleton()) {
		h->rumble(p_hand, p_strength, p_seconds);
	}
}

} // namespace godot
