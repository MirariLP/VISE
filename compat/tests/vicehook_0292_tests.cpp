#include <vise/anim_pose.hpp>
#include <vise/compat/vicehook_host.hpp>
#include <vise/compat/vicehook_v030.h>
#include <vise/game_ui.hpp>
#include <vise_natives.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        if (!(expr)) {                                                                      \
            std::fprintf(stderr, "vicehook_0292_tests:%d: FAILED: %s\n", __LINE__, #expr);  \
            return 1;                                                                       \
        }                                                                                   \
    } while (false)

using vise::core::NativeCallContext;

// ---- Mock GameUI backend ---------------------------------------------------

struct MockPage {
    uint64_t handle = 0u;
    std::string heading;
    std::string body;
    std::vector<std::string> buttons;
    int32_t pending_slot = 0;
    bool open = true;
};

struct MockSettingsSection {
    uint32_t id = 0u;
    std::string name;
};

struct MockSettingsRow {
    uint32_t id = 0u;
    uint32_t section_id = 0u;
    std::string label;
    int32_t value = 0;
    int32_t changed = 0;
};

struct MockRadioStation {
    uint32_t id = 0u;
    std::string label;
    uint32_t game_key = 0u;
    uint64_t icon = 0u;
};

struct MockUi {
    bool available = true;

    // Pages / alerts
    uint64_t next_page_handle = 100u;
    std::vector<MockPage> pages;

    // Settings
    uint32_t next_sec_id = 10u;
    uint32_t next_row_id = 100u;
    std::vector<MockSettingsSection> sections;
    std::vector<MockSettingsRow> rows;

    // Radio
    uint32_t next_radio_id = 1u;
    std::vector<MockRadioStation> stations;

    // Phone
    bool phone_open = false;
    float phone_rx = 0.70f, phone_ry = 0.40f, phone_rw = 0.20f, phone_rh = 0.50f;
    uint64_t home_fill_gen = 1u;
    uint32_t focused_tile_id = 0u;
    uint32_t overlay_token = 0u;
    bool overlay_active = false;
    std::vector<vise_gameui_phone_tile_v1> grid_tiles;
    int32_t grid_focused_index = -1;
    std::vector<vise_gameui_phone_message_v1> messages;
    uint32_t next_phone_app = 0x4C415001u;
    std::vector<uint32_t> custom_phone_apps;

    // Pause row state (for pause_row_state service hook)
    bool pause_in_list = true;
    bool pause_focused = true;

    // Item info / item price / wardrobe
    std::set<uint32_t> stock_items{0x11110001u, 0x11110002u};
    std::set<uint32_t> added_items;
    std::set<uint32_t> stock_prices{0x11110001u};
    std::set<uint32_t> added_prices;
    std::vector<uint32_t> wardrobe{0xAAA1u, 0xAAA2u, 0xAAA3u};

    // Pose API
    struct RecordedPose {
        uint64_t ped_lo = 0u;
        uint64_t ped_hi = 0u;
        uint64_t owner = 0u;
        vise_anim_pose_override_v1 ov{};
    };
    std::vector<RecordedPose> poses;
    int clear_ped_calls = 0;

    // HUD draw capture
    struct DrawnRect {
        float x, y, w, h;
    };
    std::vector<DrawnRect> drawn_rects;

