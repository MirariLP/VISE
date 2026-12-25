// The preload list (vise_item_preload.txt): an item the game asks the item
// info lookup about before any script ran must be registered by that lookup.
// Runs the real hook on a synthetic image holding the checked 1.0.2.1 bytes.
#include <vise/native_items.hpp>

#include <cstdio>

#if defined(_WIN32) && defined(_MSC_VER) && defined(_M_X64)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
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

constexpr uint32_t image_size = 0x0ABBA000u;
constexpr uintptr_t manager_rva = 0x0ABB75A0u;
constexpr uintptr_t lookup_rva = 0x00B1ED80u;
constexpr uintptr_t gate_rva = 0x0093E910u; // called by the checked lookup bytes
constexpr uintptr_t kit_rva = 0x01A67880u;

constexpr uint32_t template_hash = 0xDBB8F304u;
constexpr uint32_t late_template = 0x161FE7D1u;
constexpr uint32_t item_a = 0x40A95A00u;
constexpr uint32_t item_late = 0x40A95A01u;
constexpr uint32_t item_shared = 0x40A95A02u;
constexpr uint32_t item_restart = 0x40A95A03u;
constexpr uint32_t item_script = 0x40A95A04u;
constexpr uint32_t item_pending = 0x40A95A05u;
constexpr uint32_t item_fault = 0x40A95B00u;
constexpr uint32_t item_no_check = 0x40A95B01u;
constexpr uint32_t item_unlisted = 0x40A95AA4u;
constexpr uint32_t template_kit = 0x11111111u;

struct Entry {
    alignas(8) std::array<uint8_t, 0x68> bytes{};
};

std::atomic<bool> g_late_loaded{false};
std::atomic<bool> g_kits_loaded{false};
std::atomic<bool> g_kit_faults{false};
std::atomic<int> g_kit_fault_count{0};
Entry g_template;
Entry g_late;

uint32_t u32(const void* p, std::size_t offset)
{
    uint32_t v = 0u;
    std::memcpy(&v, static_cast<const uint8_t*>(p) + offset, sizeof(v));
    return v;
}

void* fake_lookup(void*, uint32_t hash)
{
    if (hash == template_hash)
        return g_template.bytes.data() + 8;
    if (hash == late_template && g_late_loaded.load())
        return g_late.bytes.data() + 8;
    return nullptr;
}

void* fake_kit(uint8_t, uint32_t kit)
{
    if (g_kit_faults.load()) {
        ++g_kit_fault_count;
        ::RaiseException(static_cast<DWORD>(EXCEPTION_ACCESS_VIOLATION), 0u, 0u, nullptr);
    }
    return g_kits_loaded.load() && kit != item_late ? &g_template : nullptr;
}

std::mutex g_log_mu;
std::vector<std::string> g_log;

int logged(const char* part)
{
    std::lock_guard<std::mutex> lock(g_log_mu);
    int n = 0;
    for (const auto& line : g_log)
        n += line.find(part) != std::string::npos ? 1 : 0;
    return n;
}

