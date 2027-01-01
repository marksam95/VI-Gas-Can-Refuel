#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace gascan {

    struct LocalePack {
        std::string code;
        std::string native_name;

        // 3D World Interaction Prompts - Vehicles
        std::string prompt_refuel;
        std::string prompt_tank_full;
        std::string prompt_can_empty;
        std::string prompt_stop;
        std::string prompt_can;

        // 3D World Interaction Prompts - Gas Stations
        std::string prompt_refill_can;
        std::string prompt_can_full;
        std::string prompt_no_money;

        // VISE Menu - Submenu & Headers
        std::string menu_title;
        std::string menu_desc;
        std::string hdr_fuel;
        std::string hdr_range;
        std::string hdr_controls;
        std::string hdr_stations;
        std::string hdr_actions;

        // VISE Menu - Fuel & Pouring
        std::string capacity_label;
        std::string capacity_desc;
        std::string pour_rate_label;
        std::string pour_rate_desc;
        std::string ui_interval_label;
        std::string ui_interval_desc;

        // VISE Menu - Detection Ranges
        std::string dot_radius_label;
        std::string dot_radius_desc;
        std::string interact_radius_label;
        std::string interact_radius_desc;

        // VISE Menu - Controls & Input
        std::string lock_player_label;
        std::string lock_player_desc;
        std::string alt_key_label;
        std::string alt_key_desc;
        std::string hold_mode_label;
        std::string hold_mode_desc;
        std::string hold_ms_label;
        std::string hold_ms_desc;

        // VISE Menu - Gas Stations (Gas Can Refill Only)
        std::string pump_price_label;
        std::string pump_price_desc;
        std::string pump_dot_radius_label;
        std::string pump_dot_radius_desc;
        std::string pump_interact_radius_label;
        std::string pump_interact_radius_desc;
        std::string add_station_label;
        std::string add_station_desc;
        std::string rem_station_label;
        std::string rem_station_desc;

        // VISE Menu - Configuration & Resets
        std::string lang_label;
        std::string lang_desc;
        std::string lang_auto_option;
        std::string reset_settings_label;
        std::string reset_settings_desc;
        std::string reset_overrides_label;
        std::string reset_overrides_desc;
        std::string reset_stations_label;
        std::string reset_stations_desc;
        std::string reset_all_label;
        std::string reset_all_desc;
    };

    void update_active_locale(std::string_view lang_setting);
    bool update_active_locale_from_game(
        std::string_view lang_setting, uint32_t language_hash);
    const LocalePack& get_active_locale() noexcept;

    size_t get_locale_menu_option_count() noexcept;
    const char* const* get_locale_menu_options() noexcept;
    int32_t get_locale_menu_index(std::string_view lang_setting);
    const char* get_locale_setting_from_menu_index(int32_t index) noexcept;

} // namespace gascan
