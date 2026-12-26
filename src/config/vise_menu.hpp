#pragma once

#include <vise_game.hpp>

namespace gascan {

    void init_vise_menu(vise::Host host) noexcept;
    void tick_vise_menu(double dt_sec);
    void shutdown_vise_menu() noexcept;

} // namespace gascan
