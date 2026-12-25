#include <vise/weapon_dye.hpp>

#include <vise/native_registry.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <limits>
#include <utility>

namespace vise::core {
namespace {

constexpr std::size_t entry_vtable_index = 0x08u; // u16, 0xFFFF = no tracked references
constexpr std::size_t entry_meta = 0x10u;
constexpr std::size_t entry_flags = 0x18u; // u32, 0x100 = valid and built

constexpr std::size_t meta_id = 0x08u;
constexpr std::size_t colour_primary = 0x28u;
constexpr std::size_t colour_secondary = 0x2Cu;

// {cap u32, count u32, data ptr} arrays.
constexpr std::size_t colour_entry_array = 0x28u;
constexpr std::size_t item_entry_colours = 0x28u;
constexpr std::size_t item_entry_pairs = 0x38u;
constexpr std::size_t item_meta_colours = 0x30u;
constexpr std::size_t list_meta_items = 0x10u;

constexpr uint32_t max_list_items = 65536u;
constexpr uint32_t max_map_groups = 65536u;
constexpr std::size_t swatch_value = 0x08u; // in the slot
constexpr std::size_t swatch_pattern = 0x10u; // in the value: an owned pointer
constexpr std::size_t pattern_colours = 0x28u; // seven, 0 = not used

// Surface preset, offsets in the slot.
struct PresetArray {
    std::size_t offset; // {cap u32, count u32, ptr}
    std::size_t stride;
};
constexpr PresetArray preset_textures{0x40u, 24u};
constexpr std::array<PresetArray, 4> preset_arrays{{{0x10u, 12u}, {0x20u, 12u}, {0x30u, 12u}, preset_textures}};
constexpr uint32_t preset_texture_param = 0xF4F6BFCCu; // the wrap image
constexpr std::size_t preset_texture_key = 0x08u;
constexpr uint32_t max_preset_params = 4096u;

template <typename T>
T rd(const void* p, std::size_t offset = 0u) noexcept
{
    T value{};
    std::memcpy(&value, static_cast<const uint8_t*>(p) + offset, sizeof(T));
    return value;
}

template <typename T>
void wr(void* p, std::size_t offset, T value) noexcept
{
    std::memcpy(static_cast<uint8_t*>(p) + offset, &value, sizeof(T));
}

template <typename T>
void publish(void* p, std::size_t offset, T value) noexcept
{
    std::atomic_ref<T>(*reinterpret_cast<T*>(static_cast<uint8_t*>(p) + offset))
        .store(value, std::memory_order_release);
}

uint64_t bits(const void* p) noexcept { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p)); }

template <typename T = uint8_t>
T* pointer(uint64_t value) noexcept
{
    return reinterpret_cast<T*>(static_cast<uintptr_t>(value));
}

bool sane(uint64_t value, uint64_t align) noexcept
{
    return value >= 0x10000u && value <= 0x00007FFFFFFEFFFFull && (value & (align - 1u)) == 0u;
}

bool header_ok(const WeaponCatalogHeader* h) noexcept
{
    return h && sane(bits(h), 8u) && h->count != 0u && h->count <= h->capacity &&
           h->count < kDyeMaxCatalogRows && sane(h->offsets, 4u);
}

uint8_t* row(const WeaponDyeTables& t, const WeaponCatalogHeader& h, uint32_t index) noexcept
{
    const auto offset = rd<uint32_t>(pointer(h.offsets), index * sizeof(uint32_t));
    return offset ? t.db_base + offset : nullptr;
}

// A plain scan: it also works while the game has the catalog unsorted.
uint8_t* find_row(const WeaponDyeTables& t, const WeaponCatalogHeader& h, uint32_t key) noexcept
{
    for (uint32_t i = 0u; i < h.count; ++i) {
        uint8_t* e = row(t, h, i);
        if (e && rd<uint32_t>(e, kWeaponEntryKey) == key && rd<uint8_t>(e, kWeaponEntryValid) != 0u)
            return e;
    }
    return nullptr;
}

constexpr std::size_t swatch_style = 0x20u; // differs between the palettes' finishes

uint8_t* meta_of(const uint8_t* entry) noexcept
{
    const auto meta = rd<uint64_t>(entry, entry_meta);
    return sane(meta, 8u) ? pointer(meta) : nullptr;
}

uint8_t* take(const WeaponDyeTables& t, std::size_t size) noexcept
{
    auto* p = static_cast<uint8_t*>(t.alloc(t.alloc_user, size));
    if (p)
        std::memset(p, 0, size);
    return p;
}

uint8_t* clone(const WeaponDyeTables& t, const uint8_t* source, std::size_t size) noexcept
{
    auto* p = static_cast<uint8_t*>(t.alloc(t.alloc_user, size));
    if (p)
        std::memcpy(p, source, size);
    return p;
}

void set_array(uint8_t* at, std::size_t offset, const uint8_t* data, uint32_t count) noexcept
{
    wr<uint32_t>(at, offset, count);
    wr<uint32_t>(at, offset + 4u, count);
    wr<uint64_t>(at, offset + 8u, bits(data));
}

void finish_entry(uint8_t* entry, const uint8_t* meta, uint32_t key) noexcept
{
    wr<uint16_t>(entry, entry_vtable_index, 0xFFFFu);
    wr<uint64_t>(entry, entry_meta, bits(meta));
    wr<uint32_t>(entry, entry_flags, 0x100u);
    wr<uint32_t>(entry, kWeaponEntryKey, key);
}

