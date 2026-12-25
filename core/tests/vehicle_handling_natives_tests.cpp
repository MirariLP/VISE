#include <vise/vehicle_handling_natives.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                   \
            ++g_failures;                                                                          \
        }                                                                                          \
    } while (0)

uint32_t joaat_cs(std::string_view text) noexcept
{
    uint32_t hash = 0u;
    for (char ch : text) {
        hash += static_cast<uint8_t>(ch);
        hash += (hash << 10u);
        hash ^= (hash >> 6u);
    }
    hash += (hash << 3u);
    hash ^= (hash >> 11u);
    hash += (hash << 15u);
    return hash;
}

void write_u8(uint8_t* ptr, uint8_t v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_u32(uint8_t* ptr, uint32_t v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_f32(uint8_t* ptr, float v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_ptr(uint8_t* ptr, const void* p)
{
    const auto bits = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
    std::memcpy(ptr, &bits, sizeof(bits));
}

float read_f32_raw(const uint8_t* ptr)
{
    float v = 0.0f;
    std::memcpy(&v, ptr, sizeof(v));
    return v;
}

struct ComponentPoolSpan {
    uintptr_t base = 0u;
    uint64_t stride = 0u;
};

struct alignas(16) FakeVehicle {
    uint8_t bytes[0x100]{};
};

struct alignas(16) FakeWheelInfo {
    uint8_t bytes[0xB0]{};
};

struct alignas(16) FakeWheelRuntime {
    uint8_t bytes[0x60]{};
};

struct alignas(16) FakeWheel {
    uint8_t bytes[0x1200]{};
};

struct FakeWorld {
    static constexpr uint32_t kCompsPerEntity = 0x34u;
    static constexpr uint32_t kNumSlots = 4u;

    uint64_t veh1_lo = 0x1111222233334444ull;
    uint64_t veh1_hi = 0x5555666677778888ull;
    uint64_t veh2_lo = 0xAAAA1111BBBB2222ull;
    uint64_t veh2_hi = 0xCCCC3333DDDD4444ull;

    FakeVehicle veh1{};
    FakeVehicle veh2{};

    uint32_t comps_per_entity = kCompsPerEntity;
    std::array<uint16_t, kNumSlots * kCompsPerEntity> index_table{};
    std::array<ComponentPoolSpan, kCompsPerEntity> pools{};
    uintptr_t index_table_ptr = 0u;
    uintptr_t pools_ptr = 0u;

    // Backing buffers for 2 vehicles per component.
    std::array<std::vector<uint8_t>, 2> c01;
    std::array<std::vector<uint8_t>, 2> c0c;
    std::array<std::vector<uint8_t>, 2> c10;
    std::array<std::vector<uint8_t>, 2> c11;
    std::array<std::vector<uint8_t>, 2> c12;
    std::array<std::vector<uint8_t>, 2> c16;
    std::array<std::vector<uint8_t>, 2> c1e;
    std::array<std::vector<uint8_t>, 2> c2e;
    std::array<std::vector<uint8_t>, 2> c32;

    std::vector<uint8_t> shared_handling;
    std::vector<uint8_t> alt_handling;

    std::array<FakeWheel, 4> wheels{};
    std::array<FakeWheelRuntime, 4> wheel_runtimes{};
    std::array<FakeWheelInfo, 4> wheel_infos{};
    std::array<uintptr_t, 4> wheel_ptrs{};

    int cheat_power_native_calls = 0;
    int wheel_runtime_calls = 0;
    int wheel_visual_calls = 0;
    float last_visual_total = 0.0f;

    // Mod-kit catalog arena.
    std::vector<uint8_t> kit_arena;
    vise::core::ModKitCatalogView kit_view{};

    void setup_component_pool(uint8_t comp_id, std::size_t elem_size,
                              std::array<std::vector<uint8_t>, 2>& storage,
                              std::vector<uint8_t>& flat_pool)
    {
        flat_pool.assign(elem_size * 2u, 0u);
        storage[0].clear();
        storage[1].clear();
        pools[comp_id].base = reinterpret_cast<uintptr_t>(flat_pool.data());
        pools[comp_id].stride = elem_size;
        // Slot 1 -> dense index 0, Slot 2 -> dense index 1.
        index_table[1u * kCompsPerEntity + comp_id] = 0u;
        index_table[2u * kCompsPerEntity + comp_id] = 1u;
    }

    std::vector<uint8_t> pool_c01, pool_c0c, pool_c10, pool_c11, pool_c12;
    std::vector<uint8_t> pool_c16, pool_c1e, pool_c2e, pool_c32;

    uint8_t* comp_ptr(std::vector<uint8_t>& pool, std::size_t stride, std::size_t dense)
    {
        return pool.data() + dense * stride;
    }

    void init()
    {
        index_table.fill(vise::core::vehicle_ecs_absent_index);

        veh1.bytes[vise::core::vehicle_entity_type_offset] = vise::core::vehicle_entity_type_expected;
        write_u32(veh1.bytes + vise::core::vehicle_ecs_handle_offset,
                  vise::core::vehicle_ecs_domain_tag | 1u);

        veh2.bytes[vise::core::vehicle_entity_type_offset] = vise::core::vehicle_entity_type_expected;
        write_u32(veh2.bytes + vise::core::vehicle_ecs_handle_offset,
                  vise::core::vehicle_ecs_domain_tag | 2u);

        setup_component_pool(vise::core::vehicle_ecs_comp_c01, 0x600u, c01, pool_c01);
        setup_component_pool(vise::core::vehicle_ecs_comp_c0c, 0x120u, c0c, pool_c0c);
        setup_component_pool(vise::core::vehicle_ecs_comp_c10, 0x100u, c10, pool_c10);
        setup_component_pool(vise::core::vehicle_ecs_comp_c11, 0x3100u, c11, pool_c11);
        setup_component_pool(vise::core::vehicle_ecs_comp_c12, 0x100u, c12, pool_c12);
        setup_component_pool(vise::core::vehicle_ecs_comp_c16, 0x100u, c16, pool_c16);
        setup_component_pool(vise::core::vehicle_ecs_comp_c1e, 0x320u, c1e, pool_c1e);
        setup_component_pool(vise::core::vehicle_ecs_comp_c2e, 0x260u, c2e, pool_c2e);
        setup_component_pool(vise::core::vehicle_ecs_comp_c32, 0x100u, c32, pool_c32);

        // Vehicle 2 intentionally has no C1E component to test absent component handling.
        index_table[2u * kCompsPerEntity + vise::core::vehicle_ecs_comp_c1e] =
            vise::core::vehicle_ecs_absent_index;

        index_table_ptr = reinterpret_cast<uintptr_t>(index_table.data());
        pools_ptr = reinterpret_cast<uintptr_t>(pools.data());

        // Shared CHandlingData for both veh1 and veh2.
        shared_handling.assign(0x100u, 0u);
        alt_handling.assign(0x100u, 0u);
        write_f32(shared_handling.data() + vise::core::vehicle_handling_max_flat_vel_offset, 48.5f);
        write_f32(alt_handling.data() + vise::core::vehicle_handling_max_flat_vel_offset, 62.0f);

        for (std::size_t d = 0u; d < 2u; ++d) {
            write_ptr(comp_ptr(pool_c10, 0x100u, d) + vise::core::vehicle_c10_handling_data_offset,
                      shared_handling.data());
            write_f32(comp_ptr(pool_c10, 0x100u, d) + vise::core::vehicle_c10_max_speed_scale_offset, 1.0f);
            write_f32(comp_ptr(pool_c01, 0x600u, d) + vise::core::vehicle_c01_deform_scale_offset, 1.0f);
            write_f32(comp_ptr(pool_c01, 0x600u, d) + vise::core::vehicle_c01_gravity_offset, 9.8f);
            write_f32(comp_ptr(pool_c01, 0x600u, d) + vise::core::vehicle_c01_top_speed_pct_offset, 0.0f);
            write_f32(comp_ptr(pool_c0c, 0x120u, d) + vise::core::vehicle_c0c_cheat_power_offset, 0.0f);
            write_u8(comp_ptr(pool_c0c, 0x120u, d) + vise::core::vehicle_c0c_cheat_power_active_offset, 0u);
            write_f32(comp_ptr(pool_c11, 0x3100u, d) + vise::core::vehicle_c11_custom_speed_mult0_offset, 1.0f);
            write_f32(comp_ptr(pool_c11, 0x3100u, d) + vise::core::vehicle_c11_custom_speed_mult1_offset, 1.0f);
            write_f32(comp_ptr(pool_c11, 0x3100u, d) + vise::core::vehicle_c11_custom_speed_mult2_offset, 1.0f);
            // Set unrelated flag bit 0x10 so we verify bit-1 toggling preserves neighbor bits.
            write_u8(comp_ptr(pool_c11, 0x3100u, d) + vise::core::vehicle_c11_custom_speed_flags_offset, 0x10u);
            write_f32(comp_ptr(pool_c12, 0x100u, d) + vise::core::vehicle_c12_nitrous_level_offset, 0.0f);
            write_f32(comp_ptr(pool_c12, 0x100u, d) + vise::core::vehicle_c12_nitrous_capacity_offset, 0.0f);
            write_f32(comp_ptr(pool_c16, 0x100u, d) + vise::core::vehicle_c16_exterior_dirt_offset, 0.15f);
            write_f32(comp_ptr(pool_c16, 0x100u, d) + vise::core::vehicle_c16_interior_dirt_offset, 0.05f);
            write_f32(comp_ptr(pool_c2e, 0x260u, d) + vise::core::vehicle_c2e_petrol_health_override_offset, 1.0f);
        }

        // Fitted mod kit hash on veh1's CVehicleModComponent.
        write_u32(comp_ptr(pool_c1e, 0x320u, 0u) + vise::core::kFittedModKitHashOffset, 0x2000u);

        // Setup 4 wheels on veh1's C32 component.
        uint8_t* c32_v1 = comp_ptr(pool_c32, 0x100u, 0u);
        write_u32(c32_v1 + vise::core::vehicle_c32_flags_offset, 0u);
        write_u32(c32_v1 + vise::core::vehicle_c32_wheel_count_offset, 4u);
        write_ptr(c32_v1 + vise::core::vehicle_c32_wheels_ptr_offset, wheel_ptrs.data());
        std::memset(c32_v1 + vise::core::vehicle_c32_hierarchy_lut_offset, 0xFF,
                    vise::core::vehicle_c32_hierarchy_count);
        for (uint8_t i = 0u; i < 4u; ++i) {
            c32_v1[vise::core::vehicle_c32_hierarchy_lut_offset + i] = i;
            wheel_ptrs[i] = reinterpret_cast<uintptr_t>(&wheels[i]);
            write_ptr(wheels[i].bytes + vise::core::vehicle_wheel_owner_offset, &veh1);
            write_ptr(wheels[i].bytes + vise::core::vehicle_wheel_runtime_offset, &wheel_runtimes[i]);
            write_ptr(wheel_runtimes[i].bytes + vise::core::vehicle_wheel_runtime_info_offset,
                      &wheel_infos[i]);
            write_f32(wheel_infos[i].bytes + vise::core::vehicle_wheel_info_authored_offset, 0.12f);
            write_f32(wheel_runtimes[i].bytes + vise::core::vehicle_wheel_runtime_height_offset,
                      0.01f * static_cast<float>(i + 1u));
            write_f32(wheel_runtimes[i].bytes + vise::core::vehicle_wheel_runtime_secondary_offset,
                      0.03f);
        }

        init_mod_kit_catalog();
    }

    void init_mod_kit_catalog()
    {
        using namespace vise::core;
        kit_arena.assign(0x900u, 0u);
        auto at = [&](uint32_t off) { return kit_arena.data() + off; };

        constexpr uint32_t kLowKit = 0x100u;
        constexpr uint32_t kMidKit = 0x180u;
        constexpr uint32_t kHighKit = 0x200u;
        constexpr uint32_t kGroupA = 0x280u;
        constexpr uint32_t kGroupB = 0x300u;
        constexpr uint32_t kHolderA = 0x380u;
        constexpr uint32_t kHolderB = 0x3C0u;
        constexpr uint32_t kMeta1 = 0x400u;
        constexpr uint32_t kMeta2 = 0x440u;
        constexpr uint32_t kMetaDead = 0x480u;
        constexpr uint32_t kItem1 = 0x4C0u;
        constexpr uint32_t kItem2 = 0x520u;
        constexpr uint32_t kItem3 = 0x580u;
        constexpr uint32_t kItemDead = 0x5E0u;
        constexpr uint32_t kSlotsA = 0x640u;
        constexpr uint32_t kSlotsB = 0x660u;
        constexpr uint32_t kItemPtrsA = 0x680u;
        constexpr uint32_t kItemPtrsB = 0x6C0u;
        constexpr uint32_t kGroupPtrs = 0x700u;
        constexpr uint32_t kOffsets = 0x740u;
        constexpr uint32_t kCatalog = 0x780u;

        auto fill_item = [&](uint32_t item, uint32_t meta, uint32_t hash, uint32_t slot,
                             uint32_t cat, uint8_t valid) {
            write_u8(at(item) + kModItemValidOffset, valid);
            write_u32(at(item) + kModItemHashOffset, hash);
            write_ptr(at(item) + kModItemMetaOffset, at(meta));
            write_u32(at(meta) + kModItemMetaSlotOffset, slot);
            write_u32(at(meta) + kModItemMetaCategoryOffset, cat);
        };

        fill_item(kItem1, kMeta1, 0xAAAA1111u, 0xD418625Eu, 0x10u, 1u);
        fill_item(kItem2, kMeta1, 0xAAAA2222u, 0xD418625Eu, 0x10u, 1u);
        fill_item(kItem3, kMeta2, 0xBBBB3333u, 0x8C570222u, 0x20u, 1u);
        fill_item(kItemDead, kMetaDead, 0xDEAD0000u, 0xBC96A7E5u, 0x30u, 0u);

        write_u32(at(kSlotsA), 0xD418625Eu);
        write_u32(at(kSlotsB), 0x8C570222u);

        // Group A has 4 slots: [Item1, nullptr, ItemDead (valid=0), Item2] -> 2 valid items!
        write_ptr(at(kItemPtrsA) + 0u, at(kItem1));
        write_ptr(at(kItemPtrsA) + 8u, nullptr);
        write_ptr(at(kItemPtrsA) + 16u, at(kItemDead));
        write_ptr(at(kItemPtrsA) + 24u, at(kItem2));

        // Group B has 1 valid item [Item3].
        write_ptr(at(kItemPtrsB) + 0u, at(kItem3));

        auto fill_group = [&](uint32_t grp, uint32_t holder, uint32_t slots, uint32_t slot_cnt,
                              uint32_t items, uint32_t item_cnt) {
            write_ptr(at(grp) + kModGroupSlotHolderOffset, at(holder));
            write_u32(at(holder) + kSlotHolderCapacityOffset, slot_cnt);
            write_u32(at(holder) + kSlotHolderCountOffset, slot_cnt);
            write_ptr(at(holder) + kSlotHolderHashesOffset, at(slots));
            write_u32(at(grp) + kModGroupItemCapacityOffset, item_cnt);
            write_u32(at(grp) + kModGroupItemCountOffset, item_cnt);
            write_ptr(at(grp) + kModGroupItemsOffset, at(items));
        };

        fill_group(kGroupA, kHolderA, kSlotsA, 1u, kItemPtrsA, 4u);
        fill_group(kGroupB, kHolderB, kSlotsB, 1u, kItemPtrsB, 1u);

        // Mid kit has 3 raw group slots: [GroupA, nullptr, GroupB] -> 2 dense groups!
        write_ptr(at(kGroupPtrs) + 0u, at(kGroupA));
        write_ptr(at(kGroupPtrs) + 8u, nullptr);
        write_ptr(at(kGroupPtrs) + 16u, at(kGroupB));

        auto fill_kit = [&](uint32_t kit, uint32_t hash, uint32_t grps, uint32_t grp_cnt) {
            write_u8(at(kit) + kCatalogEntryValidOffset, 1u);
            write_u32(at(kit) + kCatalogEntryKeyOffset, hash);
            write_u32(at(kit) + kModKitGroupCountOffset, grp_cnt);
            if (grp_cnt != 0u)
                write_ptr(at(kit) + kModKitGroupsOffset, at(grps));
        };

        fill_kit(kLowKit, 0x1000u, 0u, 0u);
        fill_kit(kMidKit, 0x2000u, kGroupPtrs, 3u);
        fill_kit(kHighKit, 0x3000u, 0u, 0u);

        write_u32(at(kOffsets) + 0u, kLowKit);
        write_u32(at(kOffsets) + 4u, kMidKit);
        write_u32(at(kOffsets) + 8u, kHighKit);

        write_u32(at(kCatalog) + kCatalogCapacityOffset, 3u);
        write_u32(at(kCatalog) + kCatalogCountOffset, 3u);
        write_ptr(at(kCatalog) + kCatalogOffsetsOffset, at(kOffsets));
        write_u8(at(kCatalog) + kCatalogSortedOffset, 1u);
        write_u8(at(kCatalog) + kCatalogDirtyOffset, 0u);

        kit_view.catalog = at(kCatalog);
        kit_view.database_base = reinterpret_cast<uintptr_t>(kit_arena.data());
        kit_view.readable = nullptr;
        kit_view.readable_user = nullptr;
    }
};

FakeWorld* g_world = nullptr;
bool g_thread_ok = true;

bool mock_thread_ready() noexcept
{
    return g_thread_ok;
}

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (addr < 0x10000u || !dst || size == 0u)
        return false;
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
    return true;
}

bool mock_write(uintptr_t addr, const void* src, std::size_t size) noexcept
{
    if (addr < 0x10000u || !src || size == 0u)
        return false;
    std::memcpy(reinterpret_cast<void*>(addr), src, size);
    return true;
}

bool mock_readable(const void* bytes, std::size_t size, void*) noexcept
{
    return bytes != nullptr && size > 0u && reinterpret_cast<uintptr_t>(bytes) >= 0x10000u;
}

uintptr_t mock_resolve_vehicle(const uint64_t* guid)
{
    if (!g_world || !guid)
        return 0u;
    if (guid[0] == g_world->veh1_lo && guid[1] == g_world->veh1_hi)
        return reinterpret_cast<uintptr_t>(&g_world->veh1);
    if (guid[0] == g_world->veh2_lo && guid[1] == g_world->veh2_hi)
        return reinterpret_cast<uintptr_t>(&g_world->veh2);
    return 0u;
}

void mock_set_wheel_runtime_height(uintptr_t runtime, float value)
{
    if (!g_world || runtime < 0x10000u)
        return;
    ++g_world->wheel_runtime_calls;
    std::memcpy(reinterpret_cast<void*>(runtime + vise::core::vehicle_wheel_runtime_height_offset),
                &value, sizeof(value));
}

void mock_set_wheel_visual_height(uintptr_t, float visual_total)
{
    if (!g_world)
        return;
    ++g_world->wheel_visual_calls;
    g_world->last_visual_total = visual_total;
}

vise_status_t fake_game_set_cheat_power(void* user, vise::core::NativeCallContext& ctx) noexcept
{
    auto& w = *static_cast<FakeWorld*>(user);
    if (ctx.arg_count < 3u)
        return VISE_OK;
    const float mult = std::bit_cast<float>(static_cast<uint32_t>(ctx.args[2]));
    std::size_t dense = 0u;
    if (ctx.args[0] == w.veh1_lo && ctx.args[1] == w.veh1_hi) {
        dense = 0u;
    } else if (ctx.args[0] == w.veh2_lo && ctx.args[1] == w.veh2_hi) {
        dense = 1u;
    } else {
        return VISE_OK;
    }
    ++w.cheat_power_native_calls;
    uint8_t* comp = w.comp_ptr(w.pool_c0c, 0x120u, dense);
    write_f32(comp + vise::core::vehicle_c0c_cheat_power_offset, mult);
    write_u8(comp + vise::core::vehicle_c0c_cheat_power_active_offset, 1u);
    return VISE_OK;
}

void wire_state(FakeWorld& world, vise::core::NativeRegistry& registry,
                vise::core::VehicleHandlingNativesState& state)
{
    state.natives = &registry;
    state.thread_ready = &mock_thread_ready;
    state.resolve_vehicle = &mock_resolve_vehicle;
    state.get_wheel = nullptr; // exercise verified C32+0xC8 LUT path directly
    state.set_wheel_runtime_height = &mock_set_wheel_runtime_height;
    state.set_wheel_visual_height = &mock_set_wheel_visual_height;
    state.ecs_components_per_entity_addr = reinterpret_cast<uintptr_t>(&world.comps_per_entity);
    state.ecs_index_table_addr = reinterpret_cast<uintptr_t>(&world.index_table_ptr);
    state.ecs_pools_addr = reinterpret_cast<uintptr_t>(&world.pools_ptr);
    state.mod_kit_view = world.kit_view;
    state.read_bytes = &mock_read;
    state.write_bytes = &mock_write;
    state.mod_kit_readable = &mock_readable;
}

void test_field_table_and_prologues()
{
    const auto fields = vise::core::vehicle_handling_fields();
    CHECK(fields.size() == 18u);

    std::set<uint32_t> unique_hashes;
    for (const auto& f : fields) {
        CHECK(f.name != nullptr && std::strlen(f.name) > 0u);
        CHECK(f.min_value < f.max_value);
        CHECK(f.hash_ci == vise::core::joaat(f.name));
        CHECK(f.hash_cs == joaat_cs(f.name));
        CHECK(unique_hashes.insert(f.hash_ci).second);
        if (f.hash_cs != f.hash_ci)
            CHECK(unique_hashes.insert(f.hash_cs).second);
        CHECK(vise::core::find_vehicle_handling_field(f.hash_ci) == &f);
        CHECK(vise::core::find_vehicle_handling_field(f.hash_cs) == &f);
    }

    // Verified handling.meta exact hash for fInitialDriveMaxFlatVel.
    const auto* max_vel = vise::core::find_vehicle_handling_field(0x97148F7Fu);
    CHECK(max_vel != nullptr && std::string_view(max_vel->name) == "fInitialDriveMaxFlatVel");
    CHECK(vise::core::find_vehicle_handling_field(0u) == nullptr);
    CHECK(vise::core::find_vehicle_handling_field(0x12345678u) == nullptr);

    const uint8_t resolve_ok[] = {
        0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x76, 0x22, 0x70, 0xFF, 0x48, 0x85};
    const uint8_t c1e_ok[] = {
        0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D,
        0x00, 0x00, 0x04, 0x00, 0x75, 0x3A, 0x81, 0xE1};
    const uint8_t wheel_ok[] = {
        0x41, 0x89, 0xD0, 0x41, 0x8D, 0x40, 0xE2, 0x83, 0xF8, 0x15, 0x77, 0x21};
    const uint8_t height_ok[] = {
        0xC5, 0xFA, 0x11, 0x49, 0x48, 0xE9, 0xE6, 0xFC, 0xD1, 0x02};
    const uint8_t visual_ok[] = {
        0x56, 0x48, 0x83, 0xEC, 0x40, 0xC5, 0xF8, 0x29,
        0x7C, 0x24, 0x30, 0xC5, 0xF8, 0x29, 0x74, 0x24};
    uint8_t zeros[16]{};

    CHECK(vise::core::vehicle_handling_resolve_prologue_matches(resolve_ok, sizeof(resolve_ok)));
    CHECK(!vise::core::vehicle_handling_resolve_prologue_matches(zeros, sizeof(zeros)));
    CHECK(!vise::core::vehicle_handling_resolve_prologue_matches(resolve_ok, 4u));

    CHECK(vise::core::vehicle_ecs_c1e_prologue_matches(c1e_ok, sizeof(c1e_ok)));
    CHECK(!vise::core::vehicle_ecs_c1e_prologue_matches(zeros, sizeof(zeros)));
    CHECK(!vise::core::vehicle_ecs_c1e_prologue_matches(c1e_ok, 8u));

    CHECK(vise::core::vehicle_wheel_height_prologues_match(
        wheel_ok, sizeof(wheel_ok), height_ok, sizeof(height_ok), visual_ok, sizeof(visual_ok)));
    CHECK(!vise::core::vehicle_wheel_height_prologues_match(
        zeros, sizeof(zeros), height_ok, sizeof(height_ok), visual_ok, sizeof(visual_ok)));
}

void test_ecs_resolver_and_introspection()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    // Valid component resolution for veh1.
    const uintptr_t c10 = vise::core::resolve_vehicle_ecs_component(
        reinterpret_cast<uintptr_t>(&world.veh1), vise::core::vehicle_ecs_comp_c10,
        reinterpret_cast<uintptr_t>(&world.comps_per_entity),
        reinterpret_cast<uintptr_t>(&world.index_table_ptr),
        reinterpret_cast<uintptr_t>(&world.pools_ptr), &mock_read);
    CHECK(c10 == reinterpret_cast<uintptr_t>(world.comp_ptr(world.pool_c10, 0x100u, 0u)));

    // Absent C1E on veh2 returns 0.
    const uintptr_t missing_c1e = vise::core::resolve_vehicle_ecs_component(
        reinterpret_cast<uintptr_t>(&world.veh2), vise::core::vehicle_ecs_comp_c1e,
        reinterpret_cast<uintptr_t>(&world.comps_per_entity),
        reinterpret_cast<uintptr_t>(&world.index_table_ptr),
        reinterpret_cast<uintptr_t>(&world.pools_ptr), &mock_read);
    CHECK(missing_c1e == 0u);

    // Wrong entity type or ped ECS domain is rejected.
    FakeVehicle fake_ped{};
    fake_ped.bytes[vise::core::vehicle_entity_type_offset] = 3u;
    write_u32(fake_ped.bytes + vise::core::vehicle_ecs_handle_offset, 0x60001u);
    CHECK(vise::core::resolve_vehicle_ecs_component(
              reinterpret_cast<uintptr_t>(&fake_ped), vise::core::vehicle_ecs_comp_c10,
              reinterpret_cast<uintptr_t>(&world.comps_per_entity),
              reinterpret_cast<uintptr_t>(&world.index_table_ptr),
              reinterpret_cast<uintptr_t>(&world.pools_ptr), &mock_read) == 0u);

    vise::core::NativeRegistry registry;
    vise::core::VehicleHandlingNativesState state{};
    wire_state(world, registry, state);
    CHECK(vise::core::register_vehicle_handling_natives(registry, state) == VISE_OK);

    // Field count, hash-at, and name-at introspection.
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 18);
    }
    for (int32_t i = 0; i < 18; ++i) {
        vise::core::NativeCallContext hctx{};
        hctx.push_i32(i);
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_at_hash, hctx) == VISE_OK);
        const uint32_t hash = static_cast<uint32_t>(hctx.return_u64());
        CHECK(hash != 0u);

        char buf[64]{};
        vise::core::NativeCallContext nctx{};
        nctx.push_i32(i);
        nctx.push_ptr(buf);
        nctx.push_i32(static_cast<int32_t>(sizeof(buf)));
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_name_at_hash, nctx) == VISE_OK);
        const int32_t len = nctx.return_i32();
        CHECK(len > 0 && static_cast<std::size_t>(len) == std::strlen(buf));
        CHECK(vise::core::joaat(buf) == hash);
    }

    // Out-of-range and undersized buffer checks.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(-1);
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    {
        char tiny[4]{'x', 'x', 'x', 'x'};
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        ctx.push_ptr(tiny);
        ctx.push_i32(4);
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_name_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && tiny[0] == '\0');
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        ctx.push_ptr(nullptr);
        ctx.push_i32(32);
        CHECK(registry.invoke(vise::core::get_vehicle_handling_field_name_at_hash, ctx) ==
              VISE_ERR_INVALID_ARG);
    }
    g_world = nullptr;
}

