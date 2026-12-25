#include <vise/law_natives.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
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

template <typename T>
void write_field(std::vector<uint8_t>& buf, std::size_t offset, T value) noexcept
{
    std::memcpy(buf.data() + offset, &value, sizeof(T));
}

template <typename T>
T read_field(const std::vector<uint8_t>& buf, std::size_t offset) noexcept
{
    T value{};
    std::memcpy(&value, buf.data() + offset, sizeof(T));
    return value;
}

struct FakeLawWorld {
    std::vector<uint8_t> ped1 = std::vector<uint8_t>(0x100u, 0u);
    std::vector<uint8_t> ped_no_c4a = std::vector<uint8_t>(0x100u, 0u);
    std::vector<uint8_t> c4a1 = std::vector<uint8_t>(0xCD00u, 0u);
    std::vector<uint8_t> incident_non_law = std::vector<uint8_t>(0x3000u, 0u);
    std::vector<uint8_t> incident_law_a = std::vector<uint8_t>(0x3000u, 0u);
    std::vector<uint8_t> incident_law_b = std::vector<uint8_t>(0x3000u, 0u);
    std::vector<uint8_t> incident_inactive = std::vector<uint8_t>(0x3000u, 0u);

    int32_t max_wanted_level = 6;
    uintptr_t dummy_incident_pool = 0u;

    std::map<std::pair<uint64_t, uint64_t>, uintptr_t> guid_to_ped;
    std::map<uint32_t, uintptr_t> ecs_to_c4a;
    std::map<uint32_t, std::pair<uintptr_t, bool>> handle_to_incident; // handle -> (ptr, inactive)
    std::set<uintptr_t> poisoned_reads;
    std::set<uintptr_t> poisoned_writes;

    bool fault_resolve_ped = false;
    bool fault_get_c4a = false;
    bool fault_resolve_incident = false;
    bool saw_include_inactive_true = false;
    int fault_callbacks = 0;

    static constexpr uint64_t kPed1Lo = 0x1111000000000001ull;
    static constexpr uint64_t kPed1Hi = 0x2222000000000001ull;
    static constexpr uint64_t kPedNoC4ALo = 0x1111000000000002ull;
    static constexpr uint64_t kPedNoC4AHi = 0x2222000000000002ull;
    static constexpr uint64_t kPedUnknownLo = 0x9999000000000009ull;
    static constexpr uint64_t kPedUnknownHi = 0xAAAA000000000009ull;

    static constexpr uint32_t kEcsHandle1 = 0x00060012u;
    static constexpr uint32_t kEcsHandleNoC4A = 0x00060099u;

    static constexpr uint32_t kIncHandleNonLaw = 0x00020001u;
    static constexpr uint32_t kIncHandleLawA = 0x00020002u;
    static constexpr uint32_t kIncHandleLawB = 0x00020003u;
    static constexpr uint32_t kIncHandleInactive = 0x00020004u;

    void init()
    {
        write_field<uint32_t>(ped1, vise::core::law_ped_ecs_handle_offset, kEcsHandle1);
        write_field<uint32_t>(ped_no_c4a, vise::core::law_ped_ecs_handle_offset, kEcsHandleNoC4A);

        write_field<uint32_t>(c4a1, vise::core::law_c4a_flags_offset, 0xA0000001u);
        write_field<int32_t>(c4a1, vise::core::law_c4a_wanted_level_offset, 4);
        write_field<int32_t>(c4a1, vise::core::law_c4a_wanted_score_offset, 3750);
        write_field<uint8_t>(c4a1, vise::core::law_c4a_num_pursuers_offset, 17u);
        write_field<int32_t>(c4a1, vise::core::law_c4a_threat_state_offset, 3);

        write_field<int32_t>(incident_non_law, vise::core::law_incident_type_offset, 2);
        write_field<int32_t>(incident_non_law, vise::core::law_incident_id_offset, 101);

        write_field<int32_t>(incident_law_a, vise::core::law_incident_type_offset,
                             vise::core::law_incident_type_law);
        write_field<int32_t>(incident_law_a, vise::core::law_incident_id_offset, 4242);

        write_field<int32_t>(incident_law_b, vise::core::law_incident_type_offset,
                             vise::core::law_incident_type_law);
        write_field<int32_t>(incident_law_b, vise::core::law_incident_id_offset, 7777);

        write_field<int32_t>(incident_inactive, vise::core::law_incident_type_offset,
                             vise::core::law_incident_type_law);
        write_field<int32_t>(incident_inactive, vise::core::law_incident_id_offset, 9001);

        guid_to_ped[{kPed1Lo, kPed1Hi}] = reinterpret_cast<uintptr_t>(ped1.data());
        guid_to_ped[{kPedNoC4ALo, kPedNoC4AHi}] = reinterpret_cast<uintptr_t>(ped_no_c4a.data());
        ecs_to_c4a[kEcsHandle1] = reinterpret_cast<uintptr_t>(c4a1.data());

        handle_to_incident[kIncHandleNonLaw] = {reinterpret_cast<uintptr_t>(incident_non_law.data()),
                                                false};
        handle_to_incident[kIncHandleLawA] = {reinterpret_cast<uintptr_t>(incident_law_a.data()),
                                              false};
        handle_to_incident[kIncHandleLawB] = {reinterpret_cast<uintptr_t>(incident_law_b.data()),
                                              false};
        handle_to_incident[kIncHandleInactive] = {
            reinterpret_cast<uintptr_t>(incident_inactive.data()), true};
    }
};