    vise_gameui_api_v1 make_ui_api() noexcept
    {
        vise_gameui_api_v1 api{};
        api.size = sizeof(api);
        api.version = VISE_GAMEUI_API_VERSION;
        api.available = available ? 1u : 0u;
        api.ctx = this;

        api.page_show = [](void* c, const char* heading, const char* body,
                           const char* const* btns, uint32_t btn_count,
                           uint32_t, uint32_t, uint64_t* out_handle) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            MockPage p{};
            p.handle = m.next_page_handle++;
            p.heading = heading ? heading : "";
            p.body = body ? body : "";
            for (uint32_t i = 0; i < btn_count; ++i)
                p.buttons.emplace_back(btns[i] ? btns[i] : "");
            m.pages.push_back(std::move(p));
            *out_handle = m.pages.back().handle;
            return VISE_OK;
        };
        api.page_close = [](void* c, uint64_t handle) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            for (auto& p : m.pages) {
                if (p.handle == handle) {
                    p.open = false;
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };
        api.page_update = [](void* c, uint64_t handle, const char* heading, const char* body) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            for (auto& p : m.pages) {
                if (p.handle == handle && p.open) {
                    if (heading) p.heading = heading;
                    if (body) p.body = body;
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };
        api.page_update_buttons = [](void* c, uint64_t handle, const char* heading, const char* body,
                                     const char* const* btns, uint32_t btn_count) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            for (auto& p : m.pages) {
                if (p.handle == handle && p.open) {
                    if (heading) p.heading = heading;
                    if (body) p.body = body;
                    p.buttons.clear();
                    for (uint32_t i = 0; i < btn_count; ++i)
                        p.buttons.emplace_back(btns[i] ? btns[i] : "");
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };
        api.page_poll = [](void* c, uint64_t handle, int32_t* out_slot) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            *out_slot = 0;
            for (auto& p : m.pages) {
                if (p.handle == handle) {
                    *out_slot = p.pending_slot;
                    p.pending_slot = 0;
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };

        api.settings_section_add = [](void* c, const char* name, uint32_t* out_id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            const uint32_t id = m.next_sec_id++;
            m.sections.push_back({id, name ? name : ""});
            *out_id = id;
            return VISE_OK;
        };
        api.settings_section_remove = [](void* c, uint32_t id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            std::erase_if(m.sections, [id](const MockSettingsSection& s) { return s.id == id; });
            return VISE_OK;
        };
        api.settings_row_add = [](void* c, uint32_t sec_id, const char* label, uint32_t* out_id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            const bool exists = std::ranges::any_of(m.sections, [sec_id](const auto& s) { return s.id == sec_id; });
            if (!exists)
                return VISE_ERR_NOT_FOUND;
            const uint32_t id = m.next_row_id++;
            m.rows.push_back({id, sec_id, label ? label : "", 0, 0});
            *out_id = id;
            return VISE_OK;
        };
        api.settings_row_remove = [](void* c, uint32_t id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            std::erase_if(m.rows, [id](const MockSettingsRow& r) { return r.id == id; });
            return VISE_OK;
        };
        api.settings_row_poll = [](void* c, uint32_t id, int32_t* out_val, int32_t* out_changed) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            for (auto& r : m.rows) {
                if (r.id == id) {
                    *out_val = r.value;
                    *out_changed = r.changed;
                    r.changed = 0;
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };

        api.radio_station_add = [](void* c, const char* label, uint64_t pic, uint32_t* out_id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            const uint32_t id = m.next_radio_id++;
            const uint32_t gkey = 0x77000000u + id;
            m.stations.push_back({id, label ? label : "", gkey, pic});
            *out_id = id;
            return VISE_OK;
        };
        api.radio_station_remove = [](void* c, uint32_t id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            std::erase_if(m.stations, [id](const MockRadioStation& s) { return s.id == id; });
            return VISE_OK;
        };
        api.radio_tile_set = [](void* c, uint32_t id, uint64_t pic) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            for (auto& s : m.stations) {
                if (s.id == id) {
                    s.icon = pic;
                    return VISE_OK;
                }
            }
            return VISE_ERR_NOT_FOUND;
        };

        api.phone_app_add = [](void* c, const char*, const char*, uint64_t, uint32_t* out_id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            const uint32_t id = m.next_phone_app++;
            m.custom_phone_apps.push_back(id);
            *out_id = id;
            return VISE_OK;
        };
        api.phone_app_remove = [](void* c, uint32_t id) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            std::erase(m.custom_phone_apps, id);
            return VISE_OK;
        };
        api.phone_is_open = [](void* c, int32_t* out_open) noexcept -> vise_status_t {
            *out_open = static_cast<MockUi*>(c)->phone_open ? 1 : 0;
            return VISE_OK;
        };
        api.phone_screen_rect = [](void* c, float* x, float* y, float* w, float* h) noexcept -> vise_status_t {
            const auto& m = *static_cast<MockUi*>(c);
            *x = m.phone_rx;
            *y = m.phone_ry;
            *w = m.phone_rw;
            *h = m.phone_rh;
            return VISE_OK;
        };
        api.phone_screen_state = [](void* c, vise_gameui_phone_state_v1* out) noexcept -> vise_status_t {
            const auto& m = *static_cast<MockUi*>(c);
            out->home_active = m.phone_open ? 1u : 0u;
            out->home_fill_generation = m.home_fill_gen;
            out->focused_tile_id = m.focused_tile_id;
            out->native_overlay_busy = m.overlay_active ? 1u : 0u;
            out->overlay_token = m.overlay_token;
            return VISE_OK;
        };
        api.phone_overlay_set = [](void* c, uint32_t token, int32_t active, const char*) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            if (active) {
                m.overlay_active = true;
                m.overlay_token = token;
            } else {
                m.overlay_active = false;
                m.overlay_token = 0u;
            }
            return VISE_OK;
        };
        api.phone_grid_snapshot = [](void* c, vise_gameui_phone_grid_v1* out) noexcept -> vise_status_t {
            const auto& m = *static_cast<MockUi*>(c);
            if (!m.phone_open)
                return VISE_ERR_UNAVAILABLE;
            out->count = static_cast<uint32_t>(std::min<size_t>(m.grid_tiles.size(), 64u));
            out->focused_index = m.grid_focused_index;
            out->inputs_enabled = 1u;
            for (uint32_t i = 0; i < out->count; ++i)
                out->tiles[i] = m.grid_tiles[i];
            return VISE_OK;
        };
        api.phone_messages = [](void* c, vise_gameui_phone_message_v1* rows, uint32_t cap,
                                uint32_t* out_count) noexcept -> vise_status_t {
            const auto& m = *static_cast<MockUi*>(c);
            *out_count = static_cast<uint32_t>(m.messages.size());
            if (cap < m.messages.size())
                return VISE_ERR_OUT_OF_MEMORY;
            for (size_t i = 0; i < m.messages.size(); ++i)
                rows[i] = m.messages[i];
            return VISE_OK;
        };

        return api;
    }

    vise::AnimPoseApiExt make_pose_api() noexcept
    {
        vise::AnimPoseApiExt ext{};
        ext.base.size = sizeof(ext);
        ext.base.ctx = this;
        ext.base.set_override = [](void* c, uint64_t ped, uint64_t owner,
                                   const vise_anim_pose_override_v1* ov) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            m.poses.push_back({ped, 0u, owner, *ov});
            return VISE_OK;
        };
        ext.base.clear_ped = [](void* c, uint64_t ped) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            ++m.clear_ped_calls;
            std::erase_if(m.poses, [ped](const RecordedPose& p) { return p.ped_lo == ped; });
            return VISE_OK;
        };
        ext.base.clear_owner = [](void* c, uint64_t owner) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            std::erase_if(m.poses, [owner](const RecordedPose& p) { return p.owner == owner; });
            return VISE_OK;
        };
        ext.base.is_hook_active = [](void*) noexcept -> int32_t { return 1; };
        ext.set_override_handle = [](void* c, uint64_t lo, uint64_t hi, uint64_t owner,
                                     const vise_anim_pose_override_v1* ov) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            m.poses.push_back({lo, hi, owner, *ov});
            return VISE_OK;
        };
        ext.clear_ped_handle = [](void* c, uint64_t lo, uint64_t hi) noexcept -> vise_status_t {
            auto& m = *static_cast<MockUi*>(c);
            ++m.clear_ped_calls;
            std::erase_if(m.poses, [lo, hi](const RecordedPose& p) {
                return p.ped_lo == lo && p.ped_hi == hi;
            });
            return VISE_OK;
        };
        ext.clear_bone_handle = [](void*, uint64_t, uint64_t, uint32_t) noexcept -> vise_status_t {
            return VISE_OK;
        };
        return ext;
    }
};

// ---- Global test state -----------------------------------------------------

MockUi g_ui;
vise::AnimPoseApiExt g_pose_api;

