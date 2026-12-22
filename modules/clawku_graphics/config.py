def can_build(env, platform):
    # Native graphics construction for the Clawku agent: editor builds only (built scenes carry plain meshes and shaders).
    return env.editor_build


def configure(env):
    pass


def get_doc_classes():
    return []