void test_handling_get_set_reset_and_bounds()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(vise::core::vehicle_set_cheat_power_increase_hash,
                                   &fake_game_set_cheat_power, &world,
                                   "VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE") == VISE_OK);

    vise::core::VehicleHandlingNativesState state{};
    wire_state(world, registry, state);
    CHECK(vise::core::register_vehicle_handling_natives(registry, state) == VISE_OK);

    auto get_f32 = [&](uint64_t lo, uint64_t hi, uint32_t field, float& out_val) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        ctx.push_u64(field);
        CHECK(registry.invoke(vise::core::get_vehicle_handling_f32_hash, ctx) == VISE_OK);
        out_val = ctx.return_f32(1u);
        return ctx.return_u64(0u) != 0u;
    };
    auto set_f32 = [&](uint64_t lo, uint64_t hi, uint32_t field, float val) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        ctx.push_u64(field);
        ctx.push_f32(val);
        CHECK(registry.invoke(vise::core::set_vehicle_handling_f32_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto reset_field = [&](uint64_t lo, uint64_t hi, uint32_t field) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        ctx.push_u64(field);
        CHECK(registry.invoke(vise::core::reset_vehicle_handling_field_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    auto reset_all = [&](uint64_t lo, uint64_t hi) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        CHECK(registry.invoke(vise::core::reset_vehicle_handling_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };

    const uint32_t h_max_vel = vise::core::joaat("fInitialDriveMaxFlatVel");
    const uint32_t h_max_vel_cs = 0x97148F7Fu;
    const uint32_t h_top_pct = vise::core::joaat("fTopSpeedModifierPct");
    const uint32_t h_gravity = vise::core::joaat("fGravity");
    const uint32_t h_power = vise::core::joaat("fCheatPowerIncrease");
    const uint32_t h_cm0 = vise::core::joaat("fCustomSpeedMult0");
    const uint32_t h_cm1 = vise::core::joaat("fCustomSpeedMult1");
    const uint32_t h_nitro_cap = vise::core::joaat("fNitrousCapacity");
    const uint32_t h_dirt = vise::core::joaat("fExteriorDirtLevel");
    const uint32_t h_fl = vise::core::joaat("fSuspensionHeightFL");

    // 1. Shared CHandlingData baseline preservation across 2 vehicles.
    float val = 0.0f;
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_max_vel_cs, val));
    CHECK(std::fabs(val - 48.5f) < 1e-5f);
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_max_vel, 95.0f));
    CHECK(set_f32(world.veh2_lo, world.veh2_hi, h_max_vel, 120.0f));
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_max_vel, val) && std::fabs(val - 120.0f) < 1e-5f);
    // Resetting veh2 restores true original stock 48.5f, not 95.0f!
    CHECK(reset_field(world.veh2_lo, world.veh2_hi, h_max_vel));
    CHECK(get_f32(world.veh2_lo, world.veh2_hi, h_max_vel, val) && std::fabs(val - 48.5f) < 1e-5f);

    // 2. Reject NaN, Inf, and out-of-bounds values.
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_top_pct, std::numeric_limits<float>::quiet_NaN()));
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_top_pct, std::numeric_limits<float>::infinity()));
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_top_pct, -100.0f));
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_top_pct, 101.0f));
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_dirt, 1.5f));
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_dirt, -0.01f));
    CHECK(!set_f32(0u, 0u, h_gravity, 4.0f));

    // 3. Direct component fields & bounds edges.
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_top_pct, 100.0f));
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_gravity, 0.0f));
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_nitro_cap, 150.0f));
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_dirt, 0.0f));
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_top_pct, val) && std::fabs(val - 100.0f) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_gravity, val) && std::fabs(val) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_nitro_cap, val) && std::fabs(val - 150.0f) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_dirt, val) && std::fabs(val) < 1e-5f);

    // 4. Cheat power multiplier (inactive reads as 1.0f, write invokes game native, reset clears +0xD9).
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_power, val) && std::fabs(val - 1.0f) < 1e-5f);
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_power, 2.75f));
    CHECK(world.cheat_power_native_calls == 1);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_power, val) && std::fabs(val - 2.75f) < 1e-5f);
    CHECK(reset_field(world.veh1_lo, world.veh1_hi, h_power));
    CHECK(world.comp_ptr(world.pool_c0c, 0x120u, 0u)[vise::core::vehicle_c0c_cheat_power_active_offset] == 0u);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_power, val) && std::fabs(val - 1.0f) < 1e-5f);

    // 5. Custom speed multipliers share C11+0x3078 bit 1 and preserve neighbor bits (0x10).
    uint8_t* c11_flags =
        world.comp_ptr(world.pool_c11, 0x3100u, 0u) + vise::core::vehicle_c11_custom_speed_flags_offset;
    CHECK(*c11_flags == 0x10u);
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_cm0, 1.5f));
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_cm1, 1.8f));
    CHECK(*c11_flags == 0x12u);
    // Resetting Mult0 keeps bit 1 alive because Mult1 is still overridden.
    CHECK(reset_field(world.veh1_lo, world.veh1_hi, h_cm0));
    CHECK(*c11_flags == 0x12u);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_cm0, val) && std::fabs(val - 1.0f) < 1e-5f);
    // Resetting Mult1 clears bit 1 while preserving 0x10.
    CHECK(reset_field(world.veh1_lo, world.veh1_hi, h_cm1));
    CHECK(*c11_flags == 0x10u);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_cm1, val) && std::fabs(val - 1.0f) < 1e-5f);
    // Resetting an unmodified field returns false.
    CHECK(!reset_field(world.veh1_lo, world.veh1_hi, h_cm1));

    // 6. Per-wheel suspension height via C32 + verified height setters.
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_fl, val) && std::fabs(val - 0.01f) < 1e-5f);
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_fl, -0.08f));
    CHECK(world.wheel_runtime_calls == 1 && world.wheel_visual_calls == 1);
    // visual_total = authored (0.12) + value (-0.08) + secondary (0.03) = 0.07
    CHECK(std::fabs(world.last_visual_total - 0.07f) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_fl, val) && std::fabs(val - (-0.08f)) < 1e-5f);

    // Native lowered flag yields cleanly.
    write_u32(world.comp_ptr(world.pool_c32, 0x100u, 0u) + vise::core::vehicle_c32_flags_offset, 1u);
    CHECK(!set_f32(world.veh1_lo, world.veh1_hi, h_fl, -0.10f));
    write_u32(world.comp_ptr(world.pool_c32, 0x100u, 0u) + vise::core::vehicle_c32_flags_offset, 0u);

    // 7. _RESET_VEHICLE_HANDLING restores all remaining modified fields on veh1 in one call.
    CHECK(reset_all(world.veh1_lo, world.veh1_hi));
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_top_pct, val) && std::fabs(val) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_gravity, val) && std::fabs(val - 9.8f) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_nitro_cap, val) && std::fabs(val) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_dirt, val) && std::fabs(val - 0.15f) < 1e-5f);
    CHECK(get_f32(world.veh1_lo, world.veh1_hi, h_fl, val) && std::fabs(val - 0.01f) < 1e-5f);
    CHECK(std::fabs(read_f32_raw(world.shared_handling.data() +
                                 vise::core::vehicle_handling_max_flat_vel_offset) - 48.5f) < 1e-5f);
    // Already-stock reset is idempotent and returns true; invalid handle returns false.
    CHECK(reset_all(world.veh1_lo, world.veh1_hi));
    CHECK(!reset_all(0u, 0u));

    // 8. Recycled / relocated CHandlingData pointer safety: stale override is dropped without writing.
    CHECK(set_f32(world.veh1_lo, world.veh1_hi, h_max_vel, 77.0f));
    write_ptr(world.comp_ptr(world.pool_c10, 0x100u, 0u) + vise::core::vehicle_c10_handling_data_offset,
              world.alt_handling.data());
    CHECK(!reset_field(world.veh1_lo, world.veh1_hi, h_max_vel));
    // Old shared_handling stays untouched at 77.0f and alt_handling stays untouched at 62.0f.
    CHECK(std::fabs(read_f32_raw(world.shared_handling.data() +
                                 vise::core::vehicle_handling_max_flat_vel_offset) - 77.0f) < 1e-5f);
    CHECK(std::fabs(read_f32_raw(world.alt_handling.data() +
                                 vise::core::vehicle_handling_max_flat_vel_offset) - 62.0f) < 1e-5f);

    g_world = nullptr;
}

