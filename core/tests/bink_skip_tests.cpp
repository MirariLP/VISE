#include <vise/bink_skip.hpp>
#include <vise/core_config.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line)
{
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_config_parsing()
{
    // Opt-in default is false.
    {
        const auto res = vise::core::parse_core_config("[vise]\nhide_cursor = true\n");
        CHECK(res.ok);
        CHECK(!res.config.skip_intro_videos);
    }
    // Explicit true / 1 / false / 0.
    {
        const auto res = vise::core::parse_core_config("[vise]\nskip_intro_videos = true\n");
        CHECK(res.ok);
        CHECK(res.config.skip_intro_videos);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nskip_intro_videos = 1\n");
        CHECK(res.ok);
        CHECK(res.config.skip_intro_videos);
    }
    {
        const auto res = vise::core::parse_core_config("[vise]\nskip_intro_videos = false\n");
        CHECK(res.ok);
        CHECK(!res.config.skip_intro_videos);
    }
    // Invalid value records parse error and preserves safe default (false).
    {
        const auto res = vise::core::parse_core_config("[vise]\nskip_intro_videos = banana\n");
        CHECK(!res.ok);
        CHECK(!res.config.skip_intro_videos);
    }
}

void test_skip_policy_lifecycle()
{
    using namespace vise::core;
    BinkSkipPolicy policy{};

    // Zero-frame handle never skipped.
    CHECK(!policy.should_skip(BinkMovieSummary{1920u, 1080u, 0u, false}, false));

    // Looping menu background is never skipped.
    CHECK(!policy.should_skip(BinkMovieSummary{1920u, 1080u, 300u, true}, false));

    // Pre-world splash logo (non-looping 1080p) IS skipped.
    CHECK(policy.should_skip(BinkMovieSummary{1920u, 1080u, 180u, false}, false));
    CHECK(!policy.intro_seen());

    // Pre-world 4K 450-frame intro IS skipped and latches intro_seen.
    CHECK(policy.should_skip(BinkMovieSummary{3840u, 2160u, 450u, false}, false));
    CHECK(policy.intro_seen());

    // Subsequent non-looping movies (in-world TV / commercial) are NOT skipped.
    CHECK(!policy.should_skip(BinkMovieSummary{1920u, 1080u, 450u, false}, false));
    CHECK(!policy.should_skip(BinkMovieSummary{1920u, 1080u, 4108u, false}, true));

    // Even if 4K intro was never seen, world_entered stops all skipping.
    BinkSkipPolicy fresh{};
    CHECK(!fresh.should_skip(BinkMovieSummary{1920u, 1080u, 180u, false}, true));
    CHECK(!fresh.should_skip(BinkMovieSummary{3840u, 2160u, 450u, false}, true));
    CHECK(!fresh.intro_seen());
}

void test_plane_fill_validation()
{
    using namespace vise::core;
    std::vector<BinkPlaneFill> fills;

    // Null pointers fail closed.
    CHECK(!extract_bink_plane_fills(nullptr, nullptr, fills));
    CHECK(fills.empty());

    // Build a valid 64x64 YUV420 frame buffer descriptor backed by real stack buffers.
    alignas(16) std::array<uint8_t, 64 * 64> y_buf{};
    alignas(16) std::array<uint8_t, 32 * 32> cr_buf{};
    alignas(16) std::array<uint8_t, 32 * 32> cb_buf{};

    BinkMovieHeader movie{};
    movie.width = 64u;
    movie.height = 64u;
    movie.frames = 120u;

    struct FakeFrameBuffers {
        BinkFrameBuffersHeader hdr;
        BinkFramePlaneSet sets[1];
    } fb{};
    fb.hdr.total_frames = 1;
    fb.hdr.ya_buffer_width = 64u;
    fb.hdr.ya_buffer_height = 64u;
    fb.hdr.crcb_buffer_width = 32u;
    fb.hdr.crcb_buffer_height = 32u;
    fb.sets[0].y_plane = BinkPlane{y_buf.data(), 1u, 64u};
    fb.sets[0].cr_plane = BinkPlane{cr_buf.data(), 1u, 32u};
    fb.sets[0].cb_plane = BinkPlane{cb_buf.data(), 1u, 32u};

    CHECK(extract_bink_plane_fills(&movie, reinterpret_cast<const uint8_t*>(&fb), fills));
    CHECK(fills.size() == 3u);
    if (fills.size() == 3u) {
        CHECK(fills[0].len == 64u * 64u && fills[0].value == kBinkBroadcastBlackY);
        CHECK(fills[1].len == 32u * 32u && fills[1].value == kBinkBroadcastBlackChroma);
        CHECK(fills[2].len == 32u * 32u && fills[2].value == kBinkBroadcastBlackChroma);
    }

    // Corrupt pointer below 64 KiB floor fails closed and clears `fills`.
    fb.sets[0].cr_plane.buffer = reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(0x1234u));
    CHECK(!extract_bink_plane_fills(&movie, reinterpret_cast<const uint8_t*>(&fb), fills));
    CHECK(fills.empty());

    // Restore pointer, test bad pitch (< width).
    fb.sets[0].cr_plane.buffer = cr_buf.data();
    fb.sets[0].y_plane.buffer_pitch = 32u;
    CHECK(!extract_bink_plane_fills(&movie, reinterpret_cast<const uint8_t*>(&fb), fills));
    CHECK(fills.empty());

    // Restore pitch, test excessive frame count.
    fb.sets[0].y_plane.buffer_pitch = 64u;
    fb.hdr.total_frames = 9;
    CHECK(!extract_bink_plane_fills(&movie, reinterpret_cast<const uint8_t*>(&fb), fills));
    CHECK(fills.empty());
}

