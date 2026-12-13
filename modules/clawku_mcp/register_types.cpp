/**************************************************************************/
/*  register_types.cpp                                                    */
/**************************************************************************/

#include "register_types.h"

#include "clawku_mcp.h"

#include "scene/main/scene_tree.h"

static ClawkuMCP *clawku_mcp = nullptr;

static void _clawku_mcp_idle() {
	if (clawku_mcp) {
		clawku_mcp->poll();
	}
}

void initialize_clawku_mcp_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
	clawku_mcp = memnew(ClawkuMCP);
	SceneTree::add_idle_callback(_clawku_mcp_idle);
}

void uninitialize_clawku_mcp_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE || !clawku_mcp) {
		return;
	}
	memdelete(clawku_mcp);
	clawku_mcp = nullptr;
}
