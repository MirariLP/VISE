#pragma once

// Weapon dyes, wraps and palettes registered at runtime (game build 1.0.2.1).
//
// Weapon Cosmetics > Colors > Dye lists one item per colour and paint zone; six
// zones, all weapons share them. A stock dye is:
//
//   colour record  *(image + 0x08568288)  entry 0x38, meta 0x30: id +0x08,
//                                         colour +0x28 and +0x2C (0xAABBGGRR)
//   colour item    *(image + 0x0A922F88)  entry 0x50: +0x28 {cap, count, ptr} of
//                                         colour entries, +0x38 {cap, count, ptr} of
//                                         byte pairs; meta 0x40: id +0x08, slot
//                                         +0x0C, +0x30 {cap, count, ptr} of colour ids
//   zone list      *(image + 0x085683E8)  entry 0x28, meta 0x20: id +0x08, +0x10
//                                         {cap, count, ptr} of the item ids a
//                                         weapon accepts (searched linearly)
//   shop swatch    *(image + 0x08D479F8)  {groups, rows, ptr} hash map, item id ->
//                                         {colour, .., pattern ptr +0x10, ..}
//
// The three catalogs have the header and entry base of the weapon catalogs
// (weapon_register.hpp): offsets from the item DB base, key at entry +0x20, meta
// at entry +0x10. A new dye clones the rows of one stock dye in every zone under
// new ids. Stock rows are not changed; the zone lists get a longer copy of their
// array. Layouts are from static reading of the 1.0.2.1 executable and data.
//
// A wrap (Cosmetics > Wraps) is one item of the same kind, for the whole weapon. It
// names two rows of the colour catalog, a pattern and a finish (same row class, same
// sizes), and both hold the hash of a surface preset at meta +0x28:
//
//   surface presets  *(image + 0x08D47538) + 0x10  {groups, rows, ptr} hash map,
//                    preset hash -> {.., floats +0x08, colours +0x18, ints +0x28,
//                    textures +0x38}, each {cap, count, ptr}; a texture is {u32
//                    parameter, .., u64 key +0x08, ..}
//
// The preset is looked up by hash each time a weapon gets its look. A new wrap clones
// a stock wrap's item, rows and preset and puts its own texture key into the clone.
//
// A palette (Cosmetics > Palettes) is no weapon item but a shop bundle: the items of
// a whole look, one per zone, sold together (native_items.hpp). Here it only has a
// swatch; its own colours are dyes.

#include <vise.h>
#include <vise/weapon_register.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vise::core {

inline constexpr uint32_t kDyeColourCatalogRva = 0x08568288u;
inline constexpr uint32_t kDyeItemCatalogRva = 0x0A922F88u;
inline constexpr uint32_t kDyeListCatalogRva = 0x085683E8u;
inline constexpr uint32_t kDyeSwatchMapRva = 0x08D479F8u;
inline constexpr uint32_t kSurfacePresetsRva = 0x08D47538u; // -> object, the map is at +0x10

inline constexpr uint32_t kDyeColourEntrySize = 0x38u;
inline constexpr uint32_t kDyeColourMetaSize = 0x30u;
inline constexpr uint32_t kDyeItemEntrySize = 0x50u;
inline constexpr uint32_t kDyeItemMetaSize = 0x40u;
inline constexpr uint32_t kDyeMaxCatalogRows = 65536u;

inline constexpr uint32_t kDyeSwatchGroupSize = 0x290u; // 16 control bytes, 16 slots
inline constexpr uint32_t kDyeSwatchSlotSize = 0x28u;   // key u32, value at +8
inline constexpr uint32_t kDyeSwatchPatternSize = 0x58u; // texture key u64, .., colours at +0x28
inline constexpr uint32_t kPresetGroupSize = 0x590u;
inline constexpr uint32_t kPresetSlotSize = 0x58u;

inline constexpr std::size_t kDyeZones = 6u;
inline constexpr uint32_t kDyeMaxCustom = 16u;
inline constexpr uint32_t kDyeMaxPrice = 10'000'000u;
inline constexpr uint32_t kDyeDefaultPrice = 115u; // what the stock dyes cost

