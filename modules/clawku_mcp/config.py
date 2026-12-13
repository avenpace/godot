def can_build(env, platform):
    # The MCP server lives in editor builds (the editor, and games the editor plays); never in exported games.
    return env.editor_build


def configure(env):
    pass
