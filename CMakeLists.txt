cmake_minimum_required(VERSION 3.25)

if(POLICY CMP0177)
    # Policy CMP0177: install() DESTINATION paths are normalized
    # Introduced in CMake 3.31
    cmake_policy(SET CMP0177 NEW)
endif()

list(APPEND CMAKE_MODULE_PATH ${CMAKE_SOURCE_DIR}/cmake)
include(identity)

project(${PROJECT_NAME} VERSION ${PROJECT_VERSION} LANGUAGES C CXX)

option(BUILD_SERVER "Build dedicated server" ON)
option(BUILD_CLIENT "Build client" ON)
option(BUILD_RENDERER_GL1 "Build GL1 renderer" ON)
option(BUILD_RENDERER_GL2 "Build GL2 renderer" OFF)
option(BUILD_GAME_LIBRARIES "Build game module libraries" ON)
option(BUILD_GAME_QVMS "Build game module qvms" ON)
option(BUILD_STANDALONE "Build binaries for standalone games" OFF)

option(USE_RENDERER_DLOPEN "Dynamically load the renderer(s)" ON)
option(USE_OPENAL "OpenAL audio" ON)
option(USE_OPENAL_DLOPEN "Dynamically load OpenAL" ON)
option(USE_HTTP "HTTP download support" ON)
option(USE_CODEC_VORBIS "Ogg Vorbis support" ON)
option(USE_CODEC_OPUS "Ogg Opus support" ON)
option(USE_CODEC_MAD "MP3 support" ON)
option(USE_VOIP "Voice chat" OFF)
option(USE_MUMBLE "Mumble support" OFF)
option(USE_FREETYPE "Freetype font rendering" OFF)

option(USE_INTERNAL_LIBS "Use internally packaged libraries" ON)
option(USE_INTERNAL_SDL "Use internal SDL binary (if available)" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_ZLIB "Use internal copy of zlib" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_JPEG "Use internal copy of libjpeg" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_OGG "Use internal copy of ogg" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_VORBIS "Use internal copy of vorbis" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_OPUS "Use internal copy of opus" ${USE_INTERNAL_LIBS})
option(USE_INTERNAL_MAD "Use internal copy of libmad" ${USE_INTERNAL_LIBS})

# Release build by default, set externally if you want something else
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Try to enable LTO by default
include(CheckIPOSupported)
check_ipo_supported(RESULT IPO_SUPPORTED)
if(IPO_SUPPORTED)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_DEBUG FALSE)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_SHARED_LIBRARY_PREFIX "")

set(SOURCE_DIR ${CMAKE_SOURCE_DIR}/code)

# Enable unit testing
include(CTest)

if(DEFINED ENV{SOURCE_DATE_EPOCH})
    string(TIMESTAMP PRODUCT_DATE "%b %d %Y" UTC)
    add_compile_definitions(PRODUCT_DATE="${PRODUCT_DATE}")
endif()

include(compilers/all)
include(platforms/all)
include(libraries/all)
include(deploy/all)

include(version)

include(server)
include(renderer_gl1)
include(renderer_gl2)
include(client)
include(basegame)
#include(missionpack)
include(launcher)

include(post_configure)
#include(installer)

if(BUILD_TESTING)
    add_executable(test_bot_recording tests/bot_recording/test.cpp code/fgame/playerbot_recording.cpp)
    target_include_directories(test_bot_recording PRIVATE code/fgame)
    add_test(NAME bot_recording COMMAND test_bot_recording "${CMAKE_SOURCE_DIR}/tests/bot_recording/jump.bhi")

    add_executable(test_bot_observation tests/bot_recording/observation.cpp code/fgame/playerbot_combat_record.cpp)
    target_include_directories(test_bot_observation PRIVATE code/fgame)
    add_test(NAME bot_observation COMMAND test_bot_observation)
    set(bot_learning_sources
        code/fgame/playerbot_places.cpp
        code/fgame/playerbot_combat_analysis.cpp code/fgame/playerbot_combat_model.cpp code/fgame/playerbot_combat_clips.cpp
        code/fgame/playerbot_learning_store.cpp code/fgame/playerbot_recording.cpp)
    add_executable(test_bot_learning tests/bot_recording/learning.cpp ${bot_learning_sources})
    add_executable(test_bot_clips tests/bot_recording/clips.cpp code/fgame/playerbot_combat_record.cpp ${bot_learning_sources})
    target_include_directories(test_bot_clips PRIVATE code/fgame)
    add_test(NAME bot_clips COMMAND test_bot_clips)
    target_include_directories(test_bot_learning PRIVATE code/fgame)
    add_test(NAME bot_learning COMMAND test_bot_learning)
    add_executable(test_bot_aim tests/bot_recording/aim.cpp code/fgame/playerbot_combat_aim.cpp ${bot_learning_sources})
    target_include_directories(test_bot_aim PRIVATE code/fgame)
    add_test(NAME bot_aim COMMAND test_bot_aim)
    add_executable(test_bot_motion tests/bot_recording/motion.cpp code/fgame/playerbot_combat_motion.cpp code/fgame/playerbot_posture.cpp ${bot_learning_sources})
    target_include_directories(test_bot_motion PRIVATE code/fgame)
    add_test(NAME bot_motion COMMAND test_bot_motion)
    add_executable(test_bot_travel tests/bot_recording/travel.cpp code/fgame/playerbot_travel.cpp ${bot_learning_sources})
    target_include_directories(test_bot_travel PRIVATE code/fgame)
    add_test(NAME bot_travel COMMAND test_bot_travel)
    add_executable(test_bot_tactics tests/bot_recording/tactics.cpp)
    target_include_directories(test_bot_tactics PRIVATE code/fgame)
    add_test(NAME bot_tactics COMMAND test_bot_tactics)
    add_executable(test_bot_attention tests/bot_recording/attention.cpp ${bot_learning_sources})
    target_include_directories(test_bot_attention PRIVATE code/fgame)
    add_test(NAME bot_attention COMMAND test_bot_attention)
    add_executable(test_bot_match_memory tests/bot_recording/match_memory.cpp)
    target_include_directories(test_bot_match_memory PRIVATE code/fgame)
    add_test(NAME bot_match_memory COMMAND test_bot_match_memory)
    add_executable(test_bot_team tests/bot_recording/team.cpp)
    target_include_directories(test_bot_team PRIVATE code/fgame)
    add_test(NAME bot_team COMMAND test_bot_team)
    add_custom_target(bot_tests DEPENDS test_bot_team test_bot_match_memory test_bot_attention test_bot_tactics test_bot_recording test_bot_observation test_bot_learning test_bot_clips test_bot_aim test_bot_motion test_bot_travel)
endif()