// "Cobalt" in each paint zone: the rows a new dye is cloned from, and the dye
// it is listed after in the shop.
inline constexpr std::array<uint32_t, kDyeZones> kDyeTemplates{
    0xC45805D5u, 0x9F64B113u, 0x5030FAA2u, 0xC6778481u, 0x37A91679u, 0x50763450u};

// The weapon Cosmetics menus in the shop's item sets. Each is there once per kind of
// weapon, and holds sections (subtabs); one with a single section shows no tabs.
// `section` is the stock section with the template in it. A section's key is also the
// text hash of its title.
struct CosmeticMenu {
    uint32_t group; // a dye's paint zone, kPaletteMenus or kWrapMenus
    uint32_t key;
    uint32_t section;
};
inline constexpr uint32_t kPaletteMenus = 6u;
inline constexpr uint32_t kWrapMenus = 7u;
inline constexpr std::array<CosmeticMenu, 17> kCosmeticMenus{{
    {0u, 0x4D78FCC5u, 0x7EEE8E3Bu}, {0u, 0x9BC41015u, 0x7ABD3F14u}, // Colorful
    {1u, 0x80F591A1u, 0xE7B3E67Bu}, {1u, 0x4462B2F5u, 0x74F8F9FDu},
    {2u, 0xB7BA7D72u, 0xDD55D055u}, {2u, 0xA4129D91u, 0xE0D3B8AAu},
    {3u, 0xB9F7A893u, 0xBB7CA80Eu}, {3u, 0xE95FF2AFu, 0x6ADA21F4u},
    {4u, 0xBDAEE715u, 0x77E11C7Bu}, {4u, 0x23D01697u, 0xB1451358u}, {4u, 0xDA76625Bu, 0x701FE5A4u},
    {5u, 0x030EACF2u, 0x3152A89Eu}, {5u, 0xCBD40445u, 0xD7B4490Cu},
    {kPaletteMenus, 0x686AA37Au, 0x2E9E3422u}, {kPaletteMenus, 0xBDAE77E6u, 0xD1289586u}, // Classic
    {kWrapMenus, 0x8B455093u, 0xF4030F1Au}, {kWrapMenus, 0xE35354EBu, 0x141758A2u}, // Signature
}};

inline constexpr uint32_t kWrapMaxCustom = 16u;
inline constexpr uint32_t kWrapDefaultPrice = 825u;
// "Spring is Coming": its preset shows the texture in its own colours.
inline constexpr uint32_t kWrapDefaultLike = 0xE62F53ECu;

inline constexpr uint32_t kPaletteMaxCustom = 16u;
inline constexpr uint32_t kPaletteDefaultPrice = 25u;

// The stock palettes a new one is cloned from, and the item each has per paint
// zone (order of kDyeTemplates). The rest of a palette is its finish.
struct PaletteTemplate {
    uint32_t palette;
    std::array<uint32_t, kDyeZones> items;
};
inline constexpr PaletteTemplate kPaletteMatte{ // "Overgrowth"
    0x5C9D31FCu, {0x0051BD75u, 0x87BBB301u, 0xEE29EF74u, 0xC0102AEEu, 0xF56D4397u, 0xFA5B17CFu}};
inline constexpr PaletteTemplate kPaletteMetallic{ // "Bronzed"
    0x79DD6C7Cu, {0xD655021Eu, 0xCEE3900Du, 0xEE29EF74u, 0xC0102AEEu, 0x3E042C7Eu, 0xE969D86Du}};
// The dyes of a palette by the names the game's Colors menu has for the paint zones.
// Zones 0 and 4 are both "Primary Frame", for different weapons. Only `main` is
// required: `secondary` falls back to it, the others to `accent`, and without that to
// the stock palette's dark colours. (Wood Furniture takes stains, not dyes.)
struct PaletteDyes {
    std::string_view main;           // Primary Frame
    std::string_view accent{};
    std::string_view secondary{};    // Secondary Parts & Attachments, zone 1
    std::string_view minor{};        // Minor Parts & Fixings, zone 2
    std::string_view internal{};     // Internal Mechanisms, zone 3
    std::string_view polymer{};      // Polymer Furniture, zone 5
};

