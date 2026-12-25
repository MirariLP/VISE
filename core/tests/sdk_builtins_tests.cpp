#include <vise_builtins.hpp>

#include <vise/cash.hpp>
#include <vise/clothing_inventory.hpp>
#include <vise/door_natives.hpp>
#include <vise/entity_pools.hpp>
#include <vise/frag_breaking.hpp>
#include <vise/gps_route.hpp>
#include <vise/hud_hint.hpp>
#include <vise/interaction_text.hpp>
#include <vise/item_give.hpp>
#include <vise/law_natives.hpp>
#include <vise/model_outfits.hpp>
#include <vise/native_registry.hpp>
#include <vise/object_spawn.hpp>
#include <vise/objective_text.hpp>
#include <vise/offline_core.hpp>
#include <vise/outfit_collections.hpp>
#include <vise/outfit_items.hpp>
#include <vise/ped_spawn.hpp>
#include <vise/phone_comms.hpp>
#include <vise/pose_weapon_natives.hpp>
#include <vise/social_feed.hpp>
#include <vise/subtitle.hpp>
#include <vise/text_labels.hpp>
#include <vise/text_messages.hpp>
#include <vise/timecycle_vars.hpp>
#include <vise/tracked_spawn.hpp>
#include <vise/vehicle_cosmetics_natives.hpp>
#include <vise/vehicle_create.hpp>
#include <vise/vehicle_handling_natives.hpp>
#include <vise/vehicle_part_params.hpp>
#include <vise/weather_wind_natives.hpp>

#include "core_test_paths.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace {

int g_failures = 0;

void fail(const char* expr, int line)
{
    std::fprintf(stderr, "FAIL sdk_builtins_tests.cpp:%d: %s\n", line, expr);
    ++g_failures;
}

