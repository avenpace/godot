/**************************************************************************/
/*  clawku_mcp_game.cpp                                                   */
/*  The game's tools: what a play-tester sees and does. They run inside   */
/*  the game process; the editor lists them and forwards the calls.       */
/**************************************************************************/

#include "clawku_mcp.h"

#include "core/config/engine.h"
#include "core/input/input.h"
#include "core/input/input_map.h"
#include "core/io/image.h"
#include "core/math/expression.h"
#include "core/os/keyboard.h"
#include "core/os/os.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"

using namespace ClawkuMCPUtil;

static SceneTree *_tree() {
	return SceneTree::get_singleton();
}

static Node *_find(const String &p_path) {
	SceneTree *t = _tree();
	if (!t) {
		return nullptr;
	}
	if (p_path.is_empty() || p_path == ".") {
		return t->get_current_scene() ? t->get_current_scene() : (Node *)t->get_root();
	}
	if (p_path.begins_with("/")) {
		return t->get_root()->get_node_or_null(NodePath(p_path));
	}
	Node *base = t->get_current_scene() ? t->get_current_scene() : (Node *)t->get_root();
	return base->get_node_or_null(NodePath(p_path));
}

static Dictionary _game_state(const Dictionary &p_args) {
	SceneTree *t = _tree();
	ClawkuMCP *m = ClawkuMCP::get_singleton();
	Dictionary d;
	d["fps"] = Engine::get_singleton()->get_frames_per_second();
	d["frame"] = (int64_t)Engine::get_singleton()->get_process_frames();
	d["seconds"] = OS::get_singleton()->get_ticks_msec() / 1000.0;
	if (t) {
		Node *s = t->get_current_scene();
		d["scene"] = s ? s->get_scene_file_path() : String();
		d["scene_root"] = s ? String(s->get_name()) : String();
		d["paused"] = t->is_paused();
		Vector2i size = t->get_root()->get_size();
		d["window"] = Array{ size.x, size.y };
		d["nodes"] = t->get_node_count();
	}
	Array actions;
	TypedArray<StringName> all = InputMap::get_singleton()->get_actions();
	for (int i = 0; i < all.size(); i++) {
		String a = all[i];
		if (!a.begins_with("ui_") || a == "ui_accept" || a == "ui_cancel") {
			actions.push_back(a);
		}
	}
	d["actions"] = actions;
	if (m && m->logger) {
		MutexLock lock(m->logger->mutex);
		d["errors"] = (int64_t)m->logger->errors;
		d["log_seq"] = (int64_t)(m->logger->next_seq - 1);
	}
	return d;
}

static Dictionary _game_rig_status(const Dictionary &p_args) {
	Node *actor = _find(p_args.get("path", ""));
	Node *scene = _tree() ? _tree()->get_current_scene() : nullptr;
	if (!actor || !scene || (actor != scene && !scene->is_ancestor_of(actor))) {
		return fail("The running scene has no such actor.");
	}
	Dictionary info;
	info["scene"] = scene->get_scene_file_path();
	info["path"] = String(scene->get_path_to(actor));
	info["binding"] = actor->get_meta("studio_rig", Dictionary());
	info["live"] = actor->get_meta("_studio_live_rig", Dictionary());
	info["frame"] = (int64_t)Engine::get_singleton()->get_physics_frames();
	return info;
}

static Dictionary _game_tree(const Dictionary &p_args) {
	Node *n = _find(p_args.get("path", ""));
	if (!n) {
		return fail("No such node: " + String(p_args.get("path", "")));
	}
	Array out;
	walk(n, n, out, int(p_args.get("limit", 400)), 0, int(p_args.get("depth", 12)));
	Dictionary d;
	d["root"] = String(n->get_path());
	d["nodes"] = out;
	d["truncated"] = out.size() >= int(p_args.get("limit", 400));
	return d;
}