FakeLawWorld* g_world = nullptr;
bool g_thread_ok = true;

bool mock_thread_ready() noexcept { return g_thread_ok; }

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (!g_world || !dst || size == 0u || addr < 0x10000u)
        return false;
    for (const uintptr_t bad : g_world->poisoned_reads) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
    return true;
}

bool mock_write(uintptr_t addr, const void* src, std::size_t size) noexcept
{
    if (!g_world || !src || size == 0u || addr < 0x10000u)
        return false;
    for (const uintptr_t bad : g_world->poisoned_writes) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(reinterpret_cast<void*>(addr), src, size);
    return true;
}

void trigger_hardware_fault()
{
    // Trigger a real hardware SIGSEGV/AV without tripping UBSan's null-pointer check.
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
}

uintptr_t mock_resolve_ped(const uint64_t* scr_guid_16b)
{
    if (!g_world || !scr_guid_16b)
        return 0u;
    if (g_world->fault_resolve_ped)
        trigger_hardware_fault();
    const auto it = g_world->guid_to_ped.find({scr_guid_16b[0], scr_guid_16b[1]});
    return it != g_world->guid_to_ped.end() ? it->second : 0u;
}

uintptr_t mock_get_c4a(uint32_t ecs_handle)
{
    if (!g_world)
        return 0u;
    if (g_world->fault_get_c4a)
        trigger_hardware_fault();
    const auto it = g_world->ecs_to_c4a.find(ecs_handle);
    return it != g_world->ecs_to_c4a.end() ? it->second : 0u;
}

uintptr_t mock_resolve_incident(uint32_t handle, bool include_inactive)
{
    if (!g_world)
        return 0u;
    if (include_inactive)
        g_world->saw_include_inactive_true = true;
    if (g_world->fault_resolve_incident)
        trigger_hardware_fault();
    const auto it = g_world->handle_to_incident.find(handle);
    if (it == g_world->handle_to_incident.end())
        return 0u;
    if (it->second.second && !include_inactive)
        return 0u;
    return it->second.first;
}

void mock_on_fault(const char*, const void*, const vise::core::FaultReport&) noexcept
{
    if (g_world)
        ++g_world->fault_callbacks;
}

void bind_state(vise::core::LawNativesState& state, FakeLawWorld& world)
{
    state.game = {};
    state.game.max_wanted_level_addr = reinterpret_cast<uintptr_t>(&world.max_wanted_level);
    state.game.incident_pool_addr = reinterpret_cast<uintptr_t>(&world.dummy_incident_pool);
    state.game.resolve_ped = &mock_resolve_ped;
    state.game.get_c4a = &mock_get_c4a;
    state.game.resolve_incident = &mock_resolve_incident;
    state.thread_ready = &mock_thread_ready;
    state.read_bytes = &mock_read;
    state.write_bytes = &mock_write;
    state.on_fault = &mock_on_fault;
    state.disabled.store(false, std::memory_order_release);
}

