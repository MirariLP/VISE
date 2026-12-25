#include <vise/vehicle_cosmetics_natives.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

void write_u8(uint8_t* ptr, uint8_t v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_i32(uint8_t* ptr, int32_t v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_u32(uint8_t* ptr, uint32_t v)
{
    std::memcpy(ptr, &v, sizeof(v));
}

void write_ptr(uint8_t* ptr, const void* p)
{
    const auto bits = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p));
    std::memcpy(ptr, &bits, sizeof(bits));
}

void write_uptr(uint8_t* ptr, uintptr_t v)
{
    const auto bits = static_cast<uint64_t>(v);
    std::memcpy(ptr, &bits, sizeof(bits));
}

struct ComponentPoolSpan {
    uintptr_t base = 0u;
    uint64_t stride = 0u;
};

struct alignas(16) FakeVehicle {
    uint8_t bytes[0x100]{};
};

struct alignas(16) FakeShaderOwner {
    uint8_t bytes[0x200]{};
};

struct FakeCosmeticsWorld {
    static constexpr uint32_t kCompsPerEntity = 0x34u;
    static constexpr uint32_t kNumSlots = 4u;

    uint64_t veh1_lo = 0x1111222233334444ull;
    uint64_t veh1_hi = 0x5555666677778888ull;
    uint64_t veh2_lo = 0xAAAA1111BBBB2222ull;
    uint64_t veh2_hi = 0xCCCC3333DDDD4444ull;

    FakeVehicle veh1{};
    FakeVehicle veh2{};
    FakeShaderOwner shader_owner{};

    uint32_t comps_per_entity = kCompsPerEntity;
    std::array<uint16_t, kNumSlots * kCompsPerEntity> index_table{};
    std::array<ComponentPoolSpan, kCompsPerEntity> pools{};
    uintptr_t index_table_ptr = 0u;
    uintptr_t pools_ptr = 0u;

    std::vector<uint8_t> pool_c16;
    std::vector<uint8_t> pool_c1e;

    // Plate pipeline mock instrumentation.
    int get_c16_calls = 0;
    int get_plate_data_calls = 0;
    int set_plate_text_calls = 0;
    int apply_plate_shader_calls = 0;
    int get_plate_text_calls = 0;
    int last_set_start = -1;
    int last_set_max = -1;
    void* last_apply_owner = nullptr;
    void* last_apply_plate = nullptr;
    std::string last_set_text;
    char decoded_tls_buf[9]{};

    bool fault_on_resolve_vehicle = false;
    bool fault_on_get_plate_data = false;
    bool fault_on_set_plate_text = false;
    bool fault_on_apply_plate_shader = false;
    bool fault_on_get_plate_text = false;
    int fault_callback_count = 0;
    std::string last_fault_stage;

    // Shared offset-heap arena for g_PaintCatalog & g_VehiclePresetCatalog.
    std::vector<uint8_t> db_arena;
    uintptr_t item_db_base = 0u;
    uintptr_t paint_catalog_ptr = 0u;
    uintptr_t preset_catalog_ptr = 0u;

    // Light-group reverse array globals.
    uint32_t light_group_count = 0u;
    std::array<uint32_t, 8> light_groups{{
        0xC6A2C4F2u, // Headlights
        0xE3A0BAC9u, // Fullbeam
        0x3EDD8F5Cu, // DRL / Aux
        0xBD3F844Bu, // Interior
        0x6D5BC0DCu, // Brake
        0xE91D4563u, // Left indicator
        0xF9C8D7FCu, // Right indicator
        0x5D24F2B3u, // Taxi
    }};
    uintptr_t light_groups_ptr = 0u;

    uint8_t* c16_ptr(std::size_t dense) { return pool_c16.data() + dense * 0x100u; }
    uint8_t* c1e_ptr(std::size_t dense) { return pool_c1e.data() + dense * 0x540u; }

