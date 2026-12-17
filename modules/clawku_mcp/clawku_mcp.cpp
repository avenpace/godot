/**************************************************************************/
/*  clawku_mcp.cpp                                                        */
/*  The server: HTTP + JSON-RPC 2.0 (MCP "streamable HTTP", plain JSON    */
/*  replies), the tool table, the log ring, the editor -> game forward.   */
/**************************************************************************/

#include "clawku_mcp.h"

#include "scene/gui/base_button.h"

#include <cstdio>

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/crypto/crypto_core.h"
#include "core/debugger/engine_debugger.h"
#include "core/debugger/script_debugger.h"
#include "core/input/input.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/resource_loader.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/version.h"
#include "servers/display/display_server.h"
#include "scene/3d/node_3d.h"
#include "scene/2d/node_2d.h"
#include "scene/gui/control.h"
#include "scene/main/node.h"

#ifdef TOOLS_ENABLED
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#endif

ClawkuMCP *ClawkuMCP::singleton = nullptr;

static const int MAX_LOG = 3000;
static const int MAX_REQUEST = 8 * 1024 * 1024;
static const char *PROTOCOL = "2025-06-18";

// ------------------------------------------------------------------ log
void ClawkuMCPLogger::add(const String &p_kind, const String &p_text, const String &p_file, int p_line) {
	MutexLock lock(mutex);
	Entry e;
	e.seq = next_seq++;
	e.time = OS::get_singleton()->get_ticks_msec() / 1000.0;
	e.kind = p_kind;
	e.text = p_text.strip_edges(false, true).left(4000);
	e.file = p_file;
	e.line = p_line;
	if (p_kind != "print") {
		errors++;
	}
	entries.push_back(e);
	while (entries.size() > MAX_LOG) {
		entries.pop_front();
	}
}

Array ClawkuMCPLogger::since(uint64_t p_seq, int p_limit, bool p_errors_only) {
	MutexLock lock(mutex);
	Array out;
	for (const Entry &e : entries) {
		if (e.seq <= p_seq || (p_errors_only && e.kind == "print")) {
			continue;
		}
		Dictionary d;
		d["seq"] = (int64_t)e.seq;
		d["t"] = e.time;
		d["kind"] = e.kind;
		d["text"] = e.text;
		if (!e.file.is_empty()) {
			d["file"] = e.file;
			d["line"] = e.line;
		}
		out.push_back(d);
	}
	while (p_limit > 0 && out.size() > p_limit) {
		out.remove_at(0);
	}
	return out;
}

void ClawkuMCPLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	char buf[4096];
	va_list copy;
	va_copy(copy, p_list);
	vsnprintf(buf, sizeof(buf), p_format, copy);
	va_end(copy);
	add(p_err ? "error" : "print", String::utf8(buf));
}

void ClawkuMCPLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	String kind = p_type == ERR_WARNING ? "warning" : (p_type == ERR_SCRIPT ? "script" : (p_type == ERR_SHADER ? "shader" : "error"));
	String text = (p_rationale && p_rationale[0]) ? String::utf8(p_rationale) : String::utf8(p_code ? p_code : "");
	if (p_rationale && p_rationale[0] && p_code && p_code[0]) {
		text = String::utf8(p_rationale) + " (" + String::utf8(p_code) + ")";
	}
	add(kind, text, String::utf8(p_file ? p_file : ""), p_line);
}

