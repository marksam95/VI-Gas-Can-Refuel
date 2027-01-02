#include "pump_refuel.hpp"
#include "gascan_inventory.hpp"
#include "config/mod_config.hpp"
#include "lang/_localization.hpp"
#include "prompt_ui.hpp"
#include "vehicle_refuel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vise_natives.hpp>

namespace gascan {

    namespace {

        constexpr uint64_t kHashViseAddCash = 0x5649534543415331ull; // "VISECAS1"
        constexpr uint32_t kWalletPathset = 0x96F2DE61u;           // PATHSET_PLAYER_CURRENCY

        vise::Host g_pump_host(nullptr);

        int32_t g_pump_prompt_id = 0;
        bool g_pump_was_pressed = false;
        std::string g_prompt_station_name;
        uint32_t g_pump_prompt_rev = 0u;
        bool g_pump_prompt_hold_ui = false;
        float g_pump_hold_progress = 0.0f;
        bool g_player_lock_applied = false;

        bool g_is_refilling_can = false;
        double g_refill_elapsed = 0.0;
        double g_refill_can_liters = -1.0;
        double g_refill_start_liters = -1.0;
        double g_liters_poured = 0.0;
        int64_t g_initial_wallet_cash = -1;
        double g_pump_ui_timer = 0.0;
        double g_session_can_capacity_liters = 15.0;
        float g_session_pour_rate_liters_per_sec = 0.5f;
        float g_session_price_per_liter = 1.13f;
        bool g_session_hold_mode = false;

        bool g_pump_pending_give = false;
        uint32_t g_pump_pending_ammo = 0u;
        double g_pump_pending_timer = 0.0;

        int64_t compute_refill_cost(double liters_poured, float price_per_liter) noexcept {
            if (!std::isfinite(liters_poured) || liters_poured <= 0.0 ||
                !std::isfinite(price_per_liter) || price_per_liter <= 0.0f) {
                return 0;
            }
            const long double raw =
                static_cast<long double>(liters_poured) *
                static_cast<long double>(price_per_liter);
            return raw <= 0.0L ? 0 : static_cast<int64_t>(std::ceil(raw));
        }

        int64_t query_wallet_balance(const vise::game::NativeInvoker& inv) noexcept {
            vise::NativeCall nc{};
            if (!nc.push_u32(kWalletPathset) || !nc.push_i64(0)) return -1;
            if (!inv.call_raw(kHashViseAddCash, nc)) {
                g_pump_host.log(VISE_LOG_WARN, "[GasCanRefuel] VISE::_ADD_CASH(0) call_raw returned false");
                return -1;
            }
            if (nc.ctx.return_count == 0u) return -1;
            return nc.return_i64();
        }

        int64_t charge_wallet_dollars(const vise::game::NativeInvoker& inv, int64_t dollars) noexcept {
            if (dollars <= 0) return query_wallet_balance(inv);
            vise::NativeCall nc{};
            if (!nc.push_u32(kWalletPathset) || !nc.push_i64(-dollars)) return -1;
            bool ok = inv.call_raw(kHashViseAddCash, nc);
            int64_t after = ok && nc.ctx.return_count != 0u ? nc.return_i64() : -1;
            char msg[144]{};
            std::snprintf(msg, sizeof(msg), "[GasCanRefuel] VISE::_ADD_CASH(-%lld) ok=%d -> new_balance=%lld",
                static_cast<long long>(dollars), ok ? 1 : 0, static_cast<long long>(after));
            g_pump_host.log(VISE_LOG_INFO, msg);
            return after;
        }

        int64_t liters_to_ammo_pump(double liters) noexcept {
            double cap_liters = std::max(0.1, g_session_can_capacity_liters);
            return static_cast<int64_t>(std::llround((liters / cap_liters) *
                kGasCanMaxAmmo));
        }

