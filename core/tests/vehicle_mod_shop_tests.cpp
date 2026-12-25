#include <vise/vehicle_mod_shop.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* expr, int line)
{
    if (!condition) {
        std::fprintf(stderr, "FAIL [line %d]: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct Arena {
    std::vector<uint8_t> bytes;

    explicit Arena(std::size_t size) : bytes(size, 0) {}

    std::uintptr_t base() const
    {
        return reinterpret_cast<std::uintptr_t>(bytes.data());
    }

    uint8_t* at(uint32_t offset)
    {
        return bytes.data() + offset;
    }

    template <typename T>
    T* place(uint32_t offset)
    {
        return reinterpret_cast<T*>(at(offset));
    }
};

void write_u8(uint8_t* data, uint8_t value)
{
    std::memcpy(data, &value, sizeof(value));
}

void write_u32(uint8_t* data, uint32_t value)
{
    std::memcpy(data, &value, sizeof(value));
}

void write_ptr(uint8_t* data, const void* pointer)
{
    const auto bits = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pointer));
    std::memcpy(data, &bits, sizeof(bits));
}

using vise::core::ModKitCatalogView;
using vise::core::ModKitObservation;
using vise::core::ModKitObservationRing;
using vise::core::kCatalogCountOffset;
using vise::core::kCatalogDirtyOffset;
using vise::core::kCatalogEntryKeyOffset;
using vise::core::kCatalogEntryValidOffset;
using vise::core::kCatalogOffsetsOffset;
using vise::core::kCatalogSortedOffset;
using vise::core::kFittedModKitHashOffset;
using vise::core::kGameCoffTimestamp_1_0_2_1;
using vise::core::kGameImageSize_1_0_2_1;
using vise::core::kModGroupItemCountOffset;
using vise::core::kModGroupItemsOffset;
using vise::core::kModGroupSlotHolderOffset;
using vise::core::kModItemHashOffset;
using vise::core::kModItemMetaCategoryOffset;
using vise::core::kModItemMetaOffset;
using vise::core::kModItemValidOffset;
using vise::core::kModKitGroupCountOffset;
using vise::core::kModKitGroupsOffset;
using vise::core::kModKitMaxGroups;
using vise::core::kModKitObserveRingDepth;
using vise::core::kSlotHolderCountOffset;
using vise::core::kSlotHolderHashesOffset;

constexpr uint32_t kLowKit = 0x100u;
constexpr uint32_t kMidKit = 0x180u;
constexpr uint32_t kHighKit = 0x200u;
constexpr uint32_t kBodyGroup = 0x280u;
constexpr uint32_t kLightGroup = 0x300u;
constexpr uint32_t kBodyHolder = 0x380u;
constexpr uint32_t kLightHolder = 0x3C0u;
constexpr uint32_t kBodyMeta = 0x400u;
constexpr uint32_t kLightMeta = 0x440u;
constexpr uint32_t kDeadMeta = 0x480u;
constexpr uint32_t kBodyItem = 0x4C0u;
constexpr uint32_t kLightItem = 0x520u;
constexpr uint32_t kDeadItem = 0x580u;
constexpr uint32_t kBodySlots = 0x600u;
constexpr uint32_t kLightSlots = 0x620u;
constexpr uint32_t kBodyItemPtrs = 0x640u;
constexpr uint32_t kLightItemPtrs = 0x680u;
constexpr uint32_t kMidGroupPtrs = 0x6C0u;
constexpr uint32_t kOffsets = 0x700u;
constexpr uint32_t kCatalog = 0x740u;

void fill_item(Arena& arena, uint32_t item, uint32_t meta, uint32_t hash, uint32_t slot,
               uint32_t category, uint8_t valid)
{
    write_u8(arena.at(item) + kModItemValidOffset, valid);
    write_u32(arena.at(item) + kModItemHashOffset, hash);
    write_ptr(arena.at(item) + kModItemMetaOffset, arena.at(meta));
    write_u32(arena.at(meta) + 0x0Cu, slot);
    write_u32(arena.at(meta) + kModItemMetaCategoryOffset, category);
}

