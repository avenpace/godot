# clawku_mcp: the Godot editor speaks MCP (Clawku Studio)

Built into the Clawku Godot build (editor builds only; exported games never carry it).

* **Editor**: serves Model Context Protocol (JSON-RPC 2.0 over HTTP, plain JSON replies) at
  `http://127.0.0.1:<port>/mcp` once a project is open. Announced in `res://.godot/clawku_mcp.json`
  (`url`, `port`, `token`, `pid`). Every request needs `Authorization: Bearer <token>`; requests with a
  non-local `Origin` are refused. `CLAWKU_MCP=0` turns it off; `CLAWKU_MCP_PORT` / `CLAWKU_MCP_TOKEN` fix them.
* **Game the editor plays**: serves the `game_*` tools on the port the editor hands down
  (`CLAWKU_MCP_GAME_PORT`); the editor lists them and forwards calls, so one connection drives both.
* **Background play-tests** (`CLAWKU_MCP_OFFSCREEN=1`): the game window draws off-screen, never takes
  focus from the person's app (macOS: no activation, UI-element process), and keeps held input when
  the window moves or loses focus (`Input::set_keep_pressed_events`).

* **Studio workspace**: the macOS stream helper also sets `CLAWKU_MCP_WORKSPACE` to its
  private screen index. Play stays on that screen with debugger controls enabled.
  `editor_state` reports undo and redo availability, the current revision and unsaved work
  across tabs and plugins. `get_node` returns the revision for an undoable
  `studio_transform` of a Studio-owned Node2D or Node3D. `workspace_close` only succeeds
  in a clean workspace with play and import stopped.

Editor tools: editor_state, list_files, read_file, write_file (GDScript checked by the editor's
parser first), check_script, check_all_scripts, scan_files, open_scene, new_scene, save_scene,
scene_tree, get_node, add_node, set_properties, studio_transform, workspace_close, remove_node, undo, set_main_scene, play,
stop, editor_screenshot, editor_log, check_shader, build_mesh, mesh_stats (native graphics, modules/clawku_graphics).

Game tools: game_state, game_tree, game_screenshot, game_input (actions, keys, clicks; delivered
through the engine's event queue at the start of a frame, released after real frames), game_eval
(Godot Expression with engine singletons and autoloads), game_log.

Build: `scons platform=macos arch=arm64 target=editor production=yes vulkan=no angle=no accesskit=no`

### Studio 3D rigging

* `studio_rig_inspect` reads one selected Node3D or an explicit relative path, including the scene revision, animation ownership, skeleton hierarchy, GLB instances, mesh parts and clips.
* `studio_rig_apply` requires the inspected scene, path and revision plus a prepared Studio build ID. It attaches the controller or updates the native level player, optionally swapping one imported GLB. The editor records one undo action. It leaves saving to the user.
* `game_rig_status` reports the running actor's saved binding, movement sample and physics frame. Studio compares these to the editor revision. Exported games use native Godot resources and the installed project scripts without the editor MCP service.