        bool is_pump_interact_key_held(const vise::game::NativeInvoker& inv) noexcept {
            constexpr size_t kActionCount = 858u;
            const bool include_enter = !get_mod_config().alternate_key;
            for (size_t i = 1; i < kActionCount; ++i) {
                bool is_act = (include_enter && i == 50) ||
                    ((i >= 19 && i <= 22) || i == 77 || i == 101 || i == 102) ||
                    ((i >= 147 && i <= 153) || i == 425 || i == 427 || i == 428) ||
                    ((i >= 528 && i <= 548) || (i >= 677 && i <= 683) || (i >= 701 && i <= 704));
                if (!is_act) continue;
                uint32_t h = 0;
                if (!get_action_hash(i, h)) return false;
                if (h != 0u && inv.call<bool>(vise::natives::PAD::IS_CONTROL_PRESSED, 0, h)) {
                    return true;
                }
            }
            return false;
        }

        void set_pump_player_lock(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool lock) noexcept {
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
        }

        void queue_updated_gascan(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, int64_t new_ammo) noexcept {
            uint32_t clamped = static_cast<uint32_t>(std::clamp<int64_t>(new_ammo, 1, 1000));

            alignas(16) vise::NativeHandle guid{};
            if (inv.call<bool>(vise::natives::WEAPON::_GET_CURRENT_PED_WEAPON_GUID, ped, &guid) &&
                (guid.lo != 0 || guid.hi != 0)) {
                inv.call<void>(vise::natives::WEAPON::_REMOVE_WEAPON_FROM_PED_BY_GUID, ped, &guid, false, static_cast<uint32_t>(0));
            }

            g_pump_pending_give = true;
            g_pump_pending_ammo = clamped;
            g_pump_pending_timer = 0.12;
        }

        void cleanup_pump_prompt(const vise::game::NativeInvoker& inv,
            bool finalize_can = true) noexcept {
            if (g_is_refilling_can) {
                auto ped = inv.call<vise::NativeHandle>(vise::natives::PLAYER::PLAYER_PED_ID);
                if (ped.valid()) {
                    inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
                }
                set_pump_player_lock(inv, ped, false);
                if (ped.valid() && finalize_can) {
                    queue_updated_gascan(inv, ped, liters_to_ammo_pump(g_refill_can_liters));
                }
            }
            destroy_prompt(inv, g_pump_prompt_id);
            g_pump_was_pressed = false;
            g_prompt_station_name.clear();
            g_pump_prompt_hold_ui = false;
            g_pump_hold_progress = 0.0f;
            g_is_refilling_can = false;
            g_refill_elapsed = 0.0;
            g_refill_can_liters = -1.0;
            g_refill_start_liters = -1.0;
            g_liters_poured = 0.0;
            g_initial_wallet_cash = -1;
            g_pump_ui_timer = 0.0;
        }

        bool is_ped_interrupted_at_pump(const vise::game::NativeInvoker& inv, vise::NativeHandle ped) noexcept {
            if (inv.call<bool>(vise::natives::TASK::IS_PED_WALKING, ped)) return true;
            if (inv.call<bool>(vise::natives::TASK::IS_PED_RUNNING, ped)) return true;
            if (inv.call<bool>(vise::natives::TASK::IS_PED_SPRINTING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_JUMPING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_FALLING, ped)) return true;
            if (inv.call<bool>(vise::natives::PED::IS_PED_RAGDOLL, ped)) return true;
            return false;
        }

