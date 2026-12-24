def can_build(env, platform):
    # The construction tools are for editor builds; what a built scene carries at run time (ClawkuScreenPass) is in every build.
    env.module_add_dependencies("clawku_graphics", ["csg"], True)
    return True


def configure(env):
    pass


def get_doc_classes():
    return []
