#include "menu_control_pipe.hpp"
#include "plugin_menu_registry.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace vise_menu;

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] control_pipe_tests.cpp:%d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(expr) check(static_cast<bool>(expr), #expr, __LINE__)

void test_disabled_by_default_and_settings_roundtrip() {
    const MenuSettings def{};
    CHECK(!def.control_pipe_enabled);

    MenuSettingsStore store{std::filesystem::path{}};
    const std::string def_json = store.serialize_json();
    CHECK(def_json.find("\"control_pipe_enabled\": false") != std::string::npos);

    MenuProfileData parsed{};
    CHECK(MenuSettingsStore::parse_json(def_json, parsed));
    CHECK(!parsed.ui.control_pipe_enabled);

    // Older configs lacking the key stay disabled.
    MenuProfileData legacy{};
    CHECK(MenuSettingsStore::parse_json("{\"ui\":{\"theme\":1}}", legacy));
    CHECK(!legacy.ui.control_pipe_enabled);

    // Opt-in persists cleanly and resets back to false on reset_settings_to_defaults().
    MenuProfileData opt_in{};
    opt_in.ui.control_pipe_enabled = true;
    store.set_data(opt_in);
    const std::string opt_json = store.serialize_json();
    CHECK(opt_json.find("\"control_pipe_enabled\": true") != std::string::npos);

    MenuProfileData parsed_opt{};
    CHECK(MenuSettingsStore::parse_json(opt_json, parsed_opt));
    CHECK(parsed_opt.ui.control_pipe_enabled);

    store.reset_settings_to_defaults(true);
    CHECK(!store.data().ui.control_pipe_enabled);
}

void test_protocol_parser_valid_and_negative() {
    ControlPipeRequest req{};
    std::string err;

    // Valid commands.
    CHECK(parse_control_pipe_request(R"({"cmd":"ping"})", req, err));
    CHECK(req.cmd == ControlPipeCmd::Ping && err.empty());

    CHECK(parse_control_pipe_request("  {\"cmd\":\"STATUS\",\"row_id\":\"self/god_mode\"} \r\n", req, err));
    CHECK(req.cmd == ControlPipeCmd::Status && req.row_id == "self/god_mode");

    CHECK(parse_control_pipe_request(
        R"({"cmd":"list_rows","page":"ext_luau_chaos","bindable_only":true,"limit":50,"offset":10})",
        req, err));
    CHECK(req.cmd == ControlPipeCmd::ListRows);
    CHECK(req.page == "ext_luau_chaos");
    CHECK(req.bindable_only);
    CHECK(req.limit == 50u && req.offset == 10u);

    CHECK(parse_control_pipe_request(R"({"cmd":"list_binds"})", req, err));
    CHECK(req.cmd == ControlPipeCmd::ListBinds);

    CHECK(parse_control_pipe_request(R"({"cmd":"invoke","row_id":"ext_drift_mod/kick_tail"})", req, err));
    CHECK(req.cmd == ControlPipeCmd::Invoke && req.row_id == "ext_drift_mod/kick_tail");

    CHECK(parse_control_pipe_request(R"({"cmd":"toggle","row_id":"self/god_mode","value":true})", req, err));
    CHECK(req.cmd == ControlPipeCmd::Toggle && req.row_id == "self/god_mode" &&
          req.value.has_value() && *req.value);

    CHECK(parse_control_pipe_request(R"({"cmd":"toggle"})", req, err));
    CHECK(req.cmd == ControlPipeCmd::Toggle && req.row_id.empty() && !req.value.has_value());

    // Negative: empty & oversized.
    CHECK(!parse_control_pipe_request("", req, err) && err == "empty_request");
    CHECK(!parse_control_pipe_request("   \t\r\n", req, err) && err == "empty_request");
    const std::string oversized = "{\"cmd\":\"ping\",\"pad\":\"" +
                                  std::string(kMaxPipeRequestBytes, 'A') + "\"}";
    CHECK(oversized.size() > kMaxPipeRequestBytes);
    CHECK(!parse_control_pipe_request(oversized, req, err) && err == "request_too_large");

    // Negative: malformed JSON & control-char smuggling.
    CHECK(!parse_control_pipe_request("{", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request("[]", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request("\"ping\"", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(R"({"cmd":"ping",})", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(R"({"cmd":"ping"} trailing)", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(R"({cmd:"ping"})", req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(R"({"cmd":"ping","x":01})", req, err) && err == "malformed_json");
    const std::string_view bad_esc = R"({"cmd":"ping","x":"\q"})";
    const std::string_view bad_u0000 = R"({"cmd":"ping","x":"\u0000"})";
    const std::string_view bad_u001f = R"({"cmd":"ping","x":"\u001f"})";
    const std::string_view bad_u007f = R"({"cmd":"ping","x":"\u007f"})";
    const std::string_view bad_lone_hi = R"({"cmd":"ping","x":"\uD800"})";
    const std::string_view bad_lone_lo = R"({"cmd":"ping","x":"\uDC00"})";
    CHECK(!parse_control_pipe_request(bad_esc, req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(bad_u0000, req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(bad_u001f, req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(bad_u007f, req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(bad_lone_hi, req, err) && err == "malformed_json");
    CHECK(!parse_control_pipe_request(bad_lone_lo, req, err) && err == "malformed_json");

    // Valid \uXXXX escapes and UTF-16 surrogate pairs decode consistently with validation.
    const std::string_view esc_ping = R"({"cmd":"\u0070ing","note":"ok\u0020\u2605\uD83D\uDE00"})";
    CHECK(parse_control_pipe_request(esc_ping, req, err));
    CHECK(req.cmd == ControlPipeCmd::Ping);

    const std::string_view esc_invoke = R"({"cmd":"invoke","row_id":"self\u002fgod_mode"})";
    CHECK(parse_control_pipe_request(esc_invoke, req, err));
    CHECK(req.cmd == ControlPipeCmd::Invoke && req.row_id == "self/god_mode");
    CHECK(!parse_control_pipe_request(std::string("{\"cmd\":\"ping\"}\0", 15u), req, err) &&
          err == "malformed_json");
    CHECK(!parse_control_pipe_request(std::string("{\"cmd\":\"pi\x01ng\"}"), req, err) &&
          err == "malformed_json");
    CHECK(!parse_control_pipe_request(std::string("{\"cmd\":\"pi\x7fng\"}"), req, err) &&
          err == "malformed_json");

    // Deep nesting > kControlPipeMaxJsonDepth must be rejected.
    std::string deep;
    for (int i = 0; i < kControlPipeMaxJsonDepth + 4; ++i) deep += "{\"a\":";
    deep += "1";
    for (int i = 0; i < kControlPipeMaxJsonDepth + 4; ++i) deep += "}";
    CHECK(!parse_control_pipe_request(deep, req, err) && err == "malformed_json");

    // Negative: missing / unknown commands and bad arguments.
    CHECK(!parse_control_pipe_request(R"({})", req, err) && err == "missing_cmd");
    CHECK(!parse_control_pipe_request(R"({"cmd":123})", req, err) && err == "missing_cmd");
    CHECK(!parse_control_pipe_request(R"({"cmd":"exec"})", req, err) && err == "unknown_command");
    CHECK(!parse_control_pipe_request(R"({"cmd":"shell"})", req, err) && err == "unknown_command");
    CHECK(!parse_control_pipe_request(R"({"cmd":"invoke"})", req, err) && err == "missing_row_id");
    CHECK(!parse_control_pipe_request(R"({"cmd":"invoke","row_id":"noslash"})", req, err) &&
          err == "invalid_row_id");
    CHECK(!parse_control_pipe_request(R"({"cmd":"invoke","row_id":"self/bad space"})", req, err) &&
          err == "invalid_row_id");
    CHECK(!parse_control_pipe_request(R"({"cmd":"invoke","row_id":42})", req, err) &&
          err == "invalid_row_id");
    CHECK(!parse_control_pipe_request(R"({"cmd":"toggle","row_id":"self/god_mode","value":"true"})", req, err) &&
          err == "invalid_value");
    CHECK(!parse_control_pipe_request(R"({"cmd":"toggle","row_id":"self/god_mode","value":1})", req, err) &&
          err == "invalid_value");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","limit":0})", req, err) &&
          err == "invalid_limit");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","limit":999})", req, err) &&
          err == "invalid_limit");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","limit":-5})", req, err) &&
          err == "invalid_limit");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","limit":1.5})", req, err) &&
          err == "invalid_limit");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","offset":-1})", req, err) &&
          err == "invalid_offset");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","bindable_only":"true"})", req, err) &&
          err == "invalid_bindable_only");
    CHECK(!parse_control_pipe_request(R"({"cmd":"list_rows","page":"bad page"})", req, err) &&
          err == "invalid_page");
}

