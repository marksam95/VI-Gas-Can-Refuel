#include "config/mod_config.hpp"
#include "config/vise_menu.hpp"
#include "gascan_inventory.hpp"
#include "vehicle_fuel.hpp"
#include "vehicle_refuel.hpp"
#include "pump_refuel.hpp"

namespace {

    vise::Host g_host(nullptr);
    vise_handle_t g_tick{};

    void VISE_CALL on_tick(void*, double dt_sec) {
        const vise::game::NativeInvoker inv(g_host);
        if (!inv.ready()) return;

        gascan::poll_hot_reload_config(dt_sec);

        auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
        if (!ped.valid()) return;
        gascan::tick_vise_menu(inv, ped, dt_sec);

        bool in_veh = inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, ped, false);

        gascan::tick_vehicle_refuel(inv, ped, in_veh, dt_sec);
        gascan::tick_pump_refuel(inv, ped, in_veh, dt_sec);
        // Future features (e.g., pump refill, gas can trunk storage, pouring anim) plug in right here!
    }

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (auto st = api.check(); st != VISE_OK) return st;
    if (!api.has_capability("script_tick")) return VISE_ERR_NOT_SUPPORTED;
    if (auto st = vise::fill_info(info, "GasCanRefuel", "1.0.0", "Author"); st != VISE_OK) return st;
    if (auto st = api.register_tick(&on_tick, nullptr, &g_tick); st != VISE_OK) return st;

    g_host = api;
    gascan::set_host(api);
    gascan::set_vehicle_host(api);
    gascan::init_vehicle_refuel(api);
    gascan::init_pump_refuel(api);
    gascan::init_mod_config(api);
    gascan::init_vise_menu(api);

    g_host.log(VISE_LOG_DEBUG, "[GasCanRefuel] ASI plugin loaded");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) return;
    const vise::game::NativeInvoker inv(g_host);
    gascan::shutdown_vehicle_refuel(inv);
    gascan::shutdown_pump_refuel(inv);
    gascan::shutdown_vise_menu();
    g_host.unregister_tick(g_tick);
    gascan::set_host(vise::Host(nullptr));
    gascan::set_vehicle_host(vise::Host(nullptr));
    g_host = vise::Host(nullptr);
}