void fill_group(Arena& arena, uint32_t group, uint32_t holder, uint32_t slots, uint32_t slot_count,
                uint32_t item_ptrs, uint32_t item_count)
{
    write_ptr(arena.at(group) + kModGroupSlotHolderOffset, arena.at(holder));
    write_u32(arena.at(holder) + 0x10u, slot_count);
    write_u32(arena.at(holder) + kSlotHolderCountOffset, slot_count);
    write_ptr(arena.at(holder) + kSlotHolderHashesOffset, arena.at(slots));
    write_u32(arena.at(group) + 0x28u, item_count);
    write_u32(arena.at(group) + kModGroupItemCountOffset, item_count);
    write_ptr(arena.at(group) + kModGroupItemsOffset, arena.at(item_ptrs));
}

void fill_kit(Arena& arena, uint32_t kit, uint32_t hash, uint32_t groups, uint32_t group_count)
{
    write_u8(arena.at(kit) + kCatalogEntryValidOffset, 1u);
    write_u32(arena.at(kit) + kCatalogEntryKeyOffset, hash);
    write_u32(arena.at(kit) + kModKitGroupCountOffset, group_count);
    if (group_count != 0u)
        write_ptr(arena.at(kit) + kModKitGroupsOffset, arena.at(groups));
}

void fill_catalog(Arena& arena, uint32_t count, bool sorted, bool dirty)
{
    write_u32(arena.at(kCatalog) + 0x10u, count);
    write_u32(arena.at(kCatalog) + kCatalogCountOffset, count);
    write_ptr(arena.at(kCatalog) + kCatalogOffsetsOffset, arena.at(kOffsets));
    write_u8(arena.at(kCatalog) + kCatalogSortedOffset, sorted ? 1u : 0u);
    write_u8(arena.at(kCatalog) + kCatalogDirtyOffset, dirty ? 1u : 0u);
}

ModKitCatalogView view_of(Arena& arena)
{
    ModKitCatalogView view;
    view.catalog = arena.at(kCatalog);
    view.database_base = arena.base();
    return view;
}

void test_offsets()
{
    CHECK(kCatalogCountOffset == 0x14u);
    CHECK(kCatalogOffsetsOffset == 0x18u);
    CHECK(kCatalogEntryValidOffset == 0x19u);
    CHECK(kCatalogEntryKeyOffset == 0x20u);
    CHECK(kModKitGroupCountOffset == 0x4Cu);
    CHECK(kModKitGroupsOffset == 0x50u);
    CHECK(kModGroupSlotHolderOffset == 0x10u);
    CHECK(kSlotHolderCountOffset == 0x14u);
    CHECK(kSlotHolderHashesOffset == 0x18u);
    CHECK(kModGroupItemCountOffset == 0x2Cu);
    CHECK(kModGroupItemsOffset == 0x30u);
    CHECK(kModItemMetaOffset == 0x10u);
    CHECK(kModItemMetaCategoryOffset == 0x18u);
    CHECK(kFittedModKitHashOffset == 0x2E0u);
    CHECK(kModKitObserveRingDepth == 32u);
    CHECK(kModKitMaxGroups == 256u);
    CHECK(vise::core::kItemDatabaseBaseRva == 0x0AB83EC0u);
    CHECK(vise::core::kModKitCatalogRva == 0x0A922F20u);
    CHECK(vise::core::kModItemCatalogRva == 0x0AB83EB8u);
    CHECK(kGameImageSize_1_0_2_1 == 0x0B06D000u);
    CHECK(kGameCoffTimestamp_1_0_2_1 == 0x6AF783D4u);
}

