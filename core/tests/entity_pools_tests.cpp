#include <vise/entity_pools.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <thread>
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

struct alignas(16) FakeEntitySlot {
    uint8_t bytes[0x110]{};
};

void write_entity_fields(uint8_t* dst,
                         uintptr_t vtable,
                         uintptr_t archetype,
                         uint8_t ent_type,
                         float world_x,
                         float world_y,
                         float world_z) noexcept
{
    std::memset(dst, 0, 0x80u);
    std::memcpy(dst + vise::core::entity_vtable_offset, &vtable, sizeof(vtable));
    std::memcpy(dst + vise::core::entity_archetype_offset, &archetype, sizeof(archetype));
    dst[vise::core::entity_type_offset] = ent_type;

    const auto sx = static_cast<int16_t>(std::floor(world_x / vise::core::entity_pool_sector_size));
    const auto sy = static_cast<int16_t>(std::floor(world_y / vise::core::entity_pool_sector_size));
    const float lx = world_x - vise::core::entity_pool_sector_size * static_cast<float>(sx);
    const float ly = world_y - vise::core::entity_pool_sector_size * static_cast<float>(sy);
    const float lz = world_z;
    const uint32_t sector = (static_cast<uint32_t>(static_cast<uint16_t>(sy)) << 16u) |
                            static_cast<uint32_t>(static_cast<uint16_t>(sx));
    std::memcpy(dst + vise::core::entity_packed_pos_offset, &lx, sizeof(lx));
    std::memcpy(dst + vise::core::entity_packed_pos_offset + 4u, &ly, sizeof(ly));
    std::memcpy(dst + vise::core::entity_packed_pos_offset + 8u, &lz, sizeof(lz));
    std::memcpy(dst + vise::core::entity_packed_sector_offset, &sector, sizeof(sector));
}

struct FakePoolArena {
    std::vector<uint8_t> storage;
    std::vector<uint32_t> slots;
    vise::core::RawEntityPoolHeader header{};
    uintptr_t header_ptr = 0u;

    void init(uint32_t capacity, uint32_t stride)
    {
        storage.assign(static_cast<std::size_t>(capacity) * stride, 0u);
        slots.assign(capacity, 0x0001FFFEu); // free sentinel
        header = {};
        header.storage = reinterpret_cast<uintptr_t>(storage.data());
        header.stride = stride;
        header.capacity = capacity;
        header.used = 0u;
        header.free_head = 0u;
        header.slots = reinterpret_cast<uintptr_t>(slots.data());
        header.mask = vise::core::entity_pool_index_mask;
        header_ptr = reinterpret_cast<uintptr_t>(&header);
    }

    uintptr_t entity_addr(uint32_t idx) const noexcept
    {
        return header.storage + static_cast<uintptr_t>(idx) * header.stride;
    }

    uint8_t* entity_bytes(uint32_t idx) noexcept
    {
        return storage.data() + static_cast<std::size_t>(idx) * header.stride;
    }

    void occupy(uint32_t idx, uint32_t gen) noexcept
    {
        slots[idx] = ((gen & 0x3FFu) << 17u) | vise::core::entity_pool_index_mask;
        ++header.used;
    }
};

struct FakeWorld {
    // Fake image buffer holding vtables and dummy executable code slots.
    alignas(16) std::array<uintptr_t, 4> valid_vtable{};
    alignas(16) std::array<uintptr_t, 4> bad_exec_vtable{};
    uint64_t dummy_code = 0x9090909090909090ull;
    uint64_t dummy_non_exec = 0x1111111111111111ull;
    uint64_t dummy_archetype = 0xABCDEF0123456789ull;

    FakePoolArena peds;
    FakePoolArena vehicles;
    FakePoolArena objects;

    std::map<uintptr_t, vise::core::EntityPoolHandle> ptr_to_guid;
    std::map<std::pair<uint64_t, uint64_t>, uintptr_t> guid_to_ptr;
    std::set<uintptr_t> poisoned_addrs;
    bool allow_all_exec = true;
    bool fault_on_to_guid = false;
    int fault_callbacks = 0;

