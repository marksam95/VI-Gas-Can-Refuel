#include "mod_config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>

namespace gascan {

    namespace {

        vise::Host g_cfg_host(nullptr);
        ModConfig g_config{};
        std::unordered_map<uint64_t, FuelCapOverride> g_cap_overrides;

        std::filesystem::file_time_type g_ini_last_write{};
        bool g_ini_loaded_once = false;
        double g_ini_poll_timer = 0.0;
        uint32_t g_config_revision = 0u;

        constexpr uint64_t rotl64(uint64_t x, int8_t r) noexcept {
            return (x << r) | (x >> (64 - r));
        }

        constexpr uint64_t fmix64(uint64_t k) noexcept {
            k ^= k >> 33;
            k *= 0xff51afd7ed558ccdULL;
            k ^= k >> 33;
            k *= 0xc4ceb9fe1a85ec53ULL;
            k ^= k >> 33;
            return k;
        }

        uint64_t murmur3_64_model(const char* str) noexcept {
            std::string norm;
            for (const char* p = str; *p != '\0'; ++p) {
                unsigned char c = static_cast<unsigned char>(*p);
                if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
                else if (c == '\\') c = '/';
                norm.push_back(static_cast<char>(c));
            }

            const size_t len = norm.size();
            const size_t nblocks = len / 16;
            uint64_t h1 = 0ULL;
            uint64_t h2 = 0ULL;

            constexpr uint64_t c1 = 0x87c37b91114253d5ULL;
            constexpr uint64_t c2 = 0x4cf5ad432745937fULL;

            const auto* data = reinterpret_cast<const uint8_t*>(norm.data());
            for (size_t i = 0; i < nblocks; ++i) {
                uint64_t k1 = 0, k2 = 0;
                std::memcpy(&k1, data + i * 16, 8);
                std::memcpy(&k2, data + i * 16 + 8, 8);

                k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
                h1 = rotl64(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729ULL;

                k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2;
                h2 = rotl64(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5ULL;
            }

            const uint8_t* tail = data + nblocks * 16;
            uint64_t k1 = 0, k2 = 0;
            switch (len & 15) {
            case 15: k2 ^= static_cast<uint64_t>(tail[14]) << 48; [[fallthrough]];
            case 14: k2 ^= static_cast<uint64_t>(tail[13]) << 40; [[fallthrough]];
            case 13: k2 ^= static_cast<uint64_t>(tail[12]) << 32; [[fallthrough]];
            case 12: k2 ^= static_cast<uint64_t>(tail[11]) << 24; [[fallthrough]];
            case 11: k2 ^= static_cast<uint64_t>(tail[10]) << 16; [[fallthrough]];
            case 10: k2 ^= static_cast<uint64_t>(tail[9]) << 8; [[fallthrough]];
            case 9:  k2 ^= static_cast<uint64_t>(tail[8]) << 0;
                k2 *= c2; k2 = rotl64(k2, 33); k2 *= c1; h2 ^= k2; [[fallthrough]];
            case 8:  k1 ^= static_cast<uint64_t>(tail[7]) << 56; [[fallthrough]];
            case 7:  k1 ^= static_cast<uint64_t>(tail[6]) << 48; [[fallthrough]];
            case 6:  k1 ^= static_cast<uint64_t>(tail[5]) << 40; [[fallthrough]];
            case 5:  k1 ^= static_cast<uint64_t>(tail[4]) << 32; [[fallthrough]];
            case 4:  k1 ^= static_cast<uint64_t>(tail[3]) << 24; [[fallthrough]];
            case 3:  k1 ^= static_cast<uint64_t>(tail[2]) << 16; [[fallthrough]];
            case 2:  k1 ^= static_cast<uint64_t>(tail[1]) << 8; [[fallthrough]];
            case 1:  k1 ^= static_cast<uint64_t>(tail[0]) << 0;
                k1 *= c1; k1 = rotl64(k1, 31); k1 *= c2; h1 ^= k1;
            }

            h1 ^= static_cast<uint64_t>(len);
            h2 ^= static_cast<uint64_t>(len);
            h1 += h2;
            h2 += h1;
            h1 = fmix64(h1);
            h2 = fmix64(h2);
            return h1 + h2;
        }

        std::string to_lower_ascii(std::string s) {
            for (char& c : s) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        }

        void trim_inplace(std::string& s) {
            size_t a = s.find_first_not_of(" \t\r\n");
            size_t b = s.find_last_not_of(" \t\r\n");
            s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
        }

        std::filesystem::path get_ini_file_path() {
            HMODULE hMod = nullptr;
            GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(&get_ini_file_path),
                &hMod
            );
            char path_buf[MAX_PATH]{};
            GetModuleFileNameA(hMod, path_buf, MAX_PATH);
            std::filesystem::path p(path_buf);
            return p.parent_path() / "GasCanRefuel.ini";
        }

        void write_default_ini(const std::filesystem::path& file_path) {
            std::ofstream out(file_path);
            if (!out.is_open()) return;

            out << "; GasCanRefuel - Configuration File (Hot-Reloadable)\n\n"
                << "[Settings]\n"
                << "; Total Jerry Can capacity in liters (default: 15.0)\n"
                << "GasCanCapacityLiters = 15.0\n\n"
                << "; Pouring speed in liters per second (default: 0.5)\n"
                << "PourRateLitersPerSec = 0.5\n\n"
                << "; Maximum distance in meters at which the fuel cap dot is visible (default: 3.5)\n"
                << "DotVisibleRadiusM = 3.5\n\n"
                << "; Maximum distance in meters to interact with the fuel cap (default: 1.0)\n"
                << "InteractRadiusM = 1.0\n\n"
                << "; Prompt text refresh interval in seconds while pouring (default: 0.25)\n"
                << "UiUpdateIntervalSec = 0.25\n\n"
                << "; Lock non-essential player inputs while refueling: 1 = enabled, 0 = disabled (default: 1)\n"
                << "LockPlayerWhileRefueling = 1\n\n"
                << "; Use alternate interact prompt key to avoid vehicle entry conflicts: 1 = alternate (0xC0B37A4C), 0 = default (0x86466347) (default: 1)\n"
                << "AlternateKey = 1\n\n"
                << "; Refuel control mode: 0 = single press toggle, 1 = hold to pour & release to stop (default: 0)\n"
                << "HoldToRefuel = 0\n\n"
                << "; Hold duration in milliseconds required to start pouring when HoldToRefuel = 1 (default: 550)\n"
                << "HoldDurationMs = 550\n\n"
                << "[FuelCapOverrides]\n"
                << "; Fine-tune fuel cap position for specific vehicles\n"
                << "; Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]\n"
                << "; Example:\n"
                << "; digger = 0.25\n";
        }

        bool parse_bool_value(const std::string& val, bool fallback) {
            std::string low = to_lower_ascii(val);
            if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
            if (low == "0" || low == "false" || low == "no" || low == "off") return false;
            return fallback;
        }

    } // namespace

