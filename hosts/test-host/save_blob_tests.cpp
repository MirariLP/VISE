#include <vise/save_blob.hpp>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>

#  include <atomic>
#  include <thread>
#endif

using namespace vise::core;

namespace {

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            return false;                                                             \
        }                                                                             \
    } while (0)

struct Got {
    SaveBlobStatus status = SaveBlobStatus::ok;
    std::uint64_t generation = 0u;
    std::string data{};
    bool present = false;
    bool known = false;
};

Got get(const char* name)
{
    Got got;
    got.status = save_blob_current(name, got.generation, got.data, got.present, got.known);
    return got;
}

SaveBlobStatus set(const char* name, std::uint64_t generation, const std::string& data)
{
    return save_blob_set(name, generation, data.data(), data.size());
}

// Starts each test with no late reader, or the fake below.
void fresh(SaveBlobLateReader reader = nullptr)
{
    save_blob_state::reset();
    save_blob_state::set_late_reader(reader);
}

struct Fake {
    SaveBlobLateRead result = SaveBlobLateRead::found;
    std::string data{};
    int calls = 0;
    std::string container{};
    std::string name{};
};
Fake fake;

SaveBlobLateRead fake_reader(const std::string& container, const std::string& name, std::string& data)
{
    ++fake.calls;
    fake.container = container;
    fake.name = name;
    data = fake.data;
    return fake.result;
}

void with_fake(SaveBlobLateRead result, std::string data = {})
{
    fake = Fake{};
    fake.result = result;
    fake.data = std::move(data);
    fresh(&fake_reader);
}

bool test_names()
{
    fresh();
    CHECK(save_blob_name_ok("Ober Stats"));
    CHECK(!save_blob_name_ok(""));
    CHECK(!save_blob_name_ok("Save Game Data"));
    CHECK(!save_blob_name_ok("Save Game Header"));
    CHECK(!save_blob_name_ok("tab\there"));
    CHECK(!save_blob_name_ok(std::string(65, 'x')));
    CHECK(save_blob_name_ok(std::string(64, 'x')));
    CHECK(get("Save Game Data").status == SaveBlobStatus::bad_name);
    for (int i = 0; i < 16; ++i)
        CHECK(get(("mod " + std::to_string(i)).c_str()).status == SaveBlobStatus::ok);
    CHECK(get("one too many").status == SaveBlobStatus::too_many);
    CHECK(get("mod 3").status == SaveBlobStatus::ok);
    return true;
}

bool test_load_set_save()
{
    fresh();
    Got got = get("stats");
    CHECK(got.status == SaveBlobStatus::ok && got.generation == 0u && !got.present);
    // Before any load: set and saved.
    CHECK(set("stats", 0u, "v0") == SaveBlobStatus::ok);
    CHECK(set("stats", 0u, std::string(4097, 'x')) == SaveBlobStatus::too_large);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write["stats"] == "v0" && erase.empty());

    // A load of a save with our blob: a new generation with its payload.
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    got = get("stats");
    CHECK(got.generation == 1u && got.present && got.data == "v1");
    CHECK(set("stats", 0u, "old") == SaveBlobStatus::stale);

    // The same blobs read again soon, nothing set since: the same load.
    CHECK(!save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 110000u));
    CHECK(get("stats").generation == 1u && get("stats").data == "v1");

    // Once a payload was set, the same save read again is a reload: its
    // payload comes back.
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 115000u));
    got = get("stats");
    CHECK(got.generation == 2u && got.data == "v1");

    // Another save, or the same one after a minute, is a load even with the
    // same blobs.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v1"}}, 120000u));
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v1"}}, 200000u));
    CHECK(get("stats").generation == 4u);

    // Other bytes for a known name: a load.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v3"}}, 201000u));
    CHECK(get("stats").generation == 5u && get("stats").data == "v3");

    // A save without our blob: none, and the next save deletes ours.
    CHECK(save_blob_state::loaded("SARC0003", {{"stats", std::nullopt}}, 300000u));
    got = get("stats");
    CHECK(got.generation == 6u && !got.present && got.data.empty());
    write.clear();
    erase.clear();
    const auto batch = save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.size() == 1u && erase[0] == "stats");
    CHECK(save_blob_state::report_delete(batch, "stats", "SARC0015"));
    erase.clear();
    CHECK(save_blob_state::to_write(write, erase) == batch && erase.size() == 1u);
    CHECK(!save_blob_state::report_delete(batch, "stats", "SARC0015"));
    CHECK(save_blob_state::report_delete(batch, "stats", "SARC0016"));
    CHECK(!save_blob_state::report_delete(batch - 1, "stats", "SARC0017"));
    return true;
}