    void init()
    {
        valid_vtable[0] = reinterpret_cast<uintptr_t>(&dummy_code);
        valid_vtable[1] = reinterpret_cast<uintptr_t>(&dummy_code);
        bad_exec_vtable[0] = reinterpret_cast<uintptr_t>(&dummy_non_exec);
        bad_exec_vtable[1] = reinterpret_cast<uintptr_t>(&dummy_non_exec);
        peds.init(16u, 0x100u);
        vehicles.init(12u, 0x100u);
        objects.init(24u, 0x110u);
    }

    vise::core::EntityPoolHandle bind_entity(FakePoolArena& arena,
                                             uint32_t idx,
                                             uint32_t gen,
                                             uint8_t ent_type,
                                             float x,
                                             float y,
                                             float z,
                                             uint64_t guid_lo,
                                             uint64_t guid_hi,
                                             uintptr_t vtable_override = 0u,
                                             bool register_reverse = true)
    {
        arena.occupy(idx, gen);
        const uintptr_t vt =
            vtable_override != 0u ? vtable_override : reinterpret_cast<uintptr_t>(valid_vtable.data());
        write_entity_fields(arena.entity_bytes(idx), vt,
                            reinterpret_cast<uintptr_t>(&dummy_archetype), ent_type, x, y, z);
        const uintptr_t addr = arena.entity_addr(idx);
        const vise::core::EntityPoolHandle handle{guid_lo, guid_hi};
        ptr_to_guid[addr] = handle;
        if (register_reverse)
            guid_to_ptr[{guid_lo, guid_hi}] = addr;
        return handle;
    }
};

FakeWorld* g_world = nullptr;
bool g_thread_ok = true;

bool mock_thread_ready() noexcept { return g_thread_ok; }

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (!g_world || !dst || size == 0u || addr < 0x10000u)
        return false;
    for (const uintptr_t bad : g_world->poisoned_addrs) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);
    return true;
}

bool mock_is_exec(uintptr_t addr) noexcept
{
    if (!g_world)
        return false;
    if (addr == reinterpret_cast<uintptr_t>(&g_world->dummy_non_exec))
        return false;
    return g_world->allow_all_exec && addr == reinterpret_cast<uintptr_t>(&g_world->dummy_code);
}

void mock_entity_to_guid(void* entity, vise::core::EntityPoolHandle* out, int mode)
{
    if (!out)
        return;
    *out = {};
    if (!g_world || mode != 2)
        return;
    if (g_world->fault_on_to_guid) {
        // Trigger a real hardware SIGSEGV/AV without tripping UBSan's null-pointer check.
        const volatile uintptr_t addr = 0x40u;
        *reinterpret_cast<volatile int*>(addr) = 1;
    }
    const auto it = g_world->ptr_to_guid.find(reinterpret_cast<uintptr_t>(entity));
    if (it != g_world->ptr_to_guid.end())
        *out = it->second;
}

uintptr_t mock_resolve_guid(const vise::core::EntityPoolHandle* guid)
{
    if (!g_world || !guid)
        return 0u;
    const auto it = g_world->guid_to_ptr.find({guid->lo, guid->hi});
    return it != g_world->guid_to_ptr.end() ? it->second : 0u;
}

void mock_on_fault(const char*, const void*, const vise::core::FaultReport&) noexcept
{
    if (g_world)
        ++g_world->fault_callbacks;
}