void test_runner_env_conflict_detection()
{
    using namespace vise::core;
    using EnvMap = std::unordered_map<std::string, std::string>;
    auto lookup = [](void* user, const char* name, std::string& out) -> bool {
        const auto& m = *static_cast<const EnvMap*>(user);
        const auto it = m.find(name);
        if (it == m.end())
            return false;
        out = it->second;
        return true;
    };

    {
        EnvMap empty{};
        std::string matched;
        CHECK(!has_runner_bink_skip_env(lookup, &empty, &matched));
        CHECK(matched.empty());
    }
    {
        EnvMap disabled{{"LARP_SKIP_BINK", "0"}, {"LARP_SKIP_INTRO", "0"}};
        CHECK(!has_runner_bink_skip_env(lookup, &disabled));
    }
    {
        EnvMap lmb_once{{"LARP_SKIP_BINK", "1"}};
        std::string matched;
        CHECK(has_runner_bink_skip_env(lookup, &lmb_once, &matched));
        CHECK(matched == "LARP_SKIP_BINK=1");
    }
    {
        EnvMap lmb_all{{"LARP_SKIP_BINK", "all"}};
        CHECK(has_runner_bink_skip_env(lookup, &lmb_all));
    }
    {
        EnvMap intro_only{{"LARP_SKIP_INTRO", "1"}};
        std::string matched;
        CHECK(has_runner_bink_skip_env(lookup, &intro_only, &matched));
        CHECK(matched == "LARP_SKIP_INTRO=1");
    }
    {
        EnvMap victory{{"VICTORY_SKIP_BINK", "1"}};
        CHECK(has_runner_bink_skip_env(lookup, &victory));
    }
    {
        EnvMap kelvaroq{{"KELVAROQ_SKIP_BINK", "1"}};
        CHECK(has_runner_bink_skip_env(lookup, &kelvaroq));
    }
}

#ifdef _WIN32
namespace {

using BinkFn = uintptr_t(__stdcall*)(vise::core::BinkMovieHeader*, uintptr_t, uintptr_t, uintptr_t);

// Builds a clean executable trampoline stub in a dedicated VirtualAlloc block.
// When `with_bink_pe_exports` is true, populates a minimal PE64 header + Export
// Directory ("Bink2Scarlett.dll") at offset 0 so the block models a valid
// manually-mapped Bink2 DLL; when false, it models an unverified private-memory
// interceptor stub allocation that Layer 2 must yield to.
struct StubPage {
    static constexpr size_t kImageSize = 8192u;
    static constexpr size_t kCodeStart = 0x1000u;

    uint8_t* mem = nullptr;
    size_t used = 0;

    explicit StubPage(bool with_bink_pe_exports = false)
    {
        mem = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, kImageSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (mem) {
            std::memset(mem, 0, kImageSize);
            used = with_bink_pe_exports ? kCodeStart : 0u;
        }
    }
    ~StubPage()
    {
        if (mem)
            VirtualFree(mem, 0u, MEM_RELEASE);
    }

