#include <vise/weapon_dye.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace vise::core;

int g_failures = 0;

void check(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

template <typename T>
T get(const void* p, std::size_t offset)
{
    T v{};
    std::memcpy(&v, static_cast<const uint8_t*>(p) + offset, sizeof(v));
    return v;
}

template <typename T>
void put(void* p, std::size_t offset, T v)
{
    std::memcpy(static_cast<uint8_t*>(p) + offset, &v, sizeof(v));
}

constexpr uint32_t kGroups = 4u;
constexpr uint32_t kCobalt = 0xFF9F5C24u;
constexpr uint32_t kStockPreset = 0xEE752718u;
constexpr uint64_t kStockTexture = 0x881F432D634DDD2Dull;
constexpr uint32_t kStockSwatches = 9u; // six dyes, a wrap, two palettes

// The game's tables with one stock dye per zone, one more dye row and two zone
// lists (three zones each), one of which also takes an unrelated item.
struct World {
    std::vector<uint64_t> arena = std::vector<uint64_t>(1u << 17);
    std::size_t cursor = 0x100u;
    std::size_t limit = arena.size() * 8u;
    WeaponCatalogHeader colours{};
    WeaponCatalogHeader items{};
    WeaponCatalogHeader lists{};
    DyeSwatchMap swatches{};
    DyeSwatchMap presets{};
    std::vector<uint8_t*> list_metas;

    uint8_t* take(std::size_t size)
    {
        cursor = (cursor + 15u) & ~std::size_t{15u};
        if (cursor + size > limit)
            return nullptr;
        auto* p = base() + cursor;
        cursor += size;
        std::memset(p, 0xCD, size); // the game's allocator does not clear
        return p;
    }
    uint8_t* base() { return reinterpret_cast<uint8_t*>(arena.data()); }
    static void* alloc(void* user, size_t size) noexcept { return static_cast<World*>(user)->take(size); }

    uint8_t* zeroed(std::size_t size)
    {
        auto* p = take(size);
        std::memset(p, 0, size);
        return p;
    }

    void array(uint8_t* at, std::size_t offset, const void* data, uint32_t count)
    {
        put<uint32_t>(at, offset, count);
        put<uint32_t>(at, offset + 4u, count);
        put<const void*>(at, offset + 8u, data);
    }

    uint8_t* entry(std::size_t size, uint8_t* meta, uint32_t key)
    {
        auto* e = zeroed(size);
        put<uint64_t>(e, 0u, 0x1111u);
        put<uint16_t>(e, 0x08u, 7u); // tracked: must not be copied
        put<uint8_t*>(e, 0x10u, meta);
        put<uint32_t>(e, 0x18u, 0x100u);
        put<uint32_t>(e, 0x20u, key);
        return e;
    }

    void catalog(WeaponCatalogHeader& h, std::vector<uint8_t*> rows)
    {
        std::sort(rows.begin(), rows.end(),
                  [](auto* a, auto* b) { return get<uint32_t>(a, 0x20u) < get<uint32_t>(b, 0x20u); });
        auto* offsets = zeroed(rows.size() * 4u);
        for (std::size_t i = 0u; i < rows.size(); ++i)
            put<uint32_t>(offsets, i * 4u, static_cast<uint32_t>(rows[i] - base()));
        h.capacity = h.count = static_cast<uint32_t>(rows.size());
        h.offsets = reinterpret_cast<uint64_t>(offsets);
        h.sorted = 1u;
    }

    uint8_t* insert(DyeSwatchMap& map, std::size_t group_size, std::size_t slot_size, uint32_t key)
    {
        for (uint32_t n = 0u;; ++n) {
            auto* group = map.data + ((key >> 7u) + n) % kGroups * group_size;
            for (std::size_t i = 0u; i < 16u; ++i) {
                if (group[i] != 0x80u)
                    continue;
                auto* slot = group + 16u + i * slot_size;
                group[i] = key & 0x7Fu;
                put<uint32_t>(slot, 0u, key);
                ++map.rows;
                return slot;
            }
        }
    }

    uint8_t* swatch(uint32_t key, uint32_t colour)
    {
        auto* slot = insert(swatches, kDyeSwatchGroupSize, kDyeSwatchSlotSize, key);
        put<uint32_t>(slot, 8u, colour);
        put<uint32_t>(slot, 0x20u, 0xC6AC223Eu);
        return slot;
    }

    void pattern(uint8_t* slot, uint64_t texture, uint32_t first, uint32_t second)
    {
        auto* p = zeroed(kDyeSwatchPatternSize);
        put<uint64_t>(p, 0u, texture);
        put<uint32_t>(p, 0x28u, first);
        put<uint32_t>(p, 0x2Cu, second);
        put<uint32_t>(p, 0x54u, 0x3F800000u);
        put<uint8_t*>(slot, 0x18u, p);
    }

    DyeSwatchMap map(std::size_t group_size)
    {
        DyeSwatchMap m{kGroups, 0u, zeroed(kGroups * group_size)};
        for (uint32_t g = 0u; g < kGroups; ++g)
            std::memset(m.data + g * group_size, 0x80, 16u);
        return m;
    }

    void load()
    {
        std::vector<uint8_t*> colour_rows;
        std::vector<uint8_t*> item_rows;
        list_metas.clear();
        for (uint32_t i = 0u; i <= kDyeZones; ++i) {
            const uint32_t item_id = i < kDyeZones ? kDyeTemplates[i] : 0x70000001u;
            const uint32_t colour_id = 0x1000u + i;
            auto* cm = zeroed(kDyeColourMetaSize);
            put<uint32_t>(cm, 0x08u, colour_id);
            put<uint32_t>(cm, 0x20u, 0x28F1FF21u + i);
            put<uint32_t>(cm, 0x28u, kCobalt);
            put<uint32_t>(cm, 0x2Cu, kCobalt);
            colour_rows.push_back(entry(kDyeColourEntrySize, cm, colour_id));

            auto* im = zeroed(kDyeItemMetaSize);
            auto* ids = zeroed(4u);
            put<uint32_t>(ids, 0u, colour_id);
            put<uint32_t>(im, 0x08u, item_id);
            put<uint32_t>(im, 0x0Cu, 0x5107u + i);
            array(im, 0x30u, ids, 1u);
            auto* e = entry(kDyeItemEntrySize, im, item_id);
            auto* resolved = zeroed(8u);
            put<uint8_t*>(resolved, 0u, colour_rows.back());
            auto* pairs = zeroed(8u);
            for (uint8_t k = 0u; k < 8u; ++k)
                pairs[k] = static_cast<uint8_t>(k + i);
            array(e, 0x28u, resolved, 1u);
            array(e, 0x38u, pairs, 4u);
            item_rows.push_back(e);
        }
        // One stock wrap: an item that names a pattern and a finish.
        auto* wrap_ids = zeroed(8u);
        auto* wrap_rows = zeroed(16u);
        for (uint32_t i = 0u; i < 2u; ++i) {
            auto* m = zeroed(kDyeColourMetaSize);
            put<uint32_t>(m, 0x08u, 0x2000u + i);
            put<uint32_t>(m, 0x20u, 0x96B03B08u);
            put<uint32_t>(m, 0x28u, kStockPreset);
            put<uint32_t>(m, 0x2Cu, i == 0u ? 3u : 0u);
            colour_rows.push_back(entry(kDyeColourEntrySize, m, 0x2000u + i));
            put<uint32_t>(wrap_ids, i * 4u, 0x2000u + i);
            put<uint8_t*>(wrap_rows, i * 8u, colour_rows.back());
        }
        auto* wrap_meta = zeroed(kDyeItemMetaSize);
        put<uint32_t>(wrap_meta, 0x08u, kWrapDefaultLike);
        put<uint32_t>(wrap_meta, 0x0Cu, 0xF565C476u);
        array(wrap_meta, 0x30u, wrap_ids, 2u);
        item_rows.push_back(entry(kDyeItemEntrySize, wrap_meta, kWrapDefaultLike));
        array(item_rows.back(), 0x28u, wrap_rows, 2u);
        array(item_rows.back(), 0x38u, zeroed(8u), 4u);
        catalog(colours, colour_rows);
        catalog(items, item_rows);

        std::vector<uint8_t*> list_rows;
        for (uint32_t l = 0u; l < 2u; ++l) {
            auto* ids = zeroed(16u);
            for (uint32_t k = 0u; k < 3u; ++k)
                put<uint32_t>(ids, k * 4u, kDyeTemplates[l * 3u + k]);
            put<uint32_t>(ids, 12u, 0x70000001u);
            auto* m = zeroed(0x20u);
            put<uint32_t>(m, 0x08u, 0x9000u + l);
            array(m, 0x10u, ids, 4u);
            list_metas.push_back(m);
            list_rows.push_back(entry(0x28u, m, 0x9000u + l));
        }
        auto* wraps = zeroed(4u);
        put<uint32_t>(wraps, 0u, kWrapDefaultLike);
        auto* wm = zeroed(0x20u);
        put<uint32_t>(wm, 0x08u, 0x9002u);
        array(wm, 0x10u, wraps, 1u);
        list_metas.push_back(wm);
        list_rows.push_back(entry(0x28u, wm, 0x9002u));
        catalog(lists, list_rows);

        swatches = map(kDyeSwatchGroupSize);
        for (const auto id : kDyeTemplates)
            swatch(id, kCobalt);
        pattern(swatch(kWrapDefaultLike, 0xFF6D6D6Du), kStockTexture, 0x0053A599u, 0x005D4F2Cu);
        pattern(swatch(kPaletteMatte.palette, 0xFF253B33u), 0x556D13B5E3F033D9ull, 0xFF1F1F1Fu, 0xFF62615Du);
        auto* metallic = swatch(kPaletteMetallic.palette, 0xFF415F67u);
        put<uint32_t>(metallic, 0x20u, 0xD07FED25u);
        pattern(metallic, 0x809DD704E3B79A8Aull, 0xFF2A2A2Au, 0u);

        presets = map(kPresetGroupSize);
        auto* preset = insert(presets, kPresetGroupSize, kPresetSlotSize, kStockPreset);
        put<uint32_t>(preset, 0x08u, 1u);
        put<uint32_t>(preset, 0x0Cu, 0xCA1EAA26u);
        for (const auto& [offset, count, stride] :
             {std::array<uint32_t, 3>{0x10u, 5u, 12u}, {0x20u, 3u, 12u}, {0x30u, 1u, 12u}, {0x40u, 2u, 24u}}) {
            auto* data = zeroed(count * stride);
            for (uint32_t i = 0u; i < count; ++i)
                put<uint32_t>(data, i * stride, 0xA0000000u + offset + i);
            array(preset, offset, data, count);
            put<uint32_t>(preset, offset, count + 7u); // room for more than it holds
        }
        auto* image = get<uint8_t*>(preset, 0x48u) + 24u;
        put<uint32_t>(image, 0u, 0xF4F6BFCCu);
        put<uint64_t>(image, 8u, kStockTexture);
        put<uint32_t>(image, 16u, 0xFFFFu);
    }

    WeaponDyeTables tables()
    {
        return {base(), &colours, &items, &lists, &swatches, &presets, &World::alloc, this};
    }

    // As the game looks a key up: binary search.
    uint8_t* find(const WeaponCatalogHeader& h, uint32_t key)
    {
        const auto* offsets = reinterpret_cast<const uint8_t*>(h.offsets);
        int lo = 0;
        int hi = static_cast<int>(h.count) - 1;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            auto* e = base() + get<uint32_t>(offsets, static_cast<std::size_t>(mid) * 4u);
            const auto k = get<uint32_t>(e, 0x20u);
            if (k == key)
                return e;
            if (k < key)
                lo = mid + 1;
            else
                hi = mid - 1;
        }
        return nullptr;
    }

    std::vector<uint32_t> list(std::size_t index)
    {
        const auto* m = list_metas[index];
        std::vector<uint32_t> ids(get<uint32_t>(m, 0x14u));
        std::memcpy(ids.data(), get<const void*>(m, 0x18u), ids.size() * 4u);
        return ids;
    }

    // The game's lookup in its hash maps: the slot.
    static uint8_t* find_slot(const DyeSwatchMap& m, std::size_t group_size, std::size_t slot_size, uint32_t key)
    {
        for (uint32_t g = (key >> 7u) & (kGroups - 1u), n = 0u; n < kGroups; ++n, g = (g + 1u) & (kGroups - 1u)) {
            auto* group = m.data + g * group_size;
            bool free = false;
            for (std::size_t i = 0u; i < 16u; ++i) {
                auto* slot = group + 16u + i * slot_size;
                if (group[i] == (key & 0x7Fu) && get<uint32_t>(slot, 0u) == key)
                    return slot;
                free = free || group[i] == 0x80u;
            }
            if (free)
                break;
        }
        return nullptr;
    }

    const uint8_t* find_swatch(uint32_t key)
    {
        const auto* slot = find_slot(swatches, kDyeSwatchGroupSize, kDyeSwatchSlotSize, key);
        return slot ? slot + 8u : nullptr;
    }

    uint8_t* find_preset(uint32_t key) { return find_slot(presets, kPresetGroupSize, kPresetSlotSize, key); }
};

