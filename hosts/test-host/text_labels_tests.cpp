// VISE::_SET_TEXT_LABEL and VISE::_CLEAR_TEXT_LABEL driven with a fake text
// table laid out like the game's (16-byte entries: vtable, words): swapping
// and restoring words, the lock always given back, putting words back after
// the game reloads its tables, never writing to a table the game dropped,
// bounded storage, argument checks, and turning off after a fault.

#include <vise/text_labels.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace vise::core;
using namespace std::chrono_literals;

#define CHECK(...)                                                                \
    do {                                                                          \
        if (!(__VA_ARGS__)) {                                                     \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
            return false;                                                         \
        }                                                                         \
    } while (false)

constexpr uint32_t taunt = 0x395900D7u;
constexpr uint32_t greet = 0x914B67CFu;
constexpr uint32_t odd_type = 0x11111111u;

// Stand-ins for the two entry types' "get words" methods: distinct data, as
// identical empty functions may be folded into one address by the linker.
const int fake_get_words = 1;
const int other_get_words = 2;

const void* const plain_vtable[2] = {nullptr, &fake_get_words};
const void* const other_vtable[2] = {nullptr, &other_get_words};

// One loaded table: its entries and the game's own words for them. Kept alive
// after a reload, as freed game memory would still be there for a while.
struct Table {
    std::deque<std::string> strings;
    std::vector<TextEntry> entries;
    std::map<uint32_t, std::size_t> index;
};

struct Fake {
    std::deque<Table> tables; // back() is the loaded one
    std::vector<std::string> calls;
    int lock_depth = 0;
    uint8_t lock_object = 0;
    bool thread_ok = true;
    bool fault_in_find = false;
    uint64_t last_selector = 0;
    std::vector<std::string> faults;
};

Fake g_fake;
std::vector<std::string> g_logs;
std::vector<bool> g_log_warns;

void load_table(bool with_greet = true)
{
    Table& table = g_fake.tables.emplace_back();
    table.entries.reserve(3);
    const auto add = [&](uint32_t label, const char* words, const void* const* vtable) {
        table.strings.emplace_back(words);
        table.index[label] = table.entries.size();
        table.entries.push_back(TextEntry{vtable, table.strings.back().c_str()});
    };
    add(taunt, "Taunt", plain_vtable);
    if (with_greet)
        add(greet, "Greet", plain_vtable);
    add(odd_type, "Odd", other_vtable);
}

TextEntry* entry_in(Table& table, uint32_t label)
{
    const auto it = table.index.find(label);
    return it == table.index.end() ? nullptr : &table.entries[it->second];
}

std::string words_of(uint32_t label)
{
    const TextEntry* entry = entry_in(g_fake.tables.back(), label);
    return entry ? std::string(entry->words) : std::string("<none>");
}

void fake_lock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "lock" : "lock?");
    ++g_fake.lock_depth;
}

void fake_unlock(void* lock)
{
    g_fake.calls.push_back(lock == &g_fake.lock_object ? "unlock" : "unlock?");
    --g_fake.lock_depth;
}

TextEntry* fake_find_entry(uint64_t* selector, uint32_t label, bool is_hash, void* unused)
{
    g_fake.calls.push_back(is_hash && !unused ? "find" : "find?");
    g_fake.last_selector = *selector;
    if (g_fake.fault_in_find) {
#if defined(_WIN32) && defined(_MSC_VER)
        // Only test_fault_unlocks_and_disables sets this, under the same guard.
        volatile int* null_ptr = nullptr;
        *null_ptr = 1;
#endif
    }
    return entry_in(g_fake.tables.back(), label);
}

bool fake_thread_ready() noexcept
{
    return g_fake.thread_ok;
}

void fake_on_fault(const char* step, const void*, const FaultReport&) noexcept
{
    g_fake.faults.emplace_back(step);
}

void fake_log(bool warn, const char* line)
{
    g_log_warns.push_back(warn);
    g_logs.emplace_back(line ? line : "");
}

void reset_fake()
{
    g_fake = Fake{};
    g_logs.clear();
    g_log_warns.clear();
    load_table();
}

void make_native(TextLabelsNative& native)
{
    native.game.text_lock = &g_fake.lock_object;
    native.game.lock = fake_lock;
    native.game.unlock = fake_unlock;
    native.game.find_entry = fake_find_entry;
    native.game.get_words = &fake_get_words;
    native.thread_ready = fake_thread_ready;
    native.on_fault = fake_on_fault;
    native.log = fake_log;
}

// The status, and the bool the native returned (-1: none).
struct Result {
    vise_status_t status = VISE_OK;
    int value = -1;
};

