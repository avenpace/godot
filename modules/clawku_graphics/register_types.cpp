/**************************************************************************/
/*  register_types.cpp                                                    */
/**************************************************************************/

#include "register_types.h"

#include "clawku_screen_pass.h"
#include "clawku_world_nodes.h"

#ifdef TOOLS_ENABLED
#include "clawku_graphics.h"
#endif

#include "core/config/engine.h"
#include "core/object/class_db.h"

#ifdef TOOLS_ENABLED
static ClawkuGraphics *clawku_graphics = nullptr;
#endif

void initialize_clawku_graphics_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	GDREGISTER_CLASS(ClawkuScreenPass);
	GDREGISTER_CLASS(ClawkuVoxelEdits);
	GDREGISTER_CLASS(ClawkuCrowdAgent);
#ifdef TOOLS_ENABLED
	GDREGISTER_CLASS(ClawkuGraphics);
	clawku_graphics = memnew(ClawkuGraphics);
	Engine::get_singleton()->add_singleton(Engine::Singleton("ClawkuGraphics", clawku_graphics));
#endif
}

void uninitialize_clawku_graphics_module(ModuleInitializationLevel p_level) {
#ifdef TOOLS_ENABLED
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE || !clawku_graphics) {
		return;
	}
	Engine::get_singleton()->remove_singleton("ClawkuGraphics");
	memdelete(clawku_graphics);
	clawku_graphics = nullptr;
#endif
}