// A name first asked for after a load was not read from that save: nothing
// of it is set, written or deleted until the next load.
bool test_late_name()
{
    fresh();
    CHECK(get("early").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"early", "e"}}, 100000u));
    const Got late = get("late");
    CHECK(late.status == SaveBlobStatus::ok && late.generation == 1u && !late.present && !late.known);
    CHECK(get("early").known);
    CHECK(set("late", 1u, "lost") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write.count("early") == 1u && erase.empty());
    CHECK(save_blob_state::names().at("late") == false);

    // The same load read again with the late name in it: still the same
    // load, and the late name stays unknown until the next one.
    CHECK(!save_blob_state::loaded("SARC0001", {{"early", "e"}, {"late", "l"}}, 110000u));
    CHECK(set("late", 1u, "lost") == SaveBlobStatus::stale);

    CHECK(save_blob_state::loaded("SARC0002", {{"early", "e"}, {"late", "l"}}, 300000u));
    CHECK(get("late").present && get("late").data == "l");
    CHECK(set("late", 2u, "l2") == SaveBlobStatus::ok);
    return true;
}

// A name asked for while a load reads the save (after the names were taken)
// is not in that read: not known, so neither set nor deleted. Also before the
// first load, where a new name is known at once.
bool test_name_during_read()
{
    fresh();
    CHECK(get("first").status == SaveBlobStatus::ok);
    CHECK(get("during").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"first", "f"}}, 100000u));
    CHECK(save_blob_state::names().at("during") == false);
    CHECK(set("during", 1u, "x") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write.count("first") == 1u && erase.empty());
    return true;
}

// A failed read is no "missing": the name is not known for that load, and
// its blob in the save is neither written nor deleted.
bool test_failed_read()
{
    fresh();
    CHECK(get("stats").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0002", {}, 200000u));
    const Got got = get("stats");
    CHECK(got.generation == 2u && !got.present && !got.known);
    CHECK(set("stats", 2u, "v3") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.empty());
    return true;
}

// While the title reads a story save a set is refused: the read's outcome
// decides what it belongs to. Before the first load a name is known at once.
bool test_set_during_read()
{
    fresh();
    const Got first = get("stats");
    CHECK(first.known && first.generation == 0u);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    save_blob_state::read_begins();
    CHECK(set("stats", 1u, "v3") == SaveBlobStatus::stale);
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "w1"}}, 200000u));
    const Got got = get("stats");
    CHECK(got.generation == 2u && got.data == "w1" && got.known);
    CHECK(set("stats", 2u, "w2") == SaveBlobStatus::ok);

    // The same load read again: refused during the read, accepted after it.
    fresh();
    CHECK(get("stats").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    save_blob_state::read_begins();
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::stale);
    CHECK(!save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 110000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);

    // An aborted read clears the read guard without advancing generation.
    save_blob_state::read_begins();
    CHECK(set("stats", 1u, "v3") == SaveBlobStatus::stale);
    save_blob_state::read_aborted();
    CHECK(get("stats").generation == 1u);
    CHECK(set("stats", 1u, "v3") == SaveBlobStatus::ok);
    return true;
}