void test_mod_kit_introspection_natives()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::VehicleHandlingNativesState state{};
    wire_state(world, registry, state);
    CHECK(vise::core::register_vehicle_handling_natives(registry, state) == VISE_OK);

    // 1. Fitted mod kit hash from CVehicleModComponent+0x2E0.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_hash_hash, ctx) == VISE_OK);
        CHECK(static_cast<uint32_t>(ctx.return_u64()) == 0x2000u);
    }
    // Vehicle 2 lacks C1E component -> returns 0.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh2_lo);
        ctx.push_u64(world.veh2_hi);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_hash_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }

    // 2. Group count (2 dense groups; null middle slot skipped).
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x2000u);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 2);
    }
    // Missing kit returns 0 groups; zero kit hash returns -1.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x9999u);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0u);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }

    // 3. Item counts per group (skips null and valid==0 dead items).
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x2000u);
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_item_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 2);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x2000u);
        ctx.push_i32(1);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_item_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x2000u);
        ctx.push_i32(2);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_item_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }

    // 4. Item hashes per (group, item) index.
    auto item_hash = [&](uint32_t kit, int32_t grp, int32_t idx) -> uint32_t {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(kit);
        ctx.push_i32(grp);
        ctx.push_i32(idx);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_item_hash_hash, ctx) == VISE_OK);
        return static_cast<uint32_t>(ctx.return_u64());
    };
    CHECK(item_hash(0x2000u, 0, 0) == 0xAAAA1111u);
    CHECK(item_hash(0x2000u, 0, 1) == 0xAAAA2222u);
    CHECK(item_hash(0x2000u, 0, 2) == 0u);
    CHECK(item_hash(0x2000u, 1, 0) == 0xBBBB3333u);
    CHECK(item_hash(0x2000u, -1, 0) == 0u);
    CHECK(item_hash(0x2000u, 0, -1) == 0u);

    // 5. Lazy bind_mod_kit_catalog with native-build image_size >= 0x0B06D000 fails cleanly when unreadable.
    state.mod_kit_view = {};
    state.image_base = world.kit_arena.data();
    state.image_size = vise::core::kGameImageSize_1_0_2_1 + 0x374000u;
    state.coff_timestamp = vise::core::kGameCoffTimestamp_1_0_2_1;
    state.mod_kit_readable = [](const void*, std::size_t, void*) noexcept { return false; };
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x2000u);
        CHECK(registry.invoke(vise::core::get_vehicle_mod_kit_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }

    g_world = nullptr;
}

