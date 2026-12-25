#include <vise/program_task_cache.hpp>
#include <vise/script_memory_cache.hpp>
#include <vise/script_task_tokens.hpp>
#include <vise/fault_guard.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>

#if defined(_WIN32) && defined(_MSC_VER)
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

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

void test_zero_inputs_bypass_scanner()
{
    vise::core::ProgramTaskFlagsCache<4u> cache{};
    int scans = 0;
    auto scanner = [&](uintptr_t, uint32_t) noexcept -> std::optional<uint8_t> {
        ++scans;
        return static_cast<uint8_t>(0x07u);
    };

    CHECK(cache.lookup_or_scan(0u, 4u, scanner) == 0u);
    CHECK(cache.lookup_or_scan(0x1000u, 0u, scanner) == 0u);
    CHECK(cache.lookup_or_scan(0u, 0u, scanner) == 0u);
    CHECK(scans == 0);
}

void test_hit_requires_both_program_and_range_count()
{
    vise::core::ProgramTaskFlagsCache<4u> cache{};
    int scans = 0;
    uint8_t next_flags = 0x01u;
    auto scanner = [&](uintptr_t, uint32_t) noexcept -> std::optional<uint8_t> {
        ++scans;
        return next_flags;
    };

    CHECK(cache.lookup_or_scan(0x1000u, 5u, scanner) == 0x01u);
    CHECK(scans == 1);

    // Same program and same range_count -> cache hit.
    next_flags = 0x07u;
    CHECK(cache.lookup_or_scan(0x1000u, 5u, scanner) == 0x01u);
    CHECK(scans == 1);

    // Same program pointer reused with a different range_count -> cache miss.
    CHECK(cache.lookup_or_scan(0x1000u, 12u, scanner) == 0x07u);
    CHECK(scans == 2);

    // Second lookup with the new (program, range_count) -> cache hit.
    next_flags = 0x03u;
    CHECK(cache.lookup_or_scan(0x1000u, 12u, scanner) == 0x07u);
    CHECK(scans == 2);

    // Returning to the old range_count must rescan (old entry was replaced in place).
    CHECK(cache.lookup_or_scan(0x1000u, 5u, scanner) == 0x03u);
    CHECK(scans == 3);
}

void test_faulting_scan_does_not_poison_cache()
{
    vise::core::ProgramTaskFlagsCache<4u> cache{};
    int scans = 0;
    bool fault = true;
    auto scanner = [&](uintptr_t, uint32_t) noexcept -> std::optional<uint8_t> {
        ++scans;
        if (fault)
            return std::nullopt;
        return static_cast<uint8_t>(0x07u);
    };

    // First scan faults -> returns 0 and must not cache or advance cursor.
    CHECK(cache.lookup_or_scan(0x2000u, 8u, scanner) == 0u);
    CHECK(scans == 1);
    CHECK(cache.cursor == 0u);

    // Retry once memory is readable -> rescans and caches real flags.
    fault = false;
    CHECK(cache.lookup_or_scan(0x2000u, 8u, scanner) == 0x07u);
    CHECK(scans == 2);
    CHECK(cache.cursor == 1u);

    // Subsequent lookup hits the cached non-zero flags.
    fault = true;
    CHECK(cache.lookup_or_scan(0x2000u, 8u, scanner) == 0x07u);
    CHECK(scans == 2);
}

void test_ring_eviction_and_clear()
{
    vise::core::ProgramTaskFlagsCache<2u> cache{};
    int scans = 0;
    auto scanner = [&](uintptr_t prog, uint32_t) noexcept -> std::optional<uint8_t> {
        ++scans;
        return static_cast<uint8_t>(prog & 0x07u);
    };

    CHECK(cache.lookup_or_scan(0x1001u, 1u, scanner) == 0x01u);
    CHECK(cache.lookup_or_scan(0x1002u, 2u, scanner) == 0x02u);
    CHECK(scans == 2);

    // Inserting a third distinct program evicts slot 0 (0x1001).
    CHECK(cache.lookup_or_scan(0x1003u, 3u, scanner) == 0x03u);
    CHECK(scans == 3);

    // 0x1002 is still cached.
    CHECK(cache.lookup_or_scan(0x1002u, 2u, scanner) == 0x02u);
    CHECK(scans == 3);

    // 0x1001 was evicted and must rescan.
    CHECK(cache.lookup_or_scan(0x1001u, 1u, scanner) == 0x01u);
    CHECK(scans == 4);

    // clear() resets all entries and cursor.
    cache.clear();
    CHECK(cache.cursor == 0u);
    CHECK(cache.lookup_or_scan(0x1001u, 1u, scanner) == 0x01u);
    CHECK(scans == 5);
}