// Mock world/native state
Entity g_player_ped{0x101u, 0x202u};
Entity g_player_veh{0x303u, 0x404u};
std::set<std::pair<uint64_t, uint64_t>> g_existing_entities{{0x101u, 0x202u}, {0x303u, 0x404u}, {0x501u, 0x601u}, {0x502u, 0x602u}};
uint32_t g_radio_station_hash = 0u;
bool g_radio_on = true;
bool g_radio_override_removed = false;

std::set<uint32_t> g_ped_weapons{0x90001u};
uint32_t g_selected_weapon = 0x90001u;
int g_give_weapon_calls = 0;

int g_key_presses = 0;
int g_key_releases = 0;
void test_key_handler(DWORD, WORD, BYTE, BOOL, BOOL, BOOL, BOOL is_up)
{
    if (is_up)
        ++g_key_releases;
    else
        ++g_key_presses;
}

int g_pause_cb_calls = 0;
bool g_pause_cb_set_pass = false;
void test_pause_cb(int id, void*)
{
    ++g_pause_cb_calls;
    if (g_pause_cb_set_pass)
        (void)pauseRowPass(id, TRUE);
}

int g_settings_cb_calls = 0;
int g_settings_cb_last_id = 0;
void test_settings_cb(int id, void*)
{
    ++g_settings_cb_calls;
    g_settings_cb_last_id = id;
}

int g_wheel_chosen_events = 0;
std::string g_wheel_chosen_last;
void test_wheel_event(const char*, const char* data, void*)
{
    ++g_wheel_chosen_events;
    g_wheel_chosen_last = data ? data : "";
}

int g_script_step = 0;
int g_script_rc = -1;
int g_pause_row_id = 0;
int g_alert_id = 0;
int g_settings_sec_id = 0;
int g_settings_row_id = 0;
uint32_t g_radio_vh_hash = 0u;
int g_phone_layer_id = 0;
int g_saved_layer_id = 0;
std::wstring g_temp_radio_dir;