#define CHECK(expr)                \
    do {                           \
        if (!(expr))               \
            fail(#expr, __LINE__); \
    } while (0)

// Compile-time verification against all core header hash constants.
static_assert(vise::subtitle::show_native_hash == vise::core::subtitle_show_native_hash);
static_assert(vise::subtitle::clear_native_hash == vise::core::subtitle_clear_native_hash);

static_assert(vise::wardrobe::item_count_hash == vise::core::wardrobe_item_count_native_hash);
static_assert(vise::wardrobe::get_item_hash == vise::core::wardrobe_get_item_native_hash);
static_assert(vise::wardrobe::has_item_hash == vise::core::wardrobe_has_item_native_hash);
static_assert(vise::wardrobe::add_item_hash == vise::core::wardrobe_add_item_native_hash);

static_assert(vise::spawn::create_ped_hash == vise::core::ped_spawn_native_hash);
static_assert(vise::spawn::create_vehicle_hash == vise::core::vehicle_create_native_hash);
static_assert(vise::spawn::create_object_hash == vise::core::object_spawn_native_hash);
static_assert(vise::spawn::create_ped_tracked_hash == vise::core::tracked_ped_spawn_native_hash);
static_assert(vise::spawn::create_vehicle_tracked_hash ==
              vise::core::tracked_vehicle_spawn_native_hash);
static_assert(vise::spawn::create_object_tracked_hash ==
              vise::core::tracked_object_spawn_native_hash);
static_assert(vise::spawn::create_result_hash == vise::core::tracked_spawn_result_native_hash);
static_assert(vise::spawn::create_release_hash == vise::core::tracked_spawn_release_native_hash);
static_assert(vise::spawn::give_item_to_ped_hash == vise::core::item_give_native_hash);
static_assert(vise::spawn::set_entity_can_break_hash == vise::core::frag_breaking_native_hash);

static_assert(vise::vehicle::get_part_param_f32_hash == vise::core::get_vehicle_part_param_f32_hash);
static_assert(vise::vehicle::set_part_param_f32_hash == vise::core::set_vehicle_part_param_f32_hash);
static_assert(vise::vehicle::get_part_param_i32_hash == vise::core::get_vehicle_part_param_i32_hash);
static_assert(vise::vehicle::set_part_param_i32_hash == vise::core::set_vehicle_part_param_i32_hash);
static_assert(vise::vehicle::get_part_param_bool_hash ==
              vise::core::get_vehicle_part_param_bool_hash);
static_assert(vise::vehicle::set_part_param_bool_hash ==
              vise::core::set_vehicle_part_param_bool_hash);
static_assert(vise::vehicle::reset_part_param_hash == vise::core::reset_vehicle_part_param_hash);
static_assert(vise::vehicle::get_part_count_hash == vise::core::get_vehicle_part_count_hash);
static_assert(vise::vehicle::get_part_id_at_hash == vise::core::get_vehicle_part_id_at_hash);
static_assert(vise::vehicle::get_param_count_hash == vise::core::get_vehicle_param_count_hash);
static_assert(vise::vehicle::get_param_at_hash == vise::core::get_vehicle_param_at_hash);
static_assert(vise::vehicle::get_handling_f32_hash == vise::core::get_vehicle_handling_f32_hash);
static_assert(vise::vehicle::set_handling_f32_hash == vise::core::set_vehicle_handling_f32_hash);
static_assert(vise::vehicle::reset_handling_field_hash ==
              vise::core::reset_vehicle_handling_field_hash);
static_assert(vise::vehicle::reset_handling_hash == vise::core::reset_vehicle_handling_hash);
static_assert(vise::vehicle::get_handling_field_count_hash ==
              vise::core::get_vehicle_handling_field_count_hash);
static_assert(vise::vehicle::get_handling_field_at_hash ==
              vise::core::get_vehicle_handling_field_at_hash);
static_assert(vise::vehicle::get_handling_field_name_at_hash ==
              vise::core::get_vehicle_handling_field_name_at_hash);
static_assert(vise::vehicle::get_mod_kit_hash_hash == vise::core::get_vehicle_mod_kit_hash_hash);
static_assert(vise::vehicle::get_mod_kit_group_count_hash ==
              vise::core::get_vehicle_mod_kit_group_count_hash);
static_assert(vise::vehicle::get_mod_kit_item_count_hash ==
              vise::core::get_vehicle_mod_kit_item_count_hash);
static_assert(vise::vehicle::get_mod_kit_item_hash_hash ==
              vise::core::get_vehicle_mod_kit_item_hash_hash);
static_assert(vise::vehicle::set_plate_text_hash == vise::core::set_vehicle_plate_text_hash);
static_assert(vise::vehicle::get_plate_text_hash == vise::core::get_vehicle_plate_text_hash);
static_assert(vise::vehicle::get_paint_count_hash == vise::core::get_paint_count_hash);
static_assert(vise::vehicle::get_paint_info_at_hash == vise::core::get_paint_info_at_hash);
static_assert(vise::vehicle::get_paint_rgb_hash == vise::core::get_paint_rgb_hash);
static_assert(vise::vehicle::get_preset_count_hash == vise::core::get_vehicle_preset_count_hash);
static_assert(vise::vehicle::get_preset_at_hash == vise::core::get_vehicle_preset_at_hash);
static_assert(vise::vehicle::get_light_group_count_hash ==
              vise::core::get_vehicle_light_group_count_hash);
static_assert(vise::vehicle::get_light_group_at_hash ==
              vise::core::get_vehicle_light_group_at_hash);

static_assert(vise::ui::show_hint_hash == vise::core::hud_hint_native_hash);
static_assert(vise::ui::set_interaction_prompt_text_hash ==
              vise::core::interaction_text_native_hash);
static_assert(vise::ui::show_objective_hash == vise::core::objective_show_native_hash);
static_assert(vise::ui::clear_objective_hash == vise::core::objective_clear_native_hash);
static_assert(vise::ui::add_text_message_hash == vise::core::text_message_add_native_hash);

static_assert(vise::text::set_label_hash == vise::core::text_label_set_native_hash);
static_assert(vise::text::clear_label_hash == vise::core::text_label_clear_native_hash);
static_assert(vise::text::get_label_hash == vise::core::text_label_get_native_hash);

static_assert(vise::timecycle::set_var_override_hash == vise::core::timecycle_var_set_native_hash);
static_assert(vise::timecycle::clear_var_override_hash ==
              vise::core::timecycle_var_clear_native_hash);
static_assert(vise::timecycle::get_var_hash == vise::core::timecycle_var_get_native_hash);

static_assert(vise::gps::start_route_hash == vise::core::gps_route_native_hash);
static_assert(vise::gps::start_route_to_blip_hash == vise::core::gps_route_to_blip_native_hash);

static_assert(vise::economy::add_cash_hash == vise::core::cash_native_hash);
static_assert(vise::economy::get_bank_balance_hash == vise::core::bank_balance_native_hash);
static_assert(vise::economy::lx_bank_hash == vise::core::lx_bank_native_hash);
static_assert(vise::economy::bank_credit_hash == vise::core::bank_credit_native_hash);
static_assert(vise::economy::bank_room_hash == vise::core::bank_room_native_hash);
static_assert(vise::economy::bank_debit_hash == vise::core::bank_debit_native_hash);

static_assert(vise::items::info_find_hash == vise::core::item_info_find_native_hash);
static_assert(vise::items::info_count_hash == vise::core::item_info_count_native_hash);
static_assert(vise::items::info_hash_at_hash == vise::core::item_info_hash_at_native_hash);
static_assert(vise::items::load_outfit_collection_hash ==
              vise::core::outfit_collection_load_native_hash);
static_assert(vise::items::request_model_outfit_hash ==
              vise::core::model_outfit_request_native_hash);
static_assert(vise::items::get_outfit_collection_item_hash ==
              vise::core::outfit_collection_item_native_hash);

static_assert(vise::phone::notify_hash == vise::core::phone_notify_native_hash);
static_assert(vise::phone::incoming_call_hash == vise::core::phone_incoming_call_native_hash);
static_assert(vise::phone::call_state_hash == vise::core::phone_call_state_native_hash);
static_assert(vise::phone::end_call_hash == vise::core::phone_end_call_native_hash);
static_assert(vise::phone::sms_send_hash == vise::core::sms_send_native_hash);
static_assert(vise::phone::sms_set_replies_hash == vise::core::sms_set_replies_native_hash);
static_assert(vise::phone::sms_poll_reply_hash == vise::core::sms_poll_reply_native_hash);
static_assert(vise::phone::sms_clear_thread_hash == vise::core::sms_clear_thread_native_hash);

static_assert(vise::social::register_profile_hash == vise::core::social_register_profile_hash);
static_assert(vise::social::add_post_hash == vise::core::social_add_post_hash);
static_assert(vise::social::add_comment_hash == vise::core::social_add_comment_hash);
static_assert(vise::social::set_like_hash == vise::core::social_set_like_hash);
static_assert(vise::social::poll_event_hash == vise::core::social_poll_event_hash);
static_assert(vise::social::clear_hash == vise::core::social_clear_hash);
static_assert(vise::social::snapshot_hash == vise::core::social_snapshot_hash);
static_assert(vise::social::remove_hash == vise::core::social_remove_hash);
static_assert(vise::social::set_image_hash == vise::core::social_set_image_hash);
static_assert(vise::social::set_interact_hash == vise::core::social_set_interact_hash);

static_assert(vise::runtime::game_image_base_hash == vise::core::game_image_base_native_hash);

static_assert(vise::pose::set_rotation_hash == vise::core::ped_bone_set_rotation_hash);
static_assert(vise::pose::set_offset_hash == vise::core::ped_bone_set_offset_hash);
static_assert(vise::pose::set_scale_hash == vise::core::ped_bone_set_scale_hash);
static_assert(vise::pose::clear_hash == vise::core::ped_bone_clear_hash);
static_assert(vise::pose::clear_all_hash == vise::core::ped_bone_clear_all_hash);
static_assert(vise::pose::override_count_hash == vise::core::ped_bone_override_count_hash);
static_assert(vise::pose::bone_count_hash == vise::core::ped_bone_count_hash);

static_assert(vise::weapon::info_count_hash == vise::core::weapon_info_count_hash);
static_assert(vise::weapon::info_hash_at_hash == vise::core::weapon_info_hash_at_hash);
static_assert(vise::weapon::info_get_u32_hash == vise::core::weapon_info_get_u32_hash);
static_assert(vise::weapon::info_set_u32_hash == vise::core::weapon_info_set_u32_hash);
static_assert(vise::weapon::info_reset_hash == vise::core::weapon_info_reset_hash);
static_assert(vise::weapon::info_reset_all_hash == vise::core::weapon_info_reset_all_hash);

static_assert(vise::pools::get_capacity_hash == vise::core::pool_get_capacity_hash);
static_assert(vise::pools::get_count_hash == vise::core::pool_get_count_hash);
static_assert(vise::pools::snapshot_hash == vise::core::pool_snapshot_hash);
static_assert(vise::pools::snapshot_at_hash == vise::core::pool_snapshot_at_hash);
static_assert(vise::pools::find_nearest_hash == vise::core::pool_find_nearest_hash);
static_assert(vise::pools::count_in_radius_hash == vise::core::pool_count_in_radius_hash);

static_assert(vise::weather::type_count_hash == vise::core::weather_type_count_hash);
static_assert(vise::weather::type_at_hash == vise::core::weather_type_at_hash);
static_assert(vise::weather::get_snow_override_hash == vise::core::weather_get_snow_override_hash);
static_assert(vise::weather::set_snow_override_hash == vise::core::weather_set_snow_override_hash);
static_assert(vise::weather::clear_snow_override_hash ==
              vise::core::weather_clear_snow_override_hash);
static_assert(vise::weather::get_wetness_hash == vise::core::weather_get_wetness_hash);
static_assert(vise::weather::set_wetness_override_hash ==
              vise::core::weather_set_wetness_override_hash);
static_assert(vise::weather::clear_wetness_override_hash ==
              vise::core::weather_clear_wetness_override_hash);
static_assert(vise::weather::wind_set_dir_override_hash ==
              vise::core::wind_set_direction_override_hash);
static_assert(vise::weather::wind_clear_dir_override_hash ==
              vise::core::wind_clear_direction_override_hash);
static_assert(vise::weather::clock_get_ms_per_min_hash ==
              vise::core::clock_get_ms_per_minute_hash);
static_assert(vise::weather::clock_set_ms_per_min_hash ==
              vise::core::clock_set_ms_per_minute_hash);

static_assert(vise::law::get_ped_state_hash == vise::core::law_get_ped_state_hash);
static_assert(vise::law::get_ped_flags_hash == vise::core::law_get_ped_flags_hash);
static_assert(vise::law::set_ped_flag_hash == vise::core::law_set_ped_flag_hash);
static_assert(vise::law::get_max_wanted_hash == vise::core::law_get_max_wanted_hash);
static_assert(vise::law::get_threat_state_hash == vise::core::law_get_threat_state_hash);
static_assert(vise::law::get_ped_incident_id_hash == vise::core::law_get_ped_incident_id_hash);

static_assert(vise::doors::get_count_hash == vise::core::door_get_count_hash);
static_assert(vise::doors::snapshot_hash == vise::core::door_snapshot_hash);
static_assert(vise::doors::snapshot_at_hash == vise::core::door_snapshot_at_hash);
static_assert(vise::doors::get_info_hash == vise::core::door_get_info_hash);
static_assert(vise::doors::get_pos_hash == vise::core::door_get_pos_hash);
static_assert(vise::doors::find_nearest_hash == vise::core::door_find_nearest_hash);

struct BuiltinSpec {
    const char* name;
    uint64_t hash;
};

constexpr std::array<BuiltinSpec, 165> kAllBuiltins{{
    // vise::subtitle (2)
    {"VISE::_SHOW_SUBTITLE", vise::subtitle::show_native_hash},
    {"VISE::_CLEAR_SUBTITLE", vise::subtitle::clear_native_hash},
    // vise::wardrobe (7)
    {"VISE::_WARDROBE_ITEM_COUNT", vise::wardrobe::item_count_hash},
    {"VISE::_WARDROBE_GET_ITEM", vise::wardrobe::get_item_hash},
    {"VISE::_WARDROBE_HAS_ITEM", vise::wardrobe::has_item_hash},
    {"VISE::_WARDROBE_ADD_ITEM", vise::wardrobe::add_item_hash},
    {"VISE::_WARDROBE_GRANT", vise::wardrobe::grant_hash},
    {"VISE::_WARDROBE_GRANT_V", vise::wardrobe::grant_v_hash},
    {"VISE::_WARDROBE_SLOT_OF", vise::wardrobe::slot_of_hash},
    // vise::spawn (10)
    {"VISE::_CREATE_PED", vise::spawn::create_ped_hash},
    {"VISE::_CREATE_VEHICLE", vise::spawn::create_vehicle_hash},
    {"VISE::_CREATE_OBJECT", vise::spawn::create_object_hash},
    {"VISE::_CREATE_PED_TRACKED", vise::spawn::create_ped_tracked_hash},
    {"VISE::_CREATE_VEHICLE_TRACKED", vise::spawn::create_vehicle_tracked_hash},
    {"VISE::_CREATE_OBJECT_TRACKED", vise::spawn::create_object_tracked_hash},
    {"VISE::_CREATE_RESULT", vise::spawn::create_result_hash},
    {"VISE::_CREATE_RELEASE", vise::spawn::create_release_hash},
    {"VISE::_GIVE_ITEM_TO_PED", vise::spawn::give_item_to_ped_hash},
    {"VISE::_SET_ENTITY_CAN_BREAK", vise::spawn::set_entity_can_break_hash},
    // vise::vehicle (31)
    {"VISE::_GET_VEHICLE_PART_PARAM_F32", vise::vehicle::get_part_param_f32_hash},
    {"VISE::_SET_VEHICLE_PART_PARAM_F32", vise::vehicle::set_part_param_f32_hash},
    {"VISE::_GET_VEHICLE_PART_PARAM_I32", vise::vehicle::get_part_param_i32_hash},
    {"VISE::_SET_VEHICLE_PART_PARAM_I32", vise::vehicle::set_part_param_i32_hash},
    {"VISE::_GET_VEHICLE_PART_PARAM_BOOL", vise::vehicle::get_part_param_bool_hash},
    {"VISE::_SET_VEHICLE_PART_PARAM_BOOL", vise::vehicle::set_part_param_bool_hash},
    {"VISE::_RESET_VEHICLE_PART_PARAM", vise::vehicle::reset_part_param_hash},
    {"VISE::_GET_VEHICLE_PART_COUNT", vise::vehicle::get_part_count_hash},
    {"VISE::_GET_VEHICLE_PART_ID_AT", vise::vehicle::get_part_id_at_hash},
    {"VISE::_GET_VEHICLE_PARAM_COUNT", vise::vehicle::get_param_count_hash},
    {"VISE::_GET_VEHICLE_PARAM_AT", vise::vehicle::get_param_at_hash},
    {"VISE::_GET_VEHICLE_HANDLING_F32", vise::vehicle::get_handling_f32_hash},
    {"VISE::_SET_VEHICLE_HANDLING_F32", vise::vehicle::set_handling_f32_hash},
    {"VISE::_RESET_VEHICLE_HANDLING_FIELD", vise::vehicle::reset_handling_field_hash},
    {"VISE::_RESET_VEHICLE_HANDLING", vise::vehicle::reset_handling_hash},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_COUNT", vise::vehicle::get_handling_field_count_hash},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_AT", vise::vehicle::get_handling_field_at_hash},
    {"VISE::_GET_VEHICLE_HANDLING_FIELD_NAME_AT", vise::vehicle::get_handling_field_name_at_hash},
    {"VISE::_GET_VEHICLE_MOD_KIT_HASH", vise::vehicle::get_mod_kit_hash_hash},
    {"VISE::_GET_VEHICLE_MOD_KIT_GROUP_COUNT", vise::vehicle::get_mod_kit_group_count_hash},
    {"VISE::_GET_VEHICLE_MOD_KIT_ITEM_COUNT", vise::vehicle::get_mod_kit_item_count_hash},
    {"VISE::_GET_VEHICLE_MOD_KIT_ITEM_HASH", vise::vehicle::get_mod_kit_item_hash_hash},
    {"VISE::_SET_VEHICLE_PLATE_TEXT", vise::vehicle::set_plate_text_hash},
    {"VISE::_GET_VEHICLE_PLATE_TEXT", vise::vehicle::get_plate_text_hash},
    {"VISE::_GET_PAINT_COUNT", vise::vehicle::get_paint_count_hash},
    {"VISE::_GET_PAINT_INFO_AT", vise::vehicle::get_paint_info_at_hash},
    {"VISE::_GET_PAINT_RGB", vise::vehicle::get_paint_rgb_hash},
    {"VISE::_GET_VEHICLE_PRESET_COUNT", vise::vehicle::get_preset_count_hash},
    {"VISE::_GET_VEHICLE_PRESET_AT", vise::vehicle::get_preset_at_hash},
    {"VISE::_GET_VEHICLE_LIGHT_GROUP_COUNT", vise::vehicle::get_light_group_count_hash},
    {"VISE::_GET_VEHICLE_LIGHT_GROUP_AT", vise::vehicle::get_light_group_at_hash},
    // vise::ui (5)
    {"VISE::_SHOW_HINT", vise::ui::show_hint_hash},
    {"VISE::_SET_INTERACTION_PROMPT_TEXT", vise::ui::set_interaction_prompt_text_hash},
    {"VISE::_SHOW_OBJECTIVE", vise::ui::show_objective_hash},
    {"VISE::_CLEAR_OBJECTIVE", vise::ui::clear_objective_hash},
    {"VISE::_ADD_TEXT_MESSAGE", vise::ui::add_text_message_hash},
    // vise::text (4)
    {"VISE::_SET_TEXT_LABEL", vise::text::set_label_hash},
    {"VISE::_CLEAR_TEXT_LABEL", vise::text::clear_label_hash},
    {"VISE::_GET_TEXT_LABEL", vise::text::get_label_hash},
    {"VISE::_TEXT_SET", vise::text::set_hash},
    // vise::timecycle (3)
    {"VISE::_SET_TIMECYCLE_VAR_OVERRIDE", vise::timecycle::set_var_override_hash},
    {"VISE::_CLEAR_TIMECYCLE_VAR_OVERRIDE", vise::timecycle::clear_var_override_hash},
    {"VISE::_GET_TIMECYCLE_VAR", vise::timecycle::get_var_hash},
    // vise::gps (2)
    {"VISE::_START_GPS_ROUTE", vise::gps::start_route_hash},
    {"VISE::_START_GPS_ROUTE_TO_BLIP", vise::gps::start_route_to_blip_hash},
    // vise::economy (6)
    {"VISE::_ADD_CASH", vise::economy::add_cash_hash},
    {"VISE::_GET_BANK_BALANCE", vise::economy::get_bank_balance_hash},
    {"VISE::_LX_BANK", vise::economy::lx_bank_hash},
    {"VISE::_BANK_CREDIT", vise::economy::bank_credit_hash},
    {"VISE::_BANK_ROOM", vise::economy::bank_room_hash},
    {"VISE::_BANK_DEBIT", vise::economy::bank_debit_hash},
    // vise::story (9)
    {"VISE::_FLOW_RUN", vise::story::flow_run_hash},
    {"VISE::_FLOW_STATUS", vise::story::flow_status_hash},
    {"VISE::_FLOW_IS_RUNNING", vise::story::flow_is_running_hash},
    {"VISE::_FLOW_ACTIVE_COUNT", vise::story::flow_active_count_hash},
    {"VISE::_FLOW_ACTIVE_NODE", vise::story::flow_active_node_hash},
    {"VISE::_FLOW_REFRESH", vise::story::flow_refresh_hash},
    {"VISE::_FLOW_PASS_NODE", vise::story::flow_pass_node_hash},
    {"VISE::_IS_MISSION_ACTIVE", vise::story::mission_active_hash},
    {"VISE::_STORY_SAVE_WRITE_COUNT", vise::story::save_write_count_hash},
    // vise::items (15)
    {"VISE::_ITEM_INFO_FIND", vise::items::info_find_hash},
    {"VISE::_ITEM_INFO_COUNT", vise::items::info_count_hash},
    {"VISE::_ITEM_INFO_HASH_AT", vise::items::info_hash_at_hash},
    {"VISE::_ITEM_INFO_ADD", vise::items::info_add_hash},
    {"VISE::_ITEM_INFO_PRELOAD", vise::items::info_preload_hash},
    {"VISE::_ITEM_OWN_KIT", vise::items::own_kit_hash},
    {"VISE::_ITEM_SET_ADD_LIKE", vise::items::set_add_like_hash},
    {"VISE::_ITEM_SET_ADD_SECTION", vise::items::set_add_section_hash},
    {"VISE::_ITEM_SET_NAME", vise::items::set_name_hash},
    {"VISE::_ITEM_SET_ADD_TO_NODE", vise::items::set_add_to_node_hash},
    {"VISE::_ITEM_COST_SET", vise::items::cost_set_hash},
    {"VISE::_ITEM_COST_CLEAR", vise::items::cost_clear_hash},
    {"VISE::_LOAD_OUTFIT_COLLECTION", vise::items::load_outfit_collection_hash},
    {"VISE::_REQUEST_MODEL_OUTFIT", vise::items::request_model_outfit_hash},
    {"VISE::_GET_OUTFIT_COLLECTION_ITEM", vise::items::get_outfit_collection_item_hash},
    // vise::store (7)
    {"VISE::_STORE_ITEM_ADD", vise::store::item_add_hash},
    {"VISE::_STORE_ITEM_INFO", vise::store::item_info_hash},
    {"VISE::_STORE_OPEN_SECTION", vise::store::open_section_hash},
    {"VISE::_STORE_KIT_LOADED", vise::store::kit_loaded_hash},
    {"VISE::_STORE_ITEM_SHOW", vise::store::item_show_hash},
    {"VISE::_STORE_RACKS_WATCH", vise::store::racks_watch_hash},
    {"VISE::_STORE_COUNTER_OPEN", vise::store::counter_open_hash},
    // vise::phone (9)
    {"VISE::_PHONE_NOTIFY", vise::phone::notify_hash},
    {"VISE::_PHONE_PLAY_SOUND", vise::phone::play_sound_hash},
    {"VISE::_PHONE_INCOMING_CALL", vise::phone::incoming_call_hash},
    {"VISE::_PHONE_CALL_STATE", vise::phone::call_state_hash},
    {"VISE::_PHONE_END_CALL", vise::phone::end_call_hash},
    {"VISE::_SMS_SEND", vise::phone::sms_send_hash},
    {"VISE::_SMS_SET_REPLIES", vise::phone::sms_set_replies_hash},
    {"VISE::_SMS_POLL_REPLY", vise::phone::sms_poll_reply_hash},
    {"VISE::_SMS_CLEAR_THREAD", vise::phone::sms_clear_thread_hash},
    // vise::social (10)
    {"VISE::_SOCIAL_REGISTER_PROFILE", vise::social::register_profile_hash},
    {"VISE::_SOCIAL_ADD_POST", vise::social::add_post_hash},
    {"VISE::_SOCIAL_ADD_COMMENT", vise::social::add_comment_hash},
    {"VISE::_SOCIAL_SET_LIKE", vise::social::set_like_hash},
    {"VISE::_SOCIAL_POLL_EVENT", vise::social::poll_event_hash},
    {"VISE::_SOCIAL_CLEAR", vise::social::clear_hash},
    {"VISE::_SOCIAL_SNAPSHOT", vise::social::snapshot_hash},
    {"VISE::_SOCIAL_REMOVE", vise::social::remove_hash},
    {"VISE::_SOCIAL_SET_IMAGE", vise::social::set_image_hash},
    {"VISE::_SOCIAL_SET_INTERACT", vise::social::set_interact_hash},
    // vise::runtime (2)
    {"VISE::_GAME_IMAGE_BASE", vise::runtime::game_image_base_hash},
    {"VISE::_GAME_MEMORY", vise::runtime::game_memory_hash},
    // vise::pose (7)
    {"VISE::_PED_BONE_SET_ROTATION", vise::pose::set_rotation_hash},
    {"VISE::_PED_BONE_SET_OFFSET", vise::pose::set_offset_hash},
    {"VISE::_PED_BONE_SET_SCALE", vise::pose::set_scale_hash},
    {"VISE::_PED_BONE_CLEAR", vise::pose::clear_hash},
    {"VISE::_PED_BONE_CLEAR_ALL", vise::pose::clear_all_hash},
    {"VISE::_PED_BONE_OVERRIDE_COUNT", vise::pose::override_count_hash},
    {"VISE::_PED_BONE_COUNT", vise::pose::bone_count_hash},
    // vise::weapon (6)
    {"VISE::_WEAPON_INFO_COUNT", vise::weapon::info_count_hash},
    {"VISE::_WEAPON_INFO_HASH_AT", vise::weapon::info_hash_at_hash},
    {"VISE::_WEAPON_INFO_GET_U32", vise::weapon::info_get_u32_hash},
    {"VISE::_WEAPON_INFO_SET_U32", vise::weapon::info_set_u32_hash},
    {"VISE::_WEAPON_INFO_RESET", vise::weapon::info_reset_hash},
    {"VISE::_WEAPON_INFO_RESET_ALL", vise::weapon::info_reset_all_hash},
    // vise::pools (6)
    {"VISE::_POOL_GET_CAPACITY", vise::pools::get_capacity_hash},
    {"VISE::_POOL_GET_COUNT", vise::pools::get_count_hash},
    {"VISE::_POOL_SNAPSHOT", vise::pools::snapshot_hash},
    {"VISE::_POOL_SNAPSHOT_AT", vise::pools::snapshot_at_hash},
    {"VISE::_POOL_FIND_NEAREST", vise::pools::find_nearest_hash},
    {"VISE::_POOL_COUNT_IN_RADIUS", vise::pools::count_in_radius_hash},
    // vise::weather (12)
    {"VISE::_WEATHER_TYPE_COUNT", vise::weather::type_count_hash},
    {"VISE::_WEATHER_TYPE_AT", vise::weather::type_at_hash},
    {"VISE::_WEATHER_GET_SNOW_OVERRIDE", vise::weather::get_snow_override_hash},
    {"VISE::_WEATHER_SET_SNOW_OVERRIDE", vise::weather::set_snow_override_hash},
    {"VISE::_WEATHER_CLEAR_SNOW_OVERRIDE", vise::weather::clear_snow_override_hash},
    {"VISE::_WEATHER_GET_WETNESS", vise::weather::get_wetness_hash},
    {"VISE::_WEATHER_SET_WETNESS_OVERRIDE", vise::weather::set_wetness_override_hash},
    {"VISE::_WEATHER_CLEAR_WETNESS_OVERRIDE", vise::weather::clear_wetness_override_hash},
    {"VISE::_WIND_SET_DIRECTION_OVERRIDE", vise::weather::wind_set_dir_override_hash},
    {"VISE::_WIND_CLEAR_DIRECTION_OVERRIDE", vise::weather::wind_clear_dir_override_hash},
    {"VISE::_CLOCK_GET_MS_PER_MINUTE", vise::weather::clock_get_ms_per_min_hash},
    {"VISE::_CLOCK_SET_MS_PER_MINUTE", vise::weather::clock_set_ms_per_min_hash},
    // vise::law (6)
    {"VISE::_LAW_GET_PED_STATE", vise::law::get_ped_state_hash},
    {"VISE::_LAW_GET_PED_FLAGS", vise::law::get_ped_flags_hash},
    {"VISE::_LAW_SET_PED_FLAG", vise::law::set_ped_flag_hash},
    {"VISE::_LAW_GET_MAX_WANTED", vise::law::get_max_wanted_hash},
    {"VISE::_LAW_GET_THREAT_STATE", vise::law::get_threat_state_hash},
    {"VISE::_LAW_GET_PED_INCIDENT_ID", vise::law::get_ped_incident_id_hash},
    // vise::doors (6)
    {"VISE::_DOOR_GET_COUNT", vise::doors::get_count_hash},
    {"VISE::_DOOR_SNAPSHOT", vise::doors::snapshot_hash},
    {"VISE::_DOOR_SNAPSHOT_AT", vise::doors::snapshot_at_hash},
    {"VISE::_DOOR_GET_INFO", vise::doors::get_info_hash},
    {"VISE::_DOOR_GET_POS", vise::doors::get_pos_hash},
    {"VISE::_DOOR_FIND_NEAREST", vise::doors::find_nearest_hash},
}};