Result set_label(TextLabelsNative& native, uint32_t label, const char* words)
{
    NativeCallContext ctx;
    ctx.push_u64(label);
    ctx.push_ptr(words);
    Result result{text_label_set_native(&native, ctx)};
    if (ctx.return_count > 0u)
        result.value = static_cast<int>(ctx.returns[0]);
    return result;
}

Result clear_label(TextLabelsNative& native, uint32_t label)
{
    NativeCallContext ctx;
    ctx.push_u64(label);
    Result result{text_label_clear_native(&native, ctx)};
    if (ctx.return_count > 0u)
        result.value = static_cast<int>(ctx.returns[0]);
    return result;
}

bool shown(const Result& result);

// The length the get native returned (-1: none) and the words it wrote.
struct GetResult {
    vise_status_t status = VISE_OK;
    int length = -1;
    std::string words{};
};

GetResult get_label(TextLabelsNative& native, uint32_t label, int32_t size)
{
    char out[300] = {'x'};
    NativeCallContext ctx;
    ctx.push_u64(label);
    ctx.push_ptr(out);
    ctx.push_i32(size);
    GetResult result{text_label_get_native(&native, ctx)};
    if (ctx.return_count > 0u) {
        result.length = static_cast<int>(ctx.returns[0]);
        result.words = out;
    }
    return result;
}

bool test_get_reads_game_words()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    GetResult got = get_label(native, taunt, 64);
    CHECK(got.status == VISE_OK && got.length == 5 && got.words == "Taunt");
    CHECK(shown(set_label(native, taunt, "Hello")));
    got = get_label(native, taunt, 64);
    CHECK(got.length == 5 && got.words == "Taunt");
    CHECK(words_of(taunt) == "Hello");
    got = get_label(native, taunt, 5);
    CHECK(got.status == VISE_OK && got.length == 0 && got.words.empty());
    got = get_label(native, 0xDEADBEEFu, 64);
    CHECK(got.status == VISE_OK && got.length == 0);
    got = get_label(native, taunt, 0);
    CHECK(got.status == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.lock_depth == 0);
    CHECK(g_fake.faults.empty());
    return true;
}

bool shown(const Result& result)
{
    return result.status == VISE_OK && result.value == 1;
}

bool refused(const Result& result)
{
    return result.status == VISE_OK && result.value == 0;
}

int count_calls(const char* name)
{
    int n = 0;
    for (const auto& call : g_fake.calls)
        n += call == name ? 1 : 0;
    return n;
}

bool test_set_swaps_words()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(shown(set_label(native, taunt, "Hello")));
    CHECK(words_of(taunt) == "Hello");
    CHECK(words_of(greet) == "Greet");
    const std::vector<std::string> expected = {"lock", "find", "unlock"};
    CHECK(g_fake.calls == expected);
    CHECK(g_fake.lock_depth == 0);
    CHECK(g_fake.last_selector == text_label_any_table);
    CHECK(g_fake.faults.empty());
    return true;
}

bool test_set_again_replaces()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(shown(set_label(native, taunt, "Hello")));
    CHECK(shown(set_label(native, taunt, "Hi")));
    CHECK(words_of(taunt) == "Hi");
    CHECK(shown(clear_label(native, taunt)));
    CHECK(words_of(taunt) == "Taunt");
    CHECK(g_fake.lock_depth == 0);
    return true;
}

bool test_clear_restores()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const char* const game_words = entry_in(g_fake.tables.back(), taunt)->words;
    CHECK(shown(set_label(native, taunt, "Hello")));
    CHECK(shown(clear_label(native, taunt)));
    CHECK(entry_in(g_fake.tables.back(), taunt)->words == game_words);

    // Nothing left to clear: no game call at all.
    g_fake.calls.clear();
    CHECK(refused(clear_label(native, taunt)));
    CHECK(refused(clear_label(native, greet)));
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_clear_leaves_changed_words()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(shown(set_label(native, taunt, "Hello")));
    static const char other[] = "Other";
    entry_in(g_fake.tables.back(), taunt)->words = other;
    CHECK(shown(clear_label(native, taunt)));
    CHECK(entry_in(g_fake.tables.back(), taunt)->words == other);
    CHECK(refused(clear_label(native, taunt)));
    return true;
}

bool test_unknown_label_refused()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(refused(set_label(native, 0xDEADBEEFu, "Hello")));
    CHECK(words_of(taunt) == "Taunt");
    CHECK(words_of(greet) == "Greet");
    CHECK(g_fake.lock_depth == 0);
    CHECK(refused(clear_label(native, 0xDEADBEEFu)));
    return true;
}

bool test_other_entry_type_refused()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(refused(set_label(native, odd_type, "Hello")));
    CHECK(words_of(odd_type) == "Odd");
    CHECK(refused(clear_label(native, odd_type)));
    return true;
}