uint32_t game_colour(uint32_t rgb) noexcept
{
    return 0xFF000000u | ((rgb & 0xFFu) << 16u) | (rgb & 0xFF00u) | ((rgb >> 16u) & 0xFFu);
}

// The rows of the colour catalog that `item` names, when it is built and each
// one is resolved to the row its meta names.
bool template_rows(const uint8_t* item, uint32_t count, std::array<const uint8_t*, 2>& out) noexcept
{
    const auto* meta = meta_of(item);
    if (!meta || count > out.size() || rd<uint8_t>(item, kWeaponEntryNeedsBuild) != 0u ||
        rd<uint32_t>(item, item_entry_colours + 4u) != count ||
        rd<uint32_t>(meta, item_meta_colours + 4u) != count)
        return false;
    const auto resolved = rd<uint64_t>(item, item_entry_colours + 8u);
    const auto ids = rd<uint64_t>(meta, item_meta_colours + 8u);
    if (!sane(resolved, 8u) || !sane(ids, 4u))
        return false;
    for (uint32_t i = 0u; i < count; ++i) {
        const auto id = rd<uint32_t>(pointer(ids), i * sizeof(uint32_t));
        const auto at = rd<uint64_t>(pointer(resolved), i * sizeof(uint64_t));
        if (!sane(at, 8u) || rd<uint32_t>(pointer(at), kWeaponEntryKey) != id)
            return false;
        const auto* row_meta = meta_of(pointer(at));
        if (!row_meta || rd<uint32_t>(row_meta, meta_id) != id)
            return false;
        out[i] = pointer(at);
    }
    return true;
}

// The catalog's offsets with `added` merged in, in key order.
vise_status_t merged_offsets(const WeaponDyeTables& t, const WeaponCatalogHeader& h,
                             const std::vector<uint8_t*>& added, uint32_t*& out, uint32_t& count)
{
    std::vector<std::pair<uint32_t, uint32_t>> rows;
    rows.reserve(h.count + added.size());
    for (uint32_t i = 0u; i < h.count; ++i) {
        const auto* e = row(t, h, i);
        if (!e)
            return VISE_ERR_UNAVAILABLE;
        rows.emplace_back(rd<uint32_t>(e, kWeaponEntryKey), static_cast<uint32_t>(e - t.db_base));
    }
    for (const auto* e : added) {
        const auto address = bits(e);
        const auto base = bits(t.db_base);
        if (address <= base || address - base > std::numeric_limits<uint32_t>::max())
            return VISE_ERR_OUT_OF_MEMORY;
        rows.emplace_back(rd<uint32_t>(e, kWeaponEntryKey), static_cast<uint32_t>(address - base));
    }
    if (rows.size() >= kDyeMaxCatalogRows)
        return VISE_ERR_OUT_OF_MEMORY;
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    out = reinterpret_cast<uint32_t*>(take(t, rows.size() * sizeof(uint32_t)));
    if (!out)
        return VISE_ERR_OUT_OF_MEMORY;
    for (std::size_t i = 0u; i < rows.size(); ++i)
        out[i] = rows[i].second;
    count = static_cast<uint32_t>(rows.size());
    return VISE_OK;
}

bool array_holds(const uint8_t* array, uint32_t id) noexcept
{
    const auto count = rd<uint32_t>(array, 4u);
    const auto data = rd<uint64_t>(array, 8u);
    if (count == 0u || count > max_list_items || !sane(data, 4u))
        return false;
    for (uint32_t i = 0u; i < count; ++i) {
        if (rd<uint32_t>(pointer(data), i * sizeof(uint32_t)) == id)
            return true;
    }
    return false;
}

uint8_t* list_array(const WeaponDyeTables& t, uint32_t index) noexcept
{
    auto* e = row(t, *t.lists, index);
    auto* meta = e && rd<uint8_t>(e, kWeaponEntryValid) != 0u ? meta_of(e) : nullptr;
    return meta ? meta + list_meta_items : nullptr;
}

bool contains(const std::vector<uint32_t>& ids, uint32_t id) noexcept
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

struct MapSlot {
    uint8_t* control = nullptr;
    uint8_t* slot = nullptr;
};

struct MapLayout {
    std::size_t group;
    std::size_t slot;
};
constexpr MapLayout swatch_layout{kDyeSwatchGroupSize, kDyeSwatchSlotSize};
constexpr MapLayout preset_layout{kPresetGroupSize, kPresetSlotSize};

bool map_ok(const DyeSwatchMap* m) noexcept
{
    return m && sane(bits(m), 8u) && m->groups != 0u && m->groups <= max_map_groups &&
           (m->groups & (m->groups - 1u)) == 0u && sane(bits(m->data), 8u);
}

// The game's own probe: start group from the key's upper bits, control byte
// from the lower 7, stop at the first group with a free (0x80) slot. The game
// moves rows up when it erases one, so there is no "deleted" mark.
MapSlot probe(const DyeSwatchMap& m, MapLayout layout, uint32_t key, bool vacant) noexcept
{
    for (uint32_t n = 0u; n < m.groups; ++n) {
        auto* group = m.data + static_cast<std::size_t>(((key >> 7u) + n) & (m.groups - 1u)) * layout.group;
        bool last = false;
        for (std::size_t i = 0u; i < 16u; ++i) {
            const uint8_t control = group[i];
            auto* slot = group + 16u + i * layout.slot;
            last = last || control == 0x80u;
            if (vacant ? control == 0x80u
                       : control == (key & 0x7Fu) && rd<uint32_t>(slot) == key)
                return {group + i, slot};
        }
        if (last)
            break;
    }
    return {};
}