// ------------------------------------------------------------------ helpers
namespace ClawkuMCPUtil {

Dictionary schema(const Dictionary &p_props, const Array &p_required) {
	Dictionary s;
	s["type"] = "object";
	s["properties"] = p_props;
	if (!p_required.is_empty()) {
		s["required"] = p_required;
	}
	return s;
}

Dictionary prop(const String &p_type, const String &p_description) {
	Dictionary d;
	if (!p_type.is_empty()) {
		d["type"] = p_type;
	}
	d["description"] = p_description;
	return d;
}

Dictionary fail(const String &p_message) {
	Dictionary d;
	d["error"] = p_message;
	return d;
}

Variant to_json(const Variant &p_value) {
	switch (p_value.get_type()) {
		case Variant::NIL:
		case Variant::BOOL:
		case Variant::INT:
		case Variant::FLOAT:
		case Variant::STRING:
			return p_value;
		case Variant::STRING_NAME:
		case Variant::NODE_PATH:
			return String(p_value);
		case Variant::VECTOR2: {
			Vector2 v = p_value;
			Array a = { v.x, v.y };
			return a;
		}
		case Variant::VECTOR2I: {
			Vector2i v = p_value;
			Array a = { v.x, v.y };
			return a;
		}
		case Variant::VECTOR3: {
			Vector3 v = p_value;
			Array a = { v.x, v.y, v.z };
			return a;
		}
		case Variant::VECTOR3I: {
			Vector3i v = p_value;
			Array a = { v.x, v.y, v.z };
			return a;
		}
		case Variant::COLOR: {
			Color c = p_value;
			return "#" + c.to_html(c.a < 1.0);
		}
		case Variant::OBJECT: {
			Object *o = p_value;
			if (!o) {
				return Variant();
			}
			Resource *r = Object::cast_to<Resource>(o);
			if (r && !r->get_path().is_empty()) {
				return r->get_path();
			}
			Node *n = Object::cast_to<Node>(o);
			if (n && n->is_inside_tree()) {
				return String(n->get_path());
			}
			return "<" + o->get_class() + ">";
		}
		case Variant::ARRAY: {
			Array in = p_value;
			Array out;
			for (int i = 0; i < MIN(in.size(), 200); i++) {
				out.push_back(to_json(in[i]));
			}
			return out;
		}
		case Variant::DICTIONARY: {
			Dictionary in = p_value;
			Dictionary out;
			for (const KeyValue<Variant, Variant> &kv : in) {
				out[String(kv.key)] = to_json(kv.value);
			}
			return out;
		}
		default:
			return p_value.stringify().left(500);
	}
}

Variant coerce(const Variant &p_current, const Variant &p_value) {
	Variant::Type t = p_current.get_type();
	if (p_value.get_type() == Variant::ARRAY) {
		Array a = p_value;
		if (t == Variant::VECTOR3 && a.size() == 3) {
			return Vector3(a[0], a[1], a[2]);
		}
		if (t == Variant::VECTOR3I && a.size() == 3) {
			return Vector3i(int(a[0]), int(a[1]), int(a[2]));
		}
		if (t == Variant::VECTOR2 && a.size() == 2) {
			return Vector2(a[0], a[1]);
		}
		if (t == Variant::VECTOR2I && a.size() == 2) {
			return Vector2i(int(a[0]), int(a[1]));
		}
		if (t == Variant::COLOR && a.size() >= 3) {
			return Color(a[0], a[1], a[2], a.size() > 3 ? float(a[3]) : 1.0f);
		}
	}
	if (p_value.get_type() == Variant::STRING) {
		String s = p_value;
		if (t == Variant::COLOR) {
			return Color::from_string(s, Color());
		}
		if (t == Variant::NODE_PATH) {
			return NodePath(s);
		}
		if (t == Variant::STRING_NAME) {
			return StringName(s);
		}
		if ((t == Variant::OBJECT || t == Variant::NIL) && s.begins_with("res://") && ResourceLoader::exists(s)) {
			return ResourceLoader::load(s);
		}
	}
	if (t == Variant::INT && p_value.get_type() == Variant::FLOAT) {
		return int64_t(double(p_value));
	}
	if (t == Variant::FLOAT && p_value.get_type() == Variant::INT) {
		return double(int64_t(p_value));
	}
	return p_value;
}

bool safe_res_path(const String &p_path) {
	return p_path.begins_with("res://") && !p_path.contains("..") && !p_path.begins_with("res://.godot/") && !p_path.contains("\\");
}

String png_base64(const Ref<Image> &p_image) {
	Vector<uint8_t> png = p_image->save_png_to_buffer();
	return CryptoCore::b64_encode_str(png.ptr(), png.size());
}

Dictionary node_view(Node *p_root, Node *p_node) {
	Dictionary d;
	d["path"] = p_root == p_node ? String(".") : String(p_root->get_path_to(p_node));
	d["name"] = String(p_node->get_name());
	d["type"] = p_node->get_class();
	Ref<Script> sc = p_node->get_script();
	if (sc.is_valid() && !sc->get_path().is_empty()) {
		d["script"] = sc->get_path();
	}
	if (!p_node->get_scene_file_path().is_empty() && p_node != p_root) {
		d["scene"] = p_node->get_scene_file_path();
	}
	if (Node3D *n3 = Object::cast_to<Node3D>(p_node)) {
		d["position"] = to_json(n3->is_inside_tree() ? n3->get_global_position() : n3->get_position());
		d["visible"] = n3->is_visible();
	} else if (Node2D *n2 = Object::cast_to<Node2D>(p_node)) {
		d["position"] = to_json(n2->is_inside_tree() ? n2->get_global_position() : n2->get_position());
		d["visible"] = n2->is_visible();
	} else if (Control *c = Object::cast_to<Control>(p_node)) {
		d["rect"] = Array{ c->get_global_position().x, c->get_global_position().y, c->get_size().x, c->get_size().y };
		d["visible"] = c->is_visible_in_tree();
		if (BaseButton *bb = Object::cast_to<BaseButton>(c)) {
			d["disabled"] = bb->is_disabled();
		}
		if (c->has_method("get_text")) {
			String text = c->call("get_text");
			if (!text.is_empty()) {
				d["text"] = text.left(200);
			}
		}
	}
	d["children"] = p_node->get_child_count();
	return d;
}

void walk(Node *p_root, Node *p_node, Array &r_out, int p_limit, int p_depth, int p_max_depth) {
	if (r_out.size() >= p_limit) {
		return;
	}
	r_out.push_back(node_view(p_root, p_node));
	if (p_depth >= p_max_depth) {
		return;
	}
	if (Engine::get_singleton()->is_editor_hint() && p_node != p_root && !p_node->get_scene_file_path().is_empty() && !p_root->is_editable_instance(p_node)) {
		return; // an instanced scene: one node in the editor, like the Scene dock shows it
	}
	for (int i = 0; i < p_node->get_child_count(); i++) {
		walk(p_root, p_node->get_child(i), r_out, p_limit, p_depth + 1, p_max_depth);
	}
}

} // namespace ClawkuMCPUtil