void put(uint8_t* base, uintptr_t rva, std::initializer_list<uint8_t> bytes)
{
    void* at = ::VirtualAlloc(base + rva, bytes.size(), MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    CHECK(at != nullptr);
    if (at)
        std::memcpy(base + rva, bytes.begin(), bytes.size());
}

void put_ptr(uint8_t* at, const void* p) { std::memcpy(at, &p, sizeof(p)); }

void set_entry(Entry& e, uint32_t hash)
{
    std::memcpy(e.bytes.data(), &hash, 4u);
    std::memcpy(e.bytes.data() + 0x10u, &hash, 4u);
    std::memcpy(e.bytes.data() + 0x30u, &template_kit, 4u);
}

std::wstring preload_path()
{
    wchar_t buf[1024];
    const DWORD n = ::GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    std::wstring path(buf, n);
    path.resize(path.find_last_of(L"\\/") + 1u);
    return path + L"vise_item_preload.txt";
}

int32_t item_info_add(vise::core::NativeRegistry& registry, uint32_t hash, uint32_t from)
{
    vise::core::NativeCallContext ctx{};
    ctx.push_u64(hash);
    ctx.push_u64(from);
    CHECK(registry.invoke(0x5649534549494144ull, ctx) == VISE_OK);
    return static_cast<int32_t>(ctx.returns[0]);
}

void run()
{
    auto* base = static_cast<uint8_t*>(::VirtualAlloc(nullptr, image_size, MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    CHECK(base != nullptr);
    if (!base)
        return;

    // Lookup: the checked bytes, then mov rcx,rdi / mov edx,esi / mov rax,imm64
    // / call rax / add rsp,28h / pop rdi / pop rsi / ret.
    put(base, lookup_rva, {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x89, 0xD6, 0x48, 0x89, 0xCF, 0xE8, 0x80, 0xFB,
                           0xE1, 0xFF, 0x48, 0x89, 0xF9, 0x89, 0xF2, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,
                           0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x28, 0x5F, 0x5E, 0xC3});
    put_ptr(base + lookup_rva + 23u, reinterpret_cast<const void*>(&fake_lookup));
    put(base, gate_rva, {0x31, 0xC0, 0xC3});
    // Kit check: sub rsp,28h / call +0Bh / test rax,rax / setne al /
    // add rsp,28h / ret; then mov rax,imm64 / jmp rax.
    put(base, kit_rva, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x0B, 0, 0, 0, 0x48, 0x85, 0xC0, 0x0F, 0x95, 0xC0,
                        0x48, 0x83, 0xC4, 0x28, 0xC3, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0});
    put_ptr(base + kit_rva + 22u, reinterpret_cast<const void*>(&fake_kit));
    // Unwind info for its sub rsp,28h, so a fault in fake_kit can be caught.
    constexpr uintptr_t kit_unwind_rva = kit_rva + 0x40u;
    put(base, kit_unwind_rva, {0x01, 0x04, 0x01, 0x00, 0x04, 0x42, 0x00, 0x00});
    static RUNTIME_FUNCTION kit_function{};
    kit_function.BeginAddress = static_cast<DWORD>(kit_rva);
    kit_function.EndAddress = static_cast<DWORD>(kit_rva + 0x14u);
    kit_function.UnwindData = static_cast<DWORD>(kit_unwind_rva);
    CHECK(::RtlAddFunctionTable(&kit_function, 1u, reinterpret_cast<DWORD64>(base)) != FALSE);
    // The other functions register_native_items checks; never called here.
    put(base, 0x02EBAE30u, {0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x79, 0x60});
    put(base, 0x05416470u, {0x48, 0x83, 0x3A, 0x00, 0x74, 0x18, 0x48, 0x83, 0x7A, 0x08, 0x00, 0x49, 0x89, 0xD0,
                            0x74, 0x0E});
    put(base, 0x01791CF0u, {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC,
                            0x30});
    put(base, 0x02EDE700u, {0x48, 0x8B, 0x05, 0, 0, 0, 0, 0x48, 0x85, 0xC0, 0x74, 0x0B, 0x8B, 0x88, 0x9C, 0x00});
    put(base, manager_rva, {0, 0, 0, 0, 0, 0, 0, 0});
    put_ptr(base + manager_rva, base);

    set_entry(g_template, template_hash);
    set_entry(g_late, late_template);

    const std::wstring path = preload_path();
    FILE* f = nullptr;
    CHECK(::_wfopen_s(&f, path.c_str(), L"wb") == 0 && f);
    if (!f)
        return;
    std::fprintf(f, "%08X %08X\n%08X %08X\n%08X %08X\n%08X %08X\n%08X %08X\n", item_a, template_hash, item_late,
                 late_template, item_shared, template_hash, item_restart, template_hash, item_script, template_hash);
    std::fprintf(f, "%08X %08X\n%08X %08X\n", item_fault, template_hash, item_no_check, template_hash);
    std::fprintf(f, "%08X %08X\n", item_pending, template_hash);
    std::fclose(f);

    vise::core::NativeRegistry registry;
    const auto offer = [&] {
        return vise::core::register_native_items(
            registry, reinterpret_cast<uintptr_t>(base), image_size, []() noexcept { return true; },
            [](bool, const char* line) {
                std::lock_guard<std::mutex> lock(g_log_mu);
                g_log.emplace_back(line);
            });
    };
    CHECK(offer() == VISE_OK);
    (void)::DeleteFileW(path.c_str());

    using LookupFn = void* (*)(void*, uint32_t);
    const auto lookup = reinterpret_cast<LookupFn>(base + lookup_rva);

    // The startup load asks before any script ran.
    CHECK(lookup(base, template_hash) == g_template.bytes.data() + 8);
    CHECK(lookup(base, item_unlisted) == nullptr);
    CHECK(!vise::core::native_mod_item_known(item_a));
    void* a = lookup(base, item_a);
    CHECK(a != nullptr);
    CHECK(vise::core::native_mod_item_known(item_a));
    CHECK(logged("40A95A00 from DBB8F304 registered") == 1);
    if (a) {
        CHECK(u32(a, 0x08u) == item_a);
        CHECK(u32(a, 0x28u) == template_kit); // the kit store is still loading
        CHECK(lookup(base, item_a) == a);     // the same record every time
    }

    void* scripted = lookup(base, item_script);
    CHECK(scripted != nullptr);
    if (scripted)
        CHECK(u32(scripted, 0x28u) == template_kit);

    // No kit check on this build: there is never an answer, so the item gets
    // its own kit right away.
    base[kit_rva] = 0x90u;
    void* no_check = lookup(base, item_no_check);
    base[kit_rva] = 0x48u;
    CHECK(no_check != nullptr);
    if (no_check)
        CHECK(u32(no_check, 0x28u) == item_no_check);

    // A kit check that faults says nothing about the kit: the template's stays
    // and the item is asked about again. Maintenance runs although this image
    // has no game allocator, so no UI data cloning.
    g_kits_loaded.store(true);
    g_kit_faults.store(true);
    void* faulted = lookup(base, item_fault);
    CHECK(faulted != nullptr);
    CHECK(g_kit_fault_count.load() == 1);
    if (faulted)
        CHECK(u32(faulted, 0x28u) == template_kit);
    vise::core::keep_native_items();
    CHECK(g_kit_fault_count.load() == 4); // item_a, item_script and item_fault
    CHECK(item_info_add(registry, item_a, template_hash) == 1);
    CHECK(g_kit_fault_count.load() == 5);
    if (a)
        CHECK(u32(a, 0x28u) == template_kit);
    g_kit_faults.store(false);

    // The script adds the item later: same record, now with its own kit.
    CHECK(item_info_add(registry, item_script, template_hash) == 1);
    if (scripted)
        CHECK(u32(scripted, 0x28u) == item_script);
    CHECK(lookup(base, item_script) == scripted);

    // Without a script, maintenance (at most once a second) does it.
    ::Sleep(1100u);
    vise::core::keep_native_items();
    if (a)
        CHECK(u32(a, 0x28u) == item_a);
    CHECK(lookup(base, item_a) == a);
    CHECK(logged("40A95A00: own clothing kit loaded") == 1);
    if (faulted)
        CHECK(u32(faulted, 0x28u) == item_fault);

    // Template not loaded yet: no item, one warning, and it works later.
    CHECK(lookup(base, item_late) == nullptr);
    CHECK(lookup(base, item_late) == nullptr);
    CHECK(logged("40A95A01: the game asked for it before template") == 1);
    g_late_loaded.store(true);
    void* late = lookup(base, item_late);
    CHECK(late != nullptr);
    // An item with no kit of its own keeps the template's.
    CHECK(item_info_add(registry, item_late, late_template) == 1);
    if (late)
        CHECK(u32(late, 0x28u) == template_kit);

    // Several threads asking at once get one record.
    std::array<void*, 8> got{};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (auto& slot : got) {
        threads.emplace_back([&, out = &slot] {
            while (!go.load())
                std::this_thread::yield();
            *out = lookup(base, item_shared);
        });
    }
    go.store(true);
    for (auto& t : threads)
        t.join();
    CHECK(got[0] != nullptr);
    for (void* p : got)
        CHECK(p == got[0]);
    CHECK(logged("40A95A02 from DBB8F304 registered") == 1);

    // Off after shutdown; a restart serves known and still pending items.
    vise::core::shutdown_native_items();
    CHECK(lookup(base, item_a) == nullptr);
    CHECK(lookup(base, item_restart) == nullptr);
    CHECK(offer() == VISE_OK);
    CHECK(lookup(base, item_a) == a);
    CHECK(lookup(base, item_restart) != nullptr);

    // VISE's own list: refused while the hook runs, taken for a restart. The owner
    // hears of an item that is in already from the script thread, of others on lookup.
    static std::vector<uint32_t> requested;
    const auto request = [](uint32_t hash) { requested.push_back(hash); };
    constexpr uint32_t item_own = 0x40A95B02u;
    vise::core::set_native_item_preload({{item_own, template_hash}}, request);
    CHECK(lookup(base, item_own) == nullptr);
    vise::core::shutdown_native_items();
    vise::core::set_native_item_preload({{item_a, template_hash}, {item_own, template_hash}}, request);
    CHECK(offer() == VISE_OK);
    CHECK(requested.empty());
    vise::core::keep_native_items();
    CHECK(requested == std::vector<uint32_t>{item_a});
    CHECK(lookup(base, item_own) != nullptr);
    CHECK((requested == std::vector<uint32_t>{item_a, item_own}));
    vise::core::keep_native_items();
    CHECK(requested.size() == 2u);
    vise::core::shutdown_native_items();

    // An entry of the file that VISE wants too, still pending: VISE's template, and it
    // is told.
    vise::core::set_native_item_preload({{item_pending, late_template}}, request);
    CHECK(offer() == VISE_OK);
    void* pending = lookup(base, item_pending);
    CHECK(pending != nullptr && requested.size() == 3u && requested.back() == item_pending);
    CHECK(logged("40A95A05 from 161FE7D1 registered") == 1);
    vise::core::shutdown_native_items();

    // When 0x0375D280 was modified by another mod, _TEXT_SET and _ITEM_SET_NAME
    // are still offered when a GameUI text publish callback is installed, and
    // route through it without patching 0x0375D280.
    constexpr uint64_t text_set_hash = 0x5649534554585354ull;
    constexpr uint64_t item_set_name_hash = 0x56495345494E414Dull;
    CHECK(!registry.contains(text_set_hash));
    CHECK(!registry.contains(item_set_name_hash));
    static uint32_t published_hash = 0u;
    static std::string published_words;
    static bool publish_accept = true;
    vise::core::set_native_text_publish([](uint32_t h, const char* w) noexcept {
        if (!publish_accept)
            return false;
        published_hash = h;
        try {
            published_words = w ? w : "";
        } catch (...) {
            return false;
        }
        return true;
    });
    CHECK(offer() == VISE_OK);
    CHECK(registry.contains(text_set_hash));
    CHECK(registry.contains(item_set_name_hash));
    CHECK(logged("running via GameUI text hook") == 1);

    {
        const char words[] = "Fallback Title";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x13572468u);
        ctx.push_ptr(words);
        CHECK(registry.invoke(text_set_hash, ctx) == VISE_OK);
        CHECK(static_cast<int32_t>(ctx.returns[0]) == 1);
        CHECK(published_hash == 0x13572468u);
        CHECK(published_words == "Fallback Title");
    }
    {
        const char item_name[] = "Fallback Jacket";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(item_a);
        ctx.push_ptr(item_name);
        CHECK(registry.invoke(item_set_name_hash, ctx) == VISE_OK);
        CHECK(static_cast<int32_t>(ctx.returns[0]) == 1);
        CHECK(published_hash != 0u);
        CHECK(published_words == "Fallback Jacket");
    }
    publish_accept = false;
    {
        const char words[] = "Refused";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(0x24681357u);
        ctx.push_ptr(words);
        CHECK(registry.invoke(text_set_hash, ctx) == VISE_OK);
        CHECK(static_cast<int32_t>(ctx.returns[0]) == 0);
    }
    {
        const char item_name[] = "Refused Jacket";
        vise::core::NativeCallContext ctx{};
        ctx.push_u64(item_a);
        ctx.push_ptr(item_name);
        CHECK(registry.invoke(item_set_name_hash, ctx) == VISE_OK);
        CHECK(static_cast<int32_t>(ctx.returns[0]) == -4);
    }
    vise::core::set_native_text_publish(nullptr);
    vise::core::shutdown_native_items();
}

} // namespace

int main()
{
    run();
    if (g_failures != 0) {
        for (const auto& line : g_log)
            std::fprintf(stderr, "log: %s\n", line.c_str());
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::puts("native items preload tests passed");
    return 0;
}
#else
int main()
{
    std::puts("native items preload tests skipped (MSVC x64 only)");
    return 0;
}
#endif
