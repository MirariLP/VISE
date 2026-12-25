#include <vise/offline_core.hpp>
#include <vise.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using vise::offline::Core;

#define CHECK(...) do { \
    if (!(__VA_ARGS__)) { \
        std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #__VA_ARGS__); \
        return false; \
    } \
} while (false)

const vise_host_api_v1* first_api;
const vise_host_api_v1* second_api;

vise_status_t VISE_CALL init_first(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    first_api = host;
    return vise::fill_info(info, "first", "1", "test");
}

vise_status_t VISE_CALL init_second(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    second_api = host;
    return vise::fill_info(info, "second", "1", "test");
}

void VISE_CALL count_tick(void* user, double)
{
    if (user)
        ++*static_cast<int*>(user);
}

bool registration()
{
    Core core;
    Core::Plugin first(core);
    Core::Plugin second(core);
    CHECK(first.start(init_first) == VISE_OK);
    CHECK(second.start(init_second) == VISE_OK);
    const vise::Host api(first_api);
    const vise::Host other(second_api);

    CHECK(api.has_capability("script_tick"));
    CHECK(!api.has_capability("overlay"));
    CHECK(api.query_capability("script_tick", nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(api.register_tick(count_tick, nullptr, nullptr) == VISE_ERR_INVALID_ARG);
    vise_handle_t rejected{1, 1};
    CHECK(api.register_tick(nullptr, nullptr, &rejected) == VISE_ERR_INVALID_ARG);
    CHECK(rejected.id == 0 && rejected.generation == 0);
    CHECK(api.unregister_tick({}) == VISE_ERR_NOT_FOUND);

    std::array<int, Core::tick_capacity> calls{};
    std::array<vise_handle_t, Core::tick_capacity> handles{};
    for (std::size_t i = 0; i < handles.size(); ++i)
        CHECK(api.register_tick(count_tick, &calls[i], &handles[i]) == VISE_OK);
    rejected = handles.front();
    CHECK(api.register_tick(count_tick, &calls.front(), &rejected) == VISE_ERR_ALREADY_REGISTERED);
    CHECK(rejected.id == 0 && rejected.generation == 0);
    rejected = handles.front();
    CHECK(api.register_tick(count_tick, nullptr, &rejected) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(rejected.id == 0 && rejected.generation == 0);
    CHECK(other.unregister_tick(handles.front()) == VISE_ERR_NOT_FOUND);
    CHECK(core.dispatch(0.25) == VISE_OK);
    for (int count : calls)
        CHECK(count == 1);

    const auto old = handles.front();
    CHECK(api.unregister_tick(old) == VISE_OK);
    CHECK(api.unregister_tick(old) == VISE_ERR_NOT_FOUND);
    vise_handle_t reused{};
    CHECK(other.register_tick(count_tick, &calls[1], &reused) == VISE_OK);
    CHECK(reused.id == old.id && reused.generation != old.generation);
    CHECK(other.unregister_tick(old) == VISE_ERR_NOT_FOUND);
    CHECK(api.unregister_tick(reused) == VISE_ERR_NOT_FOUND);
    first.stop();
    CHECK(core.dispatch(0.25) == VISE_OK);
    CHECK(calls.front() == 1 && calls[1] == 2);
    CHECK(other.unregister_tick(reused) == VISE_OK);
    return true;
}

struct DispatchTrace {
    Core& core;
    vise::Host api;
    vise_handle_t remove{};
    vise_handle_t added{};
    vise_status_t nested = VISE_ERR_INTERNAL;
    vise_status_t removal = VISE_ERR_INTERNAL;
    vise_status_t addition = VISE_ERR_INTERNAL;
    std::array<char, 8> events{};
    std::size_t count = 0;
    double delta = 0;

    void record(char event, double dt) noexcept
    {
        if (count < events.size())
            events[count] = event;
        ++count;
        delta = dt;
    }
};

void VISE_CALL tick_c(void* user, double dt)
{
    static_cast<DispatchTrace*>(user)->record('C', dt);
}

void VISE_CALL tick_d(void* user, double dt)
{
    static_cast<DispatchTrace*>(user)->record('D', dt);
}

void VISE_CALL tick_b(void* user, double dt)
{
    static_cast<DispatchTrace*>(user)->record('B', dt);
}

void VISE_CALL tick_a(void* user, double dt)
{
    auto& trace = *static_cast<DispatchTrace*>(user);
    trace.record('A', dt);
    if (trace.count == 1) {
        trace.nested = trace.core.dispatch(dt);
        trace.removal = trace.api.unregister_tick(trace.remove);
        trace.addition = trace.api.register_tick(tick_d, user, &trace.added);
    }
}

bool dispatch()
{
    Core core;
    Core::Plugin first(core);
    Core::Plugin second(core);
    CHECK(first.start(init_first) == VISE_OK);
    CHECK(second.start(init_second) == VISE_OK);
    const vise::Host api(first_api);
    const vise::Host other(second_api);
    DispatchTrace trace{core, api};
    vise_handle_t a{}, c{};
    CHECK(api.register_tick(tick_a, &trace, &a) == VISE_OK);
    CHECK(api.register_tick(tick_b, &trace, &trace.remove) == VISE_OK);
    CHECK(other.register_tick(tick_c, &trace, &c) == VISE_OK);
    CHECK(core.dispatch(0.25) == VISE_OK);
    CHECK(trace.nested == VISE_ERR_UNAVAILABLE);
    CHECK(trace.removal == VISE_OK && trace.addition == VISE_OK);
    CHECK(trace.added.id == trace.remove.id && trace.added.generation != trace.remove.generation);
    CHECK(trace.count == 2 && std::string_view(trace.events.data(), 2) == "AC");
    CHECK(trace.delta == 0.25);
    CHECK(core.dispatch(0.5) == VISE_OK);
    CHECK(trace.count == 5 && std::string_view(trace.events.data(), 5) == "ACACD");
    CHECK(trace.delta == 0.5);
    return true;
}

int rejected_calls;
vise_handle_t rejected_handle;

vise_status_t VISE_CALL init_rejected(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const auto filled = init_first(host, info);
    if (filled != VISE_OK)
        return filled;

    const vise::Host api(host);
    const auto status = api.register_tick(count_tick, &rejected_calls, &rejected_handle);
    return status == VISE_OK ? VISE_ERR_INTERNAL : status;
}

vise_status_t VISE_CALL init_bad_metadata(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const auto status = init_rejected(host, info);
    if (status != VISE_ERR_INTERNAL)
        return status;

    ++info->abi_major;
    return VISE_OK;
}

bool lifecycle()
{
    Core core;
    Core::Plugin survivor(core);
    CHECK(survivor.start(init_second) == VISE_OK);
    const vise::Host other(second_api);
    vise_handle_t survivor_handle{};
    int survivor_calls = 0;
    CHECK(other.register_tick(count_tick, &survivor_calls, &survivor_handle) == VISE_OK);
    {
        Core::Plugin plugin(core);
        CHECK(plugin.start(nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(plugin.start(init_rejected) == VISE_ERR_INTERNAL);
        const vise::Host api(first_api);
        CHECK(plugin.info() == nullptr);
        CHECK(api.unregister_tick(rejected_handle) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 0 && survivor_calls == 1);

        CHECK(plugin.start(init_bad_metadata) == VISE_ERR_ABI_MISMATCH);
        CHECK(plugin.info() == nullptr);
        CHECK(api.unregister_tick(rejected_handle) == VISE_ERR_NOT_FOUND);

        CHECK(plugin.start(init_first) == VISE_OK);
        CHECK(plugin.start(init_second) == VISE_ERR_ALREADY_REGISTERED);
        CHECK(plugin.info() && vise::view(plugin.info()->name) == "first");
        vise_handle_t current{};
        CHECK(api.register_tick(count_tick, &rejected_calls, &current) == VISE_OK);
        CHECK(current.id == rejected_handle.id && current.generation != rejected_handle.generation);
        CHECK(api.unregister_tick(rejected_handle) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 1 && survivor_calls == 2);

        plugin.stop();
        plugin.stop();
        CHECK(plugin.info() == nullptr);
        CHECK(!api.has_capability("script_tick"));
        CHECK(api.unregister_tick(current) == VISE_ERR_NOT_FOUND);
        vise_handle_t denied = current;
        CHECK(api.register_tick(count_tick, &rejected_calls, &denied) == VISE_ERR_UNAVAILABLE);
        CHECK(denied.id == 0 && denied.generation == 0);
        CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 1 && survivor_calls == 3);

        CHECK(plugin.start(init_first) == VISE_OK);
        vise_handle_t restarted{};
        CHECK(api.register_tick(count_tick, &rejected_calls, &restarted) == VISE_OK);
        CHECK(restarted.id == current.id && restarted.generation != current.generation);
        CHECK(api.unregister_tick(current) == VISE_ERR_NOT_FOUND);
    }
    CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 1 && survivor_calls == 4);
    return true;
}

vise_status_t VISE_CALL init_bad_name(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const auto status = init_rejected(host, info);
    if (status != VISE_ERR_INTERNAL)
        return status;

    info->name = {nullptr, 1};
    return VISE_OK;
}

struct ShutdownTrace {
    Core* core = nullptr;
    unsigned calls = 0;
    bool same_api = false;
    vise_status_t removal = VISE_ERR_INTERNAL;
    vise_status_t registration = VISE_ERR_INTERNAL;
    vise_status_t dispatch = VISE_ERR_INTERNAL;
};

ShutdownTrace shutdown_trace;

void VISE_CALL shutdown_probe(const vise_host_api_v1* host)
{
    const vise::Host api(host);
    ++shutdown_trace.calls;
    shutdown_trace.same_api = host == first_api;
    shutdown_trace.removal = api.unregister_tick(rejected_handle);
    vise_handle_t handle{};
    shutdown_trace.registration = api.register_tick(count_tick, nullptr, &handle);
    shutdown_trace.dispatch = shutdown_trace.core->dispatch(1);
}

bool shutdown()
{
    Core core;
    shutdown_trace.core = &core;
    {
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_rejected, shutdown_probe) == VISE_ERR_INTERNAL);
        CHECK(shutdown_trace.calls == 0);
        CHECK(plugin.start(init_bad_metadata, shutdown_probe) == VISE_ERR_ABI_MISMATCH);
        CHECK(shutdown_trace.calls == 1 && shutdown_trace.same_api);
        CHECK(shutdown_trace.removal == VISE_OK);
        CHECK(shutdown_trace.registration == VISE_ERR_UNAVAILABLE);
        CHECK(shutdown_trace.dispatch == VISE_ERR_UNAVAILABLE);
        CHECK(plugin.start(init_bad_name, shutdown_probe) == VISE_ERR_INVALID_ARG);
        CHECK(shutdown_trace.calls == 2 && shutdown_trace.removal == VISE_OK);
        CHECK(plugin.info() == nullptr);
        CHECK(vise::Host(first_api).unregister_tick(rejected_handle) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 0);

        CHECK(plugin.start(init_first, shutdown_probe) == VISE_OK);
        const vise::Host api(first_api);
        CHECK(api.register_tick(count_tick, &rejected_calls, &rejected_handle) == VISE_OK);
        plugin.stop();
        plugin.stop();
        CHECK(shutdown_trace.calls == 3 && shutdown_trace.removal == VISE_OK);
        CHECK(api.unregister_tick(rejected_handle) == VISE_ERR_NOT_FOUND);
        CHECK(plugin.start(init_first, shutdown_probe) == VISE_OK);
    }
    CHECK(shutdown_trace.calls == 4);
    CHECK(core.dispatch(1) == VISE_OK && rejected_calls == 0);
    return true;
}

struct DeferredStopTrace {
    Core::Plugin& session;
    std::array<char, 4> events{};
    std::size_t count = 0;

    void record(char event) noexcept
    {
        if (count < events.size())
            events[count] = event;
        ++count;
    }
};

DeferredStopTrace* deferred_trace;

void VISE_CALL request_stop(void* userdata, double)
{
    auto& trace = *static_cast<DeferredStopTrace*>(userdata);
    trace.record('B');
    trace.session.stop();
    trace.session.stop();
    trace.record('E');
}

void VISE_CALL finish_deferred_stop(const vise_host_api_v1*)
{
    deferred_trace->record('S');
}

bool deferred_stop()
{
    Core core;
    Core::Plugin stopping(core);
    Core::Plugin survivor(core);
    DeferredStopTrace trace{stopping};
    deferred_trace = &trace;
    CHECK(stopping.start(init_first, finish_deferred_stop) == VISE_OK);
    CHECK(survivor.start(init_second) == VISE_OK);

    const vise::Host first(first_api);
    const vise::Host second(second_api);
    vise_handle_t request{}, skipped{}, peer{};
    int skipped_count = 0;
    int peer_count = 0;
    CHECK(first.register_tick(request_stop, &trace, &request) == VISE_OK);
    CHECK(first.register_tick(count_tick, &skipped_count, &skipped) == VISE_OK);
    CHECK(second.register_tick(count_tick, &peer_count, &peer) == VISE_OK);

    CHECK(core.dispatch(1) == VISE_OK);
    CHECK(trace.count == 3 && std::string_view(trace.events.data(), 3) == "BES");
    CHECK(stopping.info() == nullptr && skipped_count == 0 && peer_count == 1);
    CHECK(first.unregister_tick(request) == VISE_ERR_NOT_FOUND);
    CHECK(first.unregister_tick(skipped) == VISE_ERR_NOT_FOUND);
    stopping.stop();
    CHECK(core.dispatch(1) == VISE_OK);
    CHECK(trace.count == 3 && skipped_count == 0 && peer_count == 2);
    return true;
}

vise_status_t VISE_CALL init_major_mismatch_full(const vise_host_api_v1*,
                                                 vise_plugin_info_v1* info)
{
    const auto status = vise::fill_info(info, "major-full", "1", "test");
    if (status != VISE_OK)
        return status;
    info->abi_major = static_cast<uint16_t>(VISE_ABI_MAJOR + 1);
    info->abi_minor = 0;
    return VISE_OK;
}

vise_status_t VISE_CALL init_major_mismatch_short(const vise_host_api_v1*,
                                                  vise_plugin_info_v1* info)
{
    info->size = 8;
    info->abi_major = static_cast<uint16_t>(VISE_ABI_MAJOR + 1);
    info->abi_minor = 2;
    return VISE_OK;
}

vise_status_t VISE_CALL init_minor_too_new(const vise_host_api_v1*, vise_plugin_info_v1* info)
{
    const auto status = vise::fill_info(info, "minor-new", "1", "test");
    if (status != VISE_OK)
        return status;
    info->abi_minor = static_cast<uint16_t>(VISE_ABI_MINOR + 1);
    return VISE_OK;
}

vise_status_t VISE_CALL init_size_zero(const vise_host_api_v1*, vise_plugin_info_v1* info)
{
    info->size = 0;
    return VISE_OK;
}

vise_status_t VISE_CALL init_size_eight_matching_major(const vise_host_api_v1*,
                                                       vise_plugin_info_v1* info)
{
    info->size = 8;
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = VISE_ABI_MINOR;
    return VISE_OK;
}

vise_status_t VISE_CALL init_reject_host_abi_empty(const vise_host_api_v1*,
                                                   vise_plugin_info_v1*)
{
    return VISE_ERR_ABI_MISMATCH;
}

vise_status_t VISE_CALL init_reject_host_abi_header(const vise_host_api_v1*,
                                                    vise_plugin_info_v1* info)
{
    info->size = 8;
    info->abi_major = VISE_ABI_MAJOR;
    info->abi_minor = static_cast<uint16_t>(VISE_ABI_MINOR + 1);
    return VISE_ERR_ABI_MISMATCH;
}

struct BusyStartTrace {
    Core::Plugin& target;
    vise_status_t status = VISE_OK;
    bool called = false;
};

void VISE_CALL start_from_tick(void* user, double)
{
    auto& trace = *static_cast<BusyStartTrace*>(user);
    trace.called = true;
    trace.status = trace.target.start(init_second);
}

bool diagnostics()
{
    Core core;
    Core::Plugin plugin(core);

    // missing_entry
    CHECK(plugin.start(nullptr) == VISE_ERR_INVALID_ARG);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::missing_entry);
        CHECK(d.status == VISE_ERR_INVALID_ARG);
        CHECK(d.expected_info_size == sizeof(vise_plugin_info_v1));
        CHECK(d.reported_info_size == 0);
        CHECK(d.host_abi_major == VISE_ABI_MAJOR && d.host_abi_minor == VISE_ABI_MINOR);
        CHECK(!d.has_reported_abi);
    }

    // abi_major_mismatch (full info size)
    CHECK(plugin.start(init_major_mismatch_full) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::abi_major_mismatch);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == sizeof(vise_plugin_info_v1));
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR + 1);
        CHECK(d.reported_abi_minor == 0);
    }

    // abi_major_mismatch (size >= 8 and < sizeof(vise_plugin_info_v1))
    CHECK(plugin.start(init_major_mismatch_short) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::abi_major_mismatch);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == 8);
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR + 1);
        CHECK(d.reported_abi_minor == 2);
    }

    // abi_minor_too_new
    CHECK(plugin.start(init_minor_too_new) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::abi_minor_too_new);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == sizeof(vise_plugin_info_v1));
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR);
        CHECK(d.reported_abi_minor == VISE_ABI_MINOR + 1);
    }

    // info_size_too_small (size == 0, without ABI header)
    CHECK(plugin.start(init_size_zero) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::info_size_too_small);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(!d.has_reported_abi);
        CHECK(d.reported_info_size == 0);
        CHECK(d.expected_info_size == sizeof(vise_plugin_info_v1));
    }

    // info_size_too_small (size == 8 with matching major ABI)
    CHECK(plugin.start(init_size_eight_matching_major) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::info_size_too_small);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == 8);
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR);
        CHECK(d.reported_abi_minor == VISE_ABI_MINOR);
    }

    // plugin_rejected_host_abi (without ABI header)
    CHECK(plugin.start(init_reject_host_abi_empty) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::plugin_rejected_host_abi);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(!d.has_reported_abi);
        CHECK(d.reported_info_size == 0);
    }

    // plugin_rejected_host_abi (with ABI header)
    CHECK(plugin.start(init_reject_host_abi_header) == VISE_ERR_ABI_MISMATCH);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::plugin_rejected_host_abi);
        CHECK(d.status == VISE_ERR_ABI_MISMATCH);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == 8);
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR);
        CHECK(d.reported_abi_minor == VISE_ABI_MINOR + 1);
    }

    // invalid_metadata_view
    CHECK(plugin.start(init_bad_name) == VISE_ERR_INVALID_ARG);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::invalid_metadata_view);
        CHECK(d.status == VISE_ERR_INVALID_ARG);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == sizeof(vise_plugin_info_v1));
    }

    // init_failed
    CHECK(plugin.start(init_rejected) == VISE_ERR_INTERNAL);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::init_failed);
        CHECK(d.status == VISE_ERR_INTERNAL);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == sizeof(vise_plugin_info_v1));
    }

    // none / VISE_OK on success
    CHECK(plugin.start(init_first) == VISE_OK);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::none);
        CHECK(d.status == VISE_OK);
        CHECK(d.has_reported_abi);
        CHECK(d.reported_info_size == sizeof(vise_plugin_info_v1));
        CHECK(d.reported_abi_major == VISE_ABI_MAJOR);
        CHECK(d.reported_abi_minor == VISE_ABI_MINOR);
        CHECK(d.host_abi_major == VISE_ABI_MAJOR && d.host_abi_minor == VISE_ABI_MINOR);
    }

    // already_started
    CHECK(plugin.start(init_second) == VISE_ERR_ALREADY_REGISTERED);
    {
        const auto& d = plugin.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::already_started);
        CHECK(d.status == VISE_ERR_ALREADY_REGISTERED);
        CHECK(!d.has_reported_abi);
    }

    // host_busy (calling start from a tick callback)
    Core::Plugin peer(core);
    BusyStartTrace busy{peer};
    vise_handle_t tick{};
    CHECK(vise::Host(first_api).register_tick(start_from_tick, &busy, &tick) == VISE_OK);
    CHECK(core.dispatch(0.125) == VISE_OK);
    CHECK(busy.called);
    CHECK(busy.status == VISE_ERR_UNAVAILABLE);
    {
        const auto& d = peer.start_diagnostic();
        CHECK(d.failure == Core::StartFailure::host_busy);
        CHECK(d.status == VISE_ERR_UNAVAILABLE);
        CHECK(!d.has_reported_abi);
        CHECK(d.host_abi_major == VISE_ABI_MAJOR && d.host_abi_minor == VISE_ABI_MINOR);
    }

    CHECK(peer.start(init_second) == VISE_OK);
    CHECK(peer.start_diagnostic().failure == Core::StartFailure::none);
    CHECK(peer.start_diagnostic().status == VISE_OK);
    return true;
}