void test_resolve_and_native_build_image_size()
{
    vise::core::EntityPoolsGame game{};

    // Reject null / small base and undersized images (< 0x0B06D000).
    CHECK(!vise::core::resolve_entity_pools(0u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_entity_pools(0x1000u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_entity_pools(0x140000000ull, 0x0B06CFFFu, game));
    CHECK(!vise::core::resolve_entity_pools(0x140000000ull, 0x0A000000u, game));
    CHECK(!vise::core::resolve_entity_pools(
        (std::numeric_limits<uintptr_t>::max)() - 0x1000u, 0x0B06D000u, game));

    // Accept stock 1.0.2.1 image_size (0x0B06D000).
    CHECK(vise::core::resolve_entity_pools(0x140000000ull, 0x0B06D000u, game));
    CHECK(game.image_base == 0x140000000ull);
    CHECK(game.image_size == 0x0B06D000u);
    CHECK(game.ped_pool_ptr_addr == 0x140000000ull + vise::core::entity_pool_ped_ptr_rva);
    CHECK(game.vehicle_pool_ptr_addr == 0x140000000ull + vise::core::entity_pool_vehicle_ptr_rva);
    CHECK(game.object_pool_ptr_addr == 0x140000000ull + vise::core::entity_pool_object_ptr_rva);
    CHECK(reinterpret_cast<uintptr_t>(game.entity_to_guid) ==
          0x140000000ull + vise::core::entity_to_guid_rva);
    CHECK(reinterpret_cast<uintptr_t>(game.resolve_guid) ==
          0x140000000ull + vise::core::entity_guid_lookup_rva);

    // Accept native builds with extended image_size (> 0x0B06D000, e.g. +32 MiB appended sections).
    constexpr uint32_t kNativeExtendedImageSize = 0x0D06D000u;
    CHECK(vise::core::resolve_entity_pools(0x7FF600000000ull, kNativeExtendedImageSize, game));
    CHECK(game.image_size == kNativeExtendedImageSize);
    CHECK(game.vehicle_pool_ptr_addr ==
          0x7FF600000000ull + vise::core::entity_pool_vehicle_ptr_rva);
}

void test_handle_encoding_and_packed_coords()
{
    using namespace vise::core;

    // Slot occupancy: (~slot_state & mask) == 0.
    CHECK(pool_slot_is_occupied(0x0003FFFFu, entity_pool_index_mask));
    CHECK(pool_slot_is_occupied(0x07FFFFFFu, entity_pool_index_mask));
    CHECK(!pool_slot_is_occupied(0x0001FFFEu, entity_pool_index_mask));
    CHECK(!pool_slot_is_occupied(0x00000000u, entity_pool_index_mask));
    CHECK(!pool_slot_is_occupied(0x0001FFFFu, 0u));

    // Pool handle encode + generation matching.
    const uint32_t slot_state = (0x15Au << 17u) | entity_pool_index_mask;
    const uint32_t h = encode_pool_handle(42u, slot_state);
    CHECK((h & entity_pool_index_mask) == 42u);
    CHECK(pool_handle_matches_slot(h, 600u, slot_state, entity_pool_index_mask));
    CHECK(!pool_handle_matches_slot(h, 40u, slot_state, entity_pool_index_mask)); // idx >= capacity
    // Stale generation mismatch.
    const uint32_t next_gen_state = (0x15Bu << 17u) | entity_pool_index_mask;
    CHECK(!pool_handle_matches_slot(h, 600u, next_gen_state, entity_pool_index_mask));
    // Freed slot mismatch.
    CHECK(!pool_handle_matches_slot(h, 600u, (0x15Au << 17u) | 0x1FFFEu, entity_pool_index_mask));

    // 16B scrGuid sanity checks (reject zero and all-ones lanes).
    CHECK(!entity_guid_is_sane({0u, 0u}));
    CHECK(!entity_guid_is_sane({~0ull, 1u}));
    CHECK(!entity_guid_is_sane({1u, ~0ull}));
    CHECK(!entity_guid_is_sane({0x00000001FFFFFFFFull, 0x0000000200000003ull}));
    CHECK(!entity_guid_is_sane({0xFFFFFFFF00000001ull, 0x0000000200000003ull}));
    CHECK(!entity_guid_is_sane({0x0000000100000002ull, 0x00000003FFFFFFFFull}));
    CHECK(!entity_guid_is_sane({0x0000000100000002ull, 0xFFFFFFFF00000003ull}));
    CHECK(entity_guid_is_sane({0x1111222233334444ull, 0x5555666677778888ull}));

    // Packed sector-local coordinates (positive and negative sectors).
    uint8_t buf[0x80]{};
    write_entity_fields(buf, 0x20000u, 0x30000u, entity_type_vehicle, -125.5f, 342.25f, 18.75f);
    EntityPoolVec3 pos{};
    CHECK(decode_entity_packed_coords(buf, sizeof(buf), pos));
    CHECK(std::fabs(pos.x - (-125.5f)) < 1e-4f);
    CHECK(std::fabs(pos.y - 342.25f) < 1e-4f);
    CHECK(std::fabs(pos.z - 18.75f) < 1e-4f);

    // Reject truncated buffer and NaN/out-of-world coordinates.
    CHECK(!decode_entity_packed_coords(buf, 0x40u, pos));
    const float nan_val = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(buf + entity_packed_pos_offset, &nan_val, sizeof(nan_val));
    CHECK(!decode_entity_packed_coords(buf, sizeof(buf), pos));
}

void test_pool_walk_snapshots_nearest_and_guards()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    // Populate Peds:
    //  slot 1: valid ped at (10, 0, 0)
    //  slot 3: valid ped at (50, 0, 0)
    //  slot 5: corrupt wrong entity_type (vehicle type inside ped pool) -> rejected
    //  slot 6: corrupt null archetype -> rejected
    //  slot 7: corrupt non-executable vtable[1] -> rejected
    //  slot 8: unsettled all-ones guid lane -> counted in raw valid header count, rejected by snapshot/nearest
    //  slot 9: unreadable slot word (poisoned) -> skipped safely
    //  slot 10: valid ped whose storage bytes are unreadable (poisoned) -> skipped safely
    //  slot 12: valid ped at (1000, -500, 12)
    const auto ped1 = world.bind_entity(world.peds, 1u, 1u, vise::core::entity_type_ped, 10.0f,
                                        0.0f, 0.0f, 0x1001ull, 0x2001ull);
    const auto ped2 = world.bind_entity(world.peds, 3u, 2u, vise::core::entity_type_ped, 50.0f,
                                        0.0f, 0.0f, 0x1002ull, 0x2002ull);
    world.bind_entity(world.peds, 5u, 3u, vise::core::entity_type_vehicle, 5.0f, 0.0f, 0.0f,
                      0x1005ull, 0x2005ull);
    world.peds.occupy(6u, 4u);
    write_entity_fields(world.peds.entity_bytes(6u),
                        reinterpret_cast<uintptr_t>(world.valid_vtable.data()), 0u,
                        vise::core::entity_type_ped, 2.0f, 0.0f, 0.0f);
    world.bind_entity(world.peds, 7u, 5u, vise::core::entity_type_ped, 1.0f, 0.0f, 0.0f, 0x1007ull,
                      0x2007ull, reinterpret_cast<uintptr_t>(world.bad_exec_vtable.data()));
    world.bind_entity(world.peds, 8u, 6u, vise::core::entity_type_ped, 3.0f, 0.0f, 0.0f,
                      0xFFFFFFFF00000001ull, 0x2008ull);
    world.bind_entity(world.peds, 9u, 7u, vise::core::entity_type_ped, 4.0f, 0.0f, 0.0f, 0x1009ull,
                      0x2009ull);
    world.poisoned_addrs.insert(world.peds.header.slots + 9u * sizeof(uint32_t));
    world.bind_entity(world.peds, 10u, 8u, vise::core::entity_type_ped, 4.5f, 0.0f, 0.0f,
                      0x100Aull, 0x200Aull);
    world.poisoned_addrs.insert(world.peds.entity_addr(10u) + 0x20u);
    const auto ped3 = world.bind_entity(world.peds, 12u, 9u, vise::core::entity_type_ped, 1000.0f,
                                        -500.0f, 12.0f, 0x100Cull, 0x200Cull);

    // Populate Vehicles:
    //  slot 0: valid vehicle at (0, 5, 0)
    //  slot 2: valid vehicle at (0, 12, 0)
    //  slot 4: valid vehicle with broken resolve_guid round-trip -> rejected by snapshot/nearest
    //  slot 7: valid vehicle at (0, 25, 0)
    const auto veh0 = world.bind_entity(world.vehicles, 0u, 1u, vise::core::entity_type_vehicle,
                                        0.0f, 5.0f, 0.0f, 0x3000ull, 0x4000ull);
    const auto veh2 = world.bind_entity(world.vehicles, 2u, 2u, vise::core::entity_type_vehicle,
                                        0.0f, 12.0f, 0.0f, 0x3002ull, 0x4002ull);
    world.bind_entity(world.vehicles, 4u, 3u, vise::core::entity_type_vehicle, 0.0f, 1.0f, 0.0f,
                      0x3004ull, 0x4004ull, 0u, false);
    const auto veh7 = world.bind_entity(world.vehicles, 7u, 4u, vise::core::entity_type_vehicle,
                                        0.0f, 25.0f, 0.0f, 0x3007ull, 0x4007ull);

    // Populate Objects:
    //  slot 2: valid object at (-100, 200, 3)
    //  slot 20: valid object at (-105, 200, 3)
    const auto obj2 = world.bind_entity(world.objects, 2u, 1u, vise::core::entity_type_object,
                                        -100.0f, 200.0f, 3.0f, 0x5002ull, 0x6002ull);
    const auto obj20 = world.bind_entity(world.objects, 20u, 2u, vise::core::entity_type_object,
                                         -105.0f, 200.0f, 3.0f, 0x5014ull, 0x6014ull);

    vise::core::NativeRegistry registry;
    vise::core::EntityPoolsNative state{};
    state.game.ped_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.peds.header_ptr);
    state.game.vehicle_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.vehicles.header_ptr);
    state.game.object_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.objects.header_ptr);
    state.game.entity_to_guid = &mock_entity_to_guid;
    state.game.resolve_guid = &mock_resolve_guid;
    state.thread_ready = &mock_thread_ready;
    state.read_bytes = &mock_read;
    state.is_exec = &mock_is_exec;
    state.on_fault = &mock_on_fault;

    CHECK(vise::core::register_entity_pool_natives(registry, state) == VISE_OK);
    // Double registration rejected cleanly.
    CHECK(vise::core::register_entity_pool_natives(registry, state) == VISE_ERR_ALREADY_REGISTERED);

    // 1. Capacities & invalid kind handling.
    auto call_cap = [&](int32_t kind) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        CHECK(registry.invoke(vise::core::pool_get_capacity_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    CHECK(call_cap(0) == 16);
    CHECK(call_cap(1) == 12);
    CHECK(call_cap(2) == 24);
    CHECK(call_cap(-1) == 0);
    CHECK(call_cap(3) == 0);

    // 2. Counts (slots with valid header: ped1, ped2, slot8, ped3 = 4; veh0, veh2, slot4, veh7 = 4; obj2, obj20 = 2).
    auto call_count = [&](int32_t kind) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        CHECK(registry.invoke(vise::core::pool_get_count_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    CHECK(call_count(0) == 4);
    CHECK(call_count(1) == 4);
    CHECK(call_count(2) == 2);
    CHECK(call_count(99) == 0);

    // 3. Snapshots & snapshot_at iteration.
    auto take_snapshot = [&](int32_t kind) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        CHECK(registry.invoke(vise::core::pool_snapshot_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    auto snapshot_at = [&](int32_t kind, int32_t idx) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        ctx.push_i32(idx);
        CHECK(registry.invoke(vise::core::pool_snapshot_at_hash, ctx) == VISE_OK);
        return vise::core::EntityPoolHandle{ctx.return_u64(0u), ctx.return_u64(1u)};
    };

    CHECK(take_snapshot(0) == 3); // ped1, ped2, ped3 (slot8 unsettled GUID filtered out)
    CHECK(snapshot_at(0, 0) == ped1);
    CHECK(snapshot_at(0, 1) == ped2);
    CHECK(snapshot_at(0, 2) == ped3);
    CHECK(!snapshot_at(0, -1).valid());
    CHECK(!snapshot_at(0, 3).valid());

    CHECK(take_snapshot(1) == 3); // veh0, veh2, veh7 (slot4 failed resolve_guid filtered out)
    CHECK(snapshot_at(1, 0) == veh0);
    CHECK(snapshot_at(1, 1) == veh2);
    CHECK(snapshot_at(1, 2) == veh7);

    CHECK(take_snapshot(2) == 2); // obj2, obj20
    CHECK(snapshot_at(2, 0) == obj2);
    CHECK(snapshot_at(2, 1) == obj20);

    // Bounded snapshot cap respected.
    state.max_snapshot_entries = 2u;
    CHECK(take_snapshot(0) == 2);
    CHECK(snapshot_at(0, 0) == ped1);
    CHECK(snapshot_at(0, 1) == ped2);
    CHECK(!snapshot_at(0, 2).valid());
    state.max_snapshot_entries = vise::core::entity_pool_max_snapshot;

    // Thread isolation: another thread starts with an empty snapshot until it calls _POOL_SNAPSHOT.
    bool other_thread_empty = false;
    std::thread worker([&]() {
        const auto h = snapshot_at(0, 0);
        other_thread_empty = !h.valid();
    });
    worker.join();
    CHECK(other_thread_empty);

    // 4. Nearest entity search + exclusion + radius filtering.
    auto find_nearest = [&](int32_t kind, float x, float y, float z, float r,
                            vise::core::EntityPoolHandle exclude) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        ctx.push_f32(x);
        ctx.push_f32(y);
        ctx.push_f32(z);
        ctx.push_f32(r);
        ctx.push_u64(exclude.lo);
        ctx.push_u64(exclude.hi);
        CHECK(registry.invoke(vise::core::pool_find_nearest_hash, ctx) == VISE_OK);
        return vise::core::EntityPoolHandle{ctx.return_u64(0u), ctx.return_u64(1u)};
    };

    // Nearest vehicle to origin within 30m -> veh0 (5m); excluding veh0 -> veh2 (12m).
    CHECK(find_nearest(1, 0.0f, 0.0f, 0.0f, 30.0f, {}) == veh0);
    CHECK(find_nearest(1, 0.0f, 0.0f, 0.0f, 30.0f, veh0) == veh2);
    // Exact radius boundary (12m) includes veh2 when excluding veh0; 11.9m excludes veh2.
    CHECK(find_nearest(1, 0.0f, 0.0f, 0.0f, 12.0f, veh0) == veh2);
    CHECK(!find_nearest(1, 0.0f, 0.0f, 0.0f, 11.9f, veh0).valid());
    // Invalid radius / NaN coordinates return zero handle.
    CHECK(!find_nearest(1, 0.0f, 0.0f, 0.0f, 0.0f, {}).valid());
    CHECK(!find_nearest(1, 0.0f, 0.0f, 0.0f, -5.0f, {}).valid());
    CHECK(!find_nearest(1, std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 50.0f, {}).valid());
    // Nearest object around (-104, 200, 3) -> obj20 (1m away), excluding obj20 -> obj2 (4m away).
    CHECK(find_nearest(2, -104.0f, 200.0f, 3.0f, 10.0f, {}) == obj20);
    CHECK(find_nearest(2, -104.0f, 200.0f, 3.0f, 10.0f, obj20) == obj2);

    // 5. Count in radius.
    auto count_in_radius = [&](int32_t kind, float x, float y, float z, float r) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(kind);
        ctx.push_f32(x);
        ctx.push_f32(y);
        ctx.push_f32(z);
        ctx.push_f32(r);
        CHECK(registry.invoke(vise::core::pool_count_in_radius_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    CHECK(count_in_radius(0, 0.0f, 0.0f, 0.0f, 20.0f) == 1);   // ped1 only
    CHECK(count_in_radius(0, 0.0f, 0.0f, 0.0f, 60.0f) == 2);   // ped1 + ped2
    CHECK(count_in_radius(0, 0.0f, 0.0f, 0.0f, 2000.0f) == 3); // ped1 + ped2 + ped3
    CHECK(count_in_radius(1, 0.0f, 0.0f, 0.0f, 15.0f) == 2);   // veh0 + veh2 (slot4 rejected)
    CHECK(count_in_radius(2, -102.0f, 200.0f, 3.0f, 10.0f) == 2);
    CHECK(count_in_radius(2, -102.0f, 200.0f, 3.0f, 0.0f) == 0);

    // 6. Null / uninitialized pool pointer gracefully returns 0 and clears stale snapshot.
    world.peds.header_ptr = 0u;
    CHECK(call_cap(0) == 0);
    CHECK(call_count(0) == 0);
    CHECK(take_snapshot(0) == 0);
    CHECK(!snapshot_at(0, 0).valid());
    world.peds.header_ptr = reinterpret_cast<uintptr_t>(&world.peds.header);

    // 7. Off-thread guard returns VISE_ERR_UNAVAILABLE.
    g_thread_ok = false;
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::pool_get_capacity_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(vise::core::pool_get_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(vise::core::pool_snapshot_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;

    // 8. Hardware fault inside entity_to_guid is caught by invoke_guarded and auto-disables natives.
    world.fault_on_to_guid = true;
    CHECK(take_snapshot(0) == 0);
    CHECK(world.fault_callbacks == 1);
    CHECK(state.disabled.load(std::memory_order_acquire));
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::pool_get_capacity_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }

    vise::core::clear_thread_entity_pool_snapshots();
    g_world = nullptr;
}

void test_image_bounds_and_concurrent_slot_recycle()
{
    FakeWorld world{};
    world.init();
    g_world = &world;

    // Position the synthetic image window so valid_vtable and dummy_code sit inside an
    // extended native-build image (image_size = 0x0D06D000 > 0x0B06D000), while an
    // out-of-image vtable sitting below image_base is rejected.
    const uintptr_t vt_addr = reinterpret_cast<uintptr_t>(world.valid_vtable.data());
    const uintptr_t code_addr = reinterpret_cast<uintptr_t>(&world.dummy_code);
    const uintptr_t low_addr = (std::min)(vt_addr, code_addr);
    const uintptr_t high_addr = (std::max)(vt_addr + sizeof(world.valid_vtable),
                                           code_addr + sizeof(world.dummy_code));
    constexpr uint32_t kExtendedImageSize = 0x0D06D000u;
    CHECK(high_addr - low_addr < kExtendedImageSize);

    const auto ped_ok = world.bind_entity(world.peds, 0u, 1u, vise::core::entity_type_ped,
                                          10.0f, 10.0f, 0.0f, 0x9001ull, 0xA001ull);
    // Slot 1 uses a vtable pointer outside [low_addr, low_addr + kExtendedImageSize).
    const uintptr_t fake_outside_vt = low_addr - 0x40u;
    world.bind_entity(world.peds, 1u, 2u, vise::core::entity_type_ped,
                      1.0f, 1.0f, 0.0f, 0x9002ull, 0xA002ull, fake_outside_vt);

    vise::core::NativeRegistry registry;
    vise::core::EntityPoolsNative state{};
    state.game.image_base = low_addr;
    state.game.image_size = kExtendedImageSize;
    state.game.ped_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.peds.header_ptr);
    state.game.entity_to_guid = &mock_entity_to_guid;
    state.game.resolve_guid = &mock_resolve_guid;
    state.thread_ready = &mock_thread_ready;
    state.read_bytes = &mock_read;
    state.is_exec = &mock_is_exec;
    CHECK(vise::core::register_entity_pool_natives(registry, state) == VISE_OK);

    // Slot 1 is rejected by image bounds; only slot 0 survives.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::pool_snapshot_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::pool_snapshot_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == ped_ok.lo && ctx.return_u64(1u) == ped_ok.hi);
    }

    // Concurrent slot recycling guard: if slots[0] changes generation while entity_to_guid runs,
    // the snapshot rejects the racing slot instead of returning a stale handle.
    state.game.entity_to_guid = [](void* entity, vise::core::EntityPoolHandle* out, int mode) {
        mock_entity_to_guid(entity, out, mode);
        if (g_world)
            g_world->peds.slots[0] = (0x55u << 17u) | vise::core::entity_pool_index_mask;
    };
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::pool_snapshot_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }

    vise::core::clear_thread_entity_pool_snapshots();
    g_world = nullptr;
}

void test_default_guarded_read_rejects_unmapped_addresses()
{
    uint64_t out = 0xDEADBEEFull;
    CHECK(!vise::core::default_entity_pool_read(0u, &out, sizeof(out)));
    CHECK(!vise::core::default_entity_pool_read(0x1234u, &out, sizeof(out)));
    uint64_t stack_val = 0x1122334455667788ull;
    CHECK(vise::core::default_entity_pool_read(reinterpret_cast<uintptr_t>(&stack_val), &out,
                                               sizeof(out)));
    CHECK(out == stack_val);
}

} // namespace

int main()
{
    test_resolve_and_native_build_image_size();
    test_handle_encoding_and_packed_coords();
    test_pool_walk_snapshots_nearest_and_guards();
    test_image_bounds_and_concurrent_slot_recycle();
    test_default_guarded_read_rejects_unmapped_addresses();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_entity_pools_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
