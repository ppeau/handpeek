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
# handpeek: passthrough holes around the hands in the PC stream, on the Steam Frame.
#  - libhandpeek_holes_layer.so: a Vulkan layer loaded only into vrcompositor. It swaps two of the compositor's
#    shaders for variants (generated on the headset from its own copies) that cut the holes.
#  - handpeek-holes: the app. Reads the hands from UmeFrame's tracker, projects them for each eye, feeds the layer
#    through shared memory, and shows the settings panel in the SteamVR dashboard.
# Hands: UmeFrame's packet format (third_party/umeframe, MIT) is compiled in.
# ---------------------------------------------------------------------------
if(NOT UNIX)
  message(FATAL_ERROR "handpeek builds for the Steam Frame (Linux aarch64) only")
endif()

set(UME "${CMAKE_SOURCE_DIR}/third_party/umeframe")
add_library(ume_core STATIC ${UME}/src/common/json.cpp ${UME}/src/output/packet.cpp)
target_include_directories(ume_core PUBLIC ${UME}/include ${UME}/src)
set_target_properties(ume_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(handpeek_holes_layer SHARED src/holes/holes_layer.cpp)
target_include_directories(handpeek_holes_layer PRIVATE src third_party/vulkan/include)
target_compile_options(handpeek_holes_layer PRIVATE -fvisibility=hidden)
target_link_libraries(handpeek_holes_layer PRIVATE pthread)
target_link_options(handpeek_holes_layer PRIVATE -static-libstdc++ -static-libgcc)
install(TARGETS handpeek_holes_layer LIBRARY DESTINATION lib)

add_executable(handpeek-holes src/holes/holes_main.cpp src/holes/ui_paint.cpp)
target_include_directories(handpeek-holes PRIVATE src third_party/vulkan/include third_party/stb)
target_link_libraries(handpeek-holes PRIVATE ume_core openvr_api pthread ${CMAKE_DL_LIBS})
# libopenvr_api.so is found in ../lib; libstdc++ is static so the binary does not depend on the toolchain's.
set_target_properties(handpeek-holes PROPERTIES INSTALL_RPATH "$ORIGIN/../lib" BUILD_RPATH "$ORIGIN")
target_link_options(handpeek-holes PRIVATE -static-libstdc++ -static-libgcc)
install(TARGETS handpeek-holes RUNTIME DESTINATION bin)

# handpeek-capture: records what the headset shows (from the layer's capture), for troubleshooting.
add_executable(handpeek-capture tools/holes/capture_rec.cpp)
target_include_directories(handpeek-capture PRIVATE src)
target_link_options(handpeek-capture PRIVATE -static-libstdc++ -static-libgcc)
install(TARGETS handpeek-capture RUNTIME DESTINATION bin)

install(PROGRAMS tools/holes/gen_holes_spv.py DESTINATION share/handpeek)
install(FILES assets/handpeek.png DESTINATION share/handpeek)
install(FILES assets/fonts/Inter-Regular.ttf assets/fonts/Inter-SemiBold.ttf assets/fonts/Inter-OFL.txt
        DESTINATION share/handpeek/fonts)
install(FILES NOTICE LICENSE DESTINATION share/doc/handpeek)
install(FILES "${OPENVR_RUNTIME}" DESTINATION lib)