WeaponDye dye(const char* name, uint32_t rgb)
{
    WeaponDye d;
    CHECK(make_weapon_dye(name, "Label", rgb, 200u, d) == VISE_OK);
    return d;
}

void check_dye(World& w, const WeaponDye& d, uint32_t colour)
{
    for (std::size_t z = 0u; z < kDyeZones; ++z) {
        auto* item = w.find(w.items, d.items[z]);
        auto* row = w.find(w.colours, d.colours[z]);
        auto* stock = w.find(w.items, kDyeTemplates[z]);
        CHECK(item && row && stock);
        if (!item || !row || !stock)
            return;
        CHECK(get<uint16_t>(item, 0x08u) == 0xFFFFu && get<uint16_t>(row, 0x08u) == 0xFFFFu);
        CHECK(get<uint8_t>(item, 0x19u) == 1u && get<uint8_t>(item, 0x1Au) == 0u);
        const auto* meta = get<const uint8_t*>(item, 0x10u);
        CHECK(get<uint32_t>(meta, 0x08u) == d.items[z]);
        CHECK(get<uint32_t>(meta, 0x0Cu) == 0x5107u + z); // the zone's slot
        CHECK(get<uint32_t>(meta, 0x34u) == 1u);
        CHECK(get<uint32_t>(get<const void*>(meta, 0x38u), 0u) == d.colours[z]);
        CHECK(get<uint32_t>(item, 0x2Cu) == 1u);
        CHECK(get<uint8_t*>(get<const void*>(item, 0x30u), 0u) == row);
        CHECK(get<uint32_t>(item, 0x3Cu) == 4u);
        CHECK(get<const void*>(item, 0x40u) != get<const void*>(stock, 0x40u));
        CHECK(std::memcmp(get<const void*>(item, 0x40u), get<const void*>(stock, 0x40u), 8u) == 0);
        const auto* cm = get<const uint8_t*>(row, 0x10u);
        CHECK(get<uint32_t>(cm, 0x08u) == d.colours[z]);
        CHECK(get<uint32_t>(cm, 0x20u) == 0x28F1FF21u + z); // the zone's colour class
        CHECK(get<uint32_t>(cm, 0x28u) == colour && get<uint32_t>(cm, 0x2Cu) == colour);
        const auto ids = w.list(z / 3u);
        CHECK(std::count(ids.begin(), ids.end(), d.items[z]) == 1);
        const auto* swatch = w.find_swatch(d.items[z]);
        CHECK(swatch && get<uint32_t>(swatch, 0u) == colour && get<uint32_t>(swatch, 0x18u) == 0xC6AC223Eu);
    }
}

