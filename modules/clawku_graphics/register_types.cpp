/**************************************************************************/
/*  register_types.cpp                                                    */
/**************************************************************************/

#include "register_types.h"

#include "clawku_graphics.h"

#include "core/config/engine.h"
#include "core/object/class_db.h"

static ClawkuGraphics *clawku_graphics = nullptr;

void initialize_clawku_graphics_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_CLASS(ClawkuGraphics);
	clawku_graphics = memnew(ClawkuGraphics);
	Engine::get_singleton()->add_singleton(Engine::Singleton("ClawkuGraphics", clawku_graphics));
}

void uninitialize_clawku_graphics_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE || !clawku_graphics) {
		return;
	}
	Engine::get_singleton()->remove_singleton("ClawkuGraphics");
	memdelete(clawku_graphics);
	clawku_graphics = nullptr;
}