// The title reads the first save before scripts start: a name first asked
// for after it is read then from that load's container, once.
bool test_late_read_found()
{
    with_fake(SaveBlobLateRead::found, "s1");
    CHECK(save_blob_state::loaded("SARC0015", {}, 100000u));
    CHECK(!save_blob_state::loaded("SARC0015", {}, 110000u));
    Got got = get("stats");
    CHECK(fake.calls == 1 && fake.container == "SARC0015" && fake.name == "stats");
    CHECK(got.generation == 1u && got.known && got.present && got.data == "s1");
    got = get("stats");
    CHECK(fake.calls == 1 && got.known && got.data == "s1");
    CHECK(set("stats", 1u, "s2") == SaveBlobStatus::ok);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write["stats"] == "s2" && erase.empty());

    // The last read of the same load, now with the name: still that load.
    with_fake(SaveBlobLateRead::found, "s1");
    CHECK(save_blob_state::loaded("SARC0015", {}, 100000u));
    CHECK(get("stats").data == "s1");
    CHECK(!save_blob_state::loaded("SARC0015", {{"stats", "s1"}}, 120000u));
    CHECK(get("stats").generation == 1u);
    return true;
}

bool test_late_read_absent()
{
    with_fake(SaveBlobLateRead::absent, "ignored");
    CHECK(save_blob_state::loaded("SARC0003", {}, 100000u));
    const Got got = get("stats");
    CHECK(fake.calls == 1 && got.known && !got.present && got.data.empty());
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.size() == 1u && erase[0] == "stats");
    return true;
}

// Whether a name is known is settled when it is first asked for and holds for
// the generation: a failed late read is not tried again, and a name whose read
// failed at a load is not read late.
bool test_late_read_failed()
{
    with_fake(SaveBlobLateRead::failed);
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    Got got = get("stats");
    CHECK(fake.calls == 1 && !got.known && !got.present);
    CHECK(set("stats", 1u, "x") == SaveBlobStatus::stale);
    fake.result = SaveBlobLateRead::found;
    fake.data = "late";
    got = get("stats");
    CHECK(fake.calls == 1 && !got.known);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.empty());

    // The next load reads it.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v2"}}, 200000u));
    got = get("stats");
    CHECK(got.generation == 2u && got.known && got.data == "v2");

    // A load whose read of it fails: unknown for that load, no late read.
    CHECK(save_blob_state::loaded("SARC0003", {}, 300000u));
    got = get("stats");
    CHECK(fake.calls == 1 && got.generation == 3u && !got.known);
    CHECK(set("stats", 3u, "x") == SaveBlobStatus::stale);
    return true;
}

// Nothing to read before the first load; without a reader a late name stays
// unknown.
bool test_late_read_none()
{
    with_fake(SaveBlobLateRead::found, "x");
    CHECK(get("early").known);
    CHECK(fake.calls == 0);
    fresh();
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    CHECK(!get("stats").known);
    return true;
}

// A name first asked for while the title reads a story save is left to that
// read; when the read did not include it, it stays unknown for that load, even
// when the same load is read again or the name is asked for again.
bool test_late_read_during_read()
{
    with_fake(SaveBlobLateRead::found, "old");
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    save_blob_state::read_begins();
    Got got = get("stats");
    CHECK(fake.calls == 0 && got.generation == 1u && !got.known);
    CHECK(!save_blob_state::loaded("SARC0001", {}, 110000u));
    got = get("stats");
    CHECK(fake.calls == 0 && got.generation == 1u && !got.known);
    CHECK(set("stats", 1u, "x") == SaveBlobStatus::stale);
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "s"}}, 300000u));
    got = get("stats");
    CHECK(fake.calls == 0 && got.known && got.data == "s");
    return true;
}

