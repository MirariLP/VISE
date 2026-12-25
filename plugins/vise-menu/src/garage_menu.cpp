#include "trainer.hpp"

#include "menu_rows.hpp"
#include "vehicle_catalog.hpp"

namespace vise_menu {
namespace {

constexpr std::string_view kGaragePrefix = "veh_garage/";

bool same_handle(vise::NativeHandle a, vise::NativeHandle b) {
    return a.lo == b.lo && a.hi == b.hi;
}

bool has_item(const std::vector<uint32_t>& items, uint32_t hash) {
    return std::ranges::find(items, hash) != items.end();
}

bool has_mod(const natives::Invoker& inv, vise::NativeHandle vehicle, uint32_t hash) {
    return inv.call<bool>(natives::hash::IS_MOD_INSTALLED_ON_VEHICLE, vehicle, hash);
}

VehicleHandlingTuning effective_handling(VehicleHandlingTuning tuning, float top_speed_mult) {
    if (top_speed_mult > 1.01f) {
        tuning.power_mult = std::max(tuning.power_mult, top_speed_mult);
        tuning.top_speed_boost_pct = std::max(tuning.top_speed_boost_pct, (top_speed_mult - 1.0f) * 100.0f);
    }
    return sanitize_vehicle_handling_tuning(tuning);
}

void apply_base_handling(const natives::Invoker& inv, vise::NativeHandle vehicle, const VehicleHandlingTuning& raw) {
    const VehicleHandlingTuning t = sanitize_vehicle_handling_tuning(raw);
    const float cheat_bonus = compute_cheat_power_bonus(t.power_mult, t.top_speed_boost_pct);
    inv.call<void>(natives::hash::SET_VEHICLE_REDUCE_GRIP, vehicle, t.drift_mode);
    inv.call<void>(natives::hash::MODIFY_VEHICLE_TOP_SPEED, vehicle, t.top_speed_boost_pct);
    inv.call<void>(natives::hash::SET_VEHICLE_CHEAT_POWER_INCREASE, vehicle, cheat_bonus);
}

bool is_cosmetic_light(uint32_t group) {
    return group == scarlett::kLightGroupHeadlights || group == scarlett::kLightGroupFullbeam ||
           group == scarlett::kLightGroupAuxDrl || group == scarlett::kLightGroupInterior ||
           group == scarlett::kLightGroupTaxi;
}

} // namespace

void Trainer::load_vehicle_and_prop_stores() {
    auto directory = settings_file_path().parent_path();
    if (directory.empty()) directory = config_dir();
    bool garage_ok;
    bool props_ok;
    {
        std::lock_guard lock(state_mutex_);
        garage_ok = garage_.load(directory);
        props_ok = prop_sets_.load(directory);
    }
    if (!garage_ok) log(VISE_LOG_WARN, "Could not read vise-menu-garage.json");
    if (!props_ok) log(VISE_LOG_WARN, "Could not read vise-menu-propsets.json");
}

void Trainer::save_current_garage_vehicle(const std::string& name, bool overwrite) {
    const auto vehicle = get_player_vehicle(get_player_ped());
    if (!vehicle.valid()) {
        notify("Enter the vehicle you want to save");
        return;
    }

    GarageVehicle saved;
    saved.name = name;
    saved.model_hash = inv_.call<uint64_t>(natives::hash::GET_ENTITY_MODEL, vehicle);
    if (saved.model_hash == 0 || !scarlett::read_vehicle_mods(vehicle, saved.mods, saved.plate_style)) {
        notify("Could not read current vehicle customization");
        return;
    }
    // Keep the original mod list. start_garage_spawn filters the copy for each spawn.
    if (const auto* model = find_catalog_vehicle_by_hash(saved.model_hash)) {
        saved.model_name = model->model;
    } else {
        saved.model_name = format_hash64(saved.model_hash);
    }
    const auto paint = [&](uint32_t slot) {
        const auto item = inv_.call<uint32_t>(natives::hash::GET_CURRENT_MOD_ITEM_IN_SLOT, vehicle, slot);
        return has_item(saved.mods, item) ? item : 0u;
    };
    saved.primary_paint = paint(scarlett::kSlotPaint1);
    saved.secondary_paint = paint(scarlett::kSlotPaint2);
    saved.pearlescent_paint = paint(scarlett::kSlotPaintSecondary);
    saved.tertiary_paint = paint(scarlett::kSlotPaint3);

    saved.plate_type = inv_.call<int32_t>(natives::hash::GET_VEHICLE_PLATE_TYPE, vehicle);
    (void)scarlett::read_vehicle_plate_text(vehicle, saved.plate_text);
    saved.plate_text = loadout_detail::sanitize_plate(saved.plate_text);
    saved.dirt = inv_.call<float>(natives::hash::GET_VEHICLE_DIRT_LEVEL, vehicle);
    saved.interior_dirt = inv_.call<float>(natives::hash::GET_INTERIOR_DIRT_LEVEL, vehicle);
    saved.engine_health = inv_.call<float>(natives::hash::GET_VEHICLE_ENGINE_HEALTH, vehicle);
    saved.body_health = inv_.call<float>(natives::hash::GET_VEHICLE_BODY_HEALTH, vehicle);
    saved.tank_health = inv_.call<float>(natives::hash::GET_VEHICLE_PETROL_TANK_HEALTH, vehicle);

    for (const auto hash : scarlett::read_vehicle_light_groups()) {
        if (hash == scarlett::kLightGroupBrake || hash == scarlett::kLightGroupIndicatorLeft ||
            hash == scarlett::kLightGroupIndicatorRight) continue;
        const bool on = inv_.call<bool>(natives::hash::GET_LIGHTS_STATE, vehicle, hash);
        if (on || is_cosmetic_light(hash) || inv_.call<bool>(natives::hash::GET_LIGHTS_FLAG, vehicle, hash)) {
            saved.lights.push_back({hash, on});
        }
    }

    select_garage_handling(vehicle);
    bool stored;
    {
        std::lock_guard lock(state_mutex_);
        saved.handling = effective_handling(vehicle_.handling, vehicle_.top_speed_mult);
        stored = garage_.put(std::move(saved), overwrite);
    }
    notify(stored ? "Saved vehicle: " + name : "Could not save vehicle. Check the name, space, and save file.");
}

void Trainer::start_garage_spawn(const std::string& name) {
    if (pending_spawn_.phase != SpawnPhase::Idle) {
        notify("Vehicle spawn already in progress");
        return;
    }
    GarageVehicle saved;
    bool strip_trackers = true;
    {
        std::lock_guard lock(state_mutex_);
        strip_trackers = vehicle_.remove_trackers_on_spawn;
        const auto& entries = garage_.entries();
        const auto it = std::ranges::find(entries, name, &GarageVehicle::name);
        if (it != entries.end()) saved = *it;
    }
    if (saved.model_hash == 0) {
        notify("Garage vehicle no longer exists");
        return;
    }
    if (strip_trackers) {
        std::erase_if(saved.mods, scarlett::is_tracker_mod_hash);
    }
    begin_vehicle_spawn_by_hash(saved.model_hash, saved.model_name, saved.name, std::nullopt, false);
    if (pending_spawn_.phase == SpawnPhase::WaitingModel) {
        pending_spawn_.garage.emplace().saved = std::move(saved);
    }
}

bool Trainer::advance_garage_restore(vise::NativeHandle vehicle, double elapsed) {
    auto& restore = *pending_spawn_.garage;
    bool strip_trackers = true;
    bool unlock_spawn = true;
    {
        std::lock_guard lock(state_mutex_);
        strip_trackers = vehicle_.remove_trackers_on_spawn;
        unlock_spawn = vehicle_.unlock_on_spawn;
    }
    constexpr std::size_t batch_size = 8;
    if (restore.removal_deadline == 0.0) {
        if (strip_trackers) {
            std::erase_if(restore.saved.mods, scarlett::is_tracker_mod_hash);
        }
        uint32_t style = 0;
        if (scarlett::read_vehicle_mods(vehicle, restore.removals, style)) {
            std::erase_if(restore.removals, [&](uint32_t hash) {
                return has_item(restore.saved.mods, hash) &&
                       !(strip_trackers && scarlett::is_tracker_mod_hash(hash));
            });
        } else {
            restore.failed = true;
        }
        restore.removal_deadline = elapsed + 3.0;
    }
    const auto& saved = restore.saved;
    if (restore.next < restore.removals.size()) {
        const auto end = std::min(restore.next + batch_size, restore.removals.size());
        for (; restore.next < end; ++restore.next) {
            inv_.call<void>(natives::hash::SET_VEHICLE_MOD_REMOVE, vehicle, restore.removals[restore.next]);
        }
        restore.removal_deadline = elapsed + 3.0;
        return false;
    }
    if (restore.next == restore.removals.size()) {
        const bool removal_pending = std::ranges::any_of(restore.removals,
            [&](uint32_t hash) { return has_mod(inv_, vehicle, hash); });
        if (removal_pending && elapsed < restore.removal_deadline) return false;
        restore.failed |= removal_pending;
    }
    const auto total = restore.removals.size() + saved.mods.size();
    if (restore.next < total) {
        const auto end = std::min(restore.next + batch_size, total);
        for (; restore.next < end; ++restore.next) {
            const auto hash = saved.mods[restore.next - restore.removals.size()];
            if (strip_trackers && scarlett::is_tracker_mod_hash(hash)) continue;
            if (has_mod(inv_, vehicle, hash)) continue;
            if (inv_.call<uint32_t>(natives::hash::GET_VEHICLE_MOD_ITEM_SLOT, hash) == UINT32_MAX) {
                restore.failed = true;
                continue;
            }
            inv_.call<void>(natives::hash::SET_VEHICLE_MOD_ADD, vehicle, hash, false);
        }
        restore.verify_deadline = elapsed + 4.0;
        return false;
    }

    std::vector<uint32_t> installed;
    uint32_t style = 0;
    const bool exact_mods = scarlett::read_vehicle_mods(vehicle, installed, style) &&
        installed.size() == saved.mods.size() &&
        std::ranges::all_of(saved.mods, [&](uint32_t hash) { return has_item(installed, hash); });
    if (!exact_mods && elapsed < restore.verify_deadline) return false;
    restore.failed |= !exact_mods || style != saved.plate_style ||
        inv_.call<int32_t>(natives::hash::GET_VEHICLE_PLATE_TYPE, vehicle) != saved.plate_type;

    auto clamp_unit = [](float value, float fallback) noexcept -> float {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    if (!saved.plate_text.empty()) restore.failed |= !scarlett::set_vehicle_plate_text(vehicle, saved.plate_text);
    inv_.call<void>(natives::hash::SET_VEHICLE_DIRT_LEVEL, vehicle, clamp_unit(saved.dirt, 0.0f));
    inv_.call<void>(natives::hash::SET_INTERIOR_DIRT_LEVEL, vehicle, clamp_unit(saved.interior_dirt, 0.0f));
    inv_.call<void>(natives::hash::SET_VEHICLE_ENGINE_HEALTH, vehicle, clamp_unit(saved.engine_health, 1.0f));
    inv_.call<void>(natives::hash::SET_VEHICLE_BODY_HEALTH, vehicle, clamp_unit(saved.body_health, 1.0f));
    inv_.call<void>(natives::hash::SET_VEHICLE_PETROL_TANK_HEALTH, vehicle, clamp_unit(saved.tank_health, 1.0f));
    const auto light_groups = scarlett::read_vehicle_light_groups();
    for (const auto& light : saved.lights) {
        if (has_item(light_groups, light.group)) {
            inv_.call<void>(natives::hash::SET_LIGHTS_STATE, vehicle, light.group, light.on, int32_t{0}, int32_t{0});
        }
    }

    std::erase_if(garage_handling_, [this](const GarageHandling& entry) {
        return !inv_.call<bool>(natives::hash::DOES_ENTITY_EXIST, entry.handle);
    });
    auto& handling = garage_handling_.emplace_back();
    handling.handle = vehicle;
    handling.tuning = saved.handling;
    apply_base_handling(inv_, vehicle, handling.tuning);
    if (handling_tuning_has_stance(handling.tuning)) {
        const auto stance = handling.stance.apply(vehicle, handling.tuning, scarlett::vehicle_stance_backend_ops());
        restore.failed |= stance != StanceApplyResult::Applied && stance != StanceApplyResult::NoChange;
    }
    if (strip_trackers || unlock_spawn) {
        tracker_strip_queue_.enqueue(vehicle, strip_trackers, unlock_spawn);
    }
    return true;
}

GarageHandling* Trainer::garage_handling_for(vise::NativeHandle vehicle) {
    const auto it = std::ranges::find_if(garage_handling_, [vehicle](const GarageHandling& entry) {
        return same_handle(entry.handle, vehicle);
    });
    return it != garage_handling_.end() ? &*it : nullptr;
}

VehicleStanceController& Trainer::stance_controller_for(vise::NativeHandle vehicle, VehicleStanceController& fallback) {
    auto* entry = garage_handling_for(vehicle);
    return entry ? entry->stance : fallback;
}

void Trainer::discard_unfinished_garage_spawn() {
    if (pending_spawn_.garage && pending_spawn_.phase == SpawnPhase::WaitingTaskResult &&
        pending_spawn_.result_vehicle.valid() &&
        inv_.call<bool>(natives::hash::DOES_ENTITY_EXIST, pending_spawn_.result_vehicle)) {
        inv_.call<void>(natives::hash::DELETE_ENTITY_DEFERRED, pending_spawn_.result_vehicle);
    }
}

void Trainer::select_garage_handling(vise::NativeHandle vehicle) {
    auto* next = garage_handling_for(vehicle);
    if ((!next && !active_garage_vehicle_.valid()) || same_handle(vehicle, active_garage_vehicle_)) return;
    std::lock_guard lock(state_mutex_);
    if (active_garage_vehicle_.valid()) {
        if (auto* previous = garage_handling_for(active_garage_vehicle_)) {
            previous->tuning = effective_handling(vehicle_.handling, vehicle_.top_speed_mult);
        }
        vehicle_.handling = previous_handling_;
        vehicle_.top_speed_mult = previous_top_speed_mult_;
        active_garage_vehicle_ = {};
    }
    if (next) {
        previous_handling_ = vehicle_.handling;
        previous_top_speed_mult_ = vehicle_.top_speed_mult;
        vehicle_.handling = next->tuning;
        vehicle_.top_speed_mult = 1.0f;
        active_garage_vehicle_ = vehicle;
    }
}

void Trainer::reset_garage_handling() {
    select_garage_handling({});
    for (auto& entry : garage_handling_) {
        if (!inv_.call<bool>(natives::hash::DOES_ENTITY_EXIST, entry.handle)) continue;
        apply_base_handling(inv_, entry.handle, {});
        (void)entry.stance.restore_stock(scarlett::vehicle_stance_backend_ops());
    }
    garage_handling_.clear();
}

MenuPage Trainer::build_garage_page(const std::string& menu_id) {
    MenuPage page{};
    page.id = menu_id;
    page.searchable = menu_id == "veh_garage";
    std::lock_guard snapshot_lock(state_mutex_);
    page.subtitle = "SAVED GARAGE (" + std::to_string(garage_.entries().size()) + " / " +
                    std::to_string(garage_.limit()) + ")";
    if (menu_id.starts_with(kGaragePrefix)) {
        const auto name = menu_id.substr(kGaragePrefix.size());
        const auto& entries = garage_.entries();
        const auto it = std::ranges::find(entries, name, &GarageVehicle::name);
        if (it == entries.end()) return page;
        page.subtitle = name;
        page.rows.push_back(make_action("Spawn", "Spawn the vehicle with its saved customization.",
            [this, name] { enqueue([this, name] { start_garage_spawn(name); }); }));
        page.rows.back().picture = art::vehicle(it->model_hash, true);
        page.rows.push_back(make_action("Overwrite With Current Vehicle", "Replace this entry with the vehicle you are in.",
            [this, name] { enqueue([this, name] { save_current_garage_vehicle(name, true); }); }));
        page.rows.push_back(make_text_input("Rename", "Change this vehicle's garage display name.",
            "New vehicle name", [this, name](const std::string& next) {
                enqueue([this, name, next] {
                    bool renamed;
                    {
                        std::lock_guard lock(state_mutex_);
                        renamed = garage_.rename(name, next);
                    }
                    notify(renamed ? "Renamed to " + next : "Could not rename garage vehicle. Use a unique name.");
                });
            }));
        page.rows.push_back(make_action("Delete", "Remove this vehicle from your garage.", [this, name] {
            enqueue([this, name] {
                bool erased;
                {
                    std::lock_guard lock(state_mutex_);
                    erased = garage_.erase(name);
                }
                notify(erased ? "Deleted garage vehicle: " + name : "Could not delete garage vehicle");
            });
        }));
        return page;
    }
    page.rows.push_back(make_text_input("Save Current Vehicle", "Save this vehicle and its customization under a name.",
        "Vehicle display name", [this](const std::string& name) {
            enqueue([this, name] { save_current_garage_vehicle(name, false); });
        }));
    for (const auto& vehicle : garage_.entries()) {
        page.rows.push_back(make_submenu(vehicle.name, vehicle.model_name, std::string(kGaragePrefix) + vehicle.name));
        page.rows.back().picture = art::vehicle(vehicle.model_hash, true);
    }
    return page;
}

} // namespace vise_menu