// The map must hold what it says it holds, and keep free slots (a lookup only
// ends at one): 14 of 16 used at most.
bool map_has_room(const DyeSwatchMap& m, MapLayout layout, uint32_t rows = 1u) noexcept
{
    uint32_t used = 0u;
    for (uint32_t g = 0u; g < m.groups; ++g) {
        for (std::size_t i = 0u; i < 16u; ++i)
            used += m.data[static_cast<std::size_t>(g) * layout.group + i] != 0x80u ? 1u : 0u;
    }
    return m.rows == used && used + rows <= m.groups * 14u;
}

// `at` is filled; from here on the game finds it.
void occupy(DyeSwatchMap& m, const MapSlot& at, uint32_t key) noexcept
{
    publish<uint8_t>(at.control, 0u, static_cast<uint8_t>(key & 0x7Fu));
    publish<uint32_t>(&m, offsetof(DyeSwatchMap, rows), m.rows + 1u);
}

void vacate(DyeSwatchMap& m, MapLayout layout, uint32_t key) noexcept
{
    auto hole = probe(m, layout, key, false);
    if (!hole.slot)
        return;
    const uint32_t mask = m.groups - 1u;
    const auto group_at = [&](uint32_t index) { return m.data + static_cast<std::size_t>(index) * layout.group; };
    const auto has_free = [&](uint32_t index) {
        const auto* group = group_at(index);
        return std::find(group, group + 16u, uint8_t{0x80u}) != group + 16u;
    };
    auto at = static_cast<uint32_t>(static_cast<std::size_t>(hole.control - m.data) / layout.group);
    // A lookup stops at a group with a free slot. If this one was full, rows that went
    // past it have to move up, as the game does it: a row goes into the hole and leaves
    // the next one.
    bool full = !has_free(at);
    for (uint32_t n = 1u, cur = (at + 1u) & mask; full && n < m.groups; ++n, cur = (cur + 1u) & mask) {
        auto* group = group_at(cur);
        full = !has_free(cur);
        for (std::size_t i = 0u; i < 16u; ++i) {
            auto* slot = group + 16u + i * layout.slot;
            const uint32_t home = rd<uint32_t>(slot) >> 7u;
            if (group[i] == 0x80u || ((cur - home) & mask) < ((cur - at) & mask))
                continue;
            std::memcpy(hole.slot, slot, layout.slot);
            publish<uint8_t>(hole.control, 0u, group[i]);
            hole = {group + i, slot};
            at = cur;
            break;
        }
    }
    publish<uint8_t>(hole.control, 0u, 0x80u);
    publish<uint32_t>(&m, offsetof(DyeSwatchMap, rows), m.rows - 1u);
}

// The one record of a preset's textures that is the wrap image.
uint8_t* preset_image(const uint8_t* slot) noexcept
{
    const auto count = rd<uint32_t>(slot, preset_textures.offset + 4u);
    const auto data = rd<uint64_t>(slot, preset_textures.offset + 8u);
    if (count == 0u || count > max_preset_params || !sane(data, 8u))
        return nullptr;
    uint8_t* found = nullptr;
    for (uint32_t i = 0u; i < count; ++i) {
        auto* texture = pointer(data) + i * preset_textures.stride;
        if (rd<uint32_t>(texture) != preset_texture_param)
            continue;
        if (found)
            return nullptr;
        found = texture;
    }
    return found;
}

bool valid_name(std::string_view name) noexcept
{
    return !name.empty() && name.size() <= 48u && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    });
}

bool valid_label(std::string_view label) noexcept
{
    return !label.empty() && label.size() <= 64u && label.front() != ' ' && label.back() != ' ' &&
           std::all_of(label.begin(), label.end(), [](char c) {
               const auto byte = static_cast<unsigned char>(c);
               return byte >= 0x20u && byte != 0x7Fu;
           });
}

template <typename T>
bool parse_number(std::string_view text, int base, T& out) noexcept
{
    const auto r = std::from_chars(text.data(), text.data() + text.size(), out, base);
    return !text.empty() && r.ec == std::errc{} && r.ptr == text.data() + text.size();
}

std::string_view next_word(std::string_view& line) noexcept
{
    const auto end = std::min(line.find(' '), line.size());
    const auto word = line.substr(0u, end);
    line.remove_prefix(std::min(end + 1u, line.size()));
    return word;
}

} // namespace

uint32_t weapon_section_key(std::string_view title, uint32_t menu)
{
    char tail[16];
    std::snprintf(tail, sizeof(tail), "_%08x", static_cast<unsigned>(menu));
    return joaat("vise_weapon_section_" + std::string(title) + tail);
}

bool valid_weapon_section(std::string_view title) noexcept
{
    return valid_label(title);
}

vise_status_t make_weapon_dye(std::string_view name, std::string_view label, uint32_t rgb, uint32_t price,
                              WeaponDye& out)
{
    if (!valid_name(name) || !valid_label(label) || rgb > 0xFFFFFFu || price > kDyeMaxPrice)
        return VISE_ERR_INVALID_ARG;
    WeaponDye dye{std::string(name), std::string(label), rgb, price, {}, {}};
    const std::string stem = "vise_dye_" + dye.name;
    for (std::size_t zone = 0u; zone < kDyeZones; ++zone) {
        dye.items[zone] = joaat(stem + "_item_" + std::to_string(zone));
        dye.colours[zone] = joaat(stem + "_colour_" + std::to_string(zone));
        if (dye.items[zone] == 0u || dye.colours[zone] == 0u)
            return VISE_ERR_INVALID_ARG;
    }
    out = std::move(dye);
    return VISE_OK;
}