void test_walk_and_readonly()
{
    Arena arena(0x800u);
    fill_item(arena, kBodyItem, kBodyMeta, 0x1111u, 0xD418625Eu, 0xAAu, 1u);
    fill_item(arena, kLightItem, kLightMeta, 0x2222u, 0x8C570222u, 0xBBu, 1u);
    fill_item(arena, kDeadItem, kDeadMeta, 0x3333u, 0xBC96A7E5u, 0xCCu, 0u);
    write_u32(arena.at(kBodySlots), 0xD418625Eu);
    write_u32(arena.at(kBodySlots) + 4u, 0xBC96A7E5u);
    write_u32(arena.at(kLightSlots), 0x8C570222u);
    write_ptr(arena.at(kBodyItemPtrs), arena.at(kBodyItem));
    write_ptr(arena.at(kBodyItemPtrs) + 8u, nullptr);
    write_ptr(arena.at(kBodyItemPtrs) + 16u, arena.at(kDeadItem));
    write_ptr(arena.at(kLightItemPtrs), arena.at(kLightItem));
    fill_group(arena, kBodyGroup, kBodyHolder, kBodySlots, 2u, kBodyItemPtrs, 3u);
    fill_group(arena, kLightGroup, kLightHolder, kLightSlots, 1u, kLightItemPtrs, 1u);
    write_ptr(arena.at(kMidGroupPtrs), arena.at(kBodyGroup));
    write_ptr(arena.at(kMidGroupPtrs) + 8u, nullptr);
    write_ptr(arena.at(kMidGroupPtrs) + 16u, arena.at(kLightGroup));
    fill_kit(arena, kLowKit, 0x1000u, 0u, 0u);
    fill_kit(arena, kMidKit, 0x2000u, kMidGroupPtrs, 3u);
    fill_kit(arena, kHighKit, 0x3000u, 0u, 0u);
    write_u32(arena.at(kOffsets), kLowKit);
    write_u32(arena.at(kOffsets) + 4u, kMidKit);
    write_u32(arena.at(kOffsets) + 8u, kHighKit);
    fill_catalog(arena, 3u, true, false);

    const uint8_t dirty_before = arena.at(kCatalog)[kCatalogDirtyOffset];
    ModKitObservation observed;
    CHECK(vise::core::observe_mod_kit(view_of(arena), 0x2000u, observed));
    CHECK(arena.at(kCatalog)[kCatalogDirtyOffset] == dirty_before);
    CHECK(observed.kit_hash == 0x2000u);
    CHECK(observed.groups.size() == 2u);
    CHECK(observed.groups[0].group_index == 0u);
    CHECK(observed.groups[0].slot_hashes.size() == 2u);
    CHECK(observed.groups[0].slot_hashes[0] == 0xD418625Eu);
    CHECK(observed.groups[0].slot_hashes[1] == 0xBC96A7E5u);
    CHECK(observed.groups[0].item_count == 3u);
    CHECK(observed.groups[0].item_hashes.size() == 1u);
    CHECK(observed.groups[0].item_hashes[0] == 0x1111u);
    CHECK(observed.groups[0].category_hashes[0] == 0xAAu);
    CHECK(observed.groups[1].group_index == 2u);
    CHECK(observed.groups[1].slot_hashes[0] == 0x8C570222u);
    CHECK(observed.groups[1].item_hashes[0] == 0x2222u);
    CHECK(observed.groups[1].category_hashes[0] == 0xBBu);

    ModKitObservation missing;
    CHECK(vise::core::observe_mod_kit(view_of(arena), 0x9999u, missing));
    CHECK(missing.groups.empty());

    write_u8(arena.at(kMidKit) + kCatalogEntryValidOffset, 0u);
    ModKitObservation invalid;
    CHECK(vise::core::observe_mod_kit(view_of(arena), 0x2000u, invalid));
    CHECK(invalid.groups.empty());
}

void test_dirty_linear_and_limits()
{
    Arena arena(0x800u);
    fill_kit(arena, kLowKit, 0x50u, 0u, 0u);
    fill_kit(arena, kMidKit, 0x10u, 0u, 0u);
    write_u32(arena.at(kOffsets), kLowKit);
    write_u32(arena.at(kOffsets) + 4u, kMidKit);
    fill_catalog(arena, 2u, true, true);

    ModKitObservation observed;
    CHECK(vise::core::observe_mod_kit(view_of(arena), 0x10u, observed));
    CHECK(observed.kit_hash == 0x10u);
    CHECK(observed.groups.empty());

    write_u32(arena.at(kLowKit) + kModKitGroupCountOffset, kModKitMaxGroups + 1u);
    CHECK(!vise::core::observe_mod_kit(view_of(arena), 0x50u, observed));
}

