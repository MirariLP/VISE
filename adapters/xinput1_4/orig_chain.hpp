#pragma once

// Decides whether a sibling xinput1_4_orig.dll may be chained.
// Portable on purpose: the installer and this header must agree, and the
// unit test builds without windows.h.
//
// A file is a VISE xinput proxy when it carries any of:
//   * an exported name starting with "vise_xinput_" (any case)
//   * the ASCII or UTF-16LE text "vise_xinput_", "vise_core.dll" (any case),
//     or "VISE_XINPUT" (this exact case; it also matches VISE_XINPUT_NO_BOOTSTRAP)
// Historical builds from v0.1 through v0.9 are covered by those strings even
// when they predate vise_xinput_proxy_marker. "vise_proxy_" alone is not a marker.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace vise::xinput {

inline constexpr std::uint32_t kChainUnloaded = 0u;
inline constexpr std::uint32_t kChainSystem32 = 1u;
inline constexpr std::uint32_t kChainOrig = 2u;
inline constexpr std::uint32_t kChainRefusedVise = 3u;

// Names GetProcAddress can see on any current VISE xinput1_4.dll.
// A hit after LoadLibrary means the orig is VISE and must be freed.
inline constexpr const char* kViseXInputExportNames[] = {
    "vise_xinput_proxy_marker",
    "vise_xinput_set_virtual_pad",
    "vise_xinput_get_raw_state",
    "vise_xinput_set_suppress_mask",
    "vise_xinput_get_suppress_mask",
    "vise_xinput_has_physical_pad",
    "vise_xinput_set_virtual_pad_mode",
    "vise_xinput_get_virtual_pad_mode",
    "vise_xinput_set_compat_suppress_mask",
    "vise_xinput_get_compat_suppress_mask",
    "vise_xinput_get_compat_state",
    "vise_xinput_get_chain_state",
};

inline constexpr std::size_t kViseXInputExportNameCount =
    sizeof(kViseXInputExportNames) / sizeof(kViseXInputExportNames[0]);

struct OrigCandidate {
    bool present = false;
    bool same_as_self = false;
    bool scan_failed = false; // unreadable, too large, or not proven safe
    bool vise = false;
};

// Missing orig -> System32. Self, unreadable, or any VISE image -> refuse.
// Only a proven non-VISE image is chained.
inline std::uint32_t choose_real_xinput(const OrigCandidate& candidate) noexcept
{
    if (!candidate.present) {
        return kChainSystem32;
    }
    if (candidate.same_as_self || candidate.scan_failed || candidate.vise) {
        return kChainRefusedVise;
    }
    return kChainOrig;
}

inline bool export_name_is_vise_xinput(const char* name, std::size_t length) noexcept
{
    constexpr char kPrefix[] = "vise_xinput_";
    constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1u;
    if (name == nullptr || length < kPrefixLen) {
        return false;
    }
    for (std::size_t i = 0; i < kPrefixLen; ++i) {
        unsigned char ch = static_cast<unsigned char>(name[i]);
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<unsigned char>(ch - 'A' + 'a');
        }
        if (ch != static_cast<unsigned char>(kPrefix[i])) {
            return false;
        }
    }
    return true;
}