    void init()
    {
        index_table.fill(vise::core::vehicle_ecs_absent_index);

        veh1.bytes[vise::core::vehicle_entity_type_offset] = vise::core::vehicle_entity_type_expected;
        write_u32(veh1.bytes + vise::core::vehicle_ecs_handle_offset,
                  vise::core::vehicle_ecs_domain_tag | 1u);

        veh2.bytes[vise::core::vehicle_entity_type_offset] = vise::core::vehicle_entity_type_expected;
        write_u32(veh2.bytes + vise::core::vehicle_ecs_handle_offset,
                  vise::core::vehicle_ecs_domain_tag | 2u);

        pool_c16.assign(0x100u * 2u, 0u);
        pool_c1e.assign(0x540u * 2u, 0u);

        pools[vise::core::vehicle_ecs_comp_c16] = {reinterpret_cast<uintptr_t>(pool_c16.data()), 0x100u};
        pools[vise::core::vehicle_ecs_comp_c1e] = {reinterpret_cast<uintptr_t>(pool_c1e.data()), 0x540u};

        index_table[1u * kCompsPerEntity + vise::core::vehicle_ecs_comp_c16] = 0u;
        index_table[1u * kCompsPerEntity + vise::core::vehicle_ecs_comp_c1e] = 0u;
        // Vehicle 2 intentionally has C16 (with null owner) and no C1E.
        index_table[2u * kCompsPerEntity + vise::core::vehicle_ecs_comp_c16] = 1u;

        index_table_ptr = reinterpret_cast<uintptr_t>(index_table.data());
        pools_ptr = reinterpret_cast<uintptr_t>(pools.data());

        // Store a tagged shader owner pointer (low nibble 0x5, masked & ~0xF in 0x0037D880).
        const uintptr_t tagged_owner = reinterpret_cast<uintptr_t>(&shader_owner) | uintptr_t{0x5u};
        write_uptr(c16_ptr(0u) + vise::core::vehicle_c16_shader_owner_offset, tagged_owner);

        // Seed initial cached plate text "VICE01" on veh1's CVehicleModComponent + 0x508.
        std::memcpy(c1e_ptr(0u) + vise::core::vehicle_mod_cached_plate_text_offset, "VICE01\0\0", 8u);
        // Set unrelated dirty flag bit 0x04 so we verify bit 0 OR preserves neighbor bits.
        write_u8(c1e_ptr(0u) + vise::core::vehicle_mod_plate_dirty_flags_offset, 0x04u);

        init_catalogs();

        light_group_count = static_cast<uint32_t>(light_groups.size());
        light_groups_ptr = reinterpret_cast<uintptr_t>(light_groups.data());
    }

