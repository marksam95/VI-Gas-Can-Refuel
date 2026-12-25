#include "gascan_inventory.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cstddef>

namespace gascan {

    namespace {

        // Verified 1.0.2.1 RVAs from VISE/plugins/vise-menu/src/scarlett_runtime.cpp
        constexpr uintptr_t kRvaPedResolve = 0x0526E340u;
        constexpr uintptr_t kRvaInventoryById = 0x004DD470u;
        constexpr uintptr_t kRvaWeaponTxSubmit = 0x02EE4C60u;
        constexpr uintptr_t kRvaWeaponInvalidTx = 0x0AB3CD80u;
        constexpr uintptr_t kRvaLocalPlayerInventory = 0x02EDE700u;

        struct InventoryItemLayout {
            uint8_t pad[0x18];
            int64_t quantity;
        };
        static_assert(offsetof(InventoryItemLayout, quantity) == 0x18);

        struct alignas(16) WeaponAcquireRequest {
            uint8_t reserved[0x28];
            uint64_t slot_override;
            uint8_t context[0x34];
            uint32_t weapon_key;
            uint32_t source_context;
            uint32_t source_inventory;
            uint32_t reason;
            uint32_t ammo_quantity;
            uint32_t slot_key;
            uint32_t reserved_after_slot;
            uint8_t flags[8];
            uint8_t pad_tail[8];
        };
        static_assert(offsetof(WeaponAcquireRequest, weapon_key) == 0x64);
        static_assert(offsetof(WeaponAcquireRequest, reason) == 0x70);
        static_assert(offsetof(WeaponAcquireRequest, ammo_quantity) == 0x74);
        static_assert(offsetof(WeaponAcquireRequest, flags) == 0x80);
        static_assert(sizeof(WeaponAcquireRequest) == 0x90);

        vise::Host g_host(nullptr);
        uintptr_t g_image_base = 0;

        InventoryItemLayout* scan_inv_node_safe(uintptr_t node, uint32_t target_hash, int depth) noexcept {
            if (!node || depth > 5 || !is_mem_readable(node, 0x48u)) return nullptr;

            uintptr_t p_info = *reinterpret_cast<const uintptr_t*>(node + 0x38u);
            if (p_info && is_mem_readable(p_info, 0x10u)) {
                uint32_t hash = *reinterpret_cast<const uint32_t*>(p_info + 0x08u);
                if (hash == target_hash) {
                    return reinterpret_cast<InventoryItemLayout*>(node);
                }
            }

            uintptr_t children = *reinterpret_cast<const uintptr_t*>(node + 0x08u);
            uint16_t count = *reinterpret_cast<const uint16_t*>(node + 0x10u);
            if (children && count > 0 && count <= 512 && is_mem_readable(children, static_cast<size_t>(count) * 8u)) {
                const auto* arr = reinterpret_cast<const uintptr_t*>(children);
                for (uint16_t i = 0; i < count; ++i) {
                    if (auto* found = scan_inv_node_safe(arr[i], target_hash, depth + 1)) {
                        return found;
                    }
                }
            }
            return nullptr;
        }

        InventoryItemLayout* g_cached_ammo_node = nullptr;