void main_test_script()
{
    // Phase 0: Layers (including auto-end on scriptWait!)
    if (g_script_step == 0) {
        g_script_rc = 0;
        const int lid = layerBegin(0);
        if (lid <= 0 || layerBegin(0) != -1) { g_script_rc = 10; return; }
        drawRect(0.10f, 0.20f, 0.30f, 0.40f, 0xFF0000FFu);
        drawText("LayerHello", 0.15f, 0.25f, 0.04f, 0xFFFFFFFFu, 0);
        // scriptWait must auto-end the active recording!
        scriptWait(0);
        g_saved_layer_id = lid;

        // Draw layer shifted by (+0.05, +0.05) into frame.
        layerDraw(lid, 0.05f, 0.05f);

        // Phone screen layer
        const int plid = layerBegin(0);
        if (plid <= 0) { g_script_rc = 11; return; }
        drawRect(0.0f, 0.0f, 1.0f, 1.0f, 0x00FF00FFu);
        layerEnd();
        g_phone_layer_id = plid;
        if (!phoneScreenShow(plid)) { g_script_rc = 12; return; }

        // Entity ownership
        if (!entityOwnerSet({0x501u, 0x601u}, "mod_alpha")) { g_script_rc = 20; return; }
        if (!entityOwnerSet({0x502u, 0x602u}, "mod_beta")) { g_script_rc = 21; return; }
        if (entityOwnerSet({0x999u, 0x999u}, "ghost")) { g_script_rc = 22; return; } // dead entity rejected
        if (entityOwnerSet({0x501u, 0x601u}, "too_long_owner_string_exceeding_64_bytes_aaaaaaaaaaaaaaaaaaaaaaaaaaaa")) {
            g_script_rc = 23; return;
        }
        char buf[64]{};
        if (entityOwnerGet({0x501u, 0x601u}, buf, sizeof(buf)) != 9 || std::strcmp(buf, "mod_alpha") != 0) {
            g_script_rc = 24; return;
        }
        Entity owned[4]{};
        if (entitiesOwnedBy("mod_alpha", owned, 4) != 1 || owned[0].a != 0x501u) { g_script_rc = 25; return; }
        if (entitiesOwnedBy(nullptr, owned, 4) != 2) { g_script_rc = 26; return; }

        // Ped bone rotation + transform independence
        if (!pedBoneRotationSet(g_player_ped, 21030, 10.0f, 20.0f, 30.0f)) { g_script_rc = 30; return; }
        if (!pedBoneTransformSet(g_player_ped, 21030, 0.25f, -0.50f, 0.10f, 1.5f, 2.0f, 0.5f)) {
            g_script_rc = 31; return;
        }
        // Out-of-range translation/scale rejected
        if (pedBoneTransformSet(g_player_ped, 21030, 1.5f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f)) { g_script_rc = 32; return; }
        if (pedBoneTransformSet(g_player_ped, 21030, 0.0f, 0.0f, 0.0f, 0.05f, 1.0f, 1.0f)) { g_script_rc = 33; return; }
        if (pedBoneTransformSet(g_player_ped, 21030, 0.0f, 0.0f, 0.0f, 4.5f, 1.0f, 1.0f)) { g_script_rc = 34; return; }
        // Clearing rotation preserves transform!
        pedBoneRotationClear(g_player_ped, 21030);
        if (g_ui.poses.empty()) { g_script_rc = 35; return; }
        const auto& after_rot_clear = g_ui.poses.back();
        if ((after_rot_clear.ov.flags & VISE_ANIM_POSE_WRITE_ROTATION) != 0u ||
            (after_rot_clear.ov.flags & VISE_ANIM_POSE_WRITE_TRANSLATION) == 0u ||
            (after_rot_clear.ov.flags & VISE_ANIM_POSE_WRITE_SCALE) == 0u ||
            after_rot_clear.ped_lo != g_player_ped.a || after_rot_clear.ped_hi != g_player_ped.b ||
            std::fabs(after_rot_clear.ov.pos_x - 0.25f) > 1e-4f ||
            std::fabs(after_rot_clear.ov.scale_x - 0.5f) > 1e-4f ||
            std::fabs(after_rot_clear.ov.scale_y - 1.0f) > 1e-4f ||
            std::fabs(after_rot_clear.ov.scale_z - (-0.5f)) > 1e-4f) {
            g_script_rc = 36; return;
        }
        pedBoneTransformClear(g_player_ped, 21030);
        if (!g_ui.poses.empty()) { g_script_rc = 37; return; }

        // Alerts
        if (alertOpen("", "body", nullptr) != 0) { g_script_rc = 40; return; }
        if (alertOpen("Head", "", nullptr) != 0) { g_script_rc = 41; return; }
        if (alertOpen("Head", "Line1\nLine2", "A\nB\nC\nD\nE") != 0) { g_script_rc = 42; return; } // >4 buttons
        g_alert_id = alertOpen("Alert Title", "Line 1\nLine 2", "Accept\nCancel");
        if (g_alert_id <= 0 || alertState(g_alert_id) != 1 || alertPoll(g_alert_id) != 0) {
            g_script_rc = 43; return;
        }
        if (!alertUpdate(g_alert_id, nullptr, "Updated body", nullptr)) { g_script_rc = 44; return; }
        // Simulate pressing button 2
        g_ui.pages.back().pending_slot = 2;
        if (alertState(g_alert_id) != 2) { g_script_rc = 45; return; } // closed, unread press waiting
        if (alertPoll(g_alert_id) != 2 || alertState(g_alert_id) != 0) { g_script_rc = 46; return; }
        // alertUpdate re-opens closed page
        if (!alertUpdate(g_alert_id, "Reopened", "Body 2", "OK")) { g_script_rc = 47; return; }
        if (alertState(g_alert_id) != 1) { g_script_rc = 48; return; }
        // Test recycling when 8 slots are full
        std::vector<int> extra_alerts;
        for (int i = 0; i < 7; ++i) {
            const int aid = alertOpen("Filler", "Body", nullptr);
            if (aid <= 0) { g_script_rc = 49; return; }
            extra_alerts.push_back(aid);
        }
        // All 8 held -> 9th refused
        if (alertOpen("Overflow", "Body", nullptr) != 0) { g_script_rc = 50; return; }
        // Press & poll first filler so it becomes recyclable (pages[0] = initial, pages[1] = reopened, pages[2] = extra_alerts[0])
        g_ui.pages[2].pending_slot = 1;
        if (alertPoll(extra_alerts[0]) != 1) { g_script_rc = 51; return; }
        const int recycled = alertOpen("Recycled", "Body", nullptr);
        if (recycled <= 0) { g_script_rc = 52; return; }
        if (!alertClose(recycled)) { g_script_rc = 53; return; }
        for (size_t i = 1; i < extra_alerts.size(); ++i) {
            if (!alertClose(extra_alerts[i])) { g_script_rc = 54; return; }
        }
        if (!alertClose(g_alert_id) || alertClose(g_alert_id)) { g_script_rc = 55; return; }

        // Pause rows
        g_pause_row_id = pauseRowAdd("My Mod Menu", "Hello from pause", test_pause_cb, nullptr);
        if (g_pause_row_id <= 0) { g_script_rc = 60; return; }
        VhPauseRowInfo pinfo{};
        if (!pauseRowInfo(g_pause_row_id, &pinfo) || !pinfo.ready || !pinfo.inList || !pinfo.focused ||
            pinfo.opened != 0 || pinfo.pageOpen != 0) {
            g_script_rc = 61; return;
        }

        // Settings section & row
        g_settings_sec_id = settingsSectionAdd("Mod Tab");
        if (g_settings_sec_id <= 0) { g_script_rc = 65; return; }
        g_settings_row_id = settingsRowAdd(g_settings_sec_id, "Mod Toggle", test_settings_cb, nullptr);
        if (g_settings_row_id <= 0) { g_script_rc = 66; return; }

        // Radio stations
        g_radio_vh_hash = radioStationAdd("ViceFM", "Vice FM Custom", g_temp_radio_dir.c_str());
        if (g_radio_vh_hash == 0u) { g_script_rc = 70; return; }
        if (!radioStationIcon(g_radio_vh_hash, 0xCAFEBABE12345678ull)) { g_script_rc = 71; return; }
        if (!radioStationTune(g_radio_vh_hash)) { g_script_rc = 72; return; }
        // Game received game_key, radioStationNow maps it back to vh_hash!
        if (g_radio_station_hash != g_ui.stations.back().game_key ||
            radioStationNow() != g_radio_vh_hash) {
            g_script_rc = 73; return;
        }
        if (!radioStationTune(0u) || !g_radio_override_removed) { g_script_rc = 74; return; }

        // Phone home, status, generation, focus & messages
        g_ui.phone_open = true;
        g_ui.home_fill_gen = 3u;
        g_ui.grid_tiles = {
            {0x1001u, 0u, 0u, 1u, 0u},
            {0x1002u, 0u, 0u, 1u, 1u},        // has notification badge
            {0x4C415000u, 0u, 0u, 1u, 0u},    // VISE pager tile -> excluded!
        };
        g_ui.grid_focused_index = 1;
        uint32_t apps[8]{};
        if (phoneHomeApps(apps, 8) != 2 || apps[0] != 0x1001u || apps[1] != 0x1002u) {
            g_script_rc = 80; return;
        }
        uint32_t sids[8]{}, sflags[8]{};
        if (phoneHomeStatus(sids, sflags, 8) != 2 || sflags[0] != 0u || sflags[1] != VH_PHONE_TILE_BADGE) {
            g_script_rc = 81; return;
        }
        const int gen1 = phoneHomeGeneration();
        if (gen1 <= 0 || phoneFocusedApp() != 0x1002u) { g_script_rc = 82; return; }
        // Toggle badge -> generation increments
        g_ui.grid_tiles[0].notification_visible = 1u;
        if (phoneHomeGeneration() != gen1 + 1) { g_script_rc = 83; return; }
        // Close phone -> cached list & focus remain available
        g_ui.phone_open = false;
        if (phoneHomeApps(apps, 8) != 2 || phoneFocusedApp() != 0x1002u) { g_script_rc = 84; return; }
        g_ui.phone_open = true;

        // Phone threads & messages
        g_ui.messages = {
            {1u, 0xAA01u, 0xF001u, 0x2010u}, // thread F001, read
            {5u, 0xAA02u, 0xF001u, 0x1010u}, // thread F001, unread, newest overall
            {3u, 0xBB01u, 0xF002u, 0x1020u}, // thread F002, unread
        };
        VhPhoneThread threads[4]{};
        if (phoneThreads(threads, 4) != 2 ||
            threads[0].thread != 0xF001u || threads[0].messages != 2 ||
            threads[0].newest != 0xAA02u || threads[0].unread != 1 ||
            threads[1].thread != 0xF002u || threads[1].messages != 1 ||
            threads[1].newest != 0xBB01u || threads[1].unread != 1) {
            g_script_rc = 85; return;
        }
        uint32_t msgs[4]{};
        if (phoneMessages(0xF001u, msgs, 4) != 2 || msgs[0] != 0xAA01u || msgs[1] != 0xAA02u) {
            g_script_rc = 86; return;
        }
        if (phoneMessages(0xDEADBEEFu, msgs, 4) != -1) { g_script_rc = 87; return; }
        if (phoneMessageState(0xAA02u) != 0x1010 || phoneMessageState(0x9999u) != -1) {
            g_script_rc = 88; return;
        }

        // Item info, item price, wardrobe
        if (!itemInfoHas(0x11110001u) || itemInfoHas(0x22220001u)) { g_script_rc = 90; return; }
        if (!itemInfoAdd(0x22220001u, 0x11110001u) || !itemInfoHas(0x22220001u)) { g_script_rc = 91; return; }
        if (itemInfoAdd(0x22220001u, 0x11110001u)) { g_script_rc = 92; return; } // already exists
        if (!itemInfoRemove(0x22220001u) || itemInfoHas(0x22220001u)) { g_script_rc = 93; return; }
        if (itemInfoRemove(0x11110001u)) { g_script_rc = 94; return; } // stock item refused
        // Add another to verify unload cleanup later
        if (!itemInfoAdd(0x22220002u, 0x11110001u)) { g_script_rc = 95; return; }

        if (!itemPriceHas(0x11110001u) || itemPriceHas(0x22220002u)) { g_script_rc = 96; return; }
        if (!itemPriceAdd(0x22220002u, 0x11110001u) || !itemPriceHas(0x22220002u)) { g_script_rc = 97; return; }
        if (itemPriceRemove(0x11110001u)) { g_script_rc = 98; return; } // stock price refused

        uint32_t wrd[2]{};
        if (wardrobeItems(g_player_ped, nullptr, 0) != 3 ||
            wardrobeItems(g_player_ped, wrd, 2) != 3 ||
            wrd[0] != 0xAAA1u || wrd[1] != 0xAAA2u) {
            g_script_rc = 99; return;
        }
        if (wardrobeItems({0x501u, 0x601u}, wrd, 2) != -1) { g_script_rc = 100; return; } // non-player ped

        // Weapon wheel items
        if (!wheelItemHas(0x90001u) || wheelItemHas(0x90002u)) { g_script_rc = 101; return; }
        // Preexisting item stays player's on remove!
        if (!wheelItemAdd(0x90001u) || !wheelItemRemove(0x90001u) || !wheelItemHas(0x90001u)) {
            g_script_rc = 102; return;
        }
        // New item: given, previous held weapon restored, event emitted when selected, removed on wheelItemRemove
        g_selected_weapon = 0x90001u;
        if (!wheelItemAdd(0x90002u) || !wheelItemHas(0x90002u) || g_selected_weapon != 0x90001u) {
            g_script_rc = 103; return;
        }
        // Add a second new item to verify unload cleanup removes it
        if (!wheelItemAdd(0x90003u) || !wheelItemHas(0x90003u)) { g_script_rc = 104; return; }
        if (!wheelItemRemove(0x90002u) || wheelItemHas(0x90002u)) { g_script_rc = 105; return; }

        g_script_step = 1;
    }
    while (true) {
        scriptWait(0);
    }
}

