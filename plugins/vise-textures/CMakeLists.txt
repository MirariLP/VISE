# VISE runtime texture-add plugin (vise-textures.asi)
#
# Loads .dgtex texture files from <runner>/mods/textures and serves added/replaced
# texture pool records and pixels through the game's DirectStorage queue.
# Windows-only (GTA VI 1.0.2.1 DirectStorage layout). Unit tests are portable.

if(WIN32)
    add_library(vise_textures_asi SHARED
        src/plugin_entry.cpp
        src/dgtex.cpp
        src/planner.cpp
        src/pool_io.cpp
        src/runtime.cpp
    )

    set_target_properties(vise_textures_asi PROPERTIES
        PREFIX ""
        OUTPUT_NAME "vise-textures"
        SUFFIX ".asi"
    )
    vise_attach_win32_version(vise_textures_asi DESCRIPTION "VISE texture plugin")

    target_include_directories(vise_textures_asi PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
    )
    target_link_libraries(vise_textures_asi PRIVATE vise::sdk)
    target_compile_definitions(vise_textures_asi PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    target_compile_features(vise_textures_asi PRIVATE cxx_std_20)

    if(MSVC)
        set_property(TARGET vise_textures_asi PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(vise_textures_asi PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_textures_asi PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_custom_target(vise_textures DEPENDS vise_textures_asi)
endif()

if(BUILD_TESTING)
    if(WIN32)
        add_executable(vise_textures_standby_tests
            tests/standby_tests.cpp src/runtime.cpp src/dgtex.cpp src/planner.cpp src/pool_io.cpp)
        target_include_directories(vise_textures_standby_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${PROJECT_SOURCE_DIR}/core/include"
        )
        target_compile_features(vise_textures_standby_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_textures_standby_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_standby_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(NAME vise.offline.textures_standby COMMAND vise_textures_standby_tests
            "${CMAKE_CURRENT_BINARY_DIR}/standby-fixture")
        set_tests_properties(vise.offline.textures_standby PROPERTIES TIMEOUT 10)
    endif()
    add_executable(vise_textures_tests
        tests/texture_tests.cpp
        src/dgtex.cpp
        src/planner.cpp
        src/pool_io.cpp
    )
    target_include_directories(vise_textures_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(vise_textures_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_textures_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_textures_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(
        NAME vise.offline.textures_unit
        COMMAND vise_textures_tests
    )

    if(WIN32 AND VISE_BUILD_HOSTS AND TARGET vise_offline_core)
        add_executable(vise_textures_offline_smoke
            tests/offline_smoke.cpp
        )
        target_link_libraries(vise_textures_offline_smoke PRIVATE vise::offline_core)
        target_compile_features(vise_textures_offline_smoke PRIVATE cxx_std_20)
        add_dependencies(vise_textures_offline_smoke vise_textures_asi)
        if(MSVC)
            target_compile_options(vise_textures_offline_smoke PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_textures_offline_smoke PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        add_test(
            NAME vise.offline.textures_plugin_smoke
            COMMAND vise_textures_offline_smoke $<TARGET_FILE:vise_textures_asi>
        )
    endif()
endif()