bool test_bad_words_refused()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto bad = [&](const char* words) {
        g_fake.calls.clear();
        return set_label(native, taunt, words).status == VISE_ERR_INVALID_ARG &&
               g_fake.calls.empty() && words_of(taunt) == "Taunt";
    };
    CHECK(bad(""));
    CHECK(bad(nullptr));
    CHECK(bad("bell\x07"));
    CHECK(bad("del\x7F"));
    CHECK(bad("line\nbreak"));
    const std::string too_long(text_label_max + 1u, 'a');
    CHECK(bad(too_long.c_str()));
    // No NUL anywhere in the first text_label_max + 1 bytes.
    std::vector<char> unterminated(text_label_max + 1u, 'a');
    unterminated.push_back('\0');
    CHECK(bad(unterminated.data()));

    const std::string longest(text_label_max, 'a');
    CHECK(shown(set_label(native, taunt, longest.c_str())));
    CHECK(words_of(taunt) == longest);
    CHECK(shown(set_label(native, taunt, "CAF\xC3\x89")));
    CHECK(words_of(taunt) == "CAF\xC3\x89");
    return true;
}

bool test_repeated_set_reuses_words()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(shown(set_label(native, taunt, "Hello")));
    const std::size_t after_first = native.words.used();
    CHECK(after_first == 6u);
    for (int i = 0; i < 10000; ++i)
        CHECK(shown(set_label(native, taunt, "Hello")));
    CHECK(native.words.used() == after_first);
    for (int i = 0; i < 10000; ++i) {
        CHECK(shown(set_label(native, taunt, (i % 2) ? "Hi" : "Hello")));
        CHECK(shown(set_label(native, greet, "Hello")));
    }
    CHECK(native.words.used() == 6u + 3u);
    CHECK(shown(clear_label(native, taunt)));
    CHECK(words_of(taunt) == "Taunt");
    return true;
}

bool check_store_cap(TextLabelsNative& native, std::size_t capacity)
{
    reset_fake();
    make_native(native);
    CHECK(native.words.capacity() == capacity);
    std::string words(text_label_max, 'a');
    const auto set_words = [&](std::size_t i) {
        std::snprintf(words.data(), words.size(), "%05zu", i);
        words[5] = 'a';
        return set_label(native, taunt, words.c_str());
    };
    const std::size_t count = capacity / (text_label_max + 1u);
    for (std::size_t i = 0; i < count; ++i)
        CHECK(shown(set_words(i)));
    CHECK(native.words.used() == capacity);
    const auto previous = words_of(taunt);
    CHECK(refused(set_words(count)));
    CHECK(native.words.used() == capacity && words_of(taunt) == previous);

    // Deduplication works at capacity, even after clearing an override.
    CHECK(shown(clear_label(native, taunt)));
    CHECK(words_of(taunt) == "Taunt");
    CHECK(shown(set_words(0u)));
    CHECK(native.words.used() == capacity);
    return true;
}

bool check_override_slots(TextLabelsNative& native, uint32_t limit)
{
    reset_fake();
    Table& table = g_fake.tables.back();
    table.entries.reserve(limit + 1u);
    for (uint32_t i = 0; i <= limit; ++i) {
        table.strings.emplace_back("w");
        table.index[0x1000u + i] = table.entries.size();
        table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    }
    make_native(native);
    CHECK(native.overrides().size() == limit);
    for (uint32_t i = 0; i < limit; ++i)
        CHECK(shown(set_label(native, 0x1000u + i, "x")));
    CHECK(refused(set_label(native, 0x1000u + limit, "x")));
    CHECK(std::strcmp(entry_in(table, 0x1000u + limit)->words, "w") == 0);
    CHECK(shown(set_label(native, 0x1000u, "y")));
    CHECK(shown(clear_label(native, 0x1000u)));
    CHECK(shown(set_label(native, 0x1000u + limit, "x")));
    return true;
}

bool test_default_limits()
{
    const auto parsed = parse_core_config("");
    CHECK(parsed.ok && parsed.error.empty());
    CHECK(parsed.config.text_label_max_overrides == 1024u);
    CHECK(parsed.config.text_label_store_kib == 256u);
    TextLabelsNative slots;
    TextLabelsNative store;
    static_assert(text_label_max_overrides == 1024u && text_label_store_cap == 256u * 1024u);
    return check_override_slots(slots, text_label_max_overrides) &&
           check_store_cap(store, text_label_store_cap);
}

