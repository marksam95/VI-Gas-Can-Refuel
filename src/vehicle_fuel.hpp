#pragma once

#include <vise_game.hpp>
#include <vise_natives.hpp>
#include <cstdint>

namespace gascan {

    void set_vehicle_host(vise::Host host) noexcept;
    void poll_hot_reload_overrides(double dt_sec);
    uint32_t get_overrides_revision() noexcept;

    vise::NativeHandle find_nearest_vehicle(const vise::game::NativeInvoker& inv) noexcept;
    bool is_electric_vehicle(const vise::game::NativeInvoker& inv, vise::NativeHandle veh) noexcept;
    bool get_fuel_cap_location(const vise::game::NativeInvoker& inv, vise::NativeHandle veh,
        vise::Vec3& out_world, vise::Vec3& out_local);

} // namespace gascan