// A set before any get of the name reads it late too: the set then takes the
// loaded save's place.
bool test_late_read_set_first()
{
    with_fake(SaveBlobLateRead::found, "loaded");
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    CHECK(set("stats", 1u, "mine") == SaveBlobStatus::ok);
    CHECK(fake.calls == 1);
    const Got got = get("stats");
    CHECK(got.known && got.data == "mine");
    return true;
}

// A loaded story, then a new game that never reads a save: the old blob is
// gone, a late read of that container cannot bring it back, and the next
// save writes none of it.
bool test_new_game_drops_loaded_blobs()
{
    with_fake(SaveBlobLateRead::found, "old-bank");
    CHECK(save_blob_state::loaded("SARC0002", {{"Banka Modu", "old-bank"}}, 100000u));
    Got got = get("Banka Modu");
    CHECK(got.generation == 1u && got.known && got.present && got.data == "old-bank");
    const int reads_before = fake.calls;

    const std::uint64_t generation = save_blob_state::reset_for_new_game();
    CHECK(generation == 2u);
    got = get("Banka Modu");
    CHECK(got.status == SaveBlobStatus::ok && got.generation == 2u && got.known && !got.present &&
          got.data.empty());
    CHECK(fake.calls == reads_before);

    fake.result = SaveBlobLateRead::found;
    fake.data = "resurrected";
    const Got fresh_name = get("Other Mod");
    CHECK(fake.calls == reads_before && fresh_name.generation == 2u && fresh_name.known &&
          !fresh_name.present && fresh_name.data.empty());

    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty());
    CHECK(erase.size() == 2u);

    CHECK(set("Banka Modu", 1u, "stale") == SaveBlobStatus::stale);
    CHECK(set("Banka Modu", 2u, "new-bank") == SaveBlobStatus::ok);
    write.clear();
    erase.clear();
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write["Banka Modu"] == "new-bank");
    CHECK(write.count("old-bank") == 0u);

    // A real load after that still starts another generation and does not
    // treat the new game as the same read of SARC0002.
    CHECK(save_blob_state::loaded("SARC0002", {{"Banka Modu", "from-disk"}}, 120000u));
    got = get("Banka Modu");
    CHECK(got.generation == 3u && got.data == "from-disk");
    return true;
}

bool test_not_installed()
{
    CHECK(!save_blob_installed());
#ifndef _WIN32
    CHECK(install_save_blob(0u, nullptr) != nullptr);
#endif
    return true;
}

#ifdef _WIN32

// A title image with one import descriptor: LoadLibraryExA and GetProcAddress.
// Until `bind` runs the two slots hold what an unbound import holds, the
// address (RVA) of the import's name.
struct FakeTitle {
    static constexpr std::uint32_t size = 0x1000u;
    static constexpr std::uint32_t descriptors = 0x400u;
    static constexpr std::uint32_t lookup = 0x500u;
    static constexpr std::uint32_t slots = 0x540u;
    static constexpr std::uint32_t dll_name = 0x600u;
    static constexpr std::uint32_t load_name = 0x620u;
    static constexpr std::uint32_t proc_name = 0x640u;

    alignas(16) std::uint8_t bytes[size]{};

    template <typename T>
    T& at(std::uint32_t rva)
    {
        return *reinterpret_cast<T*>(bytes + rva);
    }

    FakeTitle()
    {
        auto& dos = at<IMAGE_DOS_HEADER>(0u);
        dos.e_magic = IMAGE_DOS_SIGNATURE;
        dos.e_lfanew = 0x80;
        auto& nt = at<IMAGE_NT_HEADERS64>(0x80u);
        nt.Signature = IMAGE_NT_SIGNATURE;
        nt.OptionalHeader.SizeOfImage = size;
        auto& dir = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        dir.VirtualAddress = descriptors;
        dir.Size = 2u * sizeof(IMAGE_IMPORT_DESCRIPTOR);
        auto& desc = at<IMAGE_IMPORT_DESCRIPTOR>(descriptors);
        desc.OriginalFirstThunk = lookup;
        desc.Name = dll_name;
        desc.FirstThunk = slots;
        std::memcpy(bytes + dll_name, "KERNEL32.dll", 13u);
        std::memcpy(bytes + load_name + 2u, "LoadLibraryExA", 15u);
        std::memcpy(bytes + proc_name + 2u, "GetProcAddress", 15u);
        for (const std::uint32_t table : {lookup, slots}) {
            at<std::uint64_t>(table) = load_name;
            at<std::uint64_t>(table + 8u) = proc_name;
        }
    }