void VISE_CALL count_ui(void* user)
{
    if (user)
        ++*static_cast<int*>(user);
}

struct UiDispatchTrace {
    Core& core;
    vise::Host api;
    vise_handle_t remove{};
    vise_handle_t added{};
    vise_status_t nested_ui = VISE_ERR_INTERNAL;
    vise_status_t nested_tick = VISE_ERR_INTERNAL;
    vise_status_t removal = VISE_ERR_INTERNAL;
    vise_status_t addition = VISE_ERR_INTERNAL;
    std::string events{};
    std::vector<std::string> observed_tabs{};
};

void observe_ui_tab(void* context, vise_str_view_t tab_name) noexcept
{
    auto& trace = *static_cast<UiDispatchTrace*>(context);
    trace.observed_tabs.emplace_back(tab_name.data, tab_name.len);
}

void VISE_CALL ui_b(void* user)
{
    static_cast<UiDispatchTrace*>(user)->events.push_back('B');
}

void VISE_CALL ui_c(void* user)
{
    static_cast<UiDispatchTrace*>(user)->events.push_back('C');
}

void VISE_CALL ui_d(void* user)
{
    static_cast<UiDispatchTrace*>(user)->events.push_back('D');
}

void VISE_CALL ui_a(void* user)
{
    auto& trace = *static_cast<UiDispatchTrace*>(user);
    trace.events.push_back('A');
    if (trace.events.size() == 1) {
        trace.nested_ui = trace.core.dispatch_ui();
        trace.nested_tick = trace.core.dispatch(0.25);
        trace.removal = trace.api.unregister_ui(trace.remove);
        trace.addition = trace.api.register_ui("Delta", ui_d, user, &trace.added);
    }
}

struct CrossDispatchTrace {
    Core& core;
    vise_status_t status = VISE_ERR_INTERNAL;
    bool called = false;
};

void VISE_CALL dispatch_ui_from_tick(void* user, double)
{
    auto& trace = *static_cast<CrossDispatchTrace*>(user);
    trace.called = true;
    trace.status = trace.core.dispatch_ui();
}

void VISE_CALL request_ui_stop(void* userdata)
{
    auto& trace = *static_cast<DeferredStopTrace*>(userdata);
    trace.record('B');
    trace.session.stop();
    trace.session.stop();
    trace.record('E');
}

int rejected_ui_calls;
vise_handle_t rejected_ui_handle;

vise_status_t VISE_CALL init_ui_rejected(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const auto filled = init_first(host, info);
    if (filled != VISE_OK)
        return filled;

    const vise::Host api(host);
    const auto status = api.register_ui("Rollback", count_ui, &rejected_ui_calls,
                                        &rejected_ui_handle);
    return status == VISE_OK ? VISE_ERR_INTERNAL : status;
}

vise_status_t VISE_CALL init_ui_bad_metadata(const vise_host_api_v1* host,
                                             vise_plugin_info_v1* info)
{
    const auto status = init_ui_rejected(host, info);
    if (status != VISE_ERR_INTERNAL)
        return status;

    ++info->abi_major;
    return VISE_OK;
}

bool ui_overlay()
{
    // Default Core keeps overlay disabled.
    {
        Core disabled;
        CHECK(!disabled.overlay_enabled());
        CHECK(disabled.ui_count() == 0);
        CHECK(disabled.dispatch_ui() == VISE_ERR_NOT_SUPPORTED);

        Core::Plugin plugin(disabled);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        CHECK(api.has_capability("script_tick"));
        CHECK(!api.has_capability("overlay"));

        vise_handle_t rejected{1, 1};
        CHECK(api.register_ui("Tab", count_ui, nullptr, &rejected) == VISE_ERR_NOT_SUPPORTED);
        CHECK(rejected.id == 0 && rejected.generation == 0);
        CHECK(api.register_ui("Tab", count_ui, nullptr, nullptr) == VISE_ERR_NOT_SUPPORTED);
        CHECK(api.unregister_ui({static_cast<uint32_t>(Core::tick_capacity + 1), 1}) ==
              VISE_ERR_NOT_SUPPORTED);
        CHECK(disabled.ui_count() == 0);
    }

    // Registration validation, capacity, ownership, handle disjointness, and generation reuse.
    {
        Core core(nullptr, nullptr, true);
        CHECK(core.overlay_enabled());
        CHECK(core.ui_count() == 0);

        Core::Plugin first(core);
        Core::Plugin second(core);
        CHECK(first.start(init_first) == VISE_OK);
        CHECK(second.start(init_second) == VISE_OK);
        const vise::Host api(first_api);
        const vise::Host other(second_api);

        CHECK(api.has_capability("script_tick"));
        CHECK(api.has_capability("overlay"));

        CHECK(api.register_ui("Tab", count_ui, nullptr, nullptr) == VISE_ERR_INVALID_ARG);

        vise_handle_t rejected{1, 1};
        CHECK(api.register_ui("Tab", nullptr, nullptr, &rejected) == VISE_ERR_INVALID_ARG);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        rejected = {1, 1};
        CHECK(api.register_ui("", count_ui, nullptr, &rejected) == VISE_ERR_INVALID_ARG);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        rejected = {1, 1};
        CHECK(first_api->register_ui(first_api->ctx, {nullptr, 3}, count_ui, nullptr, &rejected) ==
              VISE_ERR_INVALID_ARG);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        rejected = {1, 1};
        CHECK(first_api->register_ui(first_api->ctx, {nullptr, 0}, count_ui, nullptr, &rejected) ==
              VISE_ERR_INVALID_ARG);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        const std::string too_long(Core::max_ui_tab_name + 1, 'x');
        rejected = {1, 1};
        CHECK(api.register_ui(too_long, count_ui, nullptr, &rejected) == VISE_ERR_INVALID_ARG);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        CHECK(api.unregister_ui({}) == VISE_ERR_NOT_FOUND);

        std::array<int, Core::ui_capacity> calls{};
        std::array<vise_handle_t, Core::ui_capacity> handles{};
        const std::string max_tab(Core::max_ui_tab_name, 'm');
        for (std::size_t i = 0; i < handles.size(); ++i) {
            const std::string_view name = i == 0 ? std::string_view(max_tab) : "Tab";
            CHECK(api.register_ui(name, count_ui, &calls[i], &handles[i]) == VISE_OK);
        }
        CHECK(core.ui_count() == Core::ui_capacity);

        rejected = handles.front();
        CHECK(api.register_ui("DifferentName", count_ui, &calls.front(), &rejected) ==
              VISE_ERR_ALREADY_REGISTERED);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        rejected = handles.front();
        CHECK(api.register_ui("Overflow", count_ui, nullptr, &rejected) == VISE_ERR_OUT_OF_MEMORY);
        CHECK(rejected.id == 0 && rejected.generation == 0);

        CHECK(other.unregister_ui(handles.front()) == VISE_ERR_NOT_FOUND);

        // Tick and UI handle spaces must be disjoint.
        int tick_calls = 0;
        vise_handle_t tick_handle{};
        CHECK(api.register_tick(count_tick, &tick_calls, &tick_handle) == VISE_OK);
        CHECK(api.unregister_ui(tick_handle) == VISE_ERR_NOT_FOUND);
        CHECK(api.unregister_tick(handles.front()) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch(0.25) == VISE_OK && tick_calls == 1);
        CHECK(core.dispatch_ui() == VISE_OK);
        for (int count : calls)
            CHECK(count == 1);
        CHECK(api.unregister_tick(tick_handle) == VISE_OK);

        const auto old = handles.front();
        CHECK(api.unregister_ui(old) == VISE_OK);
        CHECK(core.ui_count() == Core::ui_capacity - 1);
        CHECK(api.unregister_ui(old) == VISE_ERR_NOT_FOUND);

        vise_handle_t reused{};
        CHECK(other.register_ui("Reused", count_ui, &calls[1], &reused) == VISE_OK);
        CHECK(reused.id == old.id && reused.generation != old.generation);
        CHECK(other.unregister_ui(old) == VISE_ERR_NOT_FOUND);
        CHECK(api.unregister_ui(reused) == VISE_ERR_NOT_FOUND);

        first.stop();
        CHECK(core.ui_count() == 1);
        CHECK(core.dispatch_ui() == VISE_OK);
        CHECK(calls.front() == 1 && calls[1] == 2);
        CHECK(other.unregister_ui(reused) == VISE_OK);
        CHECK(core.ui_count() == 0);
    }

    // Dispatch order, copied tab names, mutation during dispatch, and re-entrancy guards.
    {
        Core core(nullptr, nullptr, true);
        Core::Plugin first(core);
        Core::Plugin second(core);
        CHECK(first.start(init_first) == VISE_OK);
        CHECK(second.start(init_second) == VISE_OK);
        const vise::Host api(first_api);
        const vise::Host other(second_api);

        UiDispatchTrace trace{core, api};
        char tab_a[] = "Alpha";
        char tab_b[] = "Beta";
        char tab_c[] = "Gamma";
        vise_handle_t a{}, c{};
        CHECK(api.register_ui(tab_a, ui_a, &trace, &a) == VISE_OK);
        CHECK(api.register_ui(tab_b, ui_b, &trace, &trace.remove) == VISE_OK);
        CHECK(other.register_ui(tab_c, ui_c, &trace, &c) == VISE_OK);

        // Overwrite caller stack strings to verify tab names were copied into slot storage.
        std::memset(tab_a, '#', sizeof(tab_a) - 1);
        std::memset(tab_b, '#', sizeof(tab_b) - 1);
        std::memset(tab_c, '#', sizeof(tab_c) - 1);

        CHECK(core.dispatch_ui(observe_ui_tab, &trace) == VISE_OK);
        CHECK(trace.nested_ui == VISE_ERR_UNAVAILABLE);
        CHECK(trace.nested_tick == VISE_ERR_UNAVAILABLE);
        CHECK(trace.removal == VISE_OK && trace.addition == VISE_OK);
        CHECK(trace.added.id == trace.remove.id &&
              trace.added.generation != trace.remove.generation);
        CHECK(trace.events == "AC");
        CHECK(trace.observed_tabs.size() == 2);
        CHECK(trace.observed_tabs[0] == "Alpha" && trace.observed_tabs[1] == "Gamma");

        CHECK(core.dispatch_ui(observe_ui_tab, &trace) == VISE_OK);
        CHECK(trace.events == "ACACD");
        CHECK(trace.observed_tabs.size() == 5);
        CHECK(trace.observed_tabs[2] == "Alpha");
        CHECK(trace.observed_tabs[3] == "Gamma");
        CHECK(trace.observed_tabs[4] == "Delta");

        // dispatch_ui from inside tick dispatch is also rejected.
        CrossDispatchTrace cross{core};
        vise_handle_t tick{};
        CHECK(api.register_tick(dispatch_ui_from_tick, &cross, &tick) == VISE_OK);
        CHECK(core.dispatch(0.1) == VISE_OK);
        CHECK(cross.called && cross.status == VISE_ERR_UNAVAILABLE);
    }

    // Deferred stop from a UI callback.
    {
        Core core(nullptr, nullptr, true);
        Core::Plugin stopping(core);
        Core::Plugin survivor(core);
        DeferredStopTrace trace{stopping};
        deferred_trace = &trace;
        CHECK(stopping.start(init_first, finish_deferred_stop) == VISE_OK);
        CHECK(survivor.start(init_second) == VISE_OK);

        const vise::Host first(first_api);
        const vise::Host second(second_api);
        vise_handle_t request{}, skipped{}, peer{};
        int skipped_count = 0;
        int peer_count = 0;
        CHECK(first.register_ui("Stopper", request_ui_stop, &trace, &request) == VISE_OK);
        CHECK(first.register_ui("Skipped", count_ui, &skipped_count, &skipped) == VISE_OK);
        CHECK(second.register_ui("Peer", count_ui, &peer_count, &peer) == VISE_OK);
        CHECK(core.ui_count() == 3);

        CHECK(core.dispatch_ui() == VISE_OK);
        CHECK(trace.count == 3 && std::string_view(trace.events.data(), 3) == "BES");
        CHECK(stopping.info() == nullptr && skipped_count == 0 && peer_count == 1);
        CHECK(core.ui_count() == 1);
        CHECK(!first.has_capability("overlay"));
        CHECK(first.unregister_ui(request) == VISE_ERR_NOT_FOUND);
        CHECK(first.unregister_ui(skipped) == VISE_ERR_NOT_FOUND);

        vise_handle_t denied = peer;
        CHECK(first.register_ui("Denied", count_ui, nullptr, &denied) == VISE_ERR_UNAVAILABLE);
        CHECK(denied.id == 0 && denied.generation == 0);

        stopping.stop();
        CHECK(core.dispatch_ui() == VISE_OK);
        CHECK(trace.count == 3 && skipped_count == 0 && peer_count == 2);
    }

    // Failed init, rejected metadata, and explicit stop clean up registered UI callbacks.
    {
        Core core(nullptr, nullptr, true);
        Core::Plugin survivor(core);
        CHECK(survivor.start(init_second) == VISE_OK);
        const vise::Host other(second_api);
        int survivor_calls = 0;
        vise_handle_t survivor_handle{};
        CHECK(other.register_ui("Survivor", count_ui, &survivor_calls, &survivor_handle) ==
              VISE_OK);
        CHECK(core.ui_count() == 1);

        rejected_ui_calls = 0;
        rejected_ui_handle = {};
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_ui_rejected) == VISE_ERR_INTERNAL);
        const vise::Host api(first_api);
        CHECK(core.ui_count() == 1);
        CHECK(api.unregister_ui(rejected_ui_handle) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch_ui() == VISE_OK && rejected_ui_calls == 0 && survivor_calls == 1);

        CHECK(plugin.start(init_ui_bad_metadata) == VISE_ERR_ABI_MISMATCH);
        CHECK(core.ui_count() == 1);
        CHECK(api.unregister_ui(rejected_ui_handle) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch_ui() == VISE_OK && rejected_ui_calls == 0 && survivor_calls == 2);

        CHECK(plugin.start(init_first) == VISE_OK);
        int active_calls = 0;
        vise_handle_t h1{}, h2{};
        CHECK(api.register_ui("One", count_ui, &active_calls, &h1) == VISE_OK);
        CHECK(api.register_ui("Two", count_ui, &rejected_ui_calls, &h2) == VISE_OK);
        CHECK(core.ui_count() == 3);
        CHECK(core.dispatch_ui() == VISE_OK && active_calls == 1 && rejected_ui_calls == 1 &&
              survivor_calls == 3);

        plugin.stop();
        CHECK(core.ui_count() == 1);
        CHECK(api.unregister_ui(h1) == VISE_ERR_NOT_FOUND);
        CHECK(api.unregister_ui(h2) == VISE_ERR_NOT_FOUND);
        CHECK(core.dispatch_ui() == VISE_OK && active_calls == 1 && rejected_ui_calls == 1 &&
              survivor_calls == 4);
    }

    return true;
}

