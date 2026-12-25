// Shop bundles (native_item_bundles_put): clones in the game's three bundle
// tables, their name, and the unlock checks that must answer yes for them. Runs
// on a synthetic image holding the checked 1.0.2.1 bytes.
#include <vise/native_items.hpp>

#include <cstdio>

#if defined(_WIN32) && defined(_MSC_VER) && defined(_M_X64)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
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

constexpr uint32_t image_size = 0x0ABBA000u;
constexpr uint32_t stock = 0x5C9D31FCu;
constexpr uint32_t name_type = 0x73186832u;

struct List {
    const void* data = nullptr;
    uint16_t count = 0u;
    uint16_t cap = 0u;
    uint32_t pad = 0u;
};
struct Bundle {
    uint32_t key, a = 0u, id, b = 0u;
    List tags, members, groups;
};
struct Member {
    uint32_t item, flags = 0x00010001u, amount = 1u;
    uint32_t rest[9]{};
};
struct Group {
    uint32_t key, a = 0u, id, b = 0u;
    List hashes;
};
struct Label {
    uint32_t type, a = 0u;
    List texts;
};
struct Ui {
    uint32_t key, a = 0u, id, b = 0u;
    List labels, records;
};
static_assert(sizeof(Bundle) == 0x40u && sizeof(Member) == 0x30u && sizeof(Group) == 0x20u &&
              sizeof(Label) == 0x18u && sizeof(Ui) == 0x30u);

List list(const void* data, std::size_t count)
{
    return {data, static_cast<uint16_t>(count), static_cast<uint16_t>(count)};
}

struct Stock {
    uint32_t tags[4]{1u, 2u, 3u, 4u};
    uint32_t extra[1]{0xE4DF46D5u};
    uint32_t group_hash[1]{0x10058D87u};
    uint32_t text[1]{stock};
    Label label{name_type, 0u, list(text, 1u)};
    Member members[3]{{0x100u}, {0x200u}, {0x300u}};
    Bundle bundles[3]{{0x10u, 0u, 0x10u, 0u, {}, {}, {}},
                      {stock, 0u, stock, 0u, list(tags, 2u), list(members, 3u), list(extra, 1u)},
                      {0xF0000000u, 0u, 0xF0000000u, 0u, {}, {}, {}}};
    Group groups[1]{{stock, 0u, stock, 0u, list(group_hash, 1u)}};
    Ui ui[1]{{stock, 0u, stock, 0u, list(&label, 1u), {}}};
    alignas(8) std::array<uint8_t, 0x100> db{};

    Stock()
    {
        at(0x18u) = list(bundles, 3u);
        at(0x90u) = list(groups, 1u);
        at(0xD8u) = list(ui, 1u);
    }
    List& at(std::size_t offset) { return *reinterpret_cast<List*>(db.data() + offset); }
    template <typename T>
    const T* find(std::size_t offset, uint32_t key)
    {
        const auto& l = at(offset);
        const auto* rows = static_cast<const T*>(l.data);
        const T* found = nullptr;
        for (uint16_t i = 0u; i < l.count; ++i) {
            CHECK(i == 0u || rows[i - 1u].key < rows[i].key); // the game searches it sorted
            found = rows[i].key == key ? rows + i : found;
        }
        return found;
    }
};

bool g_ready = true;
bool g_refuse = false;
alignas(16) std::array<uint8_t, 1u << 16> g_arena{};
std::size_t g_used = 0u;

// The checked allocator prologue swaps its two arguments.
void* allocate(uint64_t size, uint64_t align)
{
    CHECK(align == 16u && size <= g_arena.size() - g_used);
    if (g_refuse)
        return nullptr;
    auto* p = g_arena.data() + g_used;
    g_used += (size + 15u) & ~uint64_t{15u};
    std::memset(p, 0xCD, size);
    return p;
}

