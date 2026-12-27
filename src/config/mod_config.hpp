#pragma once

#include <cstdint>
#include <string>
#include <vise_game.hpp>

namespace gascan {

    struct ModConfig {
        std::string language = "auto";
        double gascan_capacity_liters = 15.0;
        float pour_rate_liters_per_sec = 0.5f;
        float dot_visible_radius_m = 3.5f;
        float interact_radius_m = 1.0f;
        double ui_update_interval_sec = 0.25;
        bool lock_player_while_refueling = true;
        bool alternate_key = true;
        bool hold_to_refuel = false;
        int32_t hold_duration_ms = 550;
    };

    struct FuelCapOverride {
        float outward_nudge = 0.0f;
        float offset_x = 0.0f;
        float offset_y = 0.0f;
        float offset_z = 0.0f;
    };

    void init_mod_config(vise::Host host) noexcept;
    void poll_hot_reload_config(double dt_sec);

    const ModConfig& get_mod_config() noexcept;
    uint32_t get_config_revision() noexcept;
    bool find_fuel_cap_override(uint64_t model_hash, FuelCapOverride& out_override) noexcept;

    void apply_and_save_mod_config(const ModConfig& new_cfg);
    void reset_mod_config_to_defaults();
    void delete_mod_config_file();

} // namespace gascan
