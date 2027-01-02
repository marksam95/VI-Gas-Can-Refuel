#include "vehicle_refuel.hpp"
#include "gascan_inventory.hpp"
#include "config/mod_config.hpp"
#include "lang/_localization.hpp"
#include "prompt_ui.hpp"
#include "vehicle_fuel.hpp"
#include "pump_refuel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace gascan {

    namespace {

        vise::Host g_host(nullptr);

        int32_t g_prompt_id = 0;
        bool g_was_pressed = false;
        vise::NativeHandle g_prompt_veh{};
        uint32_t g_prompt_revision = 0u;
        bool g_prompt_is_hold_ui = false;
        float g_hold_progress = 0.0f;
        bool g_player_lock_applied = false;

        bool g_is_refueling = false;
        double g_refuel_elapsed = 0.0;
        double g_tracked_can_liters = -1.0;
        double g_ui_timer = 0.0;
        double g_session_can_capacity_liters = 15.0;
        float g_session_pour_rate_liters_per_sec = 0.5f;
        bool g_session_hold_mode = false;

        bool g_pending_give = false;
        uint32_t g_pending_give_ammo = 0;
        double g_pending_give_timer = 0.0;
        bool g_drop_after_give = false;
        double g_pending_drop_timer = 0.0;

        int64_t liters_to_ammo(double liters) noexcept {
            const double cap_liters = std::max(0.1, g_session_can_capacity_liters);
            return static_cast<int64_t>(std::llround((liters / cap_liters) *
                kGasCanMaxAmmo));
        }

        bool is_interaction_action_index(size_t idx, bool include_enter_key) noexcept {
            if (include_enter_key && idx == 50) return true;
            if ((idx >= 19 && idx <= 22) || idx == 77 || idx == 101 || idx == 102) return true;
            if ((idx >= 147 && idx <= 153) || idx == 425 || idx == 427 || idx == 428) return true;
            if ((idx >= 528 && idx <= 548) || (idx >= 677 && idx <= 683) || (idx >= 701 && idx <= 704)) return true;
            return false;
        }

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
            // Interaction prompts (excluding idx 50 enter vehicle)
            if (is_interaction_action_index(idx, false)) return true;
            return false;
        }

        bool is_interact_key_held(const vise::game::NativeInvoker& inv) noexcept {
            constexpr size_t kActionCount = 858u;
            const bool include_enter = !get_mod_config().alternate_key;
            for (size_t i = 1; i < kActionCount; ++i) {
                if (!is_interaction_action_index(i, include_enter)) continue;
                uint32_t h = 0;
                if (!get_action_hash(i, h)) return false;
                if (h != 0u && inv.call<bool>(vise::natives::PAD::IS_CONTROL_PRESSED, 0, h)) {
                    return true;
                }
            }
            return false;
        }

        void set_refuel_player_lock(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool lock) noexcept {
            if (lock && !get_mod_config().lock_player_while_refueling) {
                return;
            }
            if (!lock && !g_player_lock_applied) return;

            constexpr int32_t kKeepCameraFlag = 256;
            inv.call<void>(vise::natives::PLAYER::SET_PLAYER_CONTROL, 0, !lock, lock ? kKeepCameraFlag : 0);

            if (!lock) {
                g_player_lock_applied = false;
                if (ped.valid()) {
                    inv.call<void>(
                        vise::natives::WEAPON::_ENABLE_WEAPON_SELECTION_FOR_PED, ped);
                }
                return;
            }

            g_player_lock_applied = true;
            if (!ped.valid()) return;
            if (inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0) return;

            inv.call<void>(vise::natives::WEAPON::_DISABLE_WEAPON_SELECTION_FOR_PED, ped, true);
            inv.call<void>(vise::natives::PLAYER::DISABLE_PLAYER_FIRING, 0, true);

            constexpr size_t kActionCount = 858u;
            for (size_t i = 1; i < kActionCount; ++i) {
                if (is_allowed_action_index(i)) continue;
                uint32_t h = 0;
                if (!get_action_hash(i, h)) return;
                if (h != 0u) {
                    inv.call<void>(vise::natives::PAD::DISABLE_CONTROL_ACTION, 0, h, true);
                }
            }
        }

        void remove_and_queue_gascan(const vise::game::NativeInvoker& inv,
            vise::NativeHandle ped, int64_t remaining_ammo) noexcept;

        void cleanup_prompt(const vise::game::NativeInvoker& inv,
            bool finalize_can = true) noexcept {
            if (g_is_refueling) {
                auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
                if (ped.valid()) {
                    inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                }
                set_refuel_player_lock(inv, ped, false);
                if (finalize_can) {
                    remove_and_queue_gascan(
                        inv, ped, liters_to_ammo(g_tracked_can_liters));
                }
            }
            destroy_prompt(inv, g_prompt_id);
            g_was_pressed = false;
            g_prompt_veh = {};
            g_prompt_is_hold_ui = false;
            g_hold_progress = 0.0f;
            g_is_refueling = false;
            g_refuel_elapsed = 0.0;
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

        bool process_pending_gascan_actions(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) noexcept {
            if (g_pending_give) {
                if (in_veh) {
                    return true;
                }
                else {
                    g_pending_give_timer -= dt_sec;
                    if (g_pending_give_timer <= 0.0) {
                        uint32_t qty = g_pending_give_ammo;
                        g_pending_give = false;
                        g_pending_give_ammo = 0u;
                        const auto status = poll_gascan_acquire(ped, qty);
                        const bool ok =
                            status == GasCanAcquireStatus::succeeded;
                        if (status == GasCanAcquireStatus::pending) {
                            g_pending_give = true;
                            g_pending_give_ammo = qty;
                            g_pending_give_timer = 0.0;
                        }
                        else if (ok && g_drop_after_give) {
                            g_drop_after_give = false;
                            g_pending_drop_timer = 0.15;
                        }
                        else if (!ok) {
                            g_drop_after_give = false;
                            g_pending_give = false;
                            g_pending_give_ammo = 0u;
                        }
                        if (status != GasCanAcquireStatus::pending) {
                            char log_buf[128]{};
                            std::snprintf(log_buf, sizeof(log_buf), "[GasCanRefuel] submit_gascan_acquire(ammo=%u) -> %s", qty, ok ? "OK" : "FAILED");
                            g_host.log(VISE_LOG_DEBUG, log_buf);
                        }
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

            out_veh = g_is_refueling ? g_prompt_veh : find_nearest_vehicle(inv);
            if (!out_veh.valid()) return false;
            if (!inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, out_veh)) return false;

            inv.call<void>(vise::natives::VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL, out_veh, &out_cap, &out_lvl);
            if (out_cap <= 0.1f || is_electric_vehicle(inv, out_veh)) return false;

            vise::Vec3 cap_local{};
            if (!get_fuel_cap_location(inv, out_veh, out_cap_world, cap_local)) return false;

            const auto& cfg = get_mod_config();
            auto ped_pos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
            float dist_2d = std::hypot(ped_pos.x - out_cap_world.x, ped_pos.y - out_cap_world.y);
            float vertical_diff = std::max(0.0f, out_cap_world.z - ped_pos.z);
            float height_bonus = std::min(1.2f, vertical_diff * 0.50f);

            float effective_dot_radius = cfg.dot_visible_radius_m + height_bonus;
            float effective_interact_radius = cfg.interact_radius_m + height_bonus;

            if (dist_2d > effective_dot_radius) {
                if (g_is_refueling) {
                    int64_t final_ammo = liters_to_ammo(g_tracked_can_liters);
                    g_is_refueling = false;
                    g_refuel_elapsed = 0.0;
                    g_tracked_can_liters = -1.0;
                    inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                    set_refuel_player_lock(inv, ped, false);
                    remove_and_queue_gascan(inv, ped, final_ammo);
                }
                return false;
            }

            out_can_interact = (dist_2d <= effective_interact_radius);

            if (g_is_refueling && !out_can_interact) {
                int64_t final_ammo = liters_to_ammo(g_tracked_can_liters);
                g_is_refueling = false;
                g_refuel_elapsed = 0.0;
                g_tracked_can_liters = -1.0;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                remove_and_queue_gascan(inv, ped, final_ammo);
            }

            return true;
        }
        bool sync_refuel_prompt(const vise::game::NativeInvoker& inv, vise::NativeHandle veh, vise::Vec3 cap_world, bool can_interact) noexcept {
            bool prompt_valid = g_prompt_id != 0;
            uint32_t rev = get_config_revision();
            const auto& cfg = get_mod_config();
            const auto& loc = get_active_locale();
            bool want_hold_ui =
                g_is_refueling ? g_session_hold_mode : cfg.hold_to_refuel;

            if (!prompt_valid || g_prompt_veh.lo != veh.lo || g_prompt_veh.hi != veh.hi ||
                g_prompt_revision != rev || g_prompt_is_hold_ui != want_hold_ui) {
                if (g_prompt_id != 0) {
                    destroy_prompt(inv, g_prompt_id);
                }
                const char* initial_label = g_is_refueling ? loc.prompt_stop.c_str() : loc.prompt_refuel.c_str();
                g_prompt_id = create_world_prompt(inv, cap_world, initial_label);
                if (g_prompt_id == 0) return false;

                g_prompt_veh = veh;
                g_prompt_revision = rev;
                g_prompt_is_hold_ui = want_hold_ui;
                g_was_pressed = false;
                g_hold_progress = 0.0f;

                if (want_hold_ui) {
                    int32_t hold_ms = std::max(100, cfg.hold_duration_ms);
                    inv.call<void>(vise::natives::PLAYER::_SET_PLAYER_ACTION_PROMPT_HOLD_TIMING,
                        g_prompt_id, hold_ms, 0);
                }
            }

            float native_range = can_interact ? 2.5f : 0.01f;
            inv.call<void>(vise::natives::PLAYER::_SET_PLAYER_ACTION_PROMPT_INTERACT_DISTANCE, g_prompt_id, native_range);
            return true;
        }

        void start_refueling(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::Vec3 cap_world, float lvl, float cap) noexcept {
            const auto& cfg = get_mod_config();
            const auto& loc = get_active_locale();
            if (lvl >= (cap - 0.05f)) {
                set_interaction_text(inv, g_prompt_id, loc.prompt_tank_full.c_str());
                return;
            }
            int32_t start_ammo = get_gascan_ammo_native(inv, ped);
            if (start_ammo <= 10) {
                set_interaction_text(inv, g_prompt_id, loc.prompt_can_empty.c_str());
                return;
            }
            g_tracked_can_liters = (static_cast<double>(start_ammo) / kGasCanMaxAmmo) * cfg.gascan_capacity_liters;
            g_is_refueling = true;
            g_session_can_capacity_liters = cfg.gascan_capacity_liters;
            g_session_pour_rate_liters_per_sec = cfg.pour_rate_liters_per_sec;
            g_session_hold_mode = cfg.hold_to_refuel;
            g_refuel_elapsed = 0.0;
            g_hold_progress = 0.0f;
            g_ui_timer = cfg.ui_update_interval_sec;
            inv.call<void>(vise::natives::TASK::TASK_TURN_PED_TO_FACE_COORD, ped, cap_world, 250);
            inv.call<void>(vise::natives::PED::_SET_FORCED_FACING_COORDS, ped, cap_world);
            set_refuel_player_lock(inv, ped, true);
        }

        void stop_refueling(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, const char* label_text) noexcept {
            int64_t final_ammo = liters_to_ammo(g_tracked_can_liters);
            g_is_refueling = false;
            g_refuel_elapsed = 0.0;
            g_tracked_can_liters = -1.0;
            g_hold_progress = 0.0f;
            inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
            set_refuel_player_lock(inv, ped, false);
            remove_and_queue_gascan(inv, ped, final_ammo);
            set_interaction_text(inv, g_prompt_id, label_text);
        }

        void handle_prompt_toggle(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::Vec3 cap_world,
            bool can_interact, float lvl, float cap, double dt_sec) noexcept {
            const auto& cfg = get_mod_config();

            if (!g_is_refueling && cfg.hold_to_refuel) {
                if (can_interact && is_interact_key_held(inv)) {
                    float duration_sec = std::max(0.1f, static_cast<float>(cfg.hold_duration_ms) / 1000.0f);
                    g_hold_progress = std::min(1.0f, g_hold_progress + static_cast<float>(dt_sec) / duration_sec);
                    if (g_hold_progress >= 1.0f) {
                        g_hold_progress = 0.0f;
                        if (!cfg.alternate_key) {
                            inv.call<void>(vise::natives::TASK::CLEAR_PED_TASKS, ped);
                        }
                        start_refueling(inv, ped, cap_world, lvl, cap);
                    }
                }
                else if (g_hold_progress > 0.0f) {
                    g_hold_progress = 0.0f;
                }
                return;
            }

            bool completed = inv.call<bool>(vise::natives::PLAYER::_GET_HAS_INTERACTION_BEEN_COMPLETED, g_prompt_id);
            bool just_pressed = completed && !g_was_pressed;
            g_was_pressed = completed;
            if (!just_pressed || !can_interact) return;

            if (!g_is_refueling) {
                start_refueling(inv, ped, cap_world, lvl, cap);
            }
            else if (!g_session_hold_mode) {
                stop_refueling(inv, ped, get_active_locale().prompt_refuel.c_str());
            }
        }

        void process_active_refueling(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::NativeHandle veh,
            float lvl, float cap, double dt_sec) noexcept {
            if (!g_is_refueling) return;

            const auto& cfg = get_mod_config();
            const auto& loc = get_active_locale();
            set_refuel_player_lock(inv, ped, true);
            if (g_session_hold_mode && !is_interact_key_held(inv)) {
                stop_refueling(inv, ped, loc.prompt_refuel.c_str());
                return;
            }

            g_refuel_elapsed += dt_sec;
            if (g_refuel_elapsed > 0.35 && is_ped_moving_or_interrupted(inv, ped)) {
                stop_refueling(inv, ped, loc.prompt_refuel.c_str());
                return;
            }

            if (g_tracked_can_liters <= 0.01) {
                g_is_refueling = false;
                g_refuel_elapsed = 0.0;
                g_tracked_can_liters = -1.0;
                g_hold_progress = 0.0f;
                inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                set_refuel_player_lock(inv, ped, false);
                set_interaction_text(inv, g_prompt_id, loc.prompt_can_empty.c_str());
                drop_empty_gascan(inv, ped);
                return;
            }

            if (lvl >= (cap - 0.01f)) {
                stop_refueling(inv, ped, loc.prompt_tank_full.c_str());
                return;
            }

            double space_in_tank = static_cast<double>(cap - lvl);
            double poured = std::min({
                static_cast<double>(g_session_pour_rate_liters_per_sec) * dt_sec,
                space_in_tank, g_tracked_can_liters });

            float new_lvl = static_cast<float>(lvl + poured);
            float new_frac = std::clamp(new_lvl / cap, 0.0f, 1.0f);
            inv.call<void>(vise::natives::VEHICLE::_SET_PETROL_LEVEL_FRACTION, veh, new_frac);
            g_tracked_can_liters = std::max(0.0, g_tracked_can_liters - poured);
            g_ui_timer += dt_sec;
            if (g_ui_timer >= cfg.ui_update_interval_sec) {
                g_ui_timer = 0.0;
                double cap_liters = std::max(0.1, g_session_can_capacity_liters);
                char label[96]{};
                std::snprintf(label, sizeof(label), "%s [%.1f/%.1f L | %s %.1f L (%.1f%%)]",
                    loc.prompt_stop.c_str(), new_lvl, cap, loc.prompt_can.c_str(),
                    g_tracked_can_liters, (g_tracked_can_liters / cap_liters) * 100.0);
                set_interaction_text(inv, g_prompt_id, label);
            }
        }

    } // namespace

    void init_vehicle_refuel(vise::Host host) noexcept {
        g_host = host;
    }

    void tick_vehicle_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) {
        if (is_pump_refilling_active()) return;
        if (process_pending_gascan_actions(inv, ped, in_veh, dt_sec)) return;
        if (inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0) {
            if (g_is_refueling) {
                cleanup_prompt(inv);
            }
            return;
        }

        vise::NativeHandle veh{};
        vise::Vec3 cap_world{};
        bool can_interact = false;
        float lvl = 0.0f, cap = 0.0f;
        if (!resolve_refuel_context(inv, ped, in_veh, veh, cap_world, can_interact, lvl, cap)) {
            cleanup_prompt(inv);
            return;
        }
        if (!sync_refuel_prompt(inv, veh, cap_world, can_interact)) return;
        handle_prompt_toggle(inv, ped, cap_world, can_interact, lvl, cap, dt_sec);
        process_active_refueling(inv, ped, veh, lvl, cap, dt_sec);
    }

    void shutdown_vehicle_refuel(const vise::game::NativeInvoker& inv) noexcept {
        if (g_pending_give && inv.ready()) {
            if (auto ped = inv.call<vise::NativeHandle>(
                    vise::natives::PLAYER::PLAYER_PED_ID);
                ped.valid()) {
                (void)submit_gascan_acquire(ped, g_pending_give_ammo);
            }
        }
        g_pending_give = false;
        g_pending_give_ammo = 0u;
        g_pending_drop_timer = 0.0;
        cleanup_prompt(inv, false);
        g_host = vise::Host(nullptr);
    }

    bool is_vehicle_refueling_active() noexcept {
        return g_is_refueling || g_pending_give || g_pending_drop_timer > 0.0;
    }

} // namespace gascan