using vise::core::ScriptTaskRange;
using vise::core::TaskReadResult;

void test_incremental_token_discovery_and_validation()
{
    vise::core::ScriptTaskTokenCache<2u> cache{};
    auto& scan = cache.lookup(0x10000u, 0x20000u, 1u);
    std::array<uint64_t, 5000u> hashes{};
    hashes[17] = vise::core::script_task_type_hashes[0];
    hashes[4096] = vise::core::script_task_type_hashes[1];
    hashes[4999] = vise::core::script_task_type_hashes[2];
    uint32_t reads = 0u;
    auto read_range = [&](uint32_t index, ScriptTaskRange& range) noexcept {
        CHECK(index == 0u);
        range = {0x30000u, 100u, 5100u};
        return TaskReadResult::ready;
    };
    auto read_hash = [&](const ScriptTaskRange&, uint32_t index, uint64_t& hash) noexcept {
        ++reads;
        hash = hashes[index];
        return TaskReadResult::ready;
    };

    scan.advance(read_range, read_hash);
    CHECK(reads == 4096u);
    CHECK(scan.next_record == 4096u);
    CHECK(!scan.complete());
    CHECK(scan.matches[0].token == 117u);
    CHECK(scan.flags == 1u);
    scan.advance(read_range, read_hash);
    CHECK(reads == 5000u);
    CHECK(scan.complete());
    CHECK(scan.flags == vise::core::script_task_all_flags);
    CHECK(scan.matches[1].token == 4196u);
    CHECK(scan.matches[2].token == 5099u);

    // Every native (including item give's vehicle-type token) uses the same
    // result without a second scan. Live validation reads just one hash.
    auto& hit = cache.lookup(0x10000u, 0x20000u, 1u);
    CHECK(&hit == &scan);
    for (std::size_t type = 0u; type < scan.matches.size(); ++type)
        CHECK(hit.validate(type, read_range, read_hash) == TaskReadResult::ready);
    CHECK(reads == 5003u);

    // The same table address can be repopulated in place. Never submit the
    // old token after the live record changes, and allow discovery to retry.
    hashes[17] = 0u;
    hashes[19] = vise::core::script_task_type_hashes[0];
    CHECK(hit.validate(0u, read_range, read_hash) == TaskReadResult::unavailable);
    CHECK(hit.flags == 0u);
    CHECK(hit.next_record == 0u);
    hit.advance(read_range, read_hash, 32u);
    CHECK(hit.matches[0].token == 119u);

    // Either table pointer or range count changing invalidates progress and
    // all three tokens, including a cached miss.
    auto& new_table = cache.lookup(0x10000u, 0x40000u, 1u);
    CHECK(new_table.flags == 0u && new_table.next_record == 0u);
    new_table.advance(read_range, read_hash, 32u);
    auto& new_count = cache.lookup(0x10000u, 0x40000u, 2u);
    CHECK(new_count.flags == 0u && new_count.next_record == 0u);
    CHECK(cache.lookup(0x10000u, 0x20000u, 1u).matches[0].token == 0u);
    cache.clear();
    CHECK(cache.lookup(0x10000u, 0x20000u, 1u).flags == 0u);
}

void test_query_deferral_and_range_budget()
{
    vise::core::ScriptTaskScan scan{0x10000u, 0x20000u, 8u};
    unsigned range_reads = 0u;
    unsigned hash_reads = 0u;
    bool defer = true;
    auto read_range = [&](uint32_t index, ScriptTaskRange& range) noexcept {
        ++range_reads;
        range = {0x30000u, index * 10u + 1u, index * 10u + 2u};
        return TaskReadResult::ready;
    };
    auto read_hash = [&](const ScriptTaskRange& range, uint32_t, uint64_t& hash) noexcept {
        ++hash_reads;
        if (defer && range.base_token == 21u)
            return TaskReadResult::deferred;
        hash = range.base_token == 21u ? vise::core::script_task_type_hashes[0] : 0u;
        return TaskReadResult::ready;
    };
    scan.advance(read_range, read_hash);
    CHECK(scan.range_index == 2u && scan.next_record == 0u);
    CHECK(range_reads == 3u && hash_reads == 3u);
    defer = false;
    scan.advance(read_range, read_hash);
    CHECK(scan.range_index == 6u);
    CHECK(range_reads == 7u && hash_reads == 7u);
    CHECK(scan.matches[0].token == 21u);
    defer = true;
    CHECK(scan.validate(0u, read_range, read_hash) == TaskReadResult::deferred);
    CHECK(scan.matches[0].token == 21u);
    defer = false;
    scan.advance(read_range, read_hash);
    CHECK(scan.complete());
    CHECK(scan.matches[1].token == 0u);

    // A fault/retry must start at the original range, never reuse partially
    // discovered tokens from the aborted visit.
    scan.restart();
    CHECK(scan.range_index == 0u && scan.next_record == 0u && scan.flags == 0u);
}

void test_memory_region_cache()
{
    vise::core::ScriptMemoryCache<2u> cache{};
    int queries = 0;
    bool mapped = true;
    auto query = [&](uintptr_t addr, vise::core::ScriptMemoryRegion& region) noexcept {
        ++queries;
        const uintptr_t base = addr & ~uintptr_t{0xFFFu};
        region = {base, base + 0x1000u, mapped, addr >= 0x20000u};
        return mapped;
    };
    CHECK(cache.contains(0x10100u, 8u, false, query));
    CHECK(cache.contains(0x10FF8u, 8u, false, query));
    CHECK(queries == 1);
    CHECK(!cache.contains(0x10FF8u, 16u, false, query));
    CHECK(!cache.contains(0x10100u, 1u, true, query));
    CHECK(queries == 3);
    CHECK(cache.contains(0x20100u, 1u, true, query));
    CHECK(cache.contains(0x20100u, 32u, false, query));
    CHECK(queries == 4);

    CHECK(!cache.contains(0u, 1u, false, query));
    CHECK(!cache.contains(0x10000u, 0u, false, query));
    CHECK(!cache.contains(vise::core::script_max_user_address, 2u, false, query));
    CHECK(!cache.contains(0x10000u, SIZE_MAX, false, query));
    CHECK(queries == 4);

    cache.clear();
    mapped = false;
    CHECK(!cache.contains(0x10100u, 8u, false, query));
    mapped = true;
    CHECK(cache.contains(0x10100u, 8u, false, query));
    CHECK(queries == 6); // An unreadable region does not poison later reads.
}

void test_memory_region_cache_lru_preserves_hot_regions_and_deduplicates()
{
    vise::core::ScriptMemoryCache<4u> cache{};
    int hot_queries = 0;
    int total_queries = 0;
    bool exec_upgraded = false;
    auto query = [&](uintptr_t addr, vise::core::ScriptMemoryRegion& region) noexcept {
        ++total_queries;
        const uintptr_t base = addr & ~uintptr_t{0xFFFu};
        if (base == 0x10000u)
            ++hot_queries;
        region = {base, base + 0x1000u, true, exec_upgraded};
        return true;
    };

    // Seed one hot region (0x10000) plus 3 others, then churn 10 transient
    // regions while touching 0x10000 on every step. LRU must never evict it.
    CHECK(cache.contains(0x10100u, 8u, false, query));
    CHECK(hot_queries == 1);
    for (uintptr_t page = 1u; page <= 12u; ++page) {
        CHECK(cache.contains(0x10000u + page * 0x1000u, 8u, false, query));
        CHECK(cache.contains(0x10200u, 8u, false, query));
    }
    CHECK(hot_queries == 1);

    // Re-querying the same [base, end) with upgraded executable permission updates
    // in place instead of consuming a duplicate cache slot.
    exec_upgraded = true;
    const int before_upgrade = total_queries;
    CHECK(cache.contains(0x10100u, 1u, true, query));
    CHECK(total_queries == before_upgrade + 1);
    CHECK(cache.contains(0x10100u, 1u, true, query));
    CHECK(total_queries == before_upgrade + 1);
    int matches_for_hot = 0;
    for (const auto& entry : cache.regions) {
        if (entry.base == 0x10000u)
            ++matches_for_hot;
    }
    CHECK(matches_for_hot == 1);
}

void test_task_token_cache_mru_lookup()
{
    vise::core::ScriptTaskTokenCache<4u> cache{};
    auto& first = cache.lookup(0x10000u, 0x20000u, 1u);
    first.matches[0] = {42u, 0u};
    auto& second = cache.lookup(0x30000u, 0x40000u, 2u);
    second.matches[0] = {99u, 0u};
    CHECK(&cache.lookup(0x30000u, 0x40000u, 2u) == &second);
    CHECK(cache.lookup(0x30000u, 0x40000u, 2u).matches[0].token == 99u);
    CHECK(&cache.lookup(0x10000u, 0x20000u, 1u) == &first);
    CHECK(cache.lookup(0x10000u, 0x20000u, 1u).matches[0].token == 42u);
    // Changing table pointer invalidates via the MRU slot too.
    auto& reset = cache.lookup(0x10000u, 0x25000u, 1u);
    CHECK(&reset == &first);
    CHECK(reset.matches[0].token == 0u);
    cache.clear();
    CHECK(cache.last_index == 0u);
}

