#include <vise/door_natives.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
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

struct alignas(16) FakeDoorRecord {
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

void write_door_record(FakeDoorRecord& rec,
                       uintptr_t vtable,
                       uint64_t door_id,
                       uint32_t obj_handle,
                       uint32_t flags,
                       uint16_t open_e4_half,
                       uint16_t open_ea_half,
                       uint16_t target_ee_half) noexcept
{
    std::memset(rec.bytes, 0, sizeof(rec.bytes));
    std::memcpy(rec.bytes + vise::core::door_record_vtable_offset, &vtable, sizeof(vtable));
    std::memcpy(rec.bytes + vise::core::door_record_id_offset, &door_id, sizeof(door_id));
    std::memcpy(rec.bytes + vise::core::door_record_object_handle_offset, &obj_handle,
                sizeof(obj_handle));
    std::memcpy(rec.bytes + vise::core::door_record_flags_offset, &flags, sizeof(flags));
    std::memcpy(rec.bytes + vise::core::door_record_open_ratio_e4_offset, &open_e4_half,
                sizeof(open_e4_half));
    std::memcpy(rec.bytes + vise::core::door_record_open_ratio_ea_offset, &open_ea_half,
                sizeof(open_ea_half));
    std::memcpy(rec.bytes + vise::core::door_record_target_ratio_ee_offset, &target_ee_half,
                sizeof(target_ee_half));
}

struct FakeObjectPool {
    std::vector<uint8_t> storage;
    std::vector<uint32_t> slots;
    vise::core::RawEntityPoolHeader header{};
    uintptr_t header_ptr = 0u;

    void init(uint32_t capacity, uint32_t stride = 0x110u)
    {
        storage.assign(static_cast<std::size_t>(capacity) * stride, 0u);
        slots.assign(capacity, 0x0001FFFEu);
        header = {};
        header.storage = reinterpret_cast<uintptr_t>(storage.data());
        header.stride = stride;
        header.capacity = capacity;
        header.used = 0u;
        header.slots = reinterpret_cast<uintptr_t>(slots.data());
        header.mask = vise::core::entity_pool_index_mask;
        header_ptr = reinterpret_cast<uintptr_t>(&header);
    }

    uint32_t occupy(uint32_t idx,
                    uint32_t gen,
                    uintptr_t vtable,
                    uintptr_t archetype,
                    uint8_t ent_type,
                    float x,
                    float y,
                    float z) noexcept
    {
        slots[idx] = ((gen & 0x3FFu) << 17u) | vise::core::entity_pool_index_mask;
        ++header.used;
        write_entity_fields(storage.data() + static_cast<std::size_t>(idx) * header.stride,
                            vtable, archetype, ent_type, x, y, z);
        return vise::core::encode_pool_handle(idx, slots[idx]);
    }
};

struct FakeDoorWorld {
    alignas(16) std::array<uintptr_t, 4> valid_vtable{};
    alignas(16) std::array<uintptr_t, 4> bad_exec_vtable{};
    uint64_t dummy_code = 0x9090909090909090ull;
    uint64_t dummy_non_exec = 0x1111111111111111ull;
    uint64_t dummy_archetype = 0xABCDEF0123456789ull;

    vise::core::RawDoorTableHeader table_header{};
    std::vector<vise::core::RawDoorTableGroup> groups;
    std::vector<FakeDoorRecord> records;
    FakeObjectPool objects;

    std::set<uintptr_t> poisoned_addrs;
    bool fault_on_read = false;
    bool recycle_slot_after_first_read = false;
    uint32_t recycle_slot_index = 0u;
    int recycle_reads_seen = 0;
    int fault_callbacks = 0;

