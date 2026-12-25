#pragma once

#include <vise_game.hpp>
#include <vise_natives.hpp>
#include <cstdint>

namespace gascan {

    constexpr uint32_t kGasCanWeaponHash = 0xA2FB1CAEu;
    constexpr uint32_t kGasCanAmmoItemHash = 0x7E2CAA45u;
    constexpr float kGasCanCapacityLiters = 15.0f;
    constexpr float kGasCanMaxAmmo = 1000.0f;

    void set_host(vise::Host host) noexcept;
    uintptr_t get_game_base() noexcept;
    bool is_mem_readable(uintptr_t addr, size_t len) noexcept;

    int32_t get_gascan_ammo_native(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept;
    bool submit_gascan_acquire(vise::NativeHandle ped, uint32_t ammo_quantity) noexcept;

} // namespace gascan