    void init_mod_config(vise::Host host) noexcept {
        g_cfg_host = host;
    }

    const ModConfig& get_mod_config() noexcept {
        return g_config;
    }

    uint32_t get_config_revision() noexcept {
        return g_config_revision;
    }

    bool find_fuel_cap_override(uint64_t model_hash, FuelCapOverride& out_override) noexcept {
        auto it = g_cap_overrides.find(model_hash);
        if (it == g_cap_overrides.end()) {
            it = g_cap_overrides.find(static_cast<uint64_t>(static_cast<uint32_t>(model_hash)));
        }
        if (it != g_cap_overrides.end()) {
            out_override = it->second;
            return true;
        }
        return false;
    }

    void poll_hot_reload_config(double dt_sec) {
        g_ini_poll_timer += dt_sec;
        if (g_ini_loaded_once && g_ini_poll_timer < 1.0) {
            return;
        }
        g_ini_poll_timer = 0.0;

        std::error_code ec;
        const auto file_path = get_ini_file_path();

        if (!std::filesystem::exists(file_path, ec)) {
            if (!g_ini_loaded_once) {
                write_default_ini(file_path);
                g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
                g_ini_loaded_once = true;
            }
            return;
        }

        auto write_time = std::filesystem::last_write_time(file_path, ec);
        if (ec || (g_ini_loaded_once && write_time == g_ini_last_write)) {
            return;
        }

        std::ifstream in(file_path);
        if (!in.is_open()) return;

        ModConfig parsed_cfg{};
        std::unordered_map<uint64_t, FuelCapOverride> parsed_overrides;
        std::string current_section = "settings";
        std::string line;

        while (std::getline(in, line)) {
            auto comment_pos = line.find_first_of("#;");
            if (comment_pos != std::string::npos) line.erase(comment_pos);
            trim_inplace(line);
            if (line.empty()) continue;

            if (line.front() == '[' && line.back() == ']') {
                current_section = to_lower_ascii(line.substr(1, line.size() - 2));
                trim_inplace(current_section);
                continue;
            }

            auto eq_pos = line.find('=');
            if (eq_pos == std::string::npos) continue;

            std::string key_str = line.substr(0, eq_pos);
            std::string val_str = line.substr(eq_pos + 1);
            trim_inplace(key_str);
            trim_inplace(val_str);
            if (key_str.empty() || val_str.empty()) continue;

            if (current_section == "settings") {
                std::string key_low = to_lower_ascii(key_str);
                try {
                    if (key_low == "gascancapacityliters") {
                        parsed_cfg.gascan_capacity_liters = std::clamp(std::stod(val_str), 1.0, 200.0);
                    }
                    else if (key_low == "pourrateliterspersec") {
                        parsed_cfg.pour_rate_liters_per_sec = std::clamp(std::stof(val_str), 0.05f, 25.0f);
                    }
                    else if (key_low == "dotvisibleradiusm") {
                        parsed_cfg.dot_visible_radius_m = std::clamp(std::stof(val_str), 1.0f, 15.0f);
                    }
                    else if (key_low == "interactradiusm") {
                        parsed_cfg.interact_radius_m = std::clamp(std::stof(val_str), 0.5f, 5.0f);
                    }
                    else if (key_low == "uiupdateintervalsec") {
                        parsed_cfg.ui_update_interval_sec = std::clamp(std::stod(val_str), 0.05, 2.0);
                    }
                    else if (key_low == "lockplayerwhilerefueling") {
                        parsed_cfg.lock_player_while_refueling = parse_bool_value(val_str, true);
                    }
                    else if (key_low == "alternatekey") {
                        parsed_cfg.alternate_key = parse_bool_value(val_str, true);
                    }
                    else if (key_low == "holdtorefuel") {
                        parsed_cfg.hold_to_refuel = parse_bool_value(val_str, false);
                    }
                    else if (key_low == "holddurationms") {
                        parsed_cfg.hold_duration_ms = std::clamp(std::stoi(val_str), 100, 10000);
                    }
                }
                catch (...) {}
            }
            else if (current_section == "fuelcapoverrides" || current_section == "overrides") {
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
                            parsed_overrides[model_hash] = ov;
                        }
                    }
                    catch (...) {}
                }
                else {
                    uint64_t name_hash = murmur3_64_model(key_str.c_str());
                    if (name_hash != 0u) {
                        parsed_overrides[name_hash] = ov;
                    }
                }
            }
        }

        if (parsed_cfg.dot_visible_radius_m < parsed_cfg.interact_radius_m) {
            parsed_cfg.dot_visible_radius_m = parsed_cfg.interact_radius_m;
        }

        g_config = parsed_cfg;
        g_cap_overrides = std::move(parsed_overrides);
        g_ini_last_write = write_time;
        g_ini_loaded_once = true;
        ++g_config_revision;

        char msg[208]{};
        std::snprintf(msg, sizeof(msg),
            "[GasCanRefuel] Config reloaded (cap=%.1fL, rate=%.2fL/s, dot=%.1fm, interact=%.1fm, lock=%d, altKey=%d, hold=%d/%dms, overrides=%zu).",
            g_config.gascan_capacity_liters,
            g_config.pour_rate_liters_per_sec,
            g_config.dot_visible_radius_m,
            g_config.interact_radius_m,
            g_config.lock_player_while_refueling ? 1 : 0,
            g_config.alternate_key ? 1 : 0,
            g_config.hold_to_refuel ? 1 : 0,
            g_config.hold_duration_ms,
            g_cap_overrides.size());
        g_cfg_host.log(VISE_LOG_DEBUG, msg);
    }

    void apply_and_save_mod_config(const ModConfig& new_cfg) {
        ModConfig clamped = new_cfg;
        clamped.gascan_capacity_liters = std::clamp(clamped.gascan_capacity_liters, 1.0, 200.0);
        clamped.pour_rate_liters_per_sec = std::clamp(clamped.pour_rate_liters_per_sec, 0.05f, 25.0f);
        clamped.dot_visible_radius_m = std::clamp(clamped.dot_visible_radius_m, 1.0f, 15.0f);
        clamped.interact_radius_m = std::clamp(clamped.interact_radius_m, 0.5f, 5.0f);
        if (clamped.dot_visible_radius_m < clamped.interact_radius_m) {
            clamped.dot_visible_radius_m = clamped.interact_radius_m;
        }
        clamped.ui_update_interval_sec = std::clamp(clamped.ui_update_interval_sec, 0.05, 2.0);
        clamped.hold_duration_ms = std::clamp(clamped.hold_duration_ms, 100, 10000);

        std::error_code ec;
        const auto file_path = get_ini_file_path();

        // Preserve existing [FuelCapOverrides] section from disk if present
        std::string preserved_overrides;
        if (std::filesystem::exists(file_path, ec)) {
            std::ifstream in(file_path);
            if (in.is_open()) {
                std::string line;
                bool in_overrides = false;
                while (std::getline(in, line)) {
                    std::string trimmed = line;
                    trim_inplace(trimmed);
                    if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
                        std::string sec = to_lower_ascii(trimmed.substr(1, trimmed.size() - 2));
                        trim_inplace(sec);
                        in_overrides = (sec == "fuelcapoverrides" || sec == "overrides");
                    }
                    if (in_overrides) {
                        preserved_overrides += line;
                        preserved_overrides += '\n';
                    }
                }
            }
        }

        std::ofstream out(file_path, std::ios::out | std::ios::trunc);
        if (out.is_open()) {
            out << "; GasCanRefuel - Configuration File (Hot-Reloadable)\n\n"
                << "[Settings]\n"
                << "; Total Jerry Can capacity in liters (default: 15.0)\n"
                << "GasCanCapacityLiters = " << clamped.gascan_capacity_liters << "\n\n"
                << "; Pouring speed in liters per second (default: 0.5)\n"
                << "PourRateLitersPerSec = " << clamped.pour_rate_liters_per_sec << "\n\n"
                << "; Maximum distance in meters at which the fuel cap dot is visible (default: 3.5)\n"
                << "DotVisibleRadiusM = " << clamped.dot_visible_radius_m << "\n\n"
                << "; Maximum distance in meters to interact with the fuel cap (default: 1.0)\n"
                << "InteractRadiusM = " << clamped.interact_radius_m << "\n\n"
                << "; Prompt text refresh interval in seconds while pouring (default: 0.25)\n"
                << "UiUpdateIntervalSec = " << clamped.ui_update_interval_sec << "\n\n"
                << "; Lock non-essential player inputs while refueling: 1 = enabled, 0 = disabled (default: 1)\n"
                << "LockPlayerWhileRefueling = " << (clamped.lock_player_while_refueling ? 1 : 0) << "\n\n"
                << "; Use alternate interact prompt key to avoid vehicle entry conflicts: 1 = alternate (0xC0B37A4C), 0 = default (0x86466347) (default: 1)\n"
                << "AlternateKey = " << (clamped.alternate_key ? 1 : 0) << "\n\n"
                << "; Refuel control mode: 0 = single press toggle, 1 = hold to pour & release to stop (default: 0)\n"
                << "HoldToRefuel = " << (clamped.hold_to_refuel ? 1 : 0) << "\n\n"
                << "; Hold duration in milliseconds required to start pouring when HoldToRefuel = 1 (default: 550)\n"
                << "HoldDurationMs = " << clamped.hold_duration_ms << "\n\n";

            if (!preserved_overrides.empty()) {
                out << preserved_overrides;
            }
            else {
                out << "[FuelCapOverrides]\n"
                    << "; Fine-tune fuel cap position for specific vehicles\n"
                    << "; Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]\n"
                    << "; Example:\n"
                    << "; digger = 0.25\n";
            }
            out.flush();
        }

        g_config = clamped;
        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;
    }

    void reset_mod_config_to_defaults() {
        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (std::filesystem::exists(file_path, ec)) {
            std::filesystem::remove(file_path, ec);
        }

        g_config = ModConfig{};
        write_default_ini(file_path);
        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;

        g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] Configuration reset to defaults.");
    }
} // namespace gascan