void check_stock(World& w)
{
    for (std::size_t z = 0u; z < kDyeZones; ++z) {
        const auto* row = w.find(w.colours, 0x1000u + static_cast<uint32_t>(z));
        CHECK(row && get<uint32_t>(get<const void*>(row, 0x10u), 0x28u) == kCobalt);
        const auto* swatch = w.find_swatch(kDyeTemplates[z]);
        CHECK(swatch && get<uint32_t>(swatch, 0u) == kCobalt);
    }
}

void test_add_update_restore()
{
    World w;
    w.load();
    const auto colours = w.colours;
    const auto items = w.items;
    const auto list0 = w.list(0u);
    const auto map = std::vector<uint8_t>(w.swatches.data, w.swatches.data + kGroups * kDyeSwatchGroupSize);
    WeaponDyeRows rows;
    auto a = dye("ember", 0xFF5A1Fu);
    CHECK(rows.apply(w.tables(), a) == VISE_OK);
    CHECK(rows.apply_swatches(w.tables(), a));
    CHECK(w.items.count == items.count + 6u && w.colours.count == colours.count + 6u);
    check_dye(w, a, 0xFF1F5AFFu); // ABGR
    check_stock(w);
    CHECK(w.list(0u).size() == list0.size() + 3u);

    CHECK(rows.current(w.tables()));
    // Again: nothing is added or allocated.
    const auto cursor = w.cursor;
    CHECK(rows.apply(w.tables(), a) == VISE_OK && rows.apply_swatches(w.tables(), a));
    CHECK(w.cursor == cursor && w.swatches.rows == kStockSwatches + 6u);

    // A new colour changes the rows in place.
    a.rgb = 0x010203u;
    CHECK(rows.apply(w.tables(), a) == VISE_OK && rows.apply_swatches(w.tables(), a));
    check_dye(w, a, 0xFF030201u);

    const auto b = dye("mint", 0x3EB489u);
    CHECK(rows.apply(w.tables(), b) == VISE_OK && rows.apply_swatches(w.tables(), b));
    check_dye(w, a, 0xFF030201u);
    check_dye(w, b, 0xFF89B43Eu);

    rows.restore(w.tables());
    CHECK(std::memcmp(&w.colours, &colours, sizeof(colours)) == 0);
    CHECK(std::memcmp(&w.items, &items, sizeof(items)) == 0);
    CHECK(w.list(0u) == list0);
    CHECK(w.swatches.rows == kStockSwatches && !w.find_swatch(a.items[0]) && !w.find_swatch(b.items[5]));
    for (uint32_t g = 0u; g < kGroups; ++g)
        CHECK(std::memcmp(w.swatches.data + g * kDyeSwatchGroupSize, map.data() + g * kDyeSwatchGroupSize, 16u) == 0);
    check_stock(w);
    CHECK(rows.apply(w.tables(), a) == VISE_OK);
}