vise_status_t make_weapon_wrap(std::string_view name, std::string_view label, uint64_t texture, uint32_t like,
                               uint32_t price, WeaponWrap& out)
{
    if (!valid_name(name) || !valid_label(label) || texture == 0u || like == 0u || price > kDyeMaxPrice)
        return VISE_ERR_INVALID_ARG;
    const std::string stem = "vise_wrap_" + std::string(name);
    WeaponWrap wrap{std::string(name),       std::string(label),       texture, like, price, joaat(stem + "_item"),
                    joaat(stem + "_pattern"), joaat(stem + "_finish"), joaat(stem + "_preset")};
    if (wrap.item == 0u || wrap.pattern == 0u || wrap.finish == 0u || wrap.preset == 0u || wrap.item == like)
        return VISE_ERR_INVALID_ARG;
    out = std::move(wrap);
    return VISE_OK;
}

vise_status_t make_weapon_palette(std::string_view name, std::string_view label, const PaletteDyes& dyes,
                                  bool metallic, uint32_t price, WeaponPalette& out)
{
    if (!valid_name(name) || !valid_label(label) || !valid_name(dyes.main) || price > kDyeMaxPrice)
        return VISE_ERR_INVALID_ARG;
    for (const auto dye : {dyes.accent, dyes.secondary, dyes.minor, dyes.internal, dyes.polymer}) {
        if (!dye.empty() && !valid_name(dye))
            return VISE_ERR_INVALID_ARG;
    }
    const auto either = [](std::string_view dye, std::string_view otherwise) {
        return std::string(dye.empty() ? otherwise : dye);
    };
    WeaponPalette palette{std::string(name),
                          std::string(label),
                          {std::string(dyes.main), either(dyes.secondary, dyes.main), either(dyes.minor, dyes.accent),
                           either(dyes.internal, dyes.accent), std::string(dyes.main),
                           either(dyes.polymer, dyes.accent)},
                          metallic,
                          price,
                          joaat("vise_palette_" + std::string(name))};
    if (palette.bundle == 0u)
        return VISE_ERR_INVALID_ARG;
    out = std::move(palette);
    return VISE_OK;
}

std::vector<WeaponDye> parse_weapon_dyes(std::string_view text)
{
    std::vector<WeaponDye> dyes;
    while (!text.empty() && dyes.size() < kDyeMaxCustom) {
        const auto eol = std::min(text.find('\n'), text.size());
        auto line = text.substr(0u, eol);
        text.remove_prefix(std::min(eol + 1u, text.size()));
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1u);
        const auto name = next_word(line);
        const auto colour = next_word(line);
        const auto price = next_word(line);
        uint32_t rgb = 0u;
        uint32_t dollars = 0u;
        WeaponDye dye;
        if (colour.size() != 6u || !parse_number(colour, 16, rgb) || !parse_number(price, 10, dollars) ||
            make_weapon_dye(name, line, rgb, dollars, dye) != VISE_OK)
            continue;
        if (std::none_of(dyes.begin(), dyes.end(), [&](const WeaponDye& d) { return d.name == dye.name; }))
            dyes.push_back(std::move(dye));
    }
    return dyes;
}

std::string format_weapon_dyes(const std::vector<WeaponDye>& dyes)
{
    std::string text;
    for (const auto& dye : dyes) {
        constexpr std::string_view digits = "0123456789ABCDEF";
        text += dye.name + ' ';
        for (int shift = 20; shift >= 0; shift -= 4)
            text += digits[(dye.rgb >> shift) & 0xFu];
        text += ' ' + std::to_string(dye.price) + ' ' + dye.label + '\n';
    }
    return text;
}

std::vector<WeaponWrap> parse_weapon_wraps(std::string_view text)
{
    std::vector<WeaponWrap> wraps;
    while (!text.empty() && wraps.size() < kWrapMaxCustom) {
        const auto eol = std::min(text.find('\n'), text.size());
        auto line = text.substr(0u, eol);
        text.remove_prefix(std::min(eol + 1u, text.size()));
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1u);
        const auto name = next_word(line);
        const auto texture = next_word(line);
        const auto like = next_word(line);
        const auto price = next_word(line);
        uint64_t key = 0u;
        uint32_t source = 0u;
        uint32_t dollars = 0u;
        WeaponWrap wrap;
        if (texture.size() != 16u || !parse_number(texture, 16, key) || like.size() != 8u ||
            !parse_number(like, 16, source) || !parse_number(price, 10, dollars) ||
            make_weapon_wrap(name, line, key, source, dollars, wrap) != VISE_OK)
            continue;
        if (std::none_of(wraps.begin(), wraps.end(), [&](const WeaponWrap& w) { return w.name == wrap.name; }))
            wraps.push_back(std::move(wrap));
    }
    return wraps;
}

std::string format_weapon_wraps(const std::vector<WeaponWrap>& wraps)
{
    std::string text;
    const auto hex = [&](uint64_t value, int digits) {
        for (int shift = digits * 4 - 4; shift >= 0; shift -= 4)
            text += "0123456789ABCDEF"[(value >> shift) & 0xFu];
        text += ' ';
    };
    for (const auto& wrap : wraps) {
        text += wrap.name + ' ';
        hex(wrap.texture, 16);
        hex(wrap.like, 8);
        text += std::to_string(wrap.price) + ' ' + wrap.label + '\n';
    }
    return text;
}

