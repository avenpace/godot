/**************************************************************************/
/*  clawku_world.h                                                        */
/**************************************************************************/

#pragma once

#include "core/variant/dictionary.h"
#include "scene/3d/node_3d.h"

// Builds a scene's "world" (terrain, voxel ground, physics bodies, navigation and walkers) under p_root, which must
// not be in the tree yet. p_slot_materials maps a material slot to its Material, p_material_specs to its description.
// Returns what each section measured; what could not be made is added to r_notes. See clawku_world.cpp.
Dictionary clawku_build_world(Node3D *p_root, const String &p_name, const Dictionary &p_world, const Dictionary &p_slot_materials, const Dictionary &p_material_specs, Array &r_notes);
