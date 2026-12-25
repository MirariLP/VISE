# VISE Loose-File Virtual Filesystem Redirection Plugin (vise-vfs.asi)
#
# - Portable unit tests (`vise_vfs_tests`) build and run on both Windows and Linux.
# - The live `.asi` plugin (`vise-vfs.asi`) and offline smoke test build on Win64.

if(WIN32)
    add_library(vise_vfs_asi SHARED
        src/plugin_entry.cpp
        src/native_probe_1021.cpp
        ../scarlett_image.cpp
        src/fidevice_hook.cpp
        src/stream_hook.cpp
        "${PROJECT_SOURCE_DIR}/core/src/call_hook.cpp"
        "${PROJECT_SOURCE_DIR}/core/src/hook_memory.cpp"
        "${PROJECT_SOURCE_DIR}/core/src/thread_suspend.cpp"
    )

    set_target_properties(vise_vfs_asi PROPERTIES
        PREFIX ""
        OUTPUT_NAME "vise-vfs"
        SUFFIX ".asi"
    )
    vise_attach_win32_version(vise_vfs_asi DESCRIPTION "VISE virtual filesystem plugin")

    target_include_directories(vise_vfs_asi PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${PROJECT_SOURCE_DIR}/core/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )

    target_compile_definitions(vise_vfs_asi PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    target_link_libraries(vise_vfs_asi PRIVATE
        vise::sdk
    )

    target_compile_features(vise_vfs_asi PRIVATE cxx_std_20)

    if(MSVC)
        set_property(TARGET vise_vfs_asi PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(vise_vfs_asi PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_vfs_asi PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_custom_target(vise_vfs DEPENDS vise_vfs_asi)
endif()

if(BUILD_TESTING)
    add_executable(vise_vfs_tests
        tests/vfs_tests.cpp
    )
    target_include_directories(vise_vfs_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features(vise_vfs_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_vfs_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_vfs_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(
        NAME vise.offline.vfs_unit
        COMMAND vise_vfs_tests
    )

    add_executable(vise_vfs_xml_patch_tests
        tests/xml_patch_tests.cpp
    )
    target_include_directories(vise_vfs_xml_patch_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features(vise_vfs_xml_patch_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_vfs_xml_patch_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_vfs_xml_patch_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(
        NAME vise.offline.vfs_xml_patch
        COMMAND vise_vfs_xml_patch_tests
    )

    add_executable(vise_vfs_psin_transcoder_tests
        tests/psin_transcoder_tests.cpp
    )
    target_include_directories(vise_vfs_psin_transcoder_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    target_compile_features(vise_vfs_psin_transcoder_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_vfs_psin_transcoder_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_vfs_psin_transcoder_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(
        NAME vise.offline.vfs_psin_transcoder
        COMMAND vise_vfs_psin_transcoder_tests
    )

    add_executable(vise_vfs_xml_preset_tests
        tests/xml_preset_tests.cpp
    )
    target_include_directories(vise_vfs_xml_preset_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/core/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_compile_features(vise_vfs_xml_preset_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_vfs_xml_preset_tests PRIVATE /W4 /WX /permissive- /utf-8)
    else()
        target_compile_options(vise_vfs_xml_preset_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(
        NAME vise.offline.vfs_xml_preset
        COMMAND vise_vfs_xml_preset_tests
    )

    if(WIN32 AND VISE_BUILD_HOSTS AND TARGET vise_offline_core)
        add_executable(vise_vfs_offline_smoke
            tests/offline_smoke.cpp
        )
        target_link_libraries(vise_vfs_offline_smoke PRIVATE vise::offline_core)
        target_compile_features(vise_vfs_offline_smoke PRIVATE cxx_std_20)
        add_dependencies(vise_vfs_offline_smoke vise_vfs_asi)
        if(MSVC)
            target_compile_options(vise_vfs_offline_smoke PRIVATE /W4 /permissive- /utf-8)
        else()
            target_compile_options(vise_vfs_offline_smoke PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        add_test(
            NAME vise.offline.vfs_plugin_smoke
            COMMAND vise_vfs_offline_smoke $<TARGET_FILE:vise_vfs_asi>
        )
    endif()
endif()