    // Emits x64:
    //   53                            push rbx            (clean non-hooked prologue!)
    //   48 B8 <counter_ptr>           mov rax, counter_ptr
    //   FF 00                         inc dword ptr [rax]
    //   48 B8 <ret_val>               mov rax, ret_val
    //   5B                            pop rbx
    //   C3                            ret
    void* emit(uint32_t* counter, uintptr_t ret_val)
    {
        uint8_t* p = mem + used;
        size_t o = 0;
        p[o++] = 0x53u; // push rbx
        p[o++] = 0x48u;
        p[o++] = 0xB8u;
        const auto caddr = reinterpret_cast<uintptr_t>(counter);
        std::memcpy(p + o, &caddr, 8u);
        o += 8u;
        p[o++] = 0xFFu;
        p[o++] = 0x00u; // inc dword ptr [rax]
        p[o++] = 0x48u;
        p[o++] = 0xB8u;
        std::memcpy(p + o, &ret_val, 8u);
        o += 8u;
        p[o++] = 0x5Bu; // pop rbx
        p[o++] = 0xC3u; // ret
        used += 32u;
        return p;
    }

    void write_bink_export_directory(const std::array<const char*, 4>& names,
                                     const std::array<void*, 4>& addrs)
    {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mem);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(mem + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(kImageSize);

        constexpr uint32_t kExpRva = 0x0400u;
        constexpr uint32_t kDllNameRva = 0x0440u;
        constexpr uint32_t kFuncsRva = 0x0480u;
        constexpr uint32_t kNamesRva = 0x04C0u;
        constexpr uint32_t kOrdsRva = 0x0500u;
        uint32_t str_cur = 0x0540u;

        std::memcpy(mem + kDllNameRva, "Bink2Scarlett.dll", 18u);

        auto* exp = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(mem + kExpRva);
        exp->Name = kDllNameRva;
        exp->Base = 1u;
        exp->NumberOfFunctions = 4u;
        exp->NumberOfNames = 4u;
        exp->AddressOfFunctions = kFuncsRva;
        exp->AddressOfNames = kNamesRva;
        exp->AddressOfNameOrdinals = kOrdsRva;

        auto* funcs = reinterpret_cast<uint32_t*>(mem + kFuncsRva);
        auto* name_rvas = reinterpret_cast<uint32_t*>(mem + kNamesRva);
        auto* ords = reinterpret_cast<uint16_t*>(mem + kOrdsRva);
        for (size_t i = 0; i < 4u; ++i) {
            funcs[i] = static_cast<uint32_t>(
                reinterpret_cast<uintptr_t>(addrs[i]) - reinterpret_cast<uintptr_t>(mem));
            const size_t nlen = std::strlen(names[i]) + 1u;
            std::memcpy(mem + str_cur, names[i], nlen);
            name_rvas[i] = str_cur;
            ords[i] = static_cast<uint16_t>(i);
            str_cur += static_cast<uint32_t>((nlen + 7u) & ~size_t{7u});
        }

        auto& exp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
        exp_dir.VirtualAddress = kExpRva;
        exp_dir.Size = str_cur - kExpRva;
    }
};

struct ScopedRunnerEnvClear {
    static constexpr std::array<const char*, 5> kVars = {{
        "LARP_SKIP_BINK",
        "VICTORY_SKIP_BINK",
        "KELVAROQ_SKIP_BINK",
        "LARP_SKIP_INTRO",
        "KELVAROQ_SKIP_INTRO",
    }};

    struct Saved {
        const char* name = nullptr;
        bool existed = false;
        std::string value;
    };
    std::array<Saved, 5> saved{};

    ScopedRunnerEnvClear()
    {
        for (size_t i = 0; i < kVars.size(); ++i) {
            saved[i].name = kVars[i];
            char buf[512]{};
            const DWORD n = GetEnvironmentVariableA(kVars[i], buf, static_cast<DWORD>(sizeof(buf)));
            if (n > 0u && n < sizeof(buf)) {
                saved[i].existed = true;
                saved[i].value.assign(buf, n);
            }
            SetEnvironmentVariableA(kVars[i], nullptr);
        }
    }

    ~ScopedRunnerEnvClear()
    {
        for (const auto& s : saved) {
            SetEnvironmentVariableA(s.name, s.existed ? s.value.c_str() : nullptr);
        }
    }
};

struct SyntheticPe {
    std::vector<uint8_t> image;
    void** iat = nullptr;

