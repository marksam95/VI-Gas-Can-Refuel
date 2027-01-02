#pragma once

#include <vise_game.hpp>

namespace gascan {

    void init_vehicle_refuel(vise::Host host) noexcept;
    void tick_vehicle_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec);
    void shutdown_vehicle_refuel(const vise::game::NativeInvoker& inv) noexcept;
    bool is_vehicle_refueling_active() noexcept;

} // namespace gascan
