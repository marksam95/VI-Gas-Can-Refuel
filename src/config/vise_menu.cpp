#include "vise_natives.hpp"
#include "vise_menu.hpp"
#include "mod_config.hpp"
#include "../lang/_localization.hpp"
#include "../vehicle_refuel.hpp"
#include "../pump_refuel.hpp"

#ifndef NDEBUG
#include "../gascan_inventory.hpp"
#include "../vehicle_fuel.hpp"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <algorithm>
#include <cstdio>
#include <mutex>


namespace gascan {

    namespace {

        extern "C" {
#define VISE_MENU_EXT_ABI_MAJOR 1
#define VISE_MENU_EXT_ABI_MINOR 2

            typedef uint64_t vise_menu_ext_handle_t;
            typedef void (VISE_CALL* vise_menu_action_fn)(void* user);
            typedef void (VISE_CALL* vise_menu_toggle_fn)(void* user, int32_t enabled);
            typedef void (VISE_CALL* vise_menu_int_fn)(void* user, int32_t value);
            typedef void (VISE_CALL* vise_menu_float_fn)(void* user, float value);

            typedef struct vise_menu_ext_v1 {
                uint32_t size;
                uint16_t abi_major;
                uint16_t abi_minor;
                vise_status_t(VISE_CALL* register_submenu)(const char* page_id, const char* title,
                    const char* description,
                    vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* unregister_submenu)(vise_menu_ext_handle_t handle);
                vise_status_t(VISE_CALL* register_action)(const char* page_id, const char* label,
                    const char* description, vise_menu_action_fn fn,
                    void* user, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* register_toggle)(const char* page_id, const char* label,
                    const char* description, int32_t initial_value,
                    vise_menu_toggle_fn fn, void* user,
                    vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* unregister_item)(vise_menu_ext_handle_t handle);
                vise_status_t(VISE_CALL* set_toggle_state)(vise_menu_ext_handle_t handle, int32_t enabled);
                int32_t(VISE_CALL* is_menu_open)(void);
                vise_status_t(VISE_CALL* register_int)(
                    const char* page_id, const char* label, const char* description,
                    int32_t initial_value, int32_t min_value, int32_t max_value, int32_t step,
                    vise_menu_int_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* register_float)(
                    const char* page_id, const char* label, const char* description,
                    float initial_value, float min_value, float max_value, float step,
                    vise_menu_float_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* register_list)(
                    const char* page_id, const char* label, const char* description,
                    const char* const* options, uint32_t option_count, int32_t initial_index,
                    vise_menu_int_fn fn, void* user, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* register_header)(
                    const char* page_id, const char* label, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* set_int)(vise_menu_ext_handle_t handle, int32_t value);
                vise_status_t(VISE_CALL* set_float)(vise_menu_ext_handle_t handle, float value);
                vise_status_t(VISE_CALL* set_list_index)(vise_menu_ext_handle_t handle, int32_t index);
                vise_status_t(VISE_CALL* register_info)(
                    const char* page_id, const char* label, const char* text, vise_menu_ext_handle_t* out_handle);
                vise_status_t(VISE_CALL* set_info_text)(vise_menu_ext_handle_t handle, const char* text);
                vise_status_t(VISE_CALL* set_label)(vise_menu_ext_handle_t handle, const char* label);
                vise_status_t(VISE_CALL* set_description)(vise_menu_ext_handle_t handle, const char* description);
                vise_status_t(VISE_CALL* set_visible)(vise_menu_ext_handle_t handle, int32_t visible);
            } vise_menu_ext_v1;

            typedef const vise_menu_ext_v1* (VISE_CALL* vise_menu_get_ext_v1_fn)(void);
        }

        constexpr const char* kPageId = "gascan_refuel_cfg";

        vise::Host g_menu_host(nullptr);
        const vise_menu_ext_v1* g_ext = nullptr;
        double g_attach_retry_timer = 0.0;
        uint32_t g_last_synced_revision = 0u;
        int g_last_hold_vis = -1;
        std::string g_last_applied_locale_code;
        double g_game_language_poll_timer = 0.0;
        bool g_game_was_paused = false;
        bool g_pending_menu_locale_refresh = false;

        vise_menu_ext_handle_t g_sub_main = 0;
        vise_menu_ext_handle_t g_hdr_fuel = 0;
        vise_menu_ext_handle_t g_flt_capacity = 0;
        vise_menu_ext_handle_t g_flt_pour_rate = 0;
        vise_menu_ext_handle_t g_flt_ui_interval = 0;

        vise_menu_ext_handle_t g_hdr_range = 0;
        vise_menu_ext_handle_t g_flt_dot_radius = 0;
        vise_menu_ext_handle_t g_flt_interact_radius = 0;

        vise_menu_ext_handle_t g_hdr_controls = 0;
        vise_menu_ext_handle_t g_tog_lock_player = 0;
        vise_menu_ext_handle_t g_tog_alt_key = 0;
        vise_menu_ext_handle_t g_tog_hold_mode = 0;
        vise_menu_ext_handle_t g_int_hold_ms = 0;

