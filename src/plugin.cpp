#include <vise_game.hpp>
#include <vise_natives.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>


namespace {

    constexpr uint32_t kGasCanWeaponHash = 0xA2FB1CAEu;
    constexpr uint32_t kGasCanAmmoItemHash = 0x7E2CAA45u;
    constexpr uint32_t kFuelCapBoneHash = 0xFA2741C9u;
    constexpr uint32_t kFuelTankBoneHash = 0x278DD8A3u;
    constexpr int32_t  kPromptDefinition = static_cast<int32_t>(0x86466347u);

    constexpr uint64_t kHashViseSetInteractionText = 0x5649534549505431ULL;

    // Verified 1.0.2.1 RVAs from VISE/plugins/vise-menu/src/scarlett_runtime.cpp
    constexpr uintptr_t kRvaPedResolve = 0x0526E340u;
    constexpr uintptr_t kRvaInventoryById = 0x004DD470u;
    constexpr uintptr_t kRvaWeaponTxSubmit = 0x02EE4C60u;
    constexpr uintptr_t kRvaWeaponInvalidTx = 0x0AB3CD80u;
    constexpr uintptr_t kRvaLocalPlayerInventory = 0x02EDE700u;

    constexpr float kGasCanCapacityLiters = 15.0f;
    constexpr float kGasCanMaxAmmo = 1000.0f;
    constexpr float kPourRateLitersPerSec = 0.5f;
    constexpr float kDotVisibleRadiusM = 3.5f;
    constexpr float kInteractRadiusM = 1.2f;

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

    struct FuelCapOverride {
        float outward_nudge = 0.0f;
        float offset_x = 0.0f;
        float offset_y = 0.0f;
        float offset_z = 0.0f;
    };

    std::unordered_map<uint64_t, FuelCapOverride> g_cap_overrides;
    std::unordered_map<std::string, FuelCapOverride> g_cap_name_overrides;
    std::filesystem::file_time_type g_overrides_last_write{};
    bool g_overrides_loaded_once = false;
    double g_overrides_poll_timer = 0.0;
    uint32_t g_overrides_revision = 0u;
    uint32_t g_prompt_revision = 0u;

    vise::Host g_host(nullptr);
    vise_handle_t g_tick{};
    uintptr_t g_image_base = 0;

    int32_t g_prompt_id = 0;
    bool g_was_pressed = false;
    vise::NativeHandle g_prompt_veh{};
    bool g_is_refueling = false;
    double g_tracked_can_liters = -1.0;
    double g_ui_timer = 0.0;

    bool g_pending_give = false;
    uint32_t g_pending_give_ammo = 0;
    double g_pending_give_timer = 0.0;
    bool g_drop_after_give = false;
    double g_pending_drop_timer = 0.0;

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

    void set_persistent_ammo_node(uintptr_t base, int64_t qty) noexcept {
        if (base == 0u || !is_mem_readable(base + kRvaLocalPlayerInventory, 8u)) return;
        __try {
            const auto get_local_inv = reinterpret_cast<uintptr_t(*)()>(base + kRvaLocalPlayerInventory);
            uintptr_t inv = get_local_inv();
            if (!inv || !is_mem_readable(inv, 0xE0u)) return;

            const auto* roots = reinterpret_cast<const uintptr_t*>(inv + 0x70u);
            for (int r = 0; r < 13; ++r) {
                if (auto* found = scan_inv_node_safe(roots[r], kGasCanAmmoItemHash, 0)) {
                    found->quantity = std::clamp<int64_t>(qty, 0, 1000);
                    return;
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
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

        // The engine adds req.ammo_quantity on top of the existing 0x7E2CAA45 node balance!
        // Setting node = 1 and req.ammo_quantity = (ammo_quantity - 1) yields 1 + (N - 1) = N
        // while keeping the node non-zero so the engine auto-equips the gas can in hand.
        uint32_t delta = (ammo_quantity > 1u) ? (ammo_quantity - 1u) : 1u;
        set_persistent_ammo_node(base, 1);
        bool ok = seh_submit_weapon_acquire(base, ped, kGasCanWeaponHash, delta, invalid_tx);
        return ok;
    }

    int32_t get_gascan_ammo_native(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
        uint32_t ammo_type = inv.call<uint32_t>(vise::natives::WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON, ped, kGasCanWeaponHash);
        if (ammo_type == 0u) {
            ammo_type = kGasCanAmmoItemHash;
        }
        int32_t qty = inv.call<int32_t>(vise::natives::WEAPON::GET_PED_AMMO_BY_TYPE, ped, ammo_type);
        return std::clamp<int32_t>(qty, 0, 1000);
    }

    void remove_and_queue_gascan(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, int64_t remaining_ammo) noexcept {
        uint32_t clamped = static_cast<uint32_t>(std::clamp<int64_t>(remaining_ammo, 0, 1000));

        alignas(16) vise::NativeHandle guid{};
        if (inv.call<bool>(vise::natives::WEAPON::_GET_CURRENT_PED_WEAPON_GUID, ped, &guid) &&
            (guid.lo != 0 || guid.hi != 0)) {
            inv.call<void>(vise::natives::WEAPON::_REMOVE_WEAPON_FROM_PED_BY_GUID, ped, &guid, false, static_cast<uint32_t>(0));
        }

        if (clamped > 0u) {
            g_pending_give = true;
            g_pending_give_ammo = clamped;
            g_pending_give_timer = 0.12;
        }
        else {
            g_pending_give = false;
            g_pending_give_ammo = 0u;
        }
    }

    void drop_empty_gascan(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
        // Replace with 1-ammo (0%) gas can via transaction so native ammo pool drops to 0%, then drop it!
        remove_and_queue_gascan(inv, ped, 1);
        g_drop_after_give = true;
    }

    vise::NativeHandle find_nearest_vehicle(const vise::game::NativeInvoker& inv) noexcept {
        auto last_veh = inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYERS_LAST_VEHICLE);
        if (last_veh.valid()) {
            return last_veh;
        }
        return {};
    }

    std::filesystem::path get_overrides_file_path() {
        HMODULE hMod = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(&get_overrides_file_path),
            &hMod
        );
        char path_buf[MAX_PATH]{};
        GetModuleFileNameA(hMod, path_buf, MAX_PATH);
        std::filesystem::path p(path_buf);
        return p.parent_path() / "GasCanRefuel_overrides.ini";
    }

    void poll_hot_reload_overrides(double dt_sec) {
        g_overrides_poll_timer += dt_sec;
        if (g_overrides_loaded_once && g_overrides_poll_timer < 1.0) {
            return;
        }
        g_overrides_poll_timer = 0.0;

        std::error_code ec;
        const auto file_path = get_overrides_file_path();

        if (!std::filesystem::exists(file_path, ec)) {
            if (!g_overrides_loaded_once) {
                std::ofstream out(file_path);
                if (out.is_open()) {
                    out << "# GasCanRefuel - Fuel cap position overrides (Hot-Reloadable)\n"
                        << "# Format: <model_hash> = <outward_m> [, <dx>, <dy>, <dz>]\n"
                        << "# Check vise.log for '[GasCanRefuel] Vehicle model: 0x...'\n";
                }
                g_overrides_loaded_once = true;
            }
            return;
        }

        auto write_time = std::filesystem::last_write_time(file_path, ec);
        if (ec || (g_overrides_loaded_once && write_time == g_overrides_last_write)) {
            return;
        }

        std::ifstream in(file_path);
        if (!in.is_open()) return;

        std::unordered_map<uint64_t, FuelCapOverride> parsed_hashes;
        std::unordered_map<std::string, FuelCapOverride> parsed_names;
        std::string line;
        while (std::getline(in, line)) {
            auto comment_pos = line.find_first_of("#;");
            if (comment_pos != std::string::npos) line.erase(comment_pos);

            auto eq_pos = line.find('=');
            if (eq_pos == std::string::npos) continue;

            std::string key_str = line.substr(0, eq_pos);
            std::string val_str = line.substr(eq_pos + 1);

            auto trim = [](std::string& s) {
                size_t a = s.find_first_not_of(" \t\r\n");
                size_t b = s.find_last_not_of(" \t\r\n");
                s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
                };
            trim(key_str);
            trim(val_str);
            if (key_str.empty() || val_str.empty()) continue;

            FuelCapOverride ov{};
            std::replace(val_str.begin(), val_str.end(), ',', ' ');
            std::istringstream iss(val_str);
            if (!(iss >> ov.outward_nudge)) continue;
            if (iss >> ov.offset_x) {
                iss >> ov.offset_y >> ov.offset_z;
            }

            if (key_str.size() > 2 && key_str[0] == '0' && (key_str[1] == 'x' || key_str[1] == 'X')) {
                try {
                    uint64_t model_hash = std::stoull(key_str, nullptr, 16);
                    if (model_hash != 0u) {
                        parsed_hashes[model_hash] = ov;
                    }
                }
                catch (...) {}
            }
            else {
                for (char& c : key_str) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                parsed_names[key_str] = ov;
            }
        }

        g_cap_overrides = std::move(parsed_hashes);
        g_cap_name_overrides = std::move(parsed_names);
        g_overrides_last_write = write_time;
        g_overrides_loaded_once = true;
        ++g_overrides_revision;

        char msg[128]{};
        std::snprintf(msg, sizeof(msg), "[GasCanRefuel] Reloaded %zu vehicle cap override(s).",
            g_cap_overrides.size() + g_cap_name_overrides.size());
        g_host.log(VISE_LOG_INFO, msg);
    }

    bool get_fuel_cap_location(const vise::game::NativeInvoker& inv, vise::NativeHandle veh,
        vise::Vec3& out_world, vise::Vec3& out_local) noexcept {
        int32_t bone_idx = inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME, veh, kFuelCapBoneHash);
        if (bone_idx == -1) {
            bone_idx = inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME, veh, kFuelTankBoneHash);
        }
        if (bone_idx == -1) return false;