// The game's hash maps: groups of 16 control bytes and 16 slots.
struct DyeSwatchMap {
    uint32_t groups; // power of two
    uint32_t rows;
    uint8_t* data;
};
static_assert(sizeof(DyeSwatchMap) == 0x10u);

struct WeaponDyeTables {
    uint8_t* db_base = nullptr;
    WeaponCatalogHeader* colours = nullptr;
    WeaponCatalogHeader* items = nullptr;
    WeaponCatalogHeader* lists = nullptr;
    DyeSwatchMap* swatches = nullptr; // null while the shop swatches are not loaded
    DyeSwatchMap* presets = nullptr;  // null while the surface presets are not loaded
    WeaponAllocFn alloc = nullptr;
    void* alloc_user = nullptr;
};

// The key of a section of our own in the menu `menu`: one per title and menu,
// because the game wants a key only once.
[[nodiscard]] uint32_t weapon_section_key(std::string_view title, uint32_t menu);
// 1..64 UTF-8 bytes, as for a label.
[[nodiscard]] bool valid_weapon_section(std::string_view title) noexcept;

struct WeaponDye {
    std::string name;  // [a-z0-9_], 1..48; the ids are derived from it
    std::string label; // shown in the shop
    uint32_t rgb = 0;  // 0xRRGGBB
    uint32_t price = kDyeDefaultPrice;
    std::array<uint32_t, kDyeZones> items{};
    std::array<uint32_t, kDyeZones> colours{};
};

struct WeaponWrap {
    std::string name;
    std::string label;
    uint64_t texture = 0; // key of a texture in the game's or VISE's texture pools
    uint32_t like = kWrapDefaultLike;
    uint32_t price = kWrapDefaultPrice;
    uint32_t item = 0;
    uint32_t pattern = 0;
    uint32_t finish = 0;
    uint32_t preset = 0;
};

struct WeaponPalette {
    std::string name;
    std::string label;
    std::array<std::string, kDyeZones> dyes{}; // names per zone; empty: the stock palette's
    bool metallic = false;
    uint32_t price = kPaletteDefaultPrice;
    uint32_t bundle = 0;

    [[nodiscard]] const PaletteTemplate& like() const noexcept
    {
        return metallic ? kPaletteMetallic : kPaletteMatte;
    }
};

// Checks name, label, colour and price and derives the ids (joaat of
// "vise_dye_<name>_item_<zone>" / "..._colour_<zone>", stable across sessions
// because the save keeps the item ids).
[[nodiscard]] vise_status_t make_weapon_dye(std::string_view name, std::string_view label, uint32_t rgb,
                                            uint32_t price, WeaponDye& out);

// Saved dyes, one per line: "<name> <RRGGBB> <price> <label>". Lines that do not
// parse are skipped.
[[nodiscard]] std::vector<WeaponDye> parse_weapon_dyes(std::string_view text);
[[nodiscard]] std::string format_weapon_dyes(const std::vector<WeaponDye>& dyes);

// The same for wraps ("vise_wrap_<name>_..."), saved as
// "<name> <texture, 16 hex digits> <like, 8 hex digits> <price> <label>".
[[nodiscard]] vise_status_t make_weapon_wrap(std::string_view name, std::string_view label, uint64_t texture,
                                             uint32_t like, uint32_t price, WeaponWrap& out);
[[nodiscard]] std::vector<WeaponWrap> parse_weapon_wraps(std::string_view text);
[[nodiscard]] std::string format_weapon_wraps(const std::vector<WeaponWrap>& wraps);

// Palettes are not saved: weapons only refer to the dyes in them.
[[nodiscard]] vise_status_t make_weapon_palette(std::string_view name, std::string_view label,
                                                const PaletteDyes& dyes, bool metallic, uint32_t price,
                                                WeaponPalette& out);

// The game-table side. Not synchronised: the host serialises calls and runs
// them inside a fault guard.
class WeaponDyeRows {
public:
    // Adds the rows of `dye` that are missing and updates the colour of rows
    // that are there, so it can be called again at any time. VISE_OK: colour,
    // item and list rows are in place. VISE_ERR_UNAVAILABLE: a table or a
    // template row is not loaded. VISE_ERR_ALREADY_REGISTERED: a stock row has one
    // of the ids. Nothing is published unless every zone can be.
    [[nodiscard]] vise_status_t apply(const WeaponDyeTables& tables, const WeaponDye& dye);

