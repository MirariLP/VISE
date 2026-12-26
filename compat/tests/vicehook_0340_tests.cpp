#include <vise/anim_pose.hpp>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v030.h>
#include <vise/entity_pools.hpp>
#include <vise/game_ui.hpp>
#include <vise_natives.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        if (!(expr)) {                                                                      \
            std::fprintf(stderr, "vicehook_0340_tests:%d: FAILED: %s\n", __LINE__, #expr); \
            return 1;                                                                       \
        }                                                                                   \
    } while (false)

using vise::core::NativeCallContext;

uint32_t f32_bits(float v) noexcept
{
    uint32_t b = 0u;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

float bits_f32(uint32_t b) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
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
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string read_file_str(const std::filesystem::path& p)
{
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs.is_open())
        return {};
    return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
}

bool wait_for_capture(int id, int expected, int timeout_ms = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        const int st = captureScreenState(id);
        if (st == expected)
            return true;
        if (st != 0 && st != expected)
            return false;
        Sleep(10);
    }
    return captureScreenState(id) == expected;
}

bool wait_for_saves_idle(int timeout_ms = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (savesState() != VH_SAVES_BUSY)
            return true;
        Sleep(10);
    }
    return savesState() != VH_SAVES_BUSY;
}

struct PoseRec {
    uint64_t ped = 0u;
    uint32_t bone = 0u;
    uint32_t flags = 0u;
    float pos_x = 0.0f;
    float scale_x = 0.0f;
};

struct Probe0340 {
    vise::core::NativeRegistry natives;

    // Frame capture mock (solid dark blue BGRA: B=200, G=40, R=10, A=255)
    uint32_t cap_w = 64u;
    uint32_t cap_h = 32u;
    std::atomic<int> cap_calls{0};

    // World entities
    std::vector<Entity> peds;
    std::unordered_map<uint64_t, Vector3> coords;

    // Raycast mock
    int ray_next_handle = 1;
    int ray_status = 2;
    int ray_did_hit = 1;
    Vector3 ray_pos{12.5f, 34.5f, 56.5f, 0.0f};
    Vector3 ray_normal{0.0f, 0.0f, 1.0f, 0.0f};
    Entity ray_entity{0xCAFE0001ull, 0xCAFE0002ull};
    int last_ray_flags = 0;
    int last_ray_options = 0;
    Entity last_ray_ignore{};

    // Pose mock
    vise_anim_pose_api_v1 pose_api{};
    std::vector<PoseRec> pose_overrides;
    int pose_clears = 0;

    // gameState flags
    bool loading = false;
    bool faded_out = false;
    bool fading_in = false;
    bool fading_out = false;
    bool switching = false;
    bool cutscene = false;
    bool dead = false;
    bool phone_open = false;
    Entity player_ped{0xAA01ull, 0xBB01ull};

    // GameUI phone mock
    vise_gameui_api_v1 gameui{};
    uint32_t next_phone_id = 100u;
    std::unordered_map<uint32_t, int32_t> phone_dots;

    // Pause save hold mock
    uint32_t mock_held_save_bits = 0u;
    uint32_t last_hold_save_ms = 0u;

    // Script test flags
    bool script_ran = false;
    bool world_ok = false;
    bool raycast_ok = false;
    bool bones_ok = false;
    bool state_ok = false;
    bool phone_badge_ok = false;
    bool pause_save_ok = false;
    bool key_and_pad_ok = false;
};

Probe0340* g_probe = nullptr;

int VISE_CALL mock_capture_frame(void* ctx, uint32_t* out_w, uint32_t* out_h,
                                 uint8_t* out_bgra, uint32_t cap) noexcept
{
    auto* p = static_cast<Probe0340*>(ctx);
    if (!p || !out_w || !out_h)
        return 0;
    *out_w = p->cap_w;
    *out_h = p->cap_h;
    if (!out_bgra)
        return 1;
    const uint32_t need = p->cap_w * p->cap_h * 4u;
    if (cap < need)
        return 0;
    ++p->cap_calls;
    for (uint32_t i = 0u; i < need; i += 4u) {
        out_bgra[i + 0u] = 200u; // B
        out_bgra[i + 1u] = 40u;  // G
        out_bgra[i + 2u] = 10u;  // R
        out_bgra[i + 3u] = 255u; // A
    }
    return 1;
}

const vise_anim_pose_api_v1* VISE_CALL mock_get_pose_api(void* ctx) noexcept
{
    return &static_cast<Probe0340*>(ctx)->pose_api;
}

int VISE_CALL mock_get_gameui_api(void* ctx, void* out_api, uint32_t api_size) noexcept
{
    auto* p = static_cast<Probe0340*>(ctx);
    if (!out_api || api_size < sizeof(vise_gameui_api_v1))
        return 0;
    std::memcpy(out_api, &p->gameui, sizeof(vise_gameui_api_v1));
    return 1;
}

uint32_t VISE_CALL mock_hold_saves(void* ctx, uint32_t ms) noexcept
{
    auto* p = static_cast<Probe0340*>(ctx);
    p->last_hold_save_ms = ms;
    return p->mock_held_save_bits;
}