static Dictionary _game_screenshot(const Dictionary &p_args) {
	SceneTree *t = _tree();
	if (!t) {
		return fail("No game tree.");
	}
	Ref<ViewportTexture> tex = t->get_root()->get_texture();
	Ref<Image> img = tex.is_valid() ? tex->get_image() : Ref<Image>();
	if (img.is_null() || img->is_empty()) {
		return fail("This game draws nothing (it runs headless): play it with a window, off-screen if needed.");
	}
	int max_w = int(p_args.get("max_width", 1280));
	if (max_w > 0 && img->get_width() > max_w) {
		img->resize(max_w, MAX(1, img->get_height() * max_w / img->get_width()), Image::INTERPOLATE_BILINEAR);
	}
	Dictionary d;
	d["width"] = img->get_width();
	d["height"] = img->get_height();
	d["frame"] = (int64_t)Engine::get_singleton()->get_process_frames();
	String save = p_args.get("save_to", "");
	if (!save.is_empty()) {
		if (!save.begins_with("user://") && !save.is_absolute_path()) {
			return fail("save_to must be user:// or an absolute path.");
		}
		img->save_png(save);
		d["saved"] = save;
	}
	if (bool(p_args.get("inline", true))) {
		d["_image"] = png_base64(img);
	}
	return d;
}

static Ref<InputEventKey> _key(const String &p_name, bool p_pressed) {
	Ref<InputEventKey> k;
	k.instantiate();
	Key code = find_keycode(p_name);
	k->set_keycode(code);
	k->set_physical_keycode(code);
	k->set_pressed(p_pressed);
	return k;
}

static Dictionary _game_input(const Dictionary &p_args) {
	ClawkuMCP *m = ClawkuMCP::get_singleton();
	Input *in = Input::get_singleton();
	int frames = int(p_args.get("frames", 6));
	Array did;
	if (p_args.has("action")) {
		String a = p_args["action"];
		if (!InputMap::get_singleton()->has_action(a)) {
			return fail("No input action '" + a + "'. game_state lists them.");
		}
		m->hold_action(a, frames);
		did.push_back("held action " + a + " for " + itos(frames) + " frames");
	}
	if (p_args.has("key")) {
		String k = p_args["key"];
		if (find_keycode(k) == Key::NONE) {
			return fail("Unknown key '" + k + "' (use names like W, Space, Escape, Enter, Left).");
		}
		in->parse_input_event(_key(k, true));
		m->later_event(_key(k, false), frames);
		did.push_back("held key " + k + " for " + itos(frames) + " frames");
	}
	if (p_args.has("click") || p_args.has("move_to")) {
		bool click = p_args.has("click");
		Array at = click ? Array(p_args["click"]) : Array(p_args["move_to"]);
		if (at.size() != 2) {
			return fail("click / move_to take [x, y] in window pixels.");
		}
		Vector2 pos(at[0], at[1]);
		Ref<InputEventMouseMotion> mv;
		mv.instantiate();
		mv->set_position(pos);
		mv->set_global_position(pos);
		in->parse_input_event(mv);
		if (click) {
			MouseButton btn = String(p_args.get("button", "left")) == "right" ? MouseButton::RIGHT : MouseButton::LEFT;
			Ref<InputEventMouseButton> down;
			down.instantiate();
			down->set_position(pos);
			down->set_global_position(pos);
			down->set_button_index(btn);
			down->set_pressed(true);
			in->parse_input_event(down);
			Ref<InputEventMouseButton> up = down->duplicate();
			up->set_pressed(false);
			m->later_event(up, MAX(1, MIN(frames, 3)));
			did.push_back(vformat("clicked at %d,%d", int(pos.x), int(pos.y)));
		} else {
			did.push_back(vformat("moved the mouse to %d,%d", int(pos.x), int(pos.y)));
		}
	}
	if (did.is_empty()) {
		return fail("Give action, key, click or move_to.");
	}
	Dictionary d;
	d["did"] = did;
	d["frame"] = (int64_t)Engine::get_singleton()->get_process_frames();
	return d;
}

