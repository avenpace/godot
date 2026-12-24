/**************************************************************************/
/*  clawku_mcp_editor.cpp                                                 */
/*  The editor's tools: the project's files and scripts, the open scene's */
/*  nodes (every change goes through the editor's undo history), saving,  */
/*  playing and stopping the game, screenshots, the editor's log.         */
/**************************************************************************/

#ifdef TOOLS_ENABLED

#include "clawku_mcp.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/resource.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/class_db.h"
#include "core/object/editor_language.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/version.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "editor/file_system/editor_file_system.h"
#include "editor/plugins/editor_plugin.h"
#include "scene/2d/node_2d.h"
#include "scene/3d/mesh_instance_3d.h"
#include "scene/3d/node_3d.h"
#include "scene/3d/skeleton_3d.h"
#include "scene/animation/animation_player.h"
#include "scene/animation/animation_tree.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/resources/packed_scene.h"

using namespace ClawkuMCPUtil;

static EditorInterface *_ei() {
	return EditorInterface::get_singleton();
}

static Node *_root() {
	return _ei()->get_edited_scene_root();
}

static Node *_node(const String &p_path) {
	Node *root = _root();
	if (!root) {
		return nullptr;
	}
	if (p_path.is_empty() || p_path == ".") {
		return root;
	}
	return root->get_node_or_null(NodePath(p_path));
}

static Dictionary _no_scene() {
	return fail("No scene is open: call open_scene first.");
}

// ------------------------------------------------------------------ project
static String _revision(Node *p_root) {
	if (!p_root) {
		return String();
	}
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	const auto &history = ur->get_or_create_history(ur->get_history_id_for_object(p_root));
	return itos(p_root->get_instance_id()) + ":" + itos(history.undo_redo->get_version()) + ":" +
			(history.undo_stack.is_empty() ? String("0") : String::num(history.undo_stack.back()->get().timestamp, 6));
}

static bool _has_unsaved_work() {
	if (EditorNode::has_unsaved_changes()) {
		return true;
	}
	EditorData &data = EditorNode::get_editor_data();
	for (int i = 0; i < data.get_edited_scene_count(); i++) {
		if (EditorNode::get_singleton()->is_scene_unsaved(i)) {
			return true;
		}
	}
	for (int i = 0; i < data.get_editor_plugin_count(); i++) {
		if (!data.get_editor_plugin(i)->get_unsaved_status().is_empty()) {
			return true;
		}
	}
	return false;
}

static Dictionary _workspace_close(const Dictionary &p_args) {
	if (!OS::get_singleton()->has_environment("CLAWKU_MCP_WORKSPACE")) {
		return fail("Only a Studio workspace can be closed here.");
	}
	if (_ei()->is_playing_scene() || EditorFileSystem::get_singleton()->is_scanning() || _has_unsaved_work()) {
		return fail("Stop play, wait for import and save all scenes and scripts before closing.");
	}
	// Check and quit in the same editor iteration. Never terminate from the idle reaper.
	SceneTree::get_singleton()->quit();
	Dictionary d;
	d["closing"] = true;
	return d;
}

static Dictionary _editor_state(const Dictionary &p_args) {
	Dictionary d;
	d["project"] = ProjectSettings::get_singleton()->globalize_path("res://");
	d["name"] = GLOBAL_GET("application/config/name");
	d["main_scene"] = GLOBAL_GET("application/run/main_scene");
	d["godot"] = GODOT_VERSION_FULL_CONFIG;
	d["open_scenes"] = _ei()->get_open_scenes();
	Node *root = _root();
	d["current_scene"] = root ? root->get_scene_file_path() : String();
	d["revision"] = _revision(root);
	d["can_undo"] = EditorUndoRedoManager::get_singleton()->has_undo();
	d["can_redo"] = EditorUndoRedoManager::get_singleton()->has_redo();
	d["unsaved_work"] = _has_unsaved_work();
	d["unsaved"] = root ? EditorUndoRedoManager::get_singleton()->is_history_unsaved(EditorUndoRedoManager::get_singleton()->get_history_id_for_object(root)) : false;
	d["playing"] = _ei()->is_playing_scene();
	d["game_port"] = ClawkuMCP::get_singleton()->get_game_port();
	d["scanning"] = EditorFileSystem::get_singleton()->is_scanning();
	ClawkuMCP *m = ClawkuMCP::get_singleton();
	{
		MutexLock lock(m->logger->mutex);
		d["errors"] = (int64_t)m->logger->errors;
		d["log_seq"] = (int64_t)(m->logger->next_seq - 1);
	}
	return d;
}

static void _list(const String &p_dir, const PackedStringArray &p_ext, Array &r_out, int p_limit) {
	Ref<DirAccess> da = DirAccess::open(p_dir);
	if (da.is_null() || r_out.size() >= p_limit) {
		return;
	}
	da->list_dir_begin();
	for (String f = da->get_next(); !f.is_empty() && r_out.size() < p_limit; f = da->get_next()) {
		if (f.begins_with(".")) {
			continue;
		}
		String path = p_dir.path_join(f);
		if (da->current_is_dir()) {
			if (FileAccess::exists(path.path_join(".gdignore"))) {
				continue;
			}
			_list(path, p_ext, r_out, p_limit);
		} else if (!f.ends_with(".import") && !f.ends_with(".uid") && (p_ext.is_empty() || p_ext.has(f.get_extension().to_lower()))) {
			r_out.push_back(path);
		}
	}
	da->list_dir_end();
}

static Dictionary _list_files(const Dictionary &p_args) {
	String dir = p_args.get("dir", "res://");
	if (!dir.begins_with("res://") || dir.contains("..")) {
		return fail("dir must be inside res://");
	}
	PackedStringArray ext;
	Array want = p_args.get("extensions", Array());
	for (int i = 0; i < want.size(); i++) {
		ext.push_back(String(want[i]).trim_prefix(".").to_lower());
	}
	Array out;
	int limit = int(p_args.get("limit", 2000));
	_list(dir, ext, out, limit);
	Dictionary d;
	d["files"] = out;
	d["truncated"] = out.size() >= limit;
	return d;
}

static Dictionary _read_file(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	if (!path.begins_with("res://") || path.contains("..")) {
		return fail("path must be inside res://");
	}
	if (!FileAccess::exists(path)) {
		return fail("No such file: " + path);
	}
	Ref<FileAccess> f = FileAccess::open(path, FileAccess::READ);
	if (f.is_null()) {
		return fail("Cannot read " + path);
	}
	if (f->get_length() > 512 * 1024) {
		return fail("Too big to read as text (" + itos(f->get_length()) + " bytes).");
	}
	Dictionary d;
	d["path"] = path;
	d["content"] = f->get_as_utf8_string();
	return d;
}