bool test_configured_limits()
{
    const auto parsed = parse_core_config(
        "[vise]\ntext_label_max_overrides = 2\ntext_label_store_kib = 65\n"
        "[luau]\ntext_label_max_overrides = 19\ntext_label_store_kib = 99\n");
    CHECK(parsed.ok && parsed.error.empty());
    CHECK(parsed.config.text_label_max_overrides == 2u);
    CHECK(parsed.config.text_label_store_kib == 65u);
    TextLabelsNative slots{parsed.config.text_label_max_overrides, parsed.config.text_label_store_kib};
    TextLabelsNative store{parsed.config.text_label_max_overrides, parsed.config.text_label_store_kib};
    const auto raised = parse_core_config(
        "[vise]\ntext_label_max_overrides = 2048\ntext_label_store_kib = 1536\n");
    CHECK(raised.ok && raised.error.empty());
    CHECK(raised.config.text_label_max_overrides == 2048u);
    CHECK(raised.config.text_label_store_kib == 1536u);
    TextLabelsNative expanded{
        raised.config.text_label_max_overrides, raised.config.text_label_store_kib};
    CHECK(expanded.overrides().size() == 2048u && expanded.words.capacity() == 1536u * 1024u);
    return check_override_slots(slots, 2u) && check_store_cap(store, 65u * 1024u);
}

bool test_clamped_limits()
{
    const auto low = parse_core_config(
        "[vise]\ntext_label_max_overrides = 0\ntext_label_store_kib = 1\n");
    CHECK(low.ok && low.error.empty());
    CHECK(low.config.text_label_max_overrides == 1u && low.config.text_label_store_kib == 64u);
    const auto high = parse_core_config(
        "[vise]\ntext_label_max_overrides = 999999999999999999999\ntext_label_store_kib = 2049\n");
    CHECK(high.ok && high.error.empty());
    CHECK(high.config.text_label_max_overrides == 4096u && high.config.text_label_store_kib == 2048u);
    const auto invalid = parse_core_config(
        "[vise]\ntext_label_max_overrides = -1\ntext_label_store_kib = 1024KiB\n");
    CHECK(!invalid.ok);
    CHECK(invalid.error.find("text_label_max_overrides") != std::string::npos);
    CHECK(invalid.error.find("text_label_store_kib") != std::string::npos);
    CHECK(invalid.config.text_label_max_overrides == 1024u && invalid.config.text_label_store_kib == 256u);
    TextLabelsNative slots{high.config.text_label_max_overrides, high.config.text_label_store_kib};
    TextLabelsNative store{low.config.text_label_max_overrides, low.config.text_label_store_kib};
    CHECK(slots.words.capacity() == 2048u * 1024u && store.overrides().size() == 1u);
    return check_override_slots(slots, 4096u) && check_store_cap(store, 64u * 1024u);
}

bool test_keep_waits_a_second()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto t0 = std::chrono::steady_clock::time_point{} + 100s;

    // No overrides: no game call.
    keep_text_labels(native, t0);
    CHECK(g_fake.calls.empty());

    CHECK(shown(set_label(native, taunt, "Hello")));
    g_fake.calls.clear();
    keep_text_labels(native, t0 + 1ms);
    CHECK(count_calls("find") == 1);
    g_fake.calls.clear();
    keep_text_labels(native, t0 + 500ms);
    CHECK(g_fake.calls.empty());
    keep_text_labels(native, t0 + 1001ms);
    CHECK(count_calls("find") == 1);
    CHECK(g_fake.lock_depth == 0);
    CHECK(words_of(taunt) == "Hello");

    // Not on the game's thread: nothing, and it tries again next time.
    g_fake.calls.clear();
    g_fake.thread_ok = false;
    keep_text_labels(native, t0 + 3s);
    CHECK(g_fake.calls.empty());
    g_fake.thread_ok = true;
    keep_text_labels(native, t0 + 3s + 1ms);
    CHECK(count_calls("find") == 1);
    return true;
}

bool test_keep_reapplies_after_reload()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto t0 = std::chrono::steady_clock::time_point{} + 100s;
    CHECK(shown(set_label(native, taunt, "Hello")));
    keep_text_labels(native, t0);
    load_table(); // the game reloads: new entries, its own words again
    CHECK(words_of(taunt) == "Taunt");
    const char* const new_game_words = entry_in(g_fake.tables.back(), taunt)->words;
    keep_text_labels(native, t0 + 1100ms);
    CHECK(words_of(taunt) == "Hello");
    CHECK(g_fake.lock_depth == 0);
    CHECK(shown(clear_label(native, taunt)));
    CHECK(entry_in(g_fake.tables.back(), taunt)->words == new_game_words);
    return true;
}

