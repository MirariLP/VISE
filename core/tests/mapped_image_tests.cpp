#include "core_test_paths.hpp"
#include <vise/process_scanner.hpp>
#include <array>
#include <cstdio>
#include <cstring>
#include <windows.h>

int main()
{
    constexpr std::size_t size = 0x10000;
    auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!base) return 1;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 128;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + 128);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.TimeDateStamp = 1234;
    nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(size);
    vise::core::Profile profile{};
    profile.pe_image_size = static_cast<uint32_t>(size);
    profile.coff_timestamp = 1234;
    const auto matches = [&](const void* ptr, uint64_t bytes) {
        return vise::core::match_mapped_pe_for_profile(ptr, bytes, profile).has_value();
    };
    bool ok = matches(base, size) && !matches(nullptr, size) && !matches(base, size - 1) &&
              !matches(reinterpret_cast<void*>(1), size) && !matches(base, UINT64_MAX);
    nt->FileHeader.TimeDateStamp = 4321;
    ok = ok && !matches(base, size);
    nt->FileHeader.TimeDateStamp = 1234;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    ok = ok && !matches(base, size);
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    dos->e_lfanew = 0x7fffffff;
    ok = ok && !matches(base, size);
    dos->e_lfanew = 128;
    DWORD previous = 0;
    VirtualProtect(base, size, PAGE_NOACCESS, &previous);
    ok = ok && !matches(base, size);
    VirtualFree(base, 0, MEM_RELEASE);
    ok = ok && !matches(base, size);

    // HUSTLER2 native-mode wrapper: appends .pcdata + .pctext sections, increasing
    // SizeOfImage while preserving COFF TimeDateStamp and storing original SizeOfImage
    // in .pcdata's Kept header ("HUSTLER2" at +0, original SizeOfImage at +48).
    constexpr std::size_t orig_size = 0x10000;
    constexpr std::size_t wrapped_size = 0x14000;
    auto* wrapped = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, wrapped_size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!wrapped) return 1;
    auto* wdos = reinterpret_cast<IMAGE_DOS_HEADER*>(wrapped);
    wdos->e_magic = IMAGE_DOS_SIGNATURE;
    wdos->e_lfanew = 128;
    auto* wnt = reinterpret_cast<IMAGE_NT_HEADERS64*>(wrapped + 128);
    wnt->Signature = IMAGE_NT_SIGNATURE;
    wnt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    wnt->FileHeader.NumberOfSections = 2;
    wnt->FileHeader.TimeDateStamp = 0x6AF783D4u;
    wnt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
    wnt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    wnt->OptionalHeader.SizeOfImage = static_cast<DWORD>(wrapped_size);

    auto* sections = reinterpret_cast<IMAGE_SECTION_HEADER*>(
        wrapped + 128 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + sizeof(IMAGE_OPTIONAL_HEADER64));
    std::memcpy(sections[0].Name, ".pcdata\0", 8);
    sections[0].VirtualAddress = static_cast<DWORD>(orig_size);
    sections[0].Misc.VirtualSize = 0x2000;
    std::memcpy(sections[1].Name, ".pctext\0", 8);
    sections[1].VirtualAddress = static_cast<DWORD>(orig_size + 0x2000);
    sections[1].Misc.VirtualSize = 0x1000;

    vise::core::Profile native_profile{};
    native_profile.pe_image_size = static_cast<uint32_t>(orig_size);
    native_profile.coff_timestamp = 0x6AF783D4u;

    // Without HUSTLER2 magic or script_tick prologue, oversized PE must be rejected.
    ok = ok && !vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();

    // Write valid HUSTLER2 Kept header with matching original SizeOfImage.
    unsigned char* pcdata = wrapped + orig_size;
    std::memcpy(pcdata, "HUSTLER2", 8);
    const uint32_t kept_size = static_cast<uint32_t>(orig_size);
    std::memcpy(pcdata + 48, &kept_size, sizeof(kept_size));
    const auto matched_hustler = vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile);
    ok = ok && matched_hustler.has_value() && matched_hustler->identity.image_size == wrapped_size;

    // find_mapped_pe_for_profile must also discover the HUSTLER2 image in-process.
    const auto found_hustler = vise::core::find_mapped_pe_for_profile(native_profile);
    ok = ok && found_hustler.has_value() &&
         found_hustler->base_address == reinterpret_cast<std::uintptr_t>(wrapped);

    // Mismatched original SizeOfImage inside Kept header must be rejected.
    const uint32_t wrong_kept_size = static_cast<uint32_t>(orig_size + 0x1000);
    std::memcpy(pcdata + 48, &wrong_kept_size, sizeof(wrong_kept_size));
    ok = ok && !vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();

    // Non-HUSTLER2 oversized wrapper still matches if profile authenticates a live prologue.
    std::memset(pcdata, 0, 64);
    const std::array<uint8_t, 6> prologue = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57};
    std::memcpy(wrapped + 0x2000, prologue.data(), prologue.size());
    native_profile.script_tick.emplace();
    native_profile.script_tick->rva = 0x2000;
    native_profile.script_tick->prologue.assign(prologue.begin(), prologue.end());
    ok = ok && vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();

    // Bad prologue on oversized non-HUSTLER2 wrapper must be rejected.
    wrapped[0x2000] = 0xCC;
    ok = ok && !vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();

    // Small-growth (<= 64 MiB) HUSTLER2 native wrapper with modified script_tick prologue
    // must still match when the code page is executable and Kept original SizeOfImage matches.
    std::memcpy(pcdata, "HUSTLER2", 8);
    std::memcpy(pcdata + 48, &kept_size, sizeof(kept_size));
    ok = ok && vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();

    // A non-executable copy of a HUSTLER2 wrapper must still be rejected.
    DWORD prev_exec = 0;
    if (!VirtualProtect(wrapped + 0x2000, 0x1000, PAGE_READONLY, &prev_exec)) return 1;
    ok = ok && !vise::core::match_mapped_pe_for_profile(wrapped, wrapped_size, native_profile).has_value();
    if (!VirtualProtect(wrapped + 0x2000, 0x1000, prev_exec, &prev_exec)) return 1;
    std::memset(pcdata, 0, 64);

    const auto parsed = vise::core::load_profile_file(std::filesystem::path(repo_profiles_dir) / "1.0.2.1.json");
    if (parsed.error != vise::core::ProfileError::none || !parsed.profile.script_tick) return 1;
    auto title = parsed.profile;
    const auto& hook = *title.script_tick;
    if (hook.prologue.empty()) return 1;
    const DWORD large = title.pe_image_size + 64u * 1024u * 1024u + 0x1000u;
    auto* storage = static_cast<unsigned char*>(
        VirtualAlloc(nullptr, large, MEM_RESERVE, PAGE_NOACCESS));
    if (!storage || !VirtualAlloc(storage, wrapped_size, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return 1;
    std::memcpy(storage, wrapped, wrapped_size);
    auto* large_nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(storage + 128);
    large_nt->OptionalHeader.SizeOfImage = large;
    large_nt->FileHeader.TimeDateStamp = title.coff_timestamp;
    auto* entry = storage + hook.rva;
    if (!VirtualAlloc(entry, hook.prologue.size(), MEM_COMMIT, PAGE_EXECUTE_READWRITE)) return 1;
    ok = ok && !vise::core::match_mapped_pe_for_profile(storage, large, title);
    ok = ok && !vise::core::find_mapped_pe_for_profile(title);
    std::memcpy(entry, hook.prologue.data(), hook.prologue.size());
    ok = ok && vise::core::match_mapped_pe_for_profile(storage, large, title).has_value();
    std::memcpy(storage + orig_size, "HUSTLER2", 8);
    std::memcpy(storage + orig_size + 48, &title.pe_image_size, sizeof(title.pe_image_size));
    *entry ^= 1u;
    ok = ok && vise::core::match_mapped_pe_for_profile(storage, large, title).has_value();
    const auto found_large = vise::core::find_mapped_pe_for_profile(title);
    ok = ok && found_large && found_large->base_address == reinterpret_cast<std::uintptr_t>(storage);
    ++large_nt->FileHeader.TimeDateStamp;
    ok = ok && !vise::core::match_mapped_pe_for_profile(storage, large, title);
    ok = ok && !vise::core::find_mapped_pe_for_profile(title);
    native_profile.script_tick.reset();
    VirtualFree(storage, 0, MEM_RELEASE);

    wnt->OptionalHeader.SizeOfImage = orig_size;
    std::memmove(wrapped + 0x200, wrapped, 0x1000);
    std::memset(wrapped, 0, 0x200);
    const auto prefixed = vise::core::find_mapped_pe_for_profile(native_profile);
    ok = ok && prefixed && prefixed->base_address == reinterpret_cast<std::uintptr_t>(wrapped + 0x200);
    ++reinterpret_cast<IMAGE_NT_HEADERS64*>(wrapped + 0x280)->FileHeader.TimeDateStamp;
    ok = ok && !vise::core::find_mapped_pe_for_profile(native_profile);
    VirtualFree(wrapped, 0, MEM_RELEASE);
    std::printf("mapped image hint validation: %s\n", ok ? "ok" : "failed");
    return ok ? 0 : 1;
}
