#pragma once

#include <vise_game.hpp>

namespace gascan {

    void init_pump_refuel(vise::Host host) noexcept;
    void tick_pump_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec);
    void shutdown_pump_refuel(const vise::game::NativeInvoker& inv) noexcept;
    bool is_pump_refilling_active() noexcept;

} // namespace gascan
