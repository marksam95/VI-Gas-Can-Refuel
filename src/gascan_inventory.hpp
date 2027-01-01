#pragma once

#include <vise_game.hpp>
#include <vise_natives.hpp>
#include <cstdint>

namespace gascan {

    constexpr uint32_t kGasCanWeaponHash = 0xA2FB1CAEu;
    constexpr uint32_t kGasCanAmmoItemHash = 0x7E2CAA45u;
    constexpr float kGasCanMaxAmmo = 1000.0f;

    void set_host(vise::Host host) noexcept;
    uintptr_t get_game_base() noexcept;
    bool is_mem_readable(uintptr_t addr, size_t len) noexcept;
    bool is_game_rva_valid(uintptr_t rva, size_t len) noexcept;
    bool is_mem_executable(uintptr_t addr, size_t len) noexcept;
    bool get_action_hash(size_t index, uint32_t& out_hash) noexcept;

    int32_t get_gascan_ammo_native(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept;
    enum class GasCanAcquireStatus : uint8_t {
        failed,
        pending,
        succeeded
    };
    GasCanAcquireStatus poll_gascan_inventory_ready(
        vise::NativeHandle ped) noexcept;
    GasCanAcquireStatus poll_gascan_acquire(
        vise::NativeHandle ped, uint32_t ammo_quantity) noexcept;
    bool submit_gascan_acquire(vise::NativeHandle ped, uint32_t ammo_quantity) noexcept;

} // namespace gascan