void test_readable_span_reuses_and_refreshes_frontier()
{
    vise::core::ScriptMemoryCache<4u> cache{};
    int queries = 0;
    bool hole = true;
    auto query = [&](uintptr_t addr, vise::core::ScriptMemoryRegion& region) noexcept {
        ++queries;
        if (hole && addr >= 0x11000u) {
            region = {addr, addr + 0x1000u, false, false, 0x10000u};
            return true;
        }
        const uintptr_t base = addr & ~uintptr_t{0xFFFu};
        region = {base, base + 0x1000u, true, false, 0x10000u};
        return true;
    };

    CHECK(cache.readable_span(0x10000u, 0x800u, true, query) == 0x800u);
    const int covered = queries;
    CHECK(covered >= 1);
    CHECK(cache.readable_span(0x10000u, 0x800u, true, query) == 0x800u);
    CHECK(queries == covered);

    cache.clear();
    queries = 0;
    hole = true;
    CHECK(cache.readable_span(0x10000u, 0x3000u, true, query) == 0x1000u);
    const int cold = queries;
    CHECK(cold >= 2);
    CHECK(cache.readable_span(0x10000u, 0x3000u, false, query) == 0x1000u);
    CHECK(queries == cold);
    CHECK(cache.readable_span(0x10000u, 0x3000u, true, query) == 0x1000u);
    CHECK(queries == cold + 1);

    hole = false;
    CHECK(cache.readable_span(0x10000u, 0x3000u, true, query) == 0x3000u);
    const int grown = queries;
    CHECK(cache.readable_span(0x10000u, 0x3000u, true, query) == 0x3000u);
    CHECK(queries == grown);

    cache.clear();
    queries = 0;
    auto fail = [&](uintptr_t, vise::core::ScriptMemoryRegion& region) noexcept {
        ++queries;
        region = {};
        return false;
    };
    CHECK(cache.readable_span(0x20000u, 0x1000u, true, fail) == 0u);
    CHECK(queries == 1);
    CHECK(cache.readable_span(0x20000u, 0x1000u, false, fail) == 0u);
    CHECK(queries == 1);
    CHECK(!cache.contains(0x20000u, 1u, false, fail));
    CHECK(queries == 2);
}

#if defined(_WIN32) && defined(_MSC_VER)
void test_cached_page_protection_change()
{
    void* page = VirtualAlloc(nullptr, 4096u, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CHECK(page != nullptr);
    if (!page)
        return;
    const uintptr_t address = reinterpret_cast<uintptr_t>(page);
    vise::core::ScriptMemoryCache<> cache{};
    auto query = [](uintptr_t addr, vise::core::ScriptMemoryRegion& region) noexcept {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)))
            return false;
        const auto base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        region = {base, base + mbi.RegionSize, mbi.Protect == PAGE_READWRITE, false};
        return true;
    };
    CHECK(cache.contains(address, 1u, false, query));
    DWORD previous = 0u;
    CHECK(VirtualProtect(page, 4096u, PAGE_NOACCESS, &previous) != FALSE);
    CHECK(cache.contains(address, 1u, false, query));
    const auto report = vise::core::invoke_guarded([](void* user) {
        const auto byte = *static_cast<volatile unsigned char*>(user);
        (void)byte;
    }, page);
    CHECK(report.faulted);
    if (report.faulted)
        cache.clear();
    CHECK(!cache.contains(address, 1u, false, query));
    CHECK(VirtualFree(page, 0u, MEM_RELEASE) != FALSE);
}
#endif

} // namespace

int main()
{
    test_zero_inputs_bypass_scanner();
    test_hit_requires_both_program_and_range_count();
    test_faulting_scan_does_not_poison_cache();
    test_ring_eviction_and_clear();
    test_incremental_token_discovery_and_validation();
    test_query_deferral_and_range_budget();
    test_memory_region_cache();
    test_memory_region_cache_lru_preserves_hot_regions_and_deduplicates();
    test_task_token_cache_mru_lookup();
    test_readable_span_reuses_and_refreshes_frontier();
#if defined(_WIN32) && defined(_MSC_VER)
    test_cached_page_protection_change();
#endif

    if (g_failures != 0) {
        std::fprintf(stderr, "program_task_cache_tests: %d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