    std::uint64_t base() const { return reinterpret_cast<std::uintptr_t>(bytes); }

    void bind(void* load, void* proc)
    {
        // The slot the install reads second goes in first, so a reader that
        // took one bound slot alone would still see the other unbound.
        InterlockedExchangePointer(&at<void*>(slots + 8u), proc);
        InterlockedExchangePointer(&at<void*>(slots), load);
    }
};

std::atomic<int> g_title_loads{0};
std::string g_title_loaded;

void* __stdcall title_load(const char* name, void*, DWORD)
{
    ++g_title_loads;
    g_title_loaded = name ? name : "";
    return nullptr; // no runtime here: the install stops with a message
}

void* __stdcall title_proc(void*, const char*)
{
    return nullptr;
}

// An import the runner has not bound yet is waited for, never called.
bool test_unbound_imports()
{
    g_title_loads = 0;
    {
        FakeTitle title;
        const char* refused = install_save_blob(title.base(), nullptr, 60u);
        CHECK(refused != nullptr);
        CHECK(std::strstr(refused, "not bound") != nullptr);
        CHECK(g_title_loads == 0);
        CHECK(!save_blob_installed());
    }
    {
        // Bound while the install waits: it goes on from there.
        FakeTitle title;
        std::thread binder([&title] {
            Sleep(80u);
            title.bind(reinterpret_cast<void*>(&title_load), reinterpret_cast<void*>(&title_proc));
        });
        const char* refused = install_save_blob(title.base(), nullptr, 10000u);
        binder.join();
        CHECK(refused != nullptr);
        CHECK(std::strstr(refused, "xgameruntime.dll did not load") != nullptr);
        CHECK(g_title_loads == 1 && g_title_loaded == "xgameruntime.dll");
    }
    {
        // Bound before the install starts: no wait.
        FakeTitle title;
        title.bind(reinterpret_cast<void*>(&title_load), reinterpret_cast<void*>(&title_proc));
        const ULONGLONG start = GetTickCount64();
        const char* refused = install_save_blob(title.base(), nullptr, 10000u);
        CHECK(refused != nullptr && std::strstr(refused, "xgameruntime.dll did not load") != nullptr);
        CHECK(g_title_loads == 2);
        CHECK(GetTickCount64() - start < 5000u);
    }
    return true;
}

// Fake xgameruntime.dll game-save vtable used to verify read_async reads
// registered blobs BEFORE dispatching g_read_async (so immediate completion
// closing the container never races/UAFs), aborts cleanly on failure, and is a
// pure no-op when no scripts have registered save blobs.
struct FakeGameSaveRuntime {
    static constexpr std::size_t kSlotCloseProvider = 0x30u / 8u;
    static constexpr std::size_t kSlotCreateContainer = 0x80u / 8u;
    static constexpr std::size_t kSlotCloseContainer = 0x88u / 8u;
    static constexpr std::size_t kSlotReadBlobs = 0xA0u / 8u;
    static constexpr std::size_t kSlotReadAsync = 0xA8u / 8u;
    static constexpr std::size_t kSlotCreateUpdate = 0xB8u / 8u;
    static constexpr std::size_t kSlotCloseUpdate = 0xC0u / 8u;
    static constexpr std::size_t kSlotWriteBlob = 0xC8u / 8u;
    static constexpr std::size_t kSlotDeleteBlob = 0xD0u / 8u;
    static constexpr std::size_t kSlotSubmitAsync = 0xE0u / 8u;

