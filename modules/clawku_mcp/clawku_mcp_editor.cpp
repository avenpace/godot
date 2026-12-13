/**************************************************************************/
/*  clawku_mcp_editor.cpp                                                 */
/*  The editor's tools: the project's files and scripts, the open scene's */
/*  nodes (every change goes through the editor's undo history), saving,  */
/*  playing and stopping the game, screenshots, the editor's log.         */
/**************************************************************************/

#ifdef TOOLS_ENABLED

#include "clawku_mcp.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/resource.h"
#include "core/io/resource_loader.h"
#include "core/io/resource_saver.h"
#include "core/object/class_db.h"
#include "core/object/editor_language.h"
#include "core/object/script_language.h"
#include "core/version.h"
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "editor/file_system/editor_file_system.h"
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
static Dictionary _editor_state(const Dictionary &p_args) {
	Dictionary d;
	d["project"] = ProjectSettings::get_singleton()->globalize_path("res://");
	d["name"] = GLOBAL_GET("application/config/name");
	d["main_scene"] = GLOBAL_GET("application/run/main_scene");
	d["godot"] = GODOT_VERSION_FULL_CONFIG;
	d["open_scenes"] = _ei()->get_open_scenes();
	Node *root = _root();
	d["current_scene"] = root ? root->get_scene_file_path() : String();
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

	Dictionary sp;
	sp["path"] = prop("string", "Node path.");
	sp["properties"] = prop("object", "Properties to set (vectors as arrays, colours as #hex, resources as res:// paths).");
	sp["rename"] = prop("string", "A new name.");
	p_mcp->add_tool("set_properties", "Change a node of the open scene. Undoable.", schema(sp, Array{ "path" }), false, false, _set_properties);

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