void test_reload()
{
    World w;
    w.load();
    WeaponDyeRows rows;
    const auto d = dye("ember", 0xFF5A1Fu);
    CHECK(rows.apply(w.tables(), d) == VISE_OK && rows.apply_swatches(w.tables(), d));
    w.load(); // the game built its tables again
    CHECK(!rows.current(w.tables()));
    const auto items = w.items;
    CHECK(rows.apply(w.tables(), d) == VISE_OK && rows.apply_swatches(w.tables(), d));
    check_dye(w, d, 0xFF1F5AFFu);
    rows.restore(w.tables());
    CHECK(std::memcmp(&w.items, &items, sizeof(items)) == 0);
    CHECK(w.list(1u).size() == 4u);
}

// Every refusal leaves the tables as they were.
void test_refusals()
{
    const auto d = dye("ember", 0xFF5A1Fu);
    const auto refused = [&](World& w, vise_status_t expected) {
        const auto colours = w.colours;
        const auto items = w.items;
        const auto lists = w.list(0u);
        WeaponDyeRows rows;
        CHECK(rows.apply(w.tables(), d) == expected);
        CHECK(std::memcmp(&w.colours, &colours, sizeof(colours)) == 0);
        CHECK(std::memcmp(&w.items, &items, sizeof(items)) == 0);
        CHECK(w.list(0u) == lists);
    };
    {
        World w;
        w.load();
        w.items.count = 0u; // not loaded
        refused(w, VISE_ERR_UNAVAILABLE);
    }
    {
        World w;
        w.load();
        put<uint32_t>(w.find(w.items, kDyeTemplates[4]), 0x2Cu, 0u); // not resolved
        refused(w, VISE_ERR_UNAVAILABLE);
    }
    {
        World w;
        w.load();
        put<uint32_t>(const_cast<void*>(get<const void*>(w.list_metas[1], 0x18u)), 0u, 5u); // zone in no list
        refused(w, VISE_ERR_UNAVAILABLE);
    }
    {
        World w;
        w.load();
        put<uint32_t>(w.find(w.items, 0x70000001u), 0x20u, d.items[2]); // id taken by the game
        refused(w, VISE_ERR_ALREADY_REGISTERED);
    }
    // Out of memory at every point: one byte short of enough, and all below.
    std::size_t need = 0u;
    {
        World w;
        w.load();
        const auto before = w.cursor;
        WeaponDyeRows rows;
        CHECK(rows.apply(w.tables(), d) == VISE_OK);
        need = w.cursor - before;
        std::printf("one dye takes %zu bytes in the test world\n", need);
    }
    for (std::size_t room = 0u; room < need; ++room) {
        World w;
        w.load();
        w.limit = w.cursor + room;
        refused(w, VISE_ERR_OUT_OF_MEMORY);
    }
}

void test_swatch_refusals()
{
    const auto d = dye("ember", 0xFF5A1Fu);
    World w;
    w.load();
    WeaponDyeRows rows;
    w.swatches.rows = kStockSwatches - 1u; // does not say what it holds
    CHECK(!rows.apply_swatches(w.tables(), d));
    w.swatches.rows = kStockSwatches;
    for (uint32_t k = 0u; w.swatches.rows < kGroups * 14u; ++k)
        w.swatch(0x55000000u + k * 0x83u, 1u); // full: a lookup must keep finding its end
    CHECK(!rows.apply_swatches(w.tables(), d));
    CHECK(w.swatches.rows == kGroups * 14u);
    auto t = w.tables();
    t.swatches = nullptr;
    CHECK(!rows.apply_swatches(t, d));
}

WeaponWrap wrap(const char* name, uint64_t texture)
{
    WeaponWrap out;
    CHECK(make_weapon_wrap(name, "Label", texture, kWrapDefaultLike, 900u, out) == VISE_OK);
    return out;
}

void check_wrap(World& w, const WeaponWrap& own)
{
    auto* item = w.find(w.items, own.item);
    auto* stock = w.find(w.items, own.like);
    CHECK(item && stock);
    if (!item || !stock)
        return;
    const auto* meta = get<const uint8_t*>(item, 0x10u);
    CHECK(get<uint32_t>(meta, 0x08u) == own.item && get<uint32_t>(meta, 0x0Cu) == 0xF565C476u);
    CHECK(get<uint32_t>(meta, 0x34u) == 2u && get<uint32_t>(item, 0x2Cu) == 2u);
    const uint32_t ids[] = {own.pattern, own.finish};
    for (uint32_t i = 0u; i < 2u; ++i) {
        auto* row = w.find(w.colours, ids[i]);
        CHECK(row && get<uint32_t>(get<const void*>(meta, 0x38u), i * 4u) == ids[i]);
        CHECK(get<uint8_t*>(get<const void*>(item, 0x30u), i * 8u) == row);
        if (!row)
            continue;
        const auto* m = get<const uint8_t*>(row, 0x10u);
        CHECK(get<uint32_t>(m, 0x08u) == ids[i] && get<uint32_t>(m, 0x28u) == own.preset);
        CHECK(get<uint32_t>(m, 0x2Cu) == (i == 0u ? 3u : 0u)); // the pattern's flags stay
        const auto* original = w.find(w.colours, 0x2000u + i);
        CHECK(get<uint32_t>(get<const void*>(original, 0x10u), 0x28u) == kStockPreset);
    }
    CHECK(w.list(2u) == (std::vector<uint32_t>{kWrapDefaultLike, own.item}));

    const auto* preset = w.find_preset(own.preset);
    const auto* from = w.find_preset(kStockPreset);
    CHECK(preset && from && get<uint32_t>(preset, 0x0Cu) == 0xCA1EAA26u);
    if (!preset || !from)
        return;
    const std::array<std::array<std::size_t, 2>, 4> arrays{{{0x10u, 12u}, {0x20u, 12u}, {0x30u, 12u}, {0x40u, 24u}}};
    for (const auto& [offset, stride] : arrays) {
        const auto count = get<uint32_t>(from, offset + 4u);
        const auto* a = get<const uint8_t*>(preset, offset + 8u);
        const auto* b = get<const uint8_t*>(from, offset + 8u);
        CHECK(get<uint32_t>(preset, offset) == count && get<uint32_t>(preset, offset + 4u) == count && a != b);
        CHECK(std::memcmp(a, b, offset == 0x40u ? 32u : count * stride) == 0); // up to the image's key
    }
    CHECK(get<uint64_t>(get<const void*>(preset, 0x48u), 32u) == own.texture);
    CHECK(get<uint64_t>(get<const void*>(from, 0x48u), 32u) == kStockTexture);

    const auto* swatch = w.find_swatch(own.item);
    const auto* stock_swatch = w.find_swatch(own.like);
    CHECK(swatch && stock_swatch && get<uint32_t>(swatch, 0u) == 0xFF6D6D6Du);
    if (!swatch || !stock_swatch)
        return;
    const auto* p = get<const uint8_t*>(swatch, 0x10u);
    const auto* q = get<const uint8_t*>(stock_swatch, 0x10u);
    CHECK(p != q && get<uint64_t>(p, 0u) == own.texture && get<uint64_t>(q, 0u) == kStockTexture);
    CHECK(std::memcmp(p + 8u, q + 8u, kDyeSwatchPatternSize - 8u) == 0);
}