        vise_menu_ext_handle_t g_hdr_stations = 0;
        vise_menu_ext_handle_t g_flt_pump_price = 0;
        vise_menu_ext_handle_t g_flt_pump_dot_radius = 0;
        vise_menu_ext_handle_t g_flt_pump_interact_radius = 0;
        vise_menu_ext_handle_t g_act_add_station = 0;
        vise_menu_ext_handle_t g_act_rem_station = 0;

        vise_menu_ext_handle_t g_hdr_actions = 0;
        vise_menu_ext_handle_t g_lst_language = 0;
        vise_menu_ext_handle_t g_act_reset_settings = 0;
        vise_menu_ext_handle_t g_act_reset_overrides = 0;
        vise_menu_ext_handle_t g_act_reset_stations = 0;
        vise_menu_ext_handle_t g_act_reset_all = 0;

        std::atomic<bool> g_ui_dirty{ false };
        std::atomic<bool> g_add_station_req{ false };
        std::atomic<bool> g_rem_station_req{ false };
        std::atomic<bool> g_reset_settings_req{ false };
        std::atomic<bool> g_reset_overrides_req{ false };
        std::atomic<bool> g_reset_stations_req{ false };
        std::atomic<bool> g_reset_all_req{ false };

        std::atomic<int32_t> g_pending_lang_idx{ 0 };
        std::atomic<float> g_pending_capacity{ 15.0f };
        std::atomic<float> g_pending_pour_rate{ 0.5f };
        std::atomic<float> g_pending_pump_price{ 1.13f };
		std::atomic<float> g_pending_pump_dot_radius{ 3.5f };
		std::atomic<float> g_pending_pump_interact_radius{ 1.0f };
        std::atomic<float> g_pending_dot_radius{ 3.5f };
        std::atomic<float> g_pending_interact_radius{ 1.0f };
        std::atomic<float> g_pending_ui_interval{ 0.25f };
        std::atomic<bool> g_pending_lock_player{ true };
        std::atomic<bool> g_pending_alt_key{ true };
        std::atomic<bool> g_pending_hold_mode{ false };
        std::atomic<int32_t> g_pending_hold_ms{ 550 };
        std::mutex g_pending_mutex;
        bool g_accept_menu_callbacks = false;

        void seed_atomics_from_config(const ModConfig& cfg) {
            std::lock_guard lock(g_pending_mutex);
            g_pending_lang_idx.store(get_locale_menu_index(cfg.language), std::memory_order_relaxed);
            g_pending_capacity.store(static_cast<float>(cfg.gascan_capacity_liters), std::memory_order_relaxed);
            g_pending_pour_rate.store(cfg.pour_rate_liters_per_sec, std::memory_order_relaxed);
            g_pending_pump_price.store(cfg.pump_price_per_liter, std::memory_order_relaxed);
            g_pending_dot_radius.store(cfg.dot_visible_radius_m, std::memory_order_relaxed);
            g_pending_interact_radius.store(cfg.interact_radius_m, std::memory_order_relaxed);
            g_pending_ui_interval.store(static_cast<float>(cfg.ui_update_interval_sec), std::memory_order_relaxed);
            g_pending_lock_player.store(cfg.lock_player_while_refueling, std::memory_order_relaxed);
            g_pending_alt_key.store(cfg.alternate_key, std::memory_order_relaxed);
            g_pending_hold_mode.store(cfg.hold_to_refuel, std::memory_order_relaxed);
            g_pending_hold_ms.store(cfg.hold_duration_ms, std::memory_order_relaxed);
        }

        template <typename Fn>
        void update_pending(Fn&& fn) noexcept {
            std::lock_guard lock(g_pending_mutex);
            if (!g_accept_menu_callbacks) return;
            fn();
            g_ui_dirty.store(true, std::memory_order_release);
        }