    struct Container {
        std::string name;
        bool open = true;
    };
    struct Update {
        Container* container = nullptr;
    };

    void* vtable[32]{};
    void** obj_vtable = vtable;
    std::map<std::string, std::string> stored_blobs;
    bool close_inside_read_async = false;
    std::int32_t read_async_hr = 0;
    int read_blobs_calls = 0;
    int write_blob_non_data_calls = 0;
    int delete_blob_calls = 0;
    bool read_after_close = false;
};

FakeGameSaveRuntime* g_fake_gs = nullptr;

void __stdcall fake_gs_close_provider(void*, void*) {}

std::int32_t __stdcall fake_gs_create_container(void*, void*, const char* name, void** out)
{
    auto* c = new FakeGameSaveRuntime::Container{name ? name : "", true};
    *out = c;
    return 0;
}

void __stdcall fake_gs_close_container(void*, void* container)
{
    auto* c = static_cast<FakeGameSaveRuntime::Container*>(container);
    if (c)
        c->open = false;
}

std::int32_t __stdcall fake_gs_read_blobs(void*, void* container, const char* const* names,
                                          std::uint32_t* count, std::size_t size,
                                          std::uint8_t* out)
{
    ++g_fake_gs->read_blobs_calls;
    auto* c = static_cast<FakeGameSaveRuntime::Container*>(container);
    if (!c || !c->open) {
        g_fake_gs->read_after_close = true;
        return static_cast<std::int32_t>(0x80070006u); // E_HANDLE
    }
    if (!names || !count || *count != 1u || !names[0])
        return static_cast<std::int32_t>(0x80070057u);
    const auto it = g_fake_gs->stored_blobs.find(names[0]);
    if (it == g_fake_gs->stored_blobs.end())
        return static_cast<std::int32_t>(0x80830008u); // E_GS_BLOB_NOT_FOUND
    if (size < 24u + it->second.size())
        return static_cast<std::int32_t>(0x8007007Au);
    std::memset(out, 0, 24u);
    std::uint8_t* payload = out + 24u;
    std::memcpy(payload, it->second.data(), it->second.size());
    const std::uint32_t len = static_cast<std::uint32_t>(it->second.size());
    std::memcpy(out + 8u, &len, sizeof(len));
    std::memcpy(out + 16u, &payload, sizeof(payload));
    *count = 1u;
    return 0;
}

std::int32_t __stdcall fake_gs_read_async(void* self, void* container, const char* const*,
                                          std::uint32_t, void*)
{
    if (g_fake_gs->close_inside_read_async) {
        using CloseFn = void(__stdcall*)(void*, void*);
        auto close_fn = reinterpret_cast<CloseFn>(
            g_fake_gs->vtable[FakeGameSaveRuntime::kSlotCloseContainer]);
        close_fn(self, container);
    }
    return g_fake_gs->read_async_hr;
}

std::int32_t __stdcall fake_gs_create_update(void*, void* container, const char*, void** out)
{
    auto* u = new FakeGameSaveRuntime::Update{static_cast<FakeGameSaveRuntime::Container*>(container)};
    *out = u;
    return 0;
}

void __stdcall fake_gs_close_update(void*, void* update)
{
    delete static_cast<FakeGameSaveRuntime::Update*>(update);
}

std::int32_t __stdcall fake_gs_write_blob(void*, void*, const char* blob, const std::uint8_t*,
                                          std::size_t)
{
    if (!blob || std::strcmp(blob, "Save Game Data") != 0)
        ++g_fake_gs->write_blob_non_data_calls;
    return 0;
}

std::int32_t __stdcall fake_gs_delete_blob(void*, void*, const char*)
{
    ++g_fake_gs->delete_blob_calls;
    return 0;
}

std::int32_t __stdcall fake_gs_submit_async(void*, void*, void*)
{
    return 0;
}

