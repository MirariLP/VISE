function(vise_compat_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX $<$<COMPILE_LANGUAGE:CXX>:/permissive-> /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_executable(vise_keyboard_poll_tests keyboard_poll_tests.cpp)
target_link_libraries(vise_keyboard_poll_tests PRIVATE vise::compat_vicehook_headers)
vise_compat_warnings(vise_keyboard_poll_tests)
add_test(NAME vise.compat.vicehook_keyboard_poll COMMAND vise_keyboard_poll_tests)

add_library(vise_mock_shvi_fixture SHARED mock_shvi_plugin.cpp)
target_link_libraries(vise_mock_shvi_fixture PRIVATE vise::compat_sdk)
set_target_properties(vise_mock_shvi_fixture PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(vise_mock_shvi_fixture PRIVATE -Wl,--hash-style=both)
endif()
vise_compat_warnings(vise_mock_shvi_fixture)

set(_compat_cfg_content [=[
#pragma once
constexpr auto mock_shvi_fixture_path = u8R"vise($<TARGET_FILE:vise_mock_shvi_fixture>)vise";
]=])

if(WIN32 AND TARGET vise_compat_vicehook)
    add_library(vise_mock_upstream SHARED mock_upstream.cpp)
    # Link the importer by name, as with the upstream SDK. Keep its provider
    # separate from the VISE DLL staged beside other test executables.
    set_target_properties(vise_mock_upstream PROPERTIES
        OUTPUT_NAME ViceHook
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/upstream"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/upstream")
    vise_compat_warnings(vise_mock_upstream)

    add_library(vise_mock_importer SHARED mock_importer.cpp)
    target_link_libraries(vise_mock_importer PRIVATE vise::compat_vicehook_headers vise_mock_upstream)
    vise_compat_warnings(vise_mock_importer)

    add_library(vise_mock_vicehook_fixture SHARED mock_vicehook_plugin.cpp)
    target_link_libraries(vise_mock_vicehook_fixture PRIVATE vise::compat_vicehook)
    set_target_properties(vise_mock_vicehook_fixture PROPERTIES
        PREFIX ""
        SUFFIX ".asi"
    )
    vise_compat_warnings(vise_mock_vicehook_fixture)

    string(APPEND _compat_cfg_content [=[
constexpr auto mock_upstream_path = u8R"vise($<TARGET_FILE:vise_mock_upstream>)vise";
constexpr auto mock_importer_path = u8R"vise($<TARGET_FILE:vise_mock_importer>)vise";
constexpr auto vicehook_dll_path = u8R"vise($<TARGET_FILE:vise_compat_vicehook>)vise";
constexpr auto mock_vicehook_fixture_path = u8R"vise($<TARGET_FILE:vise_mock_vicehook_fixture>)vise";
]=])
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/compat_test_config.hpp"
    CONTENT "${_compat_cfg_content}")

add_executable(vise_compat_layer_tests
    compat_layer_tests.cpp
    compat_c11_check.c
    vicehook_0170_c11_check.c
    vicehook_0200_c11_check.c
    vicehook_0300_c11_check.c
    vicehook_0340_c11_check.c
)
target_include_directories(vise_compat_layer_tests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
)
target_link_libraries(vise_compat_layer_tests PRIVATE
    vise::offline_core
    vise::compat_vicehook_headers
)
add_dependencies(vise_compat_layer_tests vise_mock_shvi_fixture)
if(WIN32 AND TARGET vise_mock_vicehook_fixture)
    target_include_directories(vise_compat_layer_tests PRIVATE "${PROJECT_SOURCE_DIR}/core/src")
    add_dependencies(vise_compat_layer_tests
        vise_compat_vicehook
        vise_mock_vicehook_fixture
        vise_mock_upstream
        vise_mock_importer
    )
endif()
vise_compat_warnings(vise_compat_layer_tests)

foreach(scenario IN ITEMS overlay joaat_registry sdk_headers shvi_asi)
    add_test(NAME vise.compat.${scenario}
             COMMAND vise_compat_layer_tests ${scenario})
    set_tests_properties(vise.compat.${scenario} PROPERTIES TIMEOUT 15)
endforeach()

if(WIN32 AND TARGET vise_mock_vicehook_fixture)
    add_test(NAME vise.compat.vicehook_coexistence
             COMMAND vise_compat_layer_tests vicehook_coexistence)
    set_tests_properties(vise.compat.vicehook_coexistence PROPERTIES TIMEOUT 15)
    add_test(NAME vise.compat.vicehook_asi
             COMMAND vise_compat_layer_tests vicehook_asi)
    set_tests_properties(vise.compat.vicehook_asi PROPERTIES TIMEOUT 15)
endif()

add_executable(vise_compat_stress_tests
    compat_stress_tests.cpp
)
target_link_libraries(vise_compat_stress_tests PRIVATE
    vise::offline_core
    vise::compat_vicehook_headers
)
if(WIN32 AND TARGET vise_compat_vicehook)
    add_library(native_keyboard_fixture SHARED native_keyboard_fixture.cpp)
    target_link_libraries(native_keyboard_fixture PRIVATE user32)
    vise_compat_warnings(native_keyboard_fixture)
    target_sources(vise_compat_stress_tests PRIVATE
        vicehook_091_tests.cpp
        vicehook_010_tests.cpp
        vicehook_p0_tests.cpp
        vicehook_0142_parity_tests.cpp
        vicehook_0150_tests.cpp
        vicehook_overlay_tests.cpp
        keyboard_search_tests.cpp
    )
    target_link_libraries(vise_compat_stress_tests PRIVATE vise::compat_vicehook)
    add_dependencies(vise_compat_stress_tests native_keyboard_fixture)
    add_custom_command(TARGET vise_compat_stress_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:vise_compat_vicehook>"
            "$<TARGET_FILE_DIR:vise_compat_stress_tests>"
        COMMENT "Staging ViceHook.dll alongside vise_compat_stress_tests"
    )
endif()
vise_compat_warnings(vise_compat_stress_tests)

foreach(scenario IN ITEMS shvi_abi_handshake shvi_lifecycle_stress)
    add_test(NAME vise.compat.stress.${scenario}
             COMMAND vise_compat_stress_tests ${scenario})
    set_tests_properties(vise.compat.stress.${scenario} PROPERTIES TIMEOUT 15)
endforeach()

if(WIN32 AND TARGET vise_compat_vicehook)
    set(catalog_root "${CMAKE_CURRENT_BINARY_DIR}/catalog-fixture")
    file(WRITE "${catalog_root}/ViceHook/cache/catalog/1794606036/part.json" [=[
        [{"key":"AA","models":["Emerus"]},{"key":"0xbb","models":["thrax"]},
         {"key":"CC","models":[]},{"key":"DD"}]
    ]=])
    foreach(scenario IN ITEMS vicehook_fibers vicehook_keyboard_reentrant vicehook_natives_overlay vicehook_091
                              vicehook_010 vicehook_p0 vicehook_0142 vicehook_0150 vicehook_overlay_layer vicehook_keyboard_search
                              vicehook_keyboard_imports)
        add_test(NAME vise.compat.stress.${scenario}
                 COMMAND vise_compat_stress_tests ${scenario})
        set_tests_properties(vise.compat.stress.${scenario} PROPERTIES TIMEOUT 15)
        if(scenario STREQUAL "vicehook_091")
            set_tests_properties(vise.compat.stress.${scenario} PROPERTIES ENVIRONMENT "LOCALAPPDATA=${catalog_root}")
        endif()
    endforeach()
endif()

if(WIN32 AND TARGET vise_compat_vicehook)
    add_executable(vise_vicehook_0300_tests vicehook_0300_tests.cpp)
    target_link_libraries(vise_vicehook_0300_tests PRIVATE vise::offline_core vise::compat_vicehook)
    vise_compat_warnings(vise_vicehook_0300_tests)
    add_custom_command(TARGET vise_vicehook_0300_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0300_tests>")
    add_test(NAME vise.compat.vicehook_0300 COMMAND vise_vicehook_0300_tests)
    set_tests_properties(vise.compat.vicehook_0300 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0292_tests vicehook_0292_tests.cpp)
    target_link_libraries(vise_vicehook_0292_tests PRIVATE vise::offline_core vise::compat_vicehook)
    vise_compat_warnings(vise_vicehook_0292_tests)
    add_custom_command(TARGET vise_vicehook_0292_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0292_tests>")
    add_test(NAME vise.compat.vicehook_0292 COMMAND vise_vicehook_0292_tests)
    set_tests_properties(vise.compat.vicehook_0292 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0170_tests vicehook_0170_tests.cpp)
    target_link_libraries(vise_vicehook_0170_tests PRIVATE vise::offline_core vise::compat_vicehook)
    vise_compat_warnings(vise_vicehook_0170_tests)
    add_custom_command(TARGET vise_vicehook_0170_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0170_tests>")
    add_test(NAME vise.compat.vicehook_0170 COMMAND vise_vicehook_0170_tests)
    set_tests_properties(vise.compat.vicehook_0170 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0300_wave2_tests vicehook_0300_wave2_tests.cpp ../vicehook/src/vicehook_raster.cpp)
    target_include_directories(vise_vicehook_0300_wave2_tests PRIVATE "${PROJECT_SOURCE_DIR}/compat/common")
    target_link_libraries(vise_vicehook_0300_wave2_tests PRIVATE vise::offline_core vise::compat_vicehook vise_compat_common d2d1 dwrite windowscodecs)
    vise_compat_warnings(vise_vicehook_0300_wave2_tests)
    add_custom_command(TARGET vise_vicehook_0300_wave2_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0300_wave2_tests>")
    add_test(NAME vise.compat.vicehook_0300_wave2 COMMAND vise_vicehook_0300_wave2_tests)
    set_tests_properties(vise.compat.vicehook_0300_wave2 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0300_wave3_tests vicehook_0300_wave3_tests.cpp)
    target_link_libraries(vise_vicehook_0300_wave3_tests PRIVATE vise::offline_core vise::compat_vicehook)
    vise_compat_warnings(vise_vicehook_0300_wave3_tests)
    add_custom_command(TARGET vise_vicehook_0300_wave3_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0300_wave3_tests>")
    add_test(NAME vise.compat.vicehook_0300_wave3 COMMAND vise_vicehook_0300_wave3_tests)
    set_tests_properties(vise.compat.vicehook_0300_wave3 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0200_tests vicehook_0200_tests.cpp ../vicehook/src/vicehook_raster.cpp)
    target_include_directories(vise_vicehook_0200_tests PRIVATE "${PROJECT_SOURCE_DIR}/compat/common")
    target_link_libraries(vise_vicehook_0200_tests PRIVATE vise::offline_core vise::compat_vicehook vise_compat_common d2d1 dwrite windowscodecs)
    vise_compat_warnings(vise_vicehook_0200_tests)
    add_custom_command(TARGET vise_vicehook_0200_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0200_tests>")
    add_test(NAME vise.compat.vicehook_0200 COMMAND vise_vicehook_0200_tests)
    set_tests_properties(vise.compat.vicehook_0200 PROPERTIES TIMEOUT 30)

    add_executable(vise_vicehook_0340_tests vicehook_0340_tests.cpp)
    target_link_libraries(vise_vicehook_0340_tests PRIVATE vise::offline_core vise::compat_vicehook)
    vise_compat_warnings(vise_vicehook_0340_tests)
    add_custom_command(TARGET vise_vicehook_0340_tests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:vise_compat_vicehook>" "$<TARGET_FILE_DIR:vise_vicehook_0340_tests>")
    add_test(NAME vise.compat.vicehook_0340 COMMAND vise_vicehook_0340_tests)
    set_tests_properties(vise.compat.vicehook_0340 PROPERTIES TIMEOUT 30)
endif()