void test_resolve_and_image_bounds()
{
    vise::core::LawNativesGame game{};

    // Reject null, low base, undersized image, and address overflow.
    CHECK(!vise::core::resolve_law_natives(0u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_law_natives(0x1000u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_law_natives(0x140000000ull, 0x0B06CFFFu, game));
    CHECK(!vise::core::resolve_law_natives(0x140000000ull, 0x0A000000u, game));
    CHECK(!vise::core::resolve_law_natives(
        (std::numeric_limits<uintptr_t>::max)() - 0x1000u, 0x0B06D000u, game));

    // Accept stock 1.0.2.1 image_size (0x0B06D000).
    CHECK(vise::core::resolve_law_natives(0x140000000ull, 0x0B06D000u, game));
    CHECK(game.image_base == 0x140000000ull);
    CHECK(game.image_size == 0x0B06D000u);
    CHECK(game.max_wanted_level_addr == 0x140000000ull + vise::core::law_max_wanted_level_rva);
    CHECK(game.incident_pool_addr == 0x140000000ull + vise::core::law_incident_pool_rva);
    CHECK(reinterpret_cast<uintptr_t>(game.resolve_ped) ==
          0x140000000ull + vise::core::law_resolve_ped_rva);
    CHECK(reinterpret_cast<uintptr_t>(game.get_c4a) ==
          0x140000000ull + vise::core::law_cped_ecs_c4a_getter_rva);
    CHECK(reinterpret_cast<uintptr_t>(game.resolve_incident) ==
          0x140000000ull + vise::core::law_resolve_incident_handle_rva);

    // Accept native builds with extended image_size (> 0x0B06D000).
    constexpr uint32_t kNativeExtendedImageSize = 0x0D06D000u;
    CHECK(vise::core::resolve_law_natives(0x7FF600000000ull, kNativeExtendedImageSize, game));
    CHECK(game.image_size == kNativeExtendedImageSize);
    CHECK(game.max_wanted_level_addr ==
          0x7FF600000000ull + vise::core::law_max_wanted_level_rva);
}

void test_flag_bit_whitelist()
{
    CHECK(!vise::core::law_flag_bit_is_verified(-100));
    CHECK(!vise::core::law_flag_bit_is_verified(-1));
    CHECK(!vise::core::law_flag_bit_is_verified(32));
    CHECK(!vise::core::law_flag_bit_is_verified(64));

    int allowed_count = 0;
    for (int32_t bit = 0; bit < 32; ++bit) {
        const bool in_table =
            std::find(vise::core::law_verified_flag_bits.begin(),
                      vise::core::law_verified_flag_bits.end(), bit) !=
            vise::core::law_verified_flag_bits.end();
        CHECK(vise::core::law_flag_bit_is_verified(bit) == in_table);
        if (in_table)
            ++allowed_count;
    }
    CHECK(allowed_count == 12);
}

void test_ped_state_flags_threat_and_max_wanted()
{
    FakeLawWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::LawNativesState state{};
    bind_state(state, world);
    CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);
    CHECK(vise::core::register_law_natives(registry, state) == VISE_ERR_ALREADY_REGISTERED);

    // 1. Valid ped state (wanted_level=4, wanted_score=3750, num_pursuers=17).
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(FakeLawWorld::kPed1Lo);
        ctx.push_u64(FakeLawWorld::kPed1Hi);
        CHECK(registry.invoke(vise::core::law_get_ped_state_hash, ctx) == VISE_OK);
        CHECK(ctx.return_count == 4u);
        CHECK(ctx.return_u64(0u) == 1u);
        CHECK(ctx.return_i32(1u) == 4);
        CHECK(ctx.return_i32(2u) == 3750);
        CHECK(ctx.return_i32(3u) == 17);
    }

    // 1b. High uint8 pursuer count (250) zero-extends properly to i32.
    write_field<uint8_t>(world.c4a1, vise::core::law_c4a_num_pursuers_offset, 250u);
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(FakeLawWorld::kPed1Lo);
        ctx.push_u64(FakeLawWorld::kPed1Hi);
        CHECK(registry.invoke(vise::core::law_get_ped_state_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == 1u);
        CHECK(ctx.return_i32(3u) == 250);
    }

    // 1c. Invalid / unknown / no-C4A ped handles return (false, 0, 0, 0).
    for (const auto [lo, hi] : std::array<std::pair<uint64_t, uint64_t>, 3>{{
             {0u, 0u},
             {FakeLawWorld::kPedUnknownLo, FakeLawWorld::kPedUnknownHi},
             {FakeLawWorld::kPedNoC4ALo, FakeLawWorld::kPedNoC4AHi},
         }}) {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        CHECK(registry.invoke(vise::core::law_get_ped_state_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == 0u);
        CHECK(ctx.return_i32(1u) == 0);
        CHECK(ctx.return_i32(2u) == 0);
        CHECK(ctx.return_i32(3u) == 0);
    }

    // 2. _LAW_GET_PED_FLAGS and _LAW_SET_PED_FLAG across all 12 allowed and 20 rejected bits.
    const uint32_t sentinel_unverified_bits = 0xA0000001u; // bits 0, 29, 31 (outside allowed mask)
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_flags_offset, sentinel_unverified_bits);

    auto get_flags = [&](uint64_t lo, uint64_t hi, bool& found_out) -> uint32_t {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        CHECK(registry.invoke(vise::core::law_get_ped_flags_hash, ctx) == VISE_OK);
        found_out = ctx.return_u64(0u) != 0u;
        return static_cast<uint32_t>(ctx.return_u64(1u));
    };

    auto set_flag = [&](uint64_t lo, uint64_t hi, int32_t bit, bool enable) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        ctx.push_i32(bit);
        ctx.push_u64(enable ? 1u : 0u);
        CHECK(registry.invoke(vise::core::law_set_ped_flag_hash, ctx) == VISE_OK);
        return ctx.return_u64(0u) != 0u;
    };

    bool found = false;
    CHECK(get_flags(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, found) ==
          sentinel_unverified_bits);
    CHECK(found);

    // Every verified bit sets and clears cleanly without disturbing other bits.
    for (const int32_t bit : vise::core::law_verified_flag_bits) {
        const uint32_t mask = 1u << static_cast<uint32_t>(bit);
        CHECK(set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, bit, true));
        CHECK(get_flags(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, found) ==
              (sentinel_unverified_bits | mask));
        CHECK(found);

        CHECK(set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, bit, false));
        CHECK(get_flags(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, found) ==
              sentinel_unverified_bits);
        CHECK(found);
    }

    // Set all 12 verified bits simultaneously.
    for (const int32_t bit : vise::core::law_verified_flag_bits) {
        CHECK(set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, bit, true));
    }
    CHECK(get_flags(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, found) ==
          (sentinel_unverified_bits | vise::core::law_allowed_flags_mask));

    // Every unverified bit in 0..31 plus out-of-range indices is strictly rejected.
    const uint32_t snapshot_before_reject =
        read_field<uint32_t>(world.c4a1, vise::core::law_c4a_flags_offset);
    for (int32_t bit = -2; bit <= 35; ++bit) {
        if (vise::core::law_flag_bit_is_verified(bit))
            continue;
        CHECK(!set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, bit, true));
        CHECK(!set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, bit, false));
    }
    CHECK(read_field<uint32_t>(world.c4a1, vise::core::law_c4a_flags_offset) ==
          snapshot_before_reject);

    // Invalid ped and poisoned write fail cleanly.
    CHECK(!set_flag(0u, 0u, 4, true));
    CHECK(!set_flag(FakeLawWorld::kPedNoC4ALo, FakeLawWorld::kPedNoC4AHi, 4, true));
    CHECK(get_flags(FakeLawWorld::kPedUnknownLo, FakeLawWorld::kPedUnknownHi, found) == 0u);
    CHECK(!found);

    const uintptr_t flags_addr =
        reinterpret_cast<uintptr_t>(world.c4a1.data()) + vise::core::law_c4a_flags_offset;
    world.poisoned_writes.insert(flags_addr);
    CHECK(!set_flag(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi, 4, false));
    world.poisoned_writes.clear();

    // 3. _LAW_GET_MAX_WANTED (0..6 valid; out-of-range / unreadable -> -1).
    auto get_max_wanted = [&]() -> int32_t {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::law_get_max_wanted_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    for (int32_t lvl = 0; lvl <= 6; ++lvl) {
        world.max_wanted_level = lvl;
        CHECK(get_max_wanted() == lvl);
    }
    world.max_wanted_level = 7;
    CHECK(get_max_wanted() == -1);
    world.max_wanted_level = -2;
    CHECK(get_max_wanted() == -1);
    world.max_wanted_level = 5;
    world.poisoned_reads.insert(reinterpret_cast<uintptr_t>(&world.max_wanted_level));
    CHECK(get_max_wanted() == -1);
    world.poisoned_reads.clear();

    // 4. _LAW_GET_THREAT_STATE.
    auto get_threat = [&](uint64_t lo, uint64_t hi) -> int32_t {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        CHECK(registry.invoke(vise::core::law_get_threat_state_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    CHECK(get_threat(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 3);
    write_field<int32_t>(world.c4a1, vise::core::law_c4a_threat_state_offset, 0);
    CHECK(get_threat(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 0);
    CHECK(get_threat(0u, 0u) == -1);
    CHECK(get_threat(FakeLawWorld::kPedUnknownLo, FakeLawWorld::kPedUnknownHi) == -1);
    CHECK(get_threat(FakeLawWorld::kPedNoC4ALo, FakeLawWorld::kPedNoC4AHi) == -1);

    g_world = nullptr;
}

void test_incident_resolution_filtering()
{
    FakeLawWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::LawNativesState state{};
    bind_state(state, world);
    CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);

    auto get_incident_id = [&](uint64_t lo, uint64_t hi) -> int32_t {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        CHECK(registry.invoke(vise::core::law_get_ped_incident_id_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };

    // All slots zero -> 0.
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 0);

    // Invalid handle sentinel 0x1FFFF in all slots -> 0.
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot0_offset,
                          vise::core::law_invalid_incident_handle);
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot1_offset,
                          vise::core::law_invalid_incident_handle);
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot2_offset,
                          vise::core::law_invalid_incident_handle);
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 0);

    // Slot 0 = non-law incident (+0x2B58 == 2), Slot 1 = inactive law incident -> both skipped -> 0.
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot0_offset,
                          FakeLawWorld::kIncHandleNonLaw);
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot1_offset,
                          FakeLawWorld::kIncHandleInactive);
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot2_offset, 0u);
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 0);
    CHECK(!world.saw_include_inactive_true);

    // Slot 0 = non-law, Slot 1 = inactive, Slot 2 (+0x5AB0) = active law incident (id 7777) -> 7777.
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot2_offset,
                          FakeLawWorld::kIncHandleLawB);
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 7777);

    // Slot 0 = non-law, Slot 1 (+0x58D0) = active law incident (id 4242) -> 4242 takes priority over slot 2.
    write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot1_offset,
                          FakeLawWorld::kIncHandleLawA);
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 4242);

    // Poisoned incident type read skips slot 1 and falls through to slot 2 (7777).
    world.poisoned_reads.insert(reinterpret_cast<uintptr_t>(world.incident_law_a.data()) +
                                vise::core::law_incident_type_offset);
    CHECK(get_incident_id(FakeLawWorld::kPed1Lo, FakeLawWorld::kPed1Hi) == 7777);
    world.poisoned_reads.clear();

    // Invalid ped -> 0.
    CHECK(get_incident_id(0u, 0u) == 0);
    CHECK(get_incident_id(FakeLawWorld::kPedUnknownLo, FakeLawWorld::kPedUnknownHi) == 0);
    CHECK(!world.saw_include_inactive_true);

    g_world = nullptr;
}