struct MockState {
    std::unordered_set<uint64_t> invoked;
    bool part_param_found = true;
    int total_calls = 0;

    void mark(uint64_t hash)
    {
        invoked.insert(hash);
        ++total_calls;
    }
};

MockState* g_mock = nullptr;

bool approx_eq(float a, float b, float eps = 1e-5f) noexcept
{
    return std::fabs(a - b) <= eps;
}

vise::Vec3 unpack_vec3(const vise::core::NativeCallContext& ctx, uint32_t first_slot) noexcept
{
    const uint64_t lo = ctx.arg_u64(first_slot);
    const uint64_t hi = ctx.arg_u64(first_slot + 1u);
    return {
        std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu)),
        std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u)),
        std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu)),
    };
}

// Generic mock handler template keyed by native hash.
template <uint64_t Hash>
vise_status_t mock_dispatch(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto* mock = static_cast<MockState*>(user);
    mock->mark(Hash);

    if constexpr (Hash == vise::subtitle::show_native_hash) {
        CHECK(ctx.arg_count == 2u);
        const auto* text = static_cast<const char*>(ctx.arg_ptr(0));
        CHECK(text != nullptr && std::strcmp(text, "Hello Vice") == 0);
        CHECK(ctx.arg_i32(1) == 3500);
        ctx.set_return_u64(42u);
    } else if constexpr (Hash == vise::subtitle::clear_native_hash) {
        CHECK(ctx.arg_count == 1u);
        CHECK(ctx.arg_u64(0) == 42u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::wardrobe::item_count_hash) {
        CHECK(ctx.arg_count == 1u || ctx.arg_count == 2u);
        ctx.set_return_u64(ctx.arg_count == 1u ? 12u : 19u);
    } else if constexpr (Hash == vise::wardrobe::get_item_hash) {
        CHECK(ctx.arg_count == 2u || ctx.arg_count == 3u);
        ctx.set_return_u64(ctx.arg_count == 2u ? 0x11112222u : 0x33334444u);
    } else if constexpr (Hash == vise::wardrobe::has_item_hash) {
        CHECK(ctx.arg_count == 2u || ctx.arg_count == 3u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::wardrobe::add_item_hash) {
        CHECK(ctx.arg_count == 3u || ctx.arg_count == 4u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::wardrobe::grant_hash) {
        CHECK(ctx.arg_count == 3u);
        CHECK(ctx.arg_u64(0) == 0xAA01u && ctx.arg_u64(1) == 0xBB02u && ctx.arg_u64(2) == 1u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::wardrobe::grant_v_hash) {
        CHECK(ctx.arg_count == 4u);
        CHECK(ctx.arg_u64(0) == 0xAA01u && ctx.arg_u64(1) == 0xBB02u && ctx.arg_u64(2) == 1u &&
              ctx.arg_u64(3) == 0xCC03u);
        ctx.set_return_i32(2);
    } else if constexpr (Hash == vise::wardrobe::slot_of_hash) {
        CHECK(ctx.arg_count == 1u);
        CHECK(ctx.arg_u64(0) == 0xAA01u);
        ctx.set_return_u64(0x99887766u);
    } else if constexpr (Hash == vise::spawn::create_ped_hash ||
                         Hash == vise::spawn::create_vehicle_hash) {
        CHECK(ctx.arg_count == 4u);
        CHECK(ctx.arg_u64(0) == 0x123456789ABCDEF0ull);
        const auto pos = unpack_vec3(ctx, 1u);
        CHECK(approx_eq(pos.x, 10.5f) && approx_eq(pos.y, -20.25f) && approx_eq(pos.z, 3.0f));
        CHECK(approx_eq(ctx.arg_f32(3), 1.5f));
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::spawn::create_object_hash) {
        CHECK(ctx.arg_count == 4u);
        CHECK(ctx.arg_u64(0) == 0xCAFEBABE12345678ull);
        CHECK(ctx.arg_u64(3) == 0u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::spawn::create_ped_tracked_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(101u);
    } else if constexpr (Hash == vise::spawn::create_vehicle_tracked_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(102u);
    } else if constexpr (Hash == vise::spawn::create_object_tracked_hash) {
        CHECK(ctx.arg_count == 4u);
        CHECK(ctx.arg_u64(3) == 1u);
        ctx.set_return_u64(103u);
    } else if constexpr (Hash == vise::spawn::create_result_hash) {
        CHECK(ctx.arg_count == 1u);
        CHECK(ctx.arg_u64(0) == 101u);
        ctx.set_return_i32(static_cast<int32_t>(vise::spawn::TrackedState::ready), 0u);
        ctx.set_return_u64(0xDEADBEEFCAFE0001ull, 1u);
        ctx.set_return_u64(0x0000000000000002ull, 2u);
    } else if constexpr (Hash == vise::spawn::create_release_hash) {
        CHECK(ctx.arg_count == 1u);
        CHECK(ctx.arg_u64(0) == 101u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::spawn::give_item_to_ped_hash) {
        CHECK(ctx.arg_count == 5u);
        CHECK(ctx.arg_u64(0) == 0x11u && ctx.arg_u64(1) == 0x22u);
        CHECK(ctx.arg_u64(2) == 0x5555u && ctx.arg_i32(3) == 1 && ctx.arg_i32(4) == 3);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::spawn::set_entity_can_break_hash) {
        CHECK(ctx.arg_count == 3u);
        CHECK(ctx.arg_u64(0) == 0x11u && ctx.arg_u64(1) == 0x22u && ctx.arg_u64(2) == 0u);
        ctx.set_return_i32(4);
    } else if constexpr (Hash == vise::vehicle::get_part_param_f32_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 0u);
        ctx.set_return_f32(mock->part_param_found ? 2.75f : 0.0f, 1u);
    } else if constexpr (Hash == vise::vehicle::set_part_param_f32_hash) {
        CHECK(ctx.arg_count == 5u && approx_eq(ctx.arg_f32(4), 3.5f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_part_param_i32_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 0u);
        ctx.set_return_i32(mock->part_param_found ? -7 : 0, 1u);
    } else if constexpr (Hash == vise::vehicle::set_part_param_i32_hash) {
        CHECK(ctx.arg_count == 5u && ctx.arg_i32(4) == 99);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_part_param_bool_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 0u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 1u);
    } else if constexpr (Hash == vise::vehicle::set_part_param_bool_hash) {
        CHECK(ctx.arg_count == 5u && ctx.arg_u64(4) == 1u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::reset_part_param_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_part_count_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(6);
    } else if constexpr (Hash == vise::vehicle::get_part_id_at_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_i32(2) == 2);
        ctx.set_return_u64(0xABCD1234u);
    } else if constexpr (Hash == vise::vehicle::get_param_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(14);
    } else if constexpr (Hash == vise::vehicle::get_param_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 3);
        ctx.set_return_u64(0x77778888u, 0u);
        ctx.set_return_i32(static_cast<int32_t>(vise::vehicle::PartParamTag::f32), 1u);
    } else if constexpr (Hash == vise::ui::show_hint_hash) {
        CHECK(ctx.arg_count == 7u);
        const auto* title = static_cast<const char*>(ctx.arg_ptr(0));
        const auto* body = static_cast<const char*>(ctx.arg_ptr(1));
        CHECK(title != nullptr && body != nullptr && std::strcmp(body, "Hint body") == 0);
        CHECK(approx_eq(ctx.arg_f32(2), 5.0f));
        ctx.set_return_i32(77);
    } else if constexpr (Hash == vise::ui::set_interaction_prompt_text_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_i32(0) == 9);
        const auto* text = static_cast<const char*>(ctx.arg_ptr(1));
        CHECK(text != nullptr && std::strcmp(text, "Open Door") == 0);
    } else if constexpr (Hash == vise::ui::show_objective_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_i32(1) == 5000);
        const auto* text = static_cast<const char*>(ctx.arg_ptr(0));
        CHECK(text != nullptr && std::strcmp(text, "Go to beach") == 0);
        ctx.set_return_u64(88u);
    } else if constexpr (Hash == vise::ui::clear_objective_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 88u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::ui::add_text_message_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x1234u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::text::set_label_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x5678u);
        CHECK(std::strcmp(static_cast<const char*>(ctx.arg_ptr(1)), "Custom") == 0);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::text::clear_label_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x5678u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::text::get_label_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_u64(0) == 0x5678u);
        auto* out = static_cast<char*>(ctx.arg_ptr(1));
        const int32_t cap = ctx.arg_i32(2);
        CHECK(out != nullptr && cap >= 6);
        std::memcpy(out, "Hello", 6u);
        ctx.set_return_u64(5u);
    } else if constexpr (Hash == vise::text::set_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x9999u);
        CHECK(std::strcmp(static_cast<const char*>(ctx.arg_ptr(1)), "Menu Title") == 0);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::timecycle::set_var_override_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x1010u && approx_eq(ctx.arg_f32(1), 0.75f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::timecycle::clear_var_override_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x1010u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::timecycle::get_var_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x1010u);
        ctx.set_return_f32(0.25f);
    } else if constexpr (Hash == vise::gps::start_route_hash) {
        CHECK(ctx.arg_count == 7u && ctx.arg_i32(0) == 1 && ctx.arg_u64(1) == 0x0490DEB3u &&
              ctx.arg_u64(2) == 9u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::gps::start_route_to_blip_hash) {
        CHECK(ctx.arg_count == 4u && ctx.arg_i32(0) == 1 && ctx.arg_i32(3) == 55);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::economy::add_cash_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == vise::economy::pathset_wallet &&
              ctx.arg_i64(1) == 5000);
        ctx.set_return_i64(15000);
    } else if constexpr (Hash == vise::economy::get_bank_balance_hash ||
                         Hash == vise::economy::lx_bank_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_i64(250000);
    } else if constexpr (Hash == vise::economy::bank_credit_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i64(0) == 1000);
        ctx.set_return_i64(1000);
    } else if constexpr (Hash == vise::economy::bank_room_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i64(500000);
    } else if constexpr (Hash == vise::economy::bank_debit_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i64(0) == 250);
        ctx.set_return_i64(250);
    } else if constexpr (Hash == vise::story::flow_run_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x5C26B547u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::story::flow_status_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(0x5C26B547u, 0u);
        ctx.set_return_i32(static_cast<int32_t>(vise::story::FlowStatus::running), 1u);
    } else if constexpr (Hash == vise::story::flow_is_running_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::story::flow_active_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(2u);
    } else if constexpr (Hash == vise::story::flow_active_node_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_u64(ctx.arg_u64(0) == 0u ? 0x5C26B547u : 0x92396B93u);
    } else if constexpr (Hash == vise::story::flow_refresh_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::story::flow_pass_node_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x5C26B547u && ctx.arg_i32(1) == 2);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::story::mission_active_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(0);
    } else if constexpr (Hash == vise::story::save_write_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(7u);
    } else if constexpr (Hash == vise::items::info_find_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x4444u);
        ctx.set_return_u64(0x140001234ull);
    } else if constexpr (Hash == vise::items::info_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(321u);
    } else if constexpr (Hash == vise::items::info_hash_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 5u);
        ctx.set_return_u64(0x55667788u);
    } else if constexpr (Hash == vise::items::info_add_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::info_preload_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::own_kit_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::set_add_like_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(3);
    } else if constexpr (Hash == vise::items::set_add_section_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_i32(2);
    } else if constexpr (Hash == vise::items::set_name_hash) {
        CHECK(ctx.arg_count == 2u &&
              std::strcmp(static_cast<const char*>(ctx.arg_ptr(1)), "Cool Shirt") == 0);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::set_add_to_node_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(4);
    } else if constexpr (Hash == vise::items::cost_set_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_u64(1) == 250u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::cost_clear_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::items::load_outfit_collection_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 12);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::items::request_model_outfit_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(0xAAAABBBBCCCCDDDDull, 0u);
        ctx.set_return_u64(0x0000000011223344ull, 1u);
    } else if constexpr (Hash == vise::items::get_outfit_collection_item_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(0x00000002DEADBEEFull);
    } else if constexpr (Hash == vise::store::item_add_hash) {
        CHECK(ctx.arg_count == 3u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::store::item_info_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_i32(15);
    } else if constexpr (Hash == vise::store::open_section_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(1) == 60u);
        ctx.set_return_i32(5);
    } else if constexpr (Hash == vise::store::kit_loaded_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::store::item_show_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(1) == 1u);
        ctx.set_return_i32(1);
    } else if constexpr (Hash == vise::store::racks_watch_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(8);
    } else if constexpr (Hash == vise::store::counter_open_hash) {
        CHECK(ctx.arg_count == 4u || ctx.arg_count == 5u);
        CHECK(approx_eq(ctx.arg_f32(0), 1.0f) && approx_eq(ctx.arg_f32(1), 2.0f) &&
              approx_eq(ctx.arg_f32(2), 3.0f) && approx_eq(ctx.arg_f32(3), 10.0f));
        ctx.set_return_i32(ctx.arg_count == 5u ? 2 : 1);
    } else if constexpr (Hash == vise::phone::notify_hash) {
        CHECK(ctx.arg_count == 5u || ctx.arg_count == 7u);
        CHECK(std::strcmp(static_cast<const char*>(ctx.arg_ptr(3)), "Ping") == 0);
        ctx.set_return_u64(ctx.arg_count == 7u ? 202u : 201u);
    } else if constexpr (Hash == vise::phone::play_sound_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == vise::phone::sound_notification);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::phone::incoming_call_hash) {
        CHECK(ctx.arg_count == 4u);
        CHECK(std::strcmp(static_cast<const char*>(ctx.arg_ptr(1)), "Jason") == 0);
        ctx.set_return_u64(301u);
    } else if constexpr (Hash == vise::phone::call_state_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == vise::phone::call_action_answer);
        ctx.set_return_u64(vise::phone::call_active, 0u);
        ctx.set_return_u64(301u, 1u);
        ctx.set_return_u64(0x42u, 2u);
    } else if constexpr (Hash == vise::phone::end_call_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == vise::phone::end_hangup);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::phone::sms_send_hash) {
        CHECK(ctx.arg_count == 4u);
        ctx.set_return_u64(401u);
    } else if constexpr (Hash == vise::phone::sms_set_replies_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(2);
    } else if constexpr (Hash == vise::phone::sms_poll_reply_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(1, 0u);
        ctx.set_return_u64(3u, 1u);
    } else if constexpr (Hash == vise::phone::sms_clear_thread_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::social::register_profile_hash) {
        CHECK(ctx.arg_count == 9u);
        ctx.set_return_u64(501u);
    } else if constexpr (Hash == vise::social::add_post_hash) {
        CHECK(ctx.arg_count == 8u);
        ctx.set_return_u64(502u);
    } else if constexpr (Hash == vise::social::add_comment_hash) {
        CHECK(ctx.arg_count == 6u);
        ctx.set_return_u64(503u);
    } else if constexpr (Hash == vise::social::set_like_hash) {
        CHECK(ctx.arg_count == 3u);
        ctx.set_return_i32(42);
    } else if constexpr (Hash == vise::social::poll_event_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(static_cast<uint64_t>(vise::social::EventKind::post_liked), 0u);
        ctx.set_return_u64(502u, 1u);
        ctx.set_return_u64(1u, 2u);
    } else if constexpr (Hash == vise::social::clear_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::social::snapshot_hash) {
        CHECK(ctx.arg_count == 2u);
        auto* out = static_cast<char*>(ctx.arg_ptr(0));
        const int32_t cap = ctx.arg_i32(1);
        constexpr char kJson[] = "{\"posts\":[]}";
        constexpr int32_t kNeed = static_cast<int32_t>(sizeof(kJson));
        if (out != nullptr && cap >= kNeed)
            std::memcpy(out, kJson, sizeof(kJson));
        ctx.set_return_i32(kNeed);
    } else if constexpr (Hash == vise::social::remove_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::social::set_image_hash) {
        CHECK(ctx.arg_count == 6u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::social::set_interact_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::runtime::game_image_base_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(0x140000000ull);
    } else if constexpr (Hash == vise::runtime::game_memory_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(4096);
    } else if constexpr (Hash == vise::pose::set_rotation_hash ||
                         Hash == vise::pose::set_offset_hash ||
                         Hash == vise::pose::set_scale_hash) {
        CHECK(ctx.arg_count == 7u && ctx.arg_i32(2) == 12);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::pose::clear_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_i32(2) == 12);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::pose::clear_all_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::pose::override_count_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(3);
    } else if constexpr (Hash == vise::pose::bone_count_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(128);
    } else if constexpr (Hash == vise::weapon::info_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(64);
    } else if constexpr (Hash == vise::weapon::info_hash_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 2);
        ctx.set_return_u64(0x1B06D571u);
    } else if constexpr (Hash == vise::weapon::info_get_u32_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x1B06D571u);
        ctx.set_return_u64(1u, 0u);
        ctx.set_return_u64(2u, 1u);
    } else if constexpr (Hash == vise::weapon::info_set_u32_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_u64(0) == 0x1B06D571u && ctx.arg_u64(2) == 3u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weapon::info_reset_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0x1B06D571u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weapon::info_reset_all_hash) {
        CHECK(ctx.arg_count == 1u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_handling_f32_hash) {
        CHECK(ctx.arg_count == 3u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 0u);
        ctx.set_return_f32(9.8f, 1u);
    } else if constexpr (Hash == vise::vehicle::set_handling_f32_hash) {
        CHECK(ctx.arg_count == 4u && approx_eq(ctx.arg_f32(3), 12.5f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::reset_handling_field_hash) {
        CHECK(ctx.arg_count == 3u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::reset_handling_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_handling_field_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(18);
    } else if constexpr (Hash == vise::vehicle::get_handling_field_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 0);
        ctx.set_return_u64(0x11223344u);
    } else if constexpr (Hash == vise::vehicle::get_handling_field_name_at_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_i32(0) == 0);
        auto* out = static_cast<char*>(ctx.arg_ptr(1));
        CHECK(out != nullptr && ctx.arg_i32(2) >= 9);
        std::memcpy(out, "fGravity", 9u);
        ctx.set_return_i32(8);
    } else if constexpr (Hash == vise::vehicle::get_mod_kit_hash_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(0xAABBCCDDu);
    } else if constexpr (Hash == vise::vehicle::get_mod_kit_group_count_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0xAABBCCDDu);
        ctx.set_return_i32(5);
    } else if constexpr (Hash == vise::vehicle::get_mod_kit_item_count_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_u64(0) == 0xAABBCCDDu && ctx.arg_i32(1) == 1);
        ctx.set_return_i32(7);
    } else if constexpr (Hash == vise::vehicle::get_mod_kit_item_hash_hash) {
        CHECK(ctx.arg_count == 3u && ctx.arg_u64(0) == 0xAABBCCDDu && ctx.arg_i32(1) == 1 &&
              ctx.arg_i32(2) == 2);
        ctx.set_return_u64(0x55667788u);
    } else if constexpr (Hash == vise::vehicle::set_plate_text_hash) {
        CHECK(ctx.arg_count == 3u);
        const auto* txt = static_cast<const char*>(ctx.arg_ptr(2));
        CHECK(txt != nullptr && std::strcmp(txt, "VISE6") == 0);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::vehicle::get_plate_text_hash) {
        CHECK(ctx.arg_count == 4u);
        auto* out = static_cast<char*>(ctx.arg_ptr(2));
        CHECK(out != nullptr && ctx.arg_i32(3) >= 6);
        std::memcpy(out, "VISE6", 6u);
        ctx.set_return_i32(5);
    } else if constexpr (Hash == vise::vehicle::get_paint_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(42);
    } else if constexpr (Hash == vise::vehicle::get_paint_info_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 3);
        ctx.set_return_u64(0x10203040u, 0u);
        ctx.set_return_u64(0xFFCC2244u, 1u);
    } else if constexpr (Hash == vise::vehicle::get_paint_rgb_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x10203040u);
        ctx.set_return_u64(mock->part_param_found ? 1u : 0u, 0u);
        ctx.set_return_u64(mock->part_param_found ? 0xFFCC2244u : 0u, 1u);
    } else if constexpr (Hash == vise::vehicle::get_preset_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(19);
    } else if constexpr (Hash == vise::vehicle::get_preset_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 4);
        ctx.set_return_u64(0x50607080u);
    } else if constexpr (Hash == vise::vehicle::get_light_group_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(16);
    } else if constexpr (Hash == vise::vehicle::get_light_group_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 2);
        ctx.set_return_u64(0x90A0B0C0u);
    } else if constexpr (Hash == vise::pools::get_capacity_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 0);
        ctx.set_return_i32(512);
    } else if constexpr (Hash == vise::pools::get_count_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 1);
        ctx.set_return_i32(27);
    } else if constexpr (Hash == vise::pools::snapshot_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 2);
        ctx.set_return_i32(14);
    } else if constexpr (Hash == vise::pools::snapshot_at_hash) {
        CHECK(ctx.arg_count == 2u && ctx.arg_i32(0) == 2 && ctx.arg_i32(1) == 3);
        ctx.set_return_u64(0xFACEB00C00000001ull, 0u);
        ctx.set_return_u64(0x0000000000000007ull, 1u);
    } else if constexpr (Hash == vise::pools::find_nearest_hash) {
        CHECK(ctx.arg_count == 7u && ctx.arg_i32(0) == 0 && approx_eq(ctx.arg_f32(4), 50.0f));
        ctx.set_return_u64(0xFACEB00C00000002ull, 0u);
        ctx.set_return_u64(0x0000000000000008ull, 1u);
    } else if constexpr (Hash == vise::pools::count_in_radius_hash) {
        CHECK(ctx.arg_count == 5u && ctx.arg_i32(0) == 1 && approx_eq(ctx.arg_f32(4), 25.0f));
        ctx.set_return_i32(4);
    } else if constexpr (Hash == vise::weather::type_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(14);
    } else if constexpr (Hash == vise::weather::type_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 0);
        ctx.set_return_u64(0xB677829Fu);
    } else if constexpr (Hash == vise::weather::get_snow_override_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_f32(0.4f);
    } else if constexpr (Hash == vise::weather::set_snow_override_hash) {
        CHECK(ctx.arg_count == 1u && approx_eq(ctx.arg_f32(0), 0.75f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::clear_snow_override_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::get_wetness_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_f32(0.6f);
    } else if constexpr (Hash == vise::weather::set_wetness_override_hash) {
        CHECK(ctx.arg_count == 1u && approx_eq(ctx.arg_f32(0), 0.9f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::clear_wetness_override_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::wind_set_dir_override_hash) {
        CHECK(ctx.arg_count == 3u && approx_eq(ctx.arg_f32(0), 1.0f));
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::wind_clear_dir_override_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::weather::clock_get_ms_per_min_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(5000);
    } else if constexpr (Hash == vise::weather::clock_set_ms_per_min_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 2000);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::law::get_ped_state_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u, 0u);
        ctx.set_return_i32(3, 1u);
        ctx.set_return_i32(450, 2u);
        ctx.set_return_i32(5, 3u);
    } else if constexpr (Hash == vise::law::get_ped_flags_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_u64(1u, 0u);
        ctx.set_return_u64(0x00000010u, 1u);
    } else if constexpr (Hash == vise::law::set_ped_flag_hash) {
        CHECK(ctx.arg_count == 4u && ctx.arg_i32(2) == 4 && ctx.arg_u64(3) == 1u);
        ctx.set_return_u64(1u);
    } else if constexpr (Hash == vise::law::get_max_wanted_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(6);
    } else if constexpr (Hash == vise::law::get_threat_state_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(2);
    } else if constexpr (Hash == vise::law::get_ped_incident_id_hash) {
        CHECK(ctx.arg_count == 2u);
        ctx.set_return_i32(9001);
    } else if constexpr (Hash == vise::doors::get_count_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(1250);
    } else if constexpr (Hash == vise::doors::snapshot_hash) {
        CHECK(ctx.arg_count == 0u);
        ctx.set_return_i32(25);
    } else if constexpr (Hash == vise::doors::snapshot_at_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_i32(0) == 0);
        ctx.set_return_u64(0x01A24DFED7FA000Bull);
    } else if constexpr (Hash == vise::doors::get_info_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x01A24DFED7FA000Bull);
        ctx.set_return_u64(1u, 0u);
        ctx.set_return_u64(0x010010C3u, 1u);
        ctx.set_return_f32(0.5f, 2u);
        ctx.set_return_f32(1.0f, 3u);
    } else if constexpr (Hash == vise::doors::get_pos_hash) {
        CHECK(ctx.arg_count == 1u && ctx.arg_u64(0) == 0x01A24DFED7FA000Bull);
        ctx.set_return_u64(1u, 0u);
        const uint64_t xy = static_cast<uint64_t>(std::bit_cast<uint32_t>(1.5f)) |
                            (static_cast<uint64_t>(std::bit_cast<uint32_t>(2.5f)) << 32u);
        ctx.set_return_u64(xy, 1u);
        ctx.set_return_u64(static_cast<uint64_t>(std::bit_cast<uint32_t>(3.5f)), 2u);
    } else if constexpr (Hash == vise::doors::find_nearest_hash) {
        CHECK(ctx.arg_count == 4u && approx_eq(ctx.arg_f32(3), 50.0f));
        ctx.set_return_u64(0x01A24DFED7FA000Bull);
    }

    return VISE_OK;
}

