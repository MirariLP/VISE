file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/core_test_paths.hpp"
    CONTENT "#pragma once\nconstexpr auto repo_profiles_dir = u8R\"vise(${PROJECT_SOURCE_DIR}/profiles)vise\";\n")

add_executable(vise_core_reliability_tests
    core_reliability_tests.cpp
    core_runtime_c11_check.c
)
target_include_directories(vise_core_reliability_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
target_link_libraries(vise_core_reliability_tests PRIVATE vise::offline_core)
target_compile_features(vise_core_reliability_tests PRIVATE c_std_11 cxx_std_20)

if(MSVC)
    target_compile_options(vise_core_reliability_tests PRIVATE
        /W4 $<$<COMPILE_LANGUAGE:CXX>:/permissive-> /utf-8)
else()
    target_compile_options(vise_core_reliability_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.reliability COMMAND vise_core_reliability_tests)
set_tests_properties(vise.core.reliability PROPERTIES TIMEOUT 15)

add_executable(vise_program_task_cache_tests
    program_task_cache_tests.cpp
)
target_link_libraries(vise_program_task_cache_tests PRIVATE vise::offline_core)
target_compile_features(vise_program_task_cache_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_program_task_cache_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_program_task_cache_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.program_task_cache COMMAND vise_program_task_cache_tests)
set_tests_properties(vise.core.program_task_cache PROPERTIES TIMEOUT 15)

add_executable(vise_ped_spawn_tests
    ped_spawn_tests.cpp
)
target_link_libraries(vise_ped_spawn_tests PRIVATE vise::offline_core)
target_compile_features(vise_ped_spawn_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_ped_spawn_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_ped_spawn_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.ped_spawn COMMAND vise_ped_spawn_tests)
set_tests_properties(vise.core.ped_spawn PROPERTIES TIMEOUT 15)

add_executable(vise_object_spawn_tests
    object_spawn_tests.cpp
)
target_link_libraries(vise_object_spawn_tests PRIVATE vise::offline_core)
target_compile_features(vise_object_spawn_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_object_spawn_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_object_spawn_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.object_spawn COMMAND vise_object_spawn_tests)
set_tests_properties(vise.core.object_spawn PROPERTIES TIMEOUT 15)

add_executable(vise_tracked_spawn_tests
    tracked_spawn_tests.cpp
)
target_link_libraries(vise_tracked_spawn_tests PRIVATE vise::offline_core)
target_compile_features(vise_tracked_spawn_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_tracked_spawn_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_tracked_spawn_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.tracked_spawn COMMAND vise_tracked_spawn_tests)
set_tests_properties(vise.core.tracked_spawn PROPERTIES TIMEOUT 15)

add_executable(vise_unicode_glyph_atlas_tests
    unicode_glyph_atlas_tests.cpp
)
target_link_libraries(vise_unicode_glyph_atlas_tests PRIVATE vise::offline_core)
target_compile_features(vise_unicode_glyph_atlas_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_unicode_glyph_atlas_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_unicode_glyph_atlas_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.unicode_glyph_atlas COMMAND vise_unicode_glyph_atlas_tests)
set_tests_properties(vise.core.unicode_glyph_atlas PROPERTIES TIMEOUT 15)

add_executable(vise_vehicle_part_params_tests
    vehicle_part_params_tests.cpp
)
target_link_libraries(vise_vehicle_part_params_tests PRIVATE vise::offline_core)
target_compile_features(vise_vehicle_part_params_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_vehicle_part_params_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_vehicle_part_params_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.vehicle_part_params COMMAND vise_vehicle_part_params_tests)
set_tests_properties(vise.core.vehicle_part_params PROPERTIES TIMEOUT 15)

add_executable(vise_pose_weapon_natives_tests
    pose_weapon_natives_tests.cpp
)
target_link_libraries(vise_pose_weapon_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_pose_weapon_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_pose_weapon_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_pose_weapon_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.pose_weapon_natives COMMAND vise_pose_weapon_natives_tests)
set_tests_properties(vise.core.pose_weapon_natives PROPERTIES TIMEOUT 15)

add_executable(vise_vehicle_handling_natives_tests
    vehicle_handling_natives_tests.cpp
)
target_link_libraries(vise_vehicle_handling_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_vehicle_handling_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_vehicle_handling_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_vehicle_handling_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.vehicle_handling_natives COMMAND vise_vehicle_handling_natives_tests)
set_tests_properties(vise.core.vehicle_handling_natives PROPERTIES TIMEOUT 15)

add_executable(vise_vehicle_cosmetics_natives_tests
    vehicle_cosmetics_natives_tests.cpp
)
target_link_libraries(vise_vehicle_cosmetics_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_vehicle_cosmetics_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_vehicle_cosmetics_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_vehicle_cosmetics_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.vehicle_cosmetics_natives COMMAND vise_vehicle_cosmetics_natives_tests)
set_tests_properties(vise.core.vehicle_cosmetics_natives PROPERTIES TIMEOUT 15)

add_executable(vise_entity_pools_tests
    entity_pools_tests.cpp
)
target_link_libraries(vise_entity_pools_tests PRIVATE vise::offline_core)
target_compile_features(vise_entity_pools_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_entity_pools_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_entity_pools_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.entity_pools COMMAND vise_entity_pools_tests)
set_tests_properties(vise.core.entity_pools PROPERTIES TIMEOUT 15)

add_executable(vise_weather_wind_natives_tests
    weather_wind_natives_tests.cpp
)
target_link_libraries(vise_weather_wind_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_weather_wind_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_weather_wind_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_weather_wind_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.weather_wind_natives COMMAND vise_weather_wind_natives_tests)
set_tests_properties(vise.core.weather_wind_natives PROPERTIES TIMEOUT 15)

add_executable(vise_law_natives_tests
    law_natives_tests.cpp
)
target_link_libraries(vise_law_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_law_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_law_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_law_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.law_natives COMMAND vise_law_natives_tests)
set_tests_properties(vise.core.law_natives PROPERTIES TIMEOUT 15)

add_executable(vise_door_natives_tests
    door_natives_tests.cpp
)
target_link_libraries(vise_door_natives_tests PRIVATE vise::offline_core)
target_compile_features(vise_door_natives_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_door_natives_tests PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(vise_door_natives_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_test(NAME vise.core.door_natives COMMAND vise_door_natives_tests)
set_tests_properties(vise.core.door_natives PROPERTIES TIMEOUT 15)

add_executable(vise_item_give_tests
    item_give_tests.cpp
)
target_link_libraries(vise_item_give_tests PRIVATE vise::offline_core)
target_compile_features(vise_item_give_tests PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(vise_item_give_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_item_give_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.item_give COMMAND vise_item_give_tests)
set_tests_properties(vise.core.item_give PROPERTIES TIMEOUT 15)

add_executable(vise_bank_balance_tests bank_balance_tests.cpp)
target_link_libraries(vise_bank_balance_tests PRIVATE vise::offline_core)
if(MSVC)
    target_compile_options(vise_bank_balance_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_bank_balance_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.bank_balance COMMAND vise_bank_balance_tests)
set_tests_properties(vise.core.bank_balance PROPERTIES TIMEOUT 15)

add_executable(vise_social_feed_tests social_feed_tests.cpp)
target_link_libraries(vise_social_feed_tests PRIVATE vise::offline_core)
target_compile_features(vise_social_feed_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_social_feed_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_social_feed_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.social_feed COMMAND vise_social_feed_tests)
set_tests_properties(vise.core.social_feed PROPERTIES TIMEOUT 15)

add_executable(vise_subtitle_tests subtitle_tests.cpp)
target_link_libraries(vise_subtitle_tests PRIVATE vise::offline_core)
target_compile_features(vise_subtitle_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_subtitle_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_subtitle_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.subtitle COMMAND vise_subtitle_tests)
set_tests_properties(vise.core.subtitle PROPERTIES TIMEOUT 15)

add_executable(vise_phone_comms_tests phone_comms_tests.cpp)
target_link_libraries(vise_phone_comms_tests PRIVATE vise::offline_core)
target_compile_features(vise_phone_comms_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_phone_comms_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_phone_comms_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.phone_comms COMMAND vise_phone_comms_tests)
set_tests_properties(vise.core.phone_comms PROPERTIES TIMEOUT 15)

add_executable(vise_log_writer_tests log_writer_tests.cpp)
target_link_libraries(vise_log_writer_tests PRIVATE vise::offline_core)
target_compile_features(vise_log_writer_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_log_writer_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_log_writer_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.log_writer COMMAND vise_log_writer_tests)
set_tests_properties(vise.core.log_writer PROPERTIES TIMEOUT 30)

add_executable(vise_clothing_inventory_tests
    clothing_inventory_tests.cpp
)
target_link_libraries(vise_clothing_inventory_tests PRIVATE vise::offline_core)
target_compile_features(vise_clothing_inventory_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_clothing_inventory_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_clothing_inventory_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.clothing_inventory COMMAND vise_clothing_inventory_tests)
set_tests_properties(vise.core.clothing_inventory PROPERTIES TIMEOUT 15)

add_executable(vise_native_store_tests native_store_tests.cpp)
target_link_libraries(vise_native_store_tests PRIVATE vise::offline_core)
target_compile_features(vise_native_store_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_native_store_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_native_store_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.native_store COMMAND vise_native_store_tests)
add_test(NAME vise.core.native_store_mismatch COMMAND vise_native_store_tests mismatch)
set_tests_properties(vise.core.native_store vise.core.native_store_mismatch PROPERTIES TIMEOUT 15)

add_executable(vise_replaced_arrays_tests replaced_arrays_tests.cpp)
target_link_libraries(vise_replaced_arrays_tests PRIVATE vise::offline_core)
target_compile_features(vise_replaced_arrays_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_replaced_arrays_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_replaced_arrays_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.replaced_arrays COMMAND vise_replaced_arrays_tests)
set_tests_properties(vise.core.replaced_arrays PROPERTIES TIMEOUT 15)

add_executable(vise_native_item_bundles_tests native_item_bundles_tests.cpp)
target_link_libraries(vise_native_item_bundles_tests PRIVATE vise::offline_core)
target_compile_features(vise_native_item_bundles_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_native_item_bundles_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_native_item_bundles_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.native_item_bundles COMMAND vise_native_item_bundles_tests)
set_tests_properties(vise.core.native_item_bundles PROPERTIES TIMEOUT 15)

add_executable(vise_native_items_preload_tests native_items_preload_tests.cpp)
target_link_libraries(vise_native_items_preload_tests PRIVATE vise::offline_core)
target_compile_features(vise_native_items_preload_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_native_items_preload_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_native_items_preload_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.native_items_preload COMMAND vise_native_items_preload_tests)
set_tests_properties(vise.core.native_items_preload PROPERTIES TIMEOUT 15)
# Both synthetic images register the item lookup beside the preload file.
set_tests_properties(vise.core.native_items_preload vise.core.native_store PROPERTIES RESOURCE_LOCK item_preload)

add_executable(vise_overlay_boot_gate_tests
    overlay_boot_gate_tests.cpp
)
target_link_libraries(vise_overlay_boot_gate_tests PRIVATE vise::offline_core)
target_compile_features(vise_overlay_boot_gate_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_overlay_boot_gate_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_overlay_boot_gate_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.overlay_boot_gate COMMAND vise_overlay_boot_gate_tests)
set_tests_properties(vise.core.overlay_boot_gate PROPERTIES TIMEOUT 15)

add_executable(vise_frame_gen_compat_tests
    frame_gen_compat_tests.cpp
)
target_link_libraries(vise_frame_gen_compat_tests PRIVATE vise::offline_core)
target_compile_features(vise_frame_gen_compat_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_frame_gen_compat_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_frame_gen_compat_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.frame_gen_compat COMMAND vise_frame_gen_compat_tests)
set_tests_properties(vise.core.frame_gen_compat PROPERTIES TIMEOUT 15)

add_executable(vise_weapon_register_tests
    weapon_register_tests.cpp
)
target_link_libraries(vise_weapon_register_tests PRIVATE vise::offline_core)
target_compile_features(vise_weapon_register_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_weapon_register_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_weapon_register_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.weapon_register COMMAND vise_weapon_register_tests)
set_tests_properties(vise.core.weapon_register PROPERTIES TIMEOUT 20)

add_executable(vise_weapon_dye_tests
    weapon_dye_tests.cpp
)
target_link_libraries(vise_weapon_dye_tests PRIVATE vise::offline_core)
target_compile_features(vise_weapon_dye_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_weapon_dye_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_weapon_dye_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.weapon_dye COMMAND vise_weapon_dye_tests)
set_tests_properties(vise.core.weapon_dye PROPERTIES TIMEOUT 20)

add_executable(vise_item_catalog_tests
    item_catalog_tests.cpp
)
target_link_libraries(vise_item_catalog_tests PRIVATE vise::offline_core)
target_compile_features(vise_item_catalog_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_item_catalog_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_item_catalog_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vise.core.item_catalog COMMAND vise_item_catalog_tests)
set_tests_properties(vise.core.item_catalog PROPERTIES TIMEOUT 15)

add_executable(vise_vehicle_mod_shop_tests
    vehicle_mod_shop_tests.cpp
)
target_link_libraries(vise_vehicle_mod_shop_tests PRIVATE vise::offline_core)
target_compile_features(vise_vehicle_mod_shop_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_vehicle_mod_shop_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_vehicle_mod_shop_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.vehicle_mod_shop COMMAND vise_vehicle_mod_shop_tests)
set_tests_properties(vise.core.vehicle_mod_shop PROPERTIES TIMEOUT 15)

add_executable(vise_update_reminder_tests
    update_reminder_tests.cpp
)
target_link_libraries(vise_update_reminder_tests PRIVATE vise::offline_core)
target_compile_features(vise_update_reminder_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_update_reminder_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_update_reminder_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.update_reminder COMMAND vise_update_reminder_tests)
set_tests_properties(vise.core.update_reminder PROPERTIES TIMEOUT 15)

add_executable(vise_overlay_hdr_tests
    overlay_hdr_tests.cpp
)
target_link_libraries(vise_overlay_hdr_tests PRIVATE vise::offline_core)
target_compile_features(vise_overlay_hdr_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_overlay_hdr_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_overlay_hdr_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.overlay_hdr COMMAND vise_overlay_hdr_tests)
set_tests_properties(vise.core.overlay_hdr PROPERTIES TIMEOUT 15)

add_executable(vise_sdk_builtins_tests
    sdk_builtins_tests.cpp
)
target_include_directories(vise_sdk_builtins_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
target_link_libraries(vise_sdk_builtins_tests PRIVATE vise::offline_core)
target_compile_features(vise_sdk_builtins_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_sdk_builtins_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_sdk_builtins_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.sdk_builtins COMMAND vise_sdk_builtins_tests)
set_tests_properties(vise.core.sdk_builtins PROPERTIES TIMEOUT 15)

if(WIN32)
    add_executable(vise_mapped_image_tests mapped_image_tests.cpp)
    target_include_directories(vise_mapped_image_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
    target_link_libraries(vise_mapped_image_tests PRIVATE vise::offline_core)
    if(MSVC)
        target_compile_options(vise_mapped_image_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME vise.core.kelvaroq_image_hint COMMAND vise_mapped_image_tests)
endif()
add_library(vise_mod_package_fixture SHARED
    mod_package_fixture_plugin.cpp
)
target_link_libraries(vise_mod_package_fixture PRIVATE vise::sdk)
set_target_properties(vise_mod_package_fixture PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_options(vise_mod_package_fixture PRIVATE -Wl,--hash-style=both)
endif()
if(MSVC)
    target_compile_options(vise_mod_package_fixture PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_mod_package_fixture PRIVATE -Wall -Wextra -Wpedantic)
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/mod_package_test_config.hpp"
    CONTENT "#pragma once\nconstexpr auto module_fixture = u8R\"vise($<TARGET_FILE:vise_mod_package_fixture>)vise\";\n")

add_executable(vise_mod_package_tests
    mod_package_tests.cpp
)
target_include_directories(vise_mod_package_tests PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>"
)
target_link_libraries(vise_mod_package_tests PRIVATE vise::offline_core)
target_compile_features(vise_mod_package_tests PRIVATE cxx_std_20)
add_dependencies(vise_mod_package_tests vise_mod_package_fixture)
if(MSVC)
    target_compile_options(vise_mod_package_tests PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(vise_mod_package_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vise.core.mod_package COMMAND vise_mod_package_tests)
set_tests_properties(vise.core.mod_package PROPERTIES TIMEOUT 20)

add_executable(vise_bink_skip_tests
    bink_skip_tests.cpp
)
target_link_libraries(vise_bink_skip_tests PRIVATE vise::offline_core)
target_compile_features(vise_bink_skip_tests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(vise_bink_skip_tests PRIVATE /W4 /permissive- /utf-8 /WX)
else()
    target_compile_options(vise_bink_skip_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME vise.core.bink_skip COMMAND vise_bink_skip_tests)
set_tests_properties(vise.core.bink_skip PROPERTIES TIMEOUT 15)

add_custom_target(vise_core_tests DEPENDS
    vise_core_reliability_tests
    vise_program_task_cache_tests
    vise_ped_spawn_tests
    vise_object_spawn_tests
    vise_item_give_tests
    vise_bank_balance_tests
    vise_subtitle_tests
    vise_phone_comms_tests
    vise_social_feed_tests
    vise_log_writer_tests
    vise_clothing_inventory_tests
    vise_native_item_bundles_tests
    vise_native_items_preload_tests
    vise_native_store_tests
    vise_replaced_arrays_tests
    vise_overlay_boot_gate_tests
    vise_frame_gen_compat_tests
    vise_item_catalog_tests
    vise_weapon_register_tests
    vise_weapon_dye_tests
    vise_vehicle_mod_shop_tests
    vise_vehicle_part_params_tests
    vise_pose_weapon_natives_tests
    vise_vehicle_handling_natives_tests
    vise_vehicle_cosmetics_natives_tests
    vise_entity_pools_tests
    vise_weather_wind_natives_tests
    vise_law_natives_tests
    vise_door_natives_tests
    vise_overlay_hdr_tests
    vise_sdk_builtins_tests
    vise_mod_package_tests
    vise_bink_skip_tests
)
if(TARGET vise_mapped_image_tests)
    add_dependencies(vise_core_tests vise_mapped_image_tests)
endif()