static Dictionary _check_source(const String &p_path, const String &p_source) {
	ScriptLanguage *lang = ScriptServer::get_language_for_extension(p_path.get_extension());
	if (!lang || !lang->get_editor_language()) {
		return fail("No script language for ." + p_path.get_extension());
	}
	List<EditorLanguage::ScriptError> errors;
	List<EditorLanguage::Warning> warnings;
	bool ok = lang->get_editor_language()->validate(p_source, p_path, &errors, &warnings, nullptr, nullptr);
	Array errs;
	for (const EditorLanguage::ScriptError &e : errors) {
		Dictionary d;
		d["file"] = e.path.is_empty() ? p_path : e.path;
		d["line"] = e.start_line;
		d["column"] = e.start_column;
		d["message"] = e.message;
		errs.push_back(d);
	}
	Array warns;
	for (const EditorLanguage::Warning &w : warnings) {
		Dictionary d;
		d["line"] = w.start_line;
		d["code"] = w.string_code;
		d["message"] = w.message;
		warns.push_back(d);
	}
	Dictionary d;
	d["path"] = p_path;
	d["ok"] = ok && errs.is_empty();
	d["errors"] = errs;
	d["warnings"] = warns;
	return d;
}

// ---- native graphics (modules/clawku_graphics): raw mesh buffers in, engine resources and the compiler's verdict out
static Object *_graphics() {
	return Engine::get_singleton()->has_singleton("ClawkuGraphics") ? Engine::get_singleton()->get_singleton_object("ClawkuGraphics") : nullptr;
}

static Dictionary _check_shader(const Dictionary &p_args) {
	Object *g = _graphics();
	if (!g) {
		return fail("This build has no native graphics module.");
	}
	String path = p_args.get("path", "");
	String source = p_args.get("source", "");
	if (!p_args.has("source")) {
		if (path.is_empty() || !FileAccess::exists(path)) {
			return fail("Give source, or the path of a saved shader.");
		}
		source = FileAccess::get_file_as_string(path);
	}
	return g->call("compile_shader", source, path);
}

static Dictionary _build_solid(const Dictionary &p_args) {
	Object *g = _graphics();
	if (!g) {
		return fail("This build has no native graphics module.");
	}
	const String path = p_args.get("path", "");
	if (!path.begins_with("res://")) {
		return fail("path must be a res:// path.");
	}
	Variant tree = p_args.get("tree", Variant());
	if (tree.get_type() == Variant::STRING) {
		tree = JSON::parse_string(tree);
	}
	if (tree.get_type() != Variant::DICTIONARY) {
		return fail("tree must be a solid node (an object).");
	}
	Dictionary made = g->call("solid", tree);
	if (made.has("error")) {
		return fail(made["error"]);
	}
	const Ref<Resource> mesh = made["mesh"];
	const Error err = ResourceSaver::save(mesh, path);
	if (err != OK) {
		return fail(vformat("Could not save %s (error %d).", path, err));
	}
	made.erase("mesh");
	made["path"] = path;
	made["ok"] = true;
	return made;
}

static Dictionary _check_screen_pass(const Dictionary &p_args) {
	Object *g = _graphics();
	if (!g) {
		return fail("This build has no native graphics module.");
	}
	String source = p_args.get("source", "");
	if (!p_args.has("source")) {
		const String path = p_args.get("path", "");
		if (path.is_empty() || !FileAccess::exists(path)) {
			return fail("Give source, or the path of a saved pass (GLSL text).");
		}
		source = FileAccess::get_file_as_string(path);
	}
	return g->call("check_screen_pass", source);
}

static PackedVector3Array _vec3s(const Variant &p_flat) {
	PackedVector3Array out;
	const Array a = p_flat;
	for (int i = 0; i + 2 < a.size(); i += 3) {
		out.push_back(Vector3(a[i], a[i + 1], a[i + 2]));
	}
	return out;
}

static PackedVector2Array _vec2s(const Variant &p_flat) {
	PackedVector2Array out;
	const Array a = p_flat;
	for (int i = 0; i + 1 < a.size(); i += 2) {
		out.push_back(Vector2(a[i], a[i + 1]));
	}
	return out;
}

static Dictionary _build_mesh(const Dictionary &p_args) {
	Object *g = _graphics();
	if (!g) {
		return fail("This build has no native graphics module.");
	}
	const String path = p_args.get("path", "");
	if (!path.begins_with("res://") || !(path.ends_with(".res") || path.ends_with(".tres") || path.ends_with(".mesh"))) {
		return fail("Give a res:// path ending in .mesh, .res or .tres to save the mesh to.");
	}
	PackedInt32Array indices;
	const Array idx = p_args.get("indices", Array());
	for (int i = 0; i < idx.size(); i++) {
		indices.push_back(idx[i]);
	}
	Ref<Mesh> mesh = g->call("mesh_from_buffers", _vec3s(p_args.get("vertices", Array())), _vec3s(p_args.get("normals", Array())),
			_vec2s(p_args.get("uvs", Array())), indices, _vec2s(p_args.get("uv2", Array())), PackedColorArray(), true);
	if (mesh.is_null()) {
		return fail("The buffers do not make a mesh: give x,y,z per vertex, one normal and one UV per vertex (or none), and indices in threes.");
	}
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
	const Error err = ResourceSaver::save(mesh, path);
	if (err != OK) {
		return fail("Could not save " + path + ".");
	}
	Dictionary out = g->call("mesh_stats", mesh);
	out["path"] = path;
	return out;
}

static Dictionary _mesh_stats(const Dictionary &p_args) {
	Object *g = _graphics();
	const String path = p_args.get("path", "");
	Ref<Mesh> mesh = ResourceLoader::load(path);
	if (!g || mesh.is_null()) {
		return fail("Give the res:// path of a mesh.");
	}
	Dictionary out = g->call("mesh_stats", mesh);
	out["path"] = path;
	return out;
}

static Dictionary _build_scene(const Dictionary &p_args) {
	Object *g = _graphics();
	if (!g || !g->has_method("build_scene")) {
		return fail("This build has no native scene assembly.");
	}
	const String desc = p_args.get("description", "");
	const String save_to = p_args.get("save_to", "");
	if (!save_to.begins_with("res://") || !(save_to.ends_with(".scn") || save_to.ends_with(".tscn"))) {
		return fail("Give save_to as a res:// path ending in .scn or .tscn.");
	}
	if (desc.is_empty() || !FileAccess::exists(desc)) {
		return fail("Give description: the path of a scene description (JSON: assets as clawku-plan/1 files, materials, lighting, ground).");
	}
	const Variant parsed = JSON::parse_string(FileAccess::get_file_as_string(desc));
	if (parsed.get_type() != Variant::DICTIONARY) {
		return fail(desc + " is not a JSON object.");
	}
	Dictionary built = g->call("build_scene", parsed);
	Node *root = Object::cast_to<Node>(built.get("root", Variant()).operator Object *());
	if (!root) {
		return fail("The description built nothing.");
	}
	Ref<PackedScene> packed;
	packed.instantiate();
	Error err = packed->pack(root);
	memdelete(root);
	built.erase("root");
	if (err == OK) {
		DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(save_to.get_base_dir()));
		err = ResourceSaver::save(packed, save_to);
	}
	if (err != OK) {
		return fail("Could not save " + save_to + ".");
	}
	if (bool(p_args.get("open", true))) {
		_ei()->open_scene_from_path(save_to);
	}
	built["scene"] = save_to;
	return built;
}