void test_thread_guard_and_disabled()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::VehicleHandlingNativesState state{};
    wire_state(world, registry, state);
    CHECK(vise::core::register_vehicle_handling_natives(registry, state) == VISE_OK);

    const std::array<uint64_t, 11> hashes = {{
        vise::core::get_vehicle_handling_f32_hash,
        vise::core::set_vehicle_handling_f32_hash,
        vise::core::reset_vehicle_handling_field_hash,
        vise::core::reset_vehicle_handling_hash,
        vise::core::get_vehicle_handling_field_count_hash,
        vise::core::get_vehicle_handling_field_at_hash,
        vise::core::get_vehicle_handling_field_name_at_hash,
        vise::core::get_vehicle_mod_kit_hash_hash,
        vise::core::get_vehicle_mod_kit_group_count_hash,
        vise::core::get_vehicle_mod_kit_item_count_hash,
        vise::core::get_vehicle_mod_kit_item_hash_hash,
    }};

    g_thread_ok = false;
    for (uint64_t h : hashes) {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(h, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;

    state.disabled.store(true, std::memory_order_release);
    for (uint64_t h : hashes) {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(h, ctx) == VISE_ERR_UNAVAILABLE);
    }

    g_world = nullptr;
}

} // namespace

int main()
{
    test_field_table_and_prologues();
    test_ecs_resolver_and_introspection();
    test_handling_get_set_reset_and_bounds();
    test_mod_kit_introspection_natives();
    test_thread_guard_and_disabled();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_vehicle_handling_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("vise_vehicle_handling_natives_tests ok\n");
    return 0;
}