void test_unreadable_range()
{
    Arena arena(0x800u);
    fill_item(arena, kBodyItem, kBodyMeta, 0x44u, 1u, 2u, 1u);
    write_u32(arena.at(kBodySlots), 1u);
    write_ptr(arena.at(kBodyItemPtrs), arena.at(kBodyItem));
    fill_group(arena, kBodyGroup, kBodyHolder, kBodySlots, 1u, kBodyItemPtrs, 1u);
    write_ptr(arena.at(kMidGroupPtrs), arena.at(kBodyGroup));
    fill_kit(arena, kMidKit, 0x77u, kMidGroupPtrs, 1u);
    write_u32(arena.at(kOffsets), kMidKit);
    fill_catalog(arena, 1u, false, false);

    ModKitCatalogView view = view_of(arena);
    view.readable = [](const void* bytes, std::size_t, void*) noexcept {
        return bytes != nullptr;
    };
    ModKitObservation ok;
    CHECK(vise::core::observe_mod_kit(view, 0x77u, ok));
    CHECK(ok.groups.size() == 1u);

    view.readable = [](const void* bytes, std::size_t size, void* user) noexcept {
        const auto start = reinterpret_cast<std::uintptr_t>(bytes);
        const auto block = reinterpret_cast<std::uintptr_t>(user);
        const auto end = start + size;
        return end <= block || start >= block + 0x20u;
    };
    view.readable_user = arena.at(kBodyMeta);
    ModKitObservation blocked;
    CHECK(!vise::core::observe_mod_kit(view, 0x77u, blocked));
}

void test_fitted_hash_and_fingerprint()
{
    std::vector<uint8_t> component(0x2E4u, 0u);
    write_u32(component.data() + kFittedModKitHashOffset, 0xABCDu);
    uint32_t hash = 0;
    CHECK(vise::core::read_fitted_mod_kit_hash(component.data(), nullptr, nullptr, hash));
    CHECK(hash == 0xABCDu);

    ModKitCatalogView view;
    CHECK(!vise::core::bind_mod_kit_catalog(component.data(), 1u, kGameCoffTimestamp_1_0_2_1, nullptr,
                                           nullptr, view));
    CHECK(!vise::core::bind_mod_kit_catalog(component.data(), kGameImageSize_1_0_2_1 - 1u,
                                           kGameCoffTimestamp_1_0_2_1, nullptr, nullptr, view));
    CHECK(!vise::core::bind_mod_kit_catalog(component.data(), kGameImageSize_1_0_2_1, 1u, nullptr,
                                           nullptr, view));
    CHECK(view.catalog == nullptr);

    // Native builds (HUSTLER2) grow SizeOfImage beyond stock 1.0.2.1 while keeping stock RVAs.
    struct NativeProbe {
        const void* base = nullptr;
        bool saw_db = false;
        bool saw_cat = false;
    } probe{};
    std::vector<uint8_t> fake_slots(16u, 0u);
    probe.base = fake_slots.data();
    const auto reject_after_header = [](const void* bytes, std::size_t, void* user) noexcept -> bool {
        auto* p = static_cast<NativeProbe*>(user);
        const auto delta = reinterpret_cast<std::uintptr_t>(bytes) - reinterpret_cast<std::uintptr_t>(p->base);
        if (delta == vise::core::kItemDatabaseBaseRva) p->saw_db = true;
        if (delta == vise::core::kModKitCatalogRva) p->saw_cat = true;
        return false;
    };
    const uint32_t native_size = kGameImageSize_1_0_2_1 + 0x374000u; // 188,616,704 bytes
    CHECK(!vise::core::bind_mod_kit_catalog(fake_slots.data(), native_size, kGameCoffTimestamp_1_0_2_1,
                                            reject_after_header, &probe, view));
    CHECK(probe.saw_db);
}

void test_ring()
{
    ModKitObservationRing ring;
    for (uint32_t i = 0; i < kModKitObserveRingDepth + 1u; ++i) {
        ModKitObservation record;
        record.kit_hash = 1000u + i;
        CHECK(ring.push(std::move(record)));
    }
    CHECK(ring.size() == kModKitObserveRingDepth);
    CHECK(ring.latest_sequence() == kModKitObserveRingDepth + 1u);

    ModKitObservation oldest;
    uint64_t sequence = 0;
    CHECK(ring.at(0u, oldest, sequence));
    CHECK(sequence == 2u);
    CHECK(oldest.kit_hash == 1001u);

    ModKitObservation newest;
    CHECK(ring.at(kModKitObserveRingDepth - 1u, newest, sequence));
    CHECK(sequence == kModKitObserveRingDepth + 1u);
    CHECK(newest.kit_hash == 1000u + kModKitObserveRingDepth);
    CHECK(!ring.at(kModKitObserveRingDepth, newest, sequence));
}

} // namespace

int main()
{
    test_offsets();
    test_walk_and_readonly();
    test_dirty_linear_and_limits();
    test_unreadable_range();
    test_fitted_hash_and_fingerprint();
    test_ring();
    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("vehicle_mod_shop_tests ok\n");
    return 0;
}