std::int32_t __stdcall fake_gs_query_api_impl(const GUID*, const GUID*, void** out)
{
    *out = &g_fake_gs->obj_vtable;
    return 0;
}

void* __stdcall fake_gs_load(const char*, void*, DWORD)
{
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x12340000u));
}

void* __stdcall fake_gs_proc(void*, const char* name)
{
    if (name && std::strcmp(name, "QueryApiImpl") == 0)
        return reinterpret_cast<void*>(&fake_gs_query_api_impl);
    return nullptr;
}

bool test_read_async_ordering_and_empty_noop()
{
    FakeGameSaveRuntime rt{};
    rt.vtable[FakeGameSaveRuntime::kSlotCloseProvider] = reinterpret_cast<void*>(&fake_gs_close_provider);
    rt.vtable[FakeGameSaveRuntime::kSlotCreateContainer] = reinterpret_cast<void*>(&fake_gs_create_container);
    rt.vtable[FakeGameSaveRuntime::kSlotCloseContainer] = reinterpret_cast<void*>(&fake_gs_close_container);
    rt.vtable[FakeGameSaveRuntime::kSlotReadBlobs] = reinterpret_cast<void*>(&fake_gs_read_blobs);
    rt.vtable[FakeGameSaveRuntime::kSlotReadAsync] = reinterpret_cast<void*>(&fake_gs_read_async);
    rt.vtable[FakeGameSaveRuntime::kSlotCreateUpdate] = reinterpret_cast<void*>(&fake_gs_create_update);
    rt.vtable[FakeGameSaveRuntime::kSlotCloseUpdate] = reinterpret_cast<void*>(&fake_gs_close_update);
    rt.vtable[FakeGameSaveRuntime::kSlotWriteBlob] = reinterpret_cast<void*>(&fake_gs_write_blob);
    rt.vtable[FakeGameSaveRuntime::kSlotDeleteBlob] = reinterpret_cast<void*>(&fake_gs_delete_blob);
    rt.vtable[FakeGameSaveRuntime::kSlotSubmitAsync] = reinterpret_cast<void*>(&fake_gs_submit_async);
    g_fake_gs = &rt;

    FakeTitle title;
    title.bind(reinterpret_cast<void*>(&fake_gs_load), reinterpret_cast<void*>(&fake_gs_proc));
    const char* err = install_save_blob(title.base(), nullptr, 1000u);
    CHECK(err == nullptr);
    CHECK(save_blob_installed());

    using CreateContainerFn = std::int32_t(__stdcall*)(void*, void*, const char*, void**);
    using CloseContainerFn = void(__stdcall*)(void*, void*);
    using ReadAsyncFn = std::int32_t(__stdcall*)(void*, void*, const char* const*, std::uint32_t, void*);
    using CreateUpdateFn = std::int32_t(__stdcall*)(void*, void*, const char*, void**);
    using CloseUpdateFn = void(__stdcall*)(void*, void*);
    using WriteBlobFn = std::int32_t(__stdcall*)(void*, void*, const char*, const std::uint8_t*, std::size_t);
    using SubmitAsyncFn = std::int32_t(__stdcall*)(void*, void*, void*);

    auto create_c = reinterpret_cast<CreateContainerFn>(rt.vtable[FakeGameSaveRuntime::kSlotCreateContainer]);
    auto close_c = reinterpret_cast<CloseContainerFn>(rt.vtable[FakeGameSaveRuntime::kSlotCloseContainer]);
    auto read_a = reinterpret_cast<ReadAsyncFn>(rt.vtable[FakeGameSaveRuntime::kSlotReadAsync]);
    auto create_u = reinterpret_cast<CreateUpdateFn>(rt.vtable[FakeGameSaveRuntime::kSlotCreateUpdate]);
    auto close_u = reinterpret_cast<CloseUpdateFn>(rt.vtable[FakeGameSaveRuntime::kSlotCloseUpdate]);
    auto write_b = reinterpret_cast<WriteBlobFn>(rt.vtable[FakeGameSaveRuntime::kSlotWriteBlob]);
    auto submit_a = reinterpret_cast<SubmitAsyncFn>(rt.vtable[FakeGameSaveRuntime::kSlotSubmitAsync]);
    void* const obj = &rt.obj_vtable;
    void* const provider = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xCAFE0001u));
    const char* data_names[] = {"Save Game Data"};

    // 1. No registered blobs -> zero extra read/write/delete calls on load and save.
    save_blob_state::reset();
    void* c1 = nullptr;
    CHECK(create_c(obj, provider, "SARC0001", &c1) == 0 && c1 != nullptr);
    CHECK(read_a(obj, c1, data_names, 1u, nullptr) == 0);
    void* u1 = nullptr;
    CHECK(create_u(obj, c1, "Story", &u1) == 0 && u1 != nullptr);
    const std::uint8_t dummy = 1u;
    CHECK(write_b(obj, u1, "Save Game Data", &dummy, 1u) == 0);
    CHECK(submit_a(obj, u1, nullptr) == 0);
    close_u(obj, u1);
    close_c(obj, c1);
    delete static_cast<FakeGameSaveRuntime::Container*>(c1);
    CHECK(rt.read_blobs_calls == 0);
    CHECK(rt.write_blob_non_data_calls == 0);
    CHECK(rt.delete_blob_calls == 0);

    // 2. Registered blob + synchronous completion closing container inside g_read_async:
    //    detour must read BEFORE g_read_async while container is still live.
    save_blob_state::reset();
    CHECK(get("mod_a").status == SaveBlobStatus::ok);
    rt.stored_blobs["mod_a"] = "payload-a";
    rt.close_inside_read_async = true;
    rt.read_async_hr = 0;
    void* c2 = nullptr;
    CHECK(create_c(obj, provider, "SARC0002", &c2) == 0 && c2 != nullptr);
    CHECK(read_a(obj, c2, data_names, 1u, nullptr) == 0);
    CHECK(!rt.read_after_close);
    CHECK(rt.read_blobs_calls == 1);
    const Got got = get("mod_a");
    CHECK(got.known && got.present && got.data == "payload-a" && got.generation == 1u);
    delete static_cast<FakeGameSaveRuntime::Container*>(c2);

    // 3. Failed g_read_async must abort reading without advancing generation.
    rt.close_inside_read_async = false;
    rt.read_async_hr = static_cast<std::int32_t>(0x80004005u); // E_FAIL
    void* c3 = nullptr;
    CHECK(create_c(obj, provider, "SARC0003", &c3) == 0 && c3 != nullptr);
    CHECK(read_a(obj, c3, data_names, 1u, nullptr) < 0);
    CHECK(get("mod_a").generation == 1u);
    CHECK(set("mod_a", 1u, "writable-after-abort") == SaveBlobStatus::ok);
    close_c(obj, c3);
    delete static_cast<FakeGameSaveRuntime::Container*>(c3);

    g_fake_gs = nullptr;
    return true;
}

#endif

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"names", test_names},
        {"load_set_save", test_load_set_save},
        {"late_name", test_late_name},
        {"name_during_read", test_name_during_read},
        {"failed_read", test_failed_read},
        {"set_during_read", test_set_during_read},
        {"late_read_found", test_late_read_found},
        {"late_read_absent", test_late_read_absent},
        {"late_read_failed", test_late_read_failed},
        {"late_read_none", test_late_read_none},
        {"late_read_during_read", test_late_read_during_read},
        {"late_read_set_first", test_late_read_set_first},
        {"new_game_drops_loaded_blobs", test_new_game_drops_loaded_blobs},
        {"not_installed", test_not_installed},
#ifdef _WIN32
        {"unbound_imports", test_unbound_imports},
        {"read_async_ordering_and_empty_noop", test_read_async_ordering_and_empty_noop},
#endif
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", test.name);
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