void WeaponDyeRows::publish_catalog(Catalog& saved, WeaponCatalogHeader& header, uint32_t* offsets,
                                    uint32_t count)
{
    if (saved.header != &header || saved.published != header.offsets) {
        saved.header = &header;
        saved.original = header;
    }
    saved.published = bits(offsets);
    // Capacity and pointer before the count: a reader never runs past an array.
    publish<uint32_t>(&header, offsetof(WeaponCatalogHeader, capacity), count);
    publish<uint64_t>(&header, offsetof(WeaponCatalogHeader, offsets), saved.published);
    publish<uint32_t>(&header, offsetof(WeaponCatalogHeader, count), count);
    header.dirty = 0u;
    header.needs_sort = 0u;
}

// `there`: the item's colour rows that are in the catalog already; only the others are made.
vise_status_t WeaponDyeRows::build(const WeaponDyeTables& t, const uint8_t* source, const Item& item,
                                   const std::array<uint8_t*, 2>& there, std::vector<uint8_t*>& rows,
                                   uint8_t*& entry)
{
    std::array<const uint8_t*, 2> sources{};
    const auto pair_count = rd<uint32_t>(source, item_entry_pairs + 4u);
    const auto pairs = rd<uint64_t>(source, item_entry_pairs + 8u);
    if (!template_rows(source, item.row_count, sources) || pair_count == 0u || pair_count > 256u || !sane(pairs, 1u))
        return VISE_ERR_UNAVAILABLE;

    // Each array is an allocation of its own: the game frees them one by one
    // if it ever unloads the rows.
    auto* item_meta = clone(t, meta_of(source), kDyeItemMetaSize);
    auto* item_row = clone(t, source, kDyeItemEntrySize);
    auto* ids = take(t, 16u);
    auto* resolved = take(t, 16u);
    auto* own_pairs = clone(t, pointer(pairs), pair_count * 2u);
    if (!item_meta || !item_row || !ids || !resolved || !own_pairs)
        return VISE_ERR_OUT_OF_MEMORY;

    for (uint32_t i = 0u; i < item.row_count; ++i) {
        wr<uint32_t>(ids, i * sizeof(uint32_t), item.rows[i]);
        if (there[i]) {
            wr<uint64_t>(resolved, i * sizeof(uint64_t), bits(there[i]));
            continue;
        }
        auto* meta = clone(t, meta_of(sources[i]), kDyeColourMetaSize);
        auto* row = clone(t, sources[i], kDyeColourEntrySize);
        if (!meta || !row)
            return VISE_ERR_OUT_OF_MEMORY;
        wr<uint32_t>(meta, meta_id, item.rows[i]);
        std::memset(meta + 0x10u, 0, 0x10u); // a list no stock dye or wrap uses
        wr<uint32_t>(meta, colour_primary, item.primary);
        if (item.secondary)
            wr<uint32_t>(meta, colour_secondary, item.primary);
        finish_entry(row, meta, item.rows[i]);
        std::memset(row + colour_entry_array, 0, 0x10u);
        wr<uint64_t>(resolved, i * sizeof(uint64_t), bits(row));
        rows.push_back(row);
    }
    wr<uint32_t>(item_meta, meta_id, item.id);
    std::memset(item_meta + 0x10u, 0, 0x20u); // two lists no stock dye or wrap uses
    set_array(item_meta, item_meta_colours, ids, item.row_count);
    finish_entry(item_row, item_meta, item.id);
    set_array(item_row, item_entry_colours, resolved, item.row_count);
    set_array(item_row, item_entry_pairs, own_pairs, pair_count);
    entry = item_row;
    return VISE_OK;
}

vise_status_t WeaponDyeRows::apply(const WeaponDyeTables& t, const WeaponDye& dye)
{
    std::array<Item, kDyeZones> items{};
    for (std::size_t zone = 0u; zone < kDyeZones; ++zone)
        items[zone] = {kDyeTemplates[zone], dye.items[zone], {dye.colours[zone]}, 1u, game_colour(dye.rgb), true};
    return place(t, items.data(), items.size());
}

vise_status_t WeaponDyeRows::apply(const WeaponDyeTables& t, const WeaponWrap& wrap)
{
    const Item item{wrap_like(wrap), wrap.item, {wrap.pattern, wrap.finish}, 2u, wrap.preset, false};
    const auto status = place(t, &item, 1u);
    if (status == VISE_OK)
        keep_like(item.id, item.like);
    return status;
}

uint32_t WeaponDyeRows::like_of(const WeaponWrap& wrap) const noexcept
{
    for (const auto& known : wrap_likes_) {
        if (known.item == wrap.item)
            return known.like;
    }
    return wrap.like;
}

uint32_t WeaponDyeRows::wrap_like(const WeaponWrap& wrap)
{
    wrap_likes_.reserve(wrap_likes_.size() + 1u);
    return like_of(wrap);
}

void WeaponDyeRows::keep_like(uint32_t item, uint32_t like) noexcept
{
    if (std::none_of(wrap_likes_.begin(), wrap_likes_.end(), [&](const WrapLike& w) { return w.item == item; }))
        wrap_likes_.push_back({item, like}); // wrap_like made room
}