int g_second_owner_check_rc = -1;
void second_plugin_script()
{
    g_second_owner_check_rc = 0;
    // Entity tag set by unloaded first plugin MUST still persist!
    char buf[64]{};
    if (entityOwnerGet({0x501u, 0x601u}, buf, sizeof(buf)) != 9 || std::strcmp(buf, "mod_alpha") != 0) {
        g_second_owner_check_rc = 1;
        return;
    }
    // Removing an existing tag works, removing an untagged entity returns FALSE.
    if (!entityOwnerSet({0x502u, 0x602u}, "") || entityOwnerSet({0x502u, 0x602u}, "")) {
        g_second_owner_check_rc = 2;
        return;
    }
    // First plugin's itemInfo, itemPrice, and wheelItem MUST have been cleaned up on unload!
    if (itemInfoHas(0x22220002u)) { g_second_owner_check_rc = 3; return; }
    if (itemPriceHas(0x22220002u)) { g_second_owner_check_rc = 4; return; }
    if (wheelItemHas(0x90003u)) { g_second_owner_check_rc = 5; return; }
    // Preexisting weapon MUST still be owned!
    if (!wheelItemHas(0x90001u)) { g_second_owner_check_rc = 6; return; }
    while (true)
        scriptWait(0);
}

} // namespace

