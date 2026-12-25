#include "vehicle_refuel.hpp"
#include "gascan_inventory.hpp"
#include "prompt_ui.hpp"
#include "vehicle_fuel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

#include <chrono>

namespace gascan {

    namespace {

        constexpr float kPourRateLitersPerSec = 0.5f;
        constexpr float kDotVisibleRadiusM = 3.5f;
        constexpr float kInteractRadiusM = 1.4f;

        vise::Host g_host(nullptr);

        int32_t g_prompt_id = 0;
        bool g_was_pressed = false;
        vise::NativeHandle g_prompt_veh{};
        uint32_t g_prompt_revision = 0u;

        bool g_is_refueling = false;
        double g_refuel_elapsed = 0.0;
        double g_tracked_can_liters = -1.0;
        double g_ui_timer = 0.0;

        bool g_pending_give = false;
        uint32_t g_pending_give_ammo = 0;
        double g_pending_give_timer = 0.0;
        bool g_drop_after_give = false;
        double g_pending_drop_timer = 0.0;

        bool is_allowed_action_index(size_t idx) noexcept {
            // Camera look & zoom
            if (idx <= 12 || idx == 55 || idx == 112 || idx == 138 || (idx >= 140 && idx <= 145) || idx == 675) return true;
            // Basic movement (walk/sprint)
            if (idx == 48 || (idx >= 65 && idx <= 70)) return true;
            // Pause menu
            if (idx == 394 || idx == 395) return true;
            // Map & radar controls (open/close map, zoom, cursor, navigation, waypoint/marker)
            if ((idx >= 132 && idx <= 134) || idx == 362 || (idx >= 380 && idx <= 393)) return true;
            if ((idx >= 396 && idx <= 406) || (idx >= 412 && idx <= 424) || (idx >= 429 && idx <= 436)) return true;
            if (idx == 517 || idx == 519 || idx == 524 || idx == 526 || (idx >= 563 && idx <= 581)) return true;
            // Interaction prompts (to press STOP)
            if ((idx >= 19 && idx <= 22) || idx == 77 || idx == 101 || idx == 102) return true;
            if ((idx >= 147 && idx <= 153) || idx == 425 || idx == 427 || idx == 428) return true;
            if ((idx >= 528 && idx <= 548) || (idx >= 677 && idx <= 683) || (idx >= 701 && idx <= 704)) return true;
            return false;
        }

        bool is_ped_moving_or_interrupted(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
            if (inv.call<bool>(vise::natives::TASK::IS_PED_WALKING, ped)) return true;
            if (inv.call<bool>(vise::natives::TASK::IS_PED_RUNNING, ped)) return true;
            if (inv.call<bool>(vise::natives::TASK::IS_PED_SPRINTING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_JUMPING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_FALLING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_CLIMBING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_VAULTING, ped)) return true;
            return false;
        }

        void set_refuel_player_lock(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool lock) noexcept {
            constexpr int32_t kKeepCameraFlag = 256;
            inv.call<void>(vise::natives::PLAYER::SET_PLAYER_CONTROL, 0, !lock, lock ? kKeepCameraFlag : 0);

            if (!ped.valid()) return;
            if (inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0) return;

            if (!lock) {
                inv.call<void>(vise::natives::WEAPON::_ENABLE_WEAPON_SELECTION_FOR_PED, ped);
                return;
            }

            inv.call<void>(vise::natives::WEAPON::_DISABLE_WEAPON_SELECTION_FOR_PED, ped, true);
            inv.call<void>(vise::natives::PLAYER::DISABLE_PLAYER_FIRING, 0, true);

            const uintptr_t base = get_game_base();
            constexpr uintptr_t kRvaActionHashes = 0x06191240u;
            constexpr size_t kActionCount = 858u;
            if (base == 0u || !is_mem_readable(base + kRvaActionHashes, kActionCount * sizeof(uint32_t))) return;

            const auto* tbl = reinterpret_cast<const uint32_t*>(base + kRvaActionHashes);
            for (size_t i = 1; i < kActionCount; ++i) {
                if (is_allowed_action_index(i)) continue;
                uint32_t h = tbl[i];
                if (h != 0u) {
                    inv.call<void>(vise::natives::PAD::DISABLE_CONTROL_ACTION, 0, h, true);
                }
            }
        }

        void cleanup_prompt(const vise::game::NativeInvoker& inv) noexcept {
            if (g_is_refueling) {
                auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
                if (ped.valid()) {
                    inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                }
                set_refuel_player_lock(inv, ped, false);
            }
            destroy_prompt(inv, g_prompt_id);
            g_was_pressed = false;
            g_prompt_veh = {};
            g_is_refueling = false;
            g_tracked_can_liters = -1.0;
            g_ui_timer = 0.0;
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
            remove_and_queue_gascan(inv, ped, 1);
            g_drop_after_give = true;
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
                    g_is_refueling = false;
                    g_tracked_can_liters = -1.0;
                    inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                    set_refuel_player_lock(inv, ped, false);
                    remove_and_queue_gascan(inv, ped, final_ammo);
                }
                return false;
            }