constexpr uint64_t native_hash_add_i32 = 0x1000000000000001ULL;
constexpr uint64_t native_hash_echo_handle = 0x1111222233334444ULL;
constexpr uint64_t native_hash_echo_vec3 = 0x2222333344445555ULL;
constexpr uint64_t native_hash_echo_f32 = 0x3333444455556666ULL;
constexpr uint64_t native_hash_echo_bool = 0x4444555566667777ULL;
constexpr uint64_t native_hash_iface_alias = 0x5555666677778888ULL;
constexpr uint32_t native_iface_type_id = 0x1A2B3C4Du;
constexpr uint32_t native_iface_method_slot = 3u;

vise_status_t handler_add_i32(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 2u)
        return VISE_ERR_INVALID_ARG;
    const int32_t sum = ctx.arg_i32(0u) + ctx.arg_i32(1u);
    return ctx.set_return_i32(sum, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

vise_status_t handler_echo_handle(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 2u)
        return VISE_ERR_INVALID_ARG;
    if (!ctx.set_return_u64(ctx.arg_u64(0u), 0u) || !ctx.set_return_u64(ctx.arg_u64(1u), 1u))
        return VISE_ERR_INTERNAL;
    return VISE_OK;
}

vise_status_t handler_echo_vec3(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 2u)
        return VISE_ERR_INVALID_ARG;
    if (!ctx.set_return_u64(ctx.arg_u64(0u), 0u) || !ctx.set_return_u64(ctx.arg_u64(1u), 1u))
        return VISE_ERR_INTERNAL;
    return VISE_OK;
}

vise_status_t handler_echo_f32(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 1u)
        return VISE_ERR_INVALID_ARG;
    return ctx.set_return_f32(ctx.arg_f32(0u), 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

vise_status_t handler_echo_bool(void*, vise::core::NativeCallContext& ctx) noexcept
{
    if (ctx.arg_count != 1u)
        return VISE_ERR_INVALID_ARG;
    const uint64_t flag = static_cast<uint32_t>(ctx.arg_u64(0u)) != 0u ? 1u : 0u;
    return ctx.set_return_u64(flag, 0u) ? VISE_OK : VISE_ERR_INTERNAL;
}

vise_status_t handler_iface_coords(void*, vise::core::NativeCallContext& ctx) noexcept
{
    // Expects 16-byte handle (slots 0..1) + bool (slot 2), returns 2-slot Vec3.
    if (ctx.arg_count != 3u)
        return VISE_ERR_INVALID_ARG;
    const bool negate = static_cast<uint32_t>(ctx.arg_u64(2u)) != 0u;
    const float x = negate ? -0.0f : 12.5f;
    const float y = negate ? -24.25f : 24.25f;
    const float z = static_cast<float>(ctx.arg_u64(0u) & 0xFFu) +
                    static_cast<float>(ctx.arg_u64(1u) & 0xFFu);
    const uint64_t lo = static_cast<uint64_t>(std::bit_cast<uint32_t>(x)) |
                        (static_cast<uint64_t>(std::bit_cast<uint32_t>(y)) << 32u);
    const uint64_t hi = static_cast<uint64_t>(std::bit_cast<uint32_t>(z));
    if (!ctx.set_return_u64(lo, 0u) || !ctx.set_return_u64(hi, 1u))
        return VISE_ERR_INTERNAL;
    return VISE_OK;
}

struct NativeAbiTrace {
    const vise_host_api_v1* host = nullptr;

    // Observed during init
    bool init_ran = false;
    vise_status_t init_cap_status = VISE_ERR_INTERNAL;
    int32_t init_cap_present = -1;
    vise_status_t init_resolve_ok = VISE_ERR_INTERNAL;
    uint64_t init_resolved_hash = 0u;
    vise_status_t init_resolve_unknown = VISE_ERR_INTERNAL;
    uint64_t init_unknown_hash = 1u;
    vise_status_t init_resolve_empty = VISE_ERR_INTERNAL;
    vise_status_t init_resolve_null_empty = VISE_ERR_INTERNAL;
    vise_status_t init_resolve_null_nonempty = VISE_ERR_INTERNAL;
    vise_status_t init_resolve_null_out = VISE_ERR_INTERNAL;
    vise_status_t init_invoke_native = VISE_ERR_INTERNAL;
    vise_status_t init_invoke_interface = VISE_ERR_INTERNAL;

    // Observed during dispatch_ui
    bool ui_ran = false;
    vise_status_t ui_invoke_native = VISE_ERR_INTERNAL;
    vise_status_t ui_invoke_interface = VISE_ERR_INTERNAL;
    vise_status_t ui_resolve_ok = VISE_ERR_INTERNAL;

    // Observed during tick
    bool tick_ran = false;
    bool tick_ok = false;

    // Observed during shutdown
    bool shutdown_ran = false;
    vise_status_t shutdown_cap_status = VISE_ERR_INTERNAL;
    int32_t shutdown_cap_present = -1;
    vise_status_t shutdown_resolve = VISE_ERR_INTERNAL;
    vise_status_t shutdown_invoke_native = VISE_ERR_INTERNAL;
    vise_status_t shutdown_invoke_interface = VISE_ERR_INTERNAL;
};

NativeAbiTrace* native_abi_trace = nullptr;

vise_status_t VISE_CALL init_native_abi(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    auto& trace = *native_abi_trace;
    trace.host = host;
    trace.init_ran = true;

    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;

    trace.init_cap_status = api.query_capability("natives", &trace.init_cap_present);
    trace.init_resolve_ok = api.resolve_native_name("TEST::ECHO_HANDLE", &trace.init_resolved_hash);
    trace.init_resolve_unknown = api.resolve_native_name("TEST::UNKNOWN", &trace.init_unknown_hash);
    uint64_t scratch_hash = 0xAAu;
    trace.init_resolve_empty = api.resolve_native_name("", &scratch_hash);
    trace.init_resolve_null_empty = host->resolve_native_name(host->ctx, {nullptr, 0u}, &scratch_hash);
    trace.init_resolve_null_nonempty =
        host->resolve_native_name(host->ctx, {nullptr, 5u}, &scratch_hash);
    trace.init_resolve_null_out = api.resolve_native_name("TEST::ECHO_HANDLE", nullptr);

    vise::NativeCall call{};
    trace.init_invoke_native = api.invoke_native(native_hash_add_i32, call);
    trace.init_invoke_interface =
        api.invoke_interface(native_iface_type_id, native_iface_method_slot, call);

    return vise::fill_info(info, "native-abi-test", "1", "test");
}

void VISE_CALL shutdown_native_abi(const vise_host_api_v1* host)
{
    auto& trace = *native_abi_trace;
    trace.shutdown_ran = true;
    const vise::Host api(host);
    trace.shutdown_cap_status = api.query_capability("natives", &trace.shutdown_cap_present);
    uint64_t hash = 0xFFu;
    trace.shutdown_resolve = api.resolve_native_name("TEST::ECHO_HANDLE", &hash);
    vise::NativeCall call{};
    trace.shutdown_invoke_native = api.invoke_native(native_hash_add_i32, call);
    trace.shutdown_invoke_interface =
        api.invoke_interface(native_iface_type_id, native_iface_method_slot, call);
}

void VISE_CALL ui_native_abi(void* user)
{
    auto& trace = *static_cast<NativeAbiTrace*>(user);
    trace.ui_ran = true;
    const vise::Host api(trace.host);
    vise::NativeCall call{};
    trace.ui_invoke_native = api.invoke_native(native_hash_add_i32, call);
    trace.ui_invoke_interface =
        api.invoke_interface(native_iface_type_id, native_iface_method_slot, call);
    uint64_t hash = 0u;
    trace.ui_resolve_ok = api.resolve_native_name("TEST::ECHO_HANDLE", &hash);
}

bool run_native_tick_checks(const vise_host_api_v1* host)
{
    const vise::Host api(host);

    // Capability and name resolution during tick.
    int32_t present = 0;
    CHECK(api.query_capability("natives", &present) == VISE_OK && present == 1);
    CHECK(api.has_natives());

    uint64_t hash = 0u;
    CHECK(api.resolve_native_name("TEST::ADD_I32", &hash) == VISE_OK && hash == native_hash_add_i32);
    CHECK(api.resolve_native_name("TEST::MISSING", &hash) == VISE_ERR_NOT_FOUND && hash == 0u);
    CHECK(api.resolve_native_name("", &hash) == VISE_ERR_INVALID_ARG);
    CHECK(host->resolve_native_name(host->ctx, {nullptr, 0u}, &hash) == VISE_ERR_INVALID_ARG);
    CHECK(host->resolve_native_name(host->ctx, {nullptr, 3u}, &hash) == VISE_ERR_INVALID_ARG);
    CHECK(api.resolve_native_name("TEST::ADD_I32", nullptr) == VISE_ERR_INVALID_ARG);

    // Raw C vise_native_ctx_v1 invoke_native.
    {
        vise_native_ctx_v1 raw{};
        raw.size = sizeof(vise_native_ctx_v1);
        raw.arg_count = 2u;
        raw.args[0] = static_cast<uint64_t>(static_cast<uint32_t>(-17));
        raw.args[1] = static_cast<uint64_t>(static_cast<uint32_t>(42));
        CHECK(host->invoke_native(host->ctx, native_hash_add_i32, &raw) == VISE_OK);
        CHECK(raw.return_count == 1u);
        CHECK(static_cast<int32_t>(static_cast<uint32_t>(raw.returns[0])) == 25);
    }

    // Raw C vise_native_ctx_v1 invoke_interface.
    {
        vise_native_ctx_v1 raw{};
        raw.size = sizeof(vise_native_ctx_v1);
        raw.arg_count = 3u;
        raw.args[0] = 0x0000000000000003ULL;
        raw.args[1] = 0x0000000000000004ULL;
        raw.args[2] = 0u;
        CHECK(host->invoke_interface(host->ctx, native_iface_type_id, native_iface_method_slot,
                                     &raw) == VISE_OK);
        CHECK(raw.return_count == 2u);
        const float rx = std::bit_cast<float>(static_cast<uint32_t>(raw.returns[0] & 0xFFFFFFFFu));
        const float ry = std::bit_cast<float>(static_cast<uint32_t>(raw.returns[0] >> 32u));
        const float rz = std::bit_cast<float>(static_cast<uint32_t>(raw.returns[1] & 0xFFFFFFFFu));
        CHECK(std::bit_cast<uint32_t>(rx) == std::bit_cast<uint32_t>(12.5f));
        CHECK(std::bit_cast<uint32_t>(ry) == std::bit_cast<uint32_t>(24.25f));
        CHECK(std::bit_cast<uint32_t>(rz) == std::bit_cast<uint32_t>(7.0f));
    }

    // C++ vise::NativeCall: push_handle / return_handle 16-byte round-trip.
    {
        vise::NativeCall call{};
        const vise::NativeHandle expected{0xFEDCBA9876543210ULL, 0x0123456789ABCDEFULL};
        CHECK(expected.valid());
        CHECK(call.push_handle(expected));
        CHECK(call.ctx.arg_count == 2u);
        CHECK(api.invoke_native(native_hash_echo_handle, call) == VISE_OK);
        CHECK(call.ctx.return_count == 2u);
        const auto got = call.return_handle();
        CHECK(got.valid() && got.lo == expected.lo && got.hi == expected.hi);

        call.reset();
        const vise::NativeHandle zero{};
        CHECK(!zero.valid());
        CHECK(call.push_handle(zero));
        CHECK(api.invoke_native(native_hash_echo_handle, call) == VISE_OK);
        const auto got_zero = call.return_handle();
        CHECK(!got_zero.valid() && got_zero.lo == 0u && got_zero.hi == 0u);
    }

    // C++ vise::NativeCall: push_vec3 / return_vec3 exact float bit round-trip.
    {
        vise::NativeCall call{};
        const vise::Vec3 expected{-0.0f, 123.75f, -456.125f};
        CHECK(call.push_vec3(expected));
        CHECK(call.ctx.arg_count == 2u);
        CHECK(api.invoke_native(native_hash_echo_vec3, call) == VISE_OK);
        CHECK(call.ctx.return_count == 2u);
        const auto got = call.return_vec3();
        CHECK(std::bit_cast<uint32_t>(got.x) == std::bit_cast<uint32_t>(expected.x));
        CHECK(std::bit_cast<uint32_t>(got.y) == std::bit_cast<uint32_t>(expected.y));
        CHECK(std::bit_cast<uint32_t>(got.z) == std::bit_cast<uint32_t>(expected.z));
    }

    // C++ vise::NativeCall: push_f32 / return_f32 including -0.0f.
    {
        for (const float value : {-0.0f, 0.0f, 3.5f, -42.25f}) {
            vise::NativeCall call{};
            CHECK(call.push_f32(value));
            CHECK(api.invoke_native(native_hash_echo_f32, call) == VISE_OK);
            CHECK(call.ctx.return_count == 1u);
            CHECK(std::bit_cast<uint32_t>(call.return_f32()) == std::bit_cast<uint32_t>(value));
        }
    }

    // C++ vise::NativeCall: push_bool / return_bool.
    {
        for (const bool value : {true, false}) {
            vise::NativeCall call{};
            CHECK(call.push_bool(value));
            CHECK(api.invoke_native(native_hash_echo_bool, call) == VISE_OK);
            CHECK(call.ctx.return_count == 1u);
            CHECK(call.return_bool() == value);
        }
    }

    // C++ vise::NativeCall: invoke_interface with handle + bool -> Vec3 (including -0.0f).
    {
        vise::NativeCall call{};
        CHECK(call.push_handle({0x1000000000000005ULL, 0x2000000000000009ULL}));
        CHECK(call.push_bool(true));
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, call) ==
              VISE_OK);
        CHECK(call.ctx.return_count == 2u);
        const auto coords = call.return_vec3();
        CHECK(std::bit_cast<uint32_t>(coords.x) == std::bit_cast<uint32_t>(-0.0f));
        CHECK(std::bit_cast<uint32_t>(coords.y) == std::bit_cast<uint32_t>(-24.25f));
        CHECK(std::bit_cast<uint32_t>(coords.z) == std::bit_cast<uint32_t>(14.0f));

        // Same interface method dispatched via its alias hash.
        uint64_t alias_hash = 0u;
        CHECK(api.resolve_native_name("Entity::GetCoords", &alias_hash) == VISE_OK &&
              alias_hash == native_hash_iface_alias);
        call.reset();
        CHECK(call.push_handle({0x01ULL, 0x02ULL}));
        CHECK(call.push_bool(false));
        CHECK(api.invoke_native(alias_hash, call) == VISE_OK);
        const auto alias_coords = call.return_vec3();
        CHECK(std::bit_cast<uint32_t>(alias_coords.x) == std::bit_cast<uint32_t>(12.5f));
        CHECK(std::bit_cast<uint32_t>(alias_coords.y) == std::bit_cast<uint32_t>(24.25f));
        CHECK(std::bit_cast<uint32_t>(alias_coords.z) == std::bit_cast<uint32_t>(3.0f));
    }

    // Validation errors -> VISE_ERR_INVALID_ARG.
    {
        CHECK(api.invoke_native(native_hash_add_i32, nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, nullptr) ==
              VISE_ERR_INVALID_ARG);

        vise_native_ctx_v1 small_ctx{};
        small_ctx.size = static_cast<uint32_t>(sizeof(vise_native_ctx_v1) - 1u);
        CHECK(api.invoke_native(native_hash_add_i32, &small_ctx) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, &small_ctx) ==
              VISE_ERR_INVALID_ARG);

        vise_native_ctx_v1 zero_size_ctx{};
        zero_size_ctx.size = 0u;
        CHECK(api.invoke_native(native_hash_add_i32, &zero_size_ctx) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot,
                                   &zero_size_ctx) == VISE_ERR_INVALID_ARG);

        vise_native_ctx_v1 too_many_args{};
        too_many_args.size = sizeof(vise_native_ctx_v1);
        too_many_args.arg_count = VISE_NATIVE_MAX_ARGS + 1u;
        CHECK(api.invoke_native(native_hash_add_i32, &too_many_args) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot,
                                   &too_many_args) == VISE_ERR_INVALID_ARG);

        vise_native_ctx_v1 bad_flags{};
        bad_flags.size = sizeof(vise_native_ctx_v1);
        bad_flags.flags = 1u;
        CHECK(api.invoke_native(native_hash_add_i32, &bad_flags) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, &bad_flags) ==
              VISE_ERR_INVALID_ARG);

        vise::NativeCall valid_call{};
        CHECK(api.invoke_native(0u, valid_call) == VISE_ERR_INVALID_ARG);
        CHECK(api.invoke_interface(0u, 0u, valid_call) == VISE_ERR_INVALID_ARG);
    }

    // Unknown hash / unknown interface key -> VISE_ERR_NOT_FOUND.
    {
        vise::NativeCall valid_call{};
        CHECK(api.invoke_native(0xDEADBEEFCAFEBABEULL, valid_call) == VISE_ERR_NOT_FOUND);
        CHECK(api.invoke_interface(0x99999999u, 0u, valid_call) == VISE_ERR_NOT_FOUND);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot + 1u,
                                   valid_call) == VISE_ERR_NOT_FOUND);
    }

    return true;
}

