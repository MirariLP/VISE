#include <vicehook/main.h>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v010.h>
#include <vise/game_ui.hpp>
#include <vise_natives.hpp>
#include <vise_story.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);       \
            return 1;                                                             \
        }                                                                         \
    } while (false)

using vise::core::NativeCallContext;
using vise::core::NativeRegistry;

uint32_t f32_bits(float v) noexcept
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

float bits_f32(uint32_t bits) noexcept
{
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
}

uint64_t pack_xy(float x, float y) noexcept
{
    return static_cast<uint64_t>(f32_bits(x)) | (static_cast<uint64_t>(f32_bits(y)) << 32u);
}

struct MockPhoneApp {
    uint32_t vise_id = 0u;
    std::string name;
    uint64_t icon = 0u;
};

struct MockGameUi {
    std::vector<MockPhoneApp> apps;
    uint32_t next_id = 100u;
    bool home_active = false;
    uint64_t fill_generation = 0u;
    int add_calls = 0;
    int remove_calls = 0;
    bool refuse_add = false;
    bool accept_zero_icon = false;

    vise_gameui_api_v1 make_api() noexcept
    {
        vise_gameui_api_v1 api{};
        api.size = sizeof(api);
        api.version = VISE_GAMEUI_API_VERSION;
        api.available = 1u;
        api.ctx = this;
        api.phone_app_add = [](void* ctx, const char* name, const char*,
                               uint64_t icon_key, uint32_t* out_id) noexcept -> vise_status_t {
            auto& self = *static_cast<MockGameUi*>(ctx);
            ++self.add_calls;
            if (!out_id || !name || name[0] == '\0' ||
                (icon_key == 0u && !self.accept_zero_icon))
                return VISE_ERR_INVALID_ARG;
            *out_id = 0u;
            if (self.refuse_add)
                return VISE_ERR_NOT_SUPPORTED;
            for (auto& existing : self.apps) {
                if (existing.name == name) {
                    existing.icon = icon_key;
                    *out_id = existing.vise_id;
                    return self.home_active ? VISE_OK : VISE_ERR_UNAVAILABLE;
                }
            }
            const uint32_t assigned = self.next_id++;
            self.apps.push_back(MockPhoneApp{assigned, name, icon_key});
            *out_id = assigned;
            return self.home_active ? VISE_OK : VISE_ERR_UNAVAILABLE;
        };
        api.phone_app_remove = [](void* ctx, uint32_t id) noexcept -> vise_status_t {
            auto& self = *static_cast<MockGameUi*>(ctx);
            ++self.remove_calls;
            for (auto it = self.apps.begin(); it != self.apps.end(); ++it) {
                if (it->vise_id == id) {
                    self.apps.erase(it);
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };
        api.phone_home_apps = [](void* ctx, vise_gameui_phone_home_v1* out) noexcept -> vise_status_t {
            auto& self = *static_cast<MockGameUi*>(ctx);
            if (!out)
                return VISE_ERR_INVALID_ARG;
            *out = {};
            out->count = static_cast<uint32_t>(
                std::min<size_t>(self.apps.size(), VISE_GAMEUI_PHONE_HOME_MAX));
            for (uint32_t i = 0; i < out->count; ++i)
                out->apps[i].id = self.apps[i].vise_id;
            return VISE_OK;
        };
        api.phone_screen_state = [](void* ctx, vise_gameui_phone_state_v1* out) noexcept -> vise_status_t {
            auto& self = *static_cast<MockGameUi*>(ctx);
            if (!out || out->size < sizeof(vise_gameui_phone_state_v1))
                return VISE_ERR_INVALID_ARG;
            out->home_active = self.home_active ? 1u : 0u;
            out->home_fill_generation = self.fill_generation;
            return VISE_OK;
        };
        return api;
    }
};

struct V010Fixture {
    NativeRegistry natives;
    MockGameUi phone;

    // Blip mock state
    int next_blip_id = 40;
    uint32_t last_blip_style = 0u;
    Vector3 last_blip_pos{};
    int add_blip_calls = 0;
    int move_blip_calls = 0;
    bool fail_blip_move = false;
    int last_moved_blip = 0;
    Vector3 last_moved_pos{};
    int remove_blip_calls = 0;
    bool fail_blip_remove = false;
    std::vector<int> removed_blips;
    int name_blip_calls = 0;
    int last_named_blip = 0;
    uint32_t last_blip_label = 0u;

    // Entity mock state
    bool entity_exists = true;
    Vector3 entity_pos{10.0f, 20.0f, 30.0f, 0.0f};
    uint64_t entity_coords_alive = ~0ull;

    // Story flow mock state
    bool flow_running = true;
    bool mission_active = false;
    vise::story::FlowStatus flow_status = vise::story::FlowStatus::idle;
    std::vector<uint32_t> active_nodes{0x11110001u, 0x22220002u, 0x33330003u};
    int flow_toggle_calls = 0;

    // Native watch mock state
    std::vector<std::pair<uint64_t, int>> watch_events;
    bool refuse_watch = false;

    // Unload handler mock state
    std::vector<int> unload_order;
    bool unload_spawn_refused = false;
    bool unload_marker_removed = false;
    bool unload_native_allowed_on_script_thread = false;
    bool unload_native_refused_off_thread = false;
    int unload_marker_id = 0;

    // Script fiber stage tracking
    int stage = 0;
    const char* failure = nullptr;
    int follow_blip_id = 0;
    int leftover_blip_id = 0;

    static constexpr uint64_t kWatchableNativeA = 0x123456789ABCDEF0ull;
    static constexpr uint64_t kWatchableNativeB = 0x123456789ABCDEF1ull;
    static constexpr uint64_t kUnknownNative = 0xFEEDFACECAFEBEEFull;

    bool register_natives()
    {
        using namespace vise::natives;
        if (natives.register_native(
                MAP::BLIP_ADD_FOR_COORDS,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    ++s.add_blip_calls;
                    if (call.arg_count != 3u)
                        return VISE_ERR_INVALID_ARG;
                    s.last_blip_style = static_cast<uint32_t>(call.arg_u64(0));
                    const uint64_t xy = call.arg_u64(1);
                    const uint64_t z = call.arg_u64(2);
                    s.last_blip_pos = Vector3{
                        bits_f32(static_cast<uint32_t>(xy & 0xFFFFFFFFu)),
                        bits_f32(static_cast<uint32_t>(xy >> 32u)),
                        bits_f32(static_cast<uint32_t>(z & 0xFFFFFFFFu)),
                        0.0f};
                    call.set_return_i32(s.next_blip_id++);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                MAP::SET_BLIP_COORDS,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    ++s.move_blip_calls;
                    if (s.fail_blip_move)
                        return VISE_ERR_NOT_SUPPORTED;
                    if (call.arg_count != 3u)
                        return VISE_ERR_INVALID_ARG;
                    s.last_moved_blip = static_cast<int>(static_cast<uint32_t>(call.arg_u64(0)));
                    const uint64_t xy = call.arg_u64(1);
                    const uint64_t z = call.arg_u64(2);
                    s.last_moved_pos = Vector3{
                        bits_f32(static_cast<uint32_t>(xy & 0xFFFFFFFFu)),
                        bits_f32(static_cast<uint32_t>(xy >> 32u)),
                        bits_f32(static_cast<uint32_t>(z & 0xFFFFFFFFu)),
                        0.0f};
                    call.set_return_i32(1);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                MAP::REMOVE_BLIP,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    ++s.remove_blip_calls;
                    if (s.fail_blip_remove)
                        return VISE_ERR_NOT_SUPPORTED;
                    if (call.arg_count != 1u || call.arg_u64(0) == 0u)
                        return VISE_ERR_INVALID_ARG;
                    auto* ptr = reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(call.arg_u64(0)));
                    s.removed_blips.push_back(static_cast<int>(*ptr));
                    *ptr = 0u;
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                MAP::_BLIP_SET_TEXT_BY_HASH,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    ++s.name_blip_calls;
                    if (call.arg_count != 2u)
                        return VISE_ERR_INVALID_ARG;
                    s.last_named_blip = static_cast<int>(static_cast<uint32_t>(call.arg_u64(0)));
                    s.last_blip_label = static_cast<uint32_t>(call.arg_u64(1));
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                ENTITY::DOES_ENTITY_EXIST,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    call.set_return_i32(s.entity_exists ? 1 : 0);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                ENTITY::GET_ENTITY_COORDS,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    s.entity_coords_alive = call.arg_count >= 3u ? call.arg_u64(2) : ~0ull;
                    call.set_return_u64(pack_xy(s.entity_pos.x, s.entity_pos.y), 0u);
                    call.set_return_u64(static_cast<uint64_t>(f32_bits(s.entity_pos.z)), 1u);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                vise::story::flow_is_running_hash,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    call.set_return_i32(s.flow_running ? 1 : 0);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                vise::story::mission_active_hash,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    call.set_return_i32(s.mission_active ? 1 : 0);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                vise::story::flow_status_hash,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    call.set_return_u64(0u, 0u);
                    call.set_return_i32(static_cast<int32_t>(s.flow_status), 1u);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                vise::story::flow_active_count_hash,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    call.set_return_u64(static_cast<uint32_t>(s.active_nodes.size()), 0u);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        if (natives.register_native(
                vise::story::flow_active_node_hash,
                [](void* user, NativeCallContext& call) noexcept -> vise_status_t {
                    auto& s = *static_cast<V010Fixture*>(user);
                    const uint32_t idx = static_cast<uint32_t>(call.arg_u64(0));
                    call.set_return_u64(idx < s.active_nodes.size() ? s.active_nodes[idx] : 0u, 0u);
                    return VISE_OK;
                },
                this) != VISE_OK)
            return false;

        auto noop = [](void*, NativeCallContext& call) noexcept -> vise_status_t {
            call.set_return_u64(1u, 0u);
            return VISE_OK;
        };
        if (natives.register_native(kWatchableNativeA, noop, nullptr) != VISE_OK ||
            natives.register_native(kWatchableNativeB, noop, nullptr) != VISE_OK ||
            natives.register_native(PLAYER::PLAYER_PED_ID, noop, nullptr) != VISE_OK)
            return false;

        return true;
    }
};

V010Fixture* g_fx = nullptr;

volatile int g_watcher_sink = 0;

void watcher_1(uint64_t, const uint64_t*, int, const uint64_t*) { g_watcher_sink = 1; }
void watcher_2(uint64_t, const uint64_t*, int, const uint64_t*) { g_watcher_sink = 2; }
void watcher_3(uint64_t, const uint64_t*, int, const uint64_t*) { g_watcher_sink = 3; }
void watcher_4(uint64_t, const uint64_t*, int, const uint64_t*) { g_watcher_sink = 4; }
void watcher_5(uint64_t, const uint64_t*, int, const uint64_t*) { g_watcher_sink = 5; }

void unload_first()
{
    auto& fx = *g_fx;
    fx.unload_order.push_back(1);
    // scriptWait returns immediately and spawning is refused inside unload handlers.
    scriptWait(50);
    Object obj{};
    fx.unload_spawn_refused = (spawnObject(0x1234ull, Vector3{1.f, 2.f, 3.f}, &obj) == FALSE) &&
                              (giveWeapon(Ped{1, 2}, 0x63701876u) == FALSE);
    // Script-thread exports like mapMarkerRemove and natives work inside unload handlers
    // when invoked on the script thread (#466).
    if (fx.unload_marker_id != 0)
        fx.unload_marker_removed = (mapMarkerRemove(fx.unload_marker_id) == TRUE);
    nativeInit(vise::natives::PLAYER::PLAYER_PED_ID);
    const uint64_t* nat_ret = nativeCall();
    fx.unload_native_allowed_on_script_thread = (nat_ret != nullptr && nat_ret[0] == 1u);
    // Reentrant registration during unload must not deadlock.
    unloadHandlerRegister(reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xA101u)), &unload_first);
}

void unload_faulting()
{
    g_fx->unload_order.push_back(2);
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
}

void unload_third()
{
    g_fx->unload_order.push_back(3);
}

void unload_other_module()
{
    g_fx->unload_order.push_back(99);
    nativeInit(vise::natives::PLAYER::PLAYER_PED_ID);
    const uint64_t* nat_ret = nativeCall();
    g_fx->unload_native_refused_off_thread = (nat_ret == nullptr || nat_ret[0] == 0u);
}

int run_fiber_checks(V010Fixture& fx)
{
    // --- Phone apps ---
    CHECK(phoneAppAdd(0u, 0xC25D6A6B7CA1E49Full) == FALSE);
    CHECK(phoneAppAdd(0x1001u, 0u) == FALSE);
    fx.phone.accept_zero_icon = true;
    const int zero_icon_adds = fx.phone.add_calls;
    CHECK(phoneAppAdd(0x10A0u, 0ull) == TRUE);
    CHECK(fx.phone.add_calls == zero_icon_adds + 1);
    CHECK(!fx.phone.apps.empty() && fx.phone.apps.back().icon == 0ull);
    CHECK(phoneAppRemove(0x10A0u) == TRUE);
    fx.phone.accept_zero_icon = false;
    CHECK(phoneAppRemove(0u) == FALSE);
    CHECK(phoneAppRemove(0x1001u) == FALSE);
    CHECK(phoneAppShown(0u) == -1);
    CHECK(phoneAppShown(0x1001u) == -1);

    // Phone closed: phone_app_add returns VISE_ERR_UNAVAILABLE with queued id -> TRUE, shown == 0.
    CHECK(phoneAppAdd(0x1001u, 0xAAAA0001ull) == TRUE);
    CHECK(phoneAppShown(0x1001u) == 0);
    // Re-adding same id updates icon without consuming a second slot.
    CHECK(phoneAppAdd(0x1001u, 0xAAAA0002ull) == TRUE);
    CHECK(fx.phone.apps.size() == 1u && fx.phone.apps[0].icon == 0xAAAA0002ull);

    // Simulate two phone home fills.
    fx.phone.home_active = true;
    fx.phone.fill_generation = 1u;
    CHECK(phoneAppShown(0x1001u) == 1);
    fx.phone.fill_generation = 2u;
    CHECK(phoneAppShown(0x1001u) == 2);

    // Fill remaining 5 slots (total 6); 7th distinct id fails.
    for (uint32_t i = 2u; i <= 6u; ++i)
        CHECK(phoneAppAdd(0x1000u + i, 0xBBBB0000ull + i) == TRUE);
    CHECK(phoneAppAdd(0x1007u, 0xBBBB0007ull) == FALSE);

    // Removing one frees a slot and reports -1 / FALSE afterward.
    CHECK(phoneAppRemove(0x1006u) == TRUE);
    CHECK(phoneAppRemove(0x1006u) == FALSE);
    CHECK(phoneAppShown(0x1006u) == -1);
    CHECK(phoneAppAdd(0x1007u, 0xBBBB0007ull) == TRUE);

    // --- Map markers ---
    const float nan_f = std::numeric_limits<float>::quiet_NaN();
    const float inf_f = std::numeric_limits<float>::infinity();
    CHECK(mapMarkerAdd(Vector3{nan_f, 0.f, 0.f}, 0u) == 0);
    CHECK(mapMarkerAdd(Vector3{0.f, inf_f, 0.f}, VH_MARKER_OBJECTIVE) == 0);
    CHECK(mapMarkerAddForEntity(Entity{}, VH_MARKER_FRIENDLY) == 0);
    CHECK(mapMarkerMove(0, Vector3{1.f, 2.f, 3.f}) == FALSE);
    CHECK(mapMarkerMove(9999, Vector3{1.f, 2.f, 3.f}) == FALSE);
    CHECK(mapMarkerRemove(0) == FALSE);
    CHECK(mapMarkerRemove(9999) == FALSE);
    CHECK(mapMarkerName(0, 0x1234u) == FALSE);
    CHECK(mapMarkerName(9999, 0x1234u) == FALSE);

    // Default style 0 -> VH_MARKER_WAYPOINT.
    const int m1 = mapMarkerAdd(Vector3{1.5f, 2.5f, 3.5f}, 0u);
    CHECK(m1 == 40 && fx.last_blip_style == VH_MARKER_WAYPOINT);
    CHECK(std::fabs(fx.last_blip_pos.x - 1.5f) < 0.001f &&
          std::fabs(fx.last_blip_pos.y - 2.5f) < 0.001f &&
          std::fabs(fx.last_blip_pos.z - 3.5f) < 0.001f);
    CHECK(mapMarkerName(m1, 0xCAFE1234u) == TRUE &&
          fx.last_named_blip == m1 && fx.last_blip_label == 0xCAFE1234u);
    CHECK(mapMarkerMove(m1, Vector3{9.0f, 8.0f, 7.0f}) == TRUE &&
          fx.last_moved_blip == m1 && std::fabs(fx.last_moved_pos.x - 9.0f) < 0.001f);
    CHECK(mapMarkerRemove(m1) == TRUE && !fx.removed_blips.empty() && fx.removed_blips.back() == m1);
    CHECK(mapMarkerMove(m1, Vector3{0.f, 0.f, 0.f}) == FALSE);
    CHECK(mapMarkerName(m1, 1u) == FALSE);
    CHECK(mapMarkerRemove(m1) == FALSE);

    // Entity marker creation & non-existent entity rejection.
    fx.entity_exists = false;
    CHECK(mapMarkerAddForEntity(Entity{11u, 22u}, VH_MARKER_SAFEHOUSE) == 0);
    fx.entity_exists = true;
    fx.entity_pos = Vector3{10.f, 20.f, 30.f};
    const int m_ent = mapMarkerAddForEntity(Entity{11u, 22u}, VH_MARKER_SAFEHOUSE);
    CHECK(m_ent == 41 && fx.last_blip_style == VH_MARKER_SAFEHOUSE);
    CHECK(fx.entity_coords_alive == 0ull);
    fx.follow_blip_id = m_ent;

    // Two extra markers to test explicit removal in unload handler + automatic cleanup on before_unload.
    fx.unload_marker_id = mapMarkerAdd(Vector3{5.f, 5.f, 5.f}, VH_MARKER_OBJECTIVE);
    fx.leftover_blip_id = mapMarkerAdd(Vector3{6.f, 6.f, 6.f}, VH_MARKER_FRIENDLY);
    CHECK(fx.unload_marker_id == 42 && fx.leftover_blip_id == 43);

    // A failed native must keep the marker so a later call can still move or remove it.
    fx.fail_blip_move = true;
    const int sticky = mapMarkerAdd(Vector3{4.f, 5.f, 6.f}, VH_MARKER_FRIENDLY);
    CHECK(sticky != 0);
    CHECK(mapMarkerMove(sticky, Vector3{1.f, 1.f, 1.f}) == FALSE);
    CHECK(mapMarkerMove(sticky, Vector3{1.f, 1.f, 1.f}) == FALSE);
    fx.fail_blip_move = false;
    CHECK(mapMarkerMove(sticky, Vector3{4.f, 5.f, 6.f}) == TRUE);
    fx.fail_blip_remove = true;
    CHECK(mapMarkerRemove(sticky) == FALSE);
    CHECK(mapMarkerRemove(sticky) == FALSE);
    fx.fail_blip_remove = false;
    CHECK(mapMarkerRemove(sticky) == TRUE);
    CHECK(mapMarkerRemove(sticky) == FALSE);

    // --- Story flow ---
    CHECK(getFlowState(nullptr) == FALSE);
    VhFlow flow{};
    CHECK(getFlowState(&flow) == TRUE);
    CHECK(flow.running == TRUE && flow.ticking == TRUE && flow.busy == FALSE && flow.activeNodes == 3);

    // Active mission pauses ticking.
    fx.mission_active = true;
    CHECK(getFlowState(&flow) == TRUE);
    CHECK(flow.running == TRUE && flow.ticking == FALSE && flow.busy == FALSE);
    fx.mission_active = false;

    // Busy while jump is queued/running: setFlowRunning refuses both.
    fx.flow_status = vise::story::FlowStatus::running;
    CHECK(getFlowState(&flow) == TRUE && flow.busy == TRUE);
    CHECK(setFlowRunning(FALSE) == FALSE && setFlowRunning(TRUE) == FALSE);
    fx.flow_status = vise::story::FlowStatus::idle;

    // No-op when already in desired state.
    CHECK(setFlowRunning(TRUE) == TRUE && fx.flow_toggle_calls == 0);
    // Stop while ticking -> allowed, and restarting what we stopped -> allowed.
    CHECK(setFlowRunning(FALSE) == TRUE && fx.flow_toggle_calls == 1 && !fx.flow_running);
    CHECK(getFlowState(&flow) == TRUE && flow.running == FALSE && flow.ticking == FALSE);
    CHECK(setFlowRunning(TRUE) == TRUE && fx.flow_toggle_calls == 2 && fx.flow_running);

    // Stopped externally (e.g. by game/mission) -> setFlowRunning(TRUE) refuses.
    fx.flow_running = false;
    CHECK(setFlowRunning(TRUE) == FALSE && fx.flow_toggle_calls == 2);
    fx.flow_running = true;

    // getFlowActiveNodes: null/0 count, negative cap, partial cap, full cap.
    CHECK(getFlowActiveNodes(nullptr, -1) == -1);
    CHECK(getFlowActiveNodes(nullptr, 0) == 3);
    uint32_t nodes_buf[4]{0xDEADu, 0xDEADu, 0xDEADu, 0xDEADu};
    CHECK(getFlowActiveNodes(nodes_buf, 2) == 3);
    CHECK(nodes_buf[0] == 0x11110001u && nodes_buf[1] == 0x22220002u && nodes_buf[2] == 0xDEADu);
    CHECK(getFlowActiveNodes(nodes_buf, 4) == 3);
    CHECK(nodes_buf[2] == 0x33330003u && nodes_buf[3] == 0xDEADu);

    // --- Native watch ---
    CHECK(nativeWatch(0u, &watcher_1) == FALSE);
    CHECK(nativeWatch(vise::natives::PLAYER::PLAYER_PED_ID, &watcher_1) == FALSE);
    CHECK(nativeWatch(V010Fixture::kUnknownNative, &watcher_1) == FALSE);
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, nullptr) == FALSE);

    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_1) == TRUE);
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_1) == TRUE); // duplicate deduped
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_2) == TRUE);
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_3) == TRUE);
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_4) == TRUE);
    CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_5) == FALSE); // >4 rejected
    CHECK(fx.watch_events.size() == 1u &&
          fx.watch_events[0].first == V010Fixture::kWatchableNativeA &&
          fx.watch_events[0].second == 1);

    fx.refuse_watch = true;
    CHECK(nativeWatch(V010Fixture::kWatchableNativeB, &watcher_1) == FALSE);
    fx.refuse_watch = false;

    return 0;
}