vise_status_t WeaponDyeRows::place(const WeaponDyeTables& t, const Item* wanted, std::size_t wanted_count)
{
    if (!t.db_base || !t.alloc || !header_ok(t.colours) || !header_ok(t.items) || !header_ok(t.lists))
        return VISE_ERR_UNAVAILABLE;

    std::vector<uint8_t*> new_colours;
    std::vector<uint8_t*> new_items;
    std::vector<uint32_t> new_ids;
    // New colours for rows that are there; written once nothing can fail any more.
    struct Recolour {
        uint8_t* meta;
        uint32_t primary;
        bool secondary;
    };
    std::vector<Recolour> recolours;
    // Our items whose colour rows are gone: the game loaded only that catalog again.
    struct Relink {
        uint8_t* item_row;
        uint64_t resolved;
    };
    std::vector<Relink> relinks;
    for (std::size_t k = 0u; k < wanted_count; ++k) {
        const Item& item = wanted[k];
        std::array<uint8_t*, 2> there{};
        uint32_t found = 0u;
        for (uint32_t i = 0u; i < item.row_count; ++i) {
            there[i] = find_row(t, *t.colours, item.rows[i]);
            found += there[i] ? 1u : 0u;
        }
        auto* item_row = find_row(t, *t.items, item.id);
        if (found != 0u || item_row) {
            if (!contains(own_items_, item.id))
                return VISE_ERR_ALREADY_REGISTERED;
            // The renderer reads the values from the meta: change them in place.
            for (uint32_t i = 0u; i < item.row_count; ++i) {
                if (!there[i])
                    continue;
                auto* meta = meta_of(there[i]);
                if (!meta)
                    return VISE_ERR_UNAVAILABLE;
                recolours.push_back({meta, item.primary, item.secondary});
            }
            if (found == item.row_count && item_row)
                continue;
        }
        const auto* source = find_row(t, *t.items, item.like);
        if (!source)
            return VISE_ERR_UNAVAILABLE;
        uint8_t* entry = nullptr;
        const auto status = build(t, source, item, there, new_colours, entry);
        if (status != VISE_OK)
            return status;
        if (item_row) {
            relinks.push_back({item_row, rd<uint64_t>(entry, item_entry_colours + 8u)});
            continue;
        }
        new_items.push_back(entry);
        new_ids.push_back(item.id);
    }

    // Longer copies of the zone lists that take a template and not yet the clone.
    struct Longer {
        List list;
        uint32_t new_count;
    };
    std::vector<Longer> new_lists;
    std::vector<bool> listed(wanted_count);
    for (uint32_t i = 0u; i < t.lists->count; ++i) {
        auto* array = list_array(t, i);
        if (!array)
            continue;
        std::vector<uint32_t> add;
        for (std::size_t k = 0u; k < wanted_count; ++k) {
            if (!array_holds(array, wanted[k].like))
                continue;
            listed[k] = true;
            if (!array_holds(array, wanted[k].id))
                add.push_back(wanted[k].id);
        }
        if (add.empty())
            continue;
        if (add.size() > max_list_items - rd<uint32_t>(array, 4u))
            return VISE_ERR_UNAVAILABLE; // longer than a list we would accept
        List list{array, rd<uint32_t>(array), rd<uint32_t>(array, 4u), rd<uint64_t>(array, 8u), 0u};
        const std::size_t old_size = list.count * sizeof(uint32_t);
        auto* data = take(t, old_size + add.size() * sizeof(uint32_t));
        if (!data)
            return VISE_ERR_OUT_OF_MEMORY;
        std::memcpy(data, pointer(list.original), old_size);
        std::memcpy(data + old_size, add.data(), add.size() * sizeof(uint32_t));
        list.published = bits(data);
        new_lists.push_back({list, list.count + static_cast<uint32_t>(add.size())});
    }
    if (std::find(listed.begin(), listed.end(), false) != listed.end())
        return VISE_ERR_UNAVAILABLE;

    if (!new_colours.empty() || !new_items.empty()) {
        uint32_t* colour_offsets = nullptr;
        uint32_t* item_offsets = nullptr;
        uint32_t colour_count = 0u;
        uint32_t item_count = 0u;
        auto status = VISE_OK;
        if (!new_colours.empty())
            status = merged_offsets(t, *t.colours, new_colours, colour_offsets, colour_count);
        if (status == VISE_OK && !new_items.empty())
            status = merged_offsets(t, *t.items, new_items, item_offsets, item_count);
        if (status != VISE_OK)
            return status;
        own_items_.reserve(own_items_.size() + new_ids.size());
        lists_.reserve(lists_.size() + new_lists.size()); // nothing below throws
        for (const auto id : new_ids) {
            if (!contains(own_items_, id))
                own_items_.push_back(id);
        }
        // Colours first: an item row must never name one that is not there.
        if (colour_offsets)
            publish_catalog(colours_, *t.colours, colour_offsets, colour_count);
        for (const auto& [item_row, resolved] : relinks)
            publish<uint64_t>(item_row, item_entry_colours + 8u, resolved);
        if (item_offsets)
            publish_catalog(items_, *t.items, item_offsets, item_count);
    }
    lists_.reserve(lists_.size() + new_lists.size());
    if (lists_offsets_ != t.lists->offsets) { // loaded again: forget the arrays that are gone
        std::erase_if(lists_, [&](const List& l) {
            for (uint32_t i = 0u; i < t.lists->count; ++i) {
                if (list_array(t, i) == l.array)
                    return false;
            }
            return true;
        });
    }
    for (const auto& [meta, primary, secondary] : recolours) {
        publish<uint32_t>(meta, colour_primary, primary);
        if (secondary)
            publish<uint32_t>(meta, colour_secondary, primary);
    }
    for (const auto& [list, new_count] : new_lists) {
        publish<uint64_t>(list.array, 8u, list.published);
        publish<uint32_t>(list.array, 0u, new_count);
        publish<uint32_t>(list.array, 4u, new_count);
        const auto known = std::find_if(lists_.begin(), lists_.end(), [&](const List& l) {
            return l.array == list.array;
        });
        if (known == lists_.end())
            lists_.push_back(list);
        else if (known->published == list.original)
            known->published = list.published; // the game's own array stays the original
        else
            *known = list; // the game replaced ours
    }
    lists_offsets_ = t.lists->offsets;
    return VISE_OK;
}