void VISE_CALL tick_native_abi(void* user, double)
{
    auto& trace = *static_cast<NativeAbiTrace*>(user);
    trace.tick_ran = true;
    trace.tick_ok = run_native_tick_checks(trace.host);
}

struct UnavailableTickTrace {
    const vise_host_api_v1* host = nullptr;
    bool ran = false;
    vise_status_t cap_status = VISE_ERR_INTERNAL;
    int32_t cap_present = -1;
    vise_status_t resolve_status = VISE_ERR_INTERNAL;
    vise_status_t invoke_native_status = VISE_ERR_INTERNAL;
    vise_status_t invoke_interface_status = VISE_ERR_INTERNAL;
};

void VISE_CALL tick_native_unavailable(void* user, double)
{
    auto& trace = *static_cast<UnavailableTickTrace*>(user);
    trace.ran = true;
    const vise::Host api(trace.host);
    trace.cap_status = api.query_capability("natives", &trace.cap_present);
    uint64_t hash = 0x1234u;
    trace.resolve_status = api.resolve_native_name("TEST::ADD_I32", &hash);
    vise::NativeCall call{};
    trace.invoke_native_status = api.invoke_native(native_hash_add_i32, call);
    trace.invoke_interface_status =
        api.invoke_interface(native_iface_type_id, native_iface_method_slot, call);
}

bool natives_abi()
{
    // 1. Without set_native_registry(...): capability is 0 and all ABI 1.1 calls return UNAVAILABLE.
    {
        Core core;
        CHECK(!core.natives_enabled());

        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);

        int32_t present = 1;
        CHECK(api.query_capability("natives", &present) == VISE_OK && present == 0);
        CHECK(!api.has_natives());

        uint64_t hash = 0x99u;
        CHECK(api.resolve_native_name("TEST::ADD_I32", &hash) == VISE_ERR_UNAVAILABLE);
        CHECK(hash == 0u);

        vise::NativeCall call{};
        CHECK(api.invoke_native(native_hash_add_i32, call) == VISE_ERR_UNAVAILABLE);
        CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, call) ==
              VISE_ERR_UNAVAILABLE);

        UnavailableTickTrace tick_trace{first_api};
        vise_handle_t handle{};
        CHECK(api.register_tick(tick_native_unavailable, &tick_trace, &handle) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(tick_trace.ran);
        CHECK(tick_trace.cap_status == VISE_OK && tick_trace.cap_present == 0);
        CHECK(tick_trace.resolve_status == VISE_ERR_UNAVAILABLE);
        CHECK(tick_trace.invoke_native_status == VISE_ERR_UNAVAILABLE);
        CHECK(tick_trace.invoke_interface_status == VISE_ERR_UNAVAILABLE);
    }

    // Prepare a populated NativeRegistry for full ABI 1.1 testing.
    vise::core::NativeRegistry registry;
    CHECK(registry.register_native(native_hash_add_i32, handler_add_i32, nullptr,
                                   "TEST::ADD_I32") == VISE_OK);
    CHECK(registry.register_native(native_hash_echo_handle, handler_echo_handle, nullptr,
                                   "TEST::ECHO_HANDLE") == VISE_OK);
    CHECK(registry.register_native(native_hash_echo_vec3, handler_echo_vec3, nullptr,
                                   "TEST::ECHO_VEC3") == VISE_OK);
    CHECK(registry.register_native(native_hash_echo_f32, handler_echo_f32, nullptr,
                                   "TEST::ECHO_F32") == VISE_OK);
    CHECK(registry.register_native(native_hash_echo_bool, handler_echo_bool, nullptr,
                                   "TEST::ECHO_BOOL") == VISE_OK);
    CHECK(registry.register_interface_method({native_iface_type_id, native_iface_method_slot},
                                             handler_iface_coords, nullptr, native_hash_iface_alias,
                                             "Entity::GetCoords") == VISE_OK);

    // 2. With set_native_registry(&registry): init, UI thread rejection, script tick, and shutdown.
    {
        Core core(nullptr, nullptr, true);
        core.set_native_registry(&registry);
        CHECK(core.natives_enabled());

        NativeAbiTrace trace{};
        native_abi_trace = &trace;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_native_abi, shutdown_native_abi) == VISE_OK);

        // Verify init-time behavior.
        CHECK(trace.init_ran);
        CHECK(trace.init_cap_status == VISE_OK && trace.init_cap_present == 1);
        CHECK(trace.init_resolve_ok == VISE_OK &&
              trace.init_resolved_hash == native_hash_echo_handle);
        CHECK(trace.init_resolve_unknown == VISE_ERR_NOT_FOUND && trace.init_unknown_hash == 0u);
        CHECK(trace.init_resolve_empty == VISE_ERR_INVALID_ARG);
        CHECK(trace.init_resolve_null_empty == VISE_ERR_INVALID_ARG);
        CHECK(trace.init_resolve_null_nonempty == VISE_ERR_INVALID_ARG);
        CHECK(trace.init_resolve_null_out == VISE_ERR_INVALID_ARG);
        CHECK(trace.init_invoke_native == VISE_ERR_UNAVAILABLE);
        CHECK(trace.init_invoke_interface == VISE_ERR_UNAVAILABLE);

        // Outside script tick (between init and dispatch): invoke_* unavailable, resolve_native_name works.
        const vise::Host api(trace.host);
        {
            vise::NativeCall call{};
            CHECK(api.invoke_native(native_hash_add_i32, call) == VISE_ERR_UNAVAILABLE);
            CHECK(api.invoke_interface(native_iface_type_id, native_iface_method_slot, call) ==
                  VISE_ERR_UNAVAILABLE);
            uint64_t hash = 0u;
            CHECK(api.resolve_native_name("TEST::ADD_I32", &hash) == VISE_OK &&
                  hash == native_hash_add_i32);
        }

        // During dispatch_ui (overlay thread): invoke_* MUST return VISE_ERR_UNAVAILABLE.
        vise_handle_t ui_handle{};
        CHECK(api.register_ui("Natives", ui_native_abi, &trace, &ui_handle) == VISE_OK);
        CHECK(core.dispatch_ui() == VISE_OK);
        CHECK(trace.ui_ran);
        CHECK(trace.ui_invoke_native == VISE_ERR_UNAVAILABLE);
        CHECK(trace.ui_invoke_interface == VISE_ERR_UNAVAILABLE);
        CHECK(trace.ui_resolve_ok == VISE_OK);

        // During Core::dispatch (script tick): full C + C++ marshaling, validation, and NOT_FOUND checks.
        vise_handle_t tick_handle{};
        CHECK(api.register_tick(tick_native_abi, &trace, &tick_handle) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(trace.tick_ran && trace.tick_ok);

        // During shutdown (while registry is still attached): capability is 0 and ABI 1.1 calls return UNAVAILABLE.
        plugin.stop();
        CHECK(trace.shutdown_ran);
        CHECK(trace.shutdown_cap_status == VISE_OK && trace.shutdown_cap_present == 0);
        CHECK(trace.shutdown_resolve == VISE_ERR_UNAVAILABLE);
        CHECK(trace.shutdown_invoke_native == VISE_ERR_UNAVAILABLE);
        CHECK(trace.shutdown_invoke_interface == VISE_ERR_UNAVAILABLE);
        native_abi_trace = nullptr;
    }

    // 3. Clearing registry with set_native_registry(nullptr) before shutdown disables "natives" immediately.
    {
        Core core;
        core.set_native_registry(&registry);
        CHECK(core.natives_enabled());

        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);

        int32_t present = 0;
        CHECK(api.query_capability("natives", &present) == VISE_OK && present == 1);
        uint64_t hash = 0u;
        CHECK(api.resolve_native_name("TEST::ADD_I32", &hash) == VISE_OK &&
              hash == native_hash_add_i32);

        core.set_native_registry(nullptr);
        CHECK(!core.natives_enabled());

        present = 1;
        CHECK(api.query_capability("natives", &present) == VISE_OK && present == 0);
        CHECK(!api.has_natives());
        CHECK(api.resolve_native_name("TEST::ADD_I32", &hash) == VISE_ERR_UNAVAILABLE);
        CHECK(hash == 0u);

        UnavailableTickTrace tick_trace{first_api};
        vise_handle_t handle{};
        CHECK(api.register_tick(tick_native_unavailable, &tick_trace, &handle) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(tick_trace.ran);
        CHECK(tick_trace.cap_status == VISE_OK && tick_trace.cap_present == 0);
        CHECK(tick_trace.resolve_status == VISE_ERR_UNAVAILABLE);
        CHECK(tick_trace.invoke_native_status == VISE_ERR_UNAVAILABLE);
        CHECK(tick_trace.invoke_interface_status == VISE_ERR_UNAVAILABLE);

        plugin.stop();
    }

    return true;
}

bool abi_12_accessors()
{
    Core core;
    CHECK(!core.menu_open());
    CHECK(!core.has_target_image());

    Core::Plugin plugin(core);
    CHECK(plugin.start(init_first) == VISE_OK);
    const vise::Host api(first_api);

    // 1. is_menu_open reflects Core::set_menu_open and validates null output.
    int32_t open = -1;
    CHECK(api.is_menu_open(nullptr) == VISE_ERR_INVALID_ARG);
    CHECK(api.is_menu_open(&open) == VISE_OK && open == 0);
    CHECK(!api.is_menu_open());

    core.set_menu_open(true);
    CHECK(core.menu_open());
    CHECK(api.is_menu_open(&open) == VISE_OK && open == 1);
    CHECK(api.is_menu_open());

    core.set_menu_open(false);
    CHECK(api.is_menu_open(&open) == VISE_OK && open == 0);
    CHECK(!api.is_menu_open());

    // 2. target_image is unavailable until set_target_image is called.
    int32_t cap_present = -1;
    CHECK(api.query_capability("target_image", &cap_present) == VISE_OK && cap_present == 0);
    vise_target_image_info_v1 info{};
    info.size = sizeof(info);
    CHECK(api.target_image(&info) == VISE_ERR_UNAVAILABLE);
    CHECK(api.target_image(nullptr) == VISE_ERR_INVALID_ARG);

    // Undersized struct must be rejected with INVALID_ARG.
    vise_target_image_info_v1 bad_info{};
    bad_info.size = sizeof(bad_info) - 1u;
    CHECK(first_api->target_image(first_api->ctx, &bad_info) == VISE_ERR_INVALID_ARG);

    // 3. Populate target image and verify every field + capability.
    core.set_target_image(0x00007FF712340000ULL, 184995840ULL, 0x6AF783D4u, "1.0.2.1");
    CHECK(core.has_target_image());
    CHECK(api.query_capability("target_image", &cap_present) == VISE_OK && cap_present == 1);

    info = {};
    CHECK(api.target_image(&info) == VISE_OK);
    CHECK(info.size == sizeof(vise_target_image_info_v1));
    CHECK(info.base_address == 0x00007FF712340000ULL);
    CHECK(info.image_size == 184995840ULL);
    CHECK(info.coff_timestamp == 0x6AF783D4u);
    CHECK(vise::view(info.build) == "1.0.2.1");

    // 4. Clearing target image returns UNAVAILABLE again.
    core.clear_target_image();
    CHECK(!core.has_target_image());
    CHECK(api.query_capability("target_image", &cap_present) == VISE_OK && cap_present == 0);
    CHECK(api.target_image(&info) == VISE_ERR_UNAVAILABLE);

    // 5. Stopped plugin gets UNAVAILABLE.
    plugin.stop();
    CHECK(api.is_menu_open(&open) == VISE_ERR_UNAVAILABLE);
    CHECK(api.target_image(&info) == VISE_ERR_UNAVAILABLE);

    return true;
}