static Dictionary _scene_view(const Dictionary &p_args) {
	Object *g = _graphics();
	Node *root = _ei()->get_edited_scene_root();
	Viewport *vp = _ei()->get_editor_viewport_3d(0);
	if (!g || !g->has_method("apply_view")) {
		return fail("This build has no native diagnostic views.");
	}
	if (!root || !vp) {
		return fail("No scene is open: call open_scene or build_scene first.");
	}
	const String view = p_args.get("view", "final");
	const String path = root->get_scene_file_path();
	if (view == "final" && String(p_args.get("isolate", "")).is_empty()) {
		// Back to the scene as saved: the views change materials in the open copy, never on disk.
		vp->set_debug_draw(Viewport::DEBUG_DRAW_DISABLED);
		if (!path.is_empty()) {
			_ei()->reload_scene_from_path(path);
		}
		Dictionary d;
		d["view"] = "final";
		d["reloaded"] = path;
		return d;
	}
	Dictionary out = g->call("apply_view", vp, root, view, String(p_args.get("isolate", "")), double(p_args.get("far_m", 120.0)));
	if (out.has("error")) {
		return fail(out["error"]);
	}
	out["note"] = "The open copy now shows this view; do not save it. Ask for view 'final' to get the scene back, and editor_screenshot to see it.";
	return out;
}

static Dictionary _check_script(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	String source = p_args.get("source", "");
	if (path.is_empty()) {
		return fail("Give path (and source to check text that is not saved yet).");
	}
	if (!p_args.has("source")) {
		if (!FileAccess::exists(path)) {
			return fail("No such file: " + path);
		}
		source = FileAccess::get_file_as_string(path);
	}
	return _check_source(path, source);
}

static Dictionary _check_all_scripts(const Dictionary &p_args) {
	Array files;
	_list(p_args.get("dir", "res://"), PackedStringArray{ "gd" }, files, 5000);
	Array bad;
	int checked = 0;
	for (int i = 0; i < files.size(); i++) {
		String path = files[i];
		if (path.begins_with("res://addons/")) {
			continue;
		}
		checked++;
		Dictionary r = _check_source(path, FileAccess::get_file_as_string(path));
		if (!bool(r.get("ok", false))) {
			bad.push_back(r);
		}
	}
	Dictionary d;
	d["checked"] = checked;
	d["ok"] = bad.is_empty();
	d["failing"] = bad;
	return d;
}

static Dictionary _write_file(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	if (!safe_res_path(path) || path == "res://project.godot") {
		return fail("path must be a file inside res:// (not .godot/ or project.godot)");
	}
	String content = p_args.get("content", "");
	Dictionary d;
	if (path.get_extension() == "gd" && !bool(p_args.get("force", false))) {
		Dictionary check = _check_source(path, content);
		if (!bool(check.get("ok", false))) {
			check["error"] = "The script has errors; nothing was written (send force: true to write it anyway).";
			return check;
		}
		d["warnings"] = check["warnings"];
	}
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
	Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
	if (f.is_null()) {
		return fail("Cannot write " + path);
	}
	f->store_string(content);
	f->close();
	Ref<Script> sc = ResourceCache::get_ref(path);
	if (sc.is_valid()) {
		sc->set_source_code(content);
		sc->reload(true);
	}
	EditorFileSystem::get_singleton()->update_file(path);
	d["path"] = path;
	d["bytes"] = content.utf8().length();
	return d;
}

static Dictionary _scan(const Dictionary &p_args) {
	EditorFileSystem::get_singleton()->scan_changes();
	Dictionary d;
	d["scanning"] = true;
	return d;
}

// ------------------------------------------------------------------ scenes and nodes
static Dictionary _open_scene(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	if (!path.begins_with("res://") || !FileAccess::exists(path)) {
		return fail("No such scene: " + path);
	}
	_ei()->open_scene_from_path(path);
	Node *root = _root();
	Dictionary d;
	d["opened"] = root ? root->get_scene_file_path() : String();
	return d;
}

static Dictionary _new_scene(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	String type = p_args.get("root_type", "Node3D");
	if (!safe_res_path(path) || path.get_extension() != "tscn") {
		return fail("path must be a new res://....tscn");
	}
	if (FileAccess::exists(path) && !bool(p_args.get("replace", false))) {
		return fail("That scene exists already (send replace: true to start it over).");
	}
	if (!ClassDB::class_exists(type) || !ClassDB::is_parent_class(type, "Node") || !ClassDB::can_instantiate(type)) {
		return fail("Not a node type: " + type);
	}
	Node *root = Object::cast_to<Node>(ClassDB::instantiate(type));
	root->set_name(String(p_args.get("name", path.get_file().get_basename().to_pascal_case())));
	String script = p_args.get("script", "");
	if (!script.is_empty()) {
		Ref<Script> sc = ResourceLoader::load(script);
		if (sc.is_valid()) {
			root->set_script(sc);
		}
	}
	Ref<PackedScene> ps;
	ps.instantiate();
	ps->pack(root);
	memdelete(root);
	DirAccess::make_dir_recursive_absolute(ProjectSettings::get_singleton()->globalize_path(path.get_base_dir()));
	if (ResourceSaver::save(ps, path) != OK) {
		return fail("Cannot save " + path);
	}
	EditorFileSystem::get_singleton()->update_file(path);
	_ei()->open_scene_from_path(path);
	Dictionary d;
	d["created"] = path;
	return d;
}

static Dictionary _save_scene(const Dictionary &p_args) {
	if (!_root()) {
		return _no_scene();
	}
	Error e = _ei()->save_scene();
	if (e != OK) {
		return fail("Saving failed (error " + itos(e) + ").");
	}
	Dictionary d;
	d["saved"] = _root()->get_scene_file_path();
	return d;
}

static Dictionary _scene_tree(const Dictionary &p_args) {
	Node *root = _root();
	if (!root) {
		return _no_scene();
	}
	Node *from = _node(p_args.get("path", ""));
	if (!from) {
		return fail("No such node: " + String(p_args.get("path", "")));
	}
	Array out;
	int limit = int(p_args.get("limit", 500));
	walk(root, from, out, limit, 0, int(p_args.get("depth", 30)));
	Dictionary d;
	d["scene"] = root->get_scene_file_path();
	d["nodes"] = out;
	d["truncated"] = out.size() >= limit;
	return d;
}

