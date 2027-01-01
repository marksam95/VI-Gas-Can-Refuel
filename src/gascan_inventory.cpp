#include "gascan_inventory.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>

namespace gascan {

    namespace {

        // Verified 1.0.2.1 RVAs from VISE/plugins/vise-menu/src/scarlett_runtime.cpp
        constexpr uintptr_t kRvaPedResolve = 0x0526E340u;
        constexpr uintptr_t kRvaInventoryById = 0x004DD470u;
        constexpr uintptr_t kRvaWeaponTxSubmit = 0x02EE4C60u;
        constexpr uintptr_t kRvaWeaponInvalidTx = 0x0AB3CD80u;
        constexpr uintptr_t kRvaLocalPlayerInventory = 0x02EDE700u;
        constexpr uintptr_t kRvaActionHashes = 0x06191240u;
        constexpr size_t kActionCount = 858u;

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
        uint64_t g_image_size = 0;
        std::array<uint32_t, kActionCount> g_action_hashes{};
        bool g_action_hashes_loaded = false;
        uintptr_t g_cached_ammo_node = 0;
        uintptr_t g_cached_ammo_info = 0;
        vise::NativeHandle g_cached_ammo_ped{};


        class StageTimer {
        public:
            explicit StageTimer(const char* name) noexcept : name_(name) {
                QueryPerformanceCounter(&started_);
            }

            ~StageTimer() noexcept {
                LARGE_INTEGER finished{};
                LARGE_INTEGER frequency{};
                QueryPerformanceCounter(&finished);
                QueryPerformanceFrequency(&frequency);
                if (frequency.QuadPart == 0) return;
                const uint64_t micros = static_cast<uint64_t>(
                    (finished.QuadPart - started_.QuadPart) *
                    1000000 / frequency.QuadPart);
                if (micros < 16000u) return;
                char message[128]{};
                std::snprintf(message, sizeof(message),
                    "[GasCanRefuel][perf] %s=%llu us", name_,
                    static_cast<unsigned long long>(micros));
                g_host.log(VISE_LOG_WARN, message);
            }

        private:
            const char* name_ = nullptr;
            LARGE_INTEGER started_{};
        };