void test_dispatcher_queue_bounds_and_handoff() {
    ControlPipeDispatcher dispatcher{};

    // Idle tick fast-path processes 0 ops.
    CHECK(dispatcher.drain_pending([](const ControlPipeRequest&) { return std::string{}; }) == 0u);

    // Timeout when nobody drains.
    ControlPipeRequest req{};
    req.cmd = ControlPipeCmd::Status;
    const std::string timed_out = dispatcher.submit_and_wait(req, std::chrono::milliseconds(25));
    CHECK(timed_out.find("\"error\":\"timeout\"") != std::string::npos);

    // Drain cancels stale timed-out op without invoking handler.
    int handler_calls = 0;
    (void)dispatcher.drain_pending([&](const ControlPipeRequest&) {
        ++handler_calls;
        return std::string{"{\"ok\":true}"};
    });
    CHECK(handler_calls == 0);

    // Valid cross-thread round-trip.
    std::string reply;
    std::thread producer([&]() {
        ControlPipeRequest r{};
        r.cmd = ControlPipeCmd::Invoke;
        r.row_id = "self/god_mode";
        reply = dispatcher.submit_and_wait(std::move(r), std::chrono::milliseconds(1000));
    });
    for (int i = 0; i < 200; ++i) {
        const std::size_t n = dispatcher.drain_pending([&](const ControlPipeRequest& r) {
            CHECK(r.cmd == ControlPipeCmd::Invoke && r.row_id == "self/god_mode");
            return std::string{"{\"ok\":true,\"cmd\":\"invoke\",\"row_id\":\"self/god_mode\"}"};
        });
        if (n > 0u) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    producer.join();
    CHECK(reply.find("\"ok\":true") != std::string::npos);

    // Dispatch timeout policy: multi-page list_rows gets extended headroom while interactive commands stay snappy.
    {
        ControlPipeRequest r_all{};
        r_all.cmd = ControlPipeCmd::ListRows;
        r_all.page = "all";
        CHECK(control_pipe_dispatch_timeout(r_all) == kControlPipeMultiPageDispatchTimeout);

        ControlPipeRequest r_default_pages{};
        r_default_pages.cmd = ControlPipeCmd::ListRows;
        CHECK(control_pipe_dispatch_timeout(r_default_pages) == kControlPipeMultiPageDispatchTimeout);

        ControlPipeRequest r_single_page{};
        r_single_page.cmd = ControlPipeCmd::ListRows;
        r_single_page.page = "self";
        CHECK(control_pipe_dispatch_timeout(r_single_page) == kControlPipeDefaultDispatchTimeout);

        ControlPipeRequest r_invoke{};
        r_invoke.cmd = ControlPipeCmd::Invoke;
        r_invoke.row_id = "self/god_mode";
        CHECK(control_pipe_dispatch_timeout(r_invoke) == kControlPipeDefaultDispatchTimeout);
    }

    // Timeout pruning: an undrained request returns "timeout" and frees its pending queue slot immediately.
    {
        ControlPipeRequest slow_req{};
        slow_req.cmd = ControlPipeCmd::Status;
        const std::string timeout_reply =
            dispatcher.submit_and_wait(std::move(slow_req), std::chrono::milliseconds(15));
        CHECK(timeout_reply.find("\"ok\":false") != std::string::npos &&
              timeout_reply.find("\"error\":\"timeout\"") != std::string::npos);
        CHECK(dispatcher.pending_count() == 0u);
    }

    // Capacity bound: fill all kMaxPipePendingRequests slots, then verify overflow returns "busy",
    // and cancel_all() wakes every waiter cleanly with "shutting_down".
    std::vector<std::thread> waiters;
    std::vector<std::string> waiter_replies(kMaxPipePendingRequests);
    waiters.reserve(kMaxPipePendingRequests);
    for (std::size_t i = 0u; i < kMaxPipePendingRequests; ++i) {
        waiters.emplace_back([&, i]() {
            ControlPipeRequest r{};
            r.cmd = ControlPipeCmd::Status;
            waiter_replies[i] = dispatcher.submit_and_wait(std::move(r), std::chrono::milliseconds(3000));
        });
    }
    for (int spin = 0; spin < 500 && dispatcher.pending_count() < kMaxPipePendingRequests; ++spin) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(dispatcher.pending_count() == kMaxPipePendingRequests);

    ControlPipeRequest overflow_req{};
    overflow_req.cmd = ControlPipeCmd::Status;
    const std::string busy_reply =
        dispatcher.submit_and_wait(std::move(overflow_req), std::chrono::milliseconds(200));
    CHECK(busy_reply.find("\"error\":\"busy\"") != std::string::npos);

    dispatcher.cancel_all();
    for (auto& t : waiters) {
        t.join();
    }
    for (const auto& r : waiter_replies) {
        CHECK(r.find("\"error\":\"shutting_down\"") != std::string::npos);
    }

    // Submissions after cancel_all fail immediately until reset().
    ControlPipeRequest post_cancel{};
    post_cancel.cmd = ControlPipeCmd::Status;
    CHECK(dispatcher.submit_and_wait(post_cancel, std::chrono::milliseconds(100))
              .find("\"error\":\"shutting_down\"") != std::string::npos);
}

void test_row_key_bindings_modifiers_and_closed_menu_fire() {
    // Modifier combos & conflict detection.
    const auto combo = parse_key_chord("Ctrl+Shift+F9");
    CHECK(combo.has_value() && combo->ctrl && combo->shift && !combo->alt && combo->vk == 0x78);
    CHECK(format_key_chord(*combo) == "Ctrl+Shift+F9");

    const auto triple = parse_key_chord("Shift+Alt+Ctrl+F11");
    CHECK(triple.has_value() && triple->ctrl && triple->alt && triple->shift && triple->vk == 0x7A);
    CHECK(format_key_chord(*triple) == "Ctrl+Alt+Shift+F11");

    RowBindingConflictContext ctx{};
    ctx.menu_toggle_vks = {0x2D, 0x73}; // Insert, F4
    ctx.quick_hotkey_vks = {0x75};      // F6
    ctx.reserved.push_back(ReservedChord{KeyChord{0x76, false, false, false}, "custom_addon"});

    std::vector<RowKeyBinding> existing;
    CHECK(check_row_binding(*parse_key_chord("Alt+F4"), "self/god_mode", existing, ctx).verdict ==
          RowBindVerdict::Refuse);
    CHECK(check_row_binding(*parse_key_chord("F6"), "self/god_mode", existing, ctx).verdict ==
          RowBindVerdict::Refuse);
    CHECK(check_row_binding(*parse_key_chord("Ctrl+F7"), "self/god_mode", existing, ctx).verdict ==
          RowBindVerdict::Refuse);
    CHECK(check_row_binding(*combo, "ext_luau_chaos/meteor_rain", existing, ctx).verdict ==
          RowBindVerdict::Ok);

    existing.push_back(RowKeyBinding{"ext_luau_chaos/meteor_rain", *combo, BindCondition::Always, "Meteor Rain"});
    CHECK(check_row_binding(*combo, "self/god_mode", existing, ctx).verdict == RowBindVerdict::Refuse);

    // Closed-menu trigger vs open-menu / text-prompt suppression.
    RowBindingPoller poller{};
    std::array<bool, 256> keys{};
    auto key_down = [&](int vk) { return vk > 0 && vk < 256 && keys[static_cast<std::size_t>(vk)]; };

    RowBindingFireContext fire_ctx{};
    fire_ctx.enabled = true;
    fire_ctx.foreground = true;
    fire_ctx.natives_ready = true;
    fire_ctx.menu_open = true; // Menu open -> suppressed.

    keys[kRowBindVkControl] = true;
    keys[kRowBindVkShift] = true;
    keys[0x78] = true;
    CHECK(poller.poll(existing, fire_ctx, key_down).fired.empty());

    // Closing the menu while key is still held must NOT fire spuriously.
    fire_ctx.menu_open = false;
    CHECK(poller.poll(existing, fire_ctx, key_down).fired.empty());

    // Release and press cleanly with menu closed -> fires once.
    keys[0x78] = false;
    CHECK(poller.poll(existing, fire_ctx, key_down).fired.empty());
    keys[0x78] = true;
    auto res = poller.poll(existing, fire_ctx, key_down);
    CHECK(res.fired.size() == 1u && res.fired[0] == 0u);
    // Holding does not repeat.
    CHECK(poller.poll(existing, fire_ctx, key_down).fired.empty());

    // Suppressed while typing in search/text prompt.
    keys[0x78] = false;
    (void)poller.poll(existing, fire_ctx, key_down);
    fire_ctx.text_prompt_open = true;
    keys[0x78] = true;
    CHECK(poller.poll(existing, fire_ctx, key_down).fired.empty());
}

void test_menu_ext_abi_1_3_table() {
    const vise_menu_ext_v1* ext = global_plugin_menu_ext_v1();
    CHECK(ext != nullptr);
    CHECK(vise_menu_ext_compatible(ext) == 1);
    CHECK(ext->abi_major == 1 && ext->abi_minor >= 3);
    CHECK(offsetof(vise_menu_ext_v1, run_row) ==
          offsetof(vise_menu_ext_v1, set_visible) + sizeof(void*));
    CHECK(offsetof(vise_menu_ext_v1, get_row_toggle_state) ==
          offsetof(vise_menu_ext_v1, run_row) + sizeof(void*));
    CHECK(ext->run_row != nullptr && ext->get_row_toggle_state != nullptr);

    // Without hooks registered, invalid args return INVALID_ARG and valid ids return UNAVAILABLE.
    global_plugin_menu_registry().clear_row_control_hooks();
    int32_t enabled = -1;
    CHECK(ext->run_row(nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(ext->run_row("") == VISE_ERR_INVALID_ARG);
    CHECK(ext->run_row("bad_id") == VISE_ERR_INVALID_ARG);
    CHECK(ext->run_row("self/god_mode") == VISE_ERR_UNAVAILABLE);
    CHECK(ext->get_row_toggle_state(nullptr, &enabled) == VISE_ERR_INVALID_ARG);
    CHECK(ext->get_row_toggle_state("self/god_mode", nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(ext->get_row_toggle_state("self/god_mode", &enabled) == VISE_ERR_UNAVAILABLE);

    std::string seen_run;
    global_plugin_menu_registry().set_row_control_hooks(
        [&](std::string_view row_id) -> vise_status_t {
            seen_run = std::string(row_id);
            return VISE_OK;
        },
        [](std::string_view row_id, bool& out) -> vise_status_t {
            if (row_id == "self/god_mode") {
                out = true;
                return VISE_OK;
            }
            return VISE_ERR_NOT_FOUND;
        });

    CHECK(ext->run_row("ext_drift_mod/kick_tail") == VISE_OK);
    CHECK(seen_run == "ext_drift_mod/kick_tail");
    CHECK(ext->get_row_toggle_state("self/god_mode", &enabled) == VISE_OK && enabled == 1);
    CHECK(ext->get_row_toggle_state("self/missing", &enabled) == VISE_ERR_NOT_FOUND && enabled == 0);
    global_plugin_menu_registry().clear_row_control_hooks();

    // Shutdown synchronization regression: clear_row_control_hooks() must wait for
    // any in-flight run_row / get_row_toggle_state call so PluginRuntime cannot UAF.
    {
        std::atomic<bool> entered{false};
        std::atomic<bool> destroyed{false};
        std::atomic<bool> saw_destroyed_inside_hook{false};
        global_plugin_menu_registry().set_row_control_hooks(
            [&](std::string_view) -> vise_status_t {
                entered.store(true, std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                if (destroyed.load(std::memory_order_acquire)) {
                    saw_destroyed_inside_hook.store(true, std::memory_order_release);
                }
                return VISE_OK;
            },
            {});

        std::thread caller([&]() {
            CHECK(ext->run_row("self/god_mode") == VISE_OK);
        });
        while (!entered.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        global_plugin_menu_registry().clear_row_control_hooks();
        destroyed.store(true, std::memory_order_release);
        caller.join();
        CHECK(!saw_destroyed_inside_hook.load(std::memory_order_acquire));
    }
}

void test_list_rows_response_byte_budget() {
    // 400 long page IDs (~22 KB of pages JSON) + 500 large rows (~400 KB raw) must
    // strictly stay <= kMaxPipeResponseBytes and report truncated=true.
    std::vector<std::string> many_pages;
    many_pages.reserve(400u);
    for (int i = 0; i < 400; ++i) {
        many_pages.push_back("ext_very_long_plugin_submenu_page_identifier_" + std::to_string(i));
    }
    std::vector<ControlPipeRowEntry> many_rows;
    many_rows.reserve(500u);
    for (int i = 0; i < 500; ++i) {
        ControlPipeRowEntry r{};
        r.id = "ext_very_long_plugin_submenu_page_identifier_" + std::to_string(i % 400) +
               "/action_with_long_name_" + std::to_string(i);
        r.page = many_pages[static_cast<std::size_t>(i % 400)];
        r.label = std::string(600u, 'L');
        r.kind = "action";
        r.bindable = true;
        r.hotkey = "Ctrl+Shift+Alt+F12";
        many_rows.push_back(std::move(r));
    }
    const std::string json = format_control_pipe_list_rows(many_rows, many_pages, 500u, 0u, false);
    CHECK(json.size() <= kMaxPipeResponseBytes);
    CHECK(json.find("\"truncated\":true") != std::string::npos);
    CHECK(json.front() == '{' && json.back() == '}');
}

} // namespace

int main() {
    test_disabled_by_default_and_settings_roundtrip();
    test_protocol_parser_valid_and_negative();
    test_dispatcher_queue_bounds_and_handoff();
    test_row_key_bindings_modifiers_and_closed_menu_fire();
    test_menu_ext_abi_1_3_table();
    test_list_rows_response_byte_budget();

    if (g_failures != 0) {
        std::fprintf(stderr, "vise_menu_control_pipe_tests FAILED (%d failure(s))\n", g_failures);
        return 1;
    }
    std::puts("vise_menu_control_pipe_tests PASS");
    return 0;
}