void test_wrap()
{
    World w;
    w.load();
    const auto colours = w.colours;
    const auto items = w.items;
    WeaponDyeRows rows;
    const auto apply = [&](const WeaponWrap& own) {
        return rows.apply_preset(w.tables(), own) && rows.apply(w.tables(), own) == VISE_OK &&
               rows.apply_swatches(w.tables(), own);
    };
    auto a = wrap("hearts", 0x1122334455667788ull);
    CHECK(apply(a));
    CHECK(w.items.count == items.count + 1u && w.colours.count == colours.count + 2u && w.presets.rows == 2u);
    check_wrap(w, a);

    // Again: nothing is added or allocated. A new texture goes in in place.
    const auto cursor = w.cursor;
    CHECK(apply(a));
    a.texture = 0x99u;
    CHECK(apply(a));
    CHECK(w.cursor == cursor && w.presets.rows == 2u && w.swatches.rows == kStockSwatches + 1u);
    check_wrap(w, a);

    // Next to a dye, through a reload.
    const auto d = dye("ember", 0xFF5A1Fu);
    CHECK(rows.apply(w.tables(), d) == VISE_OK && rows.apply_swatches(w.tables(), d));
    check_wrap(w, a);
    w.load();
    CHECK(!rows.current(w.tables()));
    CHECK(rows.apply(w.tables(), d) == VISE_OK && rows.apply_swatches(w.tables(), d) && apply(a));
    CHECK(rows.current(w.tables()));
    check_wrap(w, a);
    check_dye(w, d, 0xFF1F5AFFu);

    rows.restore(w.tables());
    CHECK(w.items.count == items.count && w.colours.count == colours.count);
    CHECK(w.presets.rows == 1u && !w.find_preset(a.preset) && w.find_preset(kStockPreset));
    CHECK(w.swatches.rows == kStockSwatches && !w.find_swatch(a.item) && w.list(2u).size() == 1u);
}

// A wrap keeps its template while it is in the game, whatever is made again.
void test_wrap_like_change()
{
    World w;
    w.load();
    WeaponDyeRows rows;
    const auto a = wrap("hearts", 0x1122334455667788ull);
    CHECK(rows.apply_preset(w.tables(), a) && rows.apply(w.tables(), a) == VISE_OK &&
          rows.apply_swatches(w.tables(), a));
    auto b = a;
    b.like = kPaletteMetallic.palette; // has a swatch with a pattern, but is no wrap
    const auto same = [&] {
        CHECK(rows.apply_preset(w.tables(), b) && rows.apply(w.tables(), b) == VISE_OK &&
              rows.apply_swatches(w.tables(), b));
        check_wrap(w, a);
        CHECK(get<uint32_t>(w.find_swatch(a.item), 0x18u) == 0xC6AC223Eu);
    };
    same();
    w.load(); // all parts are made again
    same();
    CHECK(rows.like_of(b) == a.like);
    rows.restore(w.tables());
    CHECK(rows.like_of(b) == b.like && !rows.apply_preset(w.tables(), b)); // forgotten: the new one counts
}

// Taking a row out of a full group: rows that went past it stay findable.
void test_restore_keeps_probe_chains()
{
    const auto a = wrap("hearts", 0x1122334455667788ull);
    for (uint32_t past = 1u; past <= 20u; ++past) { // into the next group, and the one after
        World w;
        w.load();
        WeaponDyeRows rows;
        const uint32_t home = (a.item >> 7u) & (kGroups - 1u);
        const auto key = [&](uint32_t i) { return 0x60000000u | home << 7u | i; };
        uint32_t used = 0u;
        for (std::size_t i = 0u; i < 16u; ++i)
            used += w.swatches.data[home * kDyeSwatchGroupSize + i] != 0x80u ? 1u : 0u;
        uint32_t next = 0u;
        for (; used < 15u; ++used, ++next)
            w.swatch(key(next), next);
        CHECK(rows.apply_swatches(w.tables(), a));
        for (uint32_t i = 0u; i < past; ++i, ++next)
            w.swatch(key(next), next);
        const auto count = w.swatches.rows;
        rows.restore(w.tables());
        CHECK(w.swatches.rows == count - 1u && !w.find_swatch(a.item));
        for (uint32_t i = 0u; i < next; ++i)
            CHECK(w.find_swatch(key(i)) && get<uint32_t>(w.find_swatch(key(i)), 0u) == i);
        for (const auto id : kDyeTemplates)
            CHECK(w.find_swatch(id));
    }
}

// Main colour on the main zones, and one accent or the stock colours on the others.
std::array<std::optional<uint32_t>, kDyeZones> rgb(uint32_t main, std::optional<uint32_t> accent = std::nullopt)
{
    return {main, main, accent, accent, main, accent};
}