namespace detail {

inline bool read_u16(const std::uint8_t* data, std::size_t size, std::size_t offset, std::uint16_t* out) noexcept
{
    if (out == nullptr || offset > size || (size - offset) < 2u) {
        return false;
    }
    std::uint16_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    *out = value;
    return true;
}

inline bool read_u32(const std::uint8_t* data, std::size_t size, std::size_t offset, std::uint32_t* out) noexcept
{
    if (out == nullptr || offset > size || (size - offset) < 4u) {
        return false;
    }
    std::uint32_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    *out = value;
    return true;
}

inline bool contains_bytes(
    const std::uint8_t* data,
    std::size_t size,
    const std::uint8_t* needle,
    std::size_t needle_len) noexcept
{
    if (needle == nullptr || needle_len == 0u || size < needle_len) {
        return false;
    }
    const std::size_t last = size - needle_len;
    for (std::size_t i = 0; i <= last; ++i) {
        if (std::memcmp(data + i, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

inline bool contains_ascii_ci(const std::uint8_t* data, std::size_t size, const char* literal) noexcept
{
    if (data == nullptr || literal == nullptr) {
        return false;
    }
    std::size_t needle_len = 0;
    while (literal[needle_len] != '\0') {
        ++needle_len;
    }
    if (needle_len == 0u || size < needle_len) {
        return false;
    }
    const std::size_t last = size - needle_len;
    for (std::size_t i = 0; i <= last; ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle_len; ++j) {
            unsigned char ch = data[i + j];
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<unsigned char>(ch - 'A' + 'a');
            }
            if (ch != static_cast<unsigned char>(literal[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

// UTF-16LE ASCII text. Alignment-independent so a marker split across a
// section boundary or an odd file offset still counts.
inline bool contains_utf16_ascii(
    const std::uint8_t* data,
    std::size_t size,
    const char* literal,
    bool ignore_case) noexcept
{
    if (data == nullptr || literal == nullptr) {
        return false;
    }
    std::size_t needle_len = 0;
    while (literal[needle_len] != '\0') {
        ++needle_len;
    }
    const std::size_t bytes = needle_len * 2u;
    if (needle_len == 0u || size < bytes) {
        return false;
    }
    const std::size_t last = size - bytes;
    for (std::size_t i = 0; i <= last; ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle_len; ++j) {
            unsigned char ch = data[i + (j * 2u)];
            const unsigned char hi = data[i + (j * 2u) + 1u];
            if (hi != 0u) {
                match = false;
                break;
            }
            if (ignore_case && ch >= 'A' && ch <= 'Z') {
                ch = static_cast<unsigned char>(ch - 'A' + 'a');
            }
            unsigned char expect = static_cast<unsigned char>(literal[j]);
            if (ignore_case && expect >= 'A' && expect <= 'Z') {
                expect = static_cast<unsigned char>(expect - 'A' + 'a');
            }
            if (ch != expect) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

inline bool rva_to_offset(
    std::uint32_t rva,
    const std::uint32_t* virt_addr,
    const std::uint32_t* virt_size,
    const std::uint32_t* raw_ptr,
    const std::uint32_t* raw_size,
    std::size_t section_count,
    std::uint32_t* out_offset) noexcept
{
    if (out_offset == nullptr) {
        return false;
    }
    for (std::size_t i = 0; i < section_count; ++i) {
        const std::uint32_t span = (virt_size[i] > raw_size[i]) ? virt_size[i] : raw_size[i];
        if (span == 0u || rva < virt_addr[i]) {
            continue;
        }
        const std::uint32_t delta = rva - virt_addr[i];
        if (delta >= span || delta >= raw_size[i]) {
            continue;
        }
        const std::uint32_t file_off = raw_ptr[i] + delta;
        if (file_off < raw_ptr[i]) {
            continue;
        }
        *out_offset = file_off;
        return true;
    }
    return false;
}

} // namespace detail

inline bool image_has_vise_xinput_marker(const std::uint8_t* data, std::size_t size) noexcept
{
    if (data == nullptr || size == 0u) {
        return false;
    }
    static constexpr std::uint8_t kExact[] = {
        'V', 'I', 'S', 'E', '_', 'X', 'I', 'N', 'P', 'U', 'T'};
    if (detail::contains_bytes(data, size, kExact, sizeof(kExact))) {
        return true;
    }
    if (detail::contains_utf16_ascii(data, size, "VISE_XINPUT", false)) {
        return true;
    }
    if (detail::contains_ascii_ci(data, size, "vise_xinput_") ||
        detail::contains_ascii_ci(data, size, "vise_core.dll")) {
        return true;
    }
    if (detail::contains_utf16_ascii(data, size, "vise_xinput_", true) ||
        detail::contains_utf16_ascii(data, size, "vise_core.dll", true)) {
        return true;
    }
    return false;
}

inline bool image_has_vise_xinput_export(const std::uint8_t* data, std::size_t size) noexcept
{
    if (data == nullptr || size < 64u || data[0] != 'M' || data[1] != 'Z') {
        return false;
    }
    std::uint32_t e_lfanew = 0;
    if (!detail::read_u32(data, size, 60u, &e_lfanew)) {
        return false;
    }
    if (e_lfanew < 64u || static_cast<std::size_t>(e_lfanew) > size ||
        (size - static_cast<std::size_t>(e_lfanew)) < 24u) {
        return false;
    }
    static constexpr std::uint8_t kPeSig[4] = {0x50u, 0x45u, 0x00u, 0x00u};
    if (std::memcmp(data + e_lfanew, kPeSig, 4) != 0) {
        return false;
    }
    const std::size_t coff = static_cast<std::size_t>(e_lfanew) + 4u;
    std::uint16_t machine = 0;
    std::uint16_t section_count_raw = 0;
    std::uint16_t optional_size = 0;
    if (!detail::read_u16(data, size, coff, &machine) ||
        !detail::read_u16(data, size, coff + 2u, &section_count_raw) ||
        !detail::read_u16(data, size, coff + 16u, &optional_size)) {
        return false;
    }
    if (machine != 0x8664u || optional_size < 112u) {
        return false;
    }
    const std::size_t optional = coff + 20u;
    if (optional > size || (size - optional) < optional_size) {
        return false;
    }
    std::uint16_t magic = 0;
    std::uint32_t directory_count = 0;
    if (!detail::read_u16(data, size, optional, &magic) ||
        !detail::read_u32(data, size, optional + 108u, &directory_count)) {
        return false;
    }
    if (magic != 0x020Bu || directory_count < 1u || optional_size < 120u) {
        return false;
    }
    std::uint32_t export_rva = 0;
    std::uint32_t export_size = 0;
    if (!detail::read_u32(data, size, optional + 112u, &export_rva) ||
        !detail::read_u32(data, size, optional + 116u, &export_size)) {
        return false;
    }
    if (export_rva == 0u || export_size == 0u) {
        return false;
    }

    constexpr std::size_t kMaxSections = 96u;
    std::uint32_t virt_addr[kMaxSections];
    std::uint32_t virt_size[kMaxSections];
    std::uint32_t raw_ptr[kMaxSections];
    std::uint32_t raw_size[kMaxSections];
    const std::size_t section_table = optional + optional_size;
    std::size_t stored = 0;
    const std::size_t wanted = (section_count_raw < kMaxSections)
        ? static_cast<std::size_t>(section_count_raw)
        : kMaxSections;
    for (std::size_t i = 0; i < wanted; ++i) {
        const std::size_t entry = section_table + (i * 40u);
        std::uint32_t vs = 0;
        std::uint32_t va = 0;
        std::uint32_t rs = 0;
        std::uint32_t rp = 0;
        if (!detail::read_u32(data, size, entry + 8u, &vs) ||
            !detail::read_u32(data, size, entry + 12u, &va) ||
            !detail::read_u32(data, size, entry + 16u, &rs) ||
            !detail::read_u32(data, size, entry + 20u, &rp)) {
            break;
        }
        virt_size[stored] = vs;
        virt_addr[stored] = va;
        raw_size[stored] = rs;
        raw_ptr[stored] = rp;
        ++stored;
    }

    std::uint32_t export_off = 0;
    if (!detail::rva_to_offset(export_rva, virt_addr, virt_size, raw_ptr, raw_size, stored, &export_off)) {
        return false;
    }
    std::uint32_t name_count = 0;
    std::uint32_t names_rva = 0;
    if (!detail::read_u32(data, size, static_cast<std::size_t>(export_off) + 24u, &name_count) ||
        !detail::read_u32(data, size, static_cast<std::size_t>(export_off) + 32u, &names_rva)) {
        return false;
    }
    std::uint32_t names_off = 0;
    if (!detail::rva_to_offset(names_rva, virt_addr, virt_size, raw_ptr, raw_size, stored, &names_off)) {
        return false;
    }
    constexpr std::uint32_t kMaxNames = 65536u;
    if (name_count > kMaxNames) {
        name_count = kMaxNames;
    }
    for (std::uint32_t index = 0; index < name_count; ++index) {
        const std::size_t slot = static_cast<std::size_t>(names_off) + (static_cast<std::size_t>(index) * 4u);
        std::uint32_t name_rva = 0;
        if (!detail::read_u32(data, size, slot, &name_rva)) {
            break;
        }
        std::uint32_t name_off = 0;
        if (!detail::rva_to_offset(name_rva, virt_addr, virt_size, raw_ptr, raw_size, stored, &name_off)) {
            continue;
        }
        std::size_t cursor = name_off;
        constexpr std::size_t kMaxName = 512u;
        while (cursor < size && (cursor - static_cast<std::size_t>(name_off)) < kMaxName && data[cursor] != 0u) {
            ++cursor;
        }
        if (cursor >= size || data[cursor] != 0u) {
            continue;
        }
        const std::size_t length = cursor - static_cast<std::size_t>(name_off);
        const char* name = reinterpret_cast<const char*>(data + name_off);
        if (export_name_is_vise_xinput(name, length)) {
            return true;
        }
    }
    return false;
}

inline bool image_is_vise_xinput(const std::uint8_t* data, std::size_t size) noexcept
{
    return image_has_vise_xinput_marker(data, size) || image_has_vise_xinput_export(data, size);
}

} // namespace vise::xinput
