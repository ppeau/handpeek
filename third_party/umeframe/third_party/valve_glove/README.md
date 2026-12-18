# Valve's VR glove (BSD-3-Clause)

`tools/hand_models/vr_glove.h` and `tools/hand_models/vr_glove_slim.h` are derived from `vr_glove_model.fbx`,
`vr_glove_left_model_slim.fbx` and `Materials/vr_glove_color.jpg` in Valve's SteamVR Unity Plugin
(github.com/ValveSoftware/steamvr_unity_plugin, `Assets/SteamVR/Models/`, commit 056c823, July 2024), licensed under
the BSD 3-Clause licence (`LICENSE` here, copied from the repository). Copyright (c) Valve Corporation. The plugin
describes them as example glove models that may be freely used in products. This is the glove SteamVR's own samples
and The Lab use.

Changes: converted to C++ arrays by `tools/convert_hand_model.py` (`assimp export <model>.fbx <model>.gltf -fgltf2`
first): skin weights moved onto the OpenXR hand joints (the root onto the wrist, each finger's aux bone onto its
last joint), normalised, four per vertex; identical vertices merged; UVs moved into the first tile; the texture
resized to 512x512 and stored as a JPEG (once, in `vr_glove.h`; the slim glove uses the same one).