void register_one_mock(vise::core::NativeRegistry& registry, MockState& state,
                       const BuiltinSpec& spec, vise::core::NativeHandler handler)
{
    CHECK(registry.register_native(spec.hash, handler, &state, spec.name) == VISE_OK);
}

template <std::size_t... Is>
void register_all_mocks_impl(vise::core::NativeRegistry& registry, MockState& state,
                             std::index_sequence<Is...>)
{
    (register_one_mock(registry, state, kAllBuiltins[Is], &mock_dispatch<kAllBuiltins[Is].hash>),
     ...);
}

void register_all_mocks(vise::core::NativeRegistry& registry, MockState& state)
{
    register_all_mocks_impl(registry, state, std::make_index_sequence<kAllBuiltins.size()>{});
}

void run_wrapper_checks(vise::Host host)
{
    // Verify resolve_native_name works for all 102 built-in names.
    for (const auto& spec : kAllBuiltins) {
        uint64_t resolved = 0u;
        CHECK(host.resolve_native_name(spec.name, &resolved) == VISE_OK);
        CHECK(resolved == spec.hash);
    }

    const vise::NativeHandle ped{0x11u, 0x22u};
    const vise::NativeHandle veh{0x33u, 0x44u};
    const vise::Vec3 pos{10.5f, -20.25f, 3.0f};

    // 1. vise::subtitle (2)
    CHECK(vise::subtitle::show(host, nullptr, 1000) == std::nullopt);
    CHECK(vise::subtitle::show(host, "Hello Vice", 3500) == 42u);
    CHECK(vise::subtitle::clear(host, 42u) == true);

    // 2. vise::wardrobe (7)
    CHECK(vise::wardrobe::item_count(host, 0u) == 12u);
    CHECK(vise::wardrobe::item_count(host, ped) == 19u);
    CHECK(vise::wardrobe::get_item(host, 0u, 0u) == 0x11112222u);
    CHECK(vise::wardrobe::get_item(host, ped, 1u) == 0x33334444u);
    CHECK(vise::wardrobe::has_item(host, 0u, 0xAA01u) == true);
    CHECK(vise::wardrobe::has_item(host, ped, 0xAA01u) == true);
    CHECK(vise::wardrobe::add_item(host, 0u, 0xAA01u, 0u) == true);
    CHECK(vise::wardrobe::add_item(host, ped, 0xAA01u, 0xBB02u) == true);
    CHECK(vise::wardrobe::grant(host, 0xAA01u, 0xBB02u, 1u) == 1);
    CHECK(vise::wardrobe::grant_v(host, 0xAA01u, 0xBB02u, 1u, 0xCC03u) == 2);
    CHECK(vise::wardrobe::slot_of(host, 0xAA01u) == 0x99887766u);

    // 3. vise::spawn (10)
    CHECK(vise::spawn::create_ped(host, 0x123456789ABCDEF0ull, pos, 1.5f) == 1);
    CHECK(vise::spawn::create_vehicle(host, 0x123456789ABCDEF0ull, pos, 1.5f) == 1);
    CHECK(vise::spawn::create_object(host, 0xCAFEBABE12345678ull, pos, false) == 1);
    CHECK(vise::spawn::create_ped_tracked(host, 0x123456789ABCDEF0ull, pos, 1.5f) == 101u);
    CHECK(vise::spawn::create_vehicle_tracked(host, 0x123456789ABCDEF0ull, pos, 1.5f) == 102u);
    CHECK(vise::spawn::create_object_tracked(host, 0xCAFEBABE12345678ull, pos, true) == 103u);
    {
        const auto res = vise::spawn::create_result(host, 101u);
        CHECK(res.has_value());
        CHECK(res->ready());
        CHECK(res->status() == vise::spawn::TrackedState::ready);
        CHECK(res->entity.lo == 0xDEADBEEFCAFE0001ull && res->entity.hi == 0x2ull);
    }
    CHECK(vise::spawn::create_release(host, 101u) == true);
    CHECK(vise::spawn::give_item_to_ped(host, ped, 0x5555u, 1, vise::spawn::ItemGiveFit::store) ==
          true);
    CHECK(vise::spawn::set_entity_can_break(host, ped, false) == 4);

    // 4. vise::vehicle (11)
    g_mock->part_param_found = true;
    {
        const auto v = vise::vehicle::get_part_param_f32(host, veh, 1u, 2u);
        CHECK(v.has_value() && approx_eq(*v, 2.75f));
    }
    CHECK(vise::vehicle::set_part_param_f32(host, veh, 1u, 2u, 3.5f) == true);
    CHECK(vise::vehicle::get_part_param_i32(host, veh, 1u, 2u) == -7);
    CHECK(vise::vehicle::set_part_param_i32(host, veh, 1u, 2u, 99) == true);
    CHECK(vise::vehicle::get_part_param_bool(host, veh, 1u, 2u) == true);
    CHECK(vise::vehicle::set_part_param_bool(host, veh, 1u, 2u, true) == true);
    g_mock->part_param_found = false;
    CHECK(vise::vehicle::get_part_param_f32(host, veh, 1u, 2u) == std::nullopt);
    CHECK(vise::vehicle::get_part_param_i32(host, veh, 1u, 2u) == std::nullopt);
    CHECK(vise::vehicle::get_part_param_bool(host, veh, 1u, 2u) == std::nullopt);
    CHECK(vise::vehicle::reset_part_param(host, veh, 1u, 2u) == true);
    CHECK(vise::vehicle::get_part_count(host, veh) == 6);
    CHECK(vise::vehicle::get_part_id_at(host, veh, 2) == 0xABCD1234u);
    CHECK(vise::vehicle::get_param_count(host) == 14);
    {
        const auto info = vise::vehicle::get_param_at(host, 3);
        CHECK(info.has_value() && info->param_hash == 0x77778888u &&
              info->tag == vise::vehicle::PartParamTag::f32);
    }
    g_mock->part_param_found = true;
    {
        const auto v = vise::vehicle::get_handling_f32(host, veh, 0x11223344u);
        CHECK(v.has_value() && approx_eq(*v, 9.8f));
    }
    g_mock->part_param_found = false;
    CHECK(vise::vehicle::get_handling_f32(host, veh, 0x11223344u) == std::nullopt);
    CHECK(vise::vehicle::set_handling_f32(host, veh, 0x11223344u, 12.5f) == true);
    CHECK(vise::vehicle::reset_handling_field(host, veh, 0x11223344u) == true);
    CHECK(vise::vehicle::reset_handling(host, veh) == true);
    CHECK(vise::vehicle::get_handling_field_count(host) == 18);
    CHECK(vise::vehicle::get_handling_field_at(host, 0) == 0x11223344u);
    {
        char name_buf[32]{};
        CHECK(vise::vehicle::get_handling_field_name_at(host, 0, nullptr, 32) == std::nullopt);
        CHECK(vise::vehicle::get_handling_field_name_at(host, 0, name_buf, 0) == std::nullopt);
        CHECK(vise::vehicle::get_handling_field_name_at(host, 0, name_buf, 32) == 8);
        CHECK(std::strcmp(name_buf, "fGravity") == 0);
    }
    CHECK(vise::vehicle::get_mod_kit_hash(host, veh) == 0xAABBCCDDu);
    CHECK(vise::vehicle::get_mod_kit_group_count(host, 0xAABBCCDDu) == 5);
    CHECK(vise::vehicle::get_mod_kit_item_count(host, 0xAABBCCDDu, 1) == 7);
    CHECK(vise::vehicle::get_mod_kit_item_hash(host, 0xAABBCCDDu, 1, 2) == 0x55667788u);
    CHECK(vise::vehicle::set_plate_text(host, veh, nullptr) == std::nullopt);
    CHECK(vise::vehicle::set_plate_text(host, veh, "VISE6") == true);
    {
        char plate_buf[16]{};
        CHECK(vise::vehicle::get_plate_text(host, veh, nullptr, 16) == std::nullopt);
        CHECK(vise::vehicle::get_plate_text(host, veh, plate_buf, 0) == std::nullopt);
        CHECK(vise::vehicle::get_plate_text(host, veh, plate_buf, 16) == 5);
        CHECK(std::strcmp(plate_buf, "VISE6") == 0);
    }
    CHECK(vise::vehicle::get_paint_count(host) == 42);
    {
        const auto paint = vise::vehicle::get_paint_info_at(host, 3);
        CHECK(paint.has_value() && paint->hash == 0x10203040u && paint->rgba == 0xFFCC2244u);
    }
    g_mock->part_param_found = true;
    CHECK(vise::vehicle::get_paint_rgb(host, 0x10203040u) == 0xFFCC2244u);
    g_mock->part_param_found = false;
    CHECK(vise::vehicle::get_paint_rgb(host, 0x10203040u) == std::nullopt);
    CHECK(vise::vehicle::get_preset_count(host) == 19);
    CHECK(vise::vehicle::get_preset_at(host, 4) == 0x50607080u);
    CHECK(vise::vehicle::get_light_group_count(host) == 16);
    CHECK(vise::vehicle::get_light_group_at(host, 2) == 0x90A0B0C0u);

    // 5. vise::ui (5)
    CHECK(vise::ui::show_hint(host, nullptr, nullptr) == std::nullopt);
    CHECK(vise::ui::show_hint(host, nullptr, "Hint body", 5.0f) == 77);
    CHECK(!vise::ui::set_interaction_prompt_text(host, 9, nullptr));
    CHECK(vise::ui::set_interaction_prompt_text(host, 9, "Open Door"));
    CHECK(vise::ui::show_objective(host, nullptr, 5000) == std::nullopt);
    CHECK(vise::ui::show_objective(host, "Go to beach", 5000) == 88u);
    CHECK(vise::ui::clear_objective(host, 88u) == true);
    CHECK(vise::ui::add_text_message(host, 0x1234u) == true);

    // 6. vise::text (4)
    CHECK(vise::text::set_label(host, 0x5678u, nullptr) == std::nullopt);
    CHECK(vise::text::set_label(host, 0x5678u, "Custom") == true);
    CHECK(vise::text::clear_label(host, 0x5678u) == true);
    {
        char buf[16]{};
        CHECK(vise::text::get_label(host, 0x5678u, nullptr, 16) == std::nullopt);
        CHECK(vise::text::get_label(host, 0x5678u, buf, 0) == std::nullopt);
        CHECK(vise::text::get_label(host, 0x5678u, buf, 16) == 5);
        CHECK(std::strcmp(buf, "Hello") == 0);
    }
    CHECK(vise::text::set(host, 0x9999u, nullptr) == std::nullopt);
    CHECK(vise::text::set(host, 0x9999u, "Menu Title") == true);

    // 7. vise::timecycle (3)
    CHECK(vise::timecycle::set_var_override(host, 0x1010u, 0.75f) == true);
    CHECK(vise::timecycle::clear_var_override(host, 0x1010u) == true);
    {
        const auto v = vise::timecycle::get_var(host, 0x1010u);
        CHECK(v.has_value() && approx_eq(*v, 0.25f));
    }

    // 8. vise::gps (2)
    CHECK(vise::gps::start_route(host, 1, 0x0490DEB3u, 9u, pos, ped) == true);
    CHECK(vise::gps::start_route_to_blip(host, 1, 0x0490DEB3u, 9u, 55) == true);

    // 9. vise::economy (6)
    CHECK(vise::economy::add_cash(host, vise::economy::pathset_wallet, 5000) == 15000);
    CHECK(vise::economy::get_bank_balance(host, true) == 250000);
    CHECK(vise::economy::lx_bank(host, false) == 250000);
    CHECK(vise::economy::bank_credit(host, 1000) == 1000);
    CHECK(vise::economy::bank_room(host) == 500000);
    CHECK(vise::economy::bank_debit(host, 250) == 250);

    // 10. vise::story (9)
    CHECK(vise::story::run_flow(host, 0x5C26B547u) == true);
    {
        const auto st = vise::story::flow_status(host);
        CHECK(st.has_value() && st->node == 0x5C26B547u &&
              st->status == vise::story::FlowStatus::running);
    }
    CHECK(vise::story::is_flow_running(host) == true);
    CHECK(vise::story::active_node_count(host) == 2u);
    CHECK(vise::story::active_node_at(host, 0u) == 0x5C26B547u);
    CHECK(vise::story::active_node_at(host, 1u) == 0x92396B93u);
    CHECK(vise::story::refresh_flow(host) == true);
    CHECK(vise::story::pass_node(host, 0x5C26B547u, 2) == true);
    CHECK(vise::story::is_mission_active(host) == false);
    CHECK(vise::story::save_write_count(host) == 7u);

    // 11. vise::items (15)
    CHECK(vise::items::info_find(host, 0x4444u) == 0x140001234ull);
    CHECK(vise::items::info_count(host) == 321u);
    CHECK(vise::items::info_hash_at(host, 5u) == 0x55667788u);
    CHECK(vise::items::info_add(host, 0x1001u, 0x2002u) == true);
    CHECK(vise::items::info_preload(host, 0x1001u, 0x2002u) == 1);
    CHECK(vise::items::own_kit(host, 0x1001u) == 1);
    CHECK(vise::items::set_add_like(host, 0x1001u, 0x2002u) == 3);
    CHECK(vise::items::set_add_section(host, 0x1u, 0x2u, 0x3u, 0x1001u) == 2);
    CHECK(vise::items::set_name(host, 0x1001u, nullptr) == std::nullopt);
    CHECK(vise::items::set_name(host, 0x1001u, "Cool Shirt") == 1);
    CHECK(vise::items::set_add_to_node(host, 0x10u, 0x1001u) == 4);
    CHECK(vise::items::cost_set(host, 0x1001u, 250u, 0x2002u) == 1);
    CHECK(vise::items::cost_clear(host, 0x1001u) == 1);
    CHECK(vise::items::load_outfit_collection(host, 12) == true);
    {
        const auto h = vise::items::request_model_outfit(host, 0x1122334455667788ull, 0x9988u);
        CHECK(h.has_value() && h->lo == 0xAAAABBBBCCCCDDDDull && h->hi == 0x11223344ull);
    }
    CHECK(vise::items::get_outfit_collection_item(host, 12, 0) == 0x00000002DEADBEEFull);

    // 12. vise::store (7)
    CHECK(vise::store::item_add(host, 0x1001u, 500u, 0x2002u) == 1);
    CHECK(vise::store::item_info(host, 0x1001u) == 15);
    CHECK(vise::store::open_section(host, 0xAAAAu, 60u) == 5);
    CHECK(vise::store::kit_loaded(host, 0x1001u) == 1);
    CHECK(vise::store::item_show(host, 0x1001u, true) == 1);
    CHECK(vise::store::racks_watch(host) == 8);
    CHECK(vise::store::counter_open(host, {1.0f, 2.0f, 3.0f}, 10.0f) == 1);
    CHECK(vise::store::counter_open(host, {1.0f, 2.0f, 3.0f}, 10.0f, 0xBEEFu) == 2);

    // 13. vise::phone (9)
    CHECK(vise::phone::notify(host, 1u, "Lucia", "Hey", nullptr) == std::nullopt);
    CHECK(vise::phone::notify(host, 1u, nullptr, nullptr, "Ping", vise::phone::notify_sms) == 201u);
    CHECK(vise::phone::notify(host, 1u, "Lucia", "Hey", "Ping", 0u, 0x9999ull, 4000u) == 202u);
    CHECK(vise::phone::play_sound(host, vise::phone::sound_notification) == true);
    CHECK(vise::phone::incoming_call(host, 0x42u, nullptr) == std::nullopt);
    CHECK(vise::phone::incoming_call(host, 0x42u, "Jason", "Incoming") == 301u);
    {
        const auto st = vise::phone::call_state(host, vise::phone::call_action_answer);
        CHECK(st.has_value() && st->phase == vise::phone::call_active && st->call_id == 301u &&
              st->contact == 0x42u);
    }
    CHECK(vise::phone::end_call(host, vise::phone::end_hangup) == true);
    CHECK(vise::phone::sms_send(host, 0x42u, nullptr) == std::nullopt);
    CHECK(vise::phone::sms_send(host, 0x42u, "On my way", vise::phone::sms_outgoing, 0u) == 401u);
    CHECK(vise::phone::sms_set_replies(host, 0x42u, nullptr) == std::nullopt);
    CHECK(vise::phone::sms_set_replies(host, 0x42u, "Yes\nNo") == 2);
    {
        const auto r = vise::phone::sms_poll_reply(host, 0x42u, -1);
        CHECK(r.has_value() && r->reply == 1 && r->unread == 3u);
    }
    CHECK(vise::phone::sms_clear_thread(host, 0x42u) == true);

    // 14. vise::social (10)
    CHECK(vise::social::register_profile(host, nullptr, "Name") == std::nullopt);
    CHECK(vise::social::register_profile(host, "letilav", "Leti", nullptr) == 501u);
    CHECK(vise::social::add_post(host, 501u, 0u, nullptr) == std::nullopt);
    CHECK(vise::social::add_post(host, 501u, 0x1234ull, "Sunset", "Vice Beach") == 502u);
    CHECK(vise::social::add_comment(host, 502u, 501u, nullptr, "Nice") == std::nullopt);
    CHECK(vise::social::add_comment(host, 502u, 501u, "letilav", "Nice") == 503u);
    CHECK(vise::social::set_like(host, vise::social::RecordKind::post, 502u, true) == 42);
    {
        const auto ev = vise::social::poll_event(host);
        CHECK(ev.has_value() && ev->event_kind() == vise::social::EventKind::post_liked &&
              ev->primary_id == 502u && ev->secondary_id == 1u);
    }
    CHECK(vise::social::clear(host) == true);
    {
        CHECK(vise::social::snapshot(host, nullptr, -1) == std::nullopt);
        CHECK(vise::social::snapshot(host, nullptr, 16) == std::nullopt);
        const auto need = vise::social::snapshot(host, nullptr, 0);
        CHECK(need.has_value() && *need == 13);
        char json_buf[32]{};
        const auto written = vise::social::snapshot(host, json_buf, 32);
        CHECK(written.has_value() && *written == 13);
        CHECK(std::strcmp(json_buf, "{\"posts\":[]}") == 0);
    }
    CHECK(vise::social::remove(host, vise::social::RecordKind::post, 502u) == true);
    CHECK(vise::social::set_image(host, 502u, 0x5555ull, 0.0f, 0.0f, 1.0f, 1.0f) == true);
    CHECK(vise::social::set_interact(host, 502u, "action:open") == true);

    // 15. vise::runtime (2)
    CHECK(vise::runtime::game_image_base(host) == 0x140000000ull);
    CHECK(vise::runtime::game_memory(host) == 4096);

    // 16. vise::pose (7)
    CHECK(vise::pose::set_rotation(host, ped, 12, 10.0f, 20.0f, 30.0f, 0.8f) == true);
    CHECK(vise::pose::set_offset(host, ped, 12, 0.1f, 0.2f, 0.3f, 1.0f) == true);
    CHECK(vise::pose::set_scale(host, ped, 12, 1.2f, 1.2f, 1.2f, 1.0f) == true);
    CHECK(vise::pose::clear(host, ped, 12) == true);
    CHECK(vise::pose::clear_all(host, ped) == true);
    CHECK(vise::pose::override_count(host, ped) == 3);
    CHECK(vise::pose::bone_count(host, ped) == 128);

    // 17. vise::weapon (6)
    CHECK(vise::weapon::info_count(host) == 64);
    CHECK(vise::weapon::info_hash_at(host, 2) == 0x1B06D571u);
    CHECK(vise::weapon::info_get_u32(host, 0x1B06D571u, vise::core::weapon_field_carry_class) == 2u);
    CHECK(vise::weapon::info_set_u32(host, 0x1B06D571u, vise::core::weapon_field_carry_class, 3u) ==
          true);
    CHECK(vise::weapon::info_reset(host, 0x1B06D571u, vise::core::weapon_field_carry_class) == true);
    CHECK(vise::weapon::info_reset_all(host, 0u) == true);

    // 18. vise::pools (6)
    CHECK(vise::pools::get_capacity(host, vise::pools::Kind::ped) == 512);
    CHECK(vise::pools::get_count(host, vise::pools::Kind::vehicle) == 27);
    CHECK(vise::pools::snapshot(host, vise::pools::Kind::object) == 14);
    {
        const auto h = vise::pools::snapshot_at(host, vise::pools::Kind::object, 3);
        CHECK(h.has_value() && h->lo == 0xFACEB00C00000001ull && h->hi == 0x7ull);
    }
    {
        const auto h = vise::pools::find_nearest(host, vise::pools::Kind::ped, pos, 50.0f, ped);
        CHECK(h.has_value() && h->lo == 0xFACEB00C00000002ull && h->hi == 0x8ull);
    }
    CHECK(vise::pools::count_in_radius(host, vise::pools::Kind::vehicle, pos, 25.0f) == 4);

    // 19. vise::weather (12)
    CHECK(vise::weather::type_count(host) == 14);
    CHECK(vise::weather::type_at(host, 0) == 0xB677829Fu);
    {
        const auto s = vise::weather::get_snow_override(host);
        CHECK(s.has_value() && approx_eq(*s, 0.4f));
    }
    CHECK(vise::weather::set_snow_override(host, 0.75f) == true);
    CHECK(vise::weather::clear_snow_override(host) == true);
    {
        const auto w = vise::weather::get_wetness(host);
        CHECK(w.has_value() && approx_eq(*w, 0.6f));
    }
    CHECK(vise::weather::set_wetness_override(host, 0.9f) == true);
    CHECK(vise::weather::clear_wetness_override(host) == true);
    CHECK(vise::weather::set_wind_direction_override(host, {1.0f, 0.0f, 0.0f}) == true);
    CHECK(vise::weather::clear_wind_direction_override(host) == true);
    CHECK(vise::weather::clock_get_ms_per_minute(host) == 5000);
    CHECK(vise::weather::clock_set_ms_per_minute(host, 2000) == true);

    // 20. vise::law (6)
    {
        const auto st = vise::law::get_ped_state(host, ped);
        CHECK(st.has_value() && st->wanted_level == 3 && st->wanted_score == 450 &&
              st->num_pursuers == 5);
    }
    CHECK(vise::law::get_ped_flags(host, ped) == 0x00000010u);
    CHECK(vise::law::set_ped_flag(host, ped, 4, true) == true);
    CHECK(vise::law::get_max_wanted(host) == 6);
    CHECK(vise::law::get_threat_state(host, ped) == 2);
    CHECK(vise::law::get_ped_incident_id(host, ped) == 9001);

    // 21. vise::doors (6)
    CHECK(vise::doors::get_count(host) == 1250);
    CHECK(vise::doors::snapshot(host) == 25);
    CHECK(vise::doors::snapshot_at(host, 0) == 0x01A24DFED7FA000Bull);
    {
        const auto info = vise::doors::get_info(host, 0x01A24DFED7FA000Bull);
        CHECK(info.has_value() && info->locked() && !info->permanently_locked() &&
              approx_eq(info->open_ratio, 0.5f) && approx_eq(info->target_ratio, 1.0f));
    }
    {
        const auto p = vise::doors::get_pos(host, 0x01A24DFED7FA000Bull);
        CHECK(p.has_value() && approx_eq(p->x, 1.5f) && approx_eq(p->y, 2.5f) &&
              approx_eq(p->z, 3.5f));
    }
    CHECK(vise::doors::find_nearest(host, pos, 50.0f) == 0x01A24DFED7FA000Bull);
}