    void init_catalogs()
    {
        using namespace vise::core;
        db_arena.assign(0x2000u, 0u);
        item_db_base = reinterpret_cast<uintptr_t>(db_arena.data());
        auto at = [&](uint32_t off) { return db_arena.data() + off; };

        // Paint metadata structs:
        //   Meta1: staticPaletteIdx = -1 -> uses direct +0x14 packedRGBA (0xFF112233)
        //   Meta2: staticPaletteIdx = 7 (>= 0), entry cachedRGBA populated (0xFF445566)
        //   Meta3: staticPaletteIdx = 12 (>= 0), entry cachedRGBA at default sentinel (0xFF000000),
        //          falls back to meta +0x14 packedRGBA (0xFF778899)
        //   Meta4: staticPaletteIdx = -1 -> direct opaque black (0xFF000000) despite non-default cachedRGBA
        //   Entry5: null meta -> falls back to entry cachedRGBA (0xFFAABBCC)
        constexpr uint32_t kMeta1 = 0x100u;
        constexpr uint32_t kMeta2 = 0x140u;
        constexpr uint32_t kMeta3 = 0x180u;
        constexpr uint32_t kMeta4 = 0x1C0u;

        constexpr uint32_t kPaint1 = 0x200u;    // hash 0x10000010 (valid)
        constexpr uint32_t kPaintDead = 0x2A0u; // hash 0x15000000 (valid=0 -> skipped)
        constexpr uint32_t kPaint2 = 0x340u;    // hash 0x20000020 (valid)
        constexpr uint32_t kPaint3 = 0x3E0u;    // hash 0x30000030 (valid)
        constexpr uint32_t kPaint4 = 0x480u;    // hash 0x40000040 (valid)
        constexpr uint32_t kPaint5 = 0x520u;    // hash 0x50000050 (valid, null meta)

        auto fill_meta = [&](uint32_t off, uint32_t hash, int32_t palette_idx, uint32_t rgba) {
            write_u32(at(off) + paint_meta_hash_offset, hash);
            write_i32(at(off) + paint_meta_static_palette_idx_offset, palette_idx);
            write_u32(at(off) + paint_meta_packed_rgba_offset, rgba);
        };
        auto fill_paint = [&](uint32_t off, uint32_t meta_off, uint8_t valid, uint32_t hash,
                              uint32_t cached_rgba) {
            if (meta_off != 0u)
                write_ptr(at(off) + paint_entry_meta_offset, at(meta_off));
            write_u8(at(off) + paint_entry_valid_offset, valid);
            write_u32(at(off) + paint_entry_hash_offset, hash);
            write_u32(at(off) + paint_entry_cached_rgba_offset, cached_rgba);
        };

        fill_meta(kMeta1, 0x10000010u, -1, 0xFF112233u);
        fill_meta(kMeta2, 0x20000020u, 7, 0x00000000u);
        fill_meta(kMeta3, 0x30000030u, 12, 0xFF778899u);
        fill_meta(kMeta4, 0x40000040u, -1, 0xFF000000u);

        fill_paint(kPaint1, kMeta1, 1u, 0x10000010u, 0xFF999999u);
        fill_paint(kPaintDead, kMeta1, 0u, 0x15000000u, 0xFFDEAD00u);
        fill_paint(kPaint2, kMeta2, 1u, 0x20000020u, 0xFF445566u);
        fill_paint(kPaint3, kMeta3, 1u, 0x30000030u, paint_entry_default_cached_rgba);
        fill_paint(kPaint4, kMeta4, 1u, 0x40000040u, 0xFF887766u);
        fill_paint(kPaint5, 0u, 1u, 0x50000050u, 0xFFAABBCCu);

        // Paint catalog offsets: [Paint1, 0 (empty hole), PaintDead (valid=0), Paint2, Paint3, Paint4, Paint5]
        constexpr uint32_t kPaintOffsets = 0x600u;
        constexpr uint32_t kPaintCat = 0x640u;
        const std::array<uint32_t, 7> paint_offs{{
            kPaint1, 0u, kPaintDead, kPaint2, kPaint3, kPaint4, kPaint5,
        }};
        for (std::size_t i = 0u; i < paint_offs.size(); ++i)
            write_u32(at(kPaintOffsets) + i * sizeof(uint32_t), paint_offs[i]);

        write_u32(at(kPaintCat) + kCatalogCapacityOffset, static_cast<uint32_t>(paint_offs.size()));
        write_u32(at(kPaintCat) + kCatalogCountOffset, static_cast<uint32_t>(paint_offs.size()));
        write_ptr(at(kPaintCat) + kCatalogOffsetsOffset, at(kPaintOffsets));
        write_u8(at(kPaintCat) + kCatalogSortedOffset, 1u);
        write_u8(at(kPaintCat) + kCatalogDirtyOffset, 0u);
        paint_catalog_ptr = reinterpret_cast<uintptr_t>(at(kPaintCat));

        // Vehicle preset catalog: 3 valid entries + 1 zero-offset hole + 1 invalid (valid=0) + 1 zero-hash.
        constexpr uint32_t kPreset1 = 0x700u;
        constexpr uint32_t kPresetDead = 0x760u;
        constexpr uint32_t kPresetZeroHash = 0x7C0u;
        constexpr uint32_t kPreset2 = 0x820u;
        constexpr uint32_t kPreset3 = 0x880u;
        constexpr uint32_t kPresetOffsets = 0x900u;
        constexpr uint32_t kPresetCat = 0x940u;

        auto fill_preset = [&](uint32_t off, uint8_t valid, uint32_t hash) {
            write_u8(at(off) + kCatalogEntryValidOffset, valid);
            write_u32(at(off) + kCatalogEntryKeyOffset, hash);
        };
        fill_preset(kPreset1, 1u, 0x1AF8E89Au);
        fill_preset(kPresetDead, 0u, 0xDEAD1111u);
        fill_preset(kPresetZeroHash, 1u, 0u);
        fill_preset(kPreset2, 1u, 0x2BF9F9ABu);
        fill_preset(kPreset3, 1u, 0x3C0A0ABCu);

        const std::array<uint32_t, 6> preset_offs{{
            kPreset1, 0u, kPresetDead, kPresetZeroHash, kPreset2, kPreset3,
        }};
        for (std::size_t i = 0u; i < preset_offs.size(); ++i)
            write_u32(at(kPresetOffsets) + i * sizeof(uint32_t), preset_offs[i]);

        write_u32(at(kPresetCat) + kCatalogCapacityOffset, static_cast<uint32_t>(preset_offs.size()));
        write_u32(at(kPresetCat) + kCatalogCountOffset, static_cast<uint32_t>(preset_offs.size()));
        write_ptr(at(kPresetCat) + kCatalogOffsetsOffset, at(kPresetOffsets));
        write_u8(at(kPresetCat) + kCatalogSortedOffset, 0u);
        write_u8(at(kPresetCat) + kCatalogDirtyOffset, 1u);
        preset_catalog_ptr = reinterpret_cast<uintptr_t>(at(kPresetCat));
    }
};