    void build(bool shifted_to_terminator, const std::array<void*, 4>& targets)
    {
        image.assign(0x4000u, 0u);
        auto* base = image.data();

        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        dos->e_magic = IMAGE_DOS_SIGNATURE;
        dos->e_lfanew = 0x80;

        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + 0x80);
        nt->Signature = IMAGE_NT_SIGNATURE;
        nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
        nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image.size());

        // Place 2 descriptors (kernel32.dll + Bink2Scarlett.dll) + null terminator at 0x1000.
        constexpr uint32_t kDescBase = 0x1000u;
        constexpr uint32_t kNameK32 = 0x1200u;
        constexpr uint32_t kNameBink = 0x1240u;
        constexpr uint32_t kIltBink = 0x1400u;
        constexpr uint32_t kIatBink = 0x1500u;
        constexpr uint32_t kIbnBase = 0x1600u;
        constexpr uint32_t kDummyIlt = 0x1800u;
        constexpr uint32_t kDummyIat = 0x1820u;

        std::memcpy(base + kNameK32, "kernel32.dll", 13u);
        std::memcpy(base + kNameBink, "Bink2Scarlett.dll", 18u);

        auto* descs = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + kDescBase);
        descs[0].OriginalFirstThunk = kDummyIlt;
        descs[0].Name = kNameK32;
        descs[0].FirstThunk = kDummyIat;

        descs[1].OriginalFirstThunk = kIltBink;
        descs[1].Name = kNameBink;
        descs[1].FirstThunk = kIatBink;
        // descs[2] is all zeroes (null terminator).

        const char* names[4] = {
            "BinkClose",
            "BinkWait",
            "BinkDoFrameAsyncMulti",
            "BinkRegisterFrameBuffers",
        };
        auto* ilt = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + kIltBink);
        iat = reinterpret_cast<void**>(base + kIatBink);
        uint32_t ibn_cur = kIbnBase;
        for (size_t i = 0; i < 4u; ++i) {
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + ibn_cur);
            ibn->Hint = 0;
            const size_t nlen = std::strlen(names[i]) + 1u;
            std::memcpy(ibn->Name, names[i], nlen);
            ilt[i].u1.AddressOfData = ibn_cur;
            iat[i] = targets[i];
            ibn_cur += static_cast<uint32_t>((2u + nlen + 7u) & ~size_t{7u});
        }

        auto& imp_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (shifted_to_terminator) {
            imp_dir.VirtualAddress = kDescBase + 2u * sizeof(IMAGE_IMPORT_DESCRIPTOR);
            imp_dir.Size = sizeof(IMAGE_IMPORT_DESCRIPTOR);
        } else {
            imp_dir.VirtualAddress = kDescBase;
            imp_dir.Size = 3u * sizeof(IMAGE_IMPORT_DESCRIPTOR);
        }
    }
};

uintptr_t __stdcall host_exe_dummy(vise::core::BinkMovieHeader*, uintptr_t, uintptr_t, uintptr_t)
{
    return 0u;
}