            out_can_interact = (dist_2d <= effective_interact_radius);

            if (g_is_refueling && !out_can_interact) {
                int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
                g_is_refueling = false;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                remove_and_queue_gascan(inv, ped, final_ammo);
            }

            return true;
        }

        bool sync_refuel_prompt(const vise::game::NativeInvoker& inv, vise::NativeHandle veh, vise::Vec3 cap_world, bool can_interact) noexcept {
            bool prompt_valid = (g_prompt_id != 0) && inv.call<bool>(vise::natives::PLAYER::IS_PLAYER_CONTROL_ON, g_prompt_id);
            uint32_t rev = get_overrides_revision();
            if (!prompt_valid || g_prompt_veh.lo != veh.lo || g_prompt_veh.hi != veh.hi || g_prompt_revision != rev) {
                cleanup_prompt(inv);
                g_prompt_id = create_world_prompt(inv, cap_world, "REFUEL VEHICLE");
                if (g_prompt_id == 0) return false;
                g_prompt_veh = veh;
                g_prompt_revision = rev;
            }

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
                auto t0 = std::chrono::high_resolution_clock::now();
                int32_t start_ammo = get_gascan_ammo_native(inv, ped);
                auto t1 = std::chrono::high_resolution_clock::now();

                if (start_ammo <= 10) {
                    set_interaction_text(inv, g_prompt_id, "GAS CAN EMPTY");
                    return;
                }
                g_tracked_can_liters = (static_cast<double>(start_ammo) / kGasCanMaxAmmo) * kGasCanCapacityLiters;
                g_is_refueling = true;
                g_ui_timer = 0.25;

                inv.call<void>(vise::natives::TASK::TASK_TURN_PED_TO_FACE_COORD, ped, cap_world, 250);
                inv.call<void>(vise::natives::PED::_SET_FORCED_FACING_COORDS, ped, cap_world);
                auto t2 = std::chrono::high_resolution_clock::now();

                set_refuel_player_lock(inv, ped, true);
                auto t3 = std::chrono::high_resolution_clock::now();

                char st_buf[180]{};
                std::snprintf(st_buf, sizeof(st_buf),
                    "[StartPerf] ammo=%.2f ms | turn_face=%.2f ms | lock=%.2f ms",
                    std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count(),
                    std::chrono::duration<double, std::milli>(t3 - t2).count());
                g_host.log(VISE_LOG_INFO, st_buf);

            }
            else {
                int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
                g_is_refueling = false;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                remove_and_queue_gascan(inv, ped, final_ammo);
                set_interaction_text(inv, g_prompt_id, "REFUEL VEHICLE");
            }
        }

        void process_active_refueling(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::NativeHandle veh,
            float lvl, float cap, double dt_sec) noexcept {
            if (!g_is_refueling) return;

            set_refuel_player_lock(inv, ped, true);

            g_refuel_elapsed += dt_sec;
            if (g_refuel_elapsed > 0.35 && is_ped_moving_or_interrupted(inv, ped)) {
                int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
                g_is_refueling = false;
                g_refuel_elapsed = 0.0;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                remove_and_queue_gascan(inv, ped, final_ammo);
                set_interaction_text(inv, g_prompt_id, "REFUEL VEHICLE");
                return;
            }

            if (g_tracked_can_liters <= 0.01) {
                g_is_refueling = false;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                set_interaction_text(inv, g_prompt_id, "GAS CAN EMPTY");
                drop_empty_gascan(inv, ped);
                return;
            }

            if (lvl >= (cap - 0.01f)) {
                int64_t final_ammo = static_cast<int64_t>(std::llround((g_tracked_can_liters / kGasCanCapacityLiters) * kGasCanMaxAmmo));
                g_is_refueling = false;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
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
                std::snprintf(label, sizeof(label), "STOP [%.1f/%.1f L | CAN %.1f L (%.1f%%)]", new_lvl, cap, g_tracked_can_liters, (g_tracked_can_liters / kGasCanCapacityLiters) * 100.0);
                set_interaction_text(inv, g_prompt_id, label);
            }
        }
    } // namespace

    void init_vehicle_refuel(vise::Host host) noexcept {
        g_host = host;
    }
    void tick_vehicle_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) {
        if (process_pending_gascan_actions(inv, ped, in_veh, dt_sec)) return;
        if (inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0) return;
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
        process_active_refueling(inv, ped, veh, lvl, cap, dt_sec);
    }
    void shutdown_vehicle_refuel(const vise::game::NativeInvoker& inv) noexcept {
        cleanup_prompt(inv);
        g_host = vise::Host(nullptr);
    }
} // namespace gascan