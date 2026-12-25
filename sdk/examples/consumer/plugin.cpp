#include <vise.hpp>
#include <vise_builtins.hpp>

static_assert(vise::runtime::game_image_base_hash != 0u);
static_assert(vise::subtitle::show_native_hash != 0u);
static_assert(vise::spawn::create_result_hash != 0u);

namespace {

vise::Host session(nullptr);
vise_handle_t tick{};

void VISE_CALL on_tick(void*, double dt_seconds)
{
    if (dt_seconds > 0)
        session.log(VISE_LOG_INFO, "SDK C++ tick");
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info)
{
    const vise::Host api(host);
    if (const auto status = api.check(); status != VISE_OK)
        return status;
    if (session)
        return VISE_ERR_ALREADY_REGISTERED;
    if (!host->unregister_tick || !api.has_capability("script_tick"))
        return VISE_ERR_NOT_SUPPORTED;
    if (const auto status = vise::fill_info(info, "SDK C++ example", "0.1.0", "VISE");
        status != VISE_OK)
        return status;
    if (const auto status = api.register_tick(on_tick, nullptr, &tick); status != VISE_OK)
        return status;

    session = api;
    session.log(VISE_LOG_INFO, "SDK C++ init");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host)
{
    if (session.get() != host)
        return;
    if (session.unregister_tick(tick) == VISE_OK)
        session.log(VISE_LOG_INFO, "SDK C++ shutdown");
    session = vise::Host(nullptr);
}
