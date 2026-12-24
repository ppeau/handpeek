cmake_minimum_required(VERSION 3.20)
project(handpeek VERSION 0.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# handpeek: passthrough holes around the hands in the PC stream, on the Steam Frame.
#  - engine/ (peekengine, a git submodule): the hand tracker, the Vulkan layer that cuts the holes in vrcompositor
#    (lib/libpeek_holes_layer.so), the shader variants, the panel drawing, handpeek-capture.
#  - handpeek-holes: the app. Asks for the tracker, reads the hands, projects them for each eye, feeds the layer through
#    shared memory, and shows the settings panel in the SteamVR dashboard.
# ---------------------------------------------------------------------------
set(PEEK_APP handpeek)
add_subdirectory(engine)

add_executable(handpeek-holes src/holes/holes_main.cpp)
target_include_directories(handpeek-holes PRIVATE src)
target_link_libraries(handpeek-holes PRIVATE peek_engine peek_room)
# libopenvr_api.so is found in ../lib; libstdc++ is static so the binary does not depend on the toolchain's.
set_target_properties(handpeek-holes PROPERTIES INSTALL_RPATH "$ORIGIN/../lib" BUILD_RPATH "$ORIGIN")
target_link_options(handpeek-holes PRIVATE -static-libstdc++ -static-libgcc)
install(TARGETS handpeek-holes RUNTIME DESTINATION bin)

install(FILES assets/handpeek.png DESTINATION share/handpeek)
install(FILES assets/input/actions.json assets/input/bindings_frame_controller.json DESTINATION share/handpeek/input)
install(FILES NOTICE LICENSE DESTINATION share/doc/handpeek)