using namespace ClawkuMCPUtil;

// ------------------------------------------------------------------ server
ClawkuMCP::ClawkuMCP() {
	singleton = this;
	logger = memnew(ClawkuMCPLogger);
	OS::get_singleton()->add_logger(logger); // the OS owns and frees it
}

ClawkuMCP::~ClawkuMCP() {
	if (server.is_valid()) {
		server->stop();
	}
	if (role == ROLE_EDITOR) {
		String path = ProjectSettings::get_singleton()->globalize_path("res://.godot/clawku_mcp.json");
		DirAccess::remove_absolute(path);
	}
	singleton = nullptr;
}

void ClawkuMCP::add_tool(const String &p_name, const String &p_description, const Dictionary &p_schema, bool p_read_only, bool p_destructive, ToolFn p_fn) {
	Tool t;
	t.name = p_name;
	t.description = p_description;
	t.input_schema = p_schema;
	t.read_only = p_read_only;
	t.destructive = p_destructive;
	t.fn = p_fn;
	tools.push_back(t);
}

void ClawkuMCP::hold_action(const String &p_action, int p_frames) {
	Ref<InputEventAction> down;
	down.instantiate();
	down->set_action(p_action);
	down->set_pressed(true);
	down->set_strength(1.0);
	Input::get_singleton()->parse_input_event(down);
	Ref<InputEventAction> up;
	up.instantiate();
	up->set_action(p_action);
	up->set_pressed(false);
	later_event(up, p_frames);
}