        void start_can_refill(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, vise::Vec3 pump_pos) noexcept {
            const auto& cfg = get_mod_config();
            const auto& loc = get_active_locale();

            int32_t cur_ammo = get_gascan_ammo_native(inv, ped);
            if (cur_ammo < 0) {
                set_interaction_text(inv, g_pump_prompt_id, loc.prompt_refill_can.c_str());
                return;
            }
            if (cur_ammo >= static_cast<int32_t>(kGasCanMaxAmmo) - 5) {
                set_interaction_text(inv, g_pump_prompt_id, loc.prompt_can_full.c_str());
                return;
            }

            g_initial_wallet_cash = -1;
            if (cfg.pump_price_per_liter > 0.001f) {
                g_initial_wallet_cash = query_wallet_balance(inv);
                if (g_initial_wallet_cash < 0) {
                    set_interaction_text(inv, g_pump_prompt_id, loc.prompt_refill_can.c_str());
                    return;
                }
                if (g_initial_wallet_cash < 1) {
                    set_interaction_text(inv, g_pump_prompt_id, loc.prompt_no_money.c_str());
                    return;
                }
            }

            g_refill_can_liters = (static_cast<double>(std::max(0, cur_ammo)) / kGasCanMaxAmmo) * cfg.gascan_capacity_liters;
            g_refill_start_liters = g_refill_can_liters;
            g_session_can_capacity_liters = cfg.gascan_capacity_liters;
            g_session_pour_rate_liters_per_sec = cfg.pour_rate_liters_per_sec;
            g_session_price_per_liter = cfg.pump_price_per_liter;
            g_session_hold_mode = cfg.hold_to_refuel;
            g_liters_poured = 0.0;
            g_is_refilling_can = true;
            g_refill_elapsed = 0.0;
            g_pump_hold_progress = 0.0f;
            g_pump_ui_timer = cfg.ui_update_interval_sec;

            inv.call<void>(vise::natives::TASK::TASK_TURN_PED_TO_FACE_COORD, ped, pump_pos, 250);
            inv.call<void>(vise::natives::PED::_SET_FORCED_FACING_COORDS, ped, pump_pos);
            set_pump_player_lock(inv, ped, true);
        }

        void stop_can_refill(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, const char* custom_label) noexcept {
            int64_t final_cost = compute_refill_cost(
                g_liters_poured, g_session_price_per_liter);
            if (final_cost > 0) {
                int64_t cash = query_wallet_balance(inv);
                if (cash <= 0) {
                    g_refill_can_liters = g_refill_start_liters;
                }
                else {
                    const int64_t paid = std::min(final_cost, cash);
                    const int64_t after = charge_wallet_dollars(inv, paid);
                    if (after < 0) {
                        g_refill_can_liters = g_refill_start_liters;
                    }
                    else if (paid < final_cost) {
                        g_refill_can_liters = g_refill_start_liters +
                            static_cast<double>(paid) /
                            static_cast<double>(g_session_price_per_liter);
                    }
                }
            }

            int64_t final_ammo = liters_to_ammo_pump(g_refill_can_liters);
            g_is_refilling_can = false;
            g_refill_elapsed = 0.0;
            g_refill_can_liters = -1.0;
            g_refill_start_liters = -1.0;
            g_liters_poured = 0.0;
            g_initial_wallet_cash = -1;
            g_pump_hold_progress = 0.0f;

            inv.call<void>(vise::natives::PED::_CLEAR_FORCED_FACING, ped);
            set_pump_player_lock(inv, ped, false);
            queue_updated_gascan(inv, ped, final_ammo);
            set_interaction_text(inv, g_pump_prompt_id, custom_label);
        }

    } // namespace

    void init_pump_refuel(vise::Host host) noexcept {
        g_pump_host = host;
    }

    bool is_pump_refilling_active() noexcept {
        return g_is_refilling_can || g_pump_pending_give;
    }