FakeCosmeticsWorld* g_world = nullptr;
bool g_thread_ok = true;

void trigger_hardware_fault()
{
    // Trigger a real hardware SIGSEGV/AV without tripping UBSan's null-pointer check.
    const volatile uintptr_t addr = 0x40u;
    *reinterpret_cast<volatile int*>(addr) = 1;
}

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

uintptr_t mock_resolve_vehicle(const uint64_t* guid)
{
    if (!g_world || !guid)
        return 0u;
    if (g_world->fault_on_resolve_vehicle)
        trigger_hardware_fault();
    if (guid[0] == g_world->veh1_lo && guid[1] == g_world->veh1_hi)
        return reinterpret_cast<uintptr_t>(&g_world->veh1);
    if (guid[0] == g_world->veh2_lo && guid[1] == g_world->veh2_hi)
        return reinterpret_cast<uintptr_t>(&g_world->veh2);
    return 0u;
}

uintptr_t mock_get_c16(uint32_t ecs_handle)
{
    if (!g_world)
        return 0u;
    ++g_world->get_c16_calls;
    const uint32_t slot = ecs_handle & vise::core::vehicle_ecs_slot_mask;
    if (slot == 1u)
        return reinterpret_cast<uintptr_t>(g_world->c16_ptr(0u));
    if (slot == 2u)
        return reinterpret_cast<uintptr_t>(g_world->c16_ptr(1u));
    return 0u;
}

uintptr_t mock_get_plate_data(void* tagged_owner)
{
    if (!g_world)
        return 0u;
    ++g_world->get_plate_data_calls;
    if (g_world->fault_on_get_plate_data)
        trigger_hardware_fault();
    const uintptr_t clean = reinterpret_cast<uintptr_t>(tagged_owner) & ~uintptr_t{0xFu};
    if (clean != reinterpret_cast<uintptr_t>(&g_world->shader_owner))
        return 0u;
    // Matches 0x0037D880 returning shaderInst + 0x148 (with >= 0x90 readable bytes).
    return clean + 0x100u;
}

int mock_set_plate_text(void* plate_data, const char* ascii_text, int start_idx, int max_len)
{
    if (!g_world)
        return 0;
    ++g_world->set_plate_text_calls;
    if (g_world->fault_on_set_plate_text)
        trigger_hardware_fault();
    g_world->last_set_start = start_idx;
    g_world->last_set_max = max_len;
    g_world->last_set_text = ascii_text ? ascii_text : "";

    // Emulate 0x038A34C0 centering within 8 chars and storing glyph bytes at +0x80.
    std::memset(g_world->decoded_tls_buf, ' ', vise::core::vehicle_plate_max_chars);
    g_world->decoded_tls_buf[vise::core::vehicle_plate_max_chars] = '\0';
    const std::size_t len = std::min<std::size_t>(g_world->last_set_text.size(),
                                                  vise::core::vehicle_plate_max_chars);
    const std::size_t pad = (vise::core::vehicle_plate_max_chars - len) / 2u;
    std::memcpy(g_world->decoded_tls_buf + pad, g_world->last_set_text.data(), len);
    if (plate_data) {
        std::memcpy(static_cast<uint8_t*>(plate_data) + vise::core::vehicle_plate_glyphs_offset,
                    g_world->decoded_tls_buf, vise::core::vehicle_plate_max_chars);
    }
    return static_cast<int>(len);
}

void mock_apply_plate_shader(void* tagged_owner, void* plate_data)
{
    if (!g_world)
        return;
    ++g_world->apply_plate_shader_calls;
    if (g_world->fault_on_apply_plate_shader)
        trigger_hardware_fault();
    g_world->last_apply_owner = tagged_owner;
    g_world->last_apply_plate = plate_data;
}

const char* mock_get_plate_text(void*)
{
    if (!g_world)
        return nullptr;
    ++g_world->get_plate_text_calls;
    if (g_world->fault_on_get_plate_text)
        trigger_hardware_fault();
    return g_world->decoded_tls_buf;
}