void ClawkuMCP::later_event(const Ref<InputEvent> &p_event, int p_frames) {
	PendingRelease r;
	r.event = p_event;
	r.release_frame = Engine::get_singleton()->get_process_frames() + MAX(2, p_frames);
	releases.push_back(r);
}

bool ClawkuMCP::_listen(int p_port) {
	server.instantiate();
	if (server->listen(p_port, IPAddress("127.0.0.1")) != OK) {
		server.unref();
		return false;
	}
	port = server->get_local_port();
	return true;
}

static String _random_hex(int p_bytes) {
	Vector<uint8_t> b;
	b.resize(p_bytes);
	if (CryptoCore::generate_random(b.ptrw(), p_bytes) != OK) {
		return String();
	}
	return String::hex_encode_buffer(b.ptr(), p_bytes);
}

void ClawkuMCP::_write_announcement() {
	Dictionary d;
	d["url"] = vformat("http://127.0.0.1:%d/mcp", port);
	d["port"] = port;
	d["token"] = token;
	d["pid"] = OS::get_singleton()->get_process_id();
	d["godot"] = GODOT_VERSION_FULL_CONFIG;
	d["server"] = "clawku-godot";
	d["executable"] = OS::get_singleton()->get_executable_path();
	String path = ProjectSettings::get_singleton()->globalize_path("res://.godot/clawku_mcp.json");
	DirAccess::make_dir_recursive_absolute(path.get_base_dir());
	Ref<FileAccess> f = FileAccess::open(path, FileAccess::WRITE);
	if (f.is_valid()) {
#ifdef UNIX_ENABLED
		// The editor may be saving to a temporary file which it renames on close.
		ERR_FAIL_COND(FileAccess::set_unix_permissions(f->get_path_absolute(), 0600) != OK);
#endif
		f->store_string(JSON::stringify(d, "  "));
	}
}