    void tick_pump_refuel(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, bool in_veh, double dt_sec) {
        if (is_vehicle_refueling_active()) return;
        if (g_pump_pending_give) {
            if (in_veh) {
                return;
            }
            else {
                g_pump_pending_timer -= dt_sec;
                if (g_pump_pending_timer <= 0.0) {
                    uint32_t qty = g_pump_pending_ammo;
                    const auto status = poll_gascan_acquire(ped, qty);
                    if (status == GasCanAcquireStatus::succeeded) {
                        g_pump_pending_give = false;
                        g_pump_pending_ammo = 0u;
                    }
                    else if (status == GasCanAcquireStatus::pending) {
                        g_pump_pending_timer = 0.0;
                    }
                    else {
                        g_pump_host.log(VISE_LOG_WARN,
                            "[GasCanRefuel] Gas Can acquire failed after inventory scan.");
                        g_pump_pending_give = false;
                        g_pump_pending_ammo = 0u;
                    }
                }
            }
            return;
        }

        if (inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0) {
            if (g_is_refilling_can) {
                stop_can_refill(inv, ped, get_active_locale().prompt_refill_can.c_str());
            }
            return;
        }

        uint32_t weapon = inv.call<uint32_t>(vise::natives::WEAPON::GET_SELECTED_PED_WEAPON, ped);
        if (in_veh || (!g_is_refilling_can && weapon != kGasCanWeaponHash)) {
            cleanup_pump_prompt(inv);
            return;
        }

        const auto& cfg = get_mod_config();
        const auto& loc = get_active_locale();
        auto ped_pos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);

        GasStationEntry station{};
        if (!find_nearest_gas_station(ped_pos, cfg.pump_dot_visible_radius_m, station)) {
            cleanup_pump_prompt(inv);
            return;
        }

        float dist_2d = std::hypot(ped_pos.x - station.x, ped_pos.y - station.y);
        bool can_interact = (dist_2d <= cfg.pump_interact_radius_m);

        if (g_is_refilling_can && !can_interact) {
            stop_can_refill(inv, ped, loc.prompt_refill_can.c_str());
            return;
        }

        vise::Vec3 prompt_pos{ station.x, station.y, station.z + 0.35f };
        bool prompt_valid = g_pump_prompt_id != 0;
        uint32_t rev = get_config_revision();
        bool want_hold_ui =
            g_is_refilling_can ? g_session_hold_mode : cfg.hold_to_refuel;

        if (!prompt_valid || g_prompt_station_name != station.name ||
            g_pump_prompt_rev != rev || g_pump_prompt_hold_ui != want_hold_ui) {
            if (g_pump_prompt_id != 0) {
                destroy_prompt(inv, g_pump_prompt_id);
            }
            const char* init_lbl = g_is_refilling_can ? loc.prompt_stop.c_str() : loc.prompt_refill_can.c_str();
            g_pump_prompt_id = create_world_prompt(inv, prompt_pos, init_lbl);
            if (g_pump_prompt_id == 0) return;

            g_prompt_station_name = station.name;
            g_pump_prompt_rev = rev;
            g_pump_prompt_hold_ui = want_hold_ui;
            g_pump_was_pressed = false;
            g_pump_hold_progress = 0.0f;

            if (want_hold_ui) {
                int32_t hold_ms = std::max(100, cfg.hold_duration_ms);
                inv.call<void>(vise::natives::PLAYER::_SET_PLAYER_ACTION_PROMPT_HOLD_TIMING,
                    g_pump_prompt_id, hold_ms, 0);
            }
        }

        float native_range = can_interact ? 2.5f : 0.01f;
        inv.call<void>(vise::natives::PLAYER::_SET_PLAYER_ACTION_PROMPT_INTERACT_DISTANCE, g_pump_prompt_id, native_range);

