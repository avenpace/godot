/**************************************************************************/
/*  clawku_mcp.h                                                          */
/*  Clawku MCP: a Model Context Protocol server built into the engine.    */
/*                                                                        */
/*  In the editor: serves the editor's tools (scenes, nodes, files,       */
/*  scripts, play/stop, screenshots, log) at http://127.0.0.1:<port>/mcp, */
/*  announced in res://.godot/clawku_mcp.json with a per-run token.       */
/*  In a game the editor plays: serves the game's tools (state, tree,     */
/*  screenshot, input, expressions, log) on the port the editor passed in */
/*  CLAWKU_MCP_GAME_PORT; the editor forwards its game_* tools there.     */
/**************************************************************************/

#pragma once

#include "core/input/input_event.h"
#include "core/io/logger.h"
#include "core/io/stream_peer_tcp.h"
#include "core/io/tcp_server.h"
#include "core/os/mutex.h"
#include "core/templates/list.h"
#include "core/variant/dictionary.h"

class ClawkuMCPLogger : public Logger {
public:
	struct Entry {
		uint64_t seq = 0;
		double time = 0;
		String kind; // "print", "error", "warning", "script", "shader"
		String text;
		String file;
		int line = 0;
	};

	Mutex mutex;
	List<Entry> entries;
	uint64_t next_seq = 1;
	uint64_t errors = 0;

	void add(const String &p_kind, const String &p_text, const String &p_file = "", int p_line = 0);
	Array since(uint64_t p_seq, int p_limit, bool p_errors_only);

	virtual void logv(const char *p_format, va_list p_list, bool p_err) override _PRINTF_FORMAT_ATTRIBUTE_2_0;
	virtual void log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify = false, ErrorType p_type = ERR_ERROR, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces = {}) override;
};

class ClawkuMCP {
public:
	typedef Dictionary (*ToolFn)(const Dictionary &p_args);

	struct Tool {
		String name;
		String description;
		Dictionary input_schema;
		bool read_only = false;
		bool destructive = false;
		ToolFn fn = nullptr;
	};

private:
	struct Conn {
		Ref<StreamPeerTCP> peer;
		Vector<uint8_t> buffer;
		uint64_t opened_msec = 0;
	};

	enum Role {
		ROLE_UNDECIDED,
		ROLE_NONE,
		ROLE_EDITOR,
		ROLE_GAME,
	};

	static ClawkuMCP *singleton;

	Role role = ROLE_UNDECIDED;
	Ref<TCPServer> server;
	List<Conn> conns;
	bool polling = false;
	Vector<Tool> tools;
	String token;
	int port = 0;
	int game_port = 0;
	uint64_t frames = 0;

	struct PendingRelease {
		Ref<InputEvent> event; // the let-go (an action, key or button), sent at release_frame
		uint64_t release_frame = 0; // a process frame (Engine::get_process_frames)
	};
	List<PendingRelease> releases;

	void _decide_role();
	bool _listen(int p_port);
	void _write_announcement();
	void _serve(Conn &p_conn);
	bool _handle(Conn &p_conn); // true when the connection is done
	void _respond(Ref<StreamPeerTCP> p_peer, int p_status, const String &p_body, const String &p_type = "application/json");
	Variant _rpc(const Dictionary &p_request); // null Variant = notification (no reply)
	Dictionary _call_tool(const String &p_name, const Dictionary &p_args);
	Dictionary _tool_result(const Dictionary &p_out);

public:
	ClawkuMCPLogger *logger = nullptr;

	static ClawkuMCP *get_singleton() { return singleton; }

	void add_tool(const String &p_name, const String &p_description, const Dictionary &p_schema, bool p_read_only, bool p_destructive, ToolFn p_fn);
	int get_game_port() const { return game_port; }
	const String &get_token() const { return token; }
	uint64_t get_frames() const { return frames; }
	void hold_action(const String &p_action, int p_frames);
	void later_event(const Ref<InputEvent> &p_event, int p_frames);
	bool is_editor() const { return role == ROLE_EDITOR; }

	// A blocking JSON-RPC call to another Clawku MCP server (the editor -> the game it plays).
	static Dictionary forward(int p_port, const String &p_token, const Dictionary &p_request, int p_timeout_msec);

	void poll();

	ClawkuMCP();
	~ClawkuMCP();
};

class Image;
class Node;

// Helpers shared by the tool files.
namespace ClawkuMCPUtil {
Dictionary schema(const Dictionary &p_props, const Array &p_required = Array());
Dictionary prop(const String &p_type, const String &p_description);
Dictionary fail(const String &p_message);
Variant to_json(const Variant &p_value);
Variant coerce(const Variant &p_current, const Variant &p_value);
bool safe_res_path(const String &p_path);
String png_base64(const Ref<Image> &p_image);
Dictionary node_view(Node *p_root, Node *p_node);
void walk(Node *p_root, Node *p_node, Array &r_out, int p_limit, int p_depth, int p_max_depth);
} // namespace ClawkuMCPUtil

void clawku_mcp_register_game_tools(ClawkuMCP *p_mcp);
#ifdef TOOLS_ENABLED
void clawku_mcp_register_editor_tools(ClawkuMCP *p_mcp);
#endif