int register_mock_natives(Probe0340& p)
{
    CHECK(p.natives.register_native(
              vise::natives::GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD,
              [](void*, NativeCallContext& ctx) noexcept -> vise_status_t {
                  const float x = bits_f32(static_cast<uint32_t>(ctx.arg_u64(0u) & 0xFFFFFFFFu));
                  const float y = bits_f32(static_cast<uint32_t>((ctx.arg_u64(0u) >> 32u) & 0xFFFFFFFFu));
                  const float z = bits_f32(static_cast<uint32_t>(ctx.arg_u64(1u) & 0xFFFFFFFFu));
                  auto* sx = reinterpret_cast<uint64_t*>(ctx.arg_u64(2u));
                  auto* sy = reinterpret_cast<uint64_t*>(ctx.arg_u64(3u));
                  if (z < 0.0f) {
                      ctx.set_return_u64(0u);
                      return VISE_OK;
                  }
                  if (sx) *sx = static_cast<uint64_t>(f32_bits(0.5f + x * 0.01f));
                  if (sy) *sy = static_cast<uint64_t>(f32_bits(0.5f + y * 0.01f));
                  ctx.set_return_u64(1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::pool_snapshot_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  const int kind = ctx.arg_i32(0u);
                  ctx.set_return_i32(kind == VH_WORLD_PEDS ? static_cast<int32_t>(pr->peds.size()) : 0);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::core::pool_snapshot_at_hash,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  const int kind = ctx.arg_i32(0u);
                  const int idx = ctx.arg_i32(1u);
                  if (kind == VH_WORLD_PEDS && idx >= 0 && static_cast<size_t>(idx) < pr->peds.size()) {
                      ctx.set_return_u64(pr->peds[static_cast<size_t>(idx)].a, 0u);
                      ctx.set_return_u64(pr->peds[static_cast<size_t>(idx)].b, 1u);
                  } else {
                      ctx.set_return_u64(0u, 0u);
                      ctx.set_return_u64(0u, 1u);
                  }
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::ENTITY::GET_ENTITY_COORDS,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  const auto it = pr->coords.find(ctx.arg_u64(0u));
                  if (it == pr->coords.end())
                      return VISE_ERR_NOT_FOUND;
                  const Vector3 v = it->second;
                  const uint64_t xy = static_cast<uint64_t>(f32_bits(v.x)) |
                                      (static_cast<uint64_t>(f32_bits(v.y)) << 32u);
                  ctx.set_return_u64(xy, 0u);
                  ctx.set_return_u64(static_cast<uint64_t>(f32_bits(v.z)), 1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  pr->last_ray_flags = ctx.arg_i32(4u);
                  pr->last_ray_ignore = Entity{ctx.arg_u64(5u), ctx.arg_u64(6u)};
                  pr->last_ray_options = ctx.arg_i32(7u);
                  ctx.set_return_i32(pr->ray_next_handle);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  auto* did_hit = reinterpret_cast<uint64_t*>(ctx.arg_u64(1u));
                  auto* pos = reinterpret_cast<Vector3*>(ctx.arg_u64(2u));
                  auto* normal = reinterpret_cast<Vector3*>(ctx.arg_u64(3u));
                  auto* ent = reinterpret_cast<Entity*>(ctx.arg_u64(4u));
                  if (did_hit) *did_hit = static_cast<uint64_t>(pr->ray_did_hit);
                  if (pos) *pos = pr->ray_pos;
                  if (normal) *normal = pr->ray_normal;
                  if (ent) *ent = pr->ray_entity;
                  ctx.set_return_u64(static_cast<uint64_t>(pr->ray_status));
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::PED::GET_PED_BONE_INDEX,
              [](void*, NativeCallContext& ctx) noexcept -> vise_status_t {
                  const int tag = static_cast<int>(static_cast<uint32_t>(ctx.arg_u64(2u)));
                  if (tag == 0)
                      ctx.set_return_i32(0);
                  else if (tag == 21030)
                      ctx.set_return_i32(42);
                  else if (tag == 21031)
                      ctx.set_return_i32(43);
                  else
                      ctx.set_return_i32(-1);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::DLC::GET_IS_LOADING_SCREEN_ACTIVE,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->loading ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::IS_SCREEN_FADED_OUT,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->faded_out ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::IS_SCREEN_FADING_OUT,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->fading_out ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::CAMERA::IS_SCREEN_FADING_IN,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->fading_in ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->switching ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::ANIMSCENE::_IS_CUTSCENE_PLAYING,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->cutscene ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::PLAYER::PLAYER_PED_ID,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  auto* pr = static_cast<Probe0340*>(u);
                  ctx.set_return_u64(pr->player_ped.a, 0u);
                  ctx.set_return_u64(pr->player_ped.b, 1u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    CHECK(p.natives.register_native(
              vise::natives::ENTITY::IS_ENTITY_DEAD,
              [](void* u, NativeCallContext& ctx) noexcept -> vise_status_t {
                  ctx.set_return_u64(static_cast<Probe0340*>(u)->dead ? 1u : 0u);
                  return VISE_OK;
              },
              &p) == VISE_OK);

    return 0;
}

void script_test_0340()
{
    auto& p = *g_probe;
    if (p.script_ran) {
        scriptWait(0);
        return;
    }
    p.script_ran = true;

    // 1. worldToScreen + worldGetNear
    {
        bool ok = true;
        float sx = 9.0f, sy = 9.0f;
        const Vector3 on_screen{10.0f, -20.0f, 5.0f, 0.0f};
        const Vector3 behind{0.0f, 0.0f, -5.0f, 0.0f};
        const Vector3 bad_nan{std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f, 0.0f};
        ok = ok && worldToScreen(&on_screen, &sx, &sy) == TRUE;
        ok = ok && std::fabs(sx - 0.6f) < 1e-4f && std::fabs(sy - 0.3f) < 1e-4f;
        ok = ok && worldToScreen(&behind, &sx, &sy) == FALSE && sx == -1.0f && sy == -1.0f;
        ok = ok && worldToScreen(nullptr, &sx, &sy) == FALSE && sx == -1.0f && sy == -1.0f;
        ok = ok && worldToScreen(&bad_nan, &sx, &sy) == FALSE && sx == -1.0f && sy == -1.0f;

        const Vector3 origin{0.0f, 0.0f, 0.0f, 0.0f};
        Entity near_buf[4]{};
        // peds at distances: 30m (0x101), 5m (0x102), 12m (0x103), 100m (0x104)
        ok = ok && worldGetNear(VH_WORLD_PICKUPS, &origin, 50.0f, near_buf, 4) == -1;
        ok = ok && worldGetNear(VH_WORLD_PEDS, &origin, -1.0f, near_buf, 4) == -1;
        ok = ok && worldGetNear(VH_WORLD_PEDS, nullptr, 50.0f, near_buf, 4) == -1;
        const int total_near = worldGetNear(VH_WORLD_PEDS, &origin, 35.0f, near_buf, 2);
        ok = ok && total_near == 3;
        ok = ok && near_buf[0].a == 0x102ull && near_buf[1].a == 0x103ull;
        ok = ok && worldGetNear(VH_WORLD_PEDS, &origin, 35.0f, nullptr, 0) == 3;
        p.world_ok = ok;
    }

    // 2. raycast
    {
        bool ok = true;
        const Vector3 a{0.0f, 0.0f, 1.0f, 0.0f};
        const Vector3 b{10.0f, 0.0f, 1.0f, 0.0f};
        const Entity ign{0x777ull, 0x888ull};
        VhRayHit hit{};

        p.ray_next_handle = 7;
        p.ray_status = 2;
        p.ray_did_hit = 1;
        ok = ok && raycast(&a, &b, VH_RAY_ALL, ign, VH_RAY_GLASS_STOPS, &hit) == 1;
        ok = ok && p.last_ray_flags == VH_RAY_ALL && p.last_ray_options == VH_RAY_GLASS_STOPS &&
             p.last_ray_ignore == ign;
        ok = ok && std::fabs(hit.pos.x - 12.5f) < 1e-4f && std::fabs(hit.normal.z - 1.0f) < 1e-4f &&
             hit.entity == p.ray_entity;

        // Miss zeroes hit
        p.ray_did_hit = 0;
        ok = ok && raycast(&a, &b, VH_RAY_ALL, Entity{}, VH_RAY_THROUGH_GLASS, &hit) == 0;
        ok = ok && hit.pos.x == 0.0f && hit.entity.a == 0u && hit.entity.b == 0u;

        // Handle 0 -> -1
        p.ray_next_handle = 0;
        ok = ok && raycast(&a, &b, VH_RAY_ALL, Entity{}, VH_RAY_GLASS_STOPS, &hit) == -1;
        // Null endpoint -> -1
        ok = ok && raycast(nullptr, &b, VH_RAY_ALL, Entity{}, VH_RAY_GLASS_STOPS, &hit) == -1;
        p.raycast_ok = ok;
    }

    // 3. pedBonesSet (including custom stride, validation, combined flags & clears)
    {
        bool ok = true;
        struct PaddedBone {
            VhBonePose pose;
            uint64_t canary;
        };
        std::array<PaddedBone, 4> batch{};
        for (auto& pb : batch) pb.canary = 0x123456789ABCDEF0ull;

        // [0]: valid root bone (tag 0!) rotation + transform
        batch[0].pose.tag = 0;
        batch[0].pose.flags = VH_BONE_ROTATION | VH_BONE_TRANSFORM;
        batch[0].pose.rot[0] = 15.0f;
        batch[0].pose.pos[0] = 0.25f;
        batch[0].pose.scale[0] = 1.5f; batch[0].pose.scale[1] = 1.0f; batch[0].pose.scale[2] = 1.0f;

        // [1]: valid head bone rotation only
        batch[1].pose.tag = 21030;
        batch[1].pose.flags = VH_BONE_ROTATION;
        batch[1].pose.rot[1] = 30.0f;

        // [2]: invalid scale (> 4.0) -> refused (result 0), does NOT stop others
        batch[2].pose.tag = 21031;
        batch[2].pose.flags = VH_BONE_TRANSFORM;
        batch[2].pose.scale[0] = 5.0f; batch[2].pose.scale[1] = 1.0f; batch[2].pose.scale[2] = 1.0f;

        // [3]: unknown bone tag -> refused (result 0)
        batch[3].pose.tag = 99999;
        batch[3].pose.flags = VH_BONE_ROTATION;

        const Ped ped{0x5555ull, 0x6666ull};
        ok = ok && pedBonesSet(ped, &batch[0].pose, 0, sizeof(PaddedBone)) == 0;
        ok = ok && pedBonesSet(ped, &batch[0].pose, 4, sizeof(VhBonePose) - 4) == 0;
        ok = ok && pedBonesSet(ped, &batch[0].pose, 1025, sizeof(PaddedBone)) == 0;

        const int done = pedBonesSet(ped, &batch[0].pose, 4, sizeof(PaddedBone));
        ok = ok && done == 2;
        ok = ok && batch[0].pose.result == 1 && batch[1].pose.result == 1 &&
             batch[2].pose.result == 0 && batch[3].pose.result == 0;
        for (const auto& pb : batch) ok = ok && pb.canary == 0x123456789ABCDEF0ull;
        ok = ok && p.pose_overrides.size() == 2u;

        // Clear root bone only (tag 0 is root, NOT all!)
        VhBonePose clr{};
        clr.tag = 0;
        clr.flags = VH_BONE_CLEAR;
        ok = ok && pedBonesSet(ped, &clr, 1, sizeof(VhBonePose)) == 1 && clr.result == 1;
        ok = ok && p.pose_overrides.size() == 1u && p.pose_overrides[0].bone == 42u;
        p.bones_ok = ok;
    }

    // 4. gameState (loading, faded, fading, switching, cutscene, dead, phone, menu)
    {
        bool ok = true;
        uint32_t known = 0u;
        p.loading = true;
        p.faded_out = false;
        p.fading_in = true;
        p.switching = true;
        p.cutscene = false;
        p.dead = true;
        p.phone_open = true;

        const int owner_id = inputOwnerPush(GetModuleHandleW(nullptr), "TestMenu", 0u);
        const uint32_t st = gameState(&known);
        ok = ok && owner_id > 0;
        ok = ok && (known & VH_STATE_LOADING) != 0u && (st & VH_STATE_LOADING) != 0u;
        ok = ok && (known & VH_STATE_FADED_OUT) != 0u && (st & VH_STATE_FADED_OUT) == 0u;
        ok = ok && (known & VH_STATE_FADING) != 0u && (st & VH_STATE_FADING) != 0u;
        ok = ok && (known & VH_STATE_SWITCHING) != 0u && (st & VH_STATE_SWITCHING) != 0u;
        ok = ok && (known & VH_STATE_CUTSCENE) != 0u && (st & VH_STATE_CUTSCENE) == 0u;
        ok = ok && (known & VH_STATE_DEAD) != 0u && (st & VH_STATE_DEAD) != 0u;
        ok = ok && (known & VH_STATE_PHONE) != 0u && (st & VH_STATE_PHONE) != 0u;
        ok = ok && (known & VH_STATE_MENU) != 0u && (st & VH_STATE_MENU) != 0u;
        ok = ok && (st & VH_STATE_NOT_READY) == 0u;
        // Unknown states (MAP, PAUSE_MENU, SHOP_MENU) stay outside known!
        ok = ok && (known & (VH_STATE_MAP | VH_STATE_PAUSE_MENU | VH_STATE_SHOP_MENU)) == 0u;

        ok = ok && inputOwnerPop(owner_id) == TRUE;
        p.loading = false; p.fading_in = false; p.switching = false; p.dead = false; p.phone_open = false;
        const uint32_t st2 = gameState(&known);
        ok = ok && st2 == 0u;
        p.state_ok = ok;
    }

    // 5. phoneAppBadge
    {
        bool ok = true;
        ok = ok && phoneAppBadge(0u, TRUE) == FALSE;
        ok = ok && phoneAppBadge(0x99887766u, TRUE) == FALSE; // not added
        ok = ok && phoneAppAdd(0x55443322u, 0x1122334455667788ull) == TRUE;
        ok = ok && phoneAppBadge(0x55443322u, TRUE) == TRUE;
        ok = ok && p.phone_dots[100u] == 1;
        ok = ok && phoneAppBadge(0x55443322u, FALSE) == TRUE;
        ok = ok && p.phone_dots[100u] == 0;
        ok = ok && phoneAppRemove(0x55443322u) == TRUE;
        ok = ok && phoneAppBadge(0x55443322u, TRUE) == FALSE;
        p.phone_badge_ok = ok;
    }

    // 6. holdPauseSave & pauseSavesRefused
    {
        bool ok = true;
        ok = ok && pauseSavesRefused() == 0;
        p.mock_held_save_bits = 1u;
        ok = ok && holdPauseSave(2000u, "Do not save during mission") == TRUE;
        ok = ok && p.last_hold_save_ms == 2000u;
        ok = ok && pauseSavesRefused() == 1;
        ok = ok && holdPauseSave(0u, nullptr) == TRUE;
        p.pause_save_ok = ok;
    }

    // 7. keyIsDown + holdGamePad validation
    {
        bool ok = true;
        const HMODULE self_mod = GetModuleHandleW(nullptr);
        ok = ok && keyIsDown(0) == FALSE;
        ok = ok && keyIsDown(255) == FALSE;
        ok = ok && keyIsDown('W') == TRUE; // pressed via core.dispatch_key before tick

        // Blocked key still reads as held via keyIsDown
        blockGameKey('W');
        ok = ok && keyIsDown('W') == TRUE;

        // Input owner pushed on top by another module hides keys from self_mod
        const int o1 = inputOwnerPush(self_mod, "Under", 0u);
        const int o2 = inputOwnerPush(reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xBEEF0000u)), "Top", 0u);
        ok = ok && o1 > 0 && o2 > 0;
        ok = ok && keyIsDown('W') == FALSE;
        ok = ok && inputOwnerPop(o2) == TRUE;
        ok = ok && keyIsDown('W') == TRUE;
        ok = ok && inputOwnerPop(o1) == TRUE;

        // holdGamePad rules
        ok = ok && holdGamePad(self_mod, "TestOwner", 0u) == FALSE;
        ok = ok && holdGamePad(self_mod, "TestOwner", 0x0010u) == FALSE;          // START alone refused
        ok = ok && holdGamePad(self_mod, "TestOwner", 0x80000000u) == FALSE;      // unknown bit refused
        ok = ok && holdGamePad(self_mod, "TestOwner", 0x0400u) == FALSE;          // reserved guide bit refused
        ok = ok && holdGamePad(self_mod, "TestOwner", 0x0010u | 0x1000u) == TRUE; // START stripped, A held
        ok = ok && holdGamePad(self_mod, "TestOwner", VH_PADMASK_LT | VH_PADMASK_RIGHT_STICK) == TRUE;
        p.key_and_pad_ok = ok;
    }

    scriptWait(0);
}

} // namespace

int main()
{
    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    CHECK(dll != nullptr);
    wchar_t dll_path_w[32768]{};
    CHECK(GetModuleFileNameW(dll, dll_path_w, static_cast<DWORD>(std::size(dll_path_w))) > 0);
    const std::filesystem::path dll_dir = std::filesystem::path(dll_path_w).parent_path();

    // 1. Exact version (0.34.0-compat = 0x002200) and exact 315 PE exports (@284..@315).
    CHECK(getHookVersion() == 0x002200u);
    char build_buf[128]{};
    CHECK(getHookBuild(build_buf, static_cast<int>(sizeof(build_buf))) > 0);
    CHECK(std::string_view(build_buf).starts_with("0.34.0 dev "));

    CHECK(count_pe_exports(dll) == 315u);
    CHECK(GetProcAddress(dll, "vehiclePedal") == GetProcAddress(dll, MAKEINTRESOURCEA(283)));

    constexpr const char* kExports034[] = {
        "captureScreen",       // @284
        "captureScreenState",  // @285
        "getTextHeight",       // @286
        "keyIsDown",           // @287
        "holdGamePad",         // @288
        "worldToScreen",       // @289
        "worldGetNear",        // @290
        "raycast",             // @291
        "pedBonesSet",         // @292
        "gameState",           // @293
        "configGetInt",        // @294
        "configGetFloat",      // @295
        "configGetBool",       // @296
        "configGetString",     // @297
        "configSet",           // @298
        "configVersion",       // @299
        "modLog",              // @300
        "configGetStringIn",   // @301
        "configSetIn",         // @302
        "configVersionIn",     // @303
        "modLogIn",            // @304
        "phoneAppBadge",       // @305
        "getModAside",         // @306
        "turnPluginOn",        // @307
        "holdPauseSave",       // @308
        "pauseSavesRefused",   // @309
        "savesState",          // @310
        "savesInfo",           // @311
        "savesList",           // @312
        "savesBackup",         // @313
        "savesRestore",        // @314
        "savesCancel",         // @315
    };
    static_assert(std::size(kExports034) == 32u);
    for (size_t i = 0u; i < std::size(kExports034); ++i) {
        const auto by_name = GetProcAddress(dll, kExports034[i]);
        const auto by_ord = GetProcAddress(dll, MAKEINTRESOURCEA(284u + i));
        CHECK(by_name != nullptr && by_name == by_ord);
    }

    // Honestly unbridged 0.32/0.33 exports stay absent.
    for (const char* skipped : {"phoneCall", "hudTextCard", "hudTextCardStatus", "hudTextCardOpened", "hudTextCardClear"}) {
        CHECK(GetProcAddress(dll, skipped) == nullptr);
        CHECK(getHookFeature(skipped) == -1);
    }

    // Feature probes before host attach
    CHECK(getHookFeature("getTextHeight") == 1);
    CHECK(getHookFeature("keyIsDown") == 1);
    CHECK(getHookFeature("holdGamePad") == 1);
    CHECK(getHookFeature("gameState") == 1);
    CHECK(getHookFeature("configGetInt") == 1);
    CHECK(getHookFeature("modLog") == 1);
    CHECK(getHookFeature("phoneAppBadge") == 1);
    CHECK(getHookFeature("getModAside") == 1);
    CHECK(getHookFeature("turnPluginOn") == 1);
    CHECK(getHookFeature("savesState") == 1);
    CHECK(getHookFeature("worldToScreen") == 0);
    CHECK(getHookFeature("worldGetNear") == 0);
    CHECK(getHookFeature("raycast") == 0);
    CHECK(getHookFeature("pedBonesSet") == 0);
    CHECK(getHookFeature("holdPauseSave") == 0);

    // Prepare isolated temp workspace
    const std::filesystem::path tmp_root =
        std::filesystem::temp_directory_path() /
        (L"vise-vh0340-test-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(tmp_root, ec);
    CHECK(std::filesystem::create_directories(tmp_root, ec) && !ec);
    const std::filesystem::path saves_dir = tmp_root / L"game-saves";
    const std::filesystem::path local_app = tmp_root / L"localappdata";
    CHECK(std::filesystem::create_directories(saves_dir, ec) && !ec);
    CHECK(std::filesystem::create_directories(local_app, ec) && !ec);

    // Caller-module config/log files beside this test exe
    wchar_t exe_path_w[32768]{};
    CHECK(GetModuleFileNameW(nullptr, exe_path_w, static_cast<DWORD>(std::size(exe_path_w))) > 0);
    std::filesystem::path caller_ini = std::filesystem::path(exe_path_w);
    caller_ini.replace_extension(L".ini");
    std::filesystem::path caller_log = std::filesystem::path(exe_path_w);
    caller_log.replace_extension(L".log");
    std::filesystem::path caller_old_log = std::filesystem::path(exe_path_w);
    caller_old_log.replace_extension(L".old.log");
    const std::filesystem::path setaside_file = dll_dir / L"ViceHook-setaside.txt";

    struct CleanupGuard {
        std::filesystem::path tmp_root;
        std::filesystem::path caller_ini;
        std::filesystem::path caller_log;
        std::filesystem::path caller_old_log;
        std::filesystem::path setaside_file;
        std::wstring orig_local_app;
        std::wstring orig_saves_dir;
        ~CleanupGuard()
        {
            SetEnvironmentVariableW(L"LOCALAPPDATA", orig_local_app.empty() ? nullptr : orig_local_app.c_str());
            SetEnvironmentVariableW(L"VISE_SAVES_DIR", orig_saves_dir.empty() ? nullptr : orig_saves_dir.c_str());
            std::error_code e;
            std::filesystem::remove_all(tmp_root, e);
            std::filesystem::remove(caller_ini, e);
            std::filesystem::remove(caller_log, e);
            std::filesystem::remove(caller_old_log, e);
            std::filesystem::remove(setaside_file, e);
        }
    };
    auto read_env = [](const wchar_t* name) -> std::wstring {
        const DWORD n = GetEnvironmentVariableW(name, nullptr, 0u);
        if (n == 0u) return {};
        std::wstring s(n, L'\0');
        const DWORD got = GetEnvironmentVariableW(name, s.data(), n);
        s.resize(got);
        return s;
    };
    CleanupGuard cleanup{tmp_root, caller_ini, caller_log, caller_old_log, setaside_file,
                         read_env(L"LOCALAPPDATA"), read_env(L"VISE_SAVES_DIR")};
    std::filesystem::remove(caller_ini, ec);
    std::filesystem::remove(caller_log, ec);
    std::filesystem::remove(caller_old_log, ec);

    // Seed ViceHook-setaside.txt
    {
        std::ofstream sf(setaside_file, std::ios::binary | std::ios::trunc);
        sf << "BadMod.asi\tit crashed the game at BadMod.asi+0x12A0\n";
    }

    // 2. Configure offline core & ViceHookHostAttachment with mock capture_frame provider
    Probe0340 probe;
    g_probe = &probe;
    probe.peds = {{0x101ull, 1ull}, {0x102ull, 1ull}, {0x103ull, 1ull}, {0x104ull, 1ull}};
    probe.coords[0x101ull] = Vector3{30.0f, 0.0f, 0.0f, 0.0f};
    probe.coords[0x102ull] = Vector3{3.0f, 4.0f, 0.0f, 0.0f};    // 5m
    probe.coords[0x103ull] = Vector3{0.0f, 0.0f, 12.0f, 0.0f};   // 12m
    probe.coords[0x104ull] = Vector3{100.0f, 0.0f, 0.0f, 0.0f};  // 100m

    probe.pose_api.size = sizeof(probe.pose_api);
    probe.pose_api.ctx = &probe;
    probe.pose_api.set_override = [](void* ctx, uint64_t ped, uint64_t, const vise_anim_pose_override_v1* ov) noexcept -> vise_status_t {
        auto* pr = static_cast<Probe0340*>(ctx);
        for (auto& e : pr->pose_overrides) {
            if (e.ped == ped && e.bone == ov->bone) {
                e.flags = ov->flags;
                e.pos_x = ov->pos_x;
                e.scale_x = ov->scale_x;
                return VISE_OK;
            }
        }
        pr->pose_overrides.push_back({ped, ov->bone, ov->flags, ov->pos_x, ov->scale_x});
        return VISE_OK;
    };
    probe.pose_api.clear_ped = [](void* ctx, uint64_t ped) noexcept -> vise_status_t {
        auto* pr = static_cast<Probe0340*>(ctx);
        ++pr->pose_clears;
        std::erase_if(pr->pose_overrides, [ped](const PoseRec& r) { return r.ped == ped; });
        return VISE_OK;
    };
    probe.pose_api.clear_owner = [](void*, uint64_t) noexcept -> vise_status_t { return VISE_OK; };
    probe.pose_api.is_hook_active = [](void*) noexcept -> int32_t { return 1; };

    probe.gameui.size = sizeof(probe.gameui);
    probe.gameui.version = VISE_GAMEUI_API_VERSION;
    probe.gameui.available = 1u;
    probe.gameui.ctx = &probe;
    probe.gameui.phone_app_add = [](void* ctx, const char*, const char*, uint64_t, uint32_t* out_id) noexcept -> vise_status_t {
        auto* pr = static_cast<Probe0340*>(ctx);
        if (out_id) *out_id = pr->next_phone_id++;
        return VISE_OK;
    };
    probe.gameui.phone_app_remove = [](void*, uint32_t) noexcept -> vise_status_t { return VISE_OK; };
    probe.gameui.phone_is_open = [](void* ctx, int32_t* out_open) noexcept -> vise_status_t {
        if (out_open) *out_open = static_cast<Probe0340*>(ctx)->phone_open ? 1 : 0;
        return VISE_OK;
    };
    probe.gameui.phone_app_dot = [](void* ctx, uint32_t id, int32_t on) noexcept -> vise_status_t {
        static_cast<Probe0340*>(ctx)->phone_dots[id] = on;
        return VISE_OK;
    };

    CHECK(register_mock_natives(probe) == 0);

    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&probe.natives);

    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.live_game = 0u;
    services.ctx = &probe;
    services.layer = vise_str_view_t{"vh0340-mock", 11u};
    services.hold_saves = &mock_hold_saves;
    services.get_gameui_api = &mock_get_gameui_api;
    services.get_anim_pose_api = &mock_get_pose_api;
    services.capture_frame = &mock_capture_frame;

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(dll_path_w, &services));

    // Post-attach feature probes
    CHECK(getHookFeature("captureScreen") == 1);
    CHECK(getHookFeature("captureScreenState") == 1);
    CHECK(getHookFeature("worldToScreen") == 1);
    CHECK(getHookFeature("worldGetNear") == 1);
    CHECK(getHookFeature("raycast") == 1);
    CHECK(getHookFeature("pedBonesSet") == 1);
    CHECK(getHookFeature("holdPauseSave") == 1);

    // 3. Screenshot capture (Issue #507): bad paths, queue cap 8, 0 -> 1 transition, valid PNG + overlay
    {
        CHECK(captureScreen(nullptr, FALSE) == 0);
        CHECK(captureScreen("", FALSE) == 0);
        CHECK(captureScreen(wide_to_utf8((tmp_root / L"bad.jpg").wstring()).c_str(), FALSE) == 0);
        CHECK(captureScreen(wide_to_utf8((tmp_root / L".png").wstring()).c_str(), FALSE) == 0);
        CHECK(captureScreen(wide_to_utf8((tmp_root / L"missing_subdir" / L"shot.png").wstring()).c_str(), FALSE) == 0);
        CHECK(captureScreenState(0) == -1);
        CHECK(captureScreenState(99999) == -1);

        // Queue 8 pending requests before any tick -> all 8 return id > 0 and state 0; 9th refused with 0!
        std::array<int, 8> ids{};
        std::array<std::filesystem::path, 8> paths{};
        for (size_t i = 0u; i < 8u; ++i) {
            paths[i] = tmp_root / (L"cap_" + std::to_wstring(i) + L".png");
            ids[i] = captureScreen(wide_to_utf8(paths[i].wstring()).c_str(), (i == 7u) ? TRUE : FALSE);
            CHECK(ids[i] > 0);
            CHECK(captureScreenState(ids[i]) == 0);
        }
        const std::filesystem::path ninth = tmp_root / L"cap_9.png";
        CHECK(captureScreen(wide_to_utf8(ninth.wstring()).c_str(), FALSE) == 0);

        // Draw an overlay rect so capture #7 (overlay == TRUE) composites it!
        drawRect(0.0f, 0.0f, 1.0f, 1.0f, 0xFF0000FFu);

        // Dispatch a frame tick to trigger capture worker.
        CHECK(core.dispatch_key('W', true, VISE_KEY_MOD_NONE) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);

        for (size_t i = 0u; i < 8u; ++i) {
            CHECK(wait_for_capture(ids[i], 1));
            const std::string bytes = read_file_str(paths[i]);
            CHECK(bytes.size() > 32u);
            static constexpr unsigned char kPngSig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
            CHECK(std::memcmp(bytes.data(), kPngSig, 8u) == 0);
        }
        // Overlay shot (solid red) must differ from raw shot (solid blue)!
        CHECK(read_file_str(paths[0]) != read_file_str(paths[7]));
        CHECK(probe.cap_calls.load() == 8);
    }

    // 4. getTextHeight (before viewport = 0, after HUD viewport > size, multi-line > single-line)
    {
        CHECK(getTextHeight("Hello", 0.04f, 0) == 0.0f);
        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.viewport_width = 1280.0f;
        draw.viewport_height = 720.0f;
        core.dispatch_hud(&draw);

        CHECK(getTextHeight(nullptr, 0.04f, 0) == 0.0f);
        CHECK(getTextHeight("", 0.04f, 0) == 0.0f);
        CHECK(getTextHeight("Hello", 0.0f, 0) == 0.0f);
        CHECK(getTextHeight("Hello", std::numeric_limits<float>::quiet_NaN(), 0) == 0.0f);

        const float h1 = getTextHeight("Hello", 0.04f, 0);
        const float h2 = getTextHeight("Hello\nWorld", 0.04f, 0);
        const float h3 = getTextHeight("Line 1\nLine 2\nLine 3", 0.04f, 0);
        CHECK(h1 > 0.04f && h1 < 0.2f);
        CHECK(h2 > h1 * 1.6f && h2 < h1 * 2.5f);
        CHECK(h3 > h2 * 1.25f);
    }

    // 5. Off-script rejections for script-thread exports
    {
        float sx = 1.0f, sy = 1.0f;
        const Vector3 p0{1.0f, 2.0f, 3.0f, 0.0f};
        CHECK(worldToScreen(&p0, &sx, &sy) == FALSE && sx == -1.0f && sy == -1.0f);
        CHECK(worldGetNear(VH_WORLD_PEDS, &p0, 10.0f, nullptr, 0) == -1);
        VhRayHit hit{};
        CHECK(raycast(&p0, &p0, VH_RAY_ALL, Entity{}, VH_RAY_GLASS_STOPS, &hit) == -1);
        VhBonePose bp{};
        CHECK(pedBonesSet(Entity{1u, 1u}, &bp, 1, sizeof(bp)) == -1);
        CHECK(holdPauseSave(1000u, "off thread") == FALSE);
    }

    // 6. Script-thread tests (worldToScreen, worldGetNear, raycast, pedBonesSet, gameState, phoneAppBadge, holdPauseSave, keyIsDown, holdGamePad)
    {
        const HMODULE self_mod = GetModuleHandleW(nullptr);
        scriptRegister(self_mod, &script_test_0340);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(probe.script_ran);
        CHECK(probe.world_ok);
        CHECK(probe.raycast_ok);
        CHECK(probe.bones_ok);
        CHECK(probe.state_ok);
        CHECK(probe.phone_badge_ok);
        CHECK(probe.pause_save_ok);
        CHECK(probe.key_and_pad_ok);
        scriptUnregister(self_mod);
        CHECK(core.dispatch(0.016) == VISE_OK);
    }

    // 7. Plugin config & modLog (caller DLL + explicit *In + protected files + external version + 1MB rotation)
    {
        const std::filesystem::path ini_in = tmp_root / L"plugin_custom.ini";
        const std::string ini_in_u8 = wide_to_utf8(ini_in.wstring());
        {
            std::ofstream f(ini_in, std::ios::binary | std::ios::trunc);
            f << "; header comment\r\n"
              << "rootKey = rootVal ; keep this comment\r\n"
              << "[Main]\r\n"
              << "count = 42 ; inline\r\n"
              << "hexVal = 0x2A\r\n"
              << "ratio = 3.25\r\n"
              << "flag = on\r\n";
        }

        // Protected file refusals
        CHECK(configSetIn(wide_to_utf8((tmp_root / L"ViceHook.ini").wstring()).c_str(), "s", "k", "1") == FALSE);
        CHECK(configSetIn(wide_to_utf8((tmp_root / L"ViceMenu.ini").wstring()).c_str(), "s", "k", "1") == FALSE);
        CHECK(configSetIn(wide_to_utf8((tmp_root / L"vise.ini").wstring()).c_str(), "s", "k", "1") == FALSE);
        CHECK(configSetIn(wide_to_utf8((tmp_root / L"Foo.manifest.ini").wstring()).c_str(), "s", "k", "1") == FALSE);
        CHECK(configSetIn("relative.ini", "s", "k", "1") == FALSE);
        CHECK(configSetIn(wide_to_utf8((tmp_root / L"bad.txt").wstring()).c_str(), "s", "k", "1") == FALSE);

        // Invalid key/value refusals
        CHECK(configSetIn(ini_in_u8.c_str(), "Main", "bad=key", "1") == FALSE);
        CHECK(configSetIn(ini_in_u8.c_str(), "Main", "k", "val ; comment") == FALSE);
        CHECK(configSetIn(ini_in_u8.c_str(), "Main", "k", "line1\nline2") == FALSE);

        char sbuf[128]{};
        CHECK(configGetStringIn(ini_in_u8.c_str(), nullptr, "ROOTKEY", nullptr, sbuf, sizeof(sbuf)) == 7);
        CHECK(std::strcmp(sbuf, "rootVal") == 0);
        CHECK(configGetStringIn(ini_in_u8.c_str(), "main", "missing", nullptr, sbuf, sizeof(sbuf)) == -1);
        CHECK(configGetStringIn(ini_in_u8.c_str(), "main", "missing", "fallback", sbuf, sizeof(sbuf)) == 8);
        CHECK(std::strcmp(sbuf, "fallback") == 0);

        const int v0 = configVersionIn(ini_in_u8.c_str());
        // configSetIn preserves comments & does not bump external version
        CHECK(configSetIn(ini_in_u8.c_str(), "Main", "count", "99") == TRUE);
        CHECK(configVersionIn(ini_in_u8.c_str()) == v0);
        const std::string saved_ini = read_file_str(ini_in);
        CHECK(saved_ini.find("; header comment") != std::string::npos);
        CHECK(saved_ini.find("; inline") != std::string::npos);
        CHECK(saved_ini.find("99") != std::string::npos);

        // Delete key with null value
        CHECK(configSetIn(ini_in_u8.c_str(), "Main", "flag", nullptr) == TRUE);
        CHECK(configGetStringIn(ini_in_u8.c_str(), "Main", "flag", nullptr, sbuf, sizeof(sbuf)) == -1);

        // External modification bumps configVersionIn
        {
            std::ofstream f(ini_in, std::ios::binary | std::ios::app);
            f << "addedOutside=yes\r\n";
        }
        const int v1 = configVersionIn(ini_in_u8.c_str());
        CHECK(v1 > v0);
        CHECK(configGetStringIn(ini_in_u8.c_str(), "Main", "addedOutside", nullptr, sbuf, sizeof(sbuf)) == 3);
        CHECK(std::strcmp(sbuf, "yes") == 0);

        // Caller-resolved configGetInt/Float/Bool/String/Set/Version
        CHECK(configSet("Settings", "num", "0x10") == TRUE);
        CHECK(configSet("Settings", "flt", "1.75") == TRUE);
        CHECK(configSet("Settings", "en", "true") == TRUE);
        CHECK(configGetInt("Settings", "num", -1) == 16);
        CHECK(std::fabs(configGetFloat("Settings", "flt", 0.0f) - 1.75f) < 1e-4f);
        CHECK(configGetBool("Settings", "en", FALSE) == TRUE);
        CHECK(configGetString("Settings", "en", "", sbuf, sizeof(sbuf)) == 4);
        CHECK(configVersion() >= 0);

        // modLogIn: protected refusal, >1MB line refusal, normal write & 1MB rotation to .old.log
        const std::filesystem::path log_in = tmp_root / L"mymod.log";
        const std::filesystem::path old_log_in = tmp_root / L"mymod.old.log";
        const std::string log_in_u8 = wide_to_utf8(log_in.wstring());
        CHECK(modLogIn(wide_to_utf8((tmp_root / L"ViceHook.log").wstring()).c_str(), "nope") == FALSE);
        CHECK(modLogIn(log_in_u8.c_str(), nullptr) == FALSE);
        const std::string oversized(1024u * 1024u + 16u, 'A');
        CHECK(modLogIn(log_in_u8.c_str(), oversized.c_str()) == FALSE);

        // Pre-seed log_in over 1MB so the next write rotates it to mymod.old.log
        {
            std::ofstream lf(log_in, std::ios::binary | std::ios::trunc);
            lf << std::string(1024u * 1024u + 128u, 'X');
        }
        CHECK(modLogIn(log_in_u8.c_str(), "hello after rotate") == TRUE);
        CHECK(modLog("caller log hello") == TRUE);
        // Wait for async log worker to flush
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool log_ok = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (std::filesystem::exists(old_log_in, ec) &&
                read_file_str(log_in).find("hello after rotate") != std::string::npos &&
                read_file_str(caller_log).find("caller log hello") != std::string::npos) {
                log_ok = true;
                break;
            }
            Sleep(10);
        }
        CHECK(log_ok);
    }

    // 8. getModAside & turnPluginOn
    {
        attachment.control().record_plugin(vise_str_view_t{"HeldMod.asi", 11u}, VH_PLUGIN_HELD);
        char why[256]{};
        CHECK(getModAside("GoodMod.asi", why, sizeof(why)) == 0 && why[0] == '\0');
        CHECK(getModAside("BadMod.asi", why, sizeof(why)) == 1);
        CHECK(std::string_view(why).find("BadMod.asi+0x12A0") != std::string_view::npos);
        CHECK(getModAside("HeldMod.asi", why, sizeof(why)) == 2);
        CHECK(why[0] != '\0');

        CHECK(turnPluginOn("NotAside.asi") == 0);
        CHECK(turnPluginOn("BadMod.asi") == 1);
        CHECK(getModAside("BadMod.asi", why, sizeof(why)) == 0 && why[0] == '\0');
        CHECK(turnPluginOn("BadMod.asi") == 0);
    }

    // 9. savesState / savesInfo / savesList / savesBackup / savesRestore / savesCancel
    {
        SetEnvironmentVariableW(L"LOCALAPPDATA", local_app.c_str());
        SetEnvironmentVariableW(L"VISE_SAVES_DIR", (tmp_root / L"nonexistent-saves").c_str());
        CHECK(savesState() == VH_SAVES_OFF);
        CHECK(savesBackup() == 0);

        // Seed save files and point VISE_SAVES_DIR at saves_dir
        {
            std::ofstream s1(saves_dir / L"SARC0001", std::ios::binary | std::ios::trunc);
            s1 << "save-payload-1";
            std::ofstream s2(saves_dir / L"SARC0015", std::ios::binary | std::ios::trunc);
            s2 << "autosave-payload-2";
        }
        SetEnvironmentVariableW(L"VISE_SAVES_DIR", saves_dir.c_str());
        CHECK(savesState() == VH_SAVES_IDLE);
        CHECK(savesCancel() == 0);

        // Run a real backup
        CHECK(savesBackup() == 1);
        CHECK(wait_for_saves_idle());
        CHECK(savesState() == VH_SAVES_IDLE);

        char list_buf[2048]{};
        const int list_len = savesList(list_buf, sizeof(list_buf));
        CHECK(list_len > 0);
        const std::string list_str(list_buf);
        CHECK(list_str.find("\"SARC0001\"") != std::string::npos);
        CHECK(list_str.find("\"SARC0015\"") != std::string::npos);

        // Extract backup id from {"id":"...
        const size_t id_pos = list_str.find("\"id\":\"");
        CHECK(id_pos != std::string::npos);
        const size_t id_end = list_str.find('"', id_pos + 6u);
        CHECK(id_end != std::string::npos);
        const std::string backup_id = list_str.substr(id_pos + 6u, id_end - (id_pos + 6u));
        CHECK(!backup_id.empty());

        // Reject traversal / nonexistent ids
        CHECK(savesRestore("../escape") == 0);
        CHECK(savesRestore("missing_backup_id") == 0);

        // Queue restore -> VH_SAVES_PENDING -> savesInfo has save folder & backup id
        CHECK(savesRestore(backup_id.c_str()) == 1);
        CHECK(wait_for_saves_idle());
        CHECK(savesState() == VH_SAVES_PENDING);

        char info_buf[1024]{};
        CHECK(savesInfo(info_buf, sizeof(info_buf)) > 0);
        const std::string info_str(info_buf);
        CHECK(info_str.find(backup_id) != std::string::npos);

        // Cancel restore -> VH_SAVES_IDLE
        CHECK(savesCancel() == 1);
        CHECK(wait_for_saves_idle());
        CHECK(savesState() == VH_SAVES_IDLE);
    }

    // 10. Staleness check: > 520 ms without tick -> keyIsDown == FALSE & gameState has NOT_READY | PAUSED
    {
        Sleep(550);
        CHECK(keyIsDown('W') == FALSE);
        uint32_t known = 0u;
        const uint32_t st = gameState(&known);
        CHECK((known & VH_STATE_NOT_READY) != 0u && (st & VH_STATE_NOT_READY) != 0u);
        CHECK((known & VH_STATE_PAUSED) != 0u && (st & VH_STATE_PAUSED) != 0u);
    }

    attachment.detach();
    std::puts("ViceHook 0.34.0 compatibility tests PASSED");
    return 0;
}