bool test_keep_drops_gone_label()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto t0 = std::chrono::steady_clock::time_point{} + 100s;
    CHECK(shown(set_label(native, greet, "Hello")));
    keep_text_labels(native, t0);
    load_table(false); // reloaded without the label
    keep_text_labels(native, t0 + 1100ms);
    CHECK(words_of(greet) == "<none>");
    CHECK(refused(clear_label(native, greet)));
    // Dropped: the next keep makes no game call.
    g_fake.calls.clear();
    keep_text_labels(native, t0 + 2200ms);
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_keep_never_writes_old_table()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto t0 = std::chrono::steady_clock::time_point{} + 100s;
    CHECK(shown(set_label(native, taunt, "Hello")));
    keep_text_labels(native, t0);
    Table& old_table = g_fake.tables.back();
    const std::vector<TextEntry> old_entries = old_table.entries;
    load_table();
    keep_text_labels(native, t0 + 1100ms);
    CHECK(shown(set_label(native, taunt, "Hi")));
    CHECK(shown(clear_label(native, taunt)));
    CHECK(old_table.entries.size() == old_entries.size());
    for (std::size_t i = 0; i < old_entries.size(); ++i) {
        CHECK(old_table.entries[i].vtable == old_entries[i].vtable);
        CHECK(old_table.entries[i].words == old_entries[i].words);
    }
    CHECK(words_of(taunt) == "Taunt");
    return true;
}

bool test_not_ready()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    g_fake.thread_ok = false;
    CHECK(set_label(native, taunt, "Hello").status == VISE_ERR_UNAVAILABLE);
    CHECK(clear_label(native, taunt).status == VISE_ERR_UNAVAILABLE);
    CHECK(g_fake.calls.empty());
    CHECK(words_of(taunt) == "Taunt");
    CHECK(!native.disabled.load());
    return true;
}