    void init(uint32_t group_count, std::size_t record_capacity = 32u)
    {
        valid_vtable[0] = reinterpret_cast<uintptr_t>(&dummy_code);
        valid_vtable[1] = reinterpret_cast<uintptr_t>(&dummy_code);
        bad_exec_vtable[0] = reinterpret_cast<uintptr_t>(&dummy_non_exec);
        bad_exec_vtable[1] = reinterpret_cast<uintptr_t>(&dummy_non_exec);

        groups.assign(group_count, vise::core::RawDoorTableGroup{});
        for (auto& g : groups) {
            for (std::size_t j = 0u; j < vise::core::door_table_group_slots; ++j)
                g.ctrl[j] = 0x80u; // empty sentinel (high bit set)
        }
        records.assign(record_capacity, FakeDoorRecord{});

        table_header.group_count = group_count;
        table_header.door_count = 0u;
        table_header.groups = reinterpret_cast<uintptr_t>(groups.data());
        objects.init(64u, 0x110u);
    }

    uintptr_t put_door(uint32_t group_idx,
                       std::size_t slot_idx,
                       std::size_t rec_idx,
                       uint64_t door_id,
                       uint32_t obj_handle,
                       uint32_t flags,
                       uint16_t open_e4,
                       uint16_t open_ea,
                       uint16_t target_ee,
                       uintptr_t vtable_override = 0u,
                       uint64_t record_id_override = 0u,
                       int ctrl_override = -1) noexcept
    {
        const uintptr_t vt =
            vtable_override != 0u ? vtable_override : reinterpret_cast<uintptr_t>(valid_vtable.data());
        const uint64_t rec_id = record_id_override != 0u ? record_id_override : door_id;
        write_door_record(records[rec_idx], vt, rec_id, obj_handle, flags, open_e4, open_ea,
                          target_ee);
        auto& g = groups[group_idx];
        g.ctrl[slot_idx] = ctrl_override >= 0 ? static_cast<uint8_t>(ctrl_override)
                                              : static_cast<uint8_t>(door_id & 0x7Fu);
        g.slots[slot_idx].id = door_id;
        g.slots[slot_idx].record_ptr = reinterpret_cast<uintptr_t>(&records[rec_idx]);
        ++table_header.door_count;
        return g.slots[slot_idx].record_ptr;
    }
};

FakeDoorWorld* g_world = nullptr;
bool g_thread_ok = true;

bool mock_thread_ready() noexcept { return g_thread_ok; }

bool mock_read(uintptr_t addr, void* dst, std::size_t size) noexcept
{
    if (!g_world || !dst || size == 0u || addr < 0x10000u)
        return false;
    if (g_world->fault_on_read) {
        // Trigger a real hardware SIGSEGV/AV without tripping UBSan's null-pointer check.
        const volatile uintptr_t bad_addr = 0x40u;
        *reinterpret_cast<volatile int*>(bad_addr) = 1;
    }
    for (const uintptr_t bad : g_world->poisoned_addrs) {
        if (bad >= addr && bad < addr + size)
            return false;
    }
    std::memcpy(dst, reinterpret_cast<const void*>(addr), size);

    if (g_world->recycle_slot_after_first_read) {
        const uintptr_t watched =
            g_world->objects.header.slots +
            static_cast<uintptr_t>(g_world->recycle_slot_index) * sizeof(uint32_t);
        if (addr == watched && size == sizeof(uint32_t)) {
            ++g_world->recycle_reads_seen;
            if (g_world->recycle_reads_seen == 1) {
                g_world->objects.slots[g_world->recycle_slot_index] =
                    (0x123u << 17u) | vise::core::entity_pool_index_mask;
            }
        }
    }
    return true;
}

bool mock_is_exec(uintptr_t addr) noexcept
{
    if (!g_world)
        return false;
    if (addr == reinterpret_cast<uintptr_t>(&g_world->dummy_non_exec))
        return false;
    return addr == reinterpret_cast<uintptr_t>(&g_world->dummy_code);
}

void mock_on_fault(const char*, const void*, const vise::core::FaultReport&) noexcept
{
    if (g_world)
        ++g_world->fault_callbacks;
}

void test_resolve_and_native_build_image_size()
{
    vise::core::DoorNativesGame game{};

    // Reject null / low base, undersized images, and address overflow.
    CHECK(!vise::core::resolve_door_natives(0u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_door_natives(0x1000u, 0x0B06D000u, game));
    CHECK(!vise::core::resolve_door_natives(0x140000000ull, 0x0B06CFFFu, game));
    CHECK(!vise::core::resolve_door_natives(
        (std::numeric_limits<uintptr_t>::max)() - 0x1000u, 0x0B06D000u, game));

    // Accept stock 1.0.2.1 image_size (0x0B06D000).
    CHECK(vise::core::resolve_door_natives(0x140000000ull, 0x0B06D000u, game));
    CHECK(game.image_base == 0x140000000ull);
    CHECK(game.image_size == 0x0B06D000u);
    CHECK(game.door_table_addr == 0x140000000ull + vise::core::door_table_rva);
    CHECK(game.object_pool_ptr_addr == 0x140000000ull + vise::core::entity_pool_object_ptr_rva);

    // Accept extended native build image_size (> 0x0B06D000).
    constexpr uint32_t kNativeExtendedImageSize = 0x0D06D000u;
    CHECK(vise::core::resolve_door_natives(0x7FF600000000ull, kNativeExtendedImageSize, game));
    CHECK(game.image_size == kNativeExtendedImageSize);
    CHECK(game.door_table_addr == 0x7FF600000000ull + vise::core::door_table_rva);
    CHECK(game.object_pool_ptr_addr ==
          0x7FF600000000ull + vise::core::entity_pool_object_ptr_rva);
}

void test_half_float_decoder_and_record_info()
{
    using namespace vise::core;

    float v = 123.0f;

    // +0.0 and -0.0
    CHECK(decode_half_float_checked(0x0000u, v));
    CHECK(v == 0.0f && !std::signbit(v));
    CHECK(decode_half_float_checked(0x8000u, v));
    CHECK(v == 0.0f && std::signbit(v));

    // Normals: +1.0, -1.0, 0.5, -0.5, ~0.1, 3.0, max finite (65504.0)
    CHECK(decode_half_float_checked(0x3C00u, v) && std::fabs(v - 1.0f) < 1e-6f);
    CHECK(decode_half_float_checked(0xBC00u, v) && std::fabs(v - (-1.0f)) < 1e-6f);
    CHECK(decode_half_float_checked(0x3800u, v) && std::fabs(v - 0.5f) < 1e-6f);
    CHECK(decode_half_float_checked(0xB800u, v) && std::fabs(v - (-0.5f)) < 1e-6f);
    CHECK(decode_half_float_checked(0x2E66u, v) && std::fabs(v - 0.099975586f) < 1e-6f);
    CHECK(decode_half_float_checked(0x4200u, v) && std::fabs(v - 3.0f) < 1e-6f);
    CHECK(decode_half_float_checked(0x7BFFu, v) && std::fabs(v - 65504.0f) < 1e-3f);

    // Subnormals: smallest positive (2^-24), smallest negative (-2^-24), largest (1023 * 2^-24)
    const float min_sub = std::ldexp(1.0f, -24);
    CHECK(decode_half_float_checked(0x0001u, v) && std::fabs(v - min_sub) < 1e-12f);
    CHECK(decode_half_float_checked(0x8001u, v) && std::fabs(v - (-min_sub)) < 1e-12f);
    const float max_sub = 1023.0f * min_sub;
    CHECK(decode_half_float_checked(0x03FFu, v) && std::fabs(v - max_sub) < 1e-10f);

    // NaN and Inf -> false and normalized to 0.0f
    for (const uint16_t bad : {uint16_t{0x7C00u}, uint16_t{0xFC00u}, uint16_t{0x7E00u},
                               uint16_t{0x7C01u}, uint16_t{0xFFFFu}}) {
        v = 99.0f;
        CHECK(!decode_half_float_checked(bad, v));
        CHECK(v == 0.0f);
        CHECK(decode_half_float(bad) == 0.0f);
    }

    // parse_door_record_info: primary +0xEA, fallback +0xE4 when +0xEA is NaN/Inf.
    FakeDoorRecord rec{};
    write_door_record(rec, 0x20000u, 0x01A24DFED7FA000Bull, door_unstreamed_object_handle,
                      0x010010C3u, 0x3800u /*0.5*/, 0x3C00u /*1.0*/, 0xBC00u /*-1.0*/);
    DoorInfo info{};
    CHECK(parse_door_record_info(rec.bytes, sizeof(rec.bytes), info));
    CHECK(info.flags == 0x010010C3u);
    CHECK(std::fabs(info.open_ratio - 1.0f) < 1e-6f);
    CHECK(std::fabs(info.target_ratio - (-1.0f)) < 1e-6f);

    // +0xEA = NaN -> falls back to +0xE4 (0.5), +0xEE = +Inf -> 0.0f.
    write_door_record(rec, 0x20000u, 0x01A24DFED7FA000Bull, door_unstreamed_object_handle,
                      0x01036000u, 0x3800u /*0.5*/, 0x7E00u /*NaN*/, 0x7C00u /*+Inf*/);
    CHECK(parse_door_record_info(rec.bytes, sizeof(rec.bytes), info));
    CHECK(info.flags == 0x01036000u);
    CHECK(std::fabs(info.open_ratio - 0.5f) < 1e-6f);
    CHECK(info.target_ratio == 0.0f);

    // Truncated buffer rejected.
    CHECK(!parse_door_record_info(rec.bytes, 0x80u, info));
    CHECK(!parse_door_record_info(nullptr, sizeof(rec.bytes), info));

    // Control-byte matching predicate.
    CHECK(door_ctrl_matches_id(0x0Bu, 0x01A24DFED7FA000Bull));
    CHECK(!door_ctrl_matches_id(0x8Bu, 0x01A24DFED7FA000Bull)); // high bit set
    CHECK(!door_ctrl_matches_id(0x0Cu, 0x01A24DFED7FA000Bull)); // mismatched low 7 bits
    CHECK(!door_ctrl_matches_id(0x00u, 0u));                     // zero door id
}

void test_swiss_table_walk_lookup_pos_nearest_and_guards()
{
    using namespace vise::core;

    FakeDoorWorld world{};
    world.init(8u, 32u);
    g_world = &world;

    const uintptr_t valid_vt = reinterpret_cast<uintptr_t>(world.valid_vtable.data());
    const uintptr_t bad_vt = reinterpret_cast<uintptr_t>(world.bad_exec_vtable.data());
    const uintptr_t arch = reinterpret_cast<uintptr_t>(&world.dummy_archetype);

    // Create streamed objects in g_ObjectPool.
    const uint32_t obj_h1 =
        world.objects.occupy(3u, 5u, valid_vt, arch, entity_type_object, 10.0f, 0.0f, 2.0f);
    const uint32_t obj_h2 =
        world.objects.occupy(12u, 9u, valid_vt, arch, entity_type_object, -125.5f, 342.25f, 18.75f);
    const uint32_t obj_h3 =
        world.objects.occupy(20u, 2u, valid_vt, arch, entity_type_object, 4.0f, 0.0f, 2.0f);
    // Corrupt object slots: wrong entity type & non-executable vtable[1].
    const uint32_t obj_wrong_type =
        world.objects.occupy(25u, 1u, valid_vt, arch, entity_type_ped, 1.0f, 0.0f, 2.0f);
    const uint32_t obj_bad_exec =
        world.objects.occupy(26u, 1u, bad_vt, arch, entity_type_object, 0.5f, 0.0f, 2.0f);
    // Stale generation handle (slot 27 occupied with gen=4, handle claims gen=3).
    (void)world.objects.occupy(27u, 4u, valid_vt, arch, entity_type_object, 0.25f, 0.0f, 2.0f);
    const uint32_t obj_stale_gen = (3u << 17u) | 27u;

    // Door 1: placed in primary Swiss group ((id1 >> 7) & 7)
    constexpr uint64_t kDoor1 = 0x01A24DFED7FA000Bull;
    const uint32_t g1 = static_cast<uint32_t>((kDoor1 >> 7u) & 7u);
    world.put_door(g1, 2u, 0u, kDoor1, obj_h1, 0x01036000u, 0x3C00u, 0x3C00u, 0x3C00u);

    // Door 2: placed in secondary group (id2 & 7) to test secondary probe
    constexpr uint64_t kDoor2 = 0xD2CCAFD3C1152109ull;
    const uint32_t g2 = static_cast<uint32_t>(kDoor2 & 7u);
    world.put_door(g2, 5u, 1u, kDoor2, obj_h2, 0x010010C3u, 0x2E66u, 0x7E00u /*NaN->fallback*/,
                   0x3C00u);

    // Door 3: placed in a completely different group (probing overflow / fallback scan)
    constexpr uint64_t kDoor3 = 0x2E8CBCD62682752Bull;
    const uint32_t g3 = (static_cast<uint32_t>((kDoor3 >> 7u) & 7u) + 3u) & 7u;
    world.put_door(g3, 15u, 2u, kDoor3, obj_h3, 0x01000001u, 0x0000u, 0x0000u, 0x3800u);

    // Door 4: valid door but unstreamed object handle (0x1FFFF)
    constexpr uint64_t kDoorUnstreamed = 0x934714967D234248ull;
    world.put_door(4u, 0u, 3u, kDoorUnstreamed, door_unstreamed_object_handle, 0x00080000u, 0x0000u,
                   0x8000u, 0x0000u);

    // Door 5/6/7: valid doors pointing to wrong-type, bad-exec, and stale-gen object slots
    constexpr uint64_t kDoorWrongType = 0x1111222233334405ull;
    constexpr uint64_t kDoorBadExec = 0x1111222233334406ull;
    constexpr uint64_t kDoorStaleGen = 0x1111222233334407ull;
    world.put_door(5u, 1u, 4u, kDoorWrongType, obj_wrong_type, 0u, 0u, 0u, 0u);
    world.put_door(5u, 2u, 5u, kDoorBadExec, obj_bad_exec, 0u, 0u, 0u, 0u);
    world.put_door(5u, 3u, 6u, kDoorStaleGen, obj_stale_gen, 0u, 0u, 0u, 0u);

    // Noise / invalid table slots that must be rejected cleanly:
    //  - deleted tombstone (0xFE) with non-zero id
    world.put_door(6u, 0u, 7u, 0xAAAABBBBCCCC0001ull, obj_h1, 0u, 0u, 0u, 0u, 0u, 0u, 0xFE);
    //  - empty sentinel (0xFF) with non-zero id
    world.put_door(6u, 1u, 8u, 0xAAAABBBBCCCC0002ull, obj_h1, 0u, 0u, 0u, 0u, 0u, 0u, 0xFF);
    //  - mismatched control byte (high bit clear but wrong low 7 bits)
    world.put_door(6u, 2u, 9u, 0xAAAABBBBCCCC0003ull, obj_h1, 0u, 0u, 0u, 0u, 0u, 0u, 0x04);
    //  - record->id mismatch at +0x10
    world.put_door(6u, 3u, 10u, 0xAAAABBBBCCCC0004ull, obj_h1, 0u, 0u, 0u, 0u, 0u,
                   0xDEADBEEFCAFEBABEull);
    //  - poisoned / unreadable record bytes
    const uintptr_t poisoned_rec =
        world.put_door(6u, 4u, 11u, 0xAAAABBBBCCCC0005ull, obj_h1, 0u, 0u, 0u, 0u);
    world.poisoned_addrs.insert(poisoned_rec + 0x20u);
    //  - zero door id with ctrl == 0
    world.groups[6].ctrl[5] = 0u;
    world.groups[6].slots[5].id = 0u;
    world.groups[6].slots[5].record_ptr = reinterpret_cast<uintptr_t>(&world.records[12]);

    NativeRegistry registry;
    DoorNativesState state{};
    state.game.door_table_addr = reinterpret_cast<uintptr_t>(&world.table_header);
    state.game.object_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.objects.header_ptr);
    state.thread_ready = &mock_thread_ready;
    state.read_bytes = &mock_read;
    state.is_exec = &mock_is_exec;
    state.on_fault = &mock_on_fault;

    CHECK(register_door_natives(registry, state) == VISE_OK);
    CHECK(register_door_natives(registry, state) == VISE_ERR_ALREADY_REGISTERED);

    // 1. Live valid door count = 7 (kDoor1, kDoor2, kDoor3, kDoorUnstreamed, kDoorWrongType,
    //    kDoorBadExec, kDoorStaleGen). All 6 invalid slots are rejected.
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_get_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 7);
    }

    // 2. Snapshot + snapshot_at iteration + bounded cap + thread isolation.
    auto take_snapshot = [&]() {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_snapshot_hash, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    auto snapshot_at = [&](int32_t idx) {
        NativeCallContext ctx{};
        ctx.push_i32(idx);
        CHECK(registry.invoke(door_snapshot_at_hash, ctx) == VISE_OK);
        return ctx.return_u64(0u);
    };

    CHECK(take_snapshot() == 7);
    std::set<uint64_t> captured;
    for (int32_t i = 0; i < 7; ++i)
        captured.insert(snapshot_at(i));
    CHECK(captured.size() == 7u);
    CHECK(captured.count(kDoor1) == 1u);
    CHECK(captured.count(kDoor2) == 1u);
    CHECK(captured.count(kDoor3) == 1u);
    CHECK(captured.count(kDoorUnstreamed) == 1u);
    CHECK(snapshot_at(-1) == 0u);
    CHECK(snapshot_at(7) == 0u);

    state.max_snapshot_entries = 3u;
    CHECK(take_snapshot() == 3);
    CHECK(snapshot_at(2) != 0u);
    CHECK(snapshot_at(3) == 0u);
    state.max_snapshot_entries = door_max_snapshot;

    bool other_thread_empty = false;
    std::thread worker([&]() { other_thread_empty = (snapshot_at(0) == 0u); });
    worker.join();
    CHECK(other_thread_empty);

    // 3. _DOOR_GET_INFO across primary, secondary, fallback, and missing IDs.
    auto get_info = [&](uint64_t id, DoorInfo& out_info) {
        NativeCallContext ctx{};
        ctx.push_u64(id);
        CHECK(registry.invoke(door_get_info_hash, ctx) == VISE_OK);
        CHECK(ctx.return_count == 4u);
        out_info.flags = static_cast<uint32_t>(ctx.return_u64(1u));
        out_info.open_ratio = ctx.return_f32(2u);
        out_info.target_ratio = ctx.return_f32(3u);
        return ctx.return_u64(0u) != 0u;
    };

    DoorInfo info{};
    CHECK(get_info(kDoor1, info));
    CHECK(info.flags == 0x01036000u);
    CHECK(std::fabs(info.open_ratio - 1.0f) < 1e-6f);
    CHECK(std::fabs(info.target_ratio - 1.0f) < 1e-6f);

    // kDoor2 uses NaN at +0xEA so it must fall back to +0xE4 (~0.1f).
    CHECK(get_info(kDoor2, info));
    CHECK(info.flags == 0x010010C3u);
    CHECK(std::fabs(info.open_ratio - 0.099975586f) < 1e-6f);
    CHECK(std::fabs(info.target_ratio - 1.0f) < 1e-6f);

    // kDoor3 sits in an overflow fallback group.
    CHECK(get_info(kDoor3, info));
    CHECK(info.flags == 0x01000001u);
    CHECK(info.open_ratio == 0.0f);
    CHECK(std::fabs(info.target_ratio - 0.5f) < 1e-6f);

    // Zero, missing, and deleted IDs return found == false.
    CHECK(!get_info(0u, info));
    CHECK(!get_info(0x9999999999999999ull, info));
    CHECK(!get_info(0xAAAABBBBCCCC0001ull, info)); // deleted tombstone

    // 4. _DOOR_GET_POS (b,v3 packed into return slots 0, 1, 2).
    auto get_pos = [&](uint64_t id, EntityPoolVec3& out_pos) {
        NativeCallContext ctx{};
        ctx.push_u64(id);
        CHECK(registry.invoke(door_get_pos_hash, ctx) == VISE_OK);
        CHECK(ctx.return_count == 3u);
        const uint64_t lo = ctx.return_u64(1u);
        const uint64_t hi = ctx.return_u64(2u);
        out_pos.x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
        out_pos.y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
        out_pos.z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
        return ctx.return_u64(0u) != 0u;
    };

    EntityPoolVec3 pos{};
    CHECK(get_pos(kDoor1, pos));
    CHECK(std::fabs(pos.x - 10.0f) < 1e-4f && std::fabs(pos.y) < 1e-4f &&
          std::fabs(pos.z - 2.0f) < 1e-4f);

    CHECK(get_pos(kDoor2, pos));
    CHECK(std::fabs(pos.x - (-125.5f)) < 1e-4f && std::fabs(pos.y - 342.25f) < 1e-4f &&
          std::fabs(pos.z - 18.75f) < 1e-4f);

    // Unstreamed, wrong type, non-exec vtable, stale generation -> found == false.
    CHECK(!get_pos(kDoorUnstreamed, pos));
    CHECK(!get_pos(kDoorWrongType, pos));
    CHECK(!get_pos(kDoorBadExec, pos));
    CHECK(!get_pos(kDoorStaleGen, pos));
    CHECK(!get_pos(0u, pos));

    // Concurrent object slot recycling during _DOOR_GET_POS is rejected.
    world.recycle_slot_after_first_read = true;
    world.recycle_slot_index = 3u;
    world.recycle_reads_seen = 0;
    CHECK(!get_pos(kDoor1, pos));
    world.recycle_slot_after_first_read = false;
    // Restore slot 3 generation for subsequent tests.
    (void)world.objects.occupy(3u, 5u, valid_vt, arch, entity_type_object, 10.0f, 0.0f, 2.0f);

    // 5. _DOOR_FIND_NEAREST.
    auto find_nearest = [&](float x, float y, float z, float r) {
        NativeCallContext ctx{};
        ctx.push_f32(x);
        ctx.push_f32(y);
        ctx.push_f32(z);
        ctx.push_f32(r);
        CHECK(registry.invoke(door_find_nearest_hash, ctx) == VISE_OK);
        return ctx.return_u64(0u);
    };

    // Origin (0,0,2): kDoor3 is at 4m, kDoor1 is at 10m; invalid objects at 0.25m..1m must be ignored!
    CHECK(find_nearest(0.0f, 0.0f, 2.0f, 20.0f) == kDoor3);
    CHECK(find_nearest(0.0f, 0.0f, 2.0f, 4.0f) == kDoor3);  // inclusive boundary
    CHECK(find_nearest(0.0f, 0.0f, 2.0f, 3.9f) == 0u);       // just outside
    CHECK(find_nearest(9.0f, 0.0f, 2.0f, 5.0f) == kDoor1);   // 1m from kDoor1
    CHECK(find_nearest(-125.0f, 342.0f, 19.0f, 10.0f) == kDoor2);
    // Reject non-positive radius and NaN coordinates.
    CHECK(find_nearest(0.0f, 0.0f, 2.0f, 0.0f) == 0u);
    CHECK(find_nearest(0.0f, 0.0f, 2.0f, -5.0f) == 0u);
    CHECK(find_nearest(std::numeric_limits<float>::quiet_NaN(), 0.0f, 2.0f, 50.0f) == 0u);

    // 6. Corrupt / uninitialized headers gracefully return 0 and clear stale snapshot.
    RawDoorTableHeader probed{};
    world.table_header.group_count = 3u; // not a power of two
    CHECK(!read_door_table_header(state, probed));
    world.table_header.group_count = 8u;
    const uint32_t saved_door_count = world.table_header.door_count;
    world.table_header.door_count = 8u * 16u + 1u; // exceeds slot capacity
    CHECK(!read_door_table_header(state, probed));
    world.table_header.door_count = saved_door_count;
    CHECK(read_door_table_header(state, probed));
    CHECK(probed.group_count == 8u);
    world.table_header.groups = 0u;
    CHECK(take_snapshot() == 0);
    CHECK(snapshot_at(0) == 0u);
    world.table_header.groups = reinterpret_cast<uintptr_t>(world.groups.data());

    // 7. Off-thread guard returns VISE_ERR_UNAVAILABLE.
    g_thread_ok = false;
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_get_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(door_snapshot_hash, ctx) == VISE_ERR_UNAVAILABLE);
        ctx.push_u64(kDoor1);
        CHECK(registry.invoke(door_get_info_hash, ctx) == VISE_ERR_UNAVAILABLE);
        CHECK(registry.invoke(door_get_pos_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;

    // 8. Hardware fault inside read_bytes is caught by invoke_guarded and disables natives.
    world.fault_on_read = true;
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_get_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }
    CHECK(world.fault_callbacks == 1);
    CHECK(state.disabled.load(std::memory_order_acquire));
    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_get_count_hash, ctx) == VISE_ERR_UNAVAILABLE);
    }

    clear_thread_door_snapshot();
    g_world = nullptr;
}