void mock_on_fault(const char* stage, const void*, const vise::core::FaultReport&) noexcept
{
    if (!g_world)
        return;
    ++g_world->fault_callback_count;
    g_world->last_fault_stage = stage ? stage : "";
}

void wire_state(FakeCosmeticsWorld& world, vise::core::VehicleCosmeticsNativesState& state)
{
    state.thread_ready = &mock_thread_ready;
    state.resolve_vehicle = &mock_resolve_vehicle;
    state.get_visual_comp_c16 = nullptr; // exercise read-only CVehicleECS resolver by default
    state.get_plate_data = &mock_get_plate_data;
    state.set_plate_text = &mock_set_plate_text;
    state.apply_plate_shader = &mock_apply_plate_shader;
    state.get_plate_text = &mock_get_plate_text;
    state.ecs_components_per_entity_addr = reinterpret_cast<uintptr_t>(&world.comps_per_entity);
    state.ecs_index_table_addr = reinterpret_cast<uintptr_t>(&world.index_table_ptr);
    state.ecs_pools_addr = reinterpret_cast<uintptr_t>(&world.pools_ptr);
    state.item_database_base_addr = reinterpret_cast<uintptr_t>(&world.item_db_base);
    state.paint_catalog_ptr_addr = reinterpret_cast<uintptr_t>(&world.paint_catalog_ptr);
    state.vehicle_preset_catalog_ptr_addr = reinterpret_cast<uintptr_t>(&world.preset_catalog_ptr);
    state.light_group_count_addr = reinterpret_cast<uintptr_t>(&world.light_group_count);
    state.light_group_hashes_ptr_addr = reinterpret_cast<uintptr_t>(&world.light_groups_ptr);
    state.read_bytes = &mock_read;
    state.write_bytes = &mock_write;
    state.on_fault = &mock_on_fault;
    state.disabled.store(false, std::memory_order_release);
}