void put(uint8_t* base, uintptr_t rva, std::initializer_list<uint8_t> bytes)
{
    CHECK(::VirtualAlloc(base + rva, bytes.size(), MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr);
    std::memcpy(base + rva, bytes.begin(), bytes.size());
}

template <typename T>
void write(uint8_t* p, T value)
{
    std::memcpy(p, &value, sizeof(value));
}

void run()
{
    auto* base = static_cast<uint8_t*>(::VirtualAlloc(nullptr, image_size, MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(base != nullptr);
    if (!base)
        return;
    // Item lookup: nothing is an item.
    put(base, 0x00B1ED80u, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x89, 0xD6, 0x48, 0x89, 0xCF, 0xE8, 0x80, 0xFB,
                            0xE1, 0xFF, 0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3});
    put(base, 0x0093E910u, {0x31, 0xC0, 0xC3});
    put(base, 0x02EBAE30u, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x79, 0x60});
    put(base, 0x05416470u, {0x48, 0x83, 0x3A, 0x00, 0x74, 0x18, 0x48, 0x83, 0x7A, 0x08, 0x00, 0x49, 0x89, 0xD0,
                            0x74, 0x0E});
    put(base, 0x01791CF0u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC,
                            0x30});
    put(base, 0x02EDE700u, {0x48, 0x8B, 0x05, 0, 0, 0, 0, 0x48, 0x85, 0xC0, 0x74, 0x0B, 0x8B, 0x88, 0x9C, 0x00});
    put(base, 0x04D9C140u, {0x48, 0x89, 0xC8, 0x48, 0x89, 0xD1, 0x48, 0x89, 0xC2, 0xE9, 0, 0, 0, 0,
                            0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0});
    write(base + 0x04D9C140u + 16u, &allocate);
    // Text lookup, the three unlock questions and the purchase check: all say no.
    put(base, 0x0375D280u, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x45, 0x31, 0xC9, 0x31, 0xF6,
                            0x31, 0xC0, 0x48, 0x83, 0xC4, 0x40, 0x5B, 0x5F, 0x5E, 0xC3});
    constexpr uintptr_t unlocks[] = {0x044D2510u, 0x01500390u, 0x020F4290u};
    for (const auto rva : unlocks)
        put(base, rva, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x3D, 0, 0, 0, 0,
                        0x31, 0xC0, 0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3});
    put(base, 0x02EC3CA0u, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x98, 0, 0, 0,
                            0x31, 0xC0, 0x48, 0x81, 0xC4, 0x98, 0, 0, 0, 0x5B, 0x5F, 0x5E, 0x41, 0x5E, 0xC3});
    put(base, 0x0ABB75A0u, {0});
    write(base + 0x0ABB75A0u, base);
    put(base, 0x0ABB9AA8u, {0}); // not loaded yet

    NativeRegistry registry;
    CHECK(register_native_items(registry, reinterpret_cast<uintptr_t>(base), image_size,
                                []() noexcept { return g_ready; }, nullptr) == VISE_OK);
    const auto text = [&](uint32_t hash) {
        using Fn = const char* (*)(void*, uint32_t, uint8_t);
        const char* words = reinterpret_cast<Fn>(base + 0x0375D280u)(nullptr, hash, 0u);
        return std::string_view(words ? words : "");
    };
    const auto unlocked = [&](uint32_t hash) {
        using Unlock = bool (*)(uint32_t, uint32_t);
        using Acquire = bool (*)(uint32_t, uint8_t*, void*);
        uint8_t mask = 8u;
        int yes = reinterpret_cast<Acquire>(base + 0x02EC3CA0u)(hash, &mask, nullptr) ? 1 : 0;
        for (const auto rva : unlocks)
            yes += reinterpret_cast<Unlock>(base + rva)(hash, 0u) ? 1 : 0;
        return yes;
    };

    constexpr uint32_t doll = 0x40000001u;
    constexpr uint32_t other = 0xA0000002u;
    std::vector<NativeItemBundle> want{{other, stock, "Other", {}}, {doll, stock, "Doll", {{0x100u, 0x999u}, {0x300u, 0x50u}}}};
    g_ready = false;
    native_item_bundles_put(want);
    CHECK(want[0].result == 0 && want[1].result == 0 && !native_mod_item_known(doll));
    g_ready = true;
    native_item_bundles_put(want);
    CHECK(want[0].result == 0 && want[1].result == 0); // tables not loaded

    Stock game;
    write(base + 0x0ABB9AA8u, game.db.data());
    const auto before = game.db;
    g_refuse = true;
    native_item_bundles_put(want);
    CHECK(want[0].result == -4 && want[1].result == -4 && game.db == before);
    CHECK(!native_mod_item_known(doll) && unlocked(doll) == 0); // not in the tables: not ours to unlock
    g_refuse = false;
    native_item_bundles_put(want);
    CHECK(want[0].result == 1 && want[1].result == 1);
    CHECK(game.at(0x18u).count == 5u && game.at(0x90u).count == 3u && game.at(0xD8u).count == 3u);

    const auto check_doll = [&] {
        const auto* b = game.find<Bundle>(0x18u, doll);
        const auto* from = game.find<Bundle>(0x18u, stock);
        const auto* g = game.find<Group>(0x90u, doll);
        const auto* u = game.find<Ui>(0xD8u, doll);
        CHECK(b && from && g && u);
        if (!b || !from || !g || !u)
            return;
        CHECK(b->id == doll && g->id == doll && u->id == doll && from->id == stock);
        CHECK(b->tags.count == 2u && b->tags.data != from->tags.data &&
              std::memcmp(b->tags.data, from->tags.data, 16u) == 0);
        CHECK(b->groups.count == 1u && *static_cast<const uint32_t*>(b->groups.data) == 0xE4DF46D5u);
        CHECK(g->hashes.count == 1u && *static_cast<const uint32_t*>(g->hashes.data) == 0x10058D87u);
        const auto* m = static_cast<const Member*>(b->members.data);
        CHECK(b->members.count == 3u && b->members.cap == 3u);
        CHECK(m[0].item == 0x50u && m[1].item == 0x200u && m[2].item == 0x999u && m[2].amount == 1u);
        CHECK(game.members[0].item == 0x100u); // the stock palette stays
        const auto* label = static_cast<const Label*>(u->labels.data);
        CHECK(u->labels.count == 1u && label->type == name_type && label->texts.count == 1u);
        CHECK(text(*static_cast<const uint32_t*>(label->texts.data)) == "Doll");
    };
    check_doll();
    CHECK(text(doll) == "Doll" && text(other) == "Other" && text(stock).empty());
    CHECK(unlocked(doll) == 4 && unlocked(other) == 4 && unlocked(stock) == 0);
    CHECK(native_mod_item_known(doll) && !native_mod_item_known(stock));

    // Again: nothing is copied. Other items: the bundle is built again.
    const auto used = g_used;
    native_item_bundles_put(want);
    CHECK(want[0].result == 1 && want[1].result == 1 && g_used == used);
    // A new name goes in without a rebuild, and to the menu titles too.
    static std::string titled;
    set_native_text_publish([](uint32_t hash, const char* words) noexcept {
        if (hash == doll)
            titled = words;
        return true;
    });
    want[1].label = "Dolly";
    native_item_bundles_put(want);
    CHECK(want[1].result == 1 && text(doll) == "Dolly" && titled == "Dolly");
    set_native_text_publish(nullptr);
    want[1].label = "Doll";
    native_item_bundles_put(want);
    CHECK(text(doll) == "Doll" && titled == "Dolly");
    want[1].swaps = {{0x200u, 0x777u}};
    want[1].rebuild = true;
    native_item_bundles_put(want);
    CHECK(want[1].result == 1 && game.at(0x18u).count == 5u);
    if (const auto* b = game.find<Bundle>(0x18u, doll)) {
        const auto* m = static_cast<const Member*>(b->members.data);
        CHECK(m[0].item == 0x100u && m[1].item == 0x300u && m[2].item == 0x777u);
    }

    // Refused: an item the stock palette has not, no name, the stock palette itself.
    std::vector<NativeItemBundle> bad{{5u, stock, "A", {{0x101u, 1u}}}, {6u, stock, "", {}}, {stock, stock, "A", {}}};
    native_item_bundles_put(bad);
    CHECK(bad[0].result == -4 && bad[1].result == -1 && bad[2].result == -3 && game.at(0x18u).count == 5u);
    CHECK(!native_mod_item_known(5u) && !native_mod_item_known(6u));
    game.members[1].rest[4] = 1u; // a member with a list of its own
    std::vector<NativeItemBundle> lists{{7u, stock, "A", {}}};
    native_item_bundles_put(lists);
    CHECK(lists[0].result == -4);
    game.members[1].rest[4] = 0u;

    // One name twice, and a hash the game has: neither touches a table.
    std::vector<NativeItemBundle> twice{{8u, stock, "A", {}}, {8u, stock, "B", {}}, {0x10u, stock, "C", {}}};
    native_item_bundles_put(twice);
    CHECK(twice[0].result == 1 && twice[1].result == -1 && twice[2].result == -3);
    CHECK(game.at(0x18u).count == 6u && game.find<Bundle>(0x18u, 8u) && unlocked(0x10u) == 0);
    CHECK(text(8u) == "A" && text(0x10u).empty()); // the game's keeps its words
    put(base, 0x0093E910u, {0xB8, 1, 0, 0, 0, 0xC3}); // now every hash is an item of the game
    std::vector<NativeItemBundle> item{{9u, stock, "A", {}}, {doll, stock, "Doll", want[1].swaps}};
    native_item_bundles_put(item);
    CHECK(item[0].result == -3 && text(9u).empty() && !native_mod_item_known(9u));
    CHECK(item[1].result == -3 && unlocked(doll) == 0); // also one that was ours
    put(base, 0x0093E910u, {0x31, 0xC0, 0xC3});
    native_item_bundles_put(item);
    CHECK(item[1].result == 1 && unlocked(doll) == 4);

    // A rebuild that fails leaves the old one, and leaves it ours.
    item.erase(item.begin());
    item[0].rebuild = true;
    g_refuse = true;
    native_item_bundles_put(item);
    CHECK(item[0].result == -4 && item[0].live && unlocked(doll) == 4);
    g_refuse = false;

    // A shop list that could not be made longer is a failure, not "nothing to do".
    struct SetEntry {
        uint32_t item;
        uint32_t rest[5]{};
    } entries[1]{{stock}};
    struct SetRecord {
        uint64_t key[3]{};
        List entries;
    } record{{}, list(entries, 1u)};
    static_assert(sizeof(SetEntry) == 0x18u && sizeof(SetRecord) == 0x28u);
    struct SetDb {
        uint64_t head[2]{};
        List records;
    } sets{{}, list(&record, 1u)};
    put(base, 0x0ABB8E50u, {0});
    const auto add_like = [&] {
        NativeCallContext ctx{};
        CHECK(ctx.push_u64(doll) && ctx.push_u64(stock));
        CHECK(registry.invoke(0x564953455341444Cull, ctx) == VISE_OK);
        return ctx.return_i32();
    };
    CHECK(add_like() == -1);
    write(base + 0x0ABB8E50u, &sets);
    g_refuse = true;
    CHECK(add_like() == -3 && record.entries.count == 1u);
    g_refuse = false;
    CHECK(add_like() == 1 && record.entries.count == 2u);
    CHECK(add_like() == 0); // already there

    // Which lists have an item, and whether the game loaded them again.
    struct Node {
        uint32_t key, pad[5]{};
        List children, entries;
        uint64_t rest = 0u;
    } node{0x77u, {}, {}, list(entries, 1u)};
    static_assert(offsetof(Node, children) == 0x18u && offsetof(Node, entries) == 0x28u);
    Node* nodes[1]{&node};
    struct RootedRecord {
        uint64_t key = 0u;
        List nodes, entries;
    } rooted{0u, list(nodes, 1u), {}};
    static_assert(sizeof(RootedRecord) == 0x28u);
    const auto id = native_item_sets_id();
    CHECK(id != 0u && native_item_sets_id() == id);
    sets.records = list(&rooted, 1u);
    CHECK(native_item_sets_id() != 0u && native_item_sets_id() != id);
    CHECK(native_item_set_lists(0x77u, stock) == 1 && native_item_set_lists(0x77u, doll) == 0 &&
          native_item_set_lists(0x78u, stock) == 0);
    write(base + 0x0ABB8E50u, uint64_t{0});
    CHECK(native_item_sets_id() == 0u && native_item_set_lists(0x77u, stock) == -1);

    // The tables are gone: nothing of ours to unlock until they are back.
    write(base + 0x0ABB9AA8u, uint64_t{0});
    want[1].rebuild = false;
    native_item_bundles_put(want);
    CHECK(want[1].result == 0 && unlocked(doll) == 0 && !native_mod_item_known(doll));
    write(base + 0x0ABB9AA8u, game.db.data());
    native_item_bundles_put(want);
    CHECK(unlocked(doll) == 4);
    write(base + 0x0ABB9AA8u, uint64_t{0});
    std::vector<NativeItemBundle> unnamed{{doll, stock, "", {}}}; // refused, and gone all the same
    native_item_bundles_put(unnamed);
    CHECK(unnamed[0].result == -1 && unlocked(doll) == 0);

    // The game loads its tables again.
    Stock again;
    write(base + 0x0ABB9AA8u, again.db.data());
    g_refuse = true; // it cannot be put back: still nothing to unlock
    native_item_bundles_put(want);
    CHECK(want[1].result == -4 && !want[1].live && unlocked(doll) == 0);
    g_refuse = false;
    native_item_bundles_put(want);
    CHECK(want[0].result == 1 && want[1].result == 1 && again.at(0x18u).count == 5u && unlocked(doll) == 4);
    again.at(0x18u) = list(again.bundles, 3u); // loaded again, and now it fails at once
    g_refuse = true;
    native_item_bundles_put(want);
    CHECK(want[1].result == -4 && unlocked(doll) == 0 && !native_mod_item_known(doll));
    g_refuse = false;
    native_item_bundles_put(want);
    CHECK(want[1].result == 1 && unlocked(doll) == 4);
    again.at(0x90u) = list(again.groups, 1u); // only the groups are loaded again
    native_item_bundles_put(want);
    CHECK(want[1].result == 1 && again.find<Group>(0x90u, doll) && again.at(0x18u).count == 5u);

    shutdown_native_items();
    restore_native_clothing_arrays();
    CHECK(again.at(0x18u).data == again.bundles && again.at(0x18u).count == 3u);
    CHECK(again.at(0x90u).data == again.groups && again.at(0xD8u).data == again.ui);
    CHECK(unlocked(doll) == 0);
}

} // namespace

int main()
{
    run();
    if (g_failures == 0)
        std::puts("native item bundle tests passed");
    return g_failures == 0 ? 0 : 1;
}
#else
int main()
{
    std::puts("native item bundle tests skipped (MSVC x64 only)");
    return 0;
}
#endif
