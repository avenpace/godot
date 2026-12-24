# Terrain3D (https://github.com/TokisanGames/Terrain3D, MIT) built into the engine instead of loaded as an extension.


def can_build(env, platform):
    env.module_add_dependencies("terrain_3d", ["noise"])
    return not env["disable_3d"]


def configure(env):
    pass


def get_doc_classes():
    return [
        "Terrain3D",
        "Terrain3DAssetResource",
        "Terrain3DAssets",
        "Terrain3DCollision",
        "Terrain3DData",
        "Terrain3DEditor",
        "Terrain3DInstancer",
        "Terrain3DMaterial",
        "Terrain3DMeshAsset",
        "Terrain3DRegion",
        "Terrain3DTextureAsset",
        "Terrain3DUtil",
    ]


def get_doc_path():
    return "doc_classes"