bool test_not_set_up()
{
    reset_fake();
    TextLabelsNative native; // no game functions
    native.thread_ready = fake_thread_ready;
    CHECK(set_label(native, taunt, "Hello").status == VISE_ERR_INTERNAL);
    CHECK(clear_label(native, taunt).status == VISE_ERR_INTERNAL);
    NativeCallContext ctx;
    ctx.push_u64(taunt);
    CHECK(text_label_clear_native(nullptr, ctx) == VISE_ERR_INTERNAL);
    keep_text_labels(native, std::chrono::steady_clock::time_point{} + 100s);
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_fault_unlocks_and_disables()
{
#if defined(_WIN32) && defined(_MSC_VER)
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    g_fake.fault_in_find = true;
    CHECK(set_label(native, taunt, "Hello").status == VISE_ERR_INTERNAL);
    CHECK(g_fake.calls.back() == "unlock");
    CHECK(g_fake.lock_depth == 0);
    CHECK(g_fake.faults == std::vector<std::string>{"find_entry"});
    CHECK(native.disabled.load());

    g_fake.calls.clear();
    g_fake.fault_in_find = false;
    CHECK(set_label(native, taunt, "Hello").status == VISE_ERR_UNAVAILABLE);
    CHECK(clear_label(native, taunt).status == VISE_ERR_UNAVAILABLE);
    keep_text_labels(native, std::chrono::steady_clock::time_point{} + 100s);
    CHECK(g_fake.calls.empty());
    CHECK(g_fake.faults.size() == 1u);
#endif
    return true;
}

bool test_arg_counts()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    NativeCallContext set_one;
    set_one.push_u64(taunt);
    CHECK(text_label_set_native(&native, set_one) == VISE_ERR_INVALID_ARG);
    NativeCallContext set_three;
    set_three.push_u64(taunt);
    set_three.push_ptr("Hello");
    set_three.push_u64(1u);
    CHECK(text_label_set_native(&native, set_three) == VISE_ERR_INVALID_ARG);
    NativeCallContext clear_none;
    CHECK(text_label_clear_native(&native, clear_none) == VISE_ERR_INVALID_ARG);
    NativeCallContext clear_two;
    clear_two.push_u64(taunt);
    clear_two.push_u64(greet);
    CHECK(text_label_clear_native(&native, clear_two) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_resolve_and_located()
{
    TextLabelsHook hook{};
    hook.text_lock = 0x100;
    hook.lock = 0x200;
    hook.unlock = 0x300;
    hook.find_entry = 0x400;
    hook.get_words = 0x500;

    TextLabelsGame game{};
    CHECK(resolve_text_labels(hook, 0x140000000ull, 0x1000u, game));
    CHECK(game.text_lock == reinterpret_cast<void*>(uintptr_t{0x140000100ull}));
    CHECK(reinterpret_cast<uintptr_t>(game.lock) == uintptr_t{0x140000200ull});
    CHECK(reinterpret_cast<uintptr_t>(game.unlock) == uintptr_t{0x140000300ull});
    CHECK(reinterpret_cast<uintptr_t>(game.find_entry) == uintptr_t{0x140000400ull});
    CHECK(reinterpret_cast<uintptr_t>(game.get_words) == uintptr_t{0x140000500ull});

    TextLabelsGame untouched{};
    CHECK(!resolve_text_labels(hook, 0x140000000ull, 0x500u, untouched)); // get_words outside
    CHECK(untouched.get_words == nullptr);
    hook.lock = 0u;
    CHECK(!resolve_text_labels(hook, 0x140000000ull, 0x1000u, untouched));
    CHECK(untouched.lock == nullptr);
    hook.lock = 0x200u;
    CHECK(!resolve_text_labels(hook, 0ull, 0x1000u, untouched));
    CHECK(!resolve_text_labels(hook, 0x140000000ull, 0u, untouched));
    CHECK(!resolve_text_labels(hook, ~uint64_t{0u} - 0x100u, 0x1000u, untouched));

    LocatorResult located{};
    located.ok = true;
    for (const char* name : {"text_lock", "lock", "unlock", "find_entry", "get_words"})
        located.found.push_back({name, 0x10u + static_cast<uint32_t>(std::strlen(name))});
    TextLabelsHook filled{};
    CHECK(text_labels_from_located(located, filled));
    CHECK(filled.text_lock == 0x10u + 9u);
    CHECK(filled.find_entry == 0x10u + 10u);
    CHECK(filled.get_words == 0x10u + 9u);

    LocatorResult partial = located;
    partial.found.pop_back();
    CHECK(!text_labels_from_located(partial, filled));
    LocatorResult failed = located;
    failed.ok = false;
    CHECK(!text_labels_from_located(failed, filled));

    // Partial recovery fills all 5 fields from an incomplete locator result
    // once text_lock, lock, unlock, and get_words have been located.
    LocatorResult without_find{};
    without_find.ok = false;
    for (const char* name : {"text_lock", "lock", "unlock", "get_words"})
        without_find.found.push_back({name, 0x20u + static_cast<uint32_t>(std::strlen(name))});
    TextLabelsHook recovered{};
    CHECK(!text_labels_from_partial_located(without_find, 0u, recovered));
    CHECK(text_labels_from_partial_located(without_find, 0x037580D0u, recovered));
    CHECK(recovered.text_lock == 0x20u + 9u);
    CHECK(recovered.lock == 0x20u + 4u);
    CHECK(recovered.unlock == 0x20u + 6u);
    CHECK(recovered.get_words == 0x20u + 9u);
    CHECK(recovered.find_entry == 0x037580D0u);
    without_find.found.pop_back();
    CHECK(!text_labels_from_partial_located(without_find, 0x037580D0u, recovered));
    return true;
}

bool test_words_rejects_embedded_nul()
{
    TextLabelWords words;
    const std::string_view with_nul("ab\0cd", 5u);
    CHECK(words.keep(with_nul) == nullptr);
    CHECK(words.used() == 0u);
    CHECK(words.keep("") == nullptr);
    CHECK(words.used() == 0u);
    const char* const ok = words.keep("ab");
    CHECK(ok != nullptr);
    CHECK(std::strcmp(ok, "ab") == 0);
    CHECK(words.used() == 3u);
    return true;
}

bool test_unknown_and_odd_labels_preserve_word_store()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(shown(set_label(native, taunt, "Kept")));
    const std::size_t used_before = native.words.used();

    // Unknown label and non-plain entry type must not leak bytes in the 64 KiB word store.
    CHECK(refused(set_label(native, 0xDEADBEEFu, "UniqueUnknown1")));
    CHECK(native.words.used() == used_before);
    CHECK(refused(set_label(native, odd_type, "UniqueOddType2")));
    CHECK(native.words.used() == used_before);

    // Reusing an already-kept word on an unknown label must leave it intact.
    CHECK(refused(set_label(native, 0xDEADBEEFu, "Kept")));
    CHECK(native.words.used() == used_before);
    CHECK(words_of(taunt) == "Kept");
    return true;
}

bool test_wide_hash_refused()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const uint64_t wide = (uint64_t{1u} << 32) | taunt;

    NativeCallContext set_ctx;
    set_ctx.push_u64(wide);
    set_ctx.push_ptr("Hello");
    CHECK(text_label_set_native(&native, set_ctx) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.calls.empty());
    CHECK(words_of(taunt) == "Taunt");

    NativeCallContext clear_ctx;
    clear_ctx.push_u64(wide);
    CHECK(text_label_clear_native(&native, clear_ctx) == VISE_ERR_INVALID_ARG);
    CHECK(g_fake.calls.empty());
    return true;
}