void test_plate_validation_and_get_set()
{
    // Pure plate text validation checks.
    CHECK(vise::core::is_valid_vehicle_plate_text("A"));
    CHECK(vise::core::is_valid_vehicle_plate_text("VISE"));
    CHECK(vise::core::is_valid_vehicle_plate_text("LEONIDA6"));
    CHECK(vise::core::is_valid_vehicle_plate_text("V 6 - !"));
    CHECK(!vise::core::is_valid_vehicle_plate_text(nullptr));
    CHECK(!vise::core::is_valid_vehicle_plate_text(""));
    CHECK(!vise::core::is_valid_vehicle_plate_text("123456789")); // 9 chars > 8
    CHECK(!vise::core::is_valid_vehicle_plate_text("AB\nCD"));    // control char
    CHECK(!vise::core::is_valid_vehicle_plate_text("AB\x7F"));    // DEL
    CHECK(!vise::core::is_valid_vehicle_plate_text("VISE\xC3\xA9")); // non-ASCII

    FakeCosmeticsWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::VehicleCosmeticsNativesState state{};
    wire_state(world, state);
    CHECK(vise::core::register_vehicle_cosmetics_natives(registry, state) == VISE_OK);

    // 1. Read initial cached plate text from CVehicleModComponent + 0x508.
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(static_cast<int32_t>(sizeof(buf)));
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 6);
        CHECK(std::string_view(buf) == "VICE01");
    }

    // Buffer too small (6 chars need 7 bytes with NUL) -> writes '\0' and returns 0.
    {
        char tiny[6]{'x', 'x', 'x', 'x', 'x', 'x'};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(tiny);
        ctx.push_i32(static_cast<int32_t>(sizeof(tiny)));
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && tiny[0] == '\0');
    }

    // Invalid output buffer or size < 1 -> VISE_ERR_INVALID_ARG.
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(nullptr);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_ERR_INVALID_ARG);
    }
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_ERR_INVALID_ARG);
    }
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(-4);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_ERR_INVALID_ARG);
    }

    // Absent C1E (veh2) or null handle -> writes '\0' and returns 0.
    {
        char buf[16]{'Z', 'Z', 0};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh2_lo);
        ctx.push_u64(world.veh2_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && buf[0] == '\0');
    }

    // 2. Set live custom plate text via C16 -> 0x0037D880 -> 0x038A34C0 + 0x03D3B2B0.
    {
        const char* plate = "VISE";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
        CHECK(world.get_plate_data_calls == 1);
        CHECK(world.set_plate_text_calls == 1);
        CHECK(world.apply_plate_shader_calls == 1);
        CHECK(world.get_plate_text_calls == 1);
        CHECK(world.last_set_text == "VISE");
        CHECK(world.last_set_start == 0 && world.last_set_max == 8);
        CHECK(world.last_apply_plate == &world.shader_owner.bytes[0x100]);
        // Dirty bit 0 set while preserving unrelated bit 0x04 -> 0x05.
        CHECK(world.c1e_ptr(0u)[vise::core::vehicle_mod_plate_dirty_flags_offset] == 0x05u);
    }

    // Read back mirrored 8-char centered plate ("  VISE  ") via _GET_VEHICLE_PLATE_TEXT.
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(9); // exact fit: 8 chars + NUL
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 8);
        CHECK(std::string_view(buf) == "  VISE  ");
    }

    // Exact 8-char text without get_plate_text callback falls back to mirroring input directly.
    state.get_plate_text = nullptr;
    state.get_visual_comp_c16 = &mock_get_c16;
    {
        const char* plate = "LEONIDA6";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 1u);
        CHECK(world.get_c16_calls == 1);
    }
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 8);
        CHECK(std::string_view(buf) == "LEONIDA6");
    }
    state.get_plate_text = &mock_get_plate_text;
    state.get_visual_comp_c16 = nullptr;

    // 3. Reject invalid inputs: empty, >8 chars, control/non-ASCII, null pointer, veh with null owner.
    auto try_set = [&](uint64_t lo, uint64_t hi, const char* s) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(lo);
        ctx.push_u64(hi);
        ctx.push_ptr(s);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        return ctx.return_u64() != 0u;
    };
    const int calls_before = world.set_plate_text_calls;
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, ""));
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, "123456789"));
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, "BAD\tPLT"));
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, "NON\x80" "ASC"));
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, nullptr));
    CHECK(!try_set(0u, 0u, "VISE"));
    CHECK(!try_set(world.veh2_lo, world.veh2_hi, "VISE")); // null taggedShaderOwner on veh2
    CHECK(world.set_plate_text_calls == calls_before);

    // 4. Corrupt/empty cached plate bytes at modComp+0x508 return 0 cleanly.
    std::memcpy(world.c1e_ptr(0u) + vise::core::vehicle_mod_cached_plate_text_offset,
                "A\x01" "BC\0\0\0\0", 8u);
    {
        char buf[16]{'Z', 'Z', 0};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && buf[0] == '\0');
    }
    std::memset(world.c1e_ptr(0u) + vise::core::vehicle_mod_cached_plate_text_offset, 0, 8u);
    {
        char buf[16]{'Z', 'Z', 0};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && buf[0] == '\0');
    }

    // Wrong entity type byte on CVehicle is rejected cleanly.
    world.veh1.bytes[vise::core::vehicle_entity_type_offset] = 3u;
    CHECK(!try_set(world.veh1_lo, world.veh1_hi, "VISE"));
    {
        char buf[16]{'Z', 'Z', 0};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0 && buf[0] == '\0');
    }
    world.veh1.bytes[vise::core::vehicle_entity_type_offset] = vise::core::vehicle_entity_type_expected;

    g_world = nullptr;
}