void ClawkuMCP::_decide_role() {
	OS *os = OS::get_singleton();
	if (os->has_environment("CLAWKU_MCP") && os->get_environment("CLAWKU_MCP") == "0") {
		role = ROLE_NONE;
		return;
	}
#ifdef TOOLS_ENABLED
	if (Engine::get_singleton()->is_editor_hint()) {
		if (!EditorNode::get_singleton() || !EditorInterface::get_singleton()) {
			if (Engine::get_singleton()->is_project_manager_hint()) {
				role = ROLE_NONE; // the project list: nothing to serve
			}
			return; // the editor is still starting: decide on a later frame
		}
		int want = os->has_environment("CLAWKU_MCP_PORT") ? os->get_environment("CLAWKU_MCP_PORT").to_int() : 0;
		if (!_listen(want) && !_listen(0)) {
			role = ROLE_NONE;
			return;
		}
		token = os->has_environment("CLAWKU_MCP_TOKEN") ? os->get_environment("CLAWKU_MCP_TOKEN") : _random_hex(16);
		if (token.is_empty()) {
			server->stop();
			role = ROLE_NONE;
			return;
		}
		// Pick the port the games it plays will serve on, and hand it (and the token) down to them.
		Ref<TCPServer> probe;
		probe.instantiate();
		if (probe->listen(0, IPAddress("127.0.0.1")) == OK) {
			game_port = probe->get_local_port();
			probe->stop();
		}
		os->set_environment("CLAWKU_MCP_GAME_PORT", itos(game_port));
		os->set_environment("CLAWKU_MCP_GAME_TOKEN", token);
		clawku_mcp_register_editor_tools(this);
		clawku_mcp_register_game_tools(this); // listed by the editor, forwarded to the game
		role = ROLE_EDITOR;
		_write_announcement();
		print_line(vformat("Clawku MCP: the editor serves http://127.0.0.1:%d/mcp", port));
		return;
	}
#endif
	if (os->has_environment("CLAWKU_MCP_GAME_PORT") && os->get_environment("CLAWKU_MCP_GAME_PORT").to_int() > 0) {
		if (!_listen(os->get_environment("CLAWKU_MCP_GAME_PORT").to_int())) {
			role = ROLE_NONE;
			return;
		}
		token = os->get_environment("CLAWKU_MCP_GAME_TOKEN");
		if (token.is_empty()) {
			server->stop();
			role = ROLE_NONE;
			return;
		}
		if (os->has_environment("CLAWKU_MCP_OFFSCREEN") && os->get_environment("CLAWKU_MCP_OFFSCREEN") == "1" && DisplayServer::get_singleton()) {
			// Interactive Studio sessions keep the game on their private display. Automated
			// play-tests still run outside all displays.
			DisplayServer *ds = DisplayServer::get_singleton();
			Point2i position(-4000, -4000);
			if (os->has_environment("CLAWKU_MCP_WORKSPACE")) {
				int screen = os->get_environment("CLAWKU_MCP_WORKSPACE").to_int();
				if (screen >= 0 && screen < ds->get_screen_count()) {
					Rect2i rect = ds->screen_get_usable_rect(screen);
					Size2i space = rect.size - Size2i(0, 80);
					Size2i size = ds->window_get_size();
					if (size.x > 0 && size.y > 0 && String(GLOBAL_GET("display/window/stretch/mode")) != "disabled") {
						// Scale a stretch-enabled game to the display without changing its aspect.
						size = Size2i(Vector2(size) * MIN(float(space.x) / size.x, float(space.y) / size.y) * 0.9f);
					} else {
						size = size.min(space);
					}
					if (size != ds->window_get_size()) {
						ds->window_set_size(size);
					}
					position = rect.position + Point2i(0, 80) + (space - size) / 2;
				}
			}
			ds->window_set_position(position);
			Input::get_singleton()->set_keep_pressed_events(true);
			Input::get_singleton()->set_use_accumulated_input(true); // events queue to the next frame
			if (!os->has_environment("CLAWKU_MCP_WORKSPACE") && EngineDebugger::is_active() && EngineDebugger::get_script_debugger()) {
				// Nobody is at the debugger to press Continue: an error is logged and the game plays on.
				EngineDebugger::get_script_debugger()->set_ignore_error_breaks(true);
				EngineDebugger::get_script_debugger()->set_skip_breakpoints(true);
			}
		}
		clawku_mcp_register_game_tools(this);
		role = ROLE_GAME;
		print_line(vformat("Clawku MCP: the game serves http://127.0.0.1:%d/mcp", port));
		return;
	}
	role = ROLE_NONE;
}

void ClawkuMCP::poll() {
	// Progress dialogs can run nested main loop iterations (notably Save Scene).
	// Never dispatch an in-flight request twice or invalidate its connection.
	if (polling) {
		return;
	}
	frames++;
	// Input goes through the engine's event queue, delivered at the start of a frame (before the
	// game's _process reads it), and is let go after real frames, not after calls of this poll.
	uint64_t now = Engine::get_singleton()->get_process_frames();
	for (List<PendingRelease>::Element *e = releases.front(); e;) {
		List<PendingRelease>::Element *next = e->next();
		if (now >= e->get().release_frame) {
			Input::get_singleton()->parse_input_event(e->get().event);
			releases.erase(e);
		}
		e = next;
	}
	if (role == ROLE_UNDECIDED) {
		_decide_role();
	}
	if (server.is_null()) {
		return;
	}
	polling = true;
	while (server->is_connection_available()) {
		Conn c;
		c.peer = server->take_connection();
		c.opened_msec = OS::get_singleton()->get_ticks_msec();
		conns.push_back(c);
	}
	for (List<Conn>::Element *e = conns.front(); e;) {
		List<Conn>::Element *next = e->next();
		Conn &c = e->get();
		c.peer->poll();
		bool done = c.peer->get_status() != StreamPeerTCP::STATUS_CONNECTED;
		if (!done) {
			_serve(c);
			done = _handle(c) || OS::get_singleton()->get_ticks_msec() - c.opened_msec > 30000;
		}
		if (done) {
			c.peer->disconnect_from_host();
			conns.erase(e);
		}
		e = next;
	}
	polling = false;
}

