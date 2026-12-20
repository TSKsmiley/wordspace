#include "register_types.h"

#include "behavior.h"
#include "behavior_host.h"
#include "devlog_godot.h"
#include "image_loader.h"
#include "prefabs.h"
#include "wordspace.h"

#include <gdextension_interface.h>
#include <godot_cpp/core/defs.hpp>
#include <godot_cpp/godot.hpp>

using namespace godot;

void initialize_wordspace_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_INTERNAL_CLASS(BehaviorTask);
	GDREGISTER_CLASS(Behavior);
	GDREGISTER_CLASS(BehaviorErrorLogger);
	GDREGISTER_INTERNAL_CLASS(DevLogLogger);
	GDREGISTER_CLASS(Prefab);
	GDREGISTER_CLASS(PrefabPushButton);
	GDREGISTER_CLASS(PrefabToggle);
	GDREGISTER_CLASS(PrefabSlider);
	GDREGISTER_CLASS(PrefabLever);
	GDREGISTER_CLASS(PrefabTV);
	GDREGISTER_CLASS(PrefabPowerButton);
	GDREGISTER_CLASS(PrefabMovement);
	GDREGISTER_CLASS(PrefabTeleport);
	GDREGISTER_CLASS(Wordspace);
	GDREGISTER_INTERNAL_CLASS(ImageFileLoader);
	ImageFileLoader::install(); // load() of PNG/JPG/... files outside res://
}

void uninitialize_wordspace_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		ImageFileLoader::uninstall();
	}
}

extern "C" {
GDExtensionBool GDE_EXPORT wordspace_library_init(GDExtensionInterfaceGetProcAddress p_get_proc_address,
		const GDExtensionClassLibraryPtr p_library, GDExtensionInitialization *r_initialization) {
	GDExtensionBinding::InitObject init_obj(p_get_proc_address, p_library, r_initialization);
	init_obj.register_initializer(initialize_wordspace_module);
	init_obj.register_terminator(uninitialize_wordspace_module);
	init_obj.set_minimum_library_initialization_level(MODULE_INITIALIZATION_LEVEL_SCENE);
	return init_obj.init();
}
}