void test_paint_preset_and_light_group_catalogs()
{
    FakeCosmeticsWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::VehicleCosmeticsNativesState state{};
    wire_state(world, state);
    CHECK(vise::core::register_vehicle_cosmetics_natives(registry, state) == VISE_OK);

    // 1. g_PaintCatalog: 5 valid entries (skipping 0-offset hole and valid==0 entry).
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_paint_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 5);
    }

    auto paint_at = [&](int32_t idx, uint32_t& out_hash, uint32_t& out_rgba) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(idx);
        CHECK(registry.invoke(vise::core::get_paint_info_at_hash, ctx) == VISE_OK);
        out_hash = static_cast<uint32_t>(ctx.return_u64(0u));
        out_rgba = static_cast<uint32_t>(ctx.return_u64(1u));
    };

    uint32_t h = 0u;
    uint32_t rgba = 0u;
    // Entry 0: staticPaletteIdx = -1 -> direct meta +0x14 (0xFF112233)
    paint_at(0, h, rgba);
    CHECK(h == 0x10000010u && rgba == 0xFF112233u);
    // Entry 1: staticPaletteIdx = 7 (>= 0), populated entry cachedRGBA (0xFF445566)
    paint_at(1, h, rgba);
    CHECK(h == 0x20000020u && rgba == 0xFF445566u);
    // Entry 2: staticPaletteIdx = 12 (>= 0), default sentinel cachedRGBA -> falls back to meta +0x14
    paint_at(2, h, rgba);
    CHECK(h == 0x30000030u && rgba == 0xFF778899u);
    // Entry 3: staticPaletteIdx = -1 -> opaque black meta +0x14 (0xFF000000)
    paint_at(3, h, rgba);
    CHECK(h == 0x40000040u && rgba == 0xFF000000u);
    // Entry 4: null meta -> falls back to entry cachedRGBA (0xFFAABBCC)
    paint_at(4, h, rgba);
    CHECK(h == 0x50000050u && rgba == 0xFFAABBCCu);
    // Out of bounds -> (0, 0).
    paint_at(-1, h, rgba);
    CHECK(h == 0u && rgba == 0u);
    paint_at(5, h, rgba);
    CHECK(h == 0u && rgba == 0u);

    // 2. _GET_PAINT_RGB lookup (sorted binary search + linear fallback across holes).
    auto paint_rgb = [&](uint32_t paint_hash, uint32_t& out_rgba) -> bool {
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(paint_hash);
        CHECK(registry.invoke(vise::core::get_paint_rgb_hash, ctx) == VISE_OK);
        out_rgba = static_cast<uint32_t>(ctx.return_u64(1u));
        return ctx.return_u64(0u) != 0u;
    };
    CHECK(paint_rgb(0x10000010u, rgba) && rgba == 0xFF112233u);
    CHECK(paint_rgb(0x20000020u, rgba) && rgba == 0xFF445566u);
    CHECK(paint_rgb(0x30000030u, rgba) && rgba == 0xFF778899u);
    CHECK(paint_rgb(0x40000040u, rgba) && rgba == 0xFF000000u);
    CHECK(paint_rgb(0x50000050u, rgba) && rgba == 0xFFAABBCCu);
    CHECK(!paint_rgb(0x15000000u, rgba) && rgba == 0u); // valid==0 entry rejected
    CHECK(!paint_rgb(0x99999999u, rgba) && rgba == 0u); // absent
    CHECK(!paint_rgb(0u, rgba) && rgba == 0u);          // zero hash

    // Unsorted / dirty catalog uses linear scan cleanly too.
    write_u8(world.db_arena.data() + 0x640u + vise::core::kCatalogSortedOffset, 0u);
    write_u8(world.db_arena.data() + 0x640u + vise::core::kCatalogDirtyOffset, 1u);
    CHECK(paint_rgb(0x30000030u, rgba) && rgba == 0xFF778899u);
    CHECK(paint_rgb(0x10000010u, rgba) && rgba == 0xFF112233u);

    // 3. g_VehiclePresetCatalog: 3 valid entries (skipping hole, valid==0, zero-hash).
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_preset_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 3);
    }
    auto preset_at = [&](int32_t idx) -> uint32_t {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(idx);
        CHECK(registry.invoke(vise::core::get_vehicle_preset_at_hash, ctx) == VISE_OK);
        return static_cast<uint32_t>(ctx.return_u64());
    };
    CHECK(preset_at(0) == 0x1AF8E89Au);
    CHECK(preset_at(1) == 0x2BF9F9ABu);
    CHECK(preset_at(2) == 0x3C0A0ABCu);
    CHECK(preset_at(-1) == 0u);
    CHECK(preset_at(3) == 0u);

    // 4. g_LightGroupHashesByBitIdx: 8 entries + bounds checks + corrupt count cap (>64).
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 8);
    }
    for (int32_t i = 0; i < 8; ++i) {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(i);
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_at_hash, ctx) == VISE_OK);
        CHECK(static_cast<uint32_t>(ctx.return_u64()) == world.light_groups[static_cast<std::size_t>(i)]);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(-1);
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(8);
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    // Corrupt count > 64 is rejected cleanly.
    world.light_group_count = 65u;
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }
    {
        vise::core::NativeCallContext ctx{};
        ctx.push_i32(0);
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_at_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    // Empty table (count == 0 with null array pointer) returns 0 cleanly.
    world.light_group_count = 0u;
    world.light_groups_ptr = 0u;
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_light_group_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }

    // Null catalog pointers fail safely without crashing.
    world.paint_catalog_ptr = 0u;
    world.preset_catalog_ptr = 0u;
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_paint_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }
    {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(vise::core::get_vehicle_preset_count_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == -1);
    }

    g_world = nullptr;
}