bool WeaponDyeRows::current(const WeaponDyeTables& t) const noexcept
{
    return header_ok(t.colours) && header_ok(t.items) && header_ok(t.lists) && colours_.header == t.colours &&
           items_.header == t.items && t.colours->offsets == colours_.published &&
           t.items->offsets == items_.published && t.lists->offsets == lists_offsets_;
}

bool WeaponDyeRows::put_swatch(const WeaponDyeTables& t, const Swatch& swatch)
{
    auto* m = t.swatches;
    if (!map_ok(m))
        return false;
    const auto set_pattern = [&](uint8_t* pattern) {
        if (swatch.texture != 0u)
            publish<uint64_t>(pattern, 0u, swatch.texture);
        for (std::size_t i = 0u; i < swatch.colours.size(); ++i) {
            const auto offset = pattern_colours + i * sizeof(uint32_t);
            if (swatch.colours[i] != 0u && rd<uint32_t>(pattern, offset) != 0u) // 0: not used
                publish<uint32_t>(pattern, offset, swatch.colours[i]);
        }
    };
    if (const auto mine = probe(*m, swatch_layout, swatch.id, false); mine.slot) {
        if (!contains(own_swatches_, swatch.id))
            return false;
        if (swatch.own_pattern) {
            // From the stock one again: a palette's finish or accent may have changed.
            const auto pattern = rd<uint64_t>(mine.slot, swatch_value + swatch_pattern);
            const auto like = probe(*m, swatch_layout, swatch.like, false);
            const auto stock = like.slot ? rd<uint64_t>(like.slot, swatch_value + swatch_pattern) : 0u;
            if (!sane(pattern, 8u) || !sane(stock, 8u))
                return false;
            alignas(8) std::array<uint8_t, kDyeSwatchPatternSize> want{};
            std::memcpy(want.data(), pointer(stock), want.size());
            set_pattern(want.data());
            for (std::size_t at = 0u; at < want.size(); at += sizeof(uint64_t)) {
                if (const auto value = rd<uint64_t>(want.data(), at); value != rd<uint64_t>(pointer(pattern), at))
                    publish<uint64_t>(pointer(pattern), at, value);
            }
            publish<uint32_t>(mine.slot, swatch_style, rd<uint32_t>(like.slot, swatch_style));
        }
        if (swatch.has_colour)
            publish<uint32_t>(mine.slot, swatch_value, swatch.colour);
        return true;
    }
    const auto source = probe(*m, swatch_layout, swatch.like, false);
    const auto free = probe(*m, swatch_layout, swatch.id, true);
    if (!source.slot || !free.slot || !map_has_room(*m, swatch_layout))
        return false;
    uint8_t* pattern = nullptr;
    if (swatch.own_pattern) {
        const auto stock = rd<uint64_t>(source.slot, swatch_value + swatch_pattern);
        pattern = sane(stock, 8u) && t.alloc ? clone(t, pointer(stock), kDyeSwatchPatternSize) : nullptr;
        if (!pattern)
            return false;
        set_pattern(pattern);
    }
    if (!contains(own_swatches_, swatch.id))
        own_swatches_.push_back(swatch.id);
    std::memcpy(free.slot, source.slot, kDyeSwatchSlotSize);
    wr<uint32_t>(free.slot, 0u, swatch.id);
    if (swatch.has_colour)
        wr<uint32_t>(free.slot, swatch_value, swatch.colour);
    wr<uint64_t>(free.slot, swatch_value + swatch_pattern, bits(pattern));
    occupy(*m, free, swatch.id);
    return true;
}

bool WeaponDyeRows::apply_swatches(const WeaponDyeTables& t, const WeaponDye& dye)
{
    // All zones or none.
    if (!map_ok(t.swatches))
        return false;
    uint32_t missing = 0u;
    for (std::size_t zone = 0u; zone < kDyeZones; ++zone) {
        if (probe(*t.swatches, swatch_layout, dye.items[zone], false).slot) {
            if (!contains(own_swatches_, dye.items[zone]))
                return false;
        } else if (probe(*t.swatches, swatch_layout, kDyeTemplates[zone], false).slot) {
            ++missing;
        } else {
            return false;
        }
    }
    if (missing != 0u && !map_has_room(*t.swatches, swatch_layout, missing))
        return false;
    own_swatches_.reserve(own_swatches_.size() + missing);
    for (std::size_t zone = 0u; zone < kDyeZones; ++zone) {
        if (!put_swatch(t, {kDyeTemplates[zone], dye.items[zone], true, game_colour(dye.rgb)}))
            return false;
    }
    return true;
}

bool WeaponDyeRows::apply_swatches(const WeaponDyeTables& t, const WeaponWrap& wrap)
{
    const auto like = wrap_like(wrap);
    if (!put_swatch(t, {like, wrap.item, false, 0u, true, wrap.texture}))
        return false;
    keep_like(wrap.item, like);
    return true;
}