        out_world = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE, veh, bone_idx);
        auto vpos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, veh, true);
        auto rvec = inv.call<vise::Vec3>(vise::natives::ENTITY::_GET_ENTITY_RIGHT_VECTOR, veh);
        auto fvec = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_FORWARD_VECTOR, veh);

        vise::Vec3 uvec{
            rvec.y * fvec.z - rvec.z * fvec.y,
            rvec.z * fvec.x - rvec.x * fvec.z,
            rvec.x * fvec.y - rvec.y * fvec.x
        };

        float dx = out_world.x - vpos.x;
        float dy = out_world.y - vpos.y;
        float dz = out_world.z - vpos.z;

        out_local.x = dx * rvec.x + dy * rvec.y + dz * rvec.z;
        out_local.y = dx * fvec.x + dy * fvec.y + dz * fvec.z;
        out_local.z = dx * uvec.x + dy * uvec.y + dz * uvec.z;

        // Convert any name-based entries from GasCanRefuel_overrides.ini into model hashes
        if (!g_cap_name_overrides.empty()) {
            for (const auto& [name, ov] : g_cap_name_overrides) {
                uint64_t h = inv.call<uint64_t>(vise::natives::MISC::GET_HASH_KEY, name.c_str());
                if (h != 0u) {
                    g_cap_overrides[h] = ov;
                }
            }
            g_cap_name_overrides.clear();
        }

        uint64_t model = inv.call<uint64_t>(vise::natives::ENTITY::GET_ENTITY_MODEL, veh);

        // Log each unique vehicle model hash once
        static uint64_t s_last_logged_model = 0u;
        if (model != 0u && model != s_last_logged_model) {
            s_last_logged_model = model;
            uint32_t label_hash = inv.call<uint32_t>(vise::natives::VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL, model);
            char buf[160]{};
            std::snprintf(buf, sizeof(buf), "[GasCanRefuel] Vehicle model: 0x%016llX (label=0x%08X)",
                static_cast<unsigned long long>(model), label_hash);
            g_host.log(VISE_LOG_INFO, buf);
        }

        // Apply custom offset ONLY if this model is listed in GasCanRefuel_overrides.ini
        auto it = g_cap_overrides.find(model);
        if (it != g_cap_overrides.end()) {
            const FuelCapOverride& ov = it->second;
            float horiz_len = std::hypot(out_local.x, out_local.y);
            if (horiz_len > 0.05f && std::abs(ov.outward_nudge) > 0.0001f) {
                float scale = (horiz_len + ov.outward_nudge) / horiz_len;
                out_local.x *= scale;
                out_local.y *= scale;
            }
            out_local.x += ov.offset_x;
            out_local.y += ov.offset_y;
            out_local.z += ov.offset_z;

            out_world.x = vpos.x + out_local.x * rvec.x + out_local.y * fvec.x + out_local.z * uvec.x;
            out_world.y = vpos.y + out_local.x * rvec.y + out_local.y * fvec.y + out_local.z * uvec.y;
            out_world.z = vpos.z + out_local.x * rvec.z + out_local.y * fvec.z + out_local.z * uvec.z;
        }

        return true;
    }

    void set_interaction_text(const vise::game::NativeInvoker& inv, int32_t id, const char* text) noexcept {
        if (id == 0 || !text) return;
        vise::NativeCall nc{};
        nc.push_i32(id);
        nc.push_u64(reinterpret_cast<uint64_t>(text));
        inv.call_raw(kHashViseSetInteractionText, nc);
    }

    int32_t create_world_prompt(const vise::game::NativeInvoker& inv, vise::Vec3 world_pos, const char* text) noexcept {
        vise::NativeHandle null_ent{};
        vise::Vec3 zero{ 0.0f, 0.0f, 0.0f };

        int32_t id = inv.call<int32_t>(
            vise::natives::PLAYER::_REGISTER_STANDALONE_INTERACTION,
            kPromptDefinition, world_pos, null_ent, zero, false, false, 0, false
        );
        if (id == 0) return 0;

        set_interaction_text(inv, id, text);
        inv.call<void>(vise::natives::PLAYER::_GRANT_INTERACTION, id);
        return id;
    }

    void cleanup_prompt(const vise::game::NativeInvoker& inv) noexcept {
        if (g_prompt_id != 0 && inv.ready()) {
            if (inv.call<bool>(vise::natives::PLAYER::IS_PLAYER_CONTROL_ON, g_prompt_id)) {
                inv.call<void>(vise::natives::PLAYER::_UNREGISTER_STANDALONE_INTERACTION, g_prompt_id);
            }
        }
        g_prompt_id = 0;
        g_was_pressed = false;
        g_prompt_veh = {};
        g_is_refueling = false;
        g_tracked_can_liters = -1.0;
        g_ui_timer = 0.0;
    }

    bool seh_array_contains_tag(uintptr_t arr, uint32_t target_tag) noexcept {
        __try {
            const uint32_t count = *reinterpret_cast<const uint32_t*>(arr + 0x08u);
            const uint32_t cap = *reinterpret_cast<const uint32_t*>(arr + 0x0Cu);
            const uint32_t stride = *reinterpret_cast<const uint32_t*>(arr + 0x10u);

            if (count == 0u || count > cap || count > 256u || stride != sizeof(uint32_t) ||
                !is_mem_readable(arr + 0x28u, static_cast<size_t>(count) * sizeof(uint32_t))) {
                return false;
            }

            const auto* hashes = reinterpret_cast<const uint32_t*>(arr + 0x28u);
            for (uint32_t i = 0u; i < count; ++i) {
                if (hashes[i] == target_tag) {
                    return true;
                }
            }
            return false;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool is_electric_vehicle(const vise::game::NativeInvoker& inv, vise::NativeHandle veh) noexcept {
        static vise::NativeHandle s_cached_veh{};
        static bool s_cached_result = false;

        if (s_cached_veh.lo == veh.lo && s_cached_veh.hi == veh.hi) {
            return s_cached_result;
        }

        constexpr uint32_t kElectricTagHash = 0xFA032743u;
        alignas(16) uint64_t buf[8]{};
        inv.call<void>(vise::natives::VEHICLE::_GET_ALL_VEHICLE_TAGS, veh, buf);

        const uintptr_t arr = static_cast<uintptr_t>(buf[0]);
        bool is_elec = (arr >= 0x10000u && is_mem_readable(arr, 0x30u))
            ? seh_array_contains_tag(arr, kElectricTagHash)
            : false;

        s_cached_veh = veh;
        s_cached_result = is_elec;
        return is_elec;
    }

    bool process_pending_gascan_actions(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) noexcept {
        if (g_pending_give) {
            if (in_veh) {
                g_pending_give = false;
                g_pending_give_ammo = 0u;
            }
            else {
                g_pending_give_timer -= dt_sec;
                if (g_pending_give_timer <= 0.0) {
                    uint32_t qty = g_pending_give_ammo;
                    g_pending_give = false;
                    g_pending_give_ammo = 0u;
                    bool ok = submit_gascan_acquire(ped, qty);
                    if (ok && g_drop_after_give) {
                        g_drop_after_give = false;
                        g_pending_drop_timer = 0.15;
                    }
                    char log_buf[128]{};
                    std::snprintf(log_buf, sizeof(log_buf), "[GasCanRefuel] submit_gascan_acquire(ammo=%u) -> %s", qty, ok ? "OK" : "FAILED");
                    g_host.log(VISE_LOG_INFO, log_buf);
                }
            }
            return true;
        }

        if (g_pending_drop_timer > 0.0) {
            g_pending_drop_timer -= dt_sec;
            if (g_pending_drop_timer <= 0.0) {
                g_pending_drop_timer = 0.0;
                inv.call<vise::NativeHandle>(vise::natives::WEAPON::MAKE_PED_DROP_WEAPON, ped, true, static_cast<int32_t>(0), false, false);
            }
            return true;
        }

        return false;
    }

    bool resolve_refuel_context(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh,
        vise::NativeHandle& out_veh, vise::Vec3& out_cap_world, bool& out_can_interact, float& out_lvl, float& out_cap) {
        out_can_interact = false;
        uint32_t weapon = inv.call<uint32_t>(vise::natives::WEAPON::GET_SELECTED_PED_WEAPON, ped);
        if (in_veh || (!g_is_refueling && weapon != kGasCanWeaponHash)) return false;

        out_veh = find_nearest_vehicle(inv);
        if (!out_veh.valid()) return false;

        inv.call<void>(vise::natives::VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL, out_veh, &out_cap, &out_lvl);
        if (out_cap <= 0.1f || is_electric_vehicle(inv, out_veh)) return false;

        vise::Vec3 cap_local{};
        if (!get_fuel_cap_location(inv, out_veh, out_cap_world, cap_local)) return false;

        auto ped_pos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
        float dist_2d = std::hypot(ped_pos.x - out_cap_world.x, ped_pos.y - out_cap_world.y);
        float vertical_diff = std::max(0.0f, out_cap_world.z - ped_pos.z);
        float height_bonus = std::min(1.2f, vertical_diff * 0.50f);

        float effective_dot_radius = kDotVisibleRadiusM + height_bonus;
        float effective_interact_radius = kInteractRadiusM + height_bonus;

        if (dist_2d > effective_dot_radius) {
            if (g_is_refueling) {
                int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
                remove_and_queue_gascan(inv, ped, final_ammo);
            }
            return false;
        }

        out_can_interact = (dist_2d <= effective_interact_radius);

        // If the player walks outside the close interact radius while pouring, stop refueling
        if (g_is_refueling && !out_can_interact) {
            int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
            g_is_refueling = false;
            g_tracked_can_liters = -1.0;
            remove_and_queue_gascan(inv, ped, final_ammo);
        }

        return true;
    }

    bool sync_refuel_prompt(const vise::game::NativeInvoker& inv, vise::NativeHandle veh, vise::Vec3 cap_world, bool can_interact) noexcept {
        bool prompt_valid = (g_prompt_id != 0) && inv.call<bool>(vise::natives::PLAYER::IS_PLAYER_CONTROL_ON, g_prompt_id);
        if (!prompt_valid || g_prompt_veh.lo != veh.lo || g_prompt_veh.hi != veh.hi || g_prompt_revision != g_overrides_revision) {
            cleanup_prompt(inv);
            g_prompt_id = create_world_prompt(inv, cap_world, "REFUEL VEHICLE");
            if (g_prompt_id == 0) return false;
            g_prompt_veh = veh;
            g_prompt_revision = g_overrides_revision;
        }

        // Keep the native interact radius tiny (0.01m) while out of close range so only the dot shows,
        // then expand it to 2.5m once inside effective_interact_radius!
        float native_range = can_interact ? 2.5f : 0.01f;
        inv.call<void>(vise::natives::PLAYER::_SET_PLAYER_ACTION_PROMPT_INTERACT_DISTANCE, g_prompt_id, native_range);
        return true;
    }

    void handle_prompt_toggle(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::Vec3 cap_world,
        bool can_interact, float lvl, float cap) noexcept {
        bool completed = inv.call<bool>(vise::natives::PLAYER::_GET_HAS_INTERACTION_BEEN_COMPLETED, g_prompt_id);
        bool just_pressed = completed && !g_was_pressed;
        g_was_pressed = completed;
        if (!just_pressed || !can_interact) return;

        if (!g_is_refueling) {
            if (lvl >= (cap - 0.05f)) {
                set_interaction_text(inv, g_prompt_id, "TANK FULL");
                return;
            }
            int32_t start_ammo = get_gascan_ammo_native(inv, ped);
            if (start_ammo <= 10) {
                set_interaction_text(inv, g_prompt_id, "GAS CAN EMPTY");
                return;
            }
            g_tracked_can_liters = (static_cast<double>(start_ammo) / kGasCanMaxAmmo) * kGasCanCapacityLiters;
            g_is_refueling = true;
            g_ui_timer = 0.25;
            inv.call<void>(vise::natives::TASK::TASK_TURN_PED_TO_FACE_COORD, ped, cap_world, 400);
        }
        else {
            int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
            g_is_refueling = false;
            g_tracked_can_liters = -1.0;
            remove_and_queue_gascan(inv, ped, final_ammo);
            set_interaction_text(inv, g_prompt_id, "REFUEL VEHICLE");
        }
    }

    void process_active_refueling(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::NativeHandle veh,
        float lvl, float cap, double dt_sec) noexcept {
        if (!g_is_refueling) return;

        if (g_tracked_can_liters <= 0.01) {
            g_is_refueling = false;
            g_tracked_can_liters = -1.0;
            set_interaction_text(inv, g_prompt_id, "GAS CAN EMPTY");
            drop_empty_gascan(inv, ped);
            return;
        }

        if (lvl >= (cap - 0.01f)) {
            int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
            g_is_refueling = false;
            g_tracked_can_liters = -1.0;
            remove_and_queue_gascan(inv, ped, final_ammo);
            set_interaction_text(inv, g_prompt_id, "TANK FULL");
            return;
        }

        double space_in_tank = static_cast<double>(cap - lvl);
        double poured = std::min({ static_cast<double>(kPourRateLitersPerSec) * dt_sec, space_in_tank, g_tracked_can_liters });

        float new_lvl = static_cast<float>(lvl + poured);
        float new_frac = std::clamp(new_lvl / cap, 0.0f, 1.0f);
        inv.call<void>(vise::natives::VEHICLE::_SET_PETROL_LEVEL_FRACTION, veh, new_frac);

        g_tracked_can_liters = std::max(0.0, g_tracked_can_liters - poured);

        g_ui_timer += dt_sec;
        if (g_ui_timer >= 0.25) {
            g_ui_timer = 0.0;
            char label[96]{};
            std::snprintf(label, sizeof(label), "STOP REFUELING (%.1f/%.1f L | CAN %.1f L)", new_lvl, cap, g_tracked_can_liters);
            set_interaction_text(inv, g_prompt_id, label);
        }
    }

    void VISE_CALL on_tick(void*, double dt_sec) {
        const vise::game::NativeInvoker inv(g_host);
        if (!inv.ready()) return;

        poll_hot_reload_overrides(dt_sec);

        auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
        if (!ped.valid()) return;

        bool in_veh = inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, ped, false);
        if (process_pending_gascan_actions(inv, ped, in_veh, dt_sec)) return;

        vise::NativeHandle veh{};
        vise::Vec3 cap_world{};
        bool can_interact = false;
        float lvl = 0.0f, cap = 0.0f;
        if (!resolve_refuel_context(inv, ped, in_veh, veh, cap_world, can_interact, lvl, cap)) {
            cleanup_prompt(inv);
            return;
        }

        if (!sync_refuel_prompt(inv, veh, cap_world, can_interact)) return;

        handle_prompt_toggle(inv, ped, cap_world, can_interact, lvl, cap);
    }

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (auto st = api.check(); st != VISE_OK) return st;
    if (!api.has_capability("script_tick")) return VISE_ERR_NOT_SUPPORTED;
    if (auto st = vise::fill_info(info, "GasCanRefuel", "1.0.0", "Author"); st != VISE_OK) return st;
    if (auto st = api.register_tick(&on_tick, nullptr, &g_tick); st != VISE_OK) return st;

    g_host = api;
    g_host.log(VISE_LOG_INFO, "[GasCanRefuel] C++ ASI plugin loaded (WeaponAcquireRequest tx).");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host) return;
    const vise::game::NativeInvoker inv(g_host);
    cleanup_prompt(inv);
    g_host.unregister_tick(g_tick);
    g_host = vise::Host(nullptr);
}