void test_end_to_end_iat_install_and_conflict_yields()
{
    using namespace vise::core;

    ScopedRunnerEnvClear env_clear;

    StubPage stubs(/*with_bink_pe_exports=*/true);
    CHECK(stubs.mem != nullptr);
    if (!stubs.mem)
        return;

    uint32_t close_calls = 0;
    uint32_t wait_calls = 0;
    uint32_t async_calls = 0;
    uint32_t reg_calls = 0;

    const std::array<const char*, 4> export_names = {{
        "BinkClose",
        "BinkWait",
        "BinkDoFrameAsyncMulti",
        "BinkRegisterFrameBuffers",
    }};
    const std::array<void*, 4> orig_targets = {{
        stubs.emit(&close_calls, 0u),
        stubs.emit(&wait_calls, 77u),
        stubs.emit(&async_calls, 88u),
        stubs.emit(&reg_calls, 99u),
    }};
    stubs.write_bink_export_directory(export_names, orig_targets);

    // 1. Test larp-loader / kelvaroq-loader shifted-to-terminator PE image!
    SyntheticPe pe;
    pe.build(/*shifted_to_terminator=*/true, orig_targets);

    BinkSkipGuard guard;
    const auto rep = guard.install(reinterpret_cast<uintptr_t>(pe.image.data()),
                                   static_cast<uint32_t>(pe.image.size()));
    CHECK(rep.status == BinkSkipInstallStatus::installed);
    CHECK(rep.hooked_exports == 4u);
    CHECK(guard.active());
    for (size_t i = 0; i < 4u; ++i)
        CHECK(pe.iat[i] != orig_targets[i]);

    auto call_close = reinterpret_cast<BinkFn>(pe.iat[0]);
    auto call_wait = reinterpret_cast<BinkFn>(pe.iat[1]);
    auto call_async = reinterpret_cast<BinkFn>(pe.iat[2]);
    auto call_reg = reinterpret_cast<BinkFn>(pe.iat[3]);

    // 1a. Startup splash logo (non-looping 1080p) -> skipped + planes filled broadcast black!
    alignas(16) std::array<uint8_t, 64 * 64> y_buf{};
    alignas(16) std::array<uint8_t, 32 * 32> cr_buf{};
    alignas(16) std::array<uint8_t, 32 * 32> cb_buf{};
    BinkMovieHeader splash{};
    splash.width = 64u;
    splash.height = 64u;
    splash.frames = 180u;
    splash.frame_num = 1u;
    struct {
        BinkFrameBuffersHeader hdr;
        BinkFramePlaneSet sets[1];
    } fb{};
    fb.hdr.total_frames = 1;
    fb.hdr.ya_buffer_width = 64u;
    fb.hdr.ya_buffer_height = 64u;
    fb.hdr.crcb_buffer_width = 32u;
    fb.hdr.crcb_buffer_height = 32u;
    fb.sets[0].y_plane = BinkPlane{y_buf.data(), 1u, 64u};
    fb.sets[0].cr_plane = BinkPlane{cr_buf.data(), 1u, 32u};
    fb.sets[0].cb_plane = BinkPlane{cb_buf.data(), 1u, 32u};

    CHECK(call_reg(&splash, reinterpret_cast<uintptr_t>(&fb), 0u, 0u) == 99u);
    CHECK(reg_calls == 1u);
    CHECK(call_wait(&splash, 0u, 0u, 0u) == 0u);
    CHECK(wait_calls == 0u); // original skipped!
    CHECK(splash.frame_num == 180u && splash.last_frame_num == 180u);
    CHECK(y_buf[0] == kBinkBroadcastBlackY && y_buf.back() == kBinkBroadcastBlackY);
    CHECK(cr_buf[0] == kBinkBroadcastBlackChroma && cb_buf[0] == kBinkBroadcastBlackChroma);
    CHECK(call_async(&splash, 0u, 0u, 0u) == 1u);
    CHECK(async_calls == 0u);
    CHECK(call_close(&splash, 0u, 0u, 0u) == 0u);
    CHECK(close_calls == 1u);

    // 1b. Looping menu background -> NOT skipped!
    BinkMovieHeader menu_bg{};
    menu_bg.width = 1920u;
    menu_bg.height = 1080u;
    menu_bg.frames = 300u;
    menu_bg.frame_num = 1u;
    menu_bg.open_flags = kBinkOpenFlagWillLoop;
    CHECK(call_wait(&menu_bg, 0u, 0u, 0u) == 77u);
    CHECK(wait_calls == 1u);
    CHECK(menu_bg.frame_num == 1u);
    CHECK(call_close(&menu_bg, 0u, 0u, 0u) == 0u);

    // 1c. Startup 4K intro -> skipped + latches intro_seen!
    BinkMovieHeader intro{};
    intro.width = kBinkIntroWidth;
    intro.height = kBinkIntroHeight;
    intro.frames = kBinkIntroFrames;
    intro.frame_num = 1u;
    CHECK(call_wait(&intro, 0u, 0u, 0u) == 0u);
    CHECK(wait_calls == 1u);
    CHECK(intro.frame_num == kBinkIntroFrames);
    CHECK(call_close(&intro, 0u, 0u, 0u) == 0u);

    // 1d. Post-intro TV broadcast -> NOT skipped!
    BinkMovieHeader tv{};
    tv.width = 1920u;
    tv.height = 1080u;
    tv.frames = 450u;
    tv.frame_num = 1u;
    CHECK(call_wait(&tv, 0u, 0u, 0u) == 77u);
    CHECK(wait_calls == 2u);
    CHECK(tv.frame_num == 1u);
    CHECK(call_close(&tv, 0u, 0u, 0u) == 0u);

    // Clean uninstall restores every IAT slot verbatim.
    guard.uninstall();
    CHECK(!guard.active());
    for (size_t i = 0; i < 4u; ++i)
        CHECK(pe.iat[i] == orig_targets[i]);

    // 2. Conflict yield: one IAT slot points into host EXE (simulating LMB SkipMovies).
    auto host_wrapped = orig_targets;
    host_wrapped[1] = reinterpret_cast<void*>(&host_exe_dummy);
    pe.build(/*shifted_to_terminator=*/true, host_wrapped);
    const auto rep_host = guard.install(reinterpret_cast<uintptr_t>(pe.image.data()),
                                        static_cast<uint32_t>(pe.image.size()));
    CHECK(rep_host.status == BinkSkipInstallStatus::yielded_iat_redirected);
    CHECK(!guard.active());
    for (size_t i = 0; i < 4u; ++i)
        CHECK(pe.iat[i] == host_wrapped[i]);

    // 3. Conflict yield: target prologue starts with an inline JMP rel32 (0xE9).
    uint8_t saved_byte = *static_cast<uint8_t*>(orig_targets[1]);
    *static_cast<uint8_t*>(orig_targets[1]) = 0xE9u;
    pe.build(/*shifted_to_terminator=*/false, orig_targets);
    const auto rep_inline = guard.install(reinterpret_cast<uintptr_t>(pe.image.data()),
                                          static_cast<uint32_t>(pe.image.size()));
    *static_cast<uint8_t*>(orig_targets[1]) = saved_byte;
    CHECK(rep_inline.status == BinkSkipInstallStatus::yielded_inline_hooked);
    CHECK(!guard.active());
    for (size_t i = 0; i < 4u; ++i)
        CHECK(pe.iat[i] == orig_targets[i]);

    // 4. Conflict yield: private executable VirtualAlloc stubs without Bink PE exports.
    StubPage private_stubs(/*with_bink_pe_exports=*/false);
    CHECK(private_stubs.mem != nullptr);
    if (private_stubs.mem) {
        const std::array<void*, 4> priv_targets = {{
            private_stubs.emit(&close_calls, 0u),
            private_stubs.emit(&wait_calls, 77u),
            private_stubs.emit(&async_calls, 88u),
            private_stubs.emit(&reg_calls, 99u),
        }};
        pe.build(/*shifted_to_terminator=*/true, priv_targets);
        const auto rep_priv = guard.install(reinterpret_cast<uintptr_t>(pe.image.data()),
                                            static_cast<uint32_t>(pe.image.size()));
        CHECK(rep_priv.status == BinkSkipInstallStatus::yielded_iat_redirected);
        CHECK(!guard.active());
        for (size_t i = 0; i < 4u; ++i)
            CHECK(pe.iat[i] == priv_targets[i]);
    }
}

} // namespace
#endif

