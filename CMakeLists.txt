cmake_minimum_required(VERSION 3.17)
project(wordspace LANGUAGES CXX)

include(FetchContent)

find_program(CCACHE_PROGRAM ccache)
if(CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
    set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
endif()

# godot-cpp (official C++ bindings), pinned as a git submodule
# cpp-httplib and nlohmann/json need C++ exceptions
set(GODOTCPP_DISABLE_EXCEPTIONS OFF CACHE BOOL "" FORCE)
add_subdirectory(extern/godot-cpp SYSTEM)

# Header-only helpers for the MCP server
FetchContent_Declare(httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG v0.18.3
    GIT_SHALLOW TRUE)
set(HTTPLIB_COMPILE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_OPENSSL_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_ZLIB_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
set(HTTPLIB_USE_BROTLI_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
FetchContent_MakeAvailable(httplib json)

# whisper.cpp for on-device speech to text, linked statically into the extension
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(WHISPER_BUILD_SERVER OFF CACHE BOOL "" FORCE)
# Speech on the GPU through Vulkan, when the Vulkan headers and glslc are installed
# (pacman: vulkan-headers shaderc). Vulkan also runs on the Steam Frame's GPU.
find_package(Vulkan QUIET COMPONENTS glslc)
if(Vulkan_FOUND AND Vulkan_glslc_FOUND)
    set(WORDSPACE_GPU_SPEECH_DEFAULT ON)
else()
    set(WORDSPACE_GPU_SPEECH_DEFAULT OFF)
endif()
option(WORDSPACE_GPU_SPEECH "Run whisper on the GPU with Vulkan" ${WORDSPACE_GPU_SPEECH_DEFAULT})
set(GGML_VULKAN ${WORDSPACE_GPU_SPEECH} CACHE BOOL "" FORCE)
message(STATUS "Wordspace: speech on GPU (Vulkan): ${WORDSPACE_GPU_SPEECH}")
FetchContent_Declare(whisper
    GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
    GIT_TAG v1.9.6
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(whisper)

add_library(wordspace SHARED
    src/register_types.cpp
    src/wordspace.cpp
    src/mcp_server.cpp
    src/claude_session.cpp
    src/claude_model.cpp
    src/speech.cpp
    src/tts.cpp
    src/voice_menu.cpp
    src/locomotion.cpp
    src/graphics.cpp
    src/voice.cpp
    src/behavior.cpp
    src/behavior_host.cpp
    src/script_check.cpp
    src/prefabs.cpp
    src/library.cpp
    src/json_util.cpp
    src/image_loader.cpp
    src/world_images.cpp
    src/world_tools.cpp
    src/world_tools_models.cpp
    src/world_save.cpp
    src/world_environment.cpp
    src/world_grab.cpp
    src/world_physics.cpp
    src/model_import.cpp
    src/room_tools.cpp
    src/lobby.cpp
    src/tutorial.cpp
    src/perf_monitor.cpp
    src/devlog.cpp
    src/device_info.cpp
    src/devlog_godot.cpp
    src/version.cpp)

# Version (see cmake/version.cmake): regenerated at every build from VERSION + git, so a build always
# carries the commit it was made from. Also writes <build dir>/VERSION for the install folder.
set(WORDSPACE_VERSION_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/version_info.h")
add_custom_target(wordspace_version
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT_HEADER=${WORDSPACE_VERSION_HEADER}
        -DOUT_FILE=${CMAKE_CURRENT_BINARY_DIR}/VERSION -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake
    BYPRODUCTS ${WORDSPACE_VERSION_HEADER} ${CMAKE_CURRENT_BINARY_DIR}/VERSION
    COMMENT "Wordspace version"
    VERBATIM)
add_dependencies(wordspace wordspace_version)
target_include_directories(wordspace PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")

target_link_libraries(wordspace PRIVATE godot-cpp httplib::httplib nlohmann_json::nlohmann_json whisper)

# godot-cpp links libstdc++ statically. Keep those symbols private: exported, they replace the system
# libstdc++ for other libraries in the process, and SteamVR's vrclient.so crashed in xrCreateInstance.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(wordspace PRIVATE "-Wl,--exclude-libs,ALL")
endif()

target_compile_definitions(wordspace PRIVATE WORDSPACE_GPU_SPEECH=$<BOOL:${WORDSPACE_GPU_SPEECH}>)

get_target_property(GODOTCPP_SUFFIX godot-cpp GODOTCPP_SUFFIX)
set(OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/game/bin/")
set_target_properties(wordspace PROPERTIES
    CXX_STANDARD 17
    CXX_EXTENSIONS OFF
    CXX_VISIBILITY_PRESET ${GODOTCPP_SYMBOL_VISIBILITY}
    POSITION_INDEPENDENT_CODE ON
    LIBRARY_OUTPUT_DIRECTORY "$<1:${OUTPUT_DIR}>"
    PREFIX "lib"
    OUTPUT_NAME "wordspace${GODOTCPP_SUFFIX}")

# Unit test for the behavior script checker (plain C++, no engine): ctest or build/script_check_test
option(WORDSPACE_TESTS "Build unit tests" OFF)
if(WORDSPACE_TESTS)
    enable_testing()
    add_executable(script_check_test tests/script_check_test.cpp src/script_check.cpp)
    target_include_directories(script_check_test PRIVATE src)
    set_target_properties(script_check_test PROPERTIES CXX_STANDARD 17)
    add_test(NAME script_check COMMAND script_check_test)
endif()