int main()
{
    const auto dll = GetModuleHandleW(L"ViceHook.dll");
    wchar_t dll_path[32768]{};
    CHECK(dll && GetModuleFileNameW(dll, dll_path, static_cast<DWORD>(std::size(dll_path))));
    CHECK(getHookVersion() == 0x002200u);

    // 1. Verify exact ordinals 213..262 and GetProcAddress resolution for all 50 new exports.
    constexpr const char* kNewExports[] = {
        "layerBegin", "layerEnd", "layerDraw", "layerFree",
        "inputOwnerPush", "inputOwnerPop", "inputOwnerIsTop", "inputOwnerTop",
        "entityOwnerSet", "entityOwnerGet", "entitiesOwnedBy",
        "radioStationAdd", "radioStationRemove", "radioStationIcon", "radioStationTune", "radioStationNow",
        "phoneScreenShow", "phoneScreenOpen",
        "phoneHomeApps", "phoneFocusedApp", "phoneHomeStatus", "phoneHomeGeneration",
        "pedBoneTransformSet", "pedBoneTransformClear",
        "pauseRowAdd", "pauseRowRemove", "pauseRowInfo", "pauseRowPass",
        "alertOpen", "alertUpdate", "alertPoll", "alertState", "alertClose",
        "settingsSectionAdd", "settingsSectionRemove", "settingsRowAdd", "settingsRowRemove",
        "itemInfoAdd", "itemInfoRemove", "itemInfoHas",
        "itemPriceAdd", "itemPriceRemove", "itemPriceHas",
        "wardrobeItems",
        "wheelItemAdd", "wheelItemRemove", "wheelItemHas",
        "phoneThreads", "phoneMessages", "phoneMessageState",
    };
    static_assert(std::size(kNewExports) == 50u);
    for (size_t i = 0; i < std::size(kNewExports); ++i) {
        const auto fn = GetProcAddress(dll, kNewExports[i]);
        CHECK(fn && fn == GetProcAddress(dll, MAKEINTRESOURCEA(213 + i)));
    }
    // Before services/natives attach, host-only features are 1 and backend-gated ones are 0.
    CHECK(getHookFeature("layerBegin") == 1);
    CHECK(getHookFeature("inputOwnerPush") == 1);
    CHECK(getHookFeature("entityOwnerSet") == 1);
    CHECK(getHookFeature("alertOpen") == 0);
    CHECK(getHookFeature("pauseRowAdd") == 0);
    CHECK(getHookFeature("settingsSectionAdd") == 0);
    CHECK(getHookFeature("radioStationAdd") == 0);
    CHECK(getHookFeature("phoneHomeApps") == 0);
    CHECK(getHookFeature("phoneThreads") == 0);
    CHECK(getHookFeature("pedBoneTransformSet") == 0);
    CHECK(getHookFeature("itemInfoAdd") == 0);
    CHECK(getHookFeature("itemPriceAdd") == 0);
    CHECK(getHookFeature("wardrobeItems") == 0);
    CHECK(getHookFeature("wheelItemAdd") == 0);
    CHECK(getHookFeature("notARealViceHookExport") == -1);

    // Prepare a temp radio folder (no audio files needed to test scanning & empty playlist cleanly).
    const auto temp_dir = std::filesystem::temp_directory_path() / L"vise_vh0292_radio_test";
    std::error_code ec;
    std::filesystem::create_directories(temp_dir, ec);
    g_temp_radio_dir = temp_dir.wstring();

    // 2. Register mock natives & attach ViceHook bridge with full services.
    vise::core::NativeRegistry natives;
    CHECK(natives.register_native(vise::natives::PLAYER::PLAYER_PED_ID,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.returns[0] = g_player_ped.a;
            c.returns[1] = g_player_ped.b;
            c.return_count = 2u;
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::ENTITY::DOES_ENTITY_EXIST,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            const bool exists = c.arg_count >= 2u && g_existing_entities.contains({c.args[0], c.args[1]});
            c.set_return_u64(exists ? 1u : 0u);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::PED::GET_PED_BONE_INDEX,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.set_return_i32(c.arg_count >= 3u && c.args[2] == 21030u ? 19 : -1);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::PED::GET_VEHICLE_PED_IS_USING,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.returns[0] = g_player_veh.a;
            c.returns[1] = g_player_veh.b;
            c.return_count = 2u;
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::AUDIO::_GET_PLAYER_RADIO_STATION_HASH,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.set_return_u64(g_radio_station_hash);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::AUDIO::_GET_LOCAL_PLAYER_RADIO_IS_ON,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.set_return_u64(g_radio_on ? 1u : 0u);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::AUDIO::_CHANGE_ENTITY_RADIO_STATION,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            if (c.arg_count >= 3u && c.args[0] == g_player_veh.a && c.args[1] == g_player_veh.b) {
                g_radio_station_hash = static_cast<uint32_t>(c.args[2]);
                c.set_return_u64(1u);
            } else {
                c.set_return_u64(0u);
            }
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::AUDIO::_REMOVE_ENTITY_RADIO_OVERRIDE,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            g_radio_override_removed = true;
            g_radio_station_hash = 0u;
            c.set_return_u64(1u);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::WEAPON::HAS_PED_GOT_WEAPON,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            const uint32_t key = c.arg_count >= 3u ? static_cast<uint32_t>(c.args[2]) : 0u;
            c.set_return_u64(g_ped_weapons.contains(key) ? 1u : 0u);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::WEAPON::GET_SELECTED_PED_WEAPON,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.set_return_u64(g_selected_weapon);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::WEAPON::SET_CURRENT_PED_WEAPON,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            if (c.arg_count >= 3u)
                g_selected_weapon = static_cast<uint32_t>(c.args[2]);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(0x5649534547495631ull, // VISE::_GIVE_ITEM_TO_PED
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            ++g_give_weapon_calls;
            if (c.arg_count >= 3u) {
                const uint32_t key = static_cast<uint32_t>(c.args[2]);
                g_ped_weapons.insert(key);
                g_selected_weapon = key;
                c.set_return_u64(1u);
            }
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::INVENTORY::_INVENTORY_GET_INVENTORY_ID_FROM_PED,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            c.set_return_i32(42);
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::INVENTORY::_INVENTORY_FIND_GUID_FROM_ITEMID,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            const uint32_t key = c.arg_count >= 2u ? static_cast<uint32_t>(c.args[1]) : 0u;
            if (g_ped_weapons.contains(key)) {
                c.returns[0] = 0x70000000ull;
                c.returns[1] = key;
                c.return_count = 2u;
            } else {
                c.returns[0] = 0u;
                c.returns[1] = 0u;
                c.return_count = 2u;
            }
            return VISE_OK;
        }, nullptr) == VISE_OK);
    CHECK(natives.register_native(vise::natives::WEAPON::_REMOVE_WEAPON_FROM_PED_BY_GUID,
        [](void*, NativeCallContext& c) noexcept -> vise_status_t {
            if (c.arg_count >= 3u && c.args[2] != 0u) {
                const auto* guid = reinterpret_cast<const uint64_t*>(c.args[2]);
                g_ped_weapons.erase(static_cast<uint32_t>(guid[1]));
                c.set_return_i32(1);
            }
            return VISE_OK;
        }, nullptr) == VISE_OK);

    vise::offline::Core core(nullptr, nullptr, true);
    core.set_native_registry(&natives);
    core.set_pause_menu_enabled(true);

    g_pose_api = g_ui.make_pose_api();
    vise_vh_compat_services_v1 services{};
    services.size = sizeof(services);
    services.ctx = &g_ui;
    services.get_gameui_api = [](void* ctx, void* out_api, uint32_t api_size) -> int {
        if (!out_api || api_size < sizeof(vise_gameui_api_v1))
            return 0;
        *static_cast<vise_gameui_api_v1*>(out_api) = static_cast<MockUi*>(ctx)->make_ui_api();
        return 1;
    };
    services.get_anim_pose_api = [](void*) -> const vise_anim_pose_api_v1* {
        return &g_pose_api.base;
    };
    services.pause_row_state = [](void* ctx, uint64_t, int* ready, int* in_list, int* focused) -> int {
        const auto& m = *static_cast<MockUi*>(ctx);
        if (ready) *ready = 1;
        if (in_list) *in_list = m.pause_in_list ? 1 : 0;
        if (focused) *focused = m.pause_focused ? 1 : 0;
        return 1;
    };
    services.radio_station_key = [](void* ctx, uint32_t sid) -> uint32_t {
        for (const auto& s : static_cast<MockUi*>(ctx)->stations) {
            if (s.id == sid)
                return s.game_key;
        }
        return 0u;
    };
    services.item_info_add = [](void* ctx, uint32_t k, uint32_t clone) -> int {
        auto& m = *static_cast<MockUi*>(ctx);
        if (m.stock_items.contains(k) || m.added_items.contains(k))
            return 0;
        if (!m.stock_items.contains(clone) && !m.added_items.contains(clone))
            return 0;
        m.added_items.insert(k);
        return 1;
    };
    services.item_info_remove = [](void* ctx, uint32_t k) -> int {
        return static_cast<MockUi*>(ctx)->added_items.erase(k) ? 1 : 0;
    };
    services.item_info_has = [](void* ctx, uint32_t k) -> int {
        const auto& m = *static_cast<MockUi*>(ctx);
        return (m.stock_items.contains(k) || m.added_items.contains(k)) ? 1 : 0;
    };
    services.item_price_add = [](void* ctx, uint32_t item, uint32_t like) -> int {
        auto& m = *static_cast<MockUi*>(ctx);
        if (m.stock_prices.contains(item) || m.added_prices.contains(item))
            return 0;
        if (!m.stock_prices.contains(like) && !m.added_prices.contains(like))
            return 0;
        m.added_prices.insert(item);
        return 1;
    };
    services.item_price_remove = [](void* ctx, uint32_t item) -> int {
        return static_cast<MockUi*>(ctx)->added_prices.erase(item) ? 1 : 0;
    };
    services.item_price_has = [](void* ctx, uint32_t item) -> int {
        const auto& m = *static_cast<MockUi*>(ctx);
        return (m.stock_prices.contains(item) || m.added_prices.contains(item)) ? 1 : 0;
    };
    services.wardrobe_items = [](void* ctx, uint32_t* out, int cap) -> int {
        const auto& m = *static_cast<MockUi*>(ctx);
        if (cap < 0 || (cap > 0 && !out))
            return -1;
        const int n = static_cast<int>(m.wardrobe.size());
        for (int i = 0; i < std::min(n, cap); ++i)
            out[i] = m.wardrobe[static_cast<size_t>(i)];
        return n;
    };

    vise::compat::ViceHookHostAttachment attachment(core);
    CHECK(attachment.attach_from_path(dll_path, &services));

    // All 50 new exports must now report feature == 1!
    for (const char* name : kNewExports)
        CHECK(getHookFeature(name) == 1);

    // 3. Test inputOwnerPush/Pop/IsTop/Top + keyboard suppression + blockGameInput refresh.
    const HMODULE self_mod = GetModuleHandleW(nullptr);
    const HMODULE mod_b = reinterpret_cast<HMODULE>(uintptr_t{0x2002});
    keyboardHandlerRegister(test_key_handler);
    const int owner_a = inputOwnerPush(self_mod, "AlphaMenu", VH_BLOCK_KEYBOARD);
    CHECK(owner_a > 0 && inputOwnerIsTop(owner_a));
    char top_name[64]{};
    CHECK(inputOwnerTop(top_name, sizeof(top_name)) == owner_a && std::strcmp(top_name, "AlphaMenu") == 0);
    // Push second owner on top -> self_mod is now buried (non-top in stack)
    const int owner_b = inputOwnerPush(mod_b, "BetaPopup", VH_BLOCK_MOUSE);
    CHECK(owner_b > 0 && !inputOwnerIsTop(owner_a) && inputOwnerIsTop(owner_b));
    CHECK(inputOwnerTop(top_name, sizeof(top_name)) == owner_b && std::strcmp(top_name, "BetaPopup") == 0);
    // Dispatch key down -> self_mod is suppressed!
    CHECK(core.dispatch_key('K', 1, 0) == VISE_OK);
    CHECK(g_key_presses == 0);
    // Key release still comes through!
    CHECK(core.dispatch_key('K', 0, 0) == VISE_OK);
    CHECK(g_key_releases == 1);
    // Tick refreshes input_block_flags from top owner (mod_b -> VH_BLOCK_MOUSE)
    CHECK(core.dispatch(0.016) == VISE_OK);
    vise_vh_compat_stats_v1 stats{};
    CHECK(attachment.query_stats(stats) && (stats.input_block_flags & VH_BLOCK_MOUSE) != 0u);
    // Unload mod_b -> owner_b disappears automatically, owner_a is back on top!
    attachment.control().before_unload(mod_b);
    CHECK(inputOwnerIsTop(owner_a));
    CHECK(core.dispatch_key('K', 1, 0) == VISE_OK);
    CHECK(g_key_presses == 1);
    CHECK(core.dispatch_key('K', 0, 0) == VISE_OK);
    CHECK(inputOwnerPop(owner_a) && !inputOwnerPop(owner_a));
    CHECK(inputOwnerTop(top_name, sizeof(top_name)) == 0 && top_name[0] == '\0');
    keyboardHandlerUnregister(test_key_handler);

    // 4. Test ViceHookOnLoad deferred settingsSectionAdd / settingsRowAdd.
    int deferred_sec = 0;
    int deferred_row = 0;
    deferred_sec = settingsSectionAdd("OnLoadTab");
    CHECK(deferred_sec > 0);
    deferred_row = settingsRowAdd(deferred_sec, "OnLoadRow", test_settings_cb, nullptr);
    CHECK(deferred_row > 0);
    CHECK(g_ui.sections.empty()); // not on script thread yet -> queued
    CHECK(core.dispatch(0.016) == VISE_OK); // script tick flushes deferred adds!
    CHECK(g_ui.sections.size() == 1u && g_ui.rows.size() == 1u);
    g_ui.rows[0].changed = 1;
    CHECK(core.dispatch(0.016) == VISE_OK); // polls settings_row_poll and invokes callback
    CHECK(g_settings_cb_calls == 1 && g_settings_cb_last_id == deferred_row);
    CHECK(settingsSectionRemove(deferred_sec));
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(g_ui.sections.empty() && g_ui.rows.empty());

    // 5. Run main script fiber exercising all script-thread surfaces!
    const int sub_wheel = eventSubscribe(self_mod, "wheel_item_chosen", test_wheel_event, nullptr);
    CHECK(sub_wheel > 0);
    const HMODULE mod_a = reinterpret_cast<HMODULE>(uintptr_t{0x1001});
    scriptRegister(mod_a, main_test_script);
    CHECK(core.dispatch(0.016) == VISE_OK); // registers fiber & runs phase 0 up to scriptWait
    CHECK(core.dispatch(0.016) == VISE_OK); // finishes phase 0 after scriptWait
    if (g_script_rc != 0)
        std::fprintf(stderr, "main_test_script failed with g_script_rc = %d\n", g_script_rc);
    CHECK(g_script_rc == 0);

    // 6. Verify layerDraw + phoneScreenShow emitted rects into the overlay HUD pass!
    CHECK(core.dispatch(0.016) == VISE_OK); // commits overlay frame with phoneScreenShow layer
    CHECK(g_ui.overlay_active && g_ui.overlay_token == 0x56485053u);
    vise_draw_api_v1 draw{};
    draw.size = sizeof(draw);
    draw.ctx = &g_ui;
    draw.viewport_width = 1000.0f;
    draw.viewport_height = 1000.0f;
    draw.draw_rect = [](void* c, float x, float y, float w, float h, float, float, float, float, float) noexcept {
        static_cast<MockUi*>(c)->drawn_rects.push_back({x, y, w, h});
    };
    g_ui.drawn_rects.clear();
    CHECK(core.dispatch_hud(&draw) == VISE_OK);
    // Phone screen rect (0.70, 0.40, 0.20, 0.50) * 1000 = (700, 400, 200, 500) must be present!
    CHECK(std::ranges::any_of(g_ui.drawn_rects, [](const MockUi::DrawnRect& r) {
        return std::fabs(r.x - 700.0f) < 1.0f && std::fabs(r.y - 400.0f) < 1.0f &&
               std::fabs(r.w - 200.0f) < 1.0f && std::fabs(r.h - 500.0f) < 1.0f;
    }));
    CHECK(phoneScreenShow(0) && !g_ui.overlay_active);

    // 7. Verify pauseRowInfo + pauseRowPass behavior via offline Core pause select dispatch!
    // Locate the registered backend row id (offline mode assigns synthetic id 1).
    g_pause_cb_set_pass = false;
    CHECK(core.dispatch_pause_select_row(1u) == true); // handled -> opens alert page
    CHECK(g_pause_cb_calls == 1);
    CHECK(core.dispatch(0.016) == VISE_OK); // tick opens alert page
    VhPauseRowInfo pinfo{};
    CHECK(pauseRowInfo(g_pause_row_id, &pinfo) && pinfo.opened == 1 && pinfo.pageOpen == 1);
    // Press Back on pause row's alert page -> closes on next tick
    g_ui.pages.back().pending_slot = 1;
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(pauseRowInfo(g_pause_row_id, &pinfo) && pinfo.pageOpen == 0);
    // Now callback sets pauseRowPass(id, TRUE) on the very pick -> dispatch returns FALSE (passes through!)
    g_pause_cb_set_pass = true;
    CHECK(core.dispatch_pause_select_row(1u) == false);
    CHECK(g_pause_cb_calls == 2);

    // 8. Verify wheel_item_chosen event when player selects tracked weapon 0x90003u!
    g_selected_weapon = 0x90003u;
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(g_wheel_chosen_events == 1 && g_wheel_chosen_last == "{\"key\":589827}");

    // 9. Unload mod_a and verify per-plugin cleanup vs entityOwner persistence!
    attachment.control().before_unload(mod_a);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(!pauseRowInfo(g_pause_row_id, &pinfo)); // pause row cleaned up
    CHECK(g_ui.stations.empty());                 // radio station cleaned up
    CHECK(g_ui.sections.empty() && g_ui.rows.empty()); // settings cleaned up

    const HMODULE mod_c = reinterpret_cast<HMODULE>(uintptr_t{0x3003});
    scriptRegister(mod_c, second_plugin_script);
    CHECK(core.dispatch(0.016) == VISE_OK);
    CHECK(g_second_owner_check_rc == 0);

    // Cleanup temp folder & detach cleanly.
    eventUnsubscribe(sub_wheel);
    attachment.detach();
    std::filesystem::remove_all(temp_dir, ec);
    return 0;
}