bool WeaponDyeRows::apply_swatches(const WeaponDyeTables& t, const WeaponPalette& palette,
                                   const std::array<std::optional<uint32_t>, kDyeZones>& rgb)
{
    if (!rgb[0])
        return false;
    // As on the stock tiles: the main colour, then the other ones in zone order. The
    // matte tile has room for two of them, the metallic one for one.
    std::array<uint32_t, 2> colours{};
    std::size_t count = 0u;
    bool dark = false; // some parts keep a stock colour
    for (const std::size_t zone : {1u, 2u, 3u, 5u}) {
        dark = dark || !rgb[zone];
        if (!rgb[zone] || (zone == 1u && rgb[zone] == rgb[0]))
            continue;
        const auto colour = game_colour(*rgb[zone]);
        if (count < colours.size() && (count == 0u || colours[0] != colour))
            colours[count++] = colour;
    }
    if (count == 1u) {
        colours[1] = colours[0];
        if (dark && !palette.metallic)
            colours[0] = 0u; // next to the stock dark one
    }
    return put_swatch(t, {palette.like().palette, palette.bundle, true, game_colour(*rgb[0]), true, 0u, colours});
}

bool WeaponDyeRows::apply_preset(const WeaponDyeTables& t, const WeaponWrap& wrap)
{
    auto* m = t.presets;
    if (!map_ok(m))
        return false;
    if (const auto mine = probe(*m, preset_layout, wrap.preset, false); mine.slot) {
        auto* image = contains(own_presets_, wrap.preset) ? preset_image(mine.slot) : nullptr;
        if (!image)
            return false;
        publish<uint64_t>(image, preset_texture_key, wrap.texture);
        return true;
    }
    if (!t.db_base || !t.alloc || !header_ok(t.items))
        return false;
    std::array<const uint8_t*, 2> rows{};
    const auto like_id = wrap_like(wrap);
    const auto* like = find_row(t, *t.items, like_id);
    if (!like || !template_rows(like, 2u, rows))
        return false;
    const auto stock = rd<uint32_t>(meta_of(rows[0]), colour_primary);
    if (stock == 0u || stock != rd<uint32_t>(meta_of(rows[1]), colour_primary))
        return false; // pattern and finish name the same preset in every stock wrap
    const auto source = probe(*m, preset_layout, stock, false);
    const auto free = probe(*m, preset_layout, wrap.preset, true);
    if (!source.slot || !free.slot || !preset_image(source.slot) || !map_has_room(*m, preset_layout))
        return false;

    std::array<uint8_t, kPresetSlotSize> slot{};
    std::memcpy(slot.data(), source.slot, slot.size());
    wr<uint32_t>(slot.data(), 0u, wrap.preset);
    for (const auto& array : preset_arrays) {
        const auto count = rd<uint32_t>(slot.data(), array.offset + 4u);
        const auto data = rd<uint64_t>(slot.data(), array.offset + 8u);
        uint8_t* own = nullptr;
        if (count > max_preset_params || (count != 0u && !sane(data, 4u)))
            return false;
        if (count != 0u && !(own = clone(t, pointer(data), count * array.stride)))
            return false;
        set_array(slot.data(), array.offset, own, count);
    }
    wr<uint64_t>(preset_image(slot.data()), preset_texture_key, wrap.texture);
    if (!contains(own_presets_, wrap.preset))
        own_presets_.push_back(wrap.preset);
    std::memcpy(free.slot, slot.data(), slot.size());
    occupy(*m, free, wrap.preset);
    keep_like(wrap.item, like_id);
    return true;
}

void WeaponDyeRows::restore_catalog(Catalog& saved, const WeaponCatalogHeader* live)
{
    auto* h = saved.header;
    if (h && h == live && h->offsets == saved.published) {
        publish<uint32_t>(h, offsetof(WeaponCatalogHeader, count), saved.original.count);
        publish<uint64_t>(h, offsetof(WeaponCatalogHeader, offsets), saved.original.offsets);
        publish<uint32_t>(h, offsetof(WeaponCatalogHeader, capacity), saved.original.capacity);
        h->sorted = saved.original.sorted;
        h->dirty = saved.original.dirty;
        h->needs_sort = saved.original.needs_sort;
    }
    saved = {};
}

void WeaponDyeRows::restore(const WeaponDyeTables& t)
{
    if (t.db_base && header_ok(t.lists)) {
        for (uint32_t i = 0u; i < t.lists->count; ++i) {
            auto* array = list_array(t, i);
            const auto it = std::find_if(lists_.begin(), lists_.end(), [&](const List& l) {
                return array && l.array == array && rd<uint64_t>(array, 8u) == l.published;
            });
            if (it == lists_.end())
                continue;
            publish<uint32_t>(array, 4u, it->count);
            publish<uint64_t>(array, 8u, it->original);
            publish<uint32_t>(array, 0u, it->cap);
        }
    }
    lists_.clear();
    lists_offsets_ = 0u;
    // Items first: they name the colours.
    restore_catalog(items_, t.items);
    restore_catalog(colours_, t.colours);
    own_items_.clear();
    if (map_ok(t.swatches)) {
        for (const auto id : own_swatches_)
            vacate(*t.swatches, swatch_layout, id);
    }
    own_swatches_.clear();
    if (map_ok(t.presets)) {
        for (const auto id : own_presets_)
            vacate(*t.presets, preset_layout, id);
    }
    own_presets_.clear();
    wrap_likes_.clear();
}

} // namespace vise::core