struct TestPluginContext {
    vise::Host host{nullptr};
    bool ran = false;
};

TestPluginContext g_plugin_ctx{};

void VISE_CALL test_tick(void* user, double)
{
    auto* ctx = static_cast<TestPluginContext*>(user);
    run_wrapper_checks(ctx->host);
    ctx->ran = true;
}

vise_status_t VISE_CALL test_plugin_entry(const vise_host_api_v1* api, vise_plugin_info_v1* info)
{
    const vise::Host host(api);
    if (const auto status = host.check(); status != VISE_OK)
        return status;
    if (const auto status = vise::fill_info(info, "sdk_builtins_test", "1.0.0", "VISE");
        status != VISE_OK) {
        return status;
    }
    g_plugin_ctx.host = host;
    g_plugin_ctx.ran = false;
    vise_handle_t tick{};
    return host.register_tick(&test_tick, &g_plugin_ctx, &tick);
}

void verify_catalog_parity()
{
    // 1. All 102 built-in specs must have unique names and unique non-zero hashes.
    std::unordered_map<std::string, uint64_t> by_name;
    std::unordered_set<uint64_t> by_hash;
    for (const auto& spec : kAllBuiltins) {
        CHECK(spec.hash != 0u);
        CHECK(by_name.emplace(spec.name, spec.hash).second);
        CHECK(by_hash.insert(spec.hash).second);
    }
    CHECK(by_name.size() == kAllBuiltins.size());
    CHECK(by_hash.size() == kAllBuiltins.size());

    const std::filesystem::path profiles_dir(repo_profiles_dir);
    const std::filesystem::path repo_root = profiles_dir.parent_path();

    // 2. Verify 1-to-1 parity with sdk/luau/vise.d.luau ViseBuiltinNativeName union.
    {
        const std::filesystem::path luau_defs = repo_root / "sdk" / "luau" / "vise.d.luau";
        std::ifstream in(luau_defs);
        CHECK(in.is_open());
        bool in_union = false;
        std::unordered_set<std::string> luau_names;
        std::string line;
        while (std::getline(in, line)) {
            if (!in_union) {
                if (line.find("type ViseBuiltinNativeName =") != std::string::npos)
                    in_union = true;
                continue;
            }
            const std::size_t q1 = line.find('"');
            if (q1 == std::string::npos) {
                if (!luau_names.empty())
                    break;
                continue;
            }
            const std::size_t q2 = line.find('"', q1 + 1u);
            if (q2 != std::string::npos) {
                std::string name = line.substr(q1 + 1u, q2 - q1 - 1u);
                if (name.starts_with("VISE::"))
                    luau_names.insert(std::move(name));
            }
        }
        CHECK(luau_names.size() == kAllBuiltins.size());
        for (const auto& name : luau_names)
            CHECK(by_name.contains(name));
        for (const auto& [name, _] : by_name)
            CHECK(luau_names.contains(name));
    }

    // 3. Cross-check against profiles/natives.1.0.2.1.json:
    //    - Any VISE:: entry present in the JSON must match its vise_builtins.hpp hash.
    //    - No game native hash may collide with any VISE::_* built-in hash.
    {
        const std::filesystem::path natives_json = profiles_dir / "natives.1.0.2.1.json";
        std::ifstream in(natives_json);
        CHECK(in.is_open());
        std::string line;
        uint64_t current_hash = 0u;
        bool has_hash = false;
        std::size_t parsed_natives = 0u;
        while (std::getline(in, line)) {
            const std::size_t hpos = line.find("\"hash\": \"0x");
            if (hpos != std::string::npos) {
                const std::size_t start = hpos + 11u;
                const std::size_t end = line.find('"', start);
                if (end != std::string::npos) {
                    uint64_t val = 0u;
                    const auto res = std::from_chars(line.data() + start, line.data() + end, val, 16);
                    if (res.ec == std::errc{} && res.ptr == line.data() + end) {
                        current_hash = val;
                        has_hash = true;
                        ++parsed_natives;
                    }
                }
            }
            const std::size_t npos = line.find("\"name\": \"");
            if (npos != std::string::npos && has_hash) {
                const std::size_t start = npos + 9u;
                const std::size_t end = line.find('"', start);
                if (end != std::string::npos) {
                    const std::string name = line.substr(start, end - start);
                    if (name.starts_with("VISE::")) {
                        const auto it = by_name.find(name);
                        CHECK(it != by_name.end() && it->second == current_hash);
                    } else {
                        CHECK(!by_hash.contains(current_hash));
                    }
                }
                has_hash = false;
            }
        }
        CHECK(parsed_natives > 1000u);
    }
}

} // namespace