void v010_script()
{
    auto& fx = *g_fx;
    if (run_fiber_checks(fx) != 0) {
        fx.failure = "v0.10.1 script fiber checks failed";
        return;
    }
    fx.stage = 1;
    WAIT(0);

    // After tick 2 moved the entity-following blip, mapMarkerMove ends following.
    if (mapMarkerMove(fx.follow_blip_id, Vector3{100.f, 200.f, 300.f}) != TRUE) {
        fx.failure = "mapMarkerMove failed to end entity following";
        return;
    }
    fx.stage = 2;
    for (;;)
        WAIT(100);
}

struct NativeWatchProbe {
    vise_vh_native_post_fn post = nullptr;
    void* post_ctx = nullptr;
    int taps = 0;
    int unbinds = 0;
    int stage = 0;
    bool null_refused = false;
    bool wired = false;
    bool marker_blocked = false;
    bool nested_refused = false;
    int good_hits = 0;
    int fault_hits = 0;
    int seen_argc = -1;
    uint64_t seen_arg = 0;
    uint64_t seen_ret = 0;
    bool survivor = false;
};

NativeWatchProbe* g_watch_probe = nullptr;

void watch_probe_good(uint64_t id, const uint64_t* args, int argc, const uint64_t* ret)
{
    auto* probe = g_watch_probe;
    if (!probe)
        return;
    ++probe->good_hits;
    probe->seen_argc = argc;
    if (args && argc > 0)
        probe->seen_arg = args[0];
    if (ret)
        probe->seen_ret = *ret;
    probe->marker_blocked = (mapMarkerAdd(Vector3{1.f, 2.f, 3.f}, VH_MARKER_FRIENDLY) == 0);
    probe->nested_refused = (nativeWatch(id, &watch_probe_good) == FALSE);
}