void test_thread_ready_and_fault_guard_latch()
{
    // 1. Off-thread guard returns VISE_ERR_UNAVAILABLE on all 6 natives.
    {
        FakeLawWorld world{};
        world.init();
        g_world = &world;

        vise::core::NativeRegistry registry;
        vise::core::LawNativesState state{};
    bind_state(state, world);
        CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);

        g_thread_ok = false;
        const std::array<uint64_t, 6> all_hashes = {
            vise::core::law_get_ped_state_hash,
            vise::core::law_get_ped_flags_hash,
            vise::core::law_set_ped_flag_hash,
            vise::core::law_get_max_wanted_hash,
            vise::core::law_get_threat_state_hash,
            vise::core::law_get_ped_incident_id_hash,
        };
        for (const uint64_t hash : all_hashes) {
            vise::core::NativeCallContext ctx{};
            ctx.push_u64(FakeLawWorld::kPed1Lo);
            ctx.push_u64(FakeLawWorld::kPed1Hi);
            ctx.push_i32(4);
            ctx.push_u64(1u);
            CHECK(registry.invoke(hash, ctx) == VISE_ERR_UNAVAILABLE);
        }
        g_thread_ok = true;
        g_world = nullptr;
    }

    // 2. Fault inside resolve_ped latches disabled=true and invokes on_fault.
    {
        FakeLawWorld world{};
        world.init();
        world.fault_resolve_ped = true;
        g_world = &world;

        vise::core::NativeRegistry registry;
        vise::core::LawNativesState state{};
    bind_state(state, world);
        CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);

        vise::core::NativeCallContext ctx{};
        ctx.push_u64(FakeLawWorld::kPed1Lo);
        ctx.push_u64(FakeLawWorld::kPed1Hi);
        CHECK(registry.invoke(vise::core::law_get_ped_state_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == 0u);
        CHECK(world.fault_callbacks == 1);
        CHECK(state.disabled.load(std::memory_order_acquire));

        // Subsequent calls fail closed with VISE_ERR_UNAVAILABLE.
        vise::core::NativeCallContext ctx2{};
        CHECK(registry.invoke(vise::core::law_get_max_wanted_hash, ctx2) == VISE_ERR_UNAVAILABLE);
        g_world = nullptr;
    }

    // 3. Fault inside get_c4a latches disabled=true.
    {
        FakeLawWorld world{};
        world.init();
        world.fault_get_c4a = true;
        g_world = &world;

        vise::core::NativeRegistry registry;
        vise::core::LawNativesState state{};
    bind_state(state, world);
        CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);

        vise::core::NativeCallContext ctx{};
        ctx.push_u64(FakeLawWorld::kPed1Lo);
        ctx.push_u64(FakeLawWorld::kPed1Hi);
        CHECK(registry.invoke(vise::core::law_get_threat_state_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
        CHECK(world.fault_callbacks == 1);
        CHECK(state.disabled.load(std::memory_order_acquire));
        g_world = nullptr;
    }

    // 4. Fault inside resolve_incident latches disabled=true.
    {
        FakeLawWorld world{};
        world.init();
        write_field<uint32_t>(world.c4a1, vise::core::law_c4a_incident_slot0_offset,
                              FakeLawWorld::kIncHandleLawA);
        world.fault_resolve_incident = true;
        g_world = &world;

        vise::core::NativeRegistry registry;
        vise::core::LawNativesState state{};
    bind_state(state, world);
        CHECK(vise::core::register_law_natives(registry, state) == VISE_OK);

        vise::core::NativeCallContext ctx{};
        ctx.push_u64(FakeLawWorld::kPed1Lo);
        ctx.push_u64(FakeLawWorld::kPed1Hi);
        CHECK(registry.invoke(vise::core::law_get_ped_incident_id_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
        CHECK(world.fault_callbacks == 1);
        CHECK(state.disabled.load(std::memory_order_acquire));
        g_world = nullptr;
    }
}

void test_default_guarded_read_and_write()
{
    uint32_t out = 0xDEADBEEFu;
    CHECK(!vise::core::default_law_read(0u, &out, sizeof(out)));
    CHECK(!vise::core::default_law_read(0x1234u, &out, sizeof(out)));
    CHECK(!vise::core::default_law_write(0u, &out, sizeof(out)));
    CHECK(!vise::core::default_law_write(0x1234u, &out, sizeof(out)));

    uint32_t target = 0x11223344u;
    CHECK(vise::core::default_law_read(reinterpret_cast<uintptr_t>(&target), &out, sizeof(out)));
    CHECK(out == 0x11223344u);

    const uint32_t replacement = 0x55667788u;
    CHECK(vise::core::default_law_write(reinterpret_cast<uintptr_t>(&target), &replacement,
                                        sizeof(replacement)));
    CHECK(target == 0x55667788u);
}

} // namespace

int main()
{
    test_resolve_and_image_bounds();
    test_flag_bit_whitelist();
    test_ped_state_flags_threat_and_max_wanted();
    test_incident_resolution_filtering();
    test_thread_ready_and_fault_guard_latch();
    test_default_guarded_read_and_write();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_law_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
