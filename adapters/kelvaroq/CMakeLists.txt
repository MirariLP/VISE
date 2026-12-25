# Kelvaroq / Coroq script-hook adapter (vise_kelvaroq_hook.dll).
#
# Kelvaroq and Coroq (v1.5.1+) ignore proxy DLLs in the game/install folder and
# load .asi files only through a loader. Instead they call
# kelvaroq_on_title_mapped() or coroq_on_title_mapped() on each script hook;
# this adapter uses that callback to bootstrap vise_core.dll from the hook's
# own folder, the same way xinput1_4.dll does for runner installs.

if(NOT WIN32)
    return()
endif()

add_library(vise_adapter_kelvaroq SHARED
    vise_kelvaroq_hook.cpp
)

set_target_properties(vise_adapter_kelvaroq PROPERTIES
    OUTPUT_NAME "vise_kelvaroq_hook"
    PREFIX ""
    SUFFIX ".dll"
)

target_compile_features(vise_adapter_kelvaroq PRIVATE cxx_std_20)
target_compile_definitions(vise_adapter_kelvaroq PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

if(MSVC)
    target_compile_options(vise_adapter_kelvaroq PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_adapter_kelvaroq PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
    add_library(vise_kelvaroq_fake_core SHARED
        tests/fake_core.cpp
    )
    set_target_properties(vise_kelvaroq_fake_core PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-core"
        OUTPUT_NAME "vise_core"
        PREFIX ""
        SUFFIX ".dll"
    )
    target_compile_features(vise_kelvaroq_fake_core PRIVATE cxx_std_20)

    add_executable(vise_kelvaroq_hook_tests
        tests/kelvaroq_hook_tests.cpp
    )
    add_dependencies(vise_kelvaroq_hook_tests vise_adapter_kelvaroq vise_kelvaroq_fake_core)
    target_compile_features(vise_kelvaroq_hook_tests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(vise_kelvaroq_fake_core PRIVATE /W4 /permissive- /utf-8)
        target_compile_options(vise_kelvaroq_hook_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME vise.adapter.kelvaroq
        COMMAND vise_kelvaroq_hook_tests
            "$<TARGET_FILE:vise_adapter_kelvaroq>"
            "$<TARGET_FILE:vise_kelvaroq_fake_core>"
            kelvaroq_on_title_mapped
    )
    set_tests_properties(vise.adapter.kelvaroq PROPERTIES TIMEOUT 20)

    add_test(NAME vise.adapter.kelvaroq.coroq
        COMMAND vise_kelvaroq_hook_tests
            "$<TARGET_FILE:vise_adapter_kelvaroq>"
            "$<TARGET_FILE:vise_kelvaroq_fake_core>"
            coroq_on_title_mapped
    )
    set_tests_properties(vise.adapter.kelvaroq.coroq PROPERTIES TIMEOUT 20)
endif()

if(BUILD_TESTING)
    add_library(vise_kelvaroq_legacy_core SHARED tests/fake_core.cpp)
    target_compile_definitions(vise_kelvaroq_legacy_core PRIVATE VISE_FAKE_LEGACY_CORE=1)
    target_compile_features(vise_kelvaroq_legacy_core PRIVATE cxx_std_20)
    set_target_properties(vise_kelvaroq_legacy_core PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-legacy-core"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-legacy-core"
        OUTPUT_NAME "vise_core" PREFIX "" SUFFIX ".dll")
    if(MSVC)
        target_compile_options(vise_kelvaroq_legacy_core PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_dependencies(vise_kelvaroq_hook_tests vise_kelvaroq_legacy_core)
    add_test(NAME vise.adapter.kelvaroq.legacy COMMAND vise_kelvaroq_hook_tests
        "$<TARGET_FILE:vise_adapter_kelvaroq>" "$<TARGET_FILE:vise_kelvaroq_legacy_core>"
        kelvaroq_on_title_mapped)
    set_tests_properties(vise.adapter.kelvaroq.legacy PROPERTIES TIMEOUT 20)

    add_test(NAME vise.adapter.kelvaroq.coroq.legacy COMMAND vise_kelvaroq_hook_tests
        "$<TARGET_FILE:vise_adapter_kelvaroq>" "$<TARGET_FILE:vise_kelvaroq_legacy_core>"
        coroq_on_title_mapped)
    set_tests_properties(vise.adapter.kelvaroq.coroq.legacy PROPERTIES TIMEOUT 20)
endif()