void watch_probe_fault(uint64_t, const uint64_t*, int, const uint64_t*)
{
    if (g_watch_probe)
        ++g_watch_probe->fault_hits;
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
}

int VISE_CALL probe_native_tap(void*, uint64_t, int add, vise_vh_native_post_fn post, void* post_ctx)
{
    auto* probe = g_watch_probe;
    if (!probe)
        return add ? 0 : 1;
    if (add) {
        probe->post = post;
        probe->post_ctx = post_ctx;
        ++probe->taps;
        return 1;
    }
    ++probe->unbinds;
    probe->post = nullptr;
    probe->post_ctx = nullptr;
    return 1;
}

void watch_probe_script()
{
    auto* probe = g_watch_probe;
    probe->null_refused = (nativeWatch(V010Fixture::kWatchableNativeA, &watch_probe_good) == FALSE);
    probe->stage = 1;
    WAIT(0);

    const BOOL added_good = nativeWatch(V010Fixture::kWatchableNativeA, &watch_probe_good);
    const BOOL added_fault = nativeWatch(V010Fixture::kWatchableNativeA, &watch_probe_fault);
    probe->wired = (added_good == TRUE && added_fault == TRUE && probe->taps == 1 && probe->post != nullptr);
    if (probe->post) {
        const uint64_t arg = 0xA11CE5ull;
        probe->post(probe->post_ctx, V010Fixture::kWatchableNativeA, &arg, 1u, 0xBEEFull);
        const int good_after = probe->good_hits;
        const int fault_after = probe->fault_hits;
        probe->post(probe->post_ctx, V010Fixture::kWatchableNativeA, &arg, 1u, 0xCAFEull);
        probe->survivor = (good_after == 1 && fault_after == 1 && probe->good_hits == 2 &&
                           probe->fault_hits == 1 && probe->unbinds == 0 && probe->taps == 1);
    }
    probe->survivor = probe->survivor &&
                      (nativeWatch(V010Fixture::kWatchableNativeA, &watch_probe_good) == TRUE) &&
                      probe->taps == 1 && probe->unbinds == 0;
    probe->stage = 2;
    for (;;)
        WAIT(100);
}

} // namespace

