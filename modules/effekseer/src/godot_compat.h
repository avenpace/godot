// Every engine header the Effekseer binding needs, in one place. The binding was written for godot-cpp, where
// engine types live in namespace godot; here they are the engine's own, made visible under that name too.
#pragma once

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/resource.h"
#include "core/io/resource_loader.h"
#include "core/math/projection.h"
#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "core/object/object.h"
#include "core/object/ref_counted.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/string/print_string.h"
#include "core/variant/typed_array.h"
#include "core/variant/variant.h"
#include "core/variant/variant_utility.h"
#include "modules/register_module_types.h"
#include "scene/2d/camera_2d.h"
#include "scene/2d/node_2d.h"
#include "scene/3d/camera_3d.h"
#include "scene/3d/visual_instance_3d.h"
#include "scene/main/node.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "scene/resources/3d/primitive_meshes.h"
#include "scene/resources/3d/world_3d.h"
#include "scene/resources/audio/audio_stream.h"
#include "scene/resources/image_texture.h"
#include "scene/resources/mesh.h"
#include "scene/resources/texture.h"
#include "scene/resources/world_2d.h"
#include "servers/audio/audio_server.h"
#include "servers/rendering/rendering_server.h"

namespace godot {
using ::AudioStream;
using ::Callable;
using ::Color;
using ::Dictionary;
using ::Image;
using ::Node2D;
using ::Object;
using ::PackedByteArray;
using ::PackedFloat32Array;
using ::Projection;
using ::ProjectSettings;
using ::QuadMesh;
using ::Ref;
using ::RefCounted;
using ::RenderingServer;
using ::Resource;
using ::ResourceLoader;
using ::RibbonTrailMesh;
using ::RID;
using ::Script;
using ::String;
using ::Texture2D;
using ::Transform2D;
using ::Transform3D;
using ::TypedArray;
using ::Variant;
using ::Vector2;
using ::Vector2i;
using ::Vector3;
using ::Vector4;
using ::Vector4i;
using ::VisualInstance3D;

// The engine's loader is static functions; godot-cpp's is a singleton.
struct ResourceLoaderCompat {
	Ref<Resource> load(const String &p_path, const String &p_type_hint = "") { return ResourceLoader::load(p_path, p_type_hint); }
	static ResourceLoaderCompat *get_singleton() {
		static ResourceLoaderCompat singleton;
		return &singleton;
	}
};

// godot-cpp's helper for the global-scope functions.
struct UtilityFunctions {
	template <typename... Args>
	static void print(const Args &...p_args) { print_line(p_args...); }
	template <typename... Args>
	static void printerr(const Args &...p_args) {
		Variant args[] = { Variant(p_args)... };
		print_error(stringify_variants(Span(args, sizeof...(p_args))));
	}
	static void push_error(const String &p_text) { ERR_PRINT(p_text); }
	static void push_warning(const String &p_text) { WARN_PRINT(p_text); }
};
} // namespace godot