static Dictionary _game_eval(const Dictionary &p_args) {
	String code = p_args.get("expression", "");
	if (code.is_empty()) {
		return fail("Give an expression, e.g. get_node(\"HUD\").visible or score.");
	}
	Node *base = _find(p_args.get("node", ""));
	if (!base) {
		return fail("No such node: " + String(p_args.get("node", "")));
	}
	// The engine's singletons by name (Input, Engine, OS, Time, ...) and the game's autoloads.
	Vector<String> names;
	Array values;
	List<Engine::Singleton> singletons;
	Engine::get_singleton()->get_singletons(&singletons);
	for (const Engine::Singleton &sg : singletons) {
		if (sg.ptr && !String(sg.name).begins_with("_")) {
			names.push_back(sg.name);
			values.push_back(sg.ptr);
		}
	}
	SceneTree *t = _tree();
	for (int i = 0; t && i < t->get_root()->get_child_count(); i++) {
		Node *c = t->get_root()->get_child(i);
		if (c != t->get_current_scene() && !names.has(String(c->get_name()))) {
			names.push_back(c->get_name());
			values.push_back(c);
		}
	}
	Ref<Expression> e;
	e.instantiate();
	if (e->parse(code, names) != OK) {
		return fail("The expression does not parse: " + e->get_error_text());
	}
	Variant v = e->execute(values, base, false, false);
	if (e->has_execute_failed()) {
		return fail("The expression failed: " + e->get_error_text());
	}
	Dictionary d;
	d["node"] = String(base->get_path());
	d["value"] = to_json(v);
	d["type"] = Variant::get_type_name(v.get_type());
	return d;
}

static Dictionary _game_log(const Dictionary &p_args) {
	ClawkuMCP *m = ClawkuMCP::get_singleton();
	Dictionary d;
	d["entries"] = m->logger->since(uint64_t(int64_t(p_args.get("since", 0))), int(p_args.get("limit", 200)), bool(p_args.get("errors_only", false)));
	return d;
}

void clawku_mcp_register_game_tools(ClawkuMCP *p_mcp) {
	Dictionary none;
	p_mcp->add_tool("game_state", "The running game: fps, frame, current scene, paused, window size, its input actions, error count and the latest log number.", schema(none), true, false, _game_state);

	Dictionary tree;
	tree["path"] = prop("string", "Node path (relative to the current scene, or absolute /root/...). Default: the current scene.");
	tree["limit"] = prop("integer", "At most this many nodes (default 400).");
	tree["depth"] = prop("integer", "How deep (default 12).");
	p_mcp->add_tool("game_rig_status", "Check the live character revision and movement driver.", schema(tree.duplicate(), Array{ "path" }), true, false, _game_rig_status);
	p_mcp->add_tool("game_tree", "The running game's node tree: each node's path, type, script, position or screen rect, visibility and text.", schema(tree), true, false, _game_tree);

	Dictionary shot;
	shot["max_width"] = prop("integer", "Scale down to this width (default 1280, 0 = full size).");
	shot["save_to"] = prop("string", "Also save the PNG here (user:// or an absolute path).");
	shot["inline"] = prop("boolean", "Return the picture in the reply (default true).");
	p_mcp->add_tool("game_screenshot", "A picture of what the game shows right now.", schema(shot), true, false, _game_screenshot);

	Dictionary input;
	input["action"] = prop("string", "An input action to hold (see game_state).");
	input["key"] = prop("string", "A key to hold: W, A, S, D, Space, Enter, Escape, Left, Right, Up, Down, ...");
	input["click"] = prop("array", "[x, y] window pixels: move there and click.");
	input["move_to"] = prop("array", "[x, y] window pixels: move the mouse there.");
	input["button"] = prop("string", "left (default) or right.");
	input["frames"] = prop("integer", "How many frames to hold it (default 6).");
	p_mcp->add_tool("game_input", "Play the game: hold an action or key for some frames, click, or move the mouse. Returns at once; look with game_screenshot or game_state after.", schema(input), false, false, _game_input);

	Dictionary ev;
	ev["expression"] = prop("string", "A Godot Expression run on the node: read a value (score, get_node(\"HUD\").visible) or call a method (start_wave()).");
	ev["node"] = prop("string", "The node it runs on (default: the current scene).");
	p_mcp->add_tool("game_eval", "Read or poke the running game's state with a Godot Expression.", schema(ev, Array{ "expression" }), false, false, _game_eval);

	Dictionary log;
	log["since"] = prop("integer", "Only entries after this number (game_state gives the latest).");
	log["errors_only"] = prop("boolean", "Only errors and warnings.");
	log["limit"] = prop("integer", "At most this many, the newest (default 200).");
	p_mcp->add_tool("game_log", "The running game's prints, errors and warnings, with file and line.", schema(log), true, false, _game_log);
}