void test_image_bounds_and_default_guarded_reads()
{
    using namespace vise::core;

    FakeDoorWorld world{};
    world.init(4u, 8u);

    const uintptr_t vt_addr = reinterpret_cast<uintptr_t>(world.valid_vtable.data());
    const uintptr_t code_addr = reinterpret_cast<uintptr_t>(&world.dummy_code);
    const uintptr_t low_addr = (std::min)(vt_addr, code_addr);
    const uintptr_t high_addr = (std::max)(vt_addr + sizeof(world.valid_vtable),
                                           code_addr + sizeof(world.dummy_code));
    constexpr uint32_t kExtendedImageSize = 0x0D06D000u;
    CHECK(high_addr - low_addr < kExtendedImageSize);

    const uint32_t obj_h = world.objects.occupy(
        1u, 1u, vt_addr, reinterpret_cast<uintptr_t>(&world.dummy_archetype), entity_type_object,
        42.0f, -15.5f, 7.25f);

    constexpr uint64_t kOkDoor = 0x123456789ABCDEF1ull;
    constexpr uint64_t kBadVtableDoor = 0x123456789ABCDEF2ull;
    world.put_door(1u, 0u, 0u, kOkDoor, obj_h, 0x01070000u, 0x3800u, 0x3800u, 0x3C00u, vt_addr);
    // Out-of-image vtable below image_base must be rejected.
    world.put_door(1u, 1u, 1u, kBadVtableDoor, obj_h, 0x01070000u, 0x3800u, 0x3800u, 0x3C00u,
                   low_addr - 0x40u);

    // Use real default guarded memory reads (read_bytes == nullptr).
    NativeRegistry registry;
    DoorNativesState state{};
    state.game.image_base = low_addr;
    state.game.image_size = kExtendedImageSize;
    state.game.door_table_addr = reinterpret_cast<uintptr_t>(&world.table_header);
    state.game.object_pool_ptr_addr = reinterpret_cast<uintptr_t>(&world.objects.header_ptr);
    CHECK(register_door_natives(registry, state) == VISE_OK);

    {
        NativeCallContext ctx{};
        CHECK(registry.invoke(door_get_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 1);
    }
    {
        NativeCallContext ctx{};
        ctx.push_u64(kOkDoor);
        CHECK(registry.invoke(door_get_pos_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == 1u);
        const uint64_t lo = ctx.return_u64(1u);
        const uint64_t hi = ctx.return_u64(2u);
        const float x = std::bit_cast<float>(static_cast<uint32_t>(lo & 0xFFFFFFFFu));
        const float y = std::bit_cast<float>(static_cast<uint32_t>(lo >> 32u));
        const float z = std::bit_cast<float>(static_cast<uint32_t>(hi & 0xFFFFFFFFu));
        CHECK(std::fabs(x - 42.0f) < 1e-4f && std::fabs(y - (-15.5f)) < 1e-4f &&
              std::fabs(z - 7.25f) < 1e-4f);
    }
    {
        NativeCallContext ctx{};
        ctx.push_u64(kBadVtableDoor);
        CHECK(registry.invoke(door_get_info_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64(0u) == 0u);
    }

    clear_thread_door_snapshot();
}

} // namespace

int main()
{
    test_resolve_and_native_build_image_size();
    test_half_float_decoder_and_record_info();
    test_swiss_table_walk_lookup_pos_nearest_and_guards();
    test_image_bounds_and_default_guarded_reads();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_door_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    return 0;
}