        template <typename T>
        bool try_read_memory(uintptr_t address, T& value) noexcept {
            if (!is_mem_readable(address, sizeof(T))) return false;
            __try {
                std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        template <typename T>
        bool try_read_engine_memory(uintptr_t address, T& value) noexcept {
            if (address <= 0x10000u) return false;
            __try {
                std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        template <typename T>
        bool try_write_engine_memory(uintptr_t address, T value) noexcept {
            if (address <= 0x10000u) return false;
            __try {
                std::memcpy(
                    reinterpret_cast<void*>(address), &value, sizeof(T));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool cached_ammo_node_valid(uintptr_t& out_node) noexcept {
            if (g_cached_ammo_node == 0u || g_cached_ammo_info == 0u)
                return false;

            uintptr_t info = 0;
            uint32_t hash = 0;
            __try {
                std::memcpy(&info, reinterpret_cast<const void*>(
                    g_cached_ammo_node + 0x38u), sizeof(info));
                if (info != g_cached_ammo_info) return false;
                std::memcpy(&hash, reinterpret_cast<const void*>(
                    info + 0x08u), sizeof(hash));
                if (hash != kGasCanAmmoItemHash) return false;
                out_node = g_cached_ammo_node;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t scan_inventory_node(
            uintptr_t node, uint8_t depth, size_t& remaining_visits) noexcept {
            if (node <= 0x10000u || depth > 5u ||
                remaining_visits == 0u) {
                return 0;
            }
            --remaining_visits;

            uintptr_t info = 0;
            uintptr_t children = 0;
            uint16_t count = 0;
            if (!try_read_engine_memory(node + 0x38u, info) ||
                !try_read_engine_memory(node + 0x08u, children) ||
                !try_read_engine_memory(node + 0x10u, count)) {
                return 0;
            }

            uint32_t hash = 0;
            if (info > 0x10000u &&
                try_read_engine_memory(info + 0x08u, hash) &&
                hash == kGasCanAmmoItemHash) {
                g_cached_ammo_node = node;
                g_cached_ammo_info = info;
                return node;
            }

            if (depth >= 5u || children == 0u ||
                count == 0u || count > 512u) {
                return 0;
            }

            for (uint16_t i = 0; i < count; ++i) {
                uintptr_t child = 0;
                if (!try_read_engine_memory(
                        children + static_cast<size_t>(i) * sizeof(uintptr_t),
                        child)) {
                    continue;
                }
                if (const uintptr_t found = scan_inventory_node(
                        child, static_cast<uint8_t>(depth + 1u),
                        remaining_visits);
                    found != 0u) {
                    return found;
                }
                if (remaining_visits == 0u) return 0;
            }
            return 0;
        }

        uintptr_t find_ammo_node(
            uintptr_t base, uintptr_t& out_node) noexcept {
            uintptr_t cached = 0;
            if (cached_ammo_node_valid(cached)) {
                out_node = cached;
                return cached;
            }
            g_cached_ammo_node = 0;
            g_cached_ammo_info = 0;
            g_cached_ammo_ped = {};

            if (!is_game_rva_valid(kRvaLocalPlayerInventory, 8u) ||
                !is_mem_executable(
                    base + kRvaLocalPlayerInventory, 1u)) {
                return 0;
            }

            uintptr_t inventory = 0;
            __try {
                const auto get_local_inv =
                    reinterpret_cast<uintptr_t(*)()>(
                        base + kRvaLocalPlayerInventory);
                inventory = get_local_inv();
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
            if (inventory <= 0x10000u) return 0;

            size_t remaining_visits = 4096u;
            for (int root_index = 0; root_index < 13; ++root_index) {
                uintptr_t root = 0;
                if (!try_read_engine_memory(
                        inventory + 0x70u +
                        static_cast<size_t>(root_index) * sizeof(uintptr_t),
                        root)) {
                    continue;
                }
                if (const uintptr_t found =
                        scan_inventory_node(root, 0u, remaining_visits);
                    found != 0u) {
                    out_node = found;
                    return found;
                }
                if (remaining_visits == 0u) break;
            }
            return 0;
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
                if (!is_game_rva_valid(kRvaPedResolve, 1u) ||
                    !is_game_rva_valid(kRvaInventoryById, 1u) ||
                    !is_game_rva_valid(kRvaWeaponTxSubmit, 1u) ||
                    !is_mem_executable(base + kRvaPedResolve, 1u) ||
                    !is_mem_executable(base + kRvaInventoryById, 1u) ||
                    !is_mem_executable(base + kRvaWeaponTxSubmit, 1u)) {
                    return false;
                }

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
        g_image_size = 0;
        g_action_hashes.fill(0u);
        g_action_hashes_loaded = false;
        g_cached_ammo_node = 0;
        g_cached_ammo_info = 0;
    }

    uintptr_t get_game_base() noexcept {
        if (g_image_base != 0) return g_image_base;
        if (g_host.get() && g_host.get()->target_image) {
            vise_target_image_info_v1 info{};
            info.size = sizeof(info);
            if (g_host.get()->target_image(g_host.get()->ctx, &info) == VISE_OK && info.base_address != 0) {
                g_image_base = static_cast<uintptr_t>(info.base_address);
                g_image_size = info.image_size;
            }
        }
        return g_image_base;
    }

    bool is_mem_readable(uintptr_t addr, size_t len) noexcept {
        if (addr == 0u || len == 0u ||
            len > std::numeric_limits<uintptr_t>::max() - addr) {
            return false;
        }

        const uintptr_t end = addr + len;
        uintptr_t current = addr;
        while (current < end) {
            MEMORY_BASIC_INFORMATION mbi{};
            constexpr DWORD kReadableFlags =
                PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                PAGE_EXECUTE_WRITECOPY;
            if (!VirtualQuery(reinterpret_cast<const void*>(current), &mbi, sizeof(mbi)) ||
                mbi.State != MEM_COMMIT ||
                (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) ||
                (mbi.Protect & kReadableFlags) == 0) {
                return false;
            }

            const uintptr_t region_end =
                reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            if (region_end <= current) return false;
            current = (std::min)(end, region_end);
        }
        return true;
    }

    bool is_mem_executable(uintptr_t addr, size_t len) noexcept {
        if (!is_mem_readable(addr, len)) return false;
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi))) return false;
        constexpr DWORD kExecuteFlags =
            PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        return (mbi.Protect & kExecuteFlags) != 0;
    }

    bool is_game_rva_valid(uintptr_t rva, size_t len) noexcept {
        if (get_game_base() == 0u || rva > g_image_size ||
            len > g_image_size - rva) {
            return false;
        }
        return true;
    }

    bool get_action_hash(size_t index, uint32_t& out_hash) noexcept {
        if (index >= kActionCount) return false;
        const uintptr_t base = get_game_base();
        if (base == 0u || !is_game_rva_valid(kRvaActionHashes,
                kActionCount * sizeof(uint32_t))) {
            return false;
        }
        if (!g_action_hashes_loaded) {
            if (!is_mem_readable(base + kRvaActionHashes, g_action_hashes.size() *
                    sizeof(uint32_t))) {
                return false;
            }
            __try {
                std::memcpy(g_action_hashes.data(),
                    reinterpret_cast<const void*>(base + kRvaActionHashes),
                    g_action_hashes.size() * sizeof(uint32_t));
                g_action_hashes_loaded = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        out_hash = g_action_hashes[index];
        return true;
    }

    int32_t get_gascan_ammo_native(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
        if (!ped.valid()) return -1;
        const auto ammo_type_result = inv.try_call<uint32_t>(
            vise::natives::WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON, ped, kGasCanWeaponHash);
        if (!ammo_type_result) return -1;
        uint32_t ammo_type = *ammo_type_result;
        if (ammo_type == 0u) {
            ammo_type = kGasCanAmmoItemHash;
        }
        const auto qty = inv.try_call<int32_t>(
            vise::natives::WEAPON::GET_PED_AMMO_BY_TYPE, ped, ammo_type);
        return qty ? std::clamp<int32_t>(*qty, 0, 1000) : -1;
    }

    GasCanAcquireStatus poll_gascan_inventory_ready(
        vise::NativeHandle ped) noexcept {
        const uintptr_t base = get_game_base();
        if (base == 0u || !ped.valid())
            return GasCanAcquireStatus::failed;
        if (g_cached_ammo_ped != ped) {
            g_cached_ammo_ped = ped;
            g_cached_ammo_node = 0;
            g_cached_ammo_info = 0;
        }
        uintptr_t ammo_node = 0;
        (void)find_ammo_node(base, ammo_node);
        return GasCanAcquireStatus::succeeded;
    }

    GasCanAcquireStatus poll_gascan_acquire(
        vise::NativeHandle ped, uint32_t ammo_quantity) noexcept {
        const uintptr_t base = get_game_base();
        if (base == 0u || !ped.valid() ||
            !is_game_rva_valid(kRvaWeaponInvalidTx, 4u) ||
            !is_mem_readable(base + kRvaWeaponInvalidTx, 4u)) {
            return GasCanAcquireStatus::failed;
        }
        uint32_t invalid_tx = 0u;
        if (!try_read_memory(base + kRvaWeaponInvalidTx, invalid_tx)) {
            return GasCanAcquireStatus::failed;
        }

        const uint32_t clamped =
            std::clamp<uint32_t>(ammo_quantity, 1u, 1000u);
        const uint32_t delta =
            clamped > 1u ? clamped - 1u : 1u;

        if (g_cached_ammo_ped != ped) {
            g_cached_ammo_ped = ped;
            g_cached_ammo_node = 0;
            g_cached_ammo_info = 0;
        }

        uintptr_t ammo_node = 0;
        uintptr_t quantity_address = 0;
        int64_t previous_quantity = 0;
        bool quantity_prepared = false;
        if (cached_ammo_node_valid(ammo_node) ||
            find_ammo_node(base, ammo_node) != 0u) {
            quantity_address = ammo_node + 0x18u;
            if (try_read_engine_memory(
                    quantity_address, previous_quantity) &&
                try_write_engine_memory(
                    quantity_address, static_cast<int64_t>(1))) {
                quantity_prepared = true;
            }
            else {
                g_cached_ammo_node = 0;
                g_cached_ammo_info = 0;
            }
        }

        bool submitted = false;
        {
            StageTimer timer("weapon acquire");
            submitted = seh_submit_weapon_acquire(
                base, ped, kGasCanWeaponHash, delta, invalid_tx);
        }
        if (submitted) {
            return GasCanAcquireStatus::succeeded;
        }
        if (quantity_prepared) {
            (void)try_write_engine_memory(
                quantity_address, previous_quantity);
        }
        return GasCanAcquireStatus::failed;
    }

    bool submit_gascan_acquire(
        vise::NativeHandle ped, uint32_t ammo_quantity) noexcept {
        return poll_gascan_acquire(ped, ammo_quantity) ==
            GasCanAcquireStatus::succeeded;
    }

} // namespace gascan
