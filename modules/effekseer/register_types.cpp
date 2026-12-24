// Effekseer (https://github.com/effekseer/Effekseer, MIT) with its Godot binding
// (https://github.com/effekseer/EffekseerForGodot4, MIT), built into the engine instead of loaded as an extension.
//
// What the extension's editor scripts did is done here natively: effect files (.efkefc) and what they refer to
// (.efkmat, .efkmodel, .efkcurve) are loaded straight from the project by a resource loader, and the system starts
// with the first emitter that enters the tree.

#include "register_types.h"

#include "src/EffekseerEffect.h"
#include "src/EffekseerResource.h"
#include "src/GDLibrary.h"

#include "core/io/resource_loader.h"
#include "scene/main/scene_tree.h"
#include "scene/main/window.h"

void effekseer_initialize(ModuleInitializationLevel p_level);
void effekseer_terminate(ModuleInitializationLevel p_level);
void effekseer_startup();
void effekseer_shutdown();

static bool effekseer_started = false;

void effekseer_ensure_started() {
	if (effekseer_started || !SceneTree::get_singleton() || !SceneTree::get_singleton()->get_root()) {
		return;
	}
	effekseer_started = true;
	effekseer_startup();
}

class ResourceFormatLoaderEffekseer : public ResourceFormatLoader {
	GDSOFTCLASS(ResourceFormatLoaderEffekseer, ResourceFormatLoader);

public:
	virtual Ref<Resource> load(const String &p_path, const String &p_original_path = "", Error *r_error = nullptr, bool p_use_sub_threads = false, float *r_progress = nullptr, CacheMode p_cache_mode = CACHE_MODE_REUSE) override {
		if (r_error) {
			*r_error = ERR_FILE_CANT_OPEN;
		}
		if (!FileAccess::exists(p_path)) {
			return Ref<Resource>();
		}
		Ref<Resource> out;
		if (p_path.get_extension().to_lower() == "efkefc") {
			Ref<godot::EffekseerEffect> effect;
			effect.instantiate();
			effect->import(p_path, true);
			if (effect->get_data_bytes().is_empty()) {
				return Ref<Resource>();
			}
			out = effect;
		} else {
			Ref<godot::EffekseerResource> resource;
			resource.instantiate();
			resource->load(p_path);
			if (resource->get_data_bytes().is_empty()) {
				return Ref<Resource>();
			}
			out = resource;
		}
		if (r_error) {
			*r_error = OK;
		}
		return out;
	}
	virtual void get_recognized_extensions(List<String> *p_extensions) const override {
		p_extensions->push_back("efkefc");
		p_extensions->push_back("efkmat");
		p_extensions->push_back("efkmodel");
		p_extensions->push_back("efkcurve");
	}
	virtual bool handles_type(const String &p_type) const override {
		return p_type == "Resource" || p_type == "EffekseerEffect" || p_type == "EffekseerResource";
	}
	virtual String get_resource_type(const String &p_path) const override {
		const String ext = p_path.get_extension().to_lower();
		if (ext == "efkefc") {
			return "EffekseerEffect";
		}
		return (ext == "efkmat" || ext == "efkmodel" || ext == "efkcurve") ? "EffekseerResource" : "";
	}
};

static Ref<ResourceFormatLoaderEffekseer> effekseer_loader;

void initialize_effekseer_module(ModuleInitializationLevel p_level) {
	effekseer_initialize(p_level);
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		effekseer_loader.instantiate();
		ResourceLoader::add_resource_format_loader(effekseer_loader);
	}
}

void uninitialize_effekseer_module(ModuleInitializationLevel p_level) {
	if (p_level == MODULE_INITIALIZATION_LEVEL_SCENE) {
		ResourceLoader::remove_resource_format_loader(effekseer_loader);
		effekseer_loader.unref();
		if (effekseer_started) {
			effekseer_shutdown();
			effekseer_started = false;
		}
	}
	effekseer_terminate(p_level);
}