static Dictionary _get_node(const Dictionary &p_args) {
	Node *n = _node(p_args.get("path", ""));
	if (!n) {
		return fail("No such node: " + String(p_args.get("path", "")));
	}
	List<PropertyInfo> plist;
	n->get_property_list(&plist);
	Dictionary props;
	Array only = p_args.get("properties", Array());
	for (const PropertyInfo &pi : plist) {
		if (!(pi.usage & PROPERTY_USAGE_EDITOR) || (pi.usage & (PROPERTY_USAGE_GROUP | PROPERTY_USAGE_SUBGROUP | PROPERTY_USAGE_CATEGORY))) {
			continue;
		}
		if (!only.is_empty() && !only.has(pi.name)) {
			continue;
		}
		props[pi.name] = to_json(n->get(pi.name));
		if (props.size() >= 200) {
			break;
		}
	}
	Dictionary d = node_view(_root(), n);
	d["clawku_created"] = n->has_meta("clawku_created") || n->has_meta("clawku_key");
	d["revision"] = _revision(_root());
	d["properties"] = props;
	Array sig;
	List<MethodInfo> signals;
	n->get_signal_list(&signals);
	List<Object::Connection> conns;
	n->get_all_signal_connections(&conns);
	for (const Object::Connection &c : conns) {
		Object *target = c.callable.get_object();
		Node *tn = Object::cast_to<Node>(target);
		if (tn && (tn == _root() || _root()->is_ancestor_of(tn))) {
			sig.push_back(String(c.signal.get_name()) + " -> " + String(_root()->get_path_to(tn)) + "." + String(c.callable.get_method()));
		}
	}
	d["connections"] = sig;
	return d;
}

static void _set_owner_deep(Node *p_node, Node *p_owner, EditorUndoRedoManager *p_ur) {
	p_ur->add_do_method(p_node, "set_owner", p_owner);
	if (!p_node->get_scene_file_path().is_empty()) {
		return; // an instanced scene keeps its own nodes
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		_set_owner_deep(p_node->get_child(i), p_owner, p_ur);
	}
}

static String _set_props(Node *p_node, const Dictionary &p_props, EditorUndoRedoManager *p_ur, Array &r_set) {
	for (const KeyValue<Variant, Variant> &kv : p_props) {
		String name = kv.key;
		bool valid = false;
		Variant current = p_node->get(name, &valid);
		if (!valid) {
			return "No property '" + name + "' on " + p_node->get_class();
		}
		Variant v = coerce(current, kv.value);
		p_ur->add_do_property(p_node, name, v);
		p_ur->add_undo_property(p_node, name, current);
		r_set.push_back(name);
	}
	return "";
}

static Dictionary _add_node(const Dictionary &p_args) {
	Node *root = _root();
	if (!root) {
		return _no_scene();
	}
	Node *parent = _node(p_args.get("parent", "."));
	if (!parent) {
		return fail("No such parent: " + String(p_args.get("parent", ".")));
	}
	String type = p_args.get("type", "");
	String scene = p_args.get("scene", "");
	Node *n = nullptr;
	if (!scene.is_empty()) {
		Ref<PackedScene> ps = ResourceLoader::load(scene);
		if (ps.is_null()) {
			return fail("Cannot load scene " + scene);
		}
		n = ps->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE);
		if (n) {
			n->set_scene_file_path(scene);
		}
	} else if (ScriptServer::is_global_class(type)) {
		StringName base = ScriptServer::get_global_class_native_base(type);
		n = Object::cast_to<Node>(ClassDB::instantiate(base));
		if (n) {
			n->set_script(ResourceLoader::load(ScriptServer::get_global_class_path(type)));
		}
	} else if (ClassDB::class_exists(type) && ClassDB::is_parent_class(type, "Node") && ClassDB::can_instantiate(type)) {
		n = Object::cast_to<Node>(ClassDB::instantiate(type));
	}
	if (!n) {
		return fail("Give a node type (Node3D, MeshInstance3D, Label, a class_name, ...) or a scene to instance.");
	}
	String script = p_args.get("script", "");
	if (!script.is_empty()) {
		Ref<Script> sc = ResourceLoader::load(script);
		if (sc.is_null()) {
			memdelete(n);
			return fail("Cannot load script " + script);
		}
		n->set_script(sc);
	}
	String name = p_args.get("name", "");
	if (!name.is_empty()) {
		n->set_name(name);
	}
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	ur->create_action("Clawku MCP: add " + String(n->get_name()), UndoRedo::MERGE_DISABLE, root);
	ur->add_do_method(parent, "add_child", n, true);
	_set_owner_deep(n, root, ur);
	ur->add_do_reference(n);
	ur->add_undo_method(parent, "remove_child", n);
	Array set;
	String err = _set_props(n, p_args.get("properties", Dictionary()), ur, set);
	if (!err.is_empty()) {
		memdelete(n);
		return fail(err);
	}
	ur->commit_action();
	Dictionary d = node_view(root, n);
	d["set"] = set;
	return d;
}

static Dictionary _set_properties(const Dictionary &p_args) {
	Node *root = _root();
	if (!root) {
		return _no_scene();
	}
	Node *n = _node(p_args.get("path", ""));
	if (!n) {
		return fail("No such node: " + String(p_args.get("path", "")));
	}
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	ur->create_action("Clawku MCP: set " + String(n->get_name()), UndoRedo::MERGE_DISABLE, root);
	Array set;
	String err = _set_props(n, p_args.get("properties", Dictionary()), ur, set);
	if (!err.is_empty()) {
		ur->commit_action(false);
		ur->undo();
		return fail(err);
	}
	String rename = p_args.get("rename", "");
	if (!rename.is_empty()) {
		ur->add_do_method(n, "set_name", rename);
		ur->add_undo_method(n, "set_name", n->get_name());
		set.push_back("name");
	}
	ur->commit_action();
	Dictionary d = node_view(root, n);
	d["set"] = set;
	return d;
}

