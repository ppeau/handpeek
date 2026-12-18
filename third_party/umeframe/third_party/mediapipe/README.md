# MediaPipe hand models (ONNX and ncnn)

From Google's MediaPipe **Hand Landmarker** (`hand_landmarker.task`, float16, downloaded 2026-11-18 from
`https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/latest/hand_landmarker.task`),
licensed under the Apache License 2.0 (`LICENSE`, from the `mediapipe` 1.2.3 package). Converted to ONNX
with `tools/convert_mediapipe.sh` (tf2onnx 1.x, opset 17); weights unchanged apart from float16 -> float32.

| File | From | SHA-256 |
|---|---|---|
| `hand_detector.onnx` | `hand_detector.tflite` (945f713b…) | 09be41ea6e19249f0c1a45564813ecfbc57b401e22863f2d2f3ac8ca36ef140f |
| `hand_landmarks_detector.onnx` | `hand_landmarks_detector.tflite` (6acda74a…) | 5c35dc01a4c0f7502cbe9f756507cf90af857e74981d6ccce7aeaf1b4acf6006 |
| `palm_detection_lite.onnx` | `palm_detection_lite.tflite` (e9a4aadd…, storage.googleapis.com/mediapipe-assets) | 052b61e0d64de9a10cf349db7eee226a9ab18cfd77b32d37a51c64432d70cae7 |
| `hand_landmark_lite.onnx` | `hand_landmark_lite.tflite` (d7fde8ac…, storage.googleapis.com/mediapipe-assets) | 055c26e5b9f141d5be324b73fb5f78987546bc5f6ff7f8ce6a19d661e8d9b1dc |

The `.ncnn.param` / `.ncnn.bin` files are the same models for ncnn (`mediapipe_engine = ncnn`, the default), made
from the ONNX files above by `tools/convert_mediapipe_ncnn.py` (pnnx and ncnn 20261020, 16-bit weights; MediaPipe's
channel padding rewritten as ncnn's Padding). Their outputs match ONNX Runtime's within ~1 px on the detector's
192 px image and 0.15 px on the landmark model's 224 px crop (`tests/test_models.cpp`). Same Apache 2.0 licence.

| File | From | SHA-256 |
|---|---|---|
| `hand_detector.ncnn.param` | `hand_detector.onnx` | de0fa5a1832ddcb86d499a70ffd345161aa2754116a9664b94e38b389abc2770 |
| `hand_detector.ncnn.bin` | `hand_detector.onnx` | ec48e3b863b69c6409b755dac938c6844e11396413894a511b7276c2f5b7f9bf |
| `hand_landmarks_detector.ncnn.param` | `hand_landmarks_detector.onnx` | f0fa72da87a957c8ed3b808cfc911093c11dfae2c2c47ae6dda11a48db067cab |
| `hand_landmarks_detector.ncnn.bin` | `hand_landmarks_detector.onnx` | c9e2d262dcb778497d0ffdd630656df99268fc9f902713cad0e7d2aac9bb2a24 |
| `palm_detection_lite.ncnn.param` | `palm_detection_lite.onnx` | 2fdaed6b31da195e6373a9a7364e6ffa88fa68d21a0db1270b167853878582d7 |
| `palm_detection_lite.ncnn.bin` | `palm_detection_lite.onnx` | cb36969814eca16d19ff0d6fe0fb3874bc9417887f9b3f1713307da938bdcfd6 |
| `hand_landmark_lite.ncnn.param` | `hand_landmark_lite.onnx` | 10ccb6a2d148905f95465f2ebbe3d9c649fb43dcca55b6e40efd90c8aadaac07 |
| `hand_landmark_lite.ncnn.bin` | `hand_landmark_lite.onnx` | b476f2f0a0edaf23d8593df510b15af4f590b20db82708bf1916d047db89278d |

Unlike the Meta, Valve and Mercury models (no redistribution licence, so users download those themselves), Apache 2.0
lets us ship these in the repo. The installer copies them (ONNX and ncnn) to `~/.local/share/frame-hand-tracking/models/mediapipe`.
