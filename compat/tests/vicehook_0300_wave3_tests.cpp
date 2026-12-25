#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v030.h>
#include <vise/vehicle_cosmetics_natives.hpp>
#include <vise_natives.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

#define CHECK(expr)                                                                              \
    do {                                                                                         \
        if (!(expr)) {                                                                           \
            std::fprintf(stderr, "vicehook_0300_wave3_tests:%d: FAILED: %s\n", __LINE__, #expr); \
            return 1;                                                                            \
        }                                                                                        \
    } while (false)

using vise::core::NativeCallContext;

constexpr uint32_t kSlotPaint1 = 0xFDB508CBu;
constexpr uint32_t kSlotPaint2 = 0x96853611u;
constexpr uint32_t kSlotPaint3 = 0x5A3D8325u;
constexpr uint32_t kSlotPaint4Alt = 0x32A87BF6u;
constexpr uint32_t kSlotPaint5 = 0xCA4430C4u;
constexpr uint32_t kSlotSpoiler = 0x11223344u;

constexpr uint32_t kKeyThrottle = 0xEA0151DCu;
constexpr uint32_t kKeyBrake = 0x0E83633Cu;

float bits_f32(uint32_t b) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

uint32_t pack_abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 0xFFu) noexcept
{
    return static_cast<uint32_t>(r) |
           (static_cast<uint32_t>(g) << 8u) |
           (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

uint32_t compute_crc32(const uint8_t* data, size_t len) noexcept
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

uint16_t rd_u16(const uint8_t* p) noexcept
{
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u);
}

uint32_t rd_u32(const uint8_t* p) noexcept
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

uint32_t count_pe_exports(HMODULE mod) noexcept
{
    if (!mod)
        return 0u;
    const auto* base = reinterpret_cast<const uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return 0u;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return 0u;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (dir.VirtualAddress == 0u || dir.Size == 0u)
        return 0u;
    const auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + dir.VirtualAddress);
    return exp->NumberOfNames;
}

std::string wide_to_utf8(std::wstring_view ws)
{
    if (ws.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()),
                                      nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring utf8_to_wide(std::string_view s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring ws(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), ws.data(), n);
    return ws;
}

struct MockPaint {
    uint32_t hash = 0u;
    uint32_t slot_hash = 0u;
    uint32_t packed_abgr = 0u;
};

struct PedalCall {
    uint64_t veh_a = 0u;
    uint64_t veh_b = 0u;
    uint32_t key = 0u;
    float value = 0.0f;
    uint64_t extra = 0u;
};

struct Wave3Probe {
    vise::core::NativeRegistry natives;

    // Plates
    std::unordered_map<uint64_t, std::string> vehicle_plates;
    std::vector<std::string> raw_plate_writes;

    // Paints & vehicle parts
    std::vector<MockPaint> paints;
    std::unordered_map<uint32_t, uint32_t> mod_item_slots;
    std::vector<std::pair<uint64_t, uint32_t>> applied_parts;
    bool fail_add_mod = false;

    // Vehicles
    std::unordered_map<uint64_t, bool> valid_vehicles;

    // Camera view mode
    int camera_mode = 0; // 0 third, 2 first
    int clear_cam_calls = 0;
    std::vector<int> set_cam_calls;

    // Pedals
    std::vector<PedalCall> pedal_calls;

    // HUD draw text capture
    int hud_text_calls = 0;
    std::vector<std::string> hud_texts;

    // Script test flags
    bool plate_ok = false;
    bool paint_ok = false;
    bool camera_ok = false;
    bool pedal_ok = false;
    bool draw_ok = false;
    bool script_ran = false;
};

Wave3Probe* g_probe = nullptr;