        void VISE_CALL on_capacity_changed(void*, float v) { update_pending([v] { g_pending_capacity.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_pour_rate_changed(void*, float v) { update_pending([v] { g_pending_pour_rate.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_pump_price_changed(void*, float v) { update_pending([v] { g_pending_pump_price.store(v, std::memory_order_relaxed); }); }
		void VISE_CALL on_pump_dot_radius_changed(void*, float v) { update_pending([v] { g_pending_pump_dot_radius.store(v, std::memory_order_relaxed); }); }
		void VISE_CALL on_pump_interact_radius_changed(void*, float v) { update_pending([v] { g_pending_pump_interact_radius.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_dot_radius_changed(void*, float v) { update_pending([v] { g_pending_dot_radius.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_interact_radius_changed(void*, float v) { update_pending([v] { g_pending_interact_radius.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_ui_interval_changed(void*, float v) { update_pending([v] { g_pending_ui_interval.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_lock_player_changed(void*, int32_t e) { update_pending([e] { g_pending_lock_player.store(e != 0, std::memory_order_relaxed); }); }
        void VISE_CALL on_alt_key_changed(void*, int32_t e) { update_pending([e] { g_pending_alt_key.store(e != 0, std::memory_order_relaxed); }); }
        void VISE_CALL on_hold_mode_changed(void*, int32_t e) { update_pending([e] { g_pending_hold_mode.store(e != 0, std::memory_order_relaxed); }); }
        void VISE_CALL on_hold_ms_changed(void*, int32_t v) { update_pending([v] { g_pending_hold_ms.store(v, std::memory_order_relaxed); }); }
        void VISE_CALL on_language_changed(void*, int32_t idx) { update_pending([idx] { g_pending_lang_idx.store(idx, std::memory_order_relaxed); }); }

        template <typename Atomic>
        void request_menu_action(Atomic& request) noexcept {
            std::lock_guard lock(g_pending_mutex);
            if (g_accept_menu_callbacks) request.store(true, std::memory_order_release);
        }

        void VISE_CALL on_add_station_clicked(void*) { request_menu_action(g_add_station_req); }
        void VISE_CALL on_rem_station_clicked(void*) { request_menu_action(g_rem_station_req); }
        void VISE_CALL on_reset_settings_clicked(void*) { request_menu_action(g_reset_settings_req); }
        void VISE_CALL on_reset_overrides_clicked(void*) { request_menu_action(g_reset_overrides_req); }
        void VISE_CALL on_reset_stations_clicked(void*) { request_menu_action(g_reset_stations_req); }
        void VISE_CALL on_reset_all_clicked(void*) { request_menu_action(g_reset_all_req); }

#ifndef NDEBUG
        vise_menu_ext_handle_t g_hdr_debug = 0;
        vise_menu_ext_handle_t g_int_dbg_liters = 0;
        vise_menu_ext_handle_t g_act_dbg_apply_fuel = 0;
        vise_menu_ext_handle_t g_int_dbg_can_pct = 0;
        vise_menu_ext_handle_t g_act_dbg_give_can = 0;

        std::atomic<int32_t> g_dbg_target_liters{ 10 };
        std::atomic<bool> g_dbg_apply_fuel_req{ false };
        std::atomic<int32_t> g_dbg_can_pct{ 100 };
        std::atomic<bool> g_dbg_give_can_req{ false };
        bool g_dbg_give_pending = false;
        uint32_t g_dbg_give_ammo = 0u;
        int32_t g_dbg_give_pct = 0;
        double g_dbg_give_delay = 0.0;
        bool g_dbg_give_removed = false;

        void VISE_CALL on_dbg_liters_changed(void*, int32_t v) {
            std::lock_guard lock(g_pending_mutex);
            if (g_accept_menu_callbacks) g_dbg_target_liters.store(v, std::memory_order_relaxed);
        }
        void VISE_CALL on_dbg_apply_fuel_clicked(void*) { request_menu_action(g_dbg_apply_fuel_req); }
        void VISE_CALL on_dbg_can_pct_changed(void*, int32_t v) {
            std::lock_guard lock(g_pending_mutex);
            if (g_accept_menu_callbacks) g_dbg_can_pct.store(v, std::memory_order_relaxed);
        }
        void VISE_CALL on_dbg_give_can_clicked(void*) { request_menu_action(g_dbg_give_can_req); }
#endif

        const vise_menu_ext_v1* fetch_menu_ext() noexcept {
            HMODULE hm = GetModuleHandleW(L"vise-menu.asi");
            if (!hm) return nullptr;
            auto get_ext = reinterpret_cast<vise_menu_get_ext_v1_fn>(
                GetProcAddress(hm, "vise_menu_get_ext_v1"));
            const vise_menu_ext_v1* ext = get_ext ? get_ext() : nullptr;
            if (!ext || ext->abi_major != VISE_MENU_EXT_ABI_MAJOR) return nullptr;
            if (ext->abi_minor < VISE_MENU_EXT_ABI_MINOR) return nullptr;
            if (ext->size < offsetof(vise_menu_ext_v1, register_info)) return nullptr;
            if (!ext->register_submenu || !ext->register_toggle || !ext->register_action ||
                !ext->register_int || !ext->register_float || !ext->register_list || !ext->register_header) {
                return nullptr;
            }
            return ext;
        }

        void refresh_menu_texts(bool force = false) noexcept {
            if (!g_ext) return;
            const LocalePack& loc = get_active_locale();
            if (!force && g_last_applied_locale_code == loc.code) return;
            g_last_applied_locale_code = loc.code;

            if (g_ext->size < offsetof(vise_menu_ext_v1, set_description) + sizeof(g_ext->set_description)) {
                return;
            }
            if (!g_ext->set_label || !g_ext->set_description) return;

            auto update_row = [&](vise_menu_ext_handle_t h, const std::string& lbl, const std::string& desc) {
                if (!h) return;
                if (!lbl.empty()) g_ext->set_label(h, lbl.c_str());
                if (!desc.empty()) g_ext->set_description(h, desc.c_str());
                };

            if (g_hdr_fuel && !loc.hdr_fuel.empty()) g_ext->set_label(g_hdr_fuel, loc.hdr_fuel.c_str());
            update_row(g_flt_capacity, loc.capacity_label, loc.capacity_desc);
            update_row(g_flt_pour_rate, loc.pour_rate_label, loc.pour_rate_desc);
            update_row(g_flt_ui_interval, loc.ui_interval_label, loc.ui_interval_desc);

            if (g_hdr_range && !loc.hdr_range.empty()) g_ext->set_label(g_hdr_range, loc.hdr_range.c_str());
            update_row(g_flt_dot_radius, loc.dot_radius_label, loc.dot_radius_desc);
            update_row(g_flt_interact_radius, loc.interact_radius_label, loc.interact_radius_desc);

            if (g_hdr_controls && !loc.hdr_controls.empty()) g_ext->set_label(g_hdr_controls, loc.hdr_controls.c_str());
            update_row(g_tog_lock_player, loc.lock_player_label, loc.lock_player_desc);
            update_row(g_tog_alt_key, loc.alt_key_label, loc.alt_key_desc);
            update_row(g_tog_hold_mode, loc.hold_mode_label, loc.hold_mode_desc);
            update_row(g_int_hold_ms, loc.hold_ms_label, loc.hold_ms_desc);

            if (g_hdr_stations && !loc.hdr_stations.empty()) g_ext->set_label(g_hdr_stations, loc.hdr_stations.c_str());
            update_row(g_flt_pump_price, loc.pump_price_label, loc.pump_price_desc);
			update_row(g_flt_pump_dot_radius, loc.pump_dot_radius_label, loc.pump_dot_radius_desc);
			update_row(g_flt_pump_interact_radius, loc.pump_interact_radius_label, loc.pump_interact_radius_desc);
            update_row(g_act_add_station, loc.add_station_label, loc.add_station_desc);
            update_row(g_act_rem_station, loc.rem_station_label, loc.rem_station_desc);

            if (g_hdr_actions && !loc.hdr_actions.empty()) g_ext->set_label(g_hdr_actions, loc.hdr_actions.c_str());
            update_row(g_lst_language, loc.lang_label, loc.lang_desc);
            update_row(g_act_reset_settings, loc.reset_settings_label, loc.reset_settings_desc);
            update_row(g_act_reset_overrides, loc.reset_overrides_label, loc.reset_overrides_desc);
            update_row(g_act_reset_stations, loc.reset_stations_label, loc.reset_stations_desc);
            update_row(g_act_reset_all, loc.reset_all_label, loc.reset_all_desc);
        }

        void sync_menu_rows_from_config(const ModConfig& cfg) noexcept {
            if (!g_ext) return;

            if (g_ext->set_float) {
                if (g_flt_capacity) g_ext->set_float(g_flt_capacity, static_cast<float>(cfg.gascan_capacity_liters));
                if (g_flt_pour_rate) g_ext->set_float(g_flt_pour_rate, cfg.pour_rate_liters_per_sec);
                if (g_flt_pump_price) g_ext->set_float(g_flt_pump_price, cfg.pump_price_per_liter);
				if (g_flt_pump_dot_radius) g_ext->set_float(g_flt_pump_dot_radius, cfg.pump_dot_visible_radius_m);
				if (g_flt_pump_interact_radius) g_ext->set_float(g_flt_pump_interact_radius, cfg.pump_interact_radius_m);
                if (g_flt_dot_radius) g_ext->set_float(g_flt_dot_radius, cfg.dot_visible_radius_m);
                if (g_flt_interact_radius) g_ext->set_float(g_flt_interact_radius, cfg.interact_radius_m);
                if (g_flt_ui_interval) g_ext->set_float(g_flt_ui_interval, static_cast<float>(cfg.ui_update_interval_sec));
            }
            if (g_ext->set_toggle_state) {
                if (g_tog_lock_player) g_ext->set_toggle_state(g_tog_lock_player, cfg.lock_player_while_refueling ? 1 : 0);
                if (g_tog_alt_key) g_ext->set_toggle_state(g_tog_alt_key, cfg.alternate_key ? 1 : 0);
                if (g_tog_hold_mode) g_ext->set_toggle_state(g_tog_hold_mode, cfg.hold_to_refuel ? 1 : 0);
            }
            if (g_ext->set_int && g_int_hold_ms) {
                g_ext->set_int(g_int_hold_ms, cfg.hold_duration_ms);
            }
            if (g_ext->set_list_index && g_lst_language) {
                g_ext->set_list_index(g_lst_language, get_locale_menu_index(cfg.language));
            }
            refresh_menu_texts(false);
        }

        void sync_hold_slider_visibility(bool hold_enabled) noexcept {
            if (!g_ext || !g_int_hold_ms) return;
            if (g_ext->size < offsetof(vise_menu_ext_v1, set_visible) + sizeof(g_ext->set_visible) || !g_ext->set_visible) {
                return;
            }
            const int vis = hold_enabled ? 1 : 0;
            if (vis == g_last_hold_vis) return;
            g_last_hold_vis = vis;
            g_ext->set_visible(g_int_hold_ms, vis);
        }

        bool try_attach_menu() {
            if (g_ext) return true;
            const vise_menu_ext_v1* ext = fetch_menu_ext();
            if (!ext) return false;

            const ModConfig& cfg = get_mod_config();
            update_active_locale(cfg.language);
            const LocalePack& loc = get_active_locale();

            if (ext->register_submenu(kPageId, loc.menu_title.c_str(), loc.menu_desc.c_str(), &g_sub_main) != VISE_OK) {
                return false;
            }

            seed_atomics_from_config(cfg);

            // 1. Fuel & Pouring
            ext->register_header(kPageId, loc.hdr_fuel.c_str(), &g_hdr_fuel);
            ext->register_float(kPageId, loc.capacity_label.c_str(), loc.capacity_desc.c_str(),
                static_cast<float>(cfg.gascan_capacity_liters), 1.0f, 200.0f, 1.0f,
                &on_capacity_changed, nullptr, &g_flt_capacity);
            ext->register_float(kPageId, loc.pour_rate_label.c_str(), loc.pour_rate_desc.c_str(),
                cfg.pour_rate_liters_per_sec, 0.05f, 25.0f, 0.05f,
                &on_pour_rate_changed, nullptr, &g_flt_pour_rate);
            ext->register_float(kPageId, loc.ui_interval_label.c_str(), loc.ui_interval_desc.c_str(),
                static_cast<float>(cfg.ui_update_interval_sec), 0.05f, 2.0f, 0.05f,
                &on_ui_interval_changed, nullptr, &g_flt_ui_interval);

            // 2. Detection Ranges
            ext->register_header(kPageId, loc.hdr_range.c_str(), &g_hdr_range);
            ext->register_float(kPageId, loc.dot_radius_label.c_str(), loc.dot_radius_desc.c_str(),
                cfg.dot_visible_radius_m, 1.0f, 15.0f, 0.1f,
                &on_dot_radius_changed, nullptr, &g_flt_dot_radius);
            ext->register_float(kPageId, loc.interact_radius_label.c_str(), loc.interact_radius_desc.c_str(),
                cfg.interact_radius_m, 0.5f, 5.0f, 0.1f,
                &on_interact_radius_changed, nullptr, &g_flt_interact_radius);

            // 3. Controls & Input
            ext->register_header(kPageId, loc.hdr_controls.c_str(), &g_hdr_controls);
            ext->register_toggle(kPageId, loc.lock_player_label.c_str(), loc.lock_player_desc.c_str(),
                cfg.lock_player_while_refueling ? 1 : 0,
                &on_lock_player_changed, nullptr, &g_tog_lock_player);
            ext->register_toggle(kPageId, loc.alt_key_label.c_str(), loc.alt_key_desc.c_str(),
                cfg.alternate_key ? 1 : 0,
                &on_alt_key_changed, nullptr, &g_tog_alt_key);
            ext->register_toggle(kPageId, loc.hold_mode_label.c_str(), loc.hold_mode_desc.c_str(),
                cfg.hold_to_refuel ? 1 : 0,
                &on_hold_mode_changed, nullptr, &g_tog_hold_mode);
            ext->register_int(kPageId, loc.hold_ms_label.c_str(), loc.hold_ms_desc.c_str(),
                cfg.hold_duration_ms, 100, 10000, 50,
                &on_hold_ms_changed, nullptr, &g_int_hold_ms);

            // 4. Gas Stations
            ext->register_header(kPageId, loc.hdr_stations.c_str(), &g_hdr_stations);
            ext->register_float(kPageId, loc.pump_price_label.c_str(), loc.pump_price_desc.c_str(),
                cfg.pump_price_per_liter, 0.0f, 50.0f, 0.01f,
                &on_pump_price_changed, nullptr, &g_flt_pump_price);
            ext->register_float(kPageId, loc.pump_dot_radius_label.c_str(), loc.pump_dot_radius_desc.c_str(),
                cfg.pump_dot_visible_radius_m, 1.0f, 15.0f, 0.1f,
                &on_pump_dot_radius_changed, nullptr, &g_flt_pump_dot_radius);
            ext->register_float(kPageId, loc.pump_interact_radius_label.c_str(), loc.pump_interact_radius_desc.c_str(),
                cfg.pump_interact_radius_m, 0.5f, 5.0f, 0.1f,
                &on_pump_interact_radius_changed, nullptr, &g_flt_pump_interact_radius);
            ext->register_action(kPageId, loc.add_station_label.c_str(), loc.add_station_desc.c_str(),
                &on_add_station_clicked, nullptr, &g_act_add_station);
            ext->register_action(kPageId, loc.rem_station_label.c_str(), loc.rem_station_desc.c_str(),
                &on_rem_station_clicked, nullptr, &g_act_rem_station);

            // 5. Configuration & Resets
            ext->register_header(kPageId, loc.hdr_actions.c_str(), &g_hdr_actions);
            ext->register_list(kPageId, loc.lang_label.c_str(), loc.lang_desc.c_str(),
                get_locale_menu_options(),
                static_cast<uint32_t>(get_locale_menu_option_count()),
                get_locale_menu_index(cfg.language),
                &on_language_changed, nullptr, &g_lst_language);
            ext->register_action(kPageId, loc.reset_settings_label.c_str(), loc.reset_settings_desc.c_str(),
                &on_reset_settings_clicked, nullptr, &g_act_reset_settings);
            ext->register_action(kPageId, loc.reset_overrides_label.c_str(), loc.reset_overrides_desc.c_str(),
                &on_reset_overrides_clicked, nullptr, &g_act_reset_overrides);
            ext->register_action(kPageId, loc.reset_stations_label.c_str(), loc.reset_stations_desc.c_str(),
                &on_reset_stations_clicked, nullptr, &g_act_reset_stations);
            ext->register_action(kPageId, loc.reset_all_label.c_str(), loc.reset_all_desc.c_str(),
                &on_reset_all_clicked, nullptr, &g_act_reset_all);

#ifndef NDEBUG
            // 6. Debug Tools (Debug builds only)
            ext->register_header(kPageId, "Debug Tools", &g_hdr_debug);
            ext->register_int(kPageId, "Target Fuel (L)",
                "Fuel level in liters to apply (automatically clamped to vehicle tank capacity).",
                g_dbg_target_liters.load(std::memory_order_relaxed), 0, 500, 1,
                &on_dbg_liters_changed, nullptr, &g_int_dbg_liters);
            ext->register_action(kPageId, "Set Vehicle Fuel",
                "Apply the selected fuel liters to your current or last vehicle.",
                &on_dbg_apply_fuel_clicked, nullptr, &g_act_dbg_apply_fuel);
            ext->register_int(kPageId, "Gas Can Fill (%)",
                "Fill percentage for the spawned Gas Can (0% to 100%, step 5%).",
                g_dbg_can_pct.load(std::memory_order_relaxed), 0, 100, 5,
                &on_dbg_can_pct_changed, nullptr, &g_int_dbg_can_pct);
            ext->register_action(kPageId, "Give Gas Can",
                "Equip a Gas Can filled to the selected percentage.",
                &on_dbg_give_can_clicked, nullptr, &g_act_dbg_give_can);
#endif

            g_ext = ext;
            {
                std::lock_guard lock(g_pending_mutex);
                g_accept_menu_callbacks = true;
            }
            g_last_applied_locale_code = loc.code;
            g_last_synced_revision = get_config_revision();
            g_last_hold_vis = -1;
            sync_hold_slider_visibility(cfg.hold_to_refuel);
            g_menu_host.log(VISE_LOG_INFO, "[GasCanRefuel] Registered settings submenu in vise-menu.");
            return true;
        }

    } // namespace

    void init_vise_menu(vise::Host host) {
        g_menu_host = host;
        g_attach_retry_timer = 0.0;
        try_attach_menu();
    }

    void tick_vise_menu(const vise::game::NativeInvoker& inv, vise::NativeHandle ped, double dt_sec) {
        const bool pause_open =
            inv.call<int>(vise::natives::MISC::_GET_PAUSE_STATE_FLAGS) != 0;
        if (pause_open) {
            g_game_was_paused = true;
            g_game_language_poll_timer = 0.0;
        }
        else {
            g_game_language_poll_timer += dt_sec;
            if (g_game_language_poll_timer >= 1.0 &&
                (!g_game_was_paused || g_game_language_poll_timer >= 2.0) &&
                get_mod_config().language == "auto") {
                g_game_language_poll_timer = 0.0;
                g_game_was_paused = false;
                vise::NativeCall call{};
                if (inv.call_raw(
                        vise::natives::LOCALIZATION::GET_CURRENT_LANGUAGE,
                        call) &&
                    call.ctx.return_count != 0u &&
                    update_active_locale_from_game(
                        get_mod_config().language,
                        static_cast<uint32_t>(call.return_u64()))) {
                    g_pending_menu_locale_refresh = true;
                }
            }
        }

        if (!g_ext) {
            g_attach_retry_timer += dt_sec;
            if (g_attach_retry_timer >= 1.0) {
                g_attach_retry_timer = 0.0;
                try_attach_menu();
            }
            if (!g_ext) return;
        }
        if (g_pending_menu_locale_refresh && !pause_open) {
            g_pending_menu_locale_refresh = false;
            refresh_menu_texts(true);
        }

        if (g_add_station_req.exchange(false, std::memory_order_acq_rel)) {
            if (inv.ready() && ped.valid()) {
                auto pos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
                add_gas_station_at(pos);
                g_last_synced_revision = get_config_revision();
            }
            return;
        }

        if (g_rem_station_req.exchange(false, std::memory_order_acq_rel)) {
            if (inv.ready() && ped.valid()) {
                auto pos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, ped, true);
                if (remove_nearest_gas_station(pos, 2.0f)) {
                    g_last_synced_revision = get_config_revision();
                }
            }
            return;
        }

        if (g_reset_all_req.exchange(false, std::memory_order_acq_rel)) {
            delete_mod_config_file();
            const ModConfig& cfg = get_mod_config();
            seed_atomics_from_config(cfg);
            sync_menu_rows_from_config(cfg);
            sync_hold_slider_visibility(cfg.hold_to_refuel);
            g_last_synced_revision = get_config_revision();
            return;
        }

        if (g_reset_settings_req.exchange(false, std::memory_order_acq_rel)) {
            if (!reset_settings_only()) return;
            const ModConfig& cfg = get_mod_config();
            seed_atomics_from_config(cfg);
            sync_menu_rows_from_config(cfg);
            sync_hold_slider_visibility(cfg.hold_to_refuel);
            g_last_synced_revision = get_config_revision();
            return;
        }

        if (g_reset_overrides_req.exchange(false, std::memory_order_acq_rel)) {
            reset_fuel_cap_overrides_only();
            g_last_synced_revision = get_config_revision();
            return;
        }

        if (g_reset_stations_req.exchange(false, std::memory_order_acq_rel)) {
            reset_gas_stations_only();
            g_last_synced_revision = get_config_revision();
            return;
        }

#ifndef NDEBUG
        if (g_dbg_apply_fuel_req.exchange(false, std::memory_order_acq_rel)) {
            if (inv.ready()) {
                auto veh = find_nearest_vehicle(inv);
                if (veh.valid() && inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, veh)) {
                    float cap = 0.0f, lvl = 0.0f;
                    inv.call<void>(vise::natives::VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL, veh, &cap, &lvl);
                    if (cap > 0.1f) {
                        float req_liters = static_cast<float>(g_dbg_target_liters.load(std::memory_order_relaxed));
                        float clamped_liters = std::clamp(req_liters, 0.0f, cap);
                        float frac = std::clamp(clamped_liters / cap, 0.0f, 1.0f);
                        inv.call<void>(vise::natives::VEHICLE::_SET_PETROL_LEVEL_FRACTION, veh, frac);

                        char msg[160]{};
                        std::snprintf(msg, sizeof(msg),
                            "[GasCanRefuel][DEBUG] Vehicle fuel set to %.2f / %.2f L (requested %.0f L).",
                            clamped_liters, cap, req_liters);
                        g_menu_host.log(VISE_LOG_INFO, msg);
                    }
                }
            }
            return;
        }

        if (g_dbg_give_can_req.exchange(false, std::memory_order_acq_rel)) {
            if (inv.ready() && ped.valid()) {
                int32_t pct = std::clamp(g_dbg_can_pct.load(std::memory_order_relaxed), 0, 100);
                uint32_t ammo = static_cast<uint32_t>(std::llround((static_cast<double>(pct) / 100.0) * kGasCanMaxAmmo));
                ammo = std::clamp(ammo, 1u, 1000u);

                g_dbg_give_pending = true;
                g_dbg_give_ammo = ammo;
                g_dbg_give_pct = pct;
                g_dbg_give_delay = 0.0;
                g_dbg_give_removed = false;
            }
            return;
        }

        if (g_dbg_give_pending) {
            if (!g_dbg_give_removed) {
                const auto ready_status =
                    poll_gascan_inventory_ready(ped);
                if (ready_status == GasCanAcquireStatus::pending) return;
                if (ready_status == GasCanAcquireStatus::failed) {
                    g_menu_host.log(VISE_LOG_WARN,
                        "[GasCanRefuel][DEBUG] Give Gas Can -> FAILED "
                        "(ammo inventory node not found)");
                    g_dbg_give_pending = false;
                    return;
                }

                alignas(16) vise::NativeHandle guid{};
                if (inv.call<bool>(
                        vise::natives::WEAPON::_GET_CURRENT_PED_WEAPON_GUID,
                        ped, &guid) &&
                    (guid.lo != 0 || guid.hi != 0)) {
                    inv.call<void>(
                        vise::natives::WEAPON::_REMOVE_WEAPON_FROM_PED_BY_GUID,
                        ped, &guid, false, static_cast<uint32_t>(0));
                }
                g_dbg_give_removed = true;
                g_dbg_give_delay = 0.12;
                return;
            }

            g_dbg_give_delay -= dt_sec;
            if (g_dbg_give_delay <= 0.0) {
                const auto status =
                    poll_gascan_acquire(ped, g_dbg_give_ammo);
                if (status == GasCanAcquireStatus::succeeded) {
                    char msg[144]{};
                    std::snprintf(msg, sizeof(msg),
                        "[GasCanRefuel][DEBUG] Give Gas Can "
                        "(%d%% -> ammo=%u) -> OK",
                        g_dbg_give_pct, g_dbg_give_ammo);
                    g_menu_host.log(VISE_LOG_INFO, msg);
                    g_dbg_give_pending = false;
                    g_dbg_give_ammo = 0u;
                }
                else if (status == GasCanAcquireStatus::pending) {
                    g_dbg_give_delay = 0.05;
                }
                else {
                    char msg[144]{};
                    std::snprintf(msg, sizeof(msg),
                        "[GasCanRefuel][DEBUG] Give Gas Can "
                        "(%d%% -> ammo=%u) -> FAILED",
                        g_dbg_give_pct, g_dbg_give_ammo);
                    g_menu_host.log(VISE_LOG_WARN, msg);
                    g_dbg_give_pending = false;
                    g_dbg_give_ammo = 0u;
                }
            }
            return;
        }
#endif

        if (g_ui_dirty.exchange(false, std::memory_order_acq_rel)) {
            ModConfig updated{};
            {
                std::lock_guard lock(g_pending_mutex);
                updated.language = get_locale_setting_from_menu_index(
                    g_pending_lang_idx.load(std::memory_order_relaxed));
                updated.gascan_capacity_liters =
                    static_cast<double>(g_pending_capacity.load(std::memory_order_relaxed));
                updated.pour_rate_liters_per_sec =
                    g_pending_pour_rate.load(std::memory_order_relaxed);
                updated.pump_price_per_liter =
                    g_pending_pump_price.load(std::memory_order_relaxed);
                updated.pump_dot_visible_radius_m =
                    g_pending_pump_dot_radius.load(std::memory_order_relaxed);
                updated.pump_interact_radius_m =
                    g_pending_pump_interact_radius.load(std::memory_order_relaxed);
                updated.dot_visible_radius_m =
                    g_pending_dot_radius.load(std::memory_order_relaxed);
                updated.interact_radius_m =
                    g_pending_interact_radius.load(std::memory_order_relaxed);
                updated.ui_update_interval_sec =
                    static_cast<double>(g_pending_ui_interval.load(std::memory_order_relaxed));
                updated.lock_player_while_refueling =
                    g_pending_lock_player.load(std::memory_order_relaxed);
                updated.alternate_key =
                    g_pending_alt_key.load(std::memory_order_relaxed);
                updated.hold_to_refuel =
                    g_pending_hold_mode.load(std::memory_order_relaxed);
                updated.hold_duration_ms =
                    g_pending_hold_ms.load(std::memory_order_relaxed);
            }

            if (!apply_and_save_mod_config(updated)) return;

            const ModConfig& cfg = get_mod_config();
            if (g_ext->set_float && g_flt_dot_radius) {
                g_ext->set_float(g_flt_dot_radius, cfg.dot_visible_radius_m);
            }
            if (g_ext->set_float && g_flt_pump_dot_radius) {
                g_ext->set_float(g_flt_pump_dot_radius, cfg.pump_dot_visible_radius_m);
            }
            refresh_menu_texts(false);
            sync_hold_slider_visibility(cfg.hold_to_refuel);
            g_last_synced_revision = get_config_revision();
            return;
        }

        const uint32_t rev = get_config_revision();
        if (rev != g_last_synced_revision) {
            const ModConfig& cfg = get_mod_config();
            seed_atomics_from_config(cfg);
            sync_menu_rows_from_config(cfg);
            sync_hold_slider_visibility(cfg.hold_to_refuel);
            g_last_synced_revision = rev;
        }
    }

    void shutdown_vise_menu() noexcept {
        {
            std::lock_guard lock(g_pending_mutex);
            g_accept_menu_callbacks = false;
        }
        if (g_ext) {
            auto unreg_item = [&](vise_menu_ext_handle_t& h) {
                if (h && g_ext->unregister_item) {
                    g_ext->unregister_item(h);
                }
                h = 0;
                };
#ifndef NDEBUG
            unreg_item(g_act_dbg_give_can);
            unreg_item(g_int_dbg_can_pct);
            unreg_item(g_act_dbg_apply_fuel);
            unreg_item(g_int_dbg_liters);
            unreg_item(g_hdr_debug);
#endif
            unreg_item(g_act_reset_all);
            unreg_item(g_act_reset_stations);
            unreg_item(g_act_reset_overrides);
            unreg_item(g_act_reset_settings);
            unreg_item(g_lst_language);
            unreg_item(g_hdr_actions);
            unreg_item(g_act_rem_station);
            unreg_item(g_act_add_station);
            unreg_item(g_flt_pump_interact_radius);
            unreg_item(g_flt_pump_dot_radius);
            unreg_item(g_flt_pump_price);
            unreg_item(g_hdr_stations);
            unreg_item(g_int_hold_ms);
            unreg_item(g_tog_hold_mode);
            unreg_item(g_tog_alt_key);
            unreg_item(g_tog_lock_player);
            unreg_item(g_hdr_controls);
            unreg_item(g_flt_interact_radius);
            unreg_item(g_flt_dot_radius);
            unreg_item(g_hdr_range);
            unreg_item(g_flt_ui_interval);
            unreg_item(g_flt_pour_rate);
            unreg_item(g_flt_capacity);
            unreg_item(g_hdr_fuel);

            if (g_sub_main && g_ext->unregister_submenu) {
                g_ext->unregister_submenu(g_sub_main);
            }
            g_sub_main = 0;
            g_ext = nullptr;
        }
        g_last_hold_vis = -1;
        g_last_synced_revision = 0u;
        g_game_language_poll_timer = 0.0;
        g_game_was_paused = false;
        g_pending_menu_locale_refresh = false;
        g_last_applied_locale_code.clear();
        g_menu_host = vise::Host(nullptr);
    }

} // namespace gascan
