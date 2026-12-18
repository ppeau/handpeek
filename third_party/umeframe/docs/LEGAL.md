# What may and may not go in this repo

UmeFrame is a personal, non-commercial project. If you contribute, keep to this table.

| Thing | In the repo? | Why |
|---|---|---|
| Our code, docs, configs and scripts | Yes | Ours (MIT) |
| Third-party code and assets in `third_party/` and `tools/hand_models/` | Yes, with their licence files | Apache-2.0, BSD-3-Clause, MIT, OFL; each folder says where it came from and what was changed |
| Quest firmware models, weights, BoltNN/QNN blobs, native libraries, APKs, or anything the Meta model tools write | **Never** | Meta's property. Users build Meta's models on their own PC from their own firmware |
| UmeTrack pretrained model, and models built from it | **Never** | CC BY-NC 4.0: users build them on their own PC (the installer does it) |
| Valve binaries or files copied off the Frame or out of SteamVR | **Never** | Valve's property |
| Frame dumps, recordings, logs and calibration (`xrservice.json`) | **Never** | They can hold serial numbers and per-device calibration |

`.gitignore` blocks the usual file types, but check `git status` before committing anything large.