int register_wave3_mock_natives(Wave3Probe& p)
{
    CHECK(p.natives.register_native(
              vise::natives::ENTITY::IS_ENTITY_A_VEHICLE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  const auto it = pr->valid_vehicles.find(ctx.arg_u64(0u));
                  ctx.set_return_u64((it != pr->valid_vehicles.end() && it->second) ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::get_vehicle_plate_text_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  ctx.set_return_i32(0);
                  auto* out = static_cast<char*>(ctx.arg_ptr(2u));
                  const int32_t cap = ctx.arg_i32(3u);
                  if (!out || cap < 1)
                      return VISE_ERR_INVALID_ARG;
                  out[0] = '\0';
                  const auto it = pr->vehicle_plates.find(ctx.arg_u64(0u));
                  if (it == pr->vehicle_plates.end() || it->second.empty() ||
                      it->second.size() + 1u > static_cast<size_t>(cap)) {
                      return VISE_OK;
                  }
                  std::memcpy(out, it->second.data(), it->second.size());
                  out[it->second.size()] = '\0';
                  ctx.set_return_i32(static_cast<int32_t>(it->second.size()));
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::set_vehicle_plate_text_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  ctx.set_return_u64(0u);
                  const auto* text = static_cast<const char*>(ctx.arg_ptr(2u));
                  const auto it = pr->valid_vehicles.find(ctx.arg_u64(0u));
                  if (!text || it == pr->valid_vehicles.end() || !it->second)
                      return VISE_OK;
                  pr->vehicle_plates[ctx.arg_u64(0u)] = text;
                  pr->raw_plate_writes.emplace_back(text);
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::get_paint_count_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  ctx.set_return_i32(static_cast<int32_t>(pr->paints.size()));
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::get_paint_info_at_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  const int32_t idx = ctx.arg_i32(0u);
                  if (idx < 0 || static_cast<size_t>(idx) >= pr->paints.size()) {
                      ctx.set_return_u64(0u, 0u);
                      ctx.set_return_u64(0u, 1u);
                      return VISE_OK;
                  }
                  const auto& e = pr->paints[static_cast<size_t>(idx)];
                  ctx.set_return_u64(e.hash, 0u);
                  ctx.set_return_u64(e.packed_abgr, 1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::get_paint_rgb_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  const uint32_t h = static_cast<uint32_t>(ctx.arg_u64(0u));
                  for (const auto& e : pr->paints) {
                      if (e.hash == h) {
                          ctx.set_return_u64(1u, 0u);
                          ctx.set_return_u64(e.packed_abgr, 1u);
                          return VISE_OK;
                      }
                  }
                  ctx.set_return_u64(0u, 0u);
                  ctx.set_return_u64(0u, 1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::VEHICLE::_GET_VEHICLE_MOD_ITEM_SLOT,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  const uint32_t h = static_cast<uint32_t>(ctx.arg_u64(0u));
                  const auto it = pr->mod_item_slots.find(h);
                  ctx.set_return_u64(it != pr->mod_item_slots.end() ? it->second : UINT32_MAX);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  if (pr->fail_add_mod)
                      return VISE_ERR_UNAVAILABLE;
                  pr->applied_parts.emplace_back(ctx.arg_u64(0u), static_cast<uint32_t>(ctx.arg_u64(2u)));
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::_IS_IN_FULL_FIRST_PERSON_MODE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  ctx.set_return_u64(pr->camera_mode == 2 ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::SET_FOLLOW_PED_CAM_VIEW_MODE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  const int m = static_cast<int>(static_cast<int32_t>(ctx.arg_u64(0u)));
                  pr->camera_mode = m;
                  pr->set_cam_calls.push_back(m);
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::_CLEAR_FOLLOW_PED_CAM_VIEW_MODE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  ++pr->clear_cam_calls;
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::VEHICLE::_SET_VEHICLE_CONTROL_INPUT_FLOAT,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Wave3Probe*>(u);
                  pr->pedal_calls.push_back(PedalCall{
                      ctx.arg_u64(0u),
                      ctx.arg_u64(1u),
                      static_cast<uint32_t>(ctx.arg_u64(2u)),
                      bits_f32(static_cast<uint32_t>(ctx.arg_u64(3u) & 0xFFFFFFFFu)),
                      ctx.arg_u64(4u),
                  });
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    return 0;
}

void script_test_all()
{
    auto& p = *g_probe;
    if (p.script_ran) {
        scriptWait(0);
        return;
    }
    p.script_ran = true;

    const Vehicle veh{0x1001u, 0x2002u};
    const Vehicle invalid_veh{0u, 0u};
    const Vehicle non_veh{0x9999u, 0x8888u};

    // ---- 1. vehiclePlateGet / vehiclePlateSet ----
    {
        bool ok = true;
        char buf[16]{};
        std::memset(buf, 'X', sizeof(buf));
        ok = ok && !vehiclePlateGet(veh, nullptr, 16);
        ok = ok && !vehiclePlateGet(veh, buf, 8) && buf[0] == '\0';
        ok = ok && !vehiclePlateGet(invalid_veh, buf, 9) && buf[0] == '\0';
        ok = ok && !vehiclePlateGet(veh, buf, 9) && buf[0] == '\0'; // unset yet

        ok = ok && !vehiclePlateSet(invalid_veh, "VICE");
        ok = ok && !vehiclePlateSet(non_veh, "VICE");
        ok = ok && !vehiclePlateSet(veh, nullptr);
        ok = ok && !vehiclePlateSet(veh, "");
        ok = ok && !vehiclePlateSet(veh, "123456789");
        ok = ok && !vehiclePlateSet(veh, "ABC-123");
        ok = ok && !vehiclePlateSet(veh, "VICE_6");

        ok = ok && vehiclePlateSet(veh, "vi 6");
        ok = ok && !p.raw_plate_writes.empty() && p.raw_plate_writes.back() == "VI 6    ";
        ok = ok && vehiclePlateGet(veh, buf, 9) && std::strcmp(buf, "VI 6    ") == 0;

        ok = ok && vehiclePlateSet(veh, "ah3  76y");
        ok = ok && vehiclePlateGet(veh, buf, 9) && std::strcmp(buf, "AH3  76Y") == 0;
        p.plate_ok = ok;
    }

    // ---- 2. paintNearest / vehiclePaintNearest ----
    {
        bool ok = true;
        // Invalid slots MUST leave output pointers untouched
        uint32_t out_part = 0xDEADBEEFu;
        uint32_t out_col = 0xCAFEBABEu;
        float out_dist = -42.0f;
        ok = ok && !paintNearest(0, 0xFF0000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xDEADBEEFu && out_col == 0xCAFEBABEu && out_dist == -42.0f;
        ok = ok && !paintNearest(6, 0xFF0000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xDEADBEEFu && out_col == 0xCAFEBABEu && out_dist == -42.0f;
        ok = ok && !vehiclePaintNearest(veh, 0, 0xFF0000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xDEADBEEFu && out_col == 0xCAFEBABEu && out_dist == -42.0f;

        // Exact match in slot 1 (pure red 0xFF0000 -> part 0xA001, verifying ABGR->RGB24 conversion)
        ok = ok && paintNearest(1, 0xFF0000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xA001u && out_col == 0xFF0000u && out_dist == 0.0f;

        // Pure blue 0x0000FF in slot 1 -> part 0xA002
        ok = ok && paintNearest(1, 0x0000FFu, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xA002u && out_col == 0x0000FFu && out_dist == 0.0f;

        // Black against white in slot 2 (only white 0xFFFFFF in slot 2) -> CIE76 delta E == 100.0f
        ok = ok && paintNearest(2, 0x000000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xB001u && out_col == 0xFFFFFFu && std::fabs(out_dist - 100.0f) < 0.05f;

        // Slot 3 (green), Slot 4 (companion hash 0x32A87BF6), Slot 5 (gold)
        ok = ok && paintNearest(3, 0x00F010u, &out_part, &out_col, &out_dist) && out_part == 0xC001u;
        ok = ok && paintNearest(4, 0x7E8082u, &out_part, &out_col, &out_dist) && out_part == 0xD001u;
        ok = ok && paintNearest(5, 0xF0C020u, &out_part, &out_col, &out_dist) && out_part == 0xE001u;

        // Null output pointers allowed
        ok = ok && paintNearest(1, 0xFE0505u, nullptr, nullptr, nullptr);

        // vehiclePaintNearest success applies exact nearest part
        p.applied_parts.clear();
        p.fail_add_mod = false;
        out_part = 0u; out_col = 0u; out_dist = -1.0f;
        ok = ok && vehiclePaintNearest(veh, 1, 0xFC0404u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xA001u && out_col == 0xFF0000u && out_dist >= 0.0f && out_dist < 5.0f;
        ok = ok && p.applied_parts.size() == 1u && p.applied_parts[0].second == 0xA001u;

        // vehiclePaintNearest when addVehiclePart fails (native failure & non-vehicle):
        // returns FALSE, STILL sets outputs!
        p.fail_add_mod = true;
        out_part = 0u; out_col = 0u; out_dist = -1.0f;
        ok = ok && !vehiclePaintNearest(veh, 1, 0x0000FFu, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xA002u && out_col == 0x0000FFu && out_dist == 0.0f;
        p.fail_add_mod = false;

        out_part = 0u; out_col = 0u; out_dist = -1.0f;
        ok = ok && !vehiclePaintNearest(non_veh, 1, 0xFF0000u, &out_part, &out_col, &out_dist);
        ok = ok && out_part == 0xA001u && out_col == 0xFF0000u && out_dist == 0.0f;

        // Non-paint spoiler (0xF999) must NOT appear in any paint slot
        ok = ok && paintNearest(1, 0x123456u, &out_part, &out_col, &out_dist) && out_part != 0xF999u;
        p.paint_ok = ok;
    }

    // ---- 3. cameraViewMode / cameraViewModeSet ----
    {
        bool ok = true;
        ok = ok && cameraViewMode() == 0;
        ok = ok && !cameraViewModeSet(1);
        ok = ok && !cameraViewModeSet(3);
        ok = ok && !cameraViewModeSet(-2);

        ok = ok && cameraViewModeSet(2);
        ok = ok && cameraViewMode() == 2;
        ok = ok && cameraViewModeSet(0);
        ok = ok && cameraViewMode() == 0;

        p.clear_cam_calls = 0;
        ok = ok && cameraViewModeSet(2) && cameraViewMode() == 2;
        ok = ok && cameraViewModeSet(-1);
        ok = ok && cameraViewMode() == 0 && p.clear_cam_calls == 1;

        // Leave override active to test unload restoration after script finishes
        ok = ok && cameraViewModeSet(2) && cameraViewMode() == 2;
        p.camera_ok = ok;
    }

    // ---- 3b. drawGameText (run before timed pedal holds so font init never eats hold ms) ----
    {
        bool ok = true;
        VhTextStyle st{};
        st.size = sizeof(VhTextStyle);
        st.font = 0;
        st.textSize = 0.04f;
        st.rgba = 0xFFFFFFFFu;
        const int style_id = textStyleCreate(&st);
        ok = ok && style_id >= 0;

        // Invalid calls safely no-op
        drawGameText(nullptr, "nope", 0.1f, 0.1f, 0.3f, 0.1f, style_id);
        drawGameText("", "nope", 0.1f, 0.1f, 0.3f, 0.1f, style_id);
        drawGameText("pricedown", nullptr, 0.1f, 0.1f, 0.3f, 0.1f, style_id);
        drawGameText("pricedown", "", 0.1f, 0.1f, 0.3f, 0.1f, style_id);
        drawGameText("pricedown", "bad", 0.1f, 0.1f, 0.3f, 0.1f, -1);
        drawGameText("pricedown", "bad", std::numeric_limits<float>::quiet_NaN(), 0.1f, 0.3f, 0.1f, style_id);

        // Record into a layer and replay into the frame
        const int layer = layerBegin(0);
        ok = ok && layer > 0;
        drawGameText("pricedown", "VICE CITY", 0.1f, 0.1f, 0.4f, 0.1f, style_id);
        drawGameText("gta_art_deco_condensed_bold", "WAVE 3", 0.1f, 0.25f, 0.4f, 0.1f, style_id);
        layerEnd();
        layerDraw(layer, 0.0f, 0.0f);
        drawGameText("futura_book", "DIRECT", 0.1f, 0.4f, 0.4f, 0.1f, style_id);
        // Path-like font names must NOT invoke createFont() on filesystem paths
        drawGameText("..\\not_a_real_font.ttf", "PATHSAFE", 0.1f, 0.5f, 0.4f, 0.1f, style_id);
        drawGameText("C:/Windows/Fonts/arial.ttf", "PATHSAFE2", 0.1f, 0.6f, 0.4f, 0.1f, style_id);
        layerFree(layer);
        p.draw_ok = ok;
    }

    // ---- 4. vehiclePedal ----
    {
        bool ok = true;
        p.pedal_calls.clear();
        ok = ok && !vehiclePedal(invalid_veh, VH_PEDAL_GAS, 0.5f, 50);
        ok = ok && !vehiclePedal(non_veh, VH_PEDAL_GAS, 0.5f, 50);
        ok = ok && !vehiclePedal(veh, -1, 0.5f, 50);
        ok = ok && !vehiclePedal(veh, 2, 0.5f, 50);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, -0.01f, 50);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, 1.01f, 50);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, std::numeric_limits<float>::quiet_NaN(), 50);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, std::numeric_limits<float>::infinity(), 50);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, 0.5f, 0);
        ok = ok && !vehiclePedal(veh, VH_PEDAL_GAS, 0.5f, 201);

        // Fill all 64 pedal hold slots with 1 ms holds, wait for expiry WITHOUT ticking,
        // then verify vehiclePedal prunes expired entries before the 64-entry cap check.
        for (uint64_t i = 0u; i < 64u; ++i) {
            const Vehicle tmp{0x4000u + i, 1u};
            p.valid_vehicles[tmp.a] = true;
            ok = ok && vehiclePedal(tmp, VH_PEDAL_GAS, 0.25f, 1);
        }
        Sleep(25);
        p.pedal_calls.clear();

        ok = ok && vehiclePedal(veh, VH_PEDAL_GAS, 0.75f, 180);
        ok = ok && vehiclePedal(veh, VH_PEDAL_BRAKE, 0.50f, 180);
        ok = ok && p.pedal_calls.size() == 2u;
        if (p.pedal_calls.size() == 2u) {
            ok = ok && p.pedal_calls[0].key == kKeyThrottle &&
                 std::fabs(p.pedal_calls[0].value - 0.75f) < 1e-4f && p.pedal_calls[0].extra == 0u;
            ok = ok && p.pedal_calls[1].key == kKeyBrake &&
                 std::fabs(p.pedal_calls[1].value - 0.50f) < 1e-4f && p.pedal_calls[1].extra == 0u;
        }
        p.pedal_ok = ok;
    }

    scriptWait(0);
}

bool parse_and_verify_zip(const std::filesystem::path& zip_path,
                          std::map<std::string, std::string>& out_files)
{
    std::ifstream ifs(zip_path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open())
        return false;
    const std::streamoff sz = ifs.tellg();
    if (sz < 22)
        return false;
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    ifs.seekg(0);
    if (!ifs.read(reinterpret_cast<char*>(data.data()), sz))
        return false;

    const size_t eocd_off = data.size() - 22u;
    if (rd_u32(data.data() + eocd_off) != 0x06054B50u)
        return false;
    const uint16_t count = rd_u16(data.data() + eocd_off + 10u);
    const uint32_t cd_size = rd_u32(data.data() + eocd_off + 12u);
    const uint32_t cd_off = rd_u32(data.data() + eocd_off + 16u);
    if (cd_off + cd_size != eocd_off)
        return false;

    size_t pos = cd_off;
    for (uint16_t i = 0u; i < count; ++i) {
        if (pos + 46u > eocd_off || rd_u32(data.data() + pos) != 0x02014B50u)
            return false;
        const uint16_t method = rd_u16(data.data() + pos + 10u);
        const uint32_t crc = rd_u32(data.data() + pos + 16u);
        const uint32_t comp_sz = rd_u32(data.data() + pos + 20u);
        const uint32_t uncomp_sz = rd_u32(data.data() + pos + 24u);
        const uint16_t name_len = rd_u16(data.data() + pos + 28u);
        const uint16_t extra_len = rd_u16(data.data() + pos + 30u);
        const uint16_t cmt_len = rd_u16(data.data() + pos + 32u);
        const uint32_t local_off = rd_u32(data.data() + pos + 42u);
        if (method != 0u || comp_sz != uncomp_sz)
            return false;
        if (pos + 46u + name_len + extra_len + cmt_len > eocd_off)
            return false;
        const std::string name(reinterpret_cast<const char*>(data.data() + pos + 46u), name_len);

        if (local_off + 30u > cd_off || rd_u32(data.data() + local_off) != 0x04034B50u)
            return false;
        const uint16_t l_name_len = rd_u16(data.data() + local_off + 26u);
        const uint16_t l_extra_len = rd_u16(data.data() + local_off + 28u);
        const size_t payload_off = static_cast<size_t>(local_off) + 30u + l_name_len + l_extra_len;
        if (payload_off + uncomp_sz > cd_off)
            return false;
        if (compute_crc32(data.data() + payload_off, uncomp_sz) != crc)
            return false;

        out_files.emplace(name, std::string(reinterpret_cast<const char*>(data.data() + payload_off), uncomp_sz));
        pos += 46u + name_len + extra_len + cmt_len;
    }
    return pos == eocd_off;
}

} // namespace

int main()
{
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    CHECK(dll != nullptr);
    wchar_t dll_path_w[32768]{};
    CHECK(GetModuleFileNameW(dll, dll_path_w, static_cast<DWORD>(std::size(dll_path_w))) > 0);
    const std::filesystem::path dll_dir = std::filesystem::path(dll_path_w).parent_path();

    // 1. Verify exact PE export count (283 = 5 host + 278 SDK) and exact ordinals @273..@283.
    CHECK(count_pe_exports(dll) == 283u);
    CHECK(GetProcAddress(dll, "scriptSpawnCounts") == GetProcAddress(dll, MAKEINTRESOURCEA(273)));

    constexpr const char* kWave3Exports[] = {
        "vehiclePlateGet",     // @274
        "vehiclePlateSet",     // @275
        "drawGameText",        // @276
        "getPluginNeeds",      // @277
        "supportBundle",       // @278
        "paintNearest",        // @279
        "vehiclePaintNearest", // @280
        "cameraViewMode",      // @281
        "cameraViewModeSet",   // @282
        "vehiclePedal",        // @283
    };
    static_assert(std::size(kWave3Exports) == 10u);
    for (size_t i = 0u; i < std::size(kWave3Exports); ++i) {
        const auto by_name = GetProcAddress(dll, kWave3Exports[i]);
        const auto by_ord = GetProcAddress(dll, MAKEINTRESOURCEA(274u + i));
        CHECK(by_name != nullptr && by_name == by_ord);
    }

    // Honestly skipped exports must NOT be falsely exported
    constexpr const char* kSkippedExports[] = {
        "vehiclePartValue", "vehicleSirenTraffic", "pedAmmo", "pedAmmoSet",
        "vehicleWheels", "awardAdd", "awardRemove", "awardHas",
    };
    for (const char* skipped : kSkippedExports) {
        CHECK(GetProcAddress(dll, skipped) == nullptr);
        CHECK(getHookFeature(skipped) == -1);
    }

    // 2. Feature probes before host attach
    CHECK(getHookFeature("drawGameText") == 1);
    CHECK(getHookFeature("getPluginNeeds") == 1);
    CHECK(getHookFeature("supportBundle") == 1);
    CHECK(getHookFeature("vehiclePlateGet") == 0);
    CHECK(getHookFeature("vehiclePlateSet") == 0);
    CHECK(getHookFeature("paintNearest") == 0);
    CHECK(getHookFeature("vehiclePaintNearest") == 0);
    CHECK(getHookFeature("cameraViewMode") == 0);
    CHECK(getHookFeature("cameraViewModeSet") == 0);
    CHECK(getHookFeature("vehiclePedal") == 0);

    // 3. Configure offline Core + ViceHookHostAttachment + fixture files
    Wave3Probe probe;
    g_probe = &probe;
    probe.valid_vehicles[0x1001u] = true;
    probe.valid_vehicles[0x9999u] = false;
    probe.paints = {
        {0xA001u, kSlotPaint1, pack_abgr(255u, 0u, 0u)},
        {0xA002u, kSlotPaint1, pack_abgr(0u, 0u, 255u)},
        {0xB001u, kSlotPaint2, pack_abgr(255u, 255u, 255u)},
        {0xC001u, kSlotPaint3, pack_abgr(0u, 255u, 0u)},
        {0xD001u, kSlotPaint4Alt, pack_abgr(128u, 128u, 128u)},
        {0xE001u, kSlotPaint5, pack_abgr(255u, 200u, 0u)},
        {0xF999u, kSlotSpoiler, pack_abgr(18u, 52u, 86u)}, // non-paint mod must be excluded
    };
    for (const auto& mp : probe.paints)
        probe.mod_item_slots[mp.hash] = mp.slot_hash;

    CHECK(register_wave3_mock_natives(probe) == 0);

    // Prepare temp manifest, log (containing USERPROFILE for redaction test), and settings INI
    wchar_t prof_w[32768]{};
    const DWORD prof_len = GetEnvironmentVariableW(L"USERPROFILE", prof_w, static_cast<DWORD>(std::size(prof_w)));
    const std::string prof_utf8 = (prof_len > 0u && prof_len < std::size(prof_w))
                                      ? wide_to_utf8(std::wstring_view(prof_w, prof_len))
                                      : std::string{};

    const std::filesystem::path manifest_path = dll_dir / L"Wave3NeedsFixture.manifest.ini";
    const std::filesystem::path log_path = dll_dir / L"wave3_test_active.log";
    const std::filesystem::path cfg_path = dll_dir / L"vise_config.ini";
    struct TempFileGuard {
        std::vector<std::filesystem::path> paths;
        ~TempFileGuard()
        {
            for (const auto& p : paths) {
                std::error_code ec;
                std::filesystem::remove(p, ec);
            }
        }
    } temp_guard{{manifest_path, log_path, cfg_path}};
    {
        std::ofstream mf(manifest_path, std::ios::binary | std::ios::trunc);
        mf << "[plugin]\n"
           << "min_vicehook = 0.99.0\n"
           << "exports = vehiclePlateGet, missingWave99Export\n"
           << "tools = non_existent_wave3_tool_xyz.exe\n";
    }
    {
        std::ofstream lf(log_path, std::ios::binary | std::ios::trunc);
        lf << "[ViceHook] wave3 log line\n";
        if (!prof_utf8.empty())
            lf << "home=" << prof_utf8 << "\\Documents\\test.txt\n";
    }
    {
        std::ofstream sf(cfg_path, std::ios::binary | std::ios::trunc);
        sf << "[debug]\nwave3_fixture=1\n";
    }

    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&probe.natives);

    const std::string log_path_utf8 = wide_to_utf8(log_path.wstring());
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 0u;
    services.ctx = &probe;
    services.layer = vise_str_view_t{"wave3-mock", 10u};
    services.log_path = vise_str_view_t{log_path_utf8.data(), log_path_utf8.size()};
    services.patterns = vise_str_view_t{"7 of 7 engine patterns resolved", 31u};

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(dll_path_w, &services));
    CHECK(attachment.control().record_plugin != nullptr && attachment.control().before_unload != nullptr);

    // Post-attach dynamic feature checks
    CHECK(getHookFeature("vehiclePlateGet") == 1);
    CHECK(getHookFeature("vehiclePlateSet") == 1);
    CHECK(getHookFeature("paintNearest") == 1);
    CHECK(getHookFeature("vehiclePaintNearest") == 1);
    CHECK(getHookFeature("cameraViewMode") == 1);
    CHECK(getHookFeature("cameraViewModeSet") == 1);
    CHECK(getHookFeature("vehiclePedal") == 1);

    // 4. Test getPluginNeeds
    attachment.control().record_plugin(vise_str_view_t{"LoadedPlugin.asi", 16u}, 0u);
    attachment.control().record_plugin(vise_str_view_t{"BrokenPlugin.asi", 16u}, ERROR_MOD_NOT_FOUND);
    attachment.control().record_plugin(vise_str_view_t{"Wave3NeedsFixture.asi", 21u}, VH_PLUGIN_NEEDS);

    char needs_buf[512]{};
    std::memset(needs_buf, 'Z', sizeof(needs_buf));
    CHECK(getPluginNeeds(-1, needs_buf, static_cast<int>(sizeof(needs_buf))) == 0 && needs_buf[0] == '\0');
    CHECK(getPluginNeeds(0, needs_buf, static_cast<int>(sizeof(needs_buf))) == 0 && needs_buf[0] == '\0');
    CHECK(getPluginNeeds(1, needs_buf, static_cast<int>(sizeof(needs_buf))) == 0 && needs_buf[0] == '\0');
    CHECK(getPluginNeeds(99, needs_buf, static_cast<int>(sizeof(needs_buf))) == 0 && needs_buf[0] == '\0');

    const int full_needs_len = getPluginNeeds(2, nullptr, 0);
    CHECK(full_needs_len > 0);
    const int got_needs_len = getPluginNeeds(2, needs_buf, static_cast<int>(sizeof(needs_buf)));
    CHECK(got_needs_len == full_needs_len);
    const std::string needs_str(needs_buf);
    CHECK(needs_str.find("0.99.0") != std::string::npos);
    CHECK(needs_str.find("missingWave99Export") != std::string::npos);
    CHECK(needs_str.find("vehiclePlateGet") == std::string::npos);
    CHECK(needs_str.find("non_existent_wave3_tool_xyz.exe") != std::string::npos);

    char short_needs[16]{};
    CHECK(getPluginNeeds(2, short_needs, static_cast<int>(sizeof(short_needs))) == full_needs_len);
    CHECK(std::strlen(short_needs) == 15u);

    // 5. Test off-script-thread rejections BEFORE script runs
    {
        char pbuf[16]{'X', 'Y', '\0'};
        const Vehicle v{0x1001u, 0x2002u};
        CHECK(!vehiclePlateGet(v, pbuf, 16) && pbuf[0] == '\0');
        CHECK(!vehiclePlateSet(v, "TEST"));
        uint32_t out_p = 0x1111u, out_c = 0x2222u;
        float out_d = 9.0f;
        CHECK(!vehiclePaintNearest(v, 1, 0xFF0000u, &out_p, &out_c, &out_d));
        CHECK(out_p == 0x1111u && out_c == 0x2222u && out_d == 9.0f);
        CHECK(cameraViewMode() == -2);
        CHECK(!cameraViewModeSet(2));
        CHECK(!vehiclePedal(v, VH_PEDAL_GAS, 0.5f, 50));
    }

    // 6. Run script fiber tests (plates, paints, camera, pedals, drawGameText)
    const HMODULE self_mod = GetModuleHandleW(nullptr);
    scriptRegister(self_mod, &script_test_all);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(probe.plate_ok);
    CHECK(probe.paint_ok);
    CHECK(probe.camera_ok);
    CHECK(probe.pedal_ok);
    CHECK(probe.draw_ok);

    // Render HUD callback once to verify drawGameText reached overlay/HUD draw path
    vise_draw_api_v1 draw{};
    draw.size = sizeof(draw);
    draw.ctx = &probe;
    draw.viewport_width = 1280.0f;
    draw.viewport_height = 720.0f;
    draw.draw_text = [](void* ctx, float, float, vise_str_view_t text, float,
                        float, float, float, float, int32_t) noexcept {
        auto& pr = *static_cast<Wave3Probe*>(ctx);
        ++pr.hud_text_calls;
        if (text.data && text.len > 0u)
            pr.hud_texts.emplace_back(text.data, text.len);
    };
    core.dispatch_hud(&draw);
    CHECK(probe.hud_text_calls >= 3);

    // 7. Test off-script worker thread paintNearest & drawGameText after palette warmed
    {
        bool thread_ok = false;
        std::thread worker([&]() {
            uint32_t part = 0u;
            uint32_t col = 0u;
            float dist = -1.0f;
            const bool p_ok = paintNearest(1, 0xFF0000u, &part, &col, &dist) &&
                              part == 0xA001u && col == 0xFF0000u && dist == 0.0f;
            const bool cam_off = (cameraViewMode() == -2) && !cameraViewModeSet(0);
            drawGameText("pricedown", "BG THREAD", 0.2f, 0.2f, 0.3f, 0.1f, 0);
            thread_ok = p_ok && cam_off;
        });
        worker.join();
        CHECK(thread_ok);
    }

    // 8. Test tick holding + expiry for vehiclePedal & cameraViewModeSet
    {
        const size_t before_tick_pedals = probe.pedal_calls.size();
        const size_t before_tick_cam = probe.set_cam_calls.size();
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(probe.pedal_calls.size() == before_tick_pedals + 2u);
        CHECK(probe.set_cam_calls.size() == before_tick_cam + 1u && probe.set_cam_calls.back() == 2);

        Sleep(210);
        const size_t after_wait_pedals = probe.pedal_calls.size();
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(probe.pedal_calls.size() == after_wait_pedals); // expired holds stopped firing
    }

    // 9. Test unload cleanup restores camera view mode (drained on next script tick)
    CHECK(probe.camera_mode == 2);
    attachment.control().before_unload(self_mod);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(probe.camera_mode == 0);

    // 10. Test supportBundle PKZIP creation, CRC-32 integrity, and USERPROFILE redaction
    {
        char tiny_buf[4]{'A', 'B', 'C', '\0'};
        CHECK(!supportBundle(tiny_buf, 0));

        char zip_path_utf8[4096]{};
        CHECK(supportBundle(zip_path_utf8, static_cast<int>(sizeof(zip_path_utf8))));
        CHECK(zip_path_utf8[0] != '\0');
        const std::filesystem::path zip_path(utf8_to_wide(zip_path_utf8));
        temp_guard.paths.push_back(zip_path);
        CHECK(std::filesystem::is_regular_file(zip_path));

        std::map<std::string, std::string> entries;
        CHECK(parse_and_verify_zip(zip_path, entries));
        CHECK(entries.contains("info.txt"));
        CHECK(entries.contains("mods.txt"));
        CHECK(entries.contains("logs/wave3_test_active.log"));
        CHECK(entries.contains("settings/vise_config.ini"));
        CHECK(entries["info.txt"].find("Wave3NeedsFixture.asi") != std::string::npos);
        CHECK(entries["info.txt"].find("missingWave99Export") != std::string::npos);
        if (!prof_utf8.empty()) {
            CHECK(entries["logs/wave3_test_active.log"].find("%USERPROFILE%") != std::string::npos);
            CHECK(entries["logs/wave3_test_active.log"].find(prof_utf8) == std::string::npos);
        }
    }

    attachment.detach();

    // 11. Negative regression test: a live-session non-1.0.2.1 host MUST report
    //     getHookFeature("paintNearest") == 0 and MUST NOT poison its paint cache
    //     from VISE::_GET_PAINT_INFO_AT (which enumerates raw g_PaintCatalog hashes).
    {
        vise_vh_compat_services_v1 live_svc{};
        live_svc.size = sizeof(live_svc);
        live_svc.live_game = 1u;
        live_svc.ctx = &probe;
        live_svc.layer = vise_str_view_t{"wave3-live-unknown", 18u};
        CHECK(attachment.attach_from_path(dll_path_w, &live_svc));

        CHECK(getHookFeature("paintNearest") == 0);
        CHECK(getHookFeature("vehiclePaintNearest") == 0);
        CHECK(getHookFeature("cameraViewMode") == 0);
        CHECK(getHookFeature("cameraViewModeSet") == 0);

        CHECK(core.dispatch(0.016) == VISE_OK);
        uint32_t out_part = 0x55551111u;
        uint32_t out_col = 0x66662222u;
        float out_dist = -7.0f;
        CHECK(!paintNearest(1, 0xFF0000u, &out_part, &out_col, &out_dist));
        CHECK(out_part == 0x55551111u && out_col == 0x66662222u && out_dist == -7.0f);

        // Also invoke paintNearest on the script thread (forcing wave3_ensure_paints_loaded(true, true))
        // to prove live sessions never fall back to VISE::_GET_PAINT_INFO_AT.
        static bool live_script_ok = false;
        live_script_ok = false;
        scriptRegister(self_mod, []() {
            uint32_t sp = 0x77770001u;
            uint32_t sc = 0x88880002u;
            float sd = -9.0f;
            live_script_ok = !paintNearest(1, 0xFF0000u, &sp, &sc, &sd) &&
                             sp == 0x77770001u && sc == 0x88880002u && sd == -9.0f;
            scriptWait(0);
        });
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(live_script_ok);
        CHECK(getHookFeature("paintNearest") == 0);

        attachment.detach();
    }

    g_probe = nullptr;
    std::puts("ViceHook 0.30.0 Wave 3 compat exports tests: ok");
    return 0;
}
