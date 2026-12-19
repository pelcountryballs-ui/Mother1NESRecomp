cmake_minimum_required(VERSION 3.20)
project(Mother1NESRecomp C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

set(NESRECOMP_ROOT ${CMAKE_SOURCE_DIR}/nesrecomp)

set(NESRECOMP_BACKEND "cycle" CACHE STRING "CPU backend: cycle or legacy")
set_property(CACHE NESRECOMP_BACKEND PROPERTY STRINGS cycle legacy)
option(NESRECOMP_ENABLE_TRACE "Build the TCP debug server / observability rings" OFF)
option(MOTHER1_ENABLE_MODS "Enable mod packages and HD texture packs" ON)
set(NESRECOMP_ROM "" CACHE FILEPATH "Path to base Mother 1 / EarthBound Beginnings (USA) ROM")

if(NESRECOMP_BACKEND STREQUAL "cycle")
    if(NOT NESRECOMP_ROM)
        message(FATAL_ERROR "Set -DNESRECOMP_ROM=/path/to/EarthBound.nes when configuring the cycle backend")
    endif()
    # Apply local compatibility & QoL patches to the nesrecomp submodule if needed.
    find_package(Git QUIET)
    if(GIT_FOUND)
        foreach(_patch_name IN ITEMS "nesrecomp-msvc-cli.patch" "nesrecomp-ff-controls.patch")
            set(_nesrecomp_patch "${CMAKE_SOURCE_DIR}/patches/${_patch_name}")
            if(EXISTS "${_nesrecomp_patch}")
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" -C "${NESRECOMP_ROOT}" apply --check "${_nesrecomp_patch}"
                    RESULT_VARIABLE _patch_can_apply
                    OUTPUT_QUIET ERROR_QUIET
                )
                if(_patch_can_apply EQUAL 0)
                    message(STATUS "Applying nesrecomp patch: ${_patch_name}...")
                    execute_process(
                        COMMAND "${GIT_EXECUTABLE}" -C "${NESRECOMP_ROOT}" apply "${_nesrecomp_patch}"
                        RESULT_VARIABLE _patch_applied
                    )
                endif()
            endif()
        endforeach()
    endif()
    # Accept PT-BR translation and original Japanese Mother ROM in the pre-boot launcher too.
    set(NESRECOMP_CYC_EXTRA_ROM_SHA256
        "412582f8d02e000f85d11811cb72d1d518abb5c86a0095f56922fc4ee4e40a54"
        "9a2dd2d6339369ce327931e901a4971acba5d4294cad4fd28a0787738318694d"
        "aa0fe1b0b1e0c3a0a01695f1914fbb5e92649db33b74a9bdcb51be1481221f49"
        CACHE STRING "Additional accepted Mother 1 ROM payload SHA-256 digests"
    )
    include("${NESRECOMP_ROOT}/runner/cyc/project.cmake")
    set(_mother1_recomp_arg "")
    if(NESRECOMP_HOST_COMPILER)
        set(_mother1_recomp_arg RECOMPILER "${NESRECOMP_HOST_COMPILER}")
    endif()
    set(_mother1_mods_args "")
    if(MOTHER1_ENABLE_MODS)
        set(_mother1_mods_args MODS HD_PACKS GAME_ID "mother1")
    endif()
    nesrecomp_add_cycle_game(Mother1NESRecomp
        ROM "${NESRECOMP_ROM}"
        GAME_CONFIG "${CMAKE_SOURCE_DIR}/game.toml"
        BOXART "${CMAKE_SOURCE_DIR}/boxart.tga"
        PLAYERS 1
        REGION NTSC
        ${_mother1_mods_args}
        ${_mother1_recomp_arg}
        HOST_EXTRAS
            "${CMAKE_SOURCE_DIR}/mother1_extras.c"
    )
    target_compile_definitions(Mother1NESRecomp PRIVATE
        NESRECOMP_HEADROOM_COUNTERS=0
    )
    target_include_directories(Mother1NESRecomp PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${NESRECOMP_ROOT}/runner/cyc"
        "${NESRECOMP_CYC_RECOMP_UI_ROOT}/src"
        "${NESRECOMP_CYC_RECOMP_UI_ROOT}/src/third_party"
    )
    return()
endif()
if(NOT NESRECOMP_BACKEND STREQUAL "legacy")
    message(FATAL_ERROR "Unknown NESRECOMP_BACKEND: ${NESRECOMP_BACKEND}")
endif()

# nesrecomp/ and recomp-ui/ are git submodules (see .gitmodules); the pinned
# commit is the gitlink recorded in this repo. After cloning run setup.sh/.bat
# (git submodule update --init) to fetch them at the recorded commits.

include(${NESRECOMP_ROOT}/runner/runner.cmake)

list(APPEND CMAKE_PREFIX_PATH "${NESRECOMP_ROOT}/runner/external/SDL2/cmake")
find_package(SDL2 REQUIRED)

file(GLOB MOTHER1_GEN CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/generated/mother1_full*.c"
    "${CMAKE_SOURCE_DIR}/generated/mother1_dispatch.c"
)

add_executable(Mother1NESRecomp
    ${NESRECOMP_RUNNER_SOURCES}
    extras.c
    nes_snapshot.c
    verify_mode.c
    watchdog.c
    ${MOTHER1_GEN}
)

target_compile_definitions(Mother1NESRecomp PRIVATE
    NESRECOMP_SPLIT_PARTS_EXTERNAL
    RECOMP_STACK_TRACKING
    WATCHDOG_ENABLED
)

target_include_directories(Mother1NESRecomp PRIVATE
    ${NESRECOMP_RUNNER_INCLUDE_DIRS}
    ${CMAKE_SOURCE_DIR}
    ${SDL2_INCLUDE_DIRS}
)

target_link_libraries(Mother1NESRecomp PRIVATE ${SDL2_LIBRARIES})

if(WIN32)
    target_link_libraries(Mother1NESRecomp PRIVATE ws2_32)
endif()

if(WIN32)
    add_custom_command(TARGET Mother1NESRecomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${NESRECOMP_ROOT}/runner/external/SDL2/lib/x64/SDL2.dll"
            "$<TARGET_FILE_DIR:Mother1NESRecomp>"
    )
endif()

if(MSVC)
    target_compile_options(Mother1NESRecomp PRIVATE /W3 /WX-)
    target_compile_options(Mother1NESRecomp PRIVATE /wd4102)
endif()

# ---- Pre-boot GUI launcher (recomp-ui / Dear ImGui) ----
include(${CMAKE_SOURCE_DIR}/recomp-ui/recomp_ui.cmake)
recomp_target_launcher_ui(Mother1NESRecomp BOXART ${CMAKE_SOURCE_DIR}/boxart.tga)

# Mother 1 is single-player and uses battery-backed cartridge SRAM.
target_compile_definitions(Mother1NESRecomp PRIVATE
    NESRECOMP_GAME_PLAYERS=1
    NESRECOMP_GAME_BATTERY)