        // Input handling
        if (!g_is_refilling_can && cfg.hold_to_refuel) {
            if (can_interact && is_pump_interact_key_held(inv)) {
                float dur = std::max(0.1f, static_cast<float>(cfg.hold_duration_ms) / 1000.0f);
                g_pump_hold_progress = std::min(1.0f, g_pump_hold_progress + static_cast<float>(dt_sec) / dur);
                if (g_pump_hold_progress >= 1.0f) {
                    g_pump_hold_progress = 0.0f;
                    if (!cfg.alternate_key) {
                        inv.call<void>(vise::natives::TASK::CLEAR_PED_TASKS, ped);
                    }
                    start_can_refill(inv, ped, prompt_pos);
                }
            }
            else {
                g_pump_hold_progress = 0.0f;
            }
        }
        else {
            bool completed = inv.call<bool>(vise::natives::PLAYER::_GET_HAS_INTERACTION_BEEN_COMPLETED, g_pump_prompt_id);
            bool just_pressed = completed && !g_pump_was_pressed;
            g_pump_was_pressed = completed;
            if (just_pressed && can_interact) {
                if (!g_is_refilling_can) {
                    start_can_refill(inv, ped, prompt_pos);
                }
                else if (!g_session_hold_mode) {
                    stop_can_refill(inv, ped, loc.prompt_refill_can.c_str());
                }
            }
        }

        // Active refilling loop
        if (!g_is_refilling_can) return;

        set_pump_player_lock(inv, ped, true);
        if (g_session_hold_mode && !is_pump_interact_key_held(inv)) {
            stop_can_refill(inv, ped, loc.prompt_refill_can.c_str());
            return;
        }

        g_refill_elapsed += dt_sec;
        if (g_refill_elapsed > 0.35 && is_ped_interrupted_at_pump(inv, ped)) {
            stop_can_refill(inv, ped, loc.prompt_refill_can.c_str());
            return;
        }

        double cap_liters = std::max(0.1, g_session_can_capacity_liters);
        if (g_refill_can_liters >= (cap_liters - 0.01)) {
            g_refill_can_liters = cap_liters;
            stop_can_refill(inv, ped, loc.prompt_can_full.c_str());
            return;
        }

        double space_in_can = cap_liters - g_refill_can_liters;
        double added = std::min(
            static_cast<double>(g_session_pour_rate_liters_per_sec) * dt_sec,
            space_in_can);

        double next_liters_poured = g_liters_poured + added;
        int64_t next_cost = compute_refill_cost(
            next_liters_poured, g_session_price_per_liter);
        if (g_session_price_per_liter > 0.001f &&
            g_initial_wallet_cash >= 0 && next_cost > g_initial_wallet_cash) {
            stop_can_refill(inv, ped, loc.prompt_no_money.c_str());
            return;
        }

        g_liters_poured = next_liters_poured;
        g_refill_can_liters = std::min(cap_liters, g_refill_can_liters + added);
        g_pump_ui_timer += dt_sec;
        if (g_pump_ui_timer >= cfg.ui_update_interval_sec) {
            g_pump_ui_timer = 0.0;
            double pct = (g_refill_can_liters / cap_liters) * 100.0;
            char label[112]{};
            if (g_session_price_per_liter > 0.001f) {
                int64_t shown_cost = compute_refill_cost(
                    g_liters_poured, g_session_price_per_liter);
                std::snprintf(label, sizeof(label), "%s [%.1f/%.1f L (%.1f%%) | $%lld]",
                    loc.prompt_stop.c_str(), g_refill_can_liters, cap_liters, pct,
                    static_cast<long long>(shown_cost));
            }
            else {
                std::snprintf(label, sizeof(label), "%s [%.1f/%.1f L (%.1f%%)]",
                    loc.prompt_stop.c_str(), g_refill_can_liters, cap_liters, pct);
            }
            set_interaction_text(inv, g_pump_prompt_id, label);
        }
    }

    void shutdown_pump_refuel(const vise::game::NativeInvoker& inv) noexcept {
        if (g_pump_pending_give && inv.ready()) {
            if (auto ped = inv.call<vise::NativeHandle>(
                    vise::natives::PLAYER::PLAYER_PED_ID);
                ped.valid()) {
                (void)submit_gascan_acquire(ped, g_pump_pending_ammo);
            }
        }
        g_pump_pending_give = false;
        g_pump_pending_ammo = 0u;
        cleanup_pump_prompt(inv, false);
        g_pump_host = vise::Host(nullptr);
    }

} // namespace gascan