// Check the live scene, ownership and dimensions on the editor thread, in the
// same call as the undoable change. No intervening tab switch or user edit.
// The editor owns selection and undo. Studio supplies only a checked, immutable rig revision.
static void _rig_inventory(Node *p_actor, Node *p_node, Dictionary &r_info) {
	String path = String(p_actor->get_path_to(p_node));
	if (p_node->get_scene_file_path().get_extension().to_lower() == "glb") {
		Dictionary model;
		model["path"] = path;
		model["resource"] = p_node->get_scene_file_path();
		Array(r_info["models"]).push_back(model);
	}
	if (Skeleton3D *sk = Object::cast_to<Skeleton3D>(p_node)) {
		Array bones;
		for (int i = 0; i < sk->get_bone_count(); i++) {
			Dictionary b;
			b["name"] = sk->get_bone_name(i);
			b["parent"] = sk->get_bone_parent(i);
			bones.push_back(b);
		}
		Dictionary skeleton;
		skeleton["path"] = path;
		skeleton["bones"] = bones;
		Array(r_info["skeletons"]).push_back(skeleton);
	} else if (AnimationPlayer *ap = Object::cast_to<AnimationPlayer>(p_node)) {
		LocalVector<StringName> clips;
		ap->get_animation_list(&clips);
		for (const StringName &clip : clips) {
			Array(r_info["clips"]).push_back(String(clip));
		}
	} else if (AnimationTree *tree = Object::cast_to<AnimationTree>(p_node)) {
		if (tree->is_active()) {
			Array(r_info["active_trees"]).push_back(path);
		}
	} else if (MeshInstance3D *mi = Object::cast_to<MeshInstance3D>(p_node)) {
		Dictionary mesh;
		mesh["path"] = path;
		mesh["skinned"] = mi->get_skin().is_valid();
		if (mi->get_mesh().is_valid()) {
			Ref<Mesh> m = mi->get_mesh();
			mesh["surfaces"] = m->get_surface_count();
			if (m->has_meta("extras")) {
				Dictionary extras = m->get_meta("extras");
				mesh["part"] = extras.get("studio_part", Dictionary());
			}
		}
		Array(r_info["meshes"]).push_back(mesh);
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		_rig_inventory(p_actor, p_node->get_child(i), r_info);
	}
}

static Dictionary _rig_inspect(const Dictionary &p_args) {
	Node *root = _root();
	if (!root) {
		return _no_scene();
	}
	String path = p_args.get("path", "");
	Node *actor = nullptr;
	if (path.is_empty()) {
		List<Node *> selected = _ei()->get_selection()->get_full_selected_node_list();
		if (selected.size() != 1) {
			return fail("Select one 3D actor in the Scene tree or give its relative path.");
		}
		actor = selected.front()->get();
	} else {
		actor = _node(path);
	}
	if (!Object::cast_to<Node3D>(actor) || (actor != root && !root->is_ancestor_of(actor)) ||
			(!path.is_empty() && path != String(root->get_path_to(actor)))) {
		return fail("Choose a Node3D in the current scene.");
	}
	Dictionary d;
	d["scene"] = root->get_scene_file_path();
	d["path"] = String(root->get_path_to(actor));
	d["revision"] = _revision(root);
	d["editable"] = actor == root || actor->get_owner() == root;
	d["created"] = actor->has_meta("clawku_created") || actor->has_meta("clawku_key");
	d["binding"] = actor->get_meta("studio_rig", Dictionary());
	Ref<Script> script = actor->get_script();
	d["script"] = script.is_valid() ? script->get_path() : String();
	for (const char *key : { "models", "meshes", "skeletons", "clips", "active_trees" }) {
		d[key] = Array();
	}
	_rig_inventory(actor, actor, d);
	return d;
}

// Only replace a plain imported visual. Keep scene-owned descendants and user scripts intact.
static bool _rig_has_edits(Node *p_node, Node *p_root) {
	Ref<Script> attached = p_node->get_script();
	if (attached.is_valid()) {
		return true;
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		Node *c = p_node->get_child(i);
		if (c->get_owner() == p_root || _rig_has_edits(c, p_root)) {
			return true;
		}
	}
	return false;
}

static void _rig_swap(EditorUndoRedoManager *p_ur, Node *p_root, Node *p_parent, Node *p_old, Node *p_new) {
	int index = p_old ? p_old->get_index() : -1;
	if (p_old) {
		p_ur->add_do_method(p_parent, "remove_child", p_old);
		p_ur->add_undo_reference(p_old);
	}
	p_ur->add_do_method(p_parent, "add_child", p_new, true);
	p_ur->add_do_method(p_new, "set_owner", p_root);
	if (p_old) {
		p_ur->add_do_method(p_parent, "move_child", p_new, index);
	}
	p_ur->add_do_reference(p_new);
	p_ur->add_undo_method(p_parent, "remove_child", p_new);
	if (p_old) {
		p_ur->add_undo_method(p_parent, "add_child", p_old, true);
		p_ur->add_undo_method(p_parent, "move_child", p_old, index);
		p_ur->add_undo_method(p_old, "set_owner", p_root);
	}
}

static Dictionary _rig_apply(const Dictionary &p_args) {
	Node *root = _root();
	if (!root || root->get_scene_file_path() != String(p_args.get("scene", "")) || _revision(root) != String(p_args.get("revision", ""))) {
		return fail("The scene changed. Inspect the actor again.");
	}
	if (_ei()->is_playing_scene() || EditorFileSystem::get_singleton()->is_scanning()) {
		return fail("Stop play and wait for import to finish.");
	}
	Dictionary info = _rig_inspect(p_args);
	if (!bool(info.get("editable", false)) || !Array(info["active_trees"]).is_empty()) {
		return fail("Select the owning 3D actor. Preserve its existing active AnimationTree.");
	}
	String id = p_args.get("build", "");
	if (id.length() != 32 || !id.is_valid_hex_number(false)) {
		return fail("Invalid rig build ID.");
	}
	String folder = "res://clawku/rigs/" + id + "/";
	Node *actor = _node(info["path"]);
	bool player = String(info["script"]) == "res://addons/clawku/runtime/clawku_player.gd";
	Node *prior = actor->get_node_or_null(NodePath("StudioRig"));
	if (prior && (!prior->has_meta("studio_controller") || prior->get_child_count() || prior->get_owner() != root)) {
		return fail("StudioRig is occupied by a custom node.");
	}
	Ref<Script> driver;
	if (!player) {
		driver = ResourceLoader::load(folder + "rig_actor.gd");
		if (driver.is_null() || !driver->is_script_valid() || driver->is_tool()) {
			return fail("The rig driver is unavailable. Finish importing the revision first.");
		}
	}
	Node *parent = actor;
	Node3D *old_model = nullptr;
	Node3D *new_model = nullptr;
	if (bool(p_args.get("install_model", false))) {
		Array models = info["models"];
		if (models.size() > 1 || (models.is_empty() && !Array(info["meshes"]).is_empty())) {
			return fail("Choose an empty 3D actor or a parent with a single GLB visual.");
		}
		if (models.size() == 1) {
			Dictionary model = models[0];
			old_model = Object::cast_to<Node3D>(actor->get_node_or_null(NodePath(String(model["path"]))));
			if (!old_model || old_model == actor || old_model->get_owner() != root || _rig_has_edits(old_model, root)) {
				return fail("Select the parent of an unmodified imported GLB visual.");
			}
			parent = old_model->get_parent();
		}
		if (player && parent != actor->get_node_or_null(NodePath("Hero"))) {
			return fail("Choose a player with one imported Hero visual.");
		}
		Ref<PackedScene> packed = ResourceLoader::load(folder + "model.glb");
		Node *instance = packed.is_valid() ? packed->instantiate(PackedScene::GEN_EDIT_STATE_INSTANCE) : nullptr;
		new_model = Object::cast_to<Node3D>(instance);
		if (!new_model) {
			if (instance) {
				memdelete(instance);
			}
			return fail("The new GLB has not finished importing.");
		}
		if (old_model) {
			new_model->set_name(old_model->get_name());
			new_model->set_transform(old_model->get_transform());
		}
	} else if (Array(info["skeletons"]).size() != 1 || Array(info["clips"]).is_empty()) {
		return fail("Reuse needs one skeleton and animations.");
	}

	Dictionary config = p_args.get("settings", Dictionary());
	Dictionary binding = config.duplicate(true);
	binding["build"] = id;
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	ur->create_action("Studio: bind 3D rig", UndoRedo::MERGE_DISABLE, root);
	if (new_model) {
		_rig_swap(ur, root, parent, old_model, new_model);
	}
	if (player) {
		for (const char *key : { "rig_clips", "feet_follow_ground", "match_rig_speed" }) {
			if (config.has(key)) {
				ur->add_do_property(actor, key, config[key]);
				ur->add_undo_property(actor, key, actor->get(key));
			}
		}
	} else {
		Node *controller = memnew(Node);
		controller->set_name("StudioRig");
		controller->set_script(driver);
		controller->set_meta("studio_controller", true);
		controller->set("settings", config);
		_rig_swap(ur, root, actor, prior, controller);
	}
	ur->add_do_method(actor, "set_meta", "studio_rig", binding);
	if (actor->has_meta("studio_rig")) {
		ur->add_undo_method(actor, "set_meta", "studio_rig", info["binding"]);
	} else {
		ur->add_undo_method(actor, "remove_meta", "studio_rig");
	}
	ur->commit_action();
	return _rig_inspect(p_args);
}