void ClawkuMCP::_serve(Conn &p_conn) {
	int avail = p_conn.peer->get_available_bytes();
	if (avail <= 0 || p_conn.buffer.size() + avail > MAX_REQUEST) {
		return;
	}
	int old = p_conn.buffer.size();
	p_conn.buffer.resize(old + avail);
	int got = 0;
	p_conn.peer->get_partial_data(p_conn.buffer.ptrw() + old, avail, got);
	p_conn.buffer.resize(old + got);
}

void ClawkuMCP::_respond(Ref<StreamPeerTCP> p_peer, int p_status, const String &p_body, const String &p_type) {
	CharString body = p_body.utf8();
	String reason = p_status == 200 ? "OK" : (p_status == 202 ? "Accepted" : (p_status == 401 ? "Unauthorized" : (p_status == 403 ? "Forbidden" : (p_status == 404 ? "Not Found" : (p_status == 405 ? "Method Not Allowed" : "Bad Request")))));
	String head = vformat("HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n", p_status, reason, p_type, body.length());
	CharString h = head.utf8();
	p_peer->set_no_delay(true);
	p_peer->put_data((const uint8_t *)h.get_data(), h.length());
	if (body.length()) {
		p_peer->put_data((const uint8_t *)body.get_data(), body.length());
	}
}

bool ClawkuMCP::_handle(Conn &p_conn) {
	const Vector<uint8_t> &b = p_conn.buffer;
	int head_end = -1;
	for (int i = 3; i < b.size(); i++) {
		if (b[i - 3] == '\r' && b[i - 2] == '\n' && b[i - 1] == '\r' && b[i] == '\n') {
			head_end = i + 1;
			break;
		}
	}
	if (head_end < 0) {
		return false;
	}
	String head = String::utf8((const char *)b.ptr(), head_end);
	Vector<String> lines = head.split("\r\n", false);
	if (lines.is_empty()) {
		return true;
	}
	Vector<String> first = lines[0].split(" ");
	String method = first.size() > 0 ? first[0] : "";
	String path = first.size() > 1 ? first[1].get_slice("?", 0) : "";
	HashMap<String, String> headers;
	for (int i = 1; i < lines.size(); i++) {
		int colon = lines[i].find(":");
		if (colon > 0) {
			headers[lines[i].left(colon).strip_edges().to_lower()] = lines[i].substr(colon + 1).strip_edges();
		}
	}
	int length = headers.has("content-length") ? headers["content-length"].to_int() : 0;
	if (length < 0 || length > MAX_REQUEST) {
		_respond(p_conn.peer, 400, "{\"error\":\"too large\"}");
		return true;
	}
	if (b.size() < head_end + length) {
		return false; // the body is still arriving
	}
	// Only this machine's own tools: reject browser pages (DNS rebinding) and anyone without the token.
	if (headers.has("origin")) {
		String o = headers["origin"];
		if (!o.begins_with("http://127.0.0.1") && !o.begins_with("http://localhost")) {
			_respond(p_conn.peer, 403, "{\"error\":\"origin\"}");
			return true;
		}
	}
	if (path == "/health") {
		Dictionary d;
		d["ok"] = true;
		d["role"] = role == ROLE_EDITOR ? "editor" : "game";
		_respond(p_conn.peer, 200, JSON::stringify(d));
		return true;
	}
	if (path != "/mcp") {
		_respond(p_conn.peer, 404, "{\"error\":\"not found\"}");
		return true;
	}
	if (!token.is_empty() && (!headers.has("authorization") || headers["authorization"] != "Bearer " + token)) {
		_respond(p_conn.peer, 401, "{\"error\":\"token\"}");
		return true;
	}
	if (method != "POST") {
		_respond(p_conn.peer, 405, "{\"error\":\"POST JSON-RPC to /mcp\"}");
		return true;
	}
	String body = String::utf8((const char *)b.ptr() + head_end, length);
	Ref<JSON> json;
	json.instantiate();
	if (json->parse(body) != OK) {
		Dictionary err;
		err["jsonrpc"] = "2.0";
		err["id"] = Variant();
		Dictionary e;
		e["code"] = -32700;
		e["message"] = "Parse error: " + json->get_error_message();
		err["error"] = e;
		_respond(p_conn.peer, 400, JSON::stringify(err));
		return true;
	}
	Variant req = json->get_data();
	if (req.get_type() == Variant::ARRAY) {
		Array in = req;
		Array out;
		for (int i = 0; i < in.size(); i++) {
			if (in[i].get_type() == Variant::DICTIONARY) {
				Variant r = _rpc(in[i]);
				if (r.get_type() != Variant::NIL) {
					out.push_back(r);
				}
			}
		}
		if (out.is_empty()) {
			_respond(p_conn.peer, 202, "");
		} else {
			_respond(p_conn.peer, 200, JSON::stringify(out));
		}
		return true;
	}
	if (req.get_type() != Variant::DICTIONARY) {
		_respond(p_conn.peer, 400, "{\"error\":\"not JSON-RPC\"}");
		return true;
	}
	Variant r = _rpc(req);
	if (r.get_type() == Variant::NIL) {
		_respond(p_conn.peer, 202, "");
	} else {
		_respond(p_conn.peer, 200, JSON::stringify(r));
	}
	return true;
}