int test_vicehook_010()
{
    // 1. Export table completeness & version/ABI verification.
    static_assert(sizeof(VhFlow) == 16);
    static_assert(VH_MARKER_WAYPOINT == 0x85C4987Bu);
    static_assert(VH_MARKER_FRIENDLY == 0xFAAB68A9u);
    static_assert(VH_MARKER_OBJECTIVE == 0x1857A152u);
    static_assert(VH_MARKER_SAFEHOUSE == 0xFA79D23Fu);

    const HMODULE dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t file[MAX_PATH]{};
    CHECK(dll && GetModuleFileNameW(dll, file, MAX_PATH) > 0);
    constexpr const char* v010_exports[] = {
        "keyToText",
        "getTextWidth",
        "unloadHandlerRegister",
        "nativeWatch",
        "phoneAppAdd",
        "phoneAppRemove",
        "phoneAppShown",
        "mapMarkerAdd",
        "mapMarkerAddForEntity",
        "mapMarkerMove",
        "mapMarkerRemove",
        "mapMarkerName",
        "getFlowState",
        "setFlowRunning",
        "getFlowActiveNodes",
    };
    for (size_t i = 0; i < std::size(v010_exports); ++i) {
        const WORD ordinal = static_cast<WORD>(63u + i);
        const auto addr = GetProcAddress(dll, v010_exports[i]);
        CHECK(addr != nullptr && addr == GetProcAddress(dll, MAKEINTRESOURCEA(ordinal)));
    }
    CHECK(getHookVersion() == 0x002200u);

    // 2. keyToText edge cases (any thread, no host required).
    {
        char buf[16]{'X', 'X', 'X', '\0'};
        CHECK(keyToText(0u, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_F1, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_LEFT, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_RETURN, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_BACK, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_ESCAPE, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_GAMEPAD_A, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(0x1000u, buf, sizeof(buf)) == 0 && buf[0] == '\0');
        CHECK(keyToText(VK_SPACE, nullptr, 0) == 1);
        CHECK(keyToText(VK_SPACE, buf, 0) == 1);
        CHECK(keyToText(VK_SPACE, buf, -4) == 1);
        CHECK(keyToText(VK_SPACE, buf, 1) == 1 && buf[0] == '\0');
        CHECK(keyToText(VK_SPACE, buf, sizeof(buf)) == 1 && std::string_view(buf) == " ");
        const int a_len = keyToText('A', buf, sizeof(buf));
        CHECK(a_len >= 1 && buf[0] != '\0');
    }

    // 3. Setup offline host + services fixture.
    V010Fixture fx{};
    CHECK(fx.register_natives());
    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&fx.natives);
    std::array<uint8_t, 64> fake_image{};
    core.set_target_image(reinterpret_cast<uintptr_t>(fake_image.data()), fake_image.size(),
                          1794606036u, "1.0.2.1");

    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.ctx = &fx;
    services.get_gameui_api = [](void* ctx, void* out_api, uint32_t api_size) -> int {
        auto& s = *static_cast<V010Fixture*>(ctx);
        if (!out_api || api_size < sizeof(uint32_t))
            return 0;
        const vise_gameui_api_v1 api = s.phone.make_api();
        const uint32_t copy_bytes = std::min<uint32_t>(api_size, static_cast<uint32_t>(sizeof(api)));
        std::memcpy(out_api, &api, copy_bytes);
        std::memcpy(out_api, &copy_bytes, sizeof(copy_bytes));
        return 1;
    };
    services.set_flow_running = [](void* ctx, int run) -> int {
        auto& s = *static_cast<V010Fixture*>(ctx);
        ++s.flow_toggle_calls;
        s.flow_running = (run != 0);
        return 1;
    };
    services.native_watch = [](void* ctx, uint64_t id, int add) -> int {
        auto& s = *static_cast<V010Fixture*>(ctx);
        if (add && s.refuse_watch)
            return 0;
        s.watch_events.emplace_back(id, add);
        return 1;
    };

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(file, &services));

    // 4. getTextWidth edge cases & viewport scaling.
    {
        const float nan_f = std::numeric_limits<float>::quiet_NaN();
        const float inf_f = std::numeric_limits<float>::infinity();
        // Before HUD viewport is known -> 0.
        CHECK(getTextWidth("Hello", 0.03f) == 0.0f);

        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.viewport_width = 1920.0f;
        draw.viewport_height = 1080.0f;
        CHECK(core.dispatch_hud(&draw) == VISE_OK);

        CHECK(getTextWidth(nullptr, 0.03f) == 0.0f);
        CHECK(getTextWidth("", 0.03f) == 0.0f);
        CHECK(getTextWidth("Hello", 0.0f) == 0.0f);
        CHECK(getTextWidth("Hello", -0.05f) == 0.0f);
        CHECK(getTextWidth("Hello", nan_f) == 0.0f);
        CHECK(getTextWidth("Hello", inf_f) == 0.0f);
        CHECK(getTextWidth("Hello", 2.0e6f) == 0.0f);

        const float w_hello = getTextWidth("Hello", 0.03f);
        const float w_hello_sp = getTextWidth("Hello ", 0.03f);
        const float w_longer = getTextWidth("Hello World", 0.03f);
        const float w_spaces = getTextWidth("   ", 0.03f);
        CHECK(w_hello > 0.0f && w_hello < 0.5f);
        CHECK(w_hello_sp > w_hello);
        CHECK(w_longer > w_hello_sp);
        CHECK(w_spaces > 0.0f);

        // Minimum 6px height clamp.
        const float w_tiny = getTextWidth("Hello", 0.0001f);
        const float w_six = getTextWidth("Hello", 6.0f / 1080.0f);
        CHECK(w_tiny > 0.0f && std::fabs(w_tiny - w_six) < 1.0e-5f);

        // Viewport resize changes normalized width.
        draw.viewport_width = 960.0f;
        CHECK(core.dispatch_hud(&draw) == VISE_OK);
        const float w_half = getTextWidth("Hello", 0.03f);
        CHECK(std::fabs(w_half - (w_hello * 2.0f)) < 0.002f);
    }

    // 5. Off-fiber guards for script-fiber-only exports.
    {
        VhFlow flow{TRUE, TRUE, TRUE, 7};
        CHECK(getFlowState(&flow) == FALSE);
        CHECK(flow.running == FALSE && flow.ticking == FALSE && flow.busy == FALSE && flow.activeNodes == 0);
        CHECK(setFlowRunning(TRUE) == FALSE);
        CHECK(getFlowActiveNodes(nullptr, 0) == -1);
        CHECK(nativeWatch(V010Fixture::kWatchableNativeA, &watcher_1) == FALSE);
        CHECK(phoneAppAdd(0x2001u, 0x1234ull) == FALSE);
        CHECK(phoneAppRemove(0x2001u) == FALSE);
        CHECK(phoneAppShown(0x2001u) == -1);
        CHECK(mapMarkerAdd(Vector3{1.f, 2.f, 3.f}, 0u) == 0);
        CHECK(mapMarkerAddForEntity(Entity{1u, 2u}, 0u) == 0);
    }

    // 6. Run script fiber checks + per-frame entity marker following + unload handlers & cleanup.
    g_fx = &fx;
    const HMODULE mod_a = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xA101u));
    const HMODULE mod_b = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xB202u));

    // Register unload handlers (null guards, dedup, order, faulting handler, second module).
    unloadHandlerRegister(nullptr, &unload_first);
    unloadHandlerRegister(mod_a, nullptr);
    unloadHandlerRegister(mod_a, &unload_first);
    unloadHandlerRegister(mod_a, &unload_first); // duplicate ignored
    unloadHandlerRegister(mod_a, &unload_faulting);
    unloadHandlerRegister(mod_a, &unload_third);
    unloadHandlerRegister(mod_b, &unload_other_module);

    scriptRegister(mod_a, &v010_script);
    // Tick 1: runs fiber checks up to stage 1.
    CHECK(core.dispatch(0.016) == VISE_OK && fx.stage == 1 && !fx.failure);

    // Move entity and dispatch tick 2: bridge_tick updates the following marker, then fiber moves it manually.
    fx.entity_pos = Vector3{50.f, 60.f, 70.f};
    const int moves_before_tick2 = fx.move_blip_calls;
    CHECK(core.dispatch(0.016) == VISE_OK && fx.stage == 2 && !fx.failure);
    // Tick 2: 1 follow move by bridge_tick + 1 manual mapMarkerMove in fiber.
    CHECK(fx.move_blip_calls == moves_before_tick2 + 2);
    CHECK(fx.last_moved_blip == fx.follow_blip_id && std::fabs(fx.last_moved_pos.x - 100.f) < 0.001f);

    // Tick 3: following was ended by mapMarkerMove, so no extra SET_BLIP_COORDS calls happen.
    fx.entity_pos = Vector3{999.f, 999.f, 999.f};
    const int moves_before_tick3 = fx.move_blip_calls;
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(fx.move_blip_calls == moves_before_tick3);

    // Trigger before_unload(mod_a):
    // - Runs unload_first, unload_faulting (caught), unload_third in exact order (NOT mod_b's handler).
    // - Removes leftover markers, phone apps, and native watchers owned by mod_a.
    const auto& control = attachment.control();
    CHECK(control.before_unload != nullptr);
    core.run_in_script_tick([&] { control.before_unload(mod_a); });

    CHECK(fx.unload_order == (std::vector<int>{1, 2, 3}));
    CHECK(fx.unload_spawn_refused);
    CHECK(fx.unload_marker_removed);
    CHECK(fx.unload_native_allowed_on_script_thread);
    // Deferred blip removals queued during off-tick before_unload drain on the next script tick.
    CHECK(core.dispatch(0.016) == VISE_OK);
    // All mod_a markers (41 follow_blip_id, 42 unload_marker_id, 43 leftover_blip_id) removed!
    bool found_41 = false;
    bool found_42 = false;
    bool found_43 = false;
    for (int id : fx.removed_blips) {
        if (id == 41)
            found_41 = true;
        if (id == 42)
            found_42 = true;
        if (id == 43)
            found_43 = true;
    }
    CHECK(found_41 && found_42 && found_43);
    // Phone apps owned by mod_a auto-removed on before_unload!
    CHECK(fx.phone.apps.empty());
    // Native watcher unregistered cleanly via services.native_watch(id, 0)!
    CHECK(fx.watch_events.size() == 2u &&
          fx.watch_events[1].first == V010Fixture::kWatchableNativeA &&
          fx.watch_events[1].second == 0);

    // Calling before_unload(mod_a) a second time does NOT re-run handlers.
    control.before_unload(mod_a);
    CHECK(fx.unload_order == (std::vector<int>{1, 2, 3}));

    // Off-thread before_unload (e.g. fallback/shutdown) must still refuse natives (#466).
    {
        std::thread off_thread([&] { control.before_unload(mod_b); });
        off_thread.join();
    }
    CHECK(fx.unload_order == (std::vector<int>{1, 2, 3, 99}));
    CHECK(fx.unload_native_refused_off_thread);

    // nativeWatch returns FALSE and stores nothing when the host cannot deliver posts.
    // Reconfigure without shutdown so a leaked watcher would show up as a duplicate.
    {
        NativeWatchProbe probe{};
        g_watch_probe = &probe;
        vise_vh_compat_services_v1 null_hooks = services;
        null_hooks.native_watch = nullptr;
        null_hooks.native_watch_tap = nullptr;
        using ConfigureFn = int (VISE_CALL *)(const vise_vh_compat_services_v1*, vise_vh_compat_control_v1*);
        const auto configure = reinterpret_cast<ConfigureFn>(
            GetProcAddress(dll, "vise_compat_vicehook_configure"));
        CHECK(configure != nullptr);
        vise_vh_compat_control_v1 probe_control{};
        probe_control.size = sizeof(probe_control);
        CHECK(configure(&null_hooks, &probe_control) == 1);

        const HMODULE mod_probe = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xD404u));
        scriptRegister(mod_probe, &watch_probe_script);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(probe.stage == 1 && probe.null_refused && probe.taps == 0 && probe.post == nullptr);

        vise_vh_compat_services_v1 tap_hooks = null_hooks;
        tap_hooks.native_watch_tap = &probe_native_tap;
        CHECK(configure(&tap_hooks, &probe_control) == 1);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(probe.stage == 2);
        CHECK(probe.wired);
        CHECK(probe.marker_blocked);
        CHECK(probe.nested_refused);
        CHECK(probe.good_hits == 2);
        CHECK(probe.fault_hits == 1);
        CHECK(probe.seen_argc == 1);
        CHECK(probe.seen_arg == 0xA11CE5ull);
        CHECK(probe.seen_ret == 0xCAFEull);
        CHECK(probe.survivor);
        CHECK(probe.taps == 1 && probe.unbinds == 0);

        scriptUnregister(mod_probe);
        g_watch_probe = nullptr;
        CHECK(configure(&services, &probe_control) == 1);
    }

    // 7. Unknown game build refusal for flow APIs (inside a fiber).
    core.clear_target_image();
    struct UnknownBuildCheck {
        bool done = false;
        bool ok = false;
    };
    static UnknownBuildCheck* unk = nullptr;
    UnknownBuildCheck unk_state{};
    unk = &unk_state;
    const HMODULE mod_c = reinterpret_cast<HMODULE>(static_cast<uintptr_t>(0xC303u));
    scriptRegister(mod_c, []() {
        VhFlow f{TRUE, TRUE, TRUE, 5};
        const bool ok = (getFlowState(&f) == FALSE) &&
                        (f.running == FALSE && f.activeNodes == 0) &&
                        (setFlowRunning(TRUE) == FALSE) &&
                        (getFlowActiveNodes(nullptr, 0) == -1);
        unk->ok = ok;
        unk->done = true;
        for (;;)
            WAIT(100);
    });
    CHECK(core.dispatch(0.016) == VISE_OK && unk_state.done && unk_state.ok);
    scriptUnregister(mod_c);
    CHECK(core.dispatch(0.016) == VISE_OK);
    unk = nullptr;

    // 8. Detach (shutdown) invokes remaining mod_b unload handler and resets viewport width.
    attachment.detach();
    CHECK(fx.unload_order == (std::vector<int>{1, 2, 3, 99}));
    CHECK(getTextWidth("Hello", 0.03f) == 0.0f);
    g_fx = nullptr;

    return 0;
}
