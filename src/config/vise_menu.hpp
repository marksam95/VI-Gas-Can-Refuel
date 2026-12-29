#pragma once

#include <vise_game.hpp>

namespace gascan {

    void init_vise_menu(vise::Host host) noexcept;
    void tick_vise_menu(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, double dt_sec);
    void shutdown_vise_menu() noexcept;

} // namespace gascan