    // The same for a wrap's item, pattern and finish. A wrap keeps the `like` its first
    // part was made from, for all its parts, until restore(): they have to match.
    [[nodiscard]] vise_status_t apply(const WeaponDyeTables& tables, const WeaponWrap& wrap);

    // The stock wrap its parts in the game were made from; `wrap.like` before that.
    [[nodiscard]] uint32_t like_of(const WeaponWrap& wrap) const noexcept;

    // False once the game has loaded one of the catalogs again: every dye and wrap
    // needs apply() then. Only compares pointers.
    [[nodiscard]] bool current(const WeaponDyeTables& tables) const noexcept;

    // Adds or updates the shop swatches. True when all zones have one.
    [[nodiscard]] bool apply_swatches(const WeaponDyeTables& tables, const WeaponDye& dye);

    [[nodiscard]] bool apply_swatches(const WeaponDyeTables& tables, const WeaponWrap& wrap);
    // `rgb` per zone, none where the stock palette's colour stays; the first is needed.
    [[nodiscard]] bool apply_swatches(const WeaponDyeTables& tables, const WeaponPalette& palette,
                                      const std::array<std::optional<uint32_t>, kDyeZones>& rgb);

    // Adds the wrap's surface preset or updates its texture. True when it is there.
    [[nodiscard]] bool apply_preset(const WeaponDyeTables& tables, const WeaponWrap& wrap);

    // Puts back every array this object replaced that is still in use.
    void restore(const WeaponDyeTables& tables);

private:
    // An item to add: a clone of `like` whose colour catalog rows get the ids
    // `rows` and the values `primary` (+0x28) and, for a colour, `secondary` (+0x2C).
    struct Item {
        uint32_t like = 0;
        uint32_t id = 0;
        std::array<uint32_t, 2> rows{};
        uint32_t row_count = 0;
        uint32_t primary = 0;
        bool secondary = false;
    };
    struct Swatch {
        uint32_t like = 0;
        uint32_t id = 0;
        bool has_colour = false;
        uint32_t colour = 0;
        bool own_pattern = false; // clone the pattern of `like`, with:
        uint64_t texture = 0;     // this texture unless 0
        std::array<uint32_t, 2> colours{}; // these in place of its first two unless 0
    };

    static vise_status_t build(const WeaponDyeTables& tables, const uint8_t* source, const Item& item,
                               const std::array<uint8_t*, 2>& there, std::vector<uint8_t*>& rows,
                               uint8_t*& entry);
    vise_status_t place(const WeaponDyeTables& tables, const Item* items, std::size_t count);
    bool put_swatch(const WeaponDyeTables& tables, const Swatch& swatch);

    struct WrapLike {
        uint32_t item = 0;
        uint32_t like = 0;
    };
    uint32_t wrap_like(const WeaponWrap& wrap); // like_of; also makes room for keep_like
    void keep_like(uint32_t item, uint32_t like) noexcept;

    struct Catalog {
        WeaponCatalogHeader* header = nullptr;
        WeaponCatalogHeader original{};
        uint64_t published = 0;
    };
    struct List {
        uint8_t* array = nullptr; // {cap u32, count u32, ptr}
        uint32_t cap = 0;
        uint32_t count = 0;
        uint64_t original = 0;
        uint64_t published = 0;
    };

    void publish_catalog(Catalog& saved, WeaponCatalogHeader& header, uint32_t* offsets, uint32_t count);
    static void restore_catalog(Catalog& saved, const WeaponCatalogHeader* live);

    Catalog colours_{};
    Catalog items_{};
    std::vector<List> lists_;
    uint64_t lists_offsets_ = 0;
    std::vector<uint32_t> own_items_;
    std::vector<uint32_t> own_swatches_;
    std::vector<uint32_t> own_presets_;
    std::vector<WrapLike> wrap_likes_;
};

} // namespace vise::core