Variant ClawkuMCP::_rpc(const Dictionary &p_request) {
	String m = p_request.get("method", "");
	if (!p_request.has("id")) {
		return Variant(); // a notification ("notifications/initialized", ...)
	}
	Variant id = p_request["id"];
	if (id.get_type() == Variant::FLOAT && double(id) == Math::floor(double(id))) {
		id = int64_t(double(id));
	}
	Dictionary params = p_request.get("params", Dictionary());
	Dictionary reply;
	reply["jsonrpc"] = "2.0";
	reply["id"] = id;
	if (m == "initialize") {
		Dictionary r;
		String want = params.get("protocolVersion", PROTOCOL);
		r["protocolVersion"] = want.is_empty() ? String(PROTOCOL) : want;
		Dictionary caps;
		Dictionary tcap;
		tcap["listChanged"] = false;
		caps["tools"] = tcap;
		r["capabilities"] = caps;
		Dictionary info;
		info["name"] = role == ROLE_EDITOR ? "clawku-godot-editor" : "clawku-godot-game";
		info["version"] = GODOT_VERSION_FULL_CONFIG;
		r["serverInfo"] = info;
		r["instructions"] = role == ROLE_EDITOR
				? "The Godot editor of this project (Clawku Studio build). Edit scenes, nodes, files and scripts; check scripts; play the game and drive it with the game_* tools (screenshot, input, tree, eval, log)."
				: "A Godot game the editor is playing (Clawku Studio build): look at it, press its actions, read its state and log.";
		reply["result"] = r;
		return reply;
	}
	if (m == "ping") {
		reply["result"] = Dictionary();
		return reply;
	}
	if (m == "tools/list") {
		Array list;
		for (const Tool &t : tools) {
			Dictionary d;
			d["name"] = t.name;
			d["description"] = t.description;
			d["inputSchema"] = t.input_schema;
			Dictionary ann;
			ann["readOnlyHint"] = t.read_only;
			ann["destructiveHint"] = t.destructive;
			ann["openWorldHint"] = false;
			d["annotations"] = ann;
			list.push_back(d);
		}
		Dictionary r;
		r["tools"] = list;
		reply["result"] = r;
		return reply;
	}
	if (m == "tools/call") {
		String name = params.get("name", "");
		Dictionary args = params.get("arguments", Dictionary());
		bool known = false;
		for (const Tool &t : tools) {
			known = known || t.name == name;
		}
		if (!known) {
			Dictionary e;
			e["code"] = -32602;
			e["message"] = "Unknown tool: " + name;
			reply["error"] = e;
			return reply;
		}
#ifdef TOOLS_ENABLED
		if (role == ROLE_EDITOR && name.begins_with("game_")) {
			// The game is its own process: pass the call on and hand its answer back.
			Dictionary fwd = p_request.duplicate();
			Dictionary got = forward(game_port, token, fwd, 15000);
			if (got.has("result") || got.has("error")) {
				got["id"] = id;
				return got;
			}
			reply["result"] = _tool_result(fail(String(got.get("transport_error", "The game is not running: call play first."))));
			return reply;
		}
#endif
		reply["result"] = _tool_result(_call_tool(name, args));
		return reply;
	}
	Dictionary e;
	e["code"] = -32601;
	e["message"] = "Method not found: " + m;
	reply["error"] = e;
	return reply;
}