static Dictionary _studio_transform(const Dictionary &p_args) {
	Node *root = _root();
	if (!root || root->get_scene_file_path() != String(p_args.get("scene", "")) || _revision(root) != String(p_args.get("revision", ""))) {
		return fail("The scene changed. Read editor_state and get_node again.");
	}
	if (_ei()->is_playing_scene() || EditorFileSystem::get_singleton()->is_scanning()) {
		return fail("Wait for import to finish and stop play before editing.");
	}
	String path = p_args.get("path", "");
	Node *n = _node(path);
	if (!n || n == root || n->get_owner() != root || String(root->get_path_to(n)) != path || !(n->has_meta("clawku_created") || n->has_meta("clawku_key"))) {
		return fail("Choose a Studio-created node in this scene. Other edits need the authoring approval flow.");
	}
	int dims = Object::cast_to<Node3D>(n) ? 3 : (Object::cast_to<Node2D>(n) ? 2 : 0);
	Dictionary props = p_args.get("properties", Dictionary());
	if (dims == 0 || props.is_empty()) {
		return fail("Provide a transform for a Node2D or Node3D.");
	}
	for (const KeyValue<Variant, Variant> &kv : props) {
		String key = kv.key;
		if (key != "position" && key != "scale" && key != "rotation_degrees") {
			return fail("Only position, scale and rotation_degrees can be changed.");
		}
		bool angle = key == "rotation_degrees" && dims == 2;
		Array values;
		if (angle) {
			values.push_back(kv.value);
		} else if (kv.value.get_type() == Variant::ARRAY) {
			values = kv.value;
		}
		if (values.size() != (angle ? 1 : dims)) {
			return fail("Use one angle for 2D rotation and one number per axis otherwise.");
		}
		for (const Variant &value : values) {
			if ((value.get_type() != Variant::INT && value.get_type() != Variant::FLOAT) || !Math::is_finite(double(value)) || Math::abs(double(value)) > 1e7 || (key == "scale" && Math::is_zero_approx(double(value)))) {
				return fail("Invalid transform value.");
			}
		}
	}
	Dictionary change;
	change["path"] = path;
	change["properties"] = props;
	Dictionary result = _set_properties(change);
	result["revision"] = _revision(root);
	return result;
}

static Dictionary _remove_node(const Dictionary &p_args) {
	Node *root = _root();
	if (!root) {
		return _no_scene();
	}
	Node *n = _node(p_args.get("path", ""));
	if (!n || n == root) {
		return fail("Give a node below the scene's root.");
	}
	Node *parent = n->get_parent();
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	ur->create_action("Clawku MCP: remove " + String(n->get_name()), UndoRedo::MERGE_DISABLE, root);
	ur->add_do_method(parent, "remove_child", n);
	ur->add_undo_method(parent, "add_child", n, true);
	ur->add_undo_method(parent, "move_child", n, n->get_index());
	ur->add_undo_reference(n);
	ur->commit_action();
	Dictionary d;
	d["removed"] = String(p_args.get("path", ""));
	return d;
}

static Dictionary _undo(const Dictionary &p_args) {
	bool redo = bool(p_args.get("redo", false));
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	bool ok = redo ? ur->redo() : ur->undo();
	Dictionary d;
	d[redo ? "redone" : "undone"] = ok;
	return d;
}

// ------------------------------------------------------------------ play, look, log
static Dictionary _play(const Dictionary &p_args) {
	String scene = p_args.get("scene", "");
	if (OS::get_singleton()->has_environment("CLAWKU_MCP_WORKSPACE") && (_ei()->is_playing_scene() || _has_unsaved_work())) {
		return fail("Stop the current game and save the workspace before playing.");
	}
	if (_ei()->is_playing_scene()) {
		_ei()->stop_playing_scene();
	}
	if (scene.is_empty()) {
		_ei()->play_main_scene();
	} else {
		if (!FileAccess::exists(scene)) {
			return fail("No such scene: " + scene);
		}
		_ei()->play_custom_scene(scene);
	}
	Dictionary d;
	d["playing"] = scene.is_empty() ? String(GLOBAL_GET("application/run/main_scene")) : scene;
	d["note"] = "The game starts in a moment: game_state answers once it is up.";
	return d;
}

static Dictionary _stop(const Dictionary &p_args) {
	bool was = _ei()->is_playing_scene();
	_ei()->stop_playing_scene();
	Dictionary d;
	d["stopped"] = was;
	return d;
}

static Dictionary _editor_screenshot(const Dictionary &p_args) {
	String which = p_args.get("view", "3d");
	Viewport *vp = nullptr;
	if (which == "2d") {
		vp = _ei()->get_editor_viewport_2d();
	} else if (which == "editor") {
		vp = _ei()->get_base_control()->get_viewport();
	} else {
		vp = _ei()->get_editor_viewport_3d(0);
	}
	Ref<Image> img = vp && vp->get_texture().is_valid() ? vp->get_texture()->get_image() : Ref<Image>();
	if (img.is_null() || img->is_empty()) {
		return fail("The editor draws nothing (it runs headless).");
	}
	int max_w = int(p_args.get("max_width", 1280));
	if (max_w > 0 && img->get_width() > max_w) {
		img->resize(max_w, MAX(1, img->get_height() * max_w / img->get_width()), Image::INTERPOLATE_BILINEAR);
	}
	Dictionary d;
	d["view"] = which;
	d["width"] = img->get_width();
	d["height"] = img->get_height();
	d["_image"] = png_base64(img);
	return d;
}