// Shop swatches that cannot be put in completely change nothing.
void test_swatches_are_all_or_nothing()
{
    {
        World w;
        w.load();
        auto* last = const_cast<uint8_t*>(w.find_swatch(kDyeTemplates[5]));
        put<uint32_t>(last - 8u, 0u, 1u); // the slot's key: this template is not there
        const auto count = w.swatches.rows;
        WeaponDyeRows rows;
        CHECK(!rows.apply_swatches(w.tables(), dye("ember", 0xFF5A1Fu)) && w.swatches.rows == count);
    }
    World w;
    w.load();
    WeaponDyeRows rows;
    WeaponPalette p;
    CHECK(make_weapon_palette("doll", "Doll", {"ember"}, false, 40u, p) == VISE_OK);
    CHECK(rows.apply_swatches(w.tables(), p, rgb(0xFF5A1Fu)));
    put<uint64_t>(const_cast<uint8_t*>(w.find_swatch(kPaletteMatte.palette)), 0x10u, 0u); // no stock pattern any more
    CHECK(!rows.apply_swatches(w.tables(), p, rgb(0x010203u)));
    CHECK(get<uint32_t>(w.find_swatch(p.bundle), 0u) == 0xFF1F5AFFu);
}

// A list may not grow past what is accepted the next time.
void test_list_limit()
{
    constexpr uint32_t most = 65536u;
    for (const uint32_t count : {most - 1u, most}) {
        World w;
        w.load();
        auto* ids = w.zeroed(most * 4u);
        put<uint32_t>(ids, 0u, kWrapDefaultLike);
        w.array(w.list_metas[2], 0x10u, ids, count);
        WeaponDyeRows rows;
        const auto a = wrap("hearts", 0x1122334455667788ull);
        const auto expected = count < most ? VISE_OK : VISE_ERR_UNAVAILABLE;
        CHECK(rows.apply(w.tables(), a) == expected && w.list(2u).size() == most);
        CHECK(rows.apply(w.tables(), a) == expected);
    }
}

// A new colour that cannot be put in completely changes nothing.
void test_recolour_is_all_or_nothing()
{
    const auto old = dye("ember", 0xFF5A1Fu);
    const auto next = dye("ember", 0x010203u);
    const auto colour = [&](World& w, std::size_t zone) {
        const auto* meta = get<const uint8_t*>(w.find(w.colours, old.colours[zone]), 0x10u);
        CHECK(get<uint32_t>(meta, 0x28u) == get<uint32_t>(meta, 0x2Cu));
        return get<uint32_t>(meta, 0x28u);
    };
    const auto start = [&](World& w, WeaponDyeRows& rows) {
        w.load();
        const auto items = w.items;
        CHECK(rows.apply(w.tables(), old) == VISE_OK);
        w.items = items; // only this catalog is loaded again
    };
    std::size_t need = 0u;
    {
        World w;
        WeaponDyeRows rows;
        start(w, rows);
        const auto before = w.cursor;
        CHECK(rows.apply(w.tables(), next) == VISE_OK);
        need = w.cursor - before;
        for (std::size_t zone = 0u; zone < kDyeZones; ++zone)
            CHECK(colour(w, zone) == 0xFF030201u);
    }
    CHECK(need != 0u);
    for (std::size_t room = 0u; room < need; room += 8u) {
        World w;
        WeaponDyeRows rows;
        start(w, rows);
        w.limit = w.cursor + room;
        CHECK(rows.apply(w.tables(), next) == VISE_ERR_OUT_OF_MEMORY);
        for (std::size_t zone = 0u; zone < kDyeZones; ++zone)
            CHECK(colour(w, zone) == 0xFF1F5AFFu);
    }
}

void test_wrap_refusals()
{
    const auto own = wrap("hearts", 0x1122334455667788ull);
    const auto refused = [&](World& w) {
        WeaponDyeRows rows;
        const auto t = w.tables();
        CHECK(!rows.apply_preset(t, own));
        CHECK(!t.presets || t.presets->rows == (w.find_preset(kStockPreset) ? 1u : t.presets->rows));
        CHECK(!w.find_preset(own.preset));
    };
    {
        World w;
        w.load();
        put<uint32_t>(get<uint8_t*>(w.find_preset(kStockPreset), 0x48u), 0u, 0xF4F6BFCCu); // two images
        refused(w);
    }
    {
        World w;
        w.load();
        put<uint32_t>(get<uint8_t*>(w.find(w.colours, 0x2001u), 0x10u), 0x28u, 5u); // finish has its own preset
        refused(w);
    }
    {
        World w;
        w.load();
        w.presets.rows = 7u; // does not say what it holds
        WeaponDyeRows rows;
        CHECK(!rows.apply_preset(w.tables(), own) && w.presets.rows == 7u && !w.find_preset(own.preset));
    }
    {
        World w;
        w.load();
        auto t = w.tables();
        t.presets = nullptr;
        WeaponDyeRows rows;
        CHECK(!rows.apply_preset(t, own));
    }
    for (std::size_t room = 0u; room < 4096u; room += 16u) {
        World w;
        w.load();
        w.limit = w.cursor + room;
        WeaponDyeRows rows;
        const bool preset = rows.apply_preset(w.tables(), own);
        CHECK(preset == (w.find_preset(own.preset) != nullptr) && w.presets.rows == (preset ? 2u : 1u));
        const auto items = w.items.count;
        const auto status = rows.apply(w.tables(), own);
        CHECK(status == VISE_OK || (status == VISE_ERR_OUT_OF_MEMORY && w.items.count == items));
        if (preset && status == VISE_OK && rows.apply_swatches(w.tables(), own))
            check_wrap(w, own);
    }
    // A dye is no wrap: it has one row.
    World w;
    w.load();
    WeaponDyeRows rows;
    WeaponWrap odd;
    CHECK(make_weapon_wrap("odd", "Odd", 1u, kDyeTemplates[0], 1u, odd) == VISE_OK);
    CHECK(rows.apply(w.tables(), odd) == VISE_ERR_UNAVAILABLE && !rows.apply_preset(w.tables(), odd));
}