        void set_persistent_ammo_node(uintptr_t base, int64_t qty) noexcept {
            if (base == 0u) return;
            __try {
                // Fast-path: check cached node pointer first (0 tree traversal, 0 VirtualQuery calls)
                if (g_cached_ammo_node != nullptr) {
                    uintptr_t node_addr = reinterpret_cast<uintptr_t>(g_cached_ammo_node);
                    uintptr_t p_info = *reinterpret_cast<const uintptr_t*>(node_addr + 0x38u);
                    if (p_info > 0x10000u && *reinterpret_cast<const uint32_t*>(p_info + 0x08u) == kGasCanAmmoItemHash) {
                        g_cached_ammo_node->quantity = std::clamp<int64_t>(qty, 0, 1000);
                        return;
                    }
                    g_cached_ammo_node = nullptr;
                }

                if (!is_mem_readable(base + kRvaLocalPlayerInventory, 8u)) return;
                const auto get_local_inv = reinterpret_cast<uintptr_t(*)()>(base + kRvaLocalPlayerInventory);
                uintptr_t inv = get_local_inv();
                if (!inv || !is_mem_readable(inv, 0xE0u)) return;

                const auto* roots = reinterpret_cast<const uintptr_t*>(inv + 0x70u);
                for (int r = 0; r < 13; ++r) {
                    if (auto* found = scan_inv_node_safe(roots[r], kGasCanAmmoItemHash, 0)) {
                        g_cached_ammo_node = found;
                        found->quantity = std::clamp<int64_t>(qty, 0, 1000);
                        return;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                g_cached_ammo_node = nullptr;
            }
        }

        bool seh_submit_weapon_acquire(uintptr_t base,
            vise::NativeHandle ped,
            uint32_t weapon_key,
            uint32_t ammo_quantity,
            uint32_t invalid_tx) noexcept {
            alignas(16) vise::NativeHandle ped_copy = ped;
            WeaponAcquireRequest req{};
            req.slot_override = 0x100000001ULL;
            req.weapon_key = weapon_key;
            req.reason = 0xE5191663u;
            req.ammo_quantity = ammo_quantity;
            req.slot_key = 0xA1212100u;

            alignas(16) uint64_t empty_callback[13]{};
            uint32_t tx = invalid_tx;
            __try {
                const auto resolve_ped =
                    reinterpret_cast<void* (*)(const vise::NativeHandle*)>(base + kRvaPedResolve);
                const auto get_inv = reinterpret_cast<void* (*)(uint32_t)>(base + kRvaInventoryById);
                const uintptr_t entity = reinterpret_cast<uintptr_t>(resolve_ped(&ped_copy));
                if (entity == 0u || !is_mem_readable(entity + 0x9Cu, 4u)) {
                    return false;
                }
                const uint32_t entity_id = *reinterpret_cast<const uint32_t*>(entity + 0x9Cu);
                const uintptr_t inv = reinterpret_cast<uintptr_t>(get_inv(entity_id));
                if (inv == 0u) {
                    return false;
                }
                const auto submit =
                    reinterpret_cast<void (*)(void*, uint32_t*, WeaponAcquireRequest*, void*)>(
                        base + kRvaWeaponTxSubmit);
                submit(reinterpret_cast<void*>(inv + 0x190u), &tx, &req, empty_callback);
                return tx != invalid_tx;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

    } // namespace

    void set_host(vise::Host host) noexcept {
        g_host = host;
        g_image_base = 0;
        g_cached_ammo_node = nullptr;
    }

    uintptr_t get_game_base() noexcept {
        if (g_image_base != 0) return g_image_base;
        if (g_host.get() && g_host.get()->target_image) {
            vise_target_image_info_v1 info{};
            info.size = sizeof(info);
            if (g_host.get()->target_image(g_host.get()->ctx, &info) == VISE_OK && info.base_address != 0) {
                g_image_base = static_cast<uintptr_t>(info.base_address);
            }
        }
        return g_image_base;
    }

    bool is_mem_readable(uintptr_t addr, size_t len) noexcept {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
        return (addr + len) <= (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
    }

    int32_t get_gascan_ammo_native(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
        uint32_t ammo_type = inv.call<uint32_t>(vise::natives::WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON, ped, kGasCanWeaponHash);
        if (ammo_type == 0u) {
            ammo_type = kGasCanAmmoItemHash;
        }
        int32_t qty = inv.call<int32_t>(vise::natives::WEAPON::GET_PED_AMMO_BY_TYPE, ped, ammo_type);
        return std::clamp<int32_t>(qty, 0, 1000);
    }

    bool submit_gascan_acquire(vise::NativeHandle ped, uint32_t ammo_quantity) noexcept {
        const uintptr_t base = get_game_base();
        if (base == 0u || !ped.valid() || !is_mem_readable(base + kRvaWeaponInvalidTx, 4u)) {
            return false;
        }
        uint32_t invalid_tx = 0u;
        __try {
            invalid_tx = *reinterpret_cast<const uint32_t*>(base + kRvaWeaponInvalidTx);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }

        uint32_t delta = (ammo_quantity > 1u) ? (ammo_quantity - 1u) : 1u;
        set_persistent_ammo_node(base, 1);
        return seh_submit_weapon_acquire(base, ped, kGasCanWeaponHash, delta, invalid_tx);
    }

} // namespace gascan