bool test_invalid_utf8_refused()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    const auto bad = [&](const char* words) {
        g_fake.calls.clear();
        return set_label(native, taunt, words).status == VISE_ERR_INVALID_ARG &&
               g_fake.calls.empty() && words_of(taunt) == "Taunt";
    };
    CHECK(bad("\x80"));              // lone continuation
    CHECK(bad("\xC0\xAF"));          // overlong '/'
    CHECK(bad("\xC3"));              // truncated 2-byte
    CHECK(bad("\xC2\x85"));          // C1 control U+0085
    CHECK(bad("\xE0\x80\xAF"));      // overlong 3-byte
    CHECK(bad("\xED\xA0\x80"));      // UTF-16 surrogate U+D800
    CHECK(bad("\xF0\x80\x80\xAF"));  // overlong 4-byte
    CHECK(bad("\xF4\x90\x80\x80"));  // > U+10FFFF
    CHECK(bad("\xFF"));              // invalid lead byte

    // Valid 2-, 3-, and 4-byte UTF-8 are accepted.
    CHECK(shown(set_label(native, taunt, "CAF\xC3\x89 \xE2\x9C\x93 \xF0\x9F\x9A\x97")));
    CHECK(words_of(taunt) == "CAF\xC3\x89 \xE2\x9C\x93 \xF0\x9F\x9A\x97");
    return true;
}

bool test_full_override_slots_preserve_word_store()
{
    reset_fake();
    Table& table = g_fake.tables.back();
    table.entries.reserve(text_label_default_overrides + 4u);
    for (uint32_t i = 0; i < text_label_default_overrides + 1u; ++i) {
        table.strings.emplace_back("w");
        table.index[0x2000u + i] = table.entries.size();
        table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    }
    TextLabelsNative native;
    make_native(native);
    for (uint32_t i = 0; i < text_label_default_overrides; ++i)
        CHECK(shown(set_label(native, 0x2000u + i, "slot")));
    const std::size_t used_before = native.words.used();
    g_fake.calls.clear();
    CHECK(refused(set_label(native, 0x2000u + text_label_default_overrides, "brand-new-unused-words")));
    CHECK(native.words.used() == used_before);
    // Full slots still look the label up (under the game's lock) before warning.
    const std::vector<std::string> expected = {"lock", "find", "unlock"};
    CHECK(g_fake.calls == expected);
    CHECK(g_fake.lock_depth == 0);
    return true;
}

bool test_full_overrides_logged_once()
{
    reset_fake();
    Table& table = g_fake.tables.back();
    for (uint32_t i = 0; i < 3u; ++i) {
        table.strings.emplace_back("w");
        table.index[0x3000u + i] = table.entries.size();
        table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    }
    TextLabelsNative native{1u, 64u};
    make_native(native);
    CHECK(shown(set_label(native, 0x3000u, "one")));
    CHECK(g_logs.empty());
    const std::size_t used_before = native.words.used();
    // A full pool with a label that does not exist neither logs nor uses the flag.
    CHECK(refused(set_label(native, 0xDEADBEEFu, "missing")));
    CHECK(g_logs.empty());
    CHECK(native.words.used() == used_before);
    CHECK(refused(set_label(native, 0x3001u, "two")));
    CHECK(refused(set_label(native, 0x3002u, "three")));
    CHECK(g_logs.size() == 1u);
    CHECK(g_log_warns.size() == 1u && g_log_warns[0]);
    CHECK(g_logs[0].find("text_label_max_overrides") != std::string::npos);
    CHECK(g_logs[0].find("vise.ini") != std::string::npos);
    return true;
}

bool test_full_store_logged_once()
{
    reset_fake();
    Table& table = g_fake.tables.back();
    const std::size_t capacity = 64u * 1024u;
    const std::size_t count = capacity / (text_label_max + 1u);
    table.entries.reserve(count + 2u);
    for (uint32_t i = 0; i < count + 2u; ++i) {
        table.strings.emplace_back("w");
        table.index[0x4000u + i] = table.entries.size();
        table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    }
    TextLabelsNative native{1024u, 64u};
    make_native(native);
    std::string words(text_label_max, 'a');
    const auto set_words = [&](std::size_t i, uint32_t label) {
        std::snprintf(words.data(), words.size(), "%05zu", i);
        words[5] = 'b';
        return set_label(native, label, words.c_str());
    };
    for (std::size_t i = 0; i < count; ++i)
        CHECK(shown(set_words(i, 0x4000u + static_cast<uint32_t>(i))));
    CHECK(g_logs.empty());
    const std::size_t used_before = native.words.used();
    // A full store with a label that does not exist neither logs nor uses the flag.
    CHECK(refused(set_label(native, 0xDEADBEEFu, "missing")));
    CHECK(g_logs.empty());
    CHECK(native.words.used() == used_before);
    CHECK(refused(set_words(count, 0x4000u + static_cast<uint32_t>(count))));
    CHECK(refused(set_words(count + 1u, 0x4000u + static_cast<uint32_t>(count + 1u))));
    CHECK(g_logs.size() == 1u);
    CHECK(g_log_warns.size() == 1u && g_log_warns[0]);
    CHECK(g_logs[0].find("text_label_store_kib") != std::string::npos);
    CHECK(g_logs[0].find("vise.ini") != std::string::npos);
    CHECK(native.words.used() == used_before);
    return true;
}