// The game loads only one of the two catalogs again.
void test_partial_reload()
{
    for (const bool colours_only : {true, false}) {
        World w;
        w.load();
        const auto colours = w.colours;
        const auto items = w.items;
        WeaponDyeRows rows;
        const auto d = dye("ember", 0xFF5A1Fu);
        const auto a = wrap("hearts", 0x1122334455667788ull);
        const auto apply = [&] {
            return rows.apply_preset(w.tables(), a) && rows.apply(w.tables(), d) == VISE_OK &&
                   rows.apply_swatches(w.tables(), d) && rows.apply(w.tables(), a) == VISE_OK &&
                   rows.apply_swatches(w.tables(), a);
        };
        CHECK(apply() && rows.current(w.tables()));
        const auto* old_row = w.find(w.colours, a.pattern);
        (colours_only ? w.colours : w.items) = colours_only ? colours : items;
        CHECK(!rows.current(w.tables()));
        CHECK((w.find(w.colours, a.pattern) == nullptr) == colours_only);
        CHECK(apply() && rows.current(w.tables()));
        CHECK((w.find(w.colours, a.pattern) != old_row) == colours_only);
        CHECK(w.items.count == items.count + 7u && w.colours.count == colours.count + 8u);
        check_dye(w, d, 0xFF1F5AFFu);
        check_wrap(w, a);
        const auto cursor = w.cursor;
        CHECK(apply() && w.cursor == cursor);
        rows.restore(w.tables());
        CHECK(w.items.count == items.count && w.colours.count == colours.count);
    }
}

void test_palette_swatch()
{
    World w;
    w.load();
    WeaponDyeRows rows;
    WeaponPalette p;
    CHECK(make_weapon_palette("doll", "Doll", {"ember"}, false, 40u, p) == VISE_OK);
    CHECK(rows.apply_swatches(w.tables(), p, rgb(0xFF5A1Fu)));
    const auto pattern = [&](uint32_t key) { return get<const uint8_t*>(w.find_swatch(key), 0x10u); };
    CHECK(get<uint32_t>(w.find_swatch(p.bundle), 0u) == 0xFF1F5AFFu);
    CHECK(std::memcmp(pattern(p.bundle), pattern(kPaletteMatte.palette), kDyeSwatchPatternSize) == 0);
    const uint32_t accent = 0x010203u;
    CHECK(rows.apply_swatches(w.tables(), p, rgb(0xFFFFFFu, accent))); // in place
    CHECK(get<uint32_t>(w.find_swatch(p.bundle), 0u) == 0xFFFFFFFFu);
    CHECK(get<uint32_t>(pattern(p.bundle), 0x28u) == 0xFF030201u && get<uint32_t>(pattern(p.bundle), 0x2Cu) == 0xFF030201u);
    CHECK(get<uint32_t>(pattern(p.bundle), 0x30u) == 0u); // a colour the texture doesn't use
    CHECK(get<uint32_t>(pattern(kPaletteMatte.palette), 0x28u) == 0xFF1F1F1Fu);

    // The same palette with another finish, and back without an accent.
    CHECK(make_weapon_palette("doll", "Doll", {"ember", "mint"}, true, 40u, p) == VISE_OK);
    CHECK(rows.apply_swatches(w.tables(), p, rgb(0xFFFFFFu, accent)));
    CHECK(get<uint64_t>(pattern(p.bundle), 0u) == 0x809DD704E3B79A8Aull);
    CHECK(get<uint32_t>(w.find_swatch(p.bundle), 0x18u) == 0xD07FED25u);
    CHECK(get<uint32_t>(pattern(p.bundle), 0x28u) == 0xFF030201u && get<uint32_t>(pattern(p.bundle), 0x2Cu) == 0u);
    CHECK(make_weapon_palette("doll", "Doll", {"ember"}, false, 40u, p) == VISE_OK);
    CHECK(rows.apply_swatches(w.tables(), p, rgb(0xFFFFFFu)) && w.swatches.rows == kStockSwatches + 1u);
    CHECK(std::memcmp(pattern(p.bundle), pattern(kPaletteMatte.palette), kDyeSwatchPatternSize) == 0);

    WeaponPalette shiny;
    CHECK(make_weapon_palette("shiny", "Shiny", {"ember", "mint"}, true, 40u, shiny) == VISE_OK);
    CHECK(&shiny.like() == &kPaletteMetallic && rows.apply_swatches(w.tables(), shiny, rgb(0u, accent)));
    CHECK(get<uint64_t>(pattern(shiny.bundle), 0u) == 0x809DD704E3B79A8Aull);
    CHECK(w.swatches.rows == kStockSwatches + 2u);
    rows.restore(w.tables());
    CHECK(w.swatches.rows == kStockSwatches);

    CHECK(make_weapon_palette("doll", "Doll", {""}, false, 0u, p) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_palette("doll", "Doll", {"a", "B"}, false, 0u, p) == VISE_ERR_INVALID_ARG);
}

// Every part has a dye of its own, or that of `main` or `accent`; the tile shows them.
void test_palette_zones()
{
    using Names = std::array<std::string, kDyeZones>;
    WeaponPalette p;
    CHECK(make_weapon_palette("doll", "Doll", {"a"}, false, 40u, p) == VISE_OK);
    CHECK((p.dyes == Names{"a", "a", "", "", "a", ""}));
    CHECK(make_weapon_palette("doll", "Doll", {"a", "b"}, false, 40u, p) == VISE_OK);
    CHECK((p.dyes == Names{"a", "a", "b", "b", "a", "b"}));
    CHECK(make_weapon_palette("doll", "Doll", {"a", "b", "c", "d", "e", "f"}, false, 40u, p) == VISE_OK);
    CHECK((p.dyes == Names{"a", "c", "d", "e", "a", "f"}));
    for (const PaletteDyes& bad : {PaletteDyes{"a", "", "B"}, PaletteDyes{"a", "", "", "B"},
                                   PaletteDyes{"a", "", "", "", "B"}, PaletteDyes{"a", "", "", "", "", "B"}})
        CHECK(make_weapon_palette("doll", "Doll", bad, false, 40u, p) == VISE_ERR_INVALID_ARG);

    World w;
    w.load();
    WeaponDyeRows rows;
    const auto tile = [&](std::size_t i) {
        return get<uint32_t>(get<const uint8_t*>(w.find_swatch(p.bundle), 0x10u), 0x28u + i * 4u);
    };
    std::array<std::optional<uint32_t>, kDyeZones> parts{1u, 2u, 3u, 4u, 1u, 5u};
    CHECK(rows.apply_swatches(w.tables(), p, parts));
    CHECK(tile(0u) == 0xFF020000u && tile(1u) == 0xFF030000u && tile(2u) == 0u);
    parts = {1u, 1u, 3u, 3u, 1u, 5u}; // the stock layout: frame, small parts, furniture
    CHECK(rows.apply_swatches(w.tables(), p, parts));
    CHECK(tile(0u) == 0xFF030000u && tile(1u) == 0xFF050000u);
    parts = {1u, 1u, std::nullopt, std::nullopt, 1u, 5u}; // one of them next to the stock dark one
    CHECK(rows.apply_swatches(w.tables(), p, parts));
    CHECK(tile(0u) == 0xFF1F1F1Fu && tile(1u) == 0xFF050000u);
    parts[0].reset();
    CHECK(!rows.apply_swatches(w.tables(), p, parts));
}

