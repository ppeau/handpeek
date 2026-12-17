cmake_minimum_required(VERSION 3.20)
project(handpeek VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# OpenVR SDK: only the header and the prebuilt client library for the target
# platform are downloaded (the full SDK repo is large).
# ---------------------------------------------------------------------------
set(OPENVR_VERSION "v2.18.4" CACHE STRING "OpenVR SDK tag")
set(OPENVR_RAW "https://raw.githubusercontent.com/ValveSoftware/openvr/${OPENVR_VERSION}")
set(OPENVR_DIR "${CMAKE_BINARY_DIR}/_deps/openvr-${OPENVR_VERSION}")

if(WIN32)
  set(OPENVR_PLATFORM win64)
  set(OPENVR_FILES "headers/openvr.h" "lib/win64/openvr_api.lib" "bin/win64/openvr_api.dll")
  set(OPENVR_LINK "${OPENVR_DIR}/lib/win64/openvr_api.lib")
  set(OPENVR_RUNTIME "${OPENVR_DIR}/bin/win64/openvr_api.dll")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  set(OPENVR_PLATFORM linuxarm64)
  set(OPENVR_FILES "headers/openvr.h" "bin/linuxarm64/libopenvr_api.so")
  set(OPENVR_LINK "${OPENVR_DIR}/bin/linuxarm64/libopenvr_api.so")
  set(OPENVR_RUNTIME "${OPENVR_LINK}")
else()
  set(OPENVR_PLATFORM linux64)
  set(OPENVR_FILES "headers/openvr.h" "bin/linux64/libopenvr_api.so")
  set(OPENVR_LINK "${OPENVR_DIR}/bin/linux64/libopenvr_api.so")
  set(OPENVR_RUNTIME "${OPENVR_LINK}")
endif()

foreach(f IN LISTS OPENVR_FILES)
  if(NOT EXISTS "${OPENVR_DIR}/${f}")
    message(STATUS "Downloading OpenVR ${OPENVR_VERSION}: ${f}")
    file(DOWNLOAD "${OPENVR_RAW}/${f}" "${OPENVR_DIR}/${f}" STATUS st TLS_VERIFY ON)
    list(GET st 0 code)
    if(NOT code EQUAL 0)
      file(REMOVE "${OPENVR_DIR}/${f}")
      message(FATAL_ERROR "Failed to download ${f}: ${st}")
    endif()
  endif()
endforeach()

add_library(openvr_api SHARED IMPORTED)
if(WIN32)
  set_target_properties(openvr_api PROPERTIES IMPORTED_IMPLIB "${OPENVR_LINK}" IMPORTED_LOCATION "${OPENVR_RUNTIME}")
else()
  set_target_properties(openvr_api PROPERTIES IMPORTED_LOCATION "${OPENVR_LINK}" IMPORTED_NO_SONAME ON)
endif()
target_include_directories(openvr_api INTERFACE "${OPENVR_DIR}/headers")

# ---------------------------------------------------------------------------
# Phase 0: overlay visibility probe
# ---------------------------------------------------------------------------
set(HANDPEEK_TOOLS handpeek-probe handpeek-camprobe)
add_executable(handpeek-probe src/probe/main.cpp)
# Phase 2: what does SteamVR's camera API give us on the Frame?
add_executable(handpeek-camprobe src/camprobe/main.cpp)

foreach(t IN LISTS HANDPEEK_TOOLS)
  target_link_libraries(${t} PRIVATE openvr_api)
  if(UNIX)
    # Find libopenvr_api.so in ../lib next to the binary; keep libstdc++ static so
    # the binary does not depend on the toolchain's C++ runtime version.
    set_target_properties(${t} PROPERTIES INSTALL_RPATH "$ORIGIN/../lib" BUILD_RPATH "$ORIGIN")
    target_link_options(${t} PRIVATE -static-libstdc++ -static-libgcc)
    install(TARGETS ${t} RUNTIME DESTINATION bin)
  else()
    install(TARGETS ${t} RUNTIME DESTINATION .)
  endif()
endforeach()

if(UNIX)
  # Camera capture from XRService (Steam Frame only): LD_PRELOAD shim + test receiver.
  add_library(handpeek_camtap SHARED src/camtap/camtap_shim.cpp)
  # libc only: preloaded into every SteamVR process, so no C++ runtime.
  target_link_libraries(handpeek_camtap PRIVATE dl pthread)
  target_compile_options(handpeek_camtap PRIVATE -fvisibility=hidden -fno-exceptions -fno-rtti)
  set_target_properties(handpeek_camtap PROPERTIES LINKER_LANGUAGE C)
  target_link_options(handpeek_camtap PRIVATE -static-libgcc)

  add_executable(handpeek-camdump src/camdump/main.cpp)
  target_link_options(handpeek-camdump PRIVATE -static-libstdc++ -static-libgcc)

  install(TARGETS handpeek_camtap LIBRARY DESTINATION lib)
  install(TARGETS handpeek-camdump RUNTIME DESTINATION bin)
endif()

# ---------------------------------------------------------------------------
# Hand tracking: ncnn (Tencent, BSD-3-Clause) built from its pinned source release, CPU only
# (no Vulkan: the Frame's GPU belongs to the compositor), no OpenMP (we pick our own thread and core), static.
# Models: MediaPipe's hand detector + landmark models, full and lite (Apache-2.0), in ncnn form, from UmeFrame.
# ---------------------------------------------------------------------------
if(UNIX)  # aarch64 for the Frame; also builds on x86 Linux (WSL) to replay saved camera images
  include(ExternalProject)
  set(NCNN_VERSION "20261020" CACHE STRING "ncnn release")
  set(NCNN_PREFIX "${CMAKE_BINARY_DIR}/_deps/ncnn-${NCNN_VERSION}")
  ExternalProject_Add(ncnn_ext
    URL "https://github.com/Tencent/ncnn/releases/download/${NCNN_VERSION}/ncnn-${NCNN_VERSION}-full-source.zip"
    URL_HASH SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    PREFIX "${CMAKE_BINARY_DIR}/_deps/ncnn-build"
    INSTALL_DIR "${NCNN_PREFIX}"
    CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=<INSTALL_DIR> -DCMAKE_INSTALL_LIBDIR=lib
               -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE} -DCMAKE_POSITION_INDEPENDENT_CODE=ON
               -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_SHARED_LIB=OFF -DNCNN_BUILD_TOOLS=OFF
               -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF -DNCNN_PYTHON=OFF
    BUILD_BYPRODUCTS "${NCNN_PREFIX}/lib/libncnn.a")
  file(MAKE_DIRECTORY "${NCNN_PREFIX}/include")
  add_library(ncnn STATIC IMPORTED)
  set_target_properties(ncnn PROPERTIES IMPORTED_LOCATION "${NCNN_PREFIX}/lib/libncnn.a")
  target_include_directories(ncnn INTERFACE "${NCNN_PREFIX}/include")
  target_link_libraries(ncnn INTERFACE pthread)
  add_dependencies(ncnn ncnn_ext)

  add_executable(handpeek-detect src/detect/main.cpp src/detect/mp_hands.cpp)
  target_link_libraries(handpeek-detect PRIVATE ncnn)
  set_target_properties(handpeek-detect PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
  target_link_options(handpeek-detect PRIVATE -static-libstdc++ -static-libgcc)

  install(TARGETS handpeek-detect RUNTIME DESTINATION bin)
  file(GLOB HANDPEEK_MODELS models/mediapipe/*.ncnn.param models/mediapipe/*.ncnn.bin)
  install(FILES ${HANDPEEK_MODELS} DESTINATION share/handpeek/models)
  install(FILES models/mediapipe/LICENSE DESTINATION share/doc/handpeek RENAME LICENSE.mediapipe)
endif()

if(UNIX)
  install(PROGRAMS scripts/handpeek-camtap DESTINATION bin)
  install(FILES NOTICE LICENSE DESTINATION share/doc/handpeek)
  install(FILES "${OPENVR_RUNTIME}" DESTINATION lib)
else()
  install(FILES "${OPENVR_RUNTIME}" DESTINATION .)
endif()