int main()
{
    verify_catalog_parity();

    MockState mock{};
    g_mock = &mock;

    vise::core::NativeRegistry registry{};
    register_all_mocks(registry, mock);

    vise::offline::Core core{};
    core.set_native_registry(&registry);

    vise::offline::Core::Plugin plugin(core);
    CHECK(plugin.start(&test_plugin_entry) == VISE_OK);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(g_plugin_ctx.ran);
    CHECK(mock.invoked.size() == kAllBuiltins.size());
    CHECK(mock.total_calls >= static_cast<int>(kAllBuiltins.size()));

    // Calling wrappers outside a tick or with an empty Host returns nullopt / false safely.
    const vise::Host empty_host(nullptr);
    CHECK(vise::runtime::game_image_base(empty_host) == std::nullopt);
    CHECK(vise::subtitle::show(empty_host, "text", 1000) == std::nullopt);
    CHECK(!vise::ui::set_interaction_prompt_text(empty_host, 1, "text"));

    plugin.stop();
    g_mock = nullptr;

    if (g_failures != 0) {
        std::fprintf(stderr, "sdk_builtins_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("sdk_builtins_tests: all %zu VISE::_* built-in wrappers verified (%d calls)\n",
                kAllBuiltins.size(), mock.total_calls);
    return 0;
}
