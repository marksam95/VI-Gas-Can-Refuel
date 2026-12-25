#include "vehicle_refuel.hpp"
#include "gascan_inventory.hpp"
#include "prompt_ui.hpp"
#include "vehicle_fuel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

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
        double g_tracked_can_liters = -1.0;
        double g_ui_timer = 0.0;

        bool g_pending_give = false;
        uint32_t g_pending_give_ammo = 0;
        double g_pending_give_timer = 0.0;
        bool g_drop_after_give = false;
        double g_pending_drop_timer = 0.0;

        void cleanup_prompt(const vise::game::NativeInvoker& inv) noexcept {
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
                    remove_and_queue_gascan(inv, ped, final_ammo);
                }
                return false;
            }

            out_can_interact = (dist_2d <= effective_interact_radius);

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
            inv.call(vise::natives::VEHICLE::_SET_PETROL_LEVEL_FRACTION, veh, new_frac);
            g_tracked_can_liters = std::max(0.0, g_tracked_can_liters - poured);
            g_ui_timer += dt_sec;
            if (g_ui_timer >= 0.25) {
                g_ui_timer = 0.0;
                char label[96]{};
                std::snprintf(label, sizeof(label), "STOP REFUELING (%.1f/%.1f L | CAN %.1f L)", new_lvl, cap, g_tracked_can_liters);
                set_interaction_text(inv, g_prompt_id, label);
            }
        }
    } // namespace

    void init_vehicle_refuel(vise::Host host) noexcept {
        g_host = host;
    }
    void tick_vehicle_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) {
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
        process_active_refueling(inv, ped, veh, lvl, cap, dt_sec);
    }
    void shutdown_vehicle_refuel(const vise::game::NativeInvoker& inv) noexcept {
        cleanup_prompt(inv);
        g_host = vise::Host(nullptr);
    }
} // namespace gascan