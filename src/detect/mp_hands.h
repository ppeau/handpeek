// MediaPipe's hand pipeline on one grey camera image, in ncnn: palm detection, then 21 landmarks in a rotated hand
// crop. The landmark model also scores "is this a hand" (presence), which is how finds are confirmed and how a
// followed hand is known to be lost.
//   palm detector 192x192 RGB [0,1], 2016 SSD anchors (strides 8,16,16,16), 18 values: box + 7 keypoints
//   landmark model 224x224 RGB [0,1] on a crop turned so the hand points up; 21 x (x, y, z), presence, handedness
// The grey value goes in all three channels.
//
// Adapted from UmeFrame (https://github.com/Minty245/UmeFrame), src/backends/mediapipe/mp_hands.{h,cpp} and
// src/backends/ncnn_net.cpp. Copyright (c) 2026 UmeFrame contributors, MIT License (see NOTICE).
#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace handpeek::mp {

constexpr int kLandmarks = 21;  // 0 wrist; thumb 1-4; index 5-8; middle 9-12; ring 13-16; pinky 17-20

struct Image {
    const uint8_t* data = nullptr;
    int width = 0, height = 0, stride = 0;
};

// A square region turned by `rotation` (radians, image coordinates, MediaPipe convention).
struct HandRect {
    float cx = 0, cy = 0, size = 0, rotation = 0;
};

struct Palm {
    float score = 0;
    float cx = 0, cy = 0, w = 0, h = 0;  // box, image pixels
    std::array<float, 14> keypoints{};   // 7 x (x, y): 0 wrist, 2 middle-finger base, ...
};

struct Landmarks {
    bool valid = false;
    float presence = 0;                      // 0-1
    std::array<float, 2 * kLandmarks> px{};  // image pixels
};

class HandModels {
public:
    HandModels();
    ~HandModels();
    // `dir` holds the .ncnn.{param,bin} files. Detector: "full" = hand_detector (Hand Landmarker's), "lite" =
    // palm_detection_lite. Landmarks: "full" = hand_landmarks_detector, "lite" = hand_landmark_lite.
    // `track_landmarks` is the model used to follow a hand already found (landmarks(..., track = true)).
    // On the Frame's colour cameras (luma, 791 captures): the full detector finds far more hands than the lite one
    // (78% vs 17% of a reference set, same search); the lite landmark model follows a found hand almost as well as
    // the full one (kept 88% vs 90% of steps after a 15% / 15 deg move) for half the time.
    bool load(const std::string& dir, const std::string& detector, const std::string& landmarks,
              const std::string& track_landmarks, int threads, std::string& error);

    // Palms in a square region of the image (side <= 0: the whole image, letterboxed), turned by quarter_turns
    // (0-3) before detection. Results in image pixels.
    std::vector<Palm> detect_palms(const Image& img, float min_score, float cx = 0, float cy = 0, float side = 0,
                                   int quarter_turns = 0);
    Landmarks landmarks(const Image& img, const HandRect& r, bool track = false);

    bool antialias = true;  // average several taps per pixel when shrinking (see warp)
    float last_detect_ms = 0, last_landmark_ms = 0;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// MediaPipe's rect rules: palm -> hand crop (centre shifted 0.5 towards the fingers, x2.6, square) and
// landmarks -> next frame's crop (x2.0, shifted 0.1).
HandRect rect_from_palm(const Palm& p);
HandRect rect_from_landmarks(const Landmarks& lm);

}  // namespace handpeek::mp
