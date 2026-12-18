# Ultraleap GenericHand (Apache-2.0)

`tools/hand_models/generic_hand.h` is derived from `GenericHand.fbx` in Ultraleap's Unity plugin, package
`com.ultraleap.tracking` 7.3.0 (`Hands/Runtime/Models/GenericHand/`), licensed under the Apache License 2.0
(`LICENSE.md` here, copied from the package). Copyright Ultraleap Ltd.

Changes: converted to C++ arrays by `tools/convert_hand_model.py --rig ultraleap --fade 0.01,0.04` (centimetres to
metres; skin weights re-targeted onto the OpenXR hand joints, the elbow's onto the wrist, normalised, four per vertex;
identical vertices merged; a per-vertex wrist fade added and the forearm stub past it removed).
The look (the "ghost" and solid materials) is our own shader (`tools/shaders/`), not Ultraleap's.