Dictionary ClawkuMCP::_call_tool(const String &p_name, const Dictionary &p_args) {
	for (const Tool &t : tools) {
		if (t.name == p_name) {
			return t.fn(p_args);
		}
	}
	return fail("Unknown tool: " + p_name);
}

Dictionary ClawkuMCP::_tool_result(const Dictionary &p_out) {
	Dictionary out = p_out.duplicate();
	Array content;
	if (out.has("_image")) {
		Dictionary img;
		img["type"] = "image";
		img["data"] = out["_image"];
		img["mimeType"] = "image/png";
		content.push_back(img);
		out.erase("_image");
	}
	Dictionary text;
	text["type"] = "text";
	text["text"] = JSON::stringify(out);
	content.push_front(text);
	Dictionary r;
	r["content"] = content;
	r["structuredContent"] = out;
	r["isError"] = out.has("error");
	return r;
}

Dictionary ClawkuMCP::forward(int p_port, const String &p_token, const Dictionary &p_request, int p_timeout_msec) {
	Dictionary err;
	if (p_port <= 0) {
		err["transport_error"] = "No game port.";
		return err;
	}
	Ref<StreamPeerTCP> peer;
	peer.instantiate();
	if (peer->connect_to_host(IPAddress("127.0.0.1"), p_port) != OK) {
		err["transport_error"] = "The game is not running: call play first.";
		return err;
	}
	uint64_t start = OS::get_singleton()->get_ticks_msec();
	while (true) {
		peer->poll();
		StreamPeerTCP::Status s = peer->get_status();
		if (s == StreamPeerTCP::STATUS_CONNECTED) {
			break;
		}
		if (s == StreamPeerTCP::STATUS_ERROR || s == StreamPeerTCP::STATUS_NONE || OS::get_singleton()->get_ticks_msec() - start > 2000) {
			err["transport_error"] = "The game is not running: call play first.";
			return err;
		}
		OS::get_singleton()->delay_usec(1000);
	}
	CharString body = JSON::stringify(p_request).utf8();
	String head = vformat("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nAuthorization: Bearer %s\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", p_token, body.length());
	CharString h = head.utf8();
	peer->put_data((const uint8_t *)h.get_data(), h.length());
	peer->put_data((const uint8_t *)body.get_data(), body.length());
	Vector<uint8_t> got;
	while (OS::get_singleton()->get_ticks_msec() - start < (uint64_t)p_timeout_msec) {
		peer->poll();
		if (peer->get_status() != StreamPeerTCP::STATUS_CONNECTED) {
			break;
		}
		int avail = peer->get_available_bytes();
		if (avail > 0) {
			int old = got.size();
			got.resize(old + avail);
			int n = 0;
			peer->get_partial_data(got.ptrw() + old, avail, n);
			got.resize(old + n);
		} else {
			OS::get_singleton()->delay_usec(2000);
		}
	}
	String text = String::utf8((const char *)got.ptr(), got.size());
	int split = text.find("\r\n\r\n");
	if (split < 0) {
		err["transport_error"] = got.is_empty() && peer->get_status() != StreamPeerTCP::STATUS_CONNECTED ? "The game is not running: call play first." : "The game did not answer in time.";
		return err;
	}
	Variant v = JSON::parse_string(text.substr(split + 4));
	if (v.get_type() != Variant::DICTIONARY) {
		err["transport_error"] = "The game's answer was not JSON.";
		return err;
	}
	return v;
}