void test_wrap_text()
{
    WeaponWrap w;
    CHECK(make_weapon_wrap("a", "A", 0u, 1u, 0u, w) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_wrap("a", "A", 1u, 0u, 0u, w) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_wrap("A", "A", 1u, 1u, 0u, w) == VISE_ERR_INVALID_ARG);
    const auto a = wrap("hearts", 0x0122334455667788ull);
    const auto text = format_weapon_wraps({a});
    CHECK(text == "hearts 0122334455667788 E62F53EC 900 Label\n");
    const auto back = parse_weapon_wraps("bad\nx 01 E62F53EC 1 L\n" + text + "hearts 0000000000000001 E62F53EC 1 Twice\r\n");
    CHECK(back.size() == 1u);
    if (!back.empty())
        CHECK(back[0].item == a.item && back[0].preset == a.preset && back[0].texture == a.texture &&
              back[0].like == a.like && back[0].price == 900u && back[0].label == "Label");
    std::vector<WeaponWrap> full;
    for (uint32_t i = 0u; i < kWrapMaxCustom; ++i) {
        CHECK(make_weapon_wrap("w" + std::string(45u, 'x') + std::to_string(10u + i), std::string(64u, 'L'), ~0ull,
                               0xFFFFFFFFu, kDyeMaxPrice, w) == VISE_OK);
        full.push_back(w);
    }
    CHECK(format_weapon_wraps(full).size() <= 4096u); // what the host reads
    CHECK(parse_weapon_wraps(format_weapon_wraps(full)).size() == kWrapMaxCustom);
}

void test_sections()
{
    std::vector<uint32_t> keys;
    std::array<uint32_t, kWrapMenus + 1u> menus{};
    for (const auto& menu : kCosmeticMenus) {
        CHECK(menu.group <= kWrapMenus);
        ++menus[menu.group % menus.size()];
        for (const auto key : {menu.key, menu.section, weapon_section_key("Gyaru", menu.key),
                               weapon_section_key("Other", menu.key)})
            keys.push_back(key);
    }
    for (const auto n : menus)
        CHECK(n >= 2u);
    std::sort(keys.begin(), keys.end());
    CHECK(std::adjacent_find(keys.begin(), keys.end()) == keys.end() && keys.front() != 0u);
    CHECK(valid_weapon_section("Gyaru") && valid_weapon_section(std::string(64u, 'a')));
    CHECK(!valid_weapon_section("") && !valid_weapon_section(std::string(65u, 'a')));
    CHECK(!valid_weapon_section(" Gyaru") && !valid_weapon_section("a\nb"));
}

void test_text()
{
    WeaponDye d;
    CHECK(make_weapon_dye("", "A", 0u, 0u, d) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_dye("Ember", "A", 0u, 0u, d) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_dye("ember", "", 0u, 0u, d) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_dye("ember", "A\nb", 0u, 0u, d) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_dye("ember", "A", 0x1000000u, 0u, d) == VISE_ERR_INVALID_ARG);
    CHECK(make_weapon_dye("ember", "A", 0u, kDyeMaxPrice + 1u, d) == VISE_ERR_INVALID_ARG);
    const auto a = dye("ember", 0xFF5A1Fu);
    const auto b = dye("mint_2", 0x00000Au);
    std::vector<uint32_t> ids;
    for (const auto* e : {&a, &b}) {
        ids.insert(ids.end(), e->items.begin(), e->items.end());
        ids.insert(ids.end(), e->colours.begin(), e->colours.end());
    }
    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

    WeaponDye spaced;
    CHECK(make_weapon_dye("sun", "Sun  Set \xC3\x9C", 0xABCDEFu, 0u, spaced) == VISE_OK);
    const auto text = format_weapon_dyes({a, spaced});
    CHECK(text == "ember FF5A1F 200 Label\nsun ABCDEF 0 Sun  Set \xC3\x9C\n");
    const auto back = parse_weapon_dyes("bad\r\n\r\nx 12 1 L\r\n" + text + "ember 000000 1 Twice\nm 00000G 1 L\nm 000000 -1 L");
    CHECK(back.size() == 2u);
    if (back.size() == 2u) {
        CHECK(back[0].items == a.items && back[0].rgb == a.rgb && back[0].price == 200u);
        CHECK(back[1].label == spaced.label && back[1].price == 0u);
    }
    CHECK(parse_weapon_dyes("ember FF5A1F 200 Label\r\n").size() == 1u);
    std::vector<WeaponDye> full;
    for (uint32_t i = 0u; i < kDyeMaxCustom; ++i)
        full.push_back(dye(("d" + std::string(45u, 'x') + std::to_string(10u + i)).c_str(), i));
    CHECK(format_weapon_dyes(full).size() <= 4096u); // what the host reads
    CHECK(parse_weapon_dyes(format_weapon_dyes(full) + "one 000000 1 More").size() == kDyeMaxCustom);
}

} // namespace

int main()
{
    test_add_update_restore();
    test_reload();
    test_refusals();
    test_swatch_refusals();
    test_wrap();
    test_wrap_like_change();
    test_recolour_is_all_or_nothing();
    test_restore_keeps_probe_chains();
    test_swatches_are_all_or_nothing();
    test_list_limit();
    test_wrap_refusals();
    test_partial_reload();
    test_palette_swatch();
    test_palette_zones();
    test_wrap_text();
    test_sections();
    test_text();
    if (g_failures == 0)
        std::puts("weapon_dye_tests: all checks passed");
    return g_failures == 0 ? 0 : 1;
}
