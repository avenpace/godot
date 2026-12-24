#include "GDLibrary.h"
#include "godot_compat.h"
#include "EffekseerSystem.h"
#include "EffekseerEffect.h"
#include "EffekseerResource.h"
#include "EffekseerEmitter3D.h"
#include "EffekseerEmitter2D.h"

using namespace godot;

void effekseer_initialize(ModuleInitializationLevel p_level)
{
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}

	ClassDB::register_class<EffekseerSystem>();
	ClassDB::register_class<EffekseerEffect>();
	ClassDB::register_class<EffekseerResource>();
	ClassDB::register_class<EffekseerEmitter3D>();
	ClassDB::register_class<EffekseerEmitter2D>();

	auto system = memnew(EffekseerSystem());
	Engine::get_singleton()->add_singleton(Engine::Singleton("EffekseerSystem", system));
}

void effekseer_terminate(ModuleInitializationLevel p_level)
{
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}

	Engine::get_singleton()->remove_singleton("EffekseerSystem");
	if (auto system = EffekseerSystem::get_singleton()) {
		memdelete(system);
	}
}

void effekseer_startup()
{
	if (auto system = EffekseerSystem::get_singleton()) {
		system->startup();
	}
}

void effekseer_shutdown()
{
	if (auto system = EffekseerSystem::get_singleton()) {
		system->shutdown();
	}
}