void test_inline_prologue_detection()
{
    using namespace vise::core;
    // Normal x64 function prologue: push rbp; sub rsp, 0x28
    const uint8_t clean[] = {0x55, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCB};
    CHECK(!is_hooked_prologue(clean, sizeof(clean)));

    // JMP rel32 (E9)
    const uint8_t jmp_rel32[] = {0xE9, 0x10, 0x20, 0x30, 0x40, 0x90};
    CHECK(is_hooked_prologue(jmp_rel32, sizeof(jmp_rel32)));

    // JMP [RIP+0] (FF 25)
    const uint8_t jmp_rip[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    CHECK(is_hooked_prologue(jmp_rip, sizeof(jmp_rip)));

    // MOV RAX, imm64; JMP RAX
    const uint8_t mov_jmp[] = {0x48, 0xB8, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0xE0};
    CHECK(is_hooked_prologue(mov_jmp, sizeof(mov_jmp)));

    // PUSH imm32; RET
    const uint8_t push_ret[] = {0x68, 0x11, 0x22, 0x33, 0x44, 0xC3};
    CHECK(is_hooked_prologue(push_ret, sizeof(push_ret)));
}

} // namespace

int main()
{
    test_config_parsing();
    test_skip_policy_lifecycle();
    test_plane_fill_validation();
    test_runner_env_conflict_detection();
    test_inline_prologue_detection();
#ifdef _WIN32
    test_end_to_end_iat_install_and_conflict_yields();
#endif
    if (g_failures > 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