bool test_max_overrides_message()
{
    reset_fake();
    Table& table = g_fake.tables.back();
    table.entries.reserve(text_label_max_overrides_upper + 1u);
    for (uint32_t i = 0; i <= text_label_max_overrides_upper; ++i) {
        table.strings.emplace_back("w");
        table.index[0x6000u + i] = table.entries.size();
        table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    }
    TextLabelsNative native{text_label_max_overrides_upper, 64u};
    make_native(native);
    for (uint32_t i = 0; i < text_label_max_overrides_upper; ++i)
        CHECK(shown(set_label(native, 0x6000u + i, "x")));
    CHECK(refused(set_label(native, 0x6000u + text_label_max_overrides_upper, "y")));
    CHECK(g_logs.size() == 1u);
    CHECK(g_log_warns.size() == 1u && g_log_warns[0]);
    CHECK(g_logs[0].find("maximum") != std::string::npos);
    CHECK(g_logs[0].find("fewer overrides") != std::string::npos);
    CHECK(g_logs[0].find("raise") == std::string::npos);
    return true;
}

bool test_max_store_message()
{
    reset_fake();
    Table& table = g_fake.tables.back();
    table.strings.emplace_back("w");
    table.index[0x7000u] = table.entries.size();
    table.entries.push_back(TextEntry{plain_vtable, table.strings.back().c_str()});
    TextLabelsNative native{text_label_max_overrides_upper, text_label_max_store_kib};
    make_native(native);
    std::string words(text_label_max, 'a');
    const auto set_words = [&](std::size_t i) {
        std::snprintf(words.data(), words.size(), "%05zu", i);
        words[5] = 'b';
        return set_label(native, 0x7000u, words.c_str());
    };
    const std::size_t count = (text_label_max_store_kib * 1024u) / (text_label_max + 1u);
    for (std::size_t i = 0; i < count; ++i)
        CHECK(shown(set_words(i)));
    CHECK(refused(set_label(native, 0xDEADBEEFu, "missing")));
    CHECK(g_logs.empty());
    CHECK(refused(set_words(count)));
    CHECK(g_logs.size() == 1u);
    CHECK(g_log_warns.size() == 1u && g_log_warns[0]);
    CHECK(g_logs[0].find("maximum") != std::string::npos);
    CHECK(g_logs[0].find("fewer words") != std::string::npos);
    CHECK(g_logs[0].find("raise") == std::string::npos);
    return true;
}

bool test_missing_label_not_logged()
{
    reset_fake();
    TextLabelsNative native;
    make_native(native);
    CHECK(refused(set_label(native, 0xDEADBEEFu, "Hello")));
    CHECK(refused(set_label(native, odd_type, "Hello")));
    CHECK(g_logs.empty());
    CHECK(g_log_warns.empty());
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"set_swaps_words", test_set_swaps_words},
        {"set_again_replaces", test_set_again_replaces},
        {"clear_restores", test_clear_restores},
        {"clear_leaves_changed_words", test_clear_leaves_changed_words},
        {"unknown_label_refused", test_unknown_label_refused},
        {"other_entry_type_refused", test_other_entry_type_refused},
        {"bad_words_refused", test_bad_words_refused},
        {"repeated_set_reuses_words", test_repeated_set_reuses_words},
        {"default_limits", test_default_limits},
        {"configured_limits", test_configured_limits},
        {"clamped_limits", test_clamped_limits},
        {"keep_waits_a_second", test_keep_waits_a_second},
        {"keep_reapplies_after_reload", test_keep_reapplies_after_reload},
        {"keep_drops_gone_label", test_keep_drops_gone_label},
        {"keep_never_writes_old_table", test_keep_never_writes_old_table},
        {"not_ready", test_not_ready},
        {"not_set_up", test_not_set_up},
        {"fault_unlocks_and_disables", test_fault_unlocks_and_disables},
        {"arg_counts", test_arg_counts},
        {"resolve_and_located", test_resolve_and_located},
        {"words_rejects_embedded_nul", test_words_rejects_embedded_nul},
        {"unknown_and_odd_labels_preserve_word_store",
         test_unknown_and_odd_labels_preserve_word_store},
        {"wide_hash_refused", test_wide_hash_refused},
        {"invalid_utf8_refused", test_invalid_utf8_refused},
        {"full_override_slots_preserve_word_store", test_full_override_slots_preserve_word_store},
        {"full_overrides_logged_once", test_full_overrides_logged_once},
        {"full_store_logged_once", test_full_store_logged_once},
        {"max_overrides_message", test_max_overrides_message},
        {"max_store_message", test_max_store_message},
        {"missing_label_not_logged", test_missing_label_not_logged},
        {"get_reads_game_words", test_get_reads_game_words},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("%s: %s\n", test.name, ok ? "ok" : "FAILED");
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