bool abi_13_events()
{
    struct EventRecord {
        std::string name;
        std::string payload;
    };
    struct Collector {
        std::vector<EventRecord> records;
    };

    const auto collect_cb = [](void* user, vise_str_view_t name,
                               vise_str_view_t payload) noexcept {
        auto& col = *static_cast<Collector*>(user);
        col.records.push_back({std::string(vise::view(name)), std::string(vise::view(payload))});
    };

    // 1. Capability, validation, handle isolation, exact + wildcard, EXCLUDE_SELF, DEFERRED.
    {
        Core core;
        Core::Plugin first(core);
        Core::Plugin second(core);
        CHECK(first.start(init_first) == VISE_OK);
        CHECK(second.start(init_second) == VISE_OK);

        const vise::Host api1(first_api);
        const vise::Host api2(second_api);
        CHECK(api1.has_events());
        CHECK(api2.has_events());
        CHECK(core.event_subscription_count() == 0u);

        Collector c1_exact{};
        Collector c1_wild{};
        Collector c2_exact{};

        // Invalid subscribe arguments.
        vise_handle_t bad{};
        CHECK(api1.subscribe_event("ok", collect_cb, &c1_exact, nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(api1.subscribe_event("ok", nullptr, &c1_exact, &bad) == VISE_ERR_INVALID_ARG);
        CHECK(api1.subscribe_event("", collect_cb, &c1_exact, &bad) == VISE_ERR_INVALID_ARG);
        const std::string long_name(VISE_EVENT_MAX_NAME_BYTES + 1u, 'a');
        CHECK(api1.subscribe_event(long_name, collect_cb, &c1_exact, &bad) == VISE_ERR_INVALID_ARG);
        const std::string nul_name("a\0b", 3u);
        CHECK(api1.subscribe_event(nul_name, collect_cb, &c1_exact, &bad) == VISE_ERR_INVALID_ARG);

        // Invalid emit arguments ("*" rejected on emit, unknown flag, oversized/NUL payload).
        CHECK(api1.emit_event("*", "{}") == VISE_ERR_INVALID_ARG);
        CHECK(api1.emit_event("", "{}") == VISE_ERR_INVALID_ARG);
        CHECK(api1.emit_event("ok", "{}", 1u << 7u) == VISE_ERR_INVALID_ARG);
        const std::string long_payload(VISE_EVENT_MAX_PAYLOAD_BYTES + 1u, 'x');
        CHECK(api1.emit_event("ok", long_payload) == VISE_ERR_INVALID_ARG);
        const std::string nul_payload("{\"a\":\"\0\"}", 9u);
        CHECK(api1.emit_event("ok", nul_payload) == VISE_ERR_INVALID_ARG);

        // Register subscriptions and verify duplicate detection + cross-kind handle rejection.
        vise_handle_t h1_exact{};
        vise_handle_t h1_wild{};
        vise_handle_t h2_exact{};
        CHECK(api1.subscribe_event("mod:ping", collect_cb, &c1_exact, &h1_exact) == VISE_OK);
        CHECK(vise_handle_valid(h1_exact));
        CHECK(api1.subscribe_event("mod:ping", collect_cb, &c1_exact, &bad) ==
              VISE_ERR_ALREADY_REGISTERED);
        CHECK(api1.subscribe_event("*", collect_cb, &c1_wild, &h1_wild) == VISE_OK);
        CHECK(api2.subscribe_event("mod:ping", collect_cb, &c2_exact, &h2_exact) == VISE_OK);
        CHECK(core.event_subscription_count() == 3u);

        // Wrong owner cannot unsubscribe; tick handle cannot be unsubscribed as event.
        CHECK(api2.unsubscribe_event(h1_exact) == VISE_ERR_NOT_FOUND);
        vise_handle_t tick_h{};
        int tick_count = 0;
        CHECK(api1.register_tick(count_tick, &tick_count, &tick_h) == VISE_OK);
        CHECK(api1.unsubscribe_event(tick_h) == VISE_ERR_NOT_FOUND);
        CHECK(api1.unregister_tick(h1_exact) == VISE_ERR_NOT_FOUND);
        CHECK(api1.unregister_tick(tick_h) == VISE_OK);

        // Synchronous emit inside tick vs DEFERRED vs EXCLUDE_SELF.
        struct TickEmitter {
            vise::Host api;
            Collector* c1_exact = nullptr;
            Collector* c1_wild = nullptr;
            Collector* c2_exact = nullptr;
            bool ok = false;
        } emitter{api1, &c1_exact, &c1_wild, &c2_exact, false};

        const auto emit_tick = [](void* user, double) noexcept {
            auto& e = *static_cast<TickEmitter*>(user);
            // Sync default: all 3 listeners receive immediately inline.
            if (e.api.emit_event("mod:ping", "{\"n\":1}") != VISE_OK)
                return;
            if (e.c1_exact->records.size() != 1u || e.c1_wild->records.size() != 1u ||
                e.c2_exact->records.size() != 1u) {
                return;
            }
            // Sync EXCLUDE_SELF: only plugin 2 receives.
            if (e.api.emit_event("mod:ping", "{\"n\":2}", VISE_EVENT_EMIT_EXCLUDE_SELF) != VISE_OK)
                return;
            if (e.c1_exact->records.size() != 1u || e.c1_wild->records.size() != 1u ||
                e.c2_exact->records.size() != 2u) {
                return;
            }
            // DEFERRED: must NOT fire inline yet, only during end-of-tick drain.
            if (e.api.emit_event("mod:ping", "", VISE_EVENT_EMIT_DEFERRED) != VISE_OK)
                return;
            if (e.c1_exact->records.size() != 1u || e.c2_exact->records.size() != 2u)
                return;
            e.ok = true;
        };

        CHECK(api1.register_tick(emit_tick, &emitter, &tick_h) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(emitter.ok);
        CHECK(api1.unregister_tick(tick_h) == VISE_OK);

        // After dispatch, the deferred event has drained to all 3 listeners with empty payload.
        CHECK(c1_exact.records.size() == 2u && c1_exact.records[1].payload.empty());
        CHECK(c1_wild.records.size() == 2u && c1_wild.records[1].payload.empty());
        CHECK(c2_exact.records.size() == 3u && c2_exact.records[2].payload.empty());

        // Cross-thread emission from worker thread + direct Core::emit_event.
        std::thread worker([&]() {
            (void)api1.emit_event("mod:ping", "{\"from\":\"worker\"}");
            (void)core.emit_event("mod:host_only", "{\"v\":42}");
        });
        worker.join();
        // Nothing delivered until dispatch runs on the script thread.
        CHECK(c1_exact.records.size() == 2u);
        CHECK(c1_wild.records.size() == 2u);

        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(c1_exact.records.size() == 3u &&
              c1_exact.records[2].payload == "{\"from\":\"worker\"}");
        CHECK(c2_exact.records.size() == 4u &&
              c2_exact.records[3].payload == "{\"from\":\"worker\"}");
        CHECK(c1_wild.records.size() == 4u &&
              c1_wild.records[3].name == "mod:host_only" &&
              c1_wild.records[3].payload == "{\"v\":42}");

        // Unsubscribe returns OK once, then NOT_FOUND on stale handle.
        CHECK(api1.unsubscribe_event(h1_exact) == VISE_OK);
        CHECK(api1.unsubscribe_event(h1_exact) == VISE_ERR_NOT_FOUND);
        CHECK(core.event_subscription_count() == 2u);

        // Stopping plugins clears remaining subscriptions and blocks further subscribes/emits.
        first.stop();
        second.stop();
        CHECK(core.event_subscription_count() == 0u);
        CHECK(api1.subscribe_event("after", collect_cb, &c1_exact, &bad) == VISE_ERR_UNAVAILABLE);
        CHECK(api1.emit_event("after", "{}") == VISE_ERR_UNAVAILABLE);
    }

    // 2. Recursion depth cap (max_event_emit_depth).
    {
        Core core;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);

        struct RecState {
            vise::Host api;
            std::size_t hits = 0u;
            vise_status_t terminal_status = VISE_OK;
        } rec{api, 0u, VISE_OK};

        const auto rec_cb = [](void* user, vise_str_view_t, vise_str_view_t) noexcept {
            auto& r = *static_cast<RecState*>(user);
            ++r.hits;
            const auto st = r.api.emit_event("loop", "{}");
            if (st != VISE_OK)
                r.terminal_status = st;
        };

        vise_handle_t h{};
        CHECK(api.subscribe_event("loop", rec_cb, &rec, &h) == VISE_OK);
        CHECK(core.emit_event("loop", "{}") == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(rec.hits == Core::max_event_emit_depth);
        CHECK(rec.terminal_status == VISE_ERR_UNAVAILABLE);
        plugin.stop();
    }

    // 3. Deferred self-stop during nested synchronous event delivery (A -> B -> A).
    {
        Core core;
        Core::Plugin plugin_a(core);
        Core::Plugin plugin_b(core);
        CHECK(plugin_a.start(init_first) == VISE_OK);
        CHECK(plugin_b.start(init_second) == VISE_OK);

        const vise::Host api_a(first_api);
        const vise::Host api_b(second_api);

        struct NestedStop {
            Core::Plugin* a = nullptr;
            Core::Plugin* b = nullptr;
            vise::Host api_a;
            vise::Host api_b;
            bool b_handled = false;
            bool a_handled = false;
            bool a_tick_finished = false;
        } ns{&plugin_a, &plugin_b, api_a, api_b, false, false, false};

        const auto on_a_reply = [](void* user, vise_str_view_t, vise_str_view_t) noexcept {
            auto& s = *static_cast<NestedStop*>(user);
            s.a_handled = true;
            // A is still inside its outer tick() frame: stop() must defer until tick returns.
            s.a->stop();
        };
        const auto on_b_req = [](void* user, vise_str_view_t, vise_str_view_t) noexcept {
            auto& s = *static_cast<NestedStop*>(user);
            s.b_handled = true;
            (void)s.api_b.emit_event("nested:reply", "{\"ok\":true}");
            s.b->stop();
        };
        const auto a_tick = [](void* user, double) noexcept {
            auto& s = *static_cast<NestedStop*>(user);
            (void)s.api_a.emit_event("nested:req", "{}");
            // Plugin B stopped when on_b_req returned; Plugin A is still finishing its tick.
            s.a_tick_finished = (s.b->info() == nullptr);
        };

        vise_handle_t ha{};
        vise_handle_t hb{};
        vise_handle_t ht{};
        CHECK(api_a.subscribe_event("nested:reply", on_a_reply, &ns, &ha) == VISE_OK);
        CHECK(api_b.subscribe_event("nested:req", on_b_req, &ns, &hb) == VISE_OK);
        CHECK(api_a.register_tick(a_tick, &ns, &ht) == VISE_OK);

        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(ns.b_handled && ns.a_handled && ns.a_tick_finished);
        CHECK(plugin_a.info() == nullptr);
        CHECK(plugin_b.info() == nullptr);
        CHECK(core.event_subscription_count() == 0u);
    }

    return true;
}

struct SlotReuse {
    vise::Host api;
    vise_handle_t self{};
    vise_handle_t b{};
    int b_runs = 0;
    vise_status_t unregistered = VISE_ERR_INTERNAL;
    vise_status_t registered = VISE_ERR_INTERNAL;
};

void VISE_CALL slot_reuse_b(void* user)
{
    auto& s = *static_cast<SlotReuse*>(user);
    ++s.b_runs;
    while (s.api.script_wait(1000.0) == VISE_OK) {
    }
}

void VISE_CALL slot_reuse_a(void* user)
{
    auto& s = *static_cast<SlotReuse*>(user);
    s.unregistered = s.api.unregister_script(s.self);
    s.registered = s.api.register_script(slot_reuse_b, &s, &s.b);
}

bool abi_14_sdk()
{
    // 0. A script that unregisters itself and registers another script into its
    //    freed slot must not mark that script finished when it returns.
    {
        Core core;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        SlotReuse reuse{vise::Host(first_api)};
        CHECK(reuse.api.register_script(slot_reuse_a, &reuse, &reuse.self) == VISE_OK);
        CHECK(core.dispatch(0.0) == VISE_OK);
        CHECK(reuse.unregistered == VISE_OK && reuse.registered == VISE_OK);
        CHECK(reuse.b.id == reuse.self.id && reuse.b.generation != reuse.self.generation);
        CHECK(core.dispatch(0.0) == VISE_OK);
        CHECK(reuse.b_runs == 1 && core.script_count() == 1u);
        CHECK(reuse.api.unregister_script(reuse.b) == VISE_OK);
        plugin.stop();
    }

    // 1. Script fibers: spawn, script_wait(0), script_wait(100), invoke_native inside fiber,
    //    slot reclamation on exit, unregister_script, and shutdown cleanup.
    {
        vise::core::NativeRegistry registry;
        int native_hits = 0;
        const auto fake_native = [](void* user, vise::core::NativeCallContext& ctx) noexcept {
            ++*static_cast<int*>(user);
            ctx.return_count = 1u;
            ctx.returns[0] = 777u;
            return VISE_OK;
        };
        CHECK(registry.register_native(0xCAFEBABE12345678ULL, fake_native, &native_hits,
                                       "TEST::FIBER_PING") == VISE_OK);

        Core core;
        core.set_native_registry(&registry);
        Core::Plugin plugin(core);
        Core::Plugin peer(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        CHECK(peer.start(init_second) == VISE_OK);

        const vise::Host api(first_api);
        const vise::Host peer_api(second_api);
        CHECK(api.has_fibers());
        CHECK(api.has_keyboard());
        CHECK(!api.has_overlay_draw()); // overlay disabled on this Core

        // script_wait outside a fiber returns UNAVAILABLE.
        CHECK(api.script_wait(0.0) == VISE_ERR_UNAVAILABLE);

        // Invalid register_script arguments.
        vise_handle_t bad{};
        CHECK(api.register_script(nullptr, nullptr, &bad) == VISE_ERR_INVALID_ARG);
        CHECK(api.register_script([](void*) {}, nullptr, nullptr) == VISE_ERR_INVALID_ARG);

        struct FiberTrace {
            vise::Host api;
            int step = 0;
            uint64_t native_ret = 0u;
            vise_status_t bad_wait_status = VISE_OK;
        } trace{api, 0, 0u, VISE_OK};

        const auto fiber_fn = [](void* user) noexcept {
            auto& t = *static_cast<FiberTrace*>(user);
            t.step = 1;
            t.bad_wait_status = t.api.script_wait(-1.0);
            vise::NativeCall call;
            if (t.api.invoke_native(0xCAFEBABE12345678ULL, call) == VISE_OK)
                t.native_ret = call.return_u64();
            if (t.api.script_wait(0.0) != VISE_OK)
                return;
            t.step = 2;
            if (t.api.script_wait(100.0) != VISE_OK)
                return;
            t.step = 3;
        };

        vise_handle_t fh{};
        CHECK(api.register_script(fiber_fn, &trace, &fh) == VISE_OK);
        CHECK(vise_handle_valid(fh));
        CHECK(core.script_count() == 1u);
        // Duplicate (owner, fn, user) rejected; foreign owner cannot unregister.
        CHECK(api.register_script(fiber_fn, &trace, &bad) == VISE_ERR_ALREADY_REGISTERED);
        CHECK(peer_api.unregister_script(fh) == VISE_ERR_NOT_FOUND);

        // Tick 1: enters fiber, calls native, yields 0ms.
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(trace.step == 1 && trace.native_ret == 777u && native_hits == 1);
        CHECK(trace.bad_wait_status == VISE_ERR_INVALID_ARG);
        CHECK(core.script_count() == 1u);

        // Tick 2: resumes to step 2, yields 100ms.
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(trace.step == 2 && core.script_count() == 1u);

        // Tick 3 (50ms): still waiting.
        CHECK(core.dispatch(0.050) == VISE_OK);
        CHECK(trace.step == 2 && core.script_count() == 1u);

        // Tick 4 (60ms -> total 110ms >= 100ms): completes to step 3 and reclaims slot.
        CHECK(core.dispatch(0.060) == VISE_OK);
        CHECK(trace.step == 3 && core.script_count() == 0u);
        CHECK(api.unregister_script(fh) == VISE_ERR_NOT_FOUND);

        // Persistent fiber cancelled on plugin stop().
        struct LoopState {
            vise::Host api;
            int ticks = 0;
        } loop{api, 0};
        const auto loop_fn = [](void* user) noexcept {
            auto& l = *static_cast<LoopState*>(user);
            while (true) {
                ++l.ticks;
                if (l.api.script_wait(0.0) != VISE_OK)
                    break;
            }
        };
        vise_handle_t loop_h{};
        CHECK(api.register_script(loop_fn, &loop, &loop_h) == VISE_OK);
        CHECK(core.dispatch(0.016) == VISE_OK && loop.ticks == 1);
        CHECK(core.dispatch(0.016) == VISE_OK && loop.ticks == 2);
        plugin.stop();
        CHECK(core.script_count() == 0u);
        CHECK(core.dispatch(0.016) == VISE_OK && loop.ticks == 2);
        peer.stop();
    }

    // 2. Public 2D HUD draw API (register_hud / unregister_hud / dispatch_hud).
    {
        // Overlay disabled -> NOT_SUPPORTED.
        Core no_overlay;
        Core::Plugin p_no(no_overlay);
        CHECK(p_no.start(init_first) == VISE_OK);
        const vise::Host api_no(first_api);
        vise_handle_t h{};
        CHECK(!api_no.has_overlay_draw());
        CHECK(api_no.register_hud([](void*, const vise_draw_api_v1*) {}, nullptr, &h) ==
              VISE_ERR_NOT_SUPPORTED);
        vise_draw_api_v1 dummy_draw{};
        dummy_draw.size = sizeof(dummy_draw);
        CHECK(no_overlay.dispatch_hud(&dummy_draw) == VISE_ERR_NOT_SUPPORTED);
        p_no.stop();

        // Overlay enabled -> full 2D HUD draw flow.
        Core overlay_core(nullptr, nullptr, /*enable_overlay=*/true);
        Core::Plugin p1(overlay_core);
        Core::Plugin p2(overlay_core);
        CHECK(p1.start(init_first) == VISE_OK);
        CHECK(p2.start(init_second) == VISE_OK);
        const vise::Host api1(first_api);
        const vise::Host api2(second_api);
        CHECK(api1.has_overlay_draw());

        struct DrawSink {
            int rects = 0;
            int outlines = 0;
            int lines = 0;
            std::string last_text;
            int32_t last_align = -1;
            float last_w = 0.0f;
            float last_h = 0.0f;
        } sink{};

        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.ctx = &sink;
        draw.viewport_width = 1920.0f;
        draw.viewport_height = 1080.0f;
        draw.draw_rect = [](void* c, float, float, float, float, float, float, float, float,
                            float) noexcept { ++static_cast<DrawSink*>(c)->rects; };
        draw.draw_rect_outline = [](void* c, float, float, float, float, float, float, float, float,
                                    float, float) noexcept {
            ++static_cast<DrawSink*>(c)->outlines;
        };
        draw.draw_line = [](void* c, float, float, float, float, float, float, float, float,
                            float) noexcept { ++static_cast<DrawSink*>(c)->lines; };
        draw.draw_text = [](void* c, float, float, vise_str_view_t text, float, float, float, float,
                            float, int32_t align) noexcept {
            auto& s = *static_cast<DrawSink*>(c);
            s.last_text.assign(vise::view(text));
            s.last_align = align;
        };
        draw.measure_text = [](void*, vise_str_view_t text, float scale, float* ow,
                               float* oh) noexcept {
            if (ow)
                *ow = static_cast<float>(text.len) * 8.0f * scale;
            if (oh)
                *oh = 16.0f * scale;
        };

        const auto hud_cb = [](void*, const vise_draw_api_v1* d) noexcept {
            auto* s = static_cast<DrawSink*>(d->ctx);
            d->draw_rect(d->ctx, 10.0f, 20.0f, 200.0f, 100.0f, 0.f, 0.f, 0.f, 0.8f, 4.0f);
            d->draw_rect_outline(d->ctx, 10.0f, 20.0f, 200.0f, 100.0f, 1.f, 1.f, 1.f, 1.f, 4.0f,
                                 1.5f);
            d->draw_line(d->ctx, 10.0f, 50.0f, 210.0f, 50.0f, 1.f, 0.f, 0.f, 1.f, 1.0f);
            d->draw_text(d->ctx, d->viewport_width * 0.5f, 25.0f, vise::view("VISE HUD"), 1.25f,
                         1.f, 1.f, 1.f, 1.f, VISE_TEXT_ALIGN_CENTER);
            d->measure_text(d->ctx, vise::view("VISE HUD"), 1.0f, &s->last_w, &s->last_h);
        };

        vise_handle_t hh{};
        CHECK(api1.register_hud(hud_cb, nullptr, &hh) == VISE_OK);
        CHECK(overlay_core.hud_count() == 1u);
        CHECK(api2.unregister_hud(hh) == VISE_ERR_NOT_FOUND);
        CHECK(api1.unregister_tick(hh) == VISE_ERR_NOT_FOUND);

        // Invalid draw table rejected.
        vise_draw_api_v1 bad_draw = draw;
        bad_draw.size = sizeof(bad_draw) - 1u;
        CHECK(overlay_core.dispatch_hud(nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(overlay_core.dispatch_hud(&bad_draw) == VISE_ERR_INVALID_ARG);

        CHECK(overlay_core.dispatch_hud(&draw) == VISE_OK);
        CHECK(sink.rects == 1 && sink.outlines == 1 && sink.lines == 1);
        CHECK(sink.last_text == "VISE HUD" && sink.last_align == VISE_TEXT_ALIGN_CENTER);
        CHECK(sink.last_w == 64.0f && sink.last_h == 16.0f);

        p1.stop();
        CHECK(overlay_core.hud_count() == 0u);
        CHECK(overlay_core.dispatch_hud(&draw) == VISE_OK && sink.rects == 1);
        p2.stop();
    }

    // 3. Keyboard event callbacks (register_key / unregister_key / cross-thread dispatch_key).
    {
        Core core;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        CHECK(api.has_keyboard());

        struct KeyEvent {
            uint32_t vk = 0u;
            int32_t down = 0;
            uint32_t mods = 0u;
        };
        std::vector<KeyEvent> keys;
        const auto on_key = [](void* user, uint32_t vk, int32_t down, uint32_t mods) noexcept {
            static_cast<std::vector<KeyEvent>*>(user)->push_back({vk, down, mods});
        };

        vise_handle_t kh{};
        vise_handle_t bad_kh{};
        CHECK(api.register_key(nullptr, &keys, &bad_kh) == VISE_ERR_INVALID_ARG);
        CHECK(api.register_key(on_key, &keys, nullptr) == VISE_ERR_INVALID_ARG);
        CHECK(api.register_key(on_key, &keys, &kh) == VISE_OK);
        CHECK(core.key_count() == 1u);
        CHECK(api.register_key(on_key, &keys, &bad_kh) == VISE_ERR_ALREADY_REGISTERED);

        std::thread wnd_thread([&]() {
            (void)core.dispatch_key(0x74u, true, VISE_KEY_MOD_CTRL);
            (void)core.dispatch_key(0x74u, false, VISE_KEY_MOD_NONE);
        });
        wnd_thread.join();

        CHECK(keys.size() == 2u);
        CHECK(keys[0].vk == 0x74u && keys[0].down == 1 && keys[0].mods == VISE_KEY_MOD_CTRL);
        CHECK(keys[1].vk == 0x74u && keys[1].down == 0 && keys[1].mods == VISE_KEY_MOD_NONE);

        CHECK(api.unregister_key(kh) == VISE_OK);
        CHECK(api.unregister_key(kh) == VISE_ERR_NOT_FOUND);
        CHECK(core.key_count() == 0u);

        plugin.stop();
        CHECK(api.register_key(on_key, &keys, &kh) == VISE_ERR_UNAVAILABLE);
    }

    return true;
}

// HUD/key callbacks run on the render and window threads; a plugin stopped on
// another thread must not reach its shutdown while one of them is still running.
struct DrainState {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool release = false;
    std::atomic<bool> shutdown_ran{false};
    bool shutdown_seen_in_callback = false;
    Core::Plugin* stop_self = nullptr;
};

DrainState* g_drain = nullptr;

void VISE_CALL drain_shutdown(const vise_host_api_v1*)
{
    g_drain->shutdown_ran = true;
}

void drain_block(DrainState& s)
{
    std::unique_lock lock(s.mutex);
    s.entered = true;
    s.cv.notify_all();
    s.cv.wait(lock, [&] { return s.release; });
    s.shutdown_seen_in_callback = s.shutdown_ran.load();
}

void VISE_CALL drain_hud(void* user, const vise_draw_api_v1*)
{
    drain_block(*static_cast<DrainState*>(user));
}

void VISE_CALL drain_key(void* user, uint32_t, int32_t, uint32_t)
{
    drain_block(*static_cast<DrainState*>(user));
}

void VISE_CALL stop_self_hud(void* user, const vise_draw_api_v1*)
{
    auto& s = *static_cast<DrainState*>(user);
    s.stop_self->stop();
    s.shutdown_seen_in_callback = s.shutdown_ran.load();
}

// Blocks one callback in thread A, stops the plugin in thread B, and checks the
// shutdown waits for the callback.
bool drain_one(bool key)
{
    DrainState state;
    g_drain = &state;
    Core core(nullptr, nullptr, /*enable_overlay=*/true);
    Core::Plugin plugin(core);
    CHECK(plugin.start(init_first, drain_shutdown) == VISE_OK);
    const vise::Host api(first_api);
    vise_handle_t handle{};
    CHECK((key ? api.register_key(drain_key, &state, &handle)
               : api.register_hud(drain_hud, &state, &handle)) == VISE_OK);

    vise_draw_api_v1 draw{};
    draw.size = sizeof(draw);
    std::thread dispatcher([&] {
        if (key)
            (void)core.dispatch_key(0x41u, true);
        else
            (void)core.dispatch_hud(&draw);
    });
    {
        std::unique_lock lock(state.mutex);
        state.cv.wait(lock, [&] { return state.entered; });
    }
    std::atomic<bool> stopped{false};
    std::thread stopper([&] {
        plugin.stop();
        stopped = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const bool early_shutdown = state.shutdown_ran.load();
    const bool early_stop = stopped.load();
    {
        std::scoped_lock lock(state.mutex);
        state.release = true;
    }
    state.cv.notify_all();
    dispatcher.join();
    stopper.join();
    g_drain = nullptr;

    CHECK(!early_shutdown && !early_stop);
    CHECK(!state.shutdown_seen_in_callback);
    CHECK(state.shutdown_ran.load() && stopped.load());
    CHECK((key ? core.key_count() : core.hud_count()) == 0u);
    return true;
}

bool callback_drain()
{
    CHECK(drain_one(false));
    CHECK(drain_one(true));

    // A stop() from inside the plugin's own HUD callback finishes at once rather
    // than waiting for itself.
    DrainState state;
    g_drain = &state;
    Core core(nullptr, nullptr, /*enable_overlay=*/true);
    Core::Plugin plugin(core);
    state.stop_self = &plugin;
    CHECK(plugin.start(init_first, drain_shutdown) == VISE_OK);
    const vise::Host api(first_api);
    vise_handle_t handle{};
    CHECK(api.register_hud(stop_self_hud, &state, &handle) == VISE_OK);
    vise_draw_api_v1 draw{};
    draw.size = sizeof(draw);
    CHECK(core.dispatch_hud(&draw) == VISE_OK);
    g_drain = nullptr;
    CHECK(state.shutdown_seen_in_callback && core.hud_count() == 0u);
    CHECK(plugin.info() == nullptr);
    return true;
}

struct PauseTestContext {
    vise::Host api;
    vise_handle_t entry{};
    int select_calls = 0;
    int command_calls = 0;
    int32_t select_return = 1;
    int32_t command_return = 1;
    bool open_page_on_select = true;
    bool return_on_back_rva = false;
    uint64_t back_rva = 0x6318170u;
    uint64_t last_event_rva = 0u;
    uint32_t last_kind = 0u;
    void* last_router = nullptr;
    void* last_event = nullptr;
    bool throw_on_select = false;
    bool throw_on_command = false;
};

int32_t VISE_CALL pause_test_select(void* user, vise_handle_t entry)
{
    auto& ctx = *static_cast<PauseTestContext*>(user);
    ++ctx.select_calls;
    if (ctx.throw_on_select)
        throw 77;
    if (ctx.open_page_on_select)
        (void)ctx.api.set_pause_page_active(entry, true);
    return ctx.select_return;
}

int32_t VISE_CALL pause_test_command(void* user, vise_handle_t entry,
                                     const vise_pause_command_v1* cmd)
{
    auto& ctx = *static_cast<PauseTestContext*>(user);
    ++ctx.command_calls;
    if (cmd) {
        ctx.last_event_rva = cmd->event_rva;
        ctx.last_kind = cmd->kind;
        ctx.last_router = cmd->router;
        ctx.last_event = cmd->event;
    }
    if (ctx.throw_on_command)
        throw 88;
    if (ctx.return_on_back_rva && cmd && cmd->event_rva == ctx.back_rva) {
        (void)ctx.api.return_to_pause_entry(entry);
        return 1;
    }
    return ctx.command_return;
}

struct MockPauseBackendState {
    uint32_t next_id = 100u;
    int add_calls = 0;
    int remove_calls = 0;
    int active_calls = 0;
    int restore_focus_calls = 0;
    uint32_t active_row = 0u;
    uint32_t last_restored_row = 0u;
    uint32_t last_removed_row = 0u;
    uint32_t icon_kind = 0u;
    uint32_t icon_index = 0u;
    uint64_t icon_key = 0u;
};

vise_status_t mock_pause_add(void* user, std::string_view, uint32_t* out_id) noexcept
{
    auto& s = *static_cast<MockPauseBackendState*>(user);
    ++s.add_calls;
    *out_id = s.next_id++;
    return VISE_OK;
}

vise_status_t mock_pause_add_ex(void* user, std::string_view label,
                               uint32_t kind, uint32_t index, uint64_t key,
                               uint32_t* out_id) noexcept
{
    auto& s = *static_cast<MockPauseBackendState*>(user);
    s.icon_kind = kind;
    s.icon_index = index;
    s.icon_key = key;
    return mock_pause_add(user, label, out_id);
}

vise_status_t mock_pause_remove(void* user, uint32_t row_id) noexcept
{
    auto& s = *static_cast<MockPauseBackendState*>(user);
    ++s.remove_calls;
    s.last_removed_row = row_id;
    if (s.active_row == row_id)
        s.active_row = 0u;
    return VISE_OK;
}

vise_status_t mock_pause_set_active(void* user, uint32_t row_id, bool active,
                                    bool restore_focus) noexcept
{
    auto& s = *static_cast<MockPauseBackendState*>(user);
    ++s.active_calls;
    if (active) {
        if (s.active_row != 0u && s.active_row != row_id)
            return VISE_ERR_ALREADY_REGISTERED;
        s.active_row = row_id;
    } else if (s.active_row == row_id) {
        s.active_row = 0u;
    }
    if (restore_focus) {
        ++s.restore_focus_calls;
        s.last_restored_row = row_id;
    }
    return VISE_OK;
}

int32_t VISE_CALL drain_pause_select(void* user, vise_handle_t)
{
    drain_block(*static_cast<DrainState*>(user));
    return 1;
}

bool abi_15_pause_menu()
{
    static_assert(sizeof(vise_pause_entry_desc_v1) == 64u);
    static_assert(offsetof(vise_pause_entry_desc_v1, icon_kind) == 48u);
    static_assert(offsetof(vise_pause_entry_desc_v1, icon_index) == 52u);
    static_assert(offsetof(vise_pause_entry_desc_v1, icon_key) == 56u);
    {
        MockPauseBackendState state{};
        const Core::PauseMenuBackend backend{
            &state, mock_pause_add, mock_pause_remove, mock_pause_set_active, mock_pause_add_ex};
        Core core;
        core.set_pause_menu_backend(&backend);
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        PauseTestContext ctx{api};
        // An actual ABI 1.5 allocation, with no tail storage to read.
        struct LegacyDesc {
            uint32_t size;
            uint32_t flags;
            vise_str_view_t label;
            vise_pause_select_fn on_select;
            vise_pause_command_fn on_command;
            void* user;
        } legacy{VISE_PAUSE_ENTRY_DESC_V15_SIZE, 0u, vise::view("Legacy"),
                 pause_test_select, nullptr, &ctx};
        static_assert(sizeof(LegacyDesc) == VISE_PAUSE_ENTRY_DESC_V15_SIZE);
        vise_handle_t handle{};
        CHECK(api.register_pause_entry(
            reinterpret_cast<const vise_pause_entry_desc_v1*>(&legacy), &handle) == VISE_OK);
        CHECK(state.icon_kind == VISE_PAUSE_ICON_DEFAULT && state.icon_index == 5u);
        CHECK(api.unregister_pause_entry(handle) == VISE_OK);

        vise_pause_entry_desc_v1 desc{};
        desc.label = vise::view("Icon row");
        desc.on_select = pause_test_select;
        desc.user = &ctx;
        desc.icon_kind = VISE_PAUSE_ICON_KEY;
        desc.icon_index = UINT32_MAX;
        desc.icon_key = UINT64_MAX;
        for (uint32_t size = 48u; size < 64u; ++size) {
            desc.size = size;
            CHECK(api.register_pause_entry(&desc, &handle) == VISE_OK);
            CHECK(state.icon_kind == VISE_PAUSE_ICON_DEFAULT && state.icon_index == 5u &&
                  state.icon_key == 0u);
            CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        }
        desc.size = 47u;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_INVALID_ARG);
        CHECK(!vise_handle_valid(handle));
        desc.size = sizeof(desc);
        desc.icon_kind = VISE_PAUSE_ICON_DEFAULT;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_OK);
        CHECK(state.icon_kind == VISE_PAUSE_ICON_DEFAULT && state.icon_index == 5u);
        CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        desc.icon_kind = VISE_PAUSE_ICON_STOCK;
        for (uint32_t index = 0u; index <= 6u; ++index) {
            desc.icon_index = index;
            CHECK(api.register_pause_entry(&desc, &handle) == VISE_OK);
            CHECK(state.icon_kind == VISE_PAUSE_ICON_STOCK && state.icon_index == index);
            CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        }
        desc.icon_index = 7u;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_INVALID_ARG);
        desc.icon_kind = 4u;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_INVALID_ARG);
        desc.icon_kind = VISE_PAUSE_ICON_NONE;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_NOT_SUPPORTED);
        desc.icon_kind = VISE_PAUSE_ICON_KEY;
        for (const uint64_t key : {uint64_t{0u}, UINT64_MAX}) {
            desc.icon_key = key;
            CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_NOT_SUPPORTED);
            CHECK(!vise_handle_valid(handle));
        }
        desc.size = 80u; // Future suffixes stay accepted.
        desc.icon_kind = VISE_PAUSE_ICON_STOCK;
        desc.icon_index = 2u;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_OK);
        CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        CHECK(api.register_pause_entry("Wrapper", pause_test_select, nullptr, &ctx,
            VISE_PAUSE_ICON_STOCK, 0u, &handle) == VISE_OK);
        CHECK(state.icon_kind == VISE_PAUSE_ICON_STOCK && state.icon_index == 0u);
        CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        // Older backends must not silently replace a requested stock icon.
        const Core::PauseMenuBackend older{
            &state, mock_pause_add, mock_pause_remove, mock_pause_set_active};
        core.set_pause_menu_backend(&older);
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_ERR_NOT_SUPPORTED);
        desc.icon_index = 5u;
        CHECK(api.register_pause_entry(&desc, &handle) == VISE_OK);
        CHECK(api.unregister_pause_entry(handle) == VISE_OK);
        plugin.stop();
    }
    // 1. Disabled by default: capability is 0 and registration returns NOT_SUPPORTED.
    {
        Core core;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        CHECK(!api.has_pause_menu());
        PauseTestContext ctx{api};
        vise_handle_t h{};
        CHECK(api.register_pause_entry("Custom Radio", pause_test_select, pause_test_command,
                                       &ctx, &h) == VISE_ERR_NOT_SUPPORTED);
        CHECK(!vise_handle_valid(h));
        plugin.stop();
    }

    // 2. Full lifecycle with backend: validation, select, page active command routing,
    //    pass-through, return_to_pause_entry without unpausing, rebuild reset, and cleanup.
    {
        MockPauseBackendState backend_state{};
        const Core::PauseMenuBackend backend{
            &backend_state, mock_pause_add, mock_pause_remove, mock_pause_set_active};
        Core core;
        core.set_pause_menu_backend(&backend);
        Core::Plugin plugin(core);
        Core::Plugin other(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        CHECK(other.start(init_second) == VISE_OK);
        const vise::Host api(first_api);
        const vise::Host api2(second_api);
        CHECK(api.has_pause_menu());

        PauseTestContext ctx{api};
        vise_handle_t h{};
        // Invalid descriptors rejected.
        vise_pause_entry_desc_v1 bad{};
        CHECK(api.register_pause_entry(&bad, &h) == VISE_ERR_INVALID_ARG);
        bad.size = sizeof(bad);
        bad.flags = 1u << 1u;
        bad.label = vise::view("Radio");
        bad.on_select = pause_test_select;
        CHECK(api.register_pause_entry(&bad, &h) == VISE_ERR_INVALID_ARG);
        bad.flags = 0u;
        bad.label = vise::view("");
        CHECK(api.register_pause_entry(&bad, &h) == VISE_ERR_INVALID_ARG);
        bad.label = vise::view("Bad\nLabel");
        CHECK(api.register_pause_entry(&bad, &h) == VISE_ERR_INVALID_ARG);
        bad.label = vise::view("Valid");
        bad.on_select = nullptr;
        CHECK(api.register_pause_entry(&bad, &h) == VISE_ERR_INVALID_ARG);

        // Register Custom Radio entry.
        CHECK(api.register_pause_entry("Custom Radio", pause_test_select, pause_test_command,
                                       &ctx, &ctx.entry) == VISE_OK);
        CHECK(vise_handle_valid(ctx.entry));
        CHECK(core.pause_entry_count() == 1u && backend_state.add_calls == 1);
        // Duplicate label across plugins rejected.
        vise_handle_t dup{};
        CHECK(api2.register_pause_entry("Custom Radio", pause_test_select, nullptr, &ctx, &dup) ==
              VISE_ERR_ALREADY_REGISTERED);
        // Second plugin registers its own entry.
        PauseTestContext ctx2{api2};
        ctx2.open_page_on_select = false;
        ctx2.select_return = 0; // pass-through
        CHECK(api2.register_pause_entry("Other Mod", pause_test_select, nullptr, &ctx2,
                                        &ctx2.entry) == VISE_OK);
        CHECK(core.pause_entry_count() == 2u);

        // Cross-plugin ownership enforced.
        CHECK(api2.set_pause_page_active(ctx.entry, true) == VISE_ERR_NOT_FOUND);
        CHECK(api2.return_to_pause_entry(ctx.entry) == VISE_ERR_NOT_FOUND);
        CHECK(api2.unregister_pause_entry(ctx.entry) == VISE_ERR_NOT_FOUND);

        // Before page is active, commands pass through.
        int dummy_router = 1;
        int dummy_event = 2;
        vise_pause_command_v1 nav_cmd{
            sizeof(vise_pause_command_v1), VISE_PAUSE_CMD_UNKNOWN, 0x6318190u,
            &dummy_router, &dummy_event};
        CHECK(!core.dispatch_pause_command(nav_cmd));
        CHECK(ctx.command_calls == 0);

        // Selecting entry 2 returns 0 -> passes through.
        CHECK(!core.dispatch_pause_select(ctx2.entry));
        CHECK(ctx2.select_calls == 1);

        // Selecting entry 1 activates its settings page and consumes A.
        CHECK(core.dispatch_pause_select(ctx.entry));
        CHECK(ctx.select_calls == 1 && backend_state.active_row == 100u);
        // Another entry cannot steal active page ownership while entry 1's page is open.
        CHECK(api2.set_pause_page_active(ctx2.entry, true) == VISE_ERR_ALREADY_REGISTERED);

        // While page is active, commands route to entry 1's on_command.
        ctx.command_return = 1;
        CHECK(core.dispatch_pause_command(nav_cmd));
        CHECK(ctx.command_calls == 1 && ctx.last_event_rva == 0x6318190u &&
              ctx.last_router == &dummy_router && ctx.last_event == &dummy_event);

        // Unhandled command (returning 0) passes through.
        ctx.command_return = 0;
        CHECK(!core.dispatch_pause_command(nav_cmd));
        CHECK(ctx.command_calls == 2);

        // Back command triggers return_to_pause_entry and returns 1 (consumes Back so no unpause).
        ctx.return_on_back_rva = true;
        vise_pause_command_v1 back_cmd{
            sizeof(vise_pause_command_v1), VISE_PAUSE_CMD_UNKNOWN, ctx.back_rva,
            &dummy_router, &dummy_event};
        CHECK(core.dispatch_pause_command(back_cmd));
        CHECK(backend_state.active_row == 0u && backend_state.restore_focus_calls == 1 &&
              backend_state.last_restored_row == 100u);

        // After returning, subsequent Back commands pass through to game.
        CHECK(!core.dispatch_pause_command(back_cmd));
        CHECK(ctx.command_calls == 3);

        // Pause menu rebuild clears any active page.
        CHECK(api.set_pause_page_active(ctx.entry, true) == VISE_OK);
        core.notify_pause_menu_rebuilt();
        CHECK(!core.dispatch_pause_command(nav_cmd));

        // Plugin shutdown automatically removes its entry from Core and backend.
        plugin.stop();
        CHECK(core.pause_entry_count() == 1u && backend_state.remove_calls == 1 &&
              backend_state.last_removed_row == 100u);
        other.stop();
        CHECK(core.pause_entry_count() == 0u && backend_state.remove_calls == 2);
    }

    // 3. Fault isolation in on_select and on_command quarantines faulting entries safely.
    {
        Core core;
        core.set_pause_menu_enabled(true);
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        PauseTestContext ctx{api};
        ctx.throw_on_command = true;
        CHECK(api.register_pause_entry("Faulty", pause_test_select, pause_test_command,
                                       &ctx, &ctx.entry) == VISE_OK);
        CHECK(core.dispatch_pause_select(ctx.entry));
        vise_pause_command_v1 cmd{sizeof(vise_pause_command_v1), VISE_PAUSE_CMD_ACCEPT, 0u,
                                  nullptr, nullptr};
        CHECK(!core.dispatch_pause_command(cmd));
        CHECK(core.pause_entry_count() == 0u);
        CHECK(core.dispatch(0.016) == VISE_OK);
        CHECK(plugin.faulted());
        plugin.stop();
    }

    // 4. Shutdown drains an in-flight pause callback before running vise_plugin_shutdown.
    {
        DrainState state;
        g_drain = &state;
        Core core;
        core.set_pause_menu_enabled(true);
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first, drain_shutdown) == VISE_OK);
        const vise::Host api(first_api);
        vise_handle_t handle{};
        CHECK(api.register_pause_entry("Drain Entry", drain_pause_select, nullptr, &state,
                                       &handle) == VISE_OK);

        std::thread dispatcher([&] { (void)core.dispatch_pause_select(handle); });
        {
            std::unique_lock lock(state.mutex);
            state.cv.wait(lock, [&] { return state.entered; });
        }
        std::atomic<bool> stopped{false};
        std::thread stopper([&] {
            plugin.stop();
            stopped = true;
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        const bool early_shutdown = state.shutdown_ran.load();
        const bool early_stop = stopped.load();
        {
            std::scoped_lock lock(state.mutex);
            state.release = true;
        }
        state.cv.notify_all();
        dispatcher.join();
        stopper.join();
        g_drain = nullptr;

        CHECK(!early_shutdown && !early_stop);
        CHECK(!state.shutdown_seen_in_callback);
        CHECK(state.shutdown_ran.load() && stopped.load());
        CHECK(core.pause_entry_count() == 0u);
    }

    // 6. VISE Plugins list bundling, top-level override, 20+ bundled entries,
    //    return-to-list on bundled page close, and shared-row cleanup.
    {
        struct PageBackendState {
            MockPauseBackendState base{};
            bool pause_open = true;
            std::vector<std::string> added_labels;
        } state{};
        const Core::PauseMenuBackend backend{
            &state,
            [](void* user, std::string_view label, uint32_t* out_id) noexcept {
                auto& s = *static_cast<PageBackendState*>(user);
                s.added_labels.emplace_back(label);
                return mock_pause_add(&s.base, label, out_id);
            },
            [](void* user, uint32_t row_id) noexcept {
                auto& s = *static_cast<PageBackendState*>(user);
                return mock_pause_remove(&s.base, row_id);
            },
            [](void* user, uint32_t row_id, bool active, bool restore_focus) noexcept {
                auto& s = *static_cast<PageBackendState*>(user);
                return mock_pause_set_active(&s.base, row_id, active, restore_focus);
            },
            nullptr,
            [](void* user) noexcept {
                return static_cast<PageBackendState*>(user)->pause_open;
            },
            []() noexcept { return true; },
        };
        Core core;
        core.set_pause_menu_backend(&backend);
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        PauseTestContext ctx{api};

        // Default (flags == 0) entries share one "VISE Plugins" native row,
        // supporting 20+ plugins well beyond the old 4-row sidebar cap.
        std::vector<vise_handle_t> bundled;
        for (int i = 0; i < 20; ++i) {
            const std::string name = "Plugin " + std::to_string(i);
            vise_handle_t h{};
            CHECK(api.register_pause_entry(name, pause_test_select, pause_test_command, &ctx,
                                           &h) == VISE_OK);
            bundled.push_back(h);
        }
        CHECK(state.base.add_calls == 1);
        CHECK(state.added_labels.size() == 1u &&
              state.added_labels[0] == "VISE Plugins");

        // Explicit TOP_LEVEL flag gets its own native sidebar row.
        vise_pause_entry_desc_v1 top_desc{};
        top_desc.size = sizeof(top_desc);
        top_desc.flags = VISE_PAUSE_ENTRY_FLAG_TOP_LEVEL;
        top_desc.label = vise::view("Quit Game");
        top_desc.on_select = pause_test_select;
        top_desc.on_command = pause_test_command;
        top_desc.user = &ctx;
        vise_handle_t top_handle{};
        CHECK(api.register_pause_entry(&top_desc, &top_handle) == VISE_OK);
        CHECK(state.base.add_calls == 2);
        CHECK(state.added_labels[1] == "Quit Game");

        // Selecting the shared "VISE Plugins" row opens the list and consumes commands.
        CHECK(!core.pause_plugins_open());
        CHECK(core.dispatch_pause_select_row(100u));
        CHECK(core.pause_plugins_open());
        CHECK(state.base.active_row == 100u);
        vise_pause_command_v1 cmd{};
        cmd.size = sizeof(cmd);
        cmd.kind = VISE_PAUSE_CMD_UNKNOWN;
        CHECK(core.dispatch_pause_command_row(100u, cmd));

        using Input = Core::PauseInput;
        struct Frame {
            float width = 0, height = 0;
            bool covered = false, inside = true;
            int header = 0;
            std::string counter;
        } frame;
        vise_draw_api_v1 draw{};
        draw.size = sizeof(draw);
        draw.ctx = &frame;
        draw.draw_rect = [](void*, float, float, float, float, float, float, float, float, float) {};
        draw.draw_rect_gradient = [](void* user, float x, float y, float w, float h,
                                     float, float, float, float a, float, float, float, float b,
                                     int32_t) {
            auto& f = *static_cast<Frame*>(user);
            if (x == 0 && y == 0 && a == 1 && b == 1) {
                f.covered = true;
                f.width = w;
                f.height = h;
            }
        };
        draw.draw_text_px = [](void* user, float x, float y, vise_str_view_t label, float size,
                               int32_t, float, float, float, float, int32_t) {
            auto& f = *static_cast<Frame*>(user);
            const std::string_view text(label.data, label.len);
            f.inside &= x >= 0 && x <= f.width && y >= 0 && y + size <= f.height;
            if (text == "VISE PLUGINS") ++f.header;
            if (text.ends_with(" / 20")) f.counter = text;
        };
        const auto render = [&](uint64_t time, Input input = {}) {
            frame = {};
            core.render_pause_plugins(draw, input, time);
        };
        draw.viewport_width = 1920;
        draw.viewport_height = 1080;
        render(0, {Input::accept});
        CHECK(frame.covered && ctx.select_calls == 0);
        for (const auto& [width, height] : {std::pair{1920, 1080}, {2560, 1440},
                                             {3840, 2160}, {3440, 1440}}) {
            draw.viewport_width = static_cast<float>(width);
            draw.viewport_height = static_cast<float>(height);
            render(200);
            const float expected_sidebar = static_cast<float>(height) * (516.f / 1024.f);
            CHECK(frame.covered && frame.inside &&
                  frame.width > expected_sidebar - 1.f && frame.width < expected_sidebar + 1.f &&
                  frame.width < draw.viewport_width &&
                  frame.height == draw.viewport_height);
            CHECK(frame.header == 1 && frame.counter == "1 / 20");
        }
        CHECK(core.capture_pause_input(0x25, true));
        CHECK(core.capture_pause_input('A', true));
        render(400);
        CHECK(core.pause_plugins_open());
        CHECK(core.capture_pause_input(0, false, -12 * 120));
        render(450);
        CHECK(frame.counter == "13 / 20");
        render(500, {0, Input::down});
        render(850, {0, Input::down});
        CHECK(frame.counter == "15 / 20");
        render(900, {0, Input::accept});
        CHECK(ctx.select_calls == 1 && !core.pause_plugins_open());
        CHECK(state.base.active_row == 100u && state.base.restore_focus_calls == 0);
        CHECK(api.set_pause_page_active(bundled[0], true) == VISE_ERR_ALREADY_REGISTERED);
        ctx.return_on_back_rva = true;
        cmd.event_rva = ctx.back_rva;
        CHECK(core.dispatch_pause_command_row(100u, cmd));
        CHECK(ctx.command_calls == 1 && core.pause_plugins_open());
        render(950, {0, Input::back});
        render(1200, {0, Input::back});
        CHECK(frame.counter == "15 / 20");
        render(1300);
        render(1350, {0, Input::back});
        render(1600, {0, Input::back});
        CHECK(core.pause_plugins_open() && core.dispatch_pause_command_row(100u, cmd));
        render(1700);
        CHECK(core.pause_plugins_open() && frame.covered);
        render(1800);
        CHECK(!core.pause_plugins_open() && state.base.restore_focus_calls == 1);
        CHECK(state.base.last_restored_row == 100u && state.base.active_row == 0u);
        CHECK(!core.capture_pause_input(0x1B, true));

        // Hover, a short click between frames, and clicking outside the left sidebar to close.
        // At 1920x1080, list.y = 217.27, row_h = 63.81; with state.first = 4 (visible_rows = 11),
        // visible row 0 (y=250) selects index 4 (5 / 20) and row 1 (y=315) clicks bundled[5].
        draw.viewport_width = 1920;
        draw.viewport_height = 1080;
        CHECK(core.dispatch_pause_select_row(100u));
        render(1900);
        render(2100, {0, 0, 180, 250});
        CHECK(frame.counter == "5 / 20");
        CHECK(core.capture_pause_input(1, true));
        render(2110, {0, 0, 180, 315});
        CHECK(ctx.select_calls == 2 && !core.pause_plugins_open());
        CHECK(api.return_to_pause_entry(bundled[5]) == VISE_OK);
        render(2200);
        render(2400, {Input::click, 0, 900, 500});
        render(2600);
        CHECK(!core.pause_plugins_open() && state.base.restore_focus_calls == 2);
        for (uint32_t vk : {0x1Bu, 0x08u, 0x02u}) {
            CHECK(core.dispatch_pause_select_row(100u));
            render(3000);
            CHECK(core.capture_pause_input(vk, true));
            render(3200);
            CHECK(core.dispatch_pause_command_row(100u, cmd));
            render(3400);
            CHECK(!core.pause_plugins_open());
        }
        CHECK(state.base.restore_focus_calls == 5);

        // Returning when Pause is closed cannot resurrect the list.
        state.pause_open = false;
        CHECK(api.return_to_pause_entry(bundled[14]) == VISE_OK);
        CHECK(!core.pause_plugins_open());
        state.pause_open = true;
        CHECK(core.dispatch_pause_select_row(100u));
        core.notify_pause_menu_rebuilt();
        CHECK(!core.pause_plugins_open());
        CHECK(api.set_pause_page_active(bundled[0], true) == VISE_OK);
        CHECK(api.set_pause_page_active(bundled[0], false) == VISE_OK);
        CHECK(api.return_to_pause_entry(bundled[0]) == VISE_OK);
        CHECK(core.pause_plugins_open());
        CHECK(state.base.active_row == 100u);

        // Removing all but one bundled entry keeps the shared row; removing the last removes it.
        for (std::size_t i = 0; i + 1u < bundled.size(); ++i)
            CHECK(api.unregister_pause_entry(bundled[i]) == VISE_OK);
        CHECK(state.base.remove_calls == 0);
        CHECK(api.unregister_pause_entry(bundled.back()) == VISE_OK);
        CHECK(state.base.remove_calls == 1);
        CHECK(!core.pause_plugins_open());

        CHECK(api.unregister_pause_entry(top_handle) == VISE_OK);
        CHECK(state.base.remove_calls == 2);

        // Legacy NativeQuit plugin stays top-level even without VISE_PAUSE_ENTRY_FLAG_TOP_LEVEL.
        static const vise_host_api_v1* quit_api = nullptr;
        Core::Plugin quit_plugin(core);
        CHECK(quit_plugin.start([](const vise_host_api_v1* h, vise_plugin_info_v1* info) noexcept {
            quit_api = h;
            info->size = sizeof(*info);
            info->abi_major = VISE_ABI_MAJOR;
            info->abi_minor = VISE_ABI_MINOR;
            info->name = vise::view("NativeQuit");
            info->version = vise::view("0.4.0");
            return VISE_OK;
        }) == VISE_OK);
        const vise::Host qapi(quit_api);
        vise_handle_t quit_handle{};
        CHECK(qapi.register_pause_entry("Quitter le jeu", pause_test_select, nullptr, &ctx,
                                        &quit_handle) == VISE_OK);
        CHECK(state.added_labels.back() == "Quitter le jeu");
        CHECK(qapi.unregister_pause_entry(quit_handle) == VISE_OK);
        quit_plugin.stop();

        plugin.stop();
    }

    // 7. pause_plugins_submenu = false: the first default entries get a native row,
    //    the rest share VISE Plugins, also when the game menu has no free row.
    {
        struct DirectState {
            std::vector<std::pair<uint32_t, std::string>> rows;
            std::size_t capacity = 4;
            uint32_t next_id = 1;
            uint32_t last_icon = 0;
        } state{};
        Core::PauseMenuBackend backend{};
        backend.user = &state;
        backend.add_row_ex = [](void* user, std::string_view label, uint32_t, uint32_t icon,
                                uint64_t, uint32_t* out_id) noexcept -> vise_status_t {
            auto& s = *static_cast<DirectState*>(user);
            if (s.rows.size() >= s.capacity)
                return VISE_ERR_OUT_OF_MEMORY;
            s.last_icon = icon;
            *out_id = s.next_id++;
            s.rows.emplace_back(*out_id, label);
            return VISE_OK;
        };
        backend.remove_row = [](void* user, uint32_t id) noexcept -> vise_status_t {
            auto& s = *static_cast<DirectState*>(user);
            return std::erase_if(s.rows, [id](const auto& row) { return row.first == id; })
                       ? VISE_OK : VISE_ERR_NOT_FOUND;
        };
        backend.plugins_ready = []() noexcept { return true; };
        backend.direct_rows = 2;
        Core core;
        core.set_pause_menu_backend(&backend);
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        PauseTestContext ctx{api};
        ctx.open_page_on_select = false;
        const auto add = [&](const char* name, vise_handle_t& handle) {
            vise_pause_entry_desc_v1 desc{};
            desc.size = sizeof(desc);
            desc.label = vise::view(name);
            desc.on_select = pause_test_select;
            desc.user = &ctx;
            desc.icon_kind = VISE_PAUSE_ICON_STOCK;
            desc.icon_index = 1u;
            return api.register_pause_entry(&desc, &handle);
        };
        vise_handle_t a{}, b{}, c{}, d{}, e{};
        CHECK(add("A", a) == VISE_OK && state.last_icon == 1u);
        CHECK(add("B", b) == VISE_OK && add("C", c) == VISE_OK && add("D", d) == VISE_OK);
        CHECK(state.rows.size() == 3u && state.rows[0].second == "A" &&
              state.rows[1].second == "B" && state.rows[2].second == "VISE Plugins");

        // A direct row runs its callback instead of opening the list.
        (void)core.dispatch_pause_select_row(state.rows[0].first);
        CHECK(ctx.select_calls == 1 && !core.pause_plugins_open());
        (void)core.dispatch_pause_select_row(state.rows[2].first);
        CHECK(ctx.select_calls == 1 && core.pause_plugins_open());

        // Removing a direct entry frees its place for the next one.
        CHECK(api.unregister_pause_entry(a) == VISE_OK && state.rows.size() == 2u);
        CHECK(add("E", e) == VISE_OK && state.rows.back().second == "E");

        // No free native row: the entry is listed, not refused.
        CHECK(api.unregister_pause_entry(e) == VISE_OK);
        state.capacity = state.rows.size();
        CHECK(add("F", e) == VISE_OK && state.rows.size() == 2u);
        plugin.stop();
        CHECK(state.rows.empty() && core.pause_entry_count() == 0u);
    }

    return true;
}


struct LogCapture {
    const vise_host_api_v1* host = nullptr;
    std::vector<uint64_t> sequences;
    std::vector<vise_log_level_t> levels;
    std::vector<std::string> lines;
    bool log_from_callback = false;
};

LogCapture* log_capture_target;

void VISE_CALL capture_log_line(void* user, uint64_t sequence, vise_log_level_t level,
                                vise_str_view_t message)
{
    auto& capture = *static_cast<LogCapture*>(user);
    capture.sequences.push_back(sequence);
    capture.levels.push_back(level);
    capture.lines.emplace_back(message.data, message.len);
    if (capture.log_from_callback) {
        capture.log_from_callback = false;
        vise::Host(capture.host).log(VISE_LOG_WARN, "logged from read callback");
    }
}

vise_status_t VISE_CALL init_log_reader(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    // Lines the core stored before this plugin loaded are readable during init.
    log_capture_target->host = host;
    uint64_t last = 0;
    const auto status = vise::Host(host).read_log(0, capture_log_line, log_capture_target, &last);
    if (status != VISE_OK || last != 1u)
        return VISE_ERR_INTERNAL;
    return vise::fill_info(info, "log-reader", "1", "test");
}

struct HistorySink {
    vise::core::LogHistory* history;
    static void VISE_CALL write(void* context, vise_log_level_t level,
                                vise_str_view_t message) noexcept
    {
        static_cast<HistorySink*>(context)->history->append(
            level, std::string_view(message.data, message.len));
    }
};

bool abi_16_log_read()
{
    // 1. Without a history the capability is absent and reads are refused.
    {
        Core core;
        Core::Plugin plugin(core);
        CHECK(plugin.start(init_first) == VISE_OK);
        const vise::Host api(first_api);
        CHECK(!api.has_capability("log_read"));
        LogCapture capture;
        uint64_t last = 7;
        CHECK(api.read_log(3, capture_log_line, &capture, &last) == VISE_ERR_UNAVAILABLE);
        CHECK(last == 3u && capture.lines.empty());
        CHECK(api.read_log(0, nullptr, nullptr, &last) == VISE_ERR_INVALID_ARG);
    }

    // 2. Every line the host writes is readable in order, from any plugin, and
    //    lines logged inside the callback arrive on the next read.
    {
        vise::core::LogHistory history;
        HistorySink sink{&history};
        Core core(&HistorySink::write, &sink);
        core.set_log_history(&history);
        core.log(VISE_LOG_INFO, "core booted");

        LogCapture capture;
        log_capture_target = &capture;
        Core::Plugin reader(core);
        CHECK(reader.start(init_log_reader) == VISE_OK);
        CHECK(capture.lines.size() == 1u && capture.lines[0] == "core booted");
        CHECK(capture.sequences[0] == 1u && capture.levels[0] == VISE_LOG_INFO);

        Core::Plugin other(core);
        CHECK(other.start(init_second) == VISE_OK);
        const vise::Host api(capture.host);
        CHECK(api.has_capability("log_read"));
        vise::Host(second_api).log(VISE_LOG_ERROR, "second failed");
        core.log(VISE_LOG_DEBUG, "");

        const auto* reader_host = capture.host;
        capture = LogCapture{};
        capture.host = reader_host;
        capture.log_from_callback = true;
        uint64_t last = 0;
        CHECK(api.read_log(1, capture_log_line, &capture, &last) == VISE_OK);
        CHECK(last == 3u);
        CHECK(capture.lines.size() == 2u);
        CHECK(capture.lines[0] == "second failed" && capture.levels[0] == VISE_LOG_ERROR);
        CHECK(capture.lines[1].empty() && capture.levels[1] == VISE_LOG_DEBUG);
        CHECK(capture.sequences[0] == 2u && capture.sequences[1] == 3u);

        capture.lines.clear();
        CHECK(api.read_log(last, capture_log_line, &capture, &last) == VISE_OK);
        CHECK(last == 4u && capture.lines.size() == 1u);
        CHECK(capture.lines[0] == "logged from read callback");

        capture.lines.clear();
        CHECK(api.read_log(last, capture_log_line, &capture, &last) == VISE_OK);
        CHECK(last == 4u && capture.lines.empty());
        // A cursor past the newest line is returned unchanged.
        CHECK(api.read_log(99, capture_log_line, &capture, &last) == VISE_OK);
        CHECK(last == 99u && capture.lines.empty());

        reader.stop();
        CHECK(api.read_log(0, capture_log_line, &capture, &last) == VISE_ERR_UNAVAILABLE);
        CHECK(vise::Host(second_api).read_log(0, capture_log_line, &capture, &last) == VISE_OK);
        // The history cannot change while plugins exist: one may be reading it.
        CHECK(!core.set_log_history(nullptr));
        CHECK(vise::Host(second_api).has_capability("log_read"));
        log_capture_target = nullptr;
    }
    {
        vise::core::LogHistory history;
        Core core(nullptr, nullptr);
        CHECK(core.set_log_history(&history));
        {
            Core::Plugin plugin(core);
            CHECK(!core.set_log_history(nullptr) && core.log_history() == &history);
        }
        CHECK(core.set_log_history(nullptr) && core.log_history() == nullptr);
    }

    // Multi-line messages are stored one line each; a trailing newline and the
    // carriage return of CRLF are dropped, and each line gets the byte limit.
    {
        vise::core::LogHistory history;
        CHECK(history.append(VISE_LOG_WARN, "dump:\r\n  a\n\n  b\n") == 4u);
        CHECK(history.append(VISE_LOG_INFO, "") == 5u);
        std::string tall(vise::core::LogHistory::max_line_bytes + 5u, 'x');
        tall += "\nend";
        CHECK(history.append(VISE_LOG_INFO, tall) == 7u);
        LogCapture capture;
        CHECK(history.read(0, capture_log_line, &capture) == 7u);
        CHECK((capture.lines == std::vector<std::string>{"dump:", "  a", "", "  b", "",
                                                         std::string(vise::core::LogHistory::max_line_bytes, 'x'),
                                                         "end"}));
        CHECK(capture.levels[0] == VISE_LOG_WARN && capture.levels[3] == VISE_LOG_WARN);
    }

    // 3. The history keeps the newest lines, so a slow reader sees a gap, and
    //    long lines are cut on a UTF-8 boundary.
    {
        vise::core::LogHistory history;
        constexpr std::size_t total = vise::core::LogHistory::capacity + 10u;
        for (std::size_t i = 1; i <= total; ++i)
            CHECK(history.append(VISE_LOG_INFO, "line " + std::to_string(i)) == i);
        LogCapture capture;
        CHECK(history.read(0, capture_log_line, &capture) == total);
        CHECK(capture.lines.size() == vise::core::LogHistory::capacity);
        CHECK(capture.sequences.front() == 11u && capture.lines.front() == "line 11");
        CHECK(capture.lines.back() == "line " + std::to_string(total));

        std::string long_line(vise::core::LogHistory::max_line_bytes - 1u, 'a');
        long_line += "\xC3\xA9tail"; // e-acute straddles the limit
        CHECK(history.append(VISE_LOG_WARN, long_line) == total + 1u);
        capture = LogCapture{};
        CHECK(history.read(total, capture_log_line, &capture) == total + 1u);
        CHECK(capture.lines.size() == 1u);
        CHECK(capture.lines[0] == std::string(vise::core::LogHistory::max_line_bytes - 1u, 'a'));

        std::string exact(vise::core::LogHistory::max_line_bytes - 2u, 'b');
        exact += "\xC3\xA9more";
        CHECK(history.append(VISE_LOG_WARN, exact) == total + 2u);
        capture = LogCapture{};
        CHECK(history.read(total + 1u, capture_log_line, &capture) == total + 2u);
        CHECK(capture.lines.size() == 1u &&
              capture.lines[0].size() == vise::core::LogHistory::max_line_bytes);
    }

    // 4. Concurrent writers never lose or reorder sequences.
    {
        vise::core::LogHistory history;
        std::vector<std::thread> writers;
        for (int t = 0; t < 4; ++t) {
            writers.emplace_back([&history] {
                for (int i = 0; i < 100; ++i)
                    history.append(VISE_LOG_TRACE, "x");
            });
        }
        for (auto& writer : writers)
            writer.join();
        LogCapture capture;
        CHECK(history.read(0, capture_log_line, &capture) == 400u);
        CHECK(capture.sequences.size() == 400u);
        for (std::size_t i = 0; i < capture.sequences.size(); ++i)
            CHECK(capture.sequences[i] == i + 1u);
    }
    return true;
}

bool callback_capacity_limits()
{
    static_assert(Core::tick_capacity == 64);
    static_assert(Core::ui_capacity == 64);
    static_assert(Core::hud_capacity == 64);
    static_assert(Core::key_capacity == 64);

    struct WarnLog {
        std::vector<std::string> warnings;
    };
    WarnLog captured{};
    const auto sink = [](void* ctx, vise_log_level_t level, vise_str_view_t msg) noexcept {
        if (level == VISE_LOG_WARN && ctx != nullptr && msg.data != nullptr) {
            try {
                static_cast<WarnLog*>(ctx)->warnings.emplace_back(msg.data, msg.len);
            } catch (...) {
            }
        }
    };
    const auto has_warning = [&captured](std::string_view needle) {
        for (const auto& line : captured.warnings) {
            if (line.find(needle) != std::string::npos)
                return true;
        }
        return false;
    };

    Core core(+sink, &captured, true);
    Core::Plugin first(core);
    CHECK(first.start(init_first) == VISE_OK);
    const vise::Host api(first_api);

    // Register > 16 (all 64) tick callbacks cleanly, dispatch all, then hit limit warning on 65th.
    std::array<int, Core::tick_capacity> tick_calls{};
    std::array<vise_handle_t, Core::tick_capacity> tick_handles{};
    for (std::size_t i = 0; i < Core::tick_capacity; ++i)
        CHECK(api.register_tick(count_tick, &tick_calls[i], &tick_handles[i]) == VISE_OK);
    CHECK(core.dispatch(0.1) == VISE_OK);
    for (std::size_t i = 0; i < Core::tick_capacity; ++i)
        CHECK(tick_calls[i] == 1);
    vise_handle_t overflow{};
    CHECK(api.register_tick(count_tick, nullptr, &overflow) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(has_warning("tick callback limit reached (64)"));

    // UI callback limit (64) + warning.
    const auto noop_ui = [](void*) {};
    std::array<int, Core::ui_capacity> ui_tags{};
    std::array<vise_handle_t, Core::ui_capacity> ui_handles{};
    for (std::size_t i = 0; i < Core::ui_capacity; ++i)
        CHECK(api.register_ui("Tab", +noop_ui, &ui_tags[i], &ui_handles[i]) == VISE_OK);
    CHECK(api.register_ui("Overflow", +noop_ui, nullptr, &overflow) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(has_warning("ui callback limit reached (64)"));

    // HUD callback limit (64) + warning.
    const auto noop_hud = [](void*, const vise_draw_api_v1*) {};
    std::array<int, Core::hud_capacity> hud_tags{};
    std::array<vise_handle_t, Core::hud_capacity> hud_handles{};
    for (std::size_t i = 0; i < Core::hud_capacity; ++i)
        CHECK(api.register_hud(+noop_hud, &hud_tags[i], &hud_handles[i]) == VISE_OK);
    CHECK(api.register_hud(+noop_hud, nullptr, &overflow) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(has_warning("hud callback limit reached (64)"));

    // Key callback limit (64) + warning.
    const auto noop_key = [](void*, uint32_t, int32_t, uint32_t) {};
    std::array<int, Core::key_capacity> key_tags{};
    std::array<vise_handle_t, Core::key_capacity> key_handles{};
    for (std::size_t i = 0; i < Core::key_capacity; ++i)
        CHECK(api.register_key(+noop_key, &key_tags[i], &key_handles[i]) == VISE_OK);
    CHECK(api.register_key(+noop_key, nullptr, &overflow) == VISE_ERR_OUT_OF_MEMORY);
    CHECK(has_warning("key callback limit reached (64)"));

    first.stop();
    return true;
}
} // namespace

int main(int argc, char** argv)
{
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "registration")
        return (registration() && callback_capacity_limits()) ? 0 : 1;
    if (scenario == "dispatch")
        return (dispatch() && natives_abi()) ? 0 : 1;
    if (scenario == "lifecycle")
        return lifecycle() ? 0 : 1;

    if (scenario == "shutdown")
        return shutdown() ? 0 : 1;

    if (scenario == "deferred_stop")
        return deferred_stop() ? 0 : 1;

    if (scenario == "diagnostics")
        return diagnostics() ? 0 : 1;

    if (scenario == "ui_overlay")
        return ui_overlay() ? 0 : 1;

    if (scenario == "natives_abi")
        return (natives_abi() && abi_12_accessors()) ? 0 : 1;

    if (scenario == "events_abi")
        return abi_13_events() ? 0 : 1;

    if (scenario == "sdk_14")
        return abi_14_sdk() ? 0 : 1;

    if (scenario == "callback_drain")
        return callback_drain() ? 0 : 1;

    if (scenario == "pause_menu_abi")
        return abi_15_pause_menu() ? 0 : 1;

    if (scenario == "log_read_abi")
        return abi_16_log_read() ? 0 : 1;

    std::fputs(
        "Expected registration, dispatch, lifecycle, shutdown, deferred_stop, diagnostics, "
        "ui_overlay, natives_abi, events_abi, sdk_14, callback_drain, pause_menu_abi, or "
        "log_read_abi\n",
        stderr);
    return 2;
}