void test_fault_guard_latch_and_thread_guard()
{
    FakeCosmeticsWorld world{};
    world.init();
    g_world = &world;

    vise::core::NativeRegistry registry;
    vise::core::VehicleCosmeticsNativesState state{};
    wire_state(world, state);
    CHECK(vise::core::register_vehicle_cosmetics_natives(registry, state) == VISE_OK);

    const std::array<uint64_t, 9> all_hashes{{
        vise::core::set_vehicle_plate_text_hash,
        vise::core::get_vehicle_plate_text_hash,
        vise::core::get_paint_count_hash,
        vise::core::get_paint_info_at_hash,
        vise::core::get_paint_rgb_hash,
        vise::core::get_vehicle_preset_count_hash,
        vise::core::get_vehicle_preset_at_hash,
        vise::core::get_vehicle_light_group_count_hash,
        vise::core::get_vehicle_light_group_at_hash,
    }};

    // Thread-ready gate blocks all 9 natives with VISE_ERR_UNAVAILABLE.
    g_thread_ok = false;
    for (uint64_t hash : all_hashes) {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(hash, ctx) == VISE_ERR_UNAVAILABLE);
    }
    g_thread_ok = true;

    // Hardware fault inside set_plate_text is caught by invoke_guarded, invokes on_fault,
    // and latches state.disabled = true so all subsequent calls return VISE_ERR_UNAVAILABLE.
    world.fault_on_set_plate_text = true;
    {
        const char* plate = "FAULT";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    CHECK(world.fault_callback_count == 1);
    CHECK(world.last_fault_stage == "set_plate_text");
    CHECK(state.disabled.load(std::memory_order_acquire));
    CHECK(world.apply_plate_shader_calls == 0);

    world.fault_on_set_plate_text = false;
    for (uint64_t hash : all_hashes) {
        vise::core::NativeCallContext ctx{};
        CHECK(registry.invoke(hash, ctx) == VISE_ERR_UNAVAILABLE);
    }

    // Re-enable and verify fault latch inside apply_plate_shader too.
    state.disabled.store(false, std::memory_order_release);
    world.fault_on_apply_plate_shader = true;
    {
        const char* plate = "CRASH2";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    CHECK(world.fault_callback_count == 2);
    CHECK(world.last_fault_stage == "apply_plate_shader");
    CHECK(state.disabled.load(std::memory_order_acquire));

    // Verify fault latches on get_plate_data, get_plate_text, and resolve_vehicle too.
    state.disabled.store(false, std::memory_order_release);
    world.fault_on_apply_plate_shader = false;
    world.fault_on_get_plate_data = true;
    {
        const char* plate = "CRASH3";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    CHECK(world.fault_callback_count == 3);
    CHECK(world.last_fault_stage == "get_plate_data");
    CHECK(state.disabled.load(std::memory_order_acquire));

    state.disabled.store(false, std::memory_order_release);
    world.fault_on_get_plate_data = false;
    world.fault_on_get_plate_text = true;
    {
        const char* plate = "CRASH4";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(plate);
        CHECK(registry.invoke(vise::core::set_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_u64() == 0u);
    }
    CHECK(world.fault_callback_count == 4);
    CHECK(world.last_fault_stage == "get_plate_text");
    CHECK(state.disabled.load(std::memory_order_acquire));

    state.disabled.store(false, std::memory_order_release);
    world.fault_on_get_plate_text = false;
    world.fault_on_resolve_vehicle = true;
    {
        char buf[16]{};
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(world.veh1_lo);
        ctx.push_u64(world.veh1_hi);
        ctx.push_ptr(buf);
        ctx.push_i32(16);
        CHECK(registry.invoke(vise::core::get_vehicle_plate_text_hash, ctx) == VISE_OK);
        CHECK(ctx.return_i32() == 0);
    }
    CHECK(world.fault_callback_count == 5);
    CHECK(world.last_fault_stage == "resolve_vehicle");
    CHECK(state.disabled.load(std::memory_order_acquire));

    g_world = nullptr;
}

} // namespace

int main()
{
    test_plate_validation_and_get_set();
    test_paint_preset_and_light_group_catalogs();
    test_fault_guard_latch_and_thread_guard();
    if (g_failures != 0) {
        std::fprintf(stderr, "vise_vehicle_cosmetics_natives_tests: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("vise_vehicle_cosmetics_natives_tests ok\n");
    return 0;
}