static Dictionary _editor_log(const Dictionary &p_args) {
	Dictionary d;
	d["entries"] = ClawkuMCP::get_singleton()->logger->since(uint64_t(int64_t(p_args.get("since", 0))), int(p_args.get("limit", 200)), bool(p_args.get("errors_only", false)));
	return d;
}

static Dictionary _set_main_scene(const Dictionary &p_args) {
	String path = p_args.get("path", "");
	if (!path.begins_with("res://") || !FileAccess::exists(path)) {
		return fail("No such scene: " + path);
	}
	ProjectSettings::get_singleton()->set_setting("application/run/main_scene", path);
	ProjectSettings::get_singleton()->save();
	Dictionary d;
	d["main_scene"] = path;
	return d;
}

void clawku_mcp_register_editor_tools(ClawkuMCP *p_mcp) {
	Dictionary none;
	p_mcp->add_tool("workspace_close", "Close a clean, idle Studio workspace.", schema(none), false, true, _workspace_close);
	p_mcp->add_tool("editor_state", "The project and editor: name, main scene, open scenes, the current scene and whether it is unsaved, whether the game is playing, error count, latest log number.", schema(none), true, false, _editor_state);

	Dictionary lf;
	lf["dir"] = prop("string", "Folder (default res://).");
	lf["extensions"] = prop("array", "Only these extensions, e.g. [\"gd\", \"tscn\"].");
	lf["limit"] = prop("integer", "At most this many (default 2000).");
	p_mcp->add_tool("list_files", "The project's files (no .import/.uid files, no hidden folders).", schema(lf), true, false, _list_files);

	Dictionary rf;
	rf["path"] = prop("string", "res:// path.");
	p_mcp->add_tool("read_file", "A project file's text.", schema(rf, Array{ "path" }), true, false, _read_file);

	Dictionary wf;
	wf["path"] = prop("string", "res:// path (folders are made).");
	wf["content"] = prop("string", "The whole file.");
	wf["force"] = prop("boolean", "Write a .gd even when it has errors (default false: it is checked first and refused).");
	p_mcp->add_tool("write_file", "Write a project file. A GDScript file is checked by the editor's own parser first and refused when it has errors; scripts reload in place.", schema(wf, Array{ "path", "content" }), false, true, _write_file);

	Dictionary cs;
	cs["path"] = prop("string", "res:// script path.");
	cs["source"] = prop("string", "Check this text instead of the saved file.");
	p_mcp->add_tool("check_script", "Check a script with the editor's own parser and type checker: errors (line, column, message) and warnings.", schema(cs, Array{ "path" }), true, false, _check_script);

	Dictionary ca;
	ca["dir"] = prop("string", "Folder (default res://). Add-ons are skipped.");
	p_mcp->add_tool("check_all_scripts", "Check every GDScript in the project; lists only the failing ones.", schema(ca), true, false, _check_all_scripts);

	Dictionary gsh;
	gsh["path"] = prop("string", "res:// shader path (also resolves its #include lines).");
	gsh["source"] = prop("string", "Check this shader text instead of the saved file.");
	p_mcp->add_tool("check_shader", "Compile a shader with the engine's own shader compiler: ok, the line and message of the first error (and the include it is in), and its uniforms.", schema(gsh), true, false, _check_shader);

	Dictionary gso;
	gso["path"] = prop("string", "res:// path to save the mesh to (.mesh, .res or .tres).");
	gso["tree"] = prop("object", "A solid node, in metres with +Y up: {box: [x,y,z], at, yaw} | {cyl: [diameter, length], sides, axis: x|y|z, at} | {prism: [[x,y],...], depth, at, yaw} (an outline in the XY plane pushed along Z) | {op: union|difference|intersection, of: [nodes]} (difference: the first minus the rest).");
	p_mcp->add_tool("build_solid", "Cut and join simple solids into one mesh with the engine's own solid geometry (boolean and extrude), save it, and report its triangles, volume, surface area and bounds.", schema(gso, Array{ "path", "tree" }), false, false, _build_solid);

	Dictionary gp;
	gp["path"] = prop("string", "res:// path of a saved pass (GLSL text).");
	gp["source"] = prop("string", "Check this text instead of a saved file.");
	p_mcp->add_tool("check_screen_pass", "Compile a full-screen pass with the renderer's own compiler. The code defines vec4 screen_pass(vec2 uv) and may call scene_color(uv), scene_depth_m(uv), view_position(uv) and read pixel, time, p0..p3. Answers ok, or the line (in your code) and message of the first error. Put passes in a scene description's screen_passes list for build_scene.", schema(gp), true, false, _check_screen_pass);

	Dictionary gm;
	gm["path"] = prop("string", "res:// path to save the mesh to (.mesh, .res or .tres).");
	gm["vertices"] = prop("array", "x,y,z per vertex, in metres, as one flat list.");
	gm["normals"] = prop("array", "x,y,z per vertex (leave out: smooth normals are worked out).");
	gm["uvs"] = prop("array", "u,v per vertex (needed for tangents and textures).");
	gm["uv2"] = prop("array", "A second u,v per vertex.");
	gm["indices"] = prop("array", "Three vertex numbers per triangle; front faces wind clockwise. Leave out: every three vertices are a triangle.");
	p_mcp->add_tool("build_mesh", "Make a mesh resource from raw vertex, normal, UV and index buffers, and report what it measures (triangles, bounds, UV scale, tangents).", schema(gm, Array{ "path", "vertices" }), false, false, _build_mesh);

	Dictionary gs;
	gs["path"] = prop("string", "res:// path of a mesh resource.");
	p_mcp->add_tool("mesh_stats", "What a mesh measures: vertices, triangles, bounds, tangents, and UV area over real area per triangle (a wide range means stretching).", schema(gs, Array{ "path" }), true, false, _mesh_stats);

	Dictionary gb;
	gb["description"] = prop("string", "Path of a scene description (JSON): assets as clawku-plan/1 files with their place, materials per slot, a lighting rig, a ground. A slot may carry its own shader ({shader: custom, code: a whole spatial shader, params: {uniform: number or [r,g,b]}}); screen_passes is a list of full-screen passes ({name, glsl, params}, see check_screen_pass); a plan part of shape solid carries a tree for build_solid.");
	gb["save_to"] = prop("string", "res:// path to save the built scene to (.scn or .tscn).");
	gb["open"] = prop("boolean", "Open the built scene in the editor (default true).");
	p_mcp->add_tool("build_scene", "Assemble a whole scene natively from a description: one mesh per plan part drawn by instancing, collision, lamps, materials and the lighting rig. A \"world\" section adds terrain (Terrain3D, from a file of 32-bit float heights), voxel ground that can be dug at play time (Voxel Tools), physics bodies (Jolt Physics), and a navigation mesh with walkers (Recast). Reports parts, instances, triangles, draw calls, UV scale, what each world section measured and what could not be done.", schema(gb, Array{ "description", "save_to" }), false, false, _build_scene);

	Dictionary gv;
	gv["view"] = prop("string", "final, clay, wireframe, uv, normals, depth, albedo, roughness or lighting.");
	gv["isolate"] = prop("string", "Show only the parts of this material slot.");
	gv["far_m"] = prop("number", "Distance that reads as black in the depth view (default 120).");
	p_mcp->add_tool("scene_view", "Show the open scene in one diagnostic view in the editor's 3D view (then use editor_screenshot). 'final' returns the scene as saved.", schema(gv, Array{ "view" }), false, false, _scene_view);

	p_mcp->add_tool("scan_files", "Make the editor notice files changed on disk by something else.", schema(none), false, false, _scan);

	Dictionary os;
	os["path"] = prop("string", "res://....tscn");
	p_mcp->add_tool("open_scene", "Open a scene in the editor; the node tools work on the open scene.", schema(os, Array{ "path" }), false, false, _open_scene);

	Dictionary ns;
	ns["path"] = prop("string", "res://....tscn to create.");
	ns["root_type"] = prop("string", "The root node type (default Node3D).");
	ns["name"] = prop("string", "The root's name.");
	ns["script"] = prop("string", "A script for the root.");
	ns["replace"] = prop("boolean", "Start an existing scene over.");
	p_mcp->add_tool("new_scene", "Create a new scene file and open it.", schema(ns, Array{ "path" }), false, false, _new_scene);

	p_mcp->add_tool("save_scene", "Save the open scene.", schema(none), false, false, _save_scene);

	Dictionary st;
	st["path"] = prop("string", "Start at this node (default the root).");
	st["limit"] = prop("integer", "At most this many nodes (default 500).");
	st["depth"] = prop("integer", "How deep (default 30).");
	p_mcp->add_tool("scene_tree", "The open scene's nodes: path, type, script, position, visibility, children.", schema(st), true, false, _scene_tree);

	Dictionary gn;
	gn["path"] = prop("string", "Node path in the open scene (\".\" = root).");
	gn["properties"] = prop("array", "Only these properties.");
	p_mcp->add_tool("get_node", "One node of the open scene: its editor properties and signal connections.", schema(gn, Array{ "path" }), true, false, _get_node);

	Dictionary an;
	an["parent"] = prop("string", "Parent path (default the root).");
	an["type"] = prop("string", "Node type or class_name.");
	an["scene"] = prop("string", "Or a res://....tscn to instance.");
	an["name"] = prop("string", "Its name.");
	an["script"] = prop("string", "A script to attach.");
	an["properties"] = prop("object", "Properties to set: {\"position\": [0, 1, 0], \"text\": \"Hi\", \"mesh\": \"res://...\"}.");
	p_mcp->add_tool("add_node", "Add a node (or instance a scene) to the open scene. Undoable.", schema(an), false, false, _add_node);

	Dictionary rig;
	rig["path"] = prop("string", "Actor relative to the scene root. Omit to inspect the selected actor.");
	p_mcp->add_tool("studio_rig_inspect", "Inspect the selected character, skeletons, meshes, equipment and clips.", schema(rig.duplicate()), true, false, _rig_inspect);
	rig["scene"] = prop("string", "Current scene.");
	rig["revision"] = prop("string", "Inspected revision.");
	rig["build"] = prop("string", "Prepared rig ID.");
	rig["settings"] = prop("object", "Movement and equipment settings.");
	rig["install_model"] = prop("boolean", "Install the generated visual.");
	p_mcp->add_tool("studio_rig_apply", "Bind a Studio rig with one undoable scene edit.", schema(rig, Array{ "scene", "revision", "path", "build" }), false, false, _rig_apply);

	Dictionary sp;
	sp["path"] = prop("string", "Node path.");
	sp["properties"] = prop("object", "Properties to set (vectors as arrays, colours as #hex, resources as res:// paths).");
	sp["rename"] = prop("string", "A new name.");
	p_mcp->add_tool("set_properties", "Change a node of the open scene. Undoable.", schema(sp, Array{ "path" }), false, false, _set_properties);

	Dictionary transform;
	transform["scene"] = prop("string", "Current scene path.");
	transform["revision"] = prop("string", "Revision returned by get_node.");
	transform["path"] = prop("string", "Studio-created node path relative to the scene root.");
	transform["properties"] = prop("object", "Local position, rotation_degrees and/or scale.");
	p_mcp->add_tool("studio_transform", "Edit a Studio node at the inspected revision. Undoable, leaves saving to the user.", schema(transform, Array{ "scene", "revision", "path", "properties" }), false, false, _studio_transform);

	Dictionary rn;
	rn["path"] = prop("string", "Node path.");
	p_mcp->add_tool("remove_node", "Remove a node (and its children) from the open scene. Undoable.", schema(rn, Array{ "path" }), false, true, _remove_node);

	Dictionary un;
	un["redo"] = prop("boolean", "Redo instead.");
	p_mcp->add_tool("undo", "Undo (or redo) the last editor change.", schema(un), false, false, _undo);

	Dictionary ms;
	ms["path"] = prop("string", "res://....tscn");
	p_mcp->add_tool("set_main_scene", "The scene the game starts with.", schema(ms, Array{ "path" }), false, false, _set_main_scene);

	Dictionary pl;
	pl["scene"] = prop("string", "Play this scene instead of the main scene.");
	p_mcp->add_tool("play", "Run the game from the editor; then drive it with the game_* tools.", schema(pl), false, false, _play);
	p_mcp->add_tool("stop", "Stop the running game.", schema(none), false, false, _stop);

	Dictionary es;
	es["view"] = prop("string", "3d (default), 2d or editor (the whole window).");
	es["max_width"] = prop("integer", "Scale down to this width (default 1280).");
	p_mcp->add_tool("editor_screenshot", "A picture of the editor's 3D or 2D view, or the whole editor.", schema(es), true, false, _editor_screenshot);

	Dictionary el;
	el["since"] = prop("integer", "Only entries after this number.");
	el["errors_only"] = prop("boolean", "Only errors and warnings.");
	el["limit"] = prop("integer", "At most this many, the newest (default 200).");
	p_mcp->add_tool("editor_log", "The editor's prints, errors and warnings (script reloads, imports, ...).", schema(el), true, false, _editor_log);
}

#endif // TOOLS_ENABLED
