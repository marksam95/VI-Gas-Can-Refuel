#include "mod_config.hpp"
#include "default_gas_stations.gen.hpp"
#include "../lang/_localization.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace gascan {

    namespace {

        vise::Host g_cfg_host(nullptr);
        ModConfig g_config{};
        std::unordered_map<uint64_t, FuelCapOverride> g_cap_overrides;
        std::vector<GasStationEntry> g_gas_stations;

        std::filesystem::file_time_type g_ini_last_write{};
        bool g_ini_loaded_once = false;
        double g_ini_poll_timer = 0.0;
        uint32_t g_config_revision = 0u;

        std::string trim_copy_ascii(std::string_view sv) {
            size_t a = sv.find_first_not_of(" \t\r\n");
            if (a == std::string_view::npos) return {};
            size_t b = sv.find_last_not_of(" \t\r\n");
            return std::string(sv.substr(a, b - a + 1));
        }

        std::vector<GasStationEntry> parse_stations_from_ini_text(std::string_view text) {
            std::vector<GasStationEntry> list;
            std::istringstream iss{ std::string(text) };
            std::string line;
            while (std::getline(iss, line)) {
                auto cpos = line.find_first_of("#;");
                if (cpos != std::string::npos) line.erase(cpos);
                std::string trimmed = trim_copy_ascii(line);
                if (trimmed.empty() || (trimmed.front() == '[' && trimmed.back() == ']')) continue;

                auto eq = trimmed.find('=');
                if (eq == std::string::npos) continue;

                std::string name = trim_copy_ascii(std::string_view(trimmed).substr(0, eq));
                std::string val = trim_copy_ascii(std::string_view(trimmed).substr(eq + 1));
                if (name.empty() || val.empty()) continue;

                std::replace(val.begin(), val.end(), ',', ' ');
                std::istringstream viss(val);
                GasStationEntry st{};
                st.name = std::move(name);
                if (viss >> st.x >> st.y >> st.z) {
                    list.push_back(std::move(st));
                }
            }
            return list;
        }

        std::vector<GasStationEntry> make_default_gas_stations() {
            return parse_stations_from_ini_text(kDefaultGasStationsIni);
        }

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
            const DWORD path_len = GetModuleFileNameA(hMod, path_buf, MAX_PATH);
            if (hMod == nullptr || path_len == 0 || path_len >= MAX_PATH) return {};
            std::filesystem::path p(path_buf);
            return p.parent_path() / "GasCanRefuel.ini";
        }

        std::string extract_raw_section(const std::filesystem::path& file_path, const char* target_sec_a, const char* target_sec_b = nullptr) {
            std::error_code ec;
            if (!std::filesystem::exists(file_path, ec)) return {};

            std::ifstream in(file_path);
            if (!in.is_open()) return {};

            std::string result;
            std::string line;
            bool in_target = false;

            while (std::getline(in, line)) {
                std::string trimmed = line;
                trim_inplace(trimmed);
                if (!trimmed.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
                    std::string sec = to_lower_ascii(trimmed.substr(1, trimmed.size() - 2));
                    trim_inplace(sec);
                    in_target = (sec == target_sec_a) || (target_sec_b && sec == target_sec_b);
                }
                if (in_target) {
                    result += line;
                    result += '\n';
                }
            }
            return result;
        }

        std::string get_default_stations_clean_block() {
            std::string s = trim_copy_ascii(kDefaultGasStationsIni);
            if (!s.empty()) s += '\n';
            return s;
        }

        std::string remove_station_line_from_block(const std::string& raw_block, const std::string& station_name) {
            std::istringstream iss(raw_block);
            std::ostringstream oss;
            std::string line;
            while (std::getline(iss, line)) {
                std::string check = line;
                auto cpos = check.find_first_of("#;");
                if (cpos != std::string::npos) check.erase(cpos);
                auto eq = check.find('=');
                if (eq != std::string::npos) {
                    std::string lhs = trim_copy_ascii(std::string_view(check).substr(0, eq));
                    if (lhs == station_name) {
                        continue;
                    }
                }
                oss << line << '\n';
            }
            return oss.str();
        }

        bool write_full_ini(const std::filesystem::path& file_path, const ModConfig& cfg,
            const std::string& overrides_block, const std::string& stations_block) {
            std::filesystem::path temp_path = file_path;
            temp_path += ".tmp";
            std::ofstream out(temp_path, std::ios::out | std::ios::trunc);
            if (!out.is_open()) return false;

            out << "; GasCanRefuel - Configuration File (Hot-Reloadable)\n\n"
                << "[Settings]\n"
                << "; ; Menu and custom prompt language: auto = detect active game language (with Windows UI fallback), or ISO code like en, it (default: auto)\n"
                << "Language = " << cfg.language << "\n\n"
                << "; Total Gas Can capacity in liters (default: 15.0)\n"
                << "GasCanCapacityLiters = " << cfg.gascan_capacity_liters << "\n\n"
                << "; Pouring speed in liters per second (default: 0.5)\n"
                << "PourRateLitersPerSec = " << cfg.pour_rate_liters_per_sec << "\n\n"
                << "; Fuel price per liter when refilling Gas Can at gas stations, 0.0 = free (default: 1.13)\n"
                << "PumpPricePerLiter = " << cfg.pump_price_per_liter << "\n\n"
                << "; Maximum distance in meters at which the vehicle fuel cap dot is visible (default: 3.5)\n"
                << "DotVisibleRadiusM = " << cfg.dot_visible_radius_m << "\n\n"
                << "; Maximum distance in meters to interact with the vehicle fuel cap (default: 1.0)\n"
                << "InteractRadiusM = " << cfg.interact_radius_m << "\n\n"
                << "; Maximum distance in meters at which the gas pump refill dot is visible (default: 3.5)\n"
                << "PumpDotVisibleRadiusM = " << cfg.pump_dot_visible_radius_m << "\n\n"
                << "; Maximum distance in meters to interact with a gas pump to refill the Gas Can (default: 1.0)\n"
                << "PumpInteractRadiusM = " << cfg.pump_interact_radius_m << "\n\n"
                << "; Prompt text refresh interval in seconds while pouring (default: 0.25)\n"
                << "UiUpdateIntervalSec = " << cfg.ui_update_interval_sec << "\n\n"
                << "; Lock non-essential player inputs while refueling: 1 = enabled, 0 = disabled (default: 1)\n"
                << "LockPlayerWhileRefueling = " << (cfg.lock_player_while_refueling ? 1 : 0) << "\n\n"
                << "; Use alternate interact prompt key to avoid vehicle entry conflicts: 1 = alternate (0xC0B37A4C), 0 = default (0x86466347) (default: 1)\n"
                << "AlternateKey = " << (cfg.alternate_key ? 1 : 0) << "\n\n"
                << "; Refuel control mode: 0 = single press toggle, 1 = hold to pour & release to stop (default: 0)\n"
                << "HoldToRefuel = " << (cfg.hold_to_refuel ? 1 : 0) << "\n\n"
                << "; Hold duration in milliseconds required to start pouring when HoldToRefuel = 1 (default: 550)\n"
                << "HoldDurationMs = " << cfg.hold_duration_ms << "\n\n";

            if (!overrides_block.empty()) {
                std::string clean_ov = trim_copy_ascii(overrides_block);
                out << clean_ov << "\n\n";
            }
            else {
                out << "[FuelCapOverrides]\n"
                    << "; Fine-tune fuel cap position for specific vehicles\n"
                    << "; Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]\n"
                    << "; Example:\n"
                    << "; digger = 0.25\n\n";
            }

            if (!stations_block.empty()) {
                std::string clean_st = trim_copy_ascii(stations_block);
                out << clean_st << "\n";
            }
            else {
                out << get_default_stations_clean_block();
            }
            out.flush();
            if (!out) return false;
            out.close();
            if (!out) return false;
            if (MoveFileExW(temp_path.c_str(), file_path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
                return true;
            }
            std::error_code ignored;
            std::filesystem::remove(temp_path, ignored);
            return false;
        }

        bool write_default_ini(const std::filesystem::path& file_path) {
            return write_full_ini(
                file_path, ModConfig{}, std::string{}, get_default_stations_clean_block());
        }

        bool parse_bool_value(const std::string& val, bool fallback) {
            std::string low = to_lower_ascii(val);
            if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
            if (low == "0" || low == "false" || low == "no" || low == "off") return false;
            return fallback;
        }

        bool parse_finite_double(const std::string& text, double& out) {
            try {
                size_t consumed = 0;
                const double parsed = std::stod(text, &consumed);
                if (consumed != text.size() || !std::isfinite(parsed)) return false;
                out = parsed;
                return true;
            }
            catch (const std::invalid_argument&) {
                return false;
            }
            catch (const std::out_of_range&) {
                return false;
            }
        }

        bool parse_int32(const std::string& text, int32_t& out) {
            try {
                size_t consumed = 0;
                const long parsed = std::stol(text, &consumed);
                if (consumed != text.size() ||
                    parsed < INT32_MIN || parsed > INT32_MAX) {
                    return false;
                }
                out = static_cast<int32_t>(parsed);
                return true;
            }
            catch (const std::invalid_argument&) {
                return false;
            }
            catch (const std::out_of_range&) {
                return false;
            }
        }

    } // namespace

    void init_mod_config(vise::Host host) {
        g_cfg_host = host;
        g_gas_stations = make_default_gas_stations();
        update_active_locale(g_config.language);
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

    const std::vector<GasStationEntry>& get_gas_stations() noexcept {
        return g_gas_stations;
    }

    bool find_nearest_gas_station(vise::Vec3 pos, float max_dist_2d, GasStationEntry& out_station) noexcept {
        float max_d2 = max_dist_2d * max_dist_2d;
        float best_d2 = max_d2 + 1.0f;
        const GasStationEntry* best = nullptr;

        for (const auto& st : g_gas_stations) {
            if (std::fabs(pos.z - st.z) > 2.5f) continue;

            float dx = pos.x - st.x;
            float dy = pos.y - st.y;
            float d2 = dx * dx + dy * dy;
            if (d2 <= max_d2 && d2 < best_d2) {
                best_d2 = d2;
                best = &st;
            }
        }

        if (!best) return false;
        out_station = *best;
        return true;
    }

    void poll_hot_reload_config(double dt_sec) {
        g_ini_poll_timer += dt_sec;
        if (g_ini_loaded_once && g_ini_poll_timer < 1.0) {
            return;
        }
        g_ini_poll_timer = 0.0;

        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Could not resolve GasCanRefuel.ini path.");
            return;
        }

        if (!std::filesystem::exists(file_path, ec)) {
            if (!g_ini_loaded_once) {
                if (!write_default_ini(file_path)) {
                    g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to create GasCanRefuel.ini.");
                    return;
                }
                g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
                g_ini_loaded_once = true;
                update_active_locale(g_config.language);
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
        std::vector<GasStationEntry> parsed_stations;
        bool saw_stations_section = false;
        size_t settings_keys_found = 0u;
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
                if (current_section == "gasstations" || current_section == "stations") {
                    saw_stations_section = true;
                }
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
                    if (key_low == "language") {
                        parsed_cfg.language = to_lower_ascii(val_str);
                        ++settings_keys_found;
                    }
                    else if (key_low == "gascancapacityliters") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.gascan_capacity_liters = std::clamp(value, 1.0, 200.0);
                        ++settings_keys_found;
                    }
                    else if (key_low == "pourrateliterspersec") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.pour_rate_liters_per_sec = std::clamp(
                            static_cast<float>(value), 0.05f, 25.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "pumppriceperliter") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.pump_price_per_liter = std::clamp(
                            static_cast<float>(value), 0.0f, 50.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "dotvisibleradiusm") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.dot_visible_radius_m = std::clamp(
                            static_cast<float>(value), 1.0f, 15.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "interactradiusm") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.interact_radius_m = std::clamp(
                            static_cast<float>(value), 0.5f, 5.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "pumpdotvisibleradiusm") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.pump_dot_visible_radius_m = std::clamp(
                            static_cast<float>(value), 1.0f, 15.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "pumpinteractradiusm") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.pump_interact_radius_m = std::clamp(
                            static_cast<float>(value), 0.5f, 5.0f);
                        ++settings_keys_found;
                    }
                    else if (key_low == "uiupdateintervalsec") {
                        double value = 0.0;
                        if (!parse_finite_double(val_str, value)) continue;
                        parsed_cfg.ui_update_interval_sec = std::clamp(value, 0.05, 2.0);
                        ++settings_keys_found;
                    }
                    else if (key_low == "lockplayerwhilerefueling") {
                        parsed_cfg.lock_player_while_refueling = parse_bool_value(val_str, true);
                        ++settings_keys_found;
                    }
                    else if (key_low == "alternatekey") {
                        parsed_cfg.alternate_key = parse_bool_value(val_str, true);
                        ++settings_keys_found;
                    }
                    else if (key_low == "holdtorefuel") {
                        parsed_cfg.hold_to_refuel = parse_bool_value(val_str, false);
                        ++settings_keys_found;
                    }
                    else if (key_low == "holddurationms") {
                        int32_t value = 0;
                        if (!parse_int32(val_str, value)) continue;
                        parsed_cfg.hold_duration_ms = std::clamp(value, 100, 10000);
                        ++settings_keys_found;
                    }
                }
                catch (const std::exception& e) {
                    g_cfg_host.log(VISE_LOG_WARN, e.what());
                }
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
                    catch (const std::invalid_argument&) {
                        continue;
                    }
                    catch (const std::out_of_range&) {
                        continue;
                    }
                }
                else {
                    uint64_t name_hash = murmur3_64_model(key_str.c_str());
                    if (name_hash != 0u) {
                        parsed_overrides[name_hash] = ov;
                    }
                }
            }
            else if (current_section == "gasstations" || current_section == "stations") {
                GasStationEntry st{};
                st.name = key_str;
                std::replace(val_str.begin(), val_str.end(), ',', ' ');
                std::istringstream iss(val_str);
                if (iss >> st.x >> st.y >> st.z) {
                    parsed_stations.push_back(std::move(st));
                }
            }
        }
        in.close();

        if (parsed_cfg.dot_visible_radius_m < parsed_cfg.interact_radius_m) {
            parsed_cfg.dot_visible_radius_m = parsed_cfg.interact_radius_m;
        }
        if (parsed_cfg.pump_dot_visible_radius_m < parsed_cfg.pump_interact_radius_m) {
            parsed_cfg.pump_dot_visible_radius_m = parsed_cfg.pump_interact_radius_m;
        }

        g_config = parsed_cfg;
        g_cap_overrides = std::move(parsed_overrides);
        g_gas_stations = saw_stations_section ? std::move(parsed_stations) : make_default_gas_stations();
        g_ini_last_write = write_time;
        g_ini_loaded_once = true;
        update_active_locale(g_config.language);
        ++g_config_revision;

        constexpr size_t kExpectedSettingsKeys = 13u;
        if (!saw_stations_section || settings_keys_found < kExpectedSettingsKeys) {
            std::string raw_overrides = extract_raw_section(file_path, "fuelcapoverrides", "overrides");
            std::string raw_stations = saw_stations_section
                ? extract_raw_section(file_path, "gasstations", "stations")
                : get_default_stations_clean_block();
            if (!write_full_ini(file_path, g_config, raw_overrides, raw_stations)) {
                g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to migrate GasCanRefuel.ini.");
                return;
            }
            g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
            g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] Migrated GasCanRefuel.ini with new settings/sections.");
        }
    }

    bool apply_and_save_mod_config(const ModConfig& new_cfg) {
        if (!std::isfinite(new_cfg.gascan_capacity_liters) ||
            !std::isfinite(new_cfg.pour_rate_liters_per_sec) ||
            !std::isfinite(new_cfg.pump_price_per_liter) ||
            !std::isfinite(new_cfg.dot_visible_radius_m) ||
            !std::isfinite(new_cfg.interact_radius_m) ||
            !std::isfinite(new_cfg.pump_dot_visible_radius_m) ||
            !std::isfinite(new_cfg.pump_interact_radius_m) ||
            !std::isfinite(new_cfg.ui_update_interval_sec)) {
            g_cfg_host.log(VISE_LOG_ERROR,
                "[GasCanRefuel] Refused to apply non-finite configuration.");
            return false;
        }

        ModConfig clamped = new_cfg;
        if (clamped.language.empty()) clamped.language = "auto";
        clamped.gascan_capacity_liters = std::clamp(clamped.gascan_capacity_liters, 1.0, 200.0);
        clamped.pour_rate_liters_per_sec = std::clamp(clamped.pour_rate_liters_per_sec, 0.05f, 25.0f);
        clamped.pump_price_per_liter = std::clamp(clamped.pump_price_per_liter, 0.0f, 50.0f);
        clamped.dot_visible_radius_m = std::clamp(clamped.dot_visible_radius_m, 1.0f, 15.0f);
        clamped.interact_radius_m = std::clamp(clamped.interact_radius_m, 0.5f, 5.0f);
        if (clamped.dot_visible_radius_m < clamped.interact_radius_m) {
            clamped.dot_visible_radius_m = clamped.interact_radius_m;
        }
        clamped.pump_dot_visible_radius_m = std::clamp(clamped.pump_dot_visible_radius_m, 1.0f, 15.0f);
        clamped.pump_interact_radius_m = std::clamp(clamped.pump_interact_radius_m, 0.5f, 5.0f);
        if (clamped.pump_dot_visible_radius_m < clamped.pump_interact_radius_m) {
            clamped.pump_dot_visible_radius_m = clamped.pump_interact_radius_m;
        }
        clamped.ui_update_interval_sec = std::clamp(clamped.ui_update_interval_sec, 0.05, 2.0);
        clamped.hold_duration_ms = std::clamp(clamped.hold_duration_ms, 100, 10000);

        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Could not resolve GasCanRefuel.ini path.");
            return false;
        }
        std::string raw_overrides = extract_raw_section(file_path, "fuelcapoverrides", "overrides");
        std::string raw_stations = extract_raw_section(file_path, "gasstations", "stations");

        if (!write_full_ini(file_path, clamped, raw_overrides, raw_stations)) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to save GasCanRefuel.ini.");
            return false;
        }

        g_config = clamped;
        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        update_active_locale(g_config.language);
        ++g_config_revision;
        return true;
    }

    bool reset_settings_only() {
        if (!apply_and_save_mod_config(ModConfig{})) return false;
        g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] Settings reset to defaults (overrides and stations preserved).");
        return true;
    }

    void reset_fuel_cap_overrides_only() {
        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) return;
        std::string raw_stations = extract_raw_section(file_path, "gasstations", "stations");

        if (!write_full_ini(file_path, g_config, std::string{}, raw_stations)) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to reset fuel cap overrides.");
            return;
        }
        g_cap_overrides.clear();

        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;

        g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] FuelCapOverrides reset to defaults.");
    }

    void reset_gas_stations_only() {
        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) return;
        std::string raw_overrides = extract_raw_section(file_path, "fuelcapoverrides", "overrides");

        const auto defaults = make_default_gas_stations();
        if (!write_full_ini(
                file_path, g_config, raw_overrides, get_default_stations_clean_block())) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to reset gas stations.");
            return;
        }
        g_gas_stations = defaults;

        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;

        g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] GasStations reset to hardcoded defaults.");
    }

    void delete_mod_config_file() {
        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) return;
        const auto default_stations = make_default_gas_stations();
        if (!write_default_ini(file_path)) {
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to recreate GasCanRefuel.ini.");
            return;
        }
        g_config = ModConfig{};
        g_cap_overrides.clear();
        g_gas_stations = default_stations;
        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        update_active_locale(g_config.language);
        ++g_config_revision;

        g_cfg_host.log(VISE_LOG_INFO, "[GasCanRefuel] GasCanRefuel.ini deleted and recreated with defaults.");
    }

    void add_gas_station_at(vise::Vec3 pos) {
        int next_idx = static_cast<int>(g_gas_stations.size()) + 1;
        char name_buf[48]{};
        while (true) {
            std::snprintf(name_buf, sizeof(name_buf), "CUSTOM_STATION_%d", next_idx);
            bool exists = false;
            for (const auto& s : g_gas_stations) {
                if (s.name == name_buf) {
                    exists = true;
                    break;
                }
            }
            if (!exists) break;
            ++next_idx;
        }

        g_gas_stations.push_back(GasStationEntry{ name_buf, pos.x, pos.y, pos.z });

        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) return;
        std::string raw_overrides = extract_raw_section(file_path, "fuelcapoverrides", "overrides");
        std::string raw_stations = trim_copy_ascii(extract_raw_section(file_path, "gasstations", "stations"));
        if (raw_stations.empty()) {
            raw_stations = trim_copy_ascii(kDefaultGasStationsIni);
        }

        size_t last_nl = raw_stations.find_last_of('\n');
        std::string_view last_line = (last_nl == std::string::npos)
            ? std::string_view(raw_stations)
            : std::string_view(raw_stations).substr(last_nl + 1);
        bool has_custom_at_end = trim_copy_ascii(last_line).rfind("CUSTOM_STATION_", 0) == 0;

        raw_stations += has_custom_at_end ? "\n" : "\n\n";

        char line_buf[160]{};
        std::snprintf(line_buf, sizeof(line_buf), "%s = %.2f, %.2f, %.2f\n",
            name_buf, pos.x, pos.y, pos.z);
        raw_stations += line_buf;

        if (!write_full_ini(file_path, g_config, raw_overrides, raw_stations)) {
            g_gas_stations.pop_back();
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to save added gas station.");
            return;
        }

        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;

        char log_buf[160]{};
        std::snprintf(log_buf, sizeof(log_buf), "[GasCanRefuel] Added gas station '%s' at (%.2f, %.2f, %.2f).",
            name_buf, pos.x, pos.y, pos.z);
        g_cfg_host.log(VISE_LOG_INFO, log_buf);
    }

    bool remove_nearest_gas_station(vise::Vec3 pos, float max_dist_m) {
        float max_d2 = max_dist_m * max_dist_m;
        size_t best_idx = g_gas_stations.size();
        float best_d2 = max_d2 + 1.0f;

        for (size_t i = 0; i < g_gas_stations.size(); ++i) {
            float dx = pos.x - g_gas_stations[i].x;
            float dy = pos.y - g_gas_stations[i].y;
            float dz = pos.z - g_gas_stations[i].z;
            float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 <= max_d2 && d2 < best_d2) {
                best_d2 = d2;
                best_idx = i;
            }
        }

        if (best_idx >= g_gas_stations.size()) return false;

        std::error_code ec;
        const auto file_path = get_ini_file_path();
        if (file_path.empty()) return false;
        const GasStationEntry removed = g_gas_stations[best_idx];
        const std::string removed_name = removed.name;
        g_gas_stations.erase(g_gas_stations.begin() + static_cast<ptrdiff_t>(best_idx));

        std::string raw_overrides = extract_raw_section(file_path, "fuelcapoverrides", "overrides");
        std::string raw_stations = extract_raw_section(file_path, "gasstations", "stations");
        if (!raw_stations.empty()) {
            raw_stations = remove_station_line_from_block(raw_stations, removed_name);
        }

        if (!write_full_ini(file_path, g_config, raw_overrides, raw_stations)) {
            g_gas_stations.insert(
                g_gas_stations.begin() + static_cast<ptrdiff_t>(best_idx),
                removed);
            g_cfg_host.log(VISE_LOG_ERROR, "[GasCanRefuel] Failed to save removed gas station.");
            return false;
        }

        g_ini_last_write = std::filesystem::last_write_time(file_path, ec);
        g_ini_loaded_once = true;
        ++g_config_revision;

        char log_buf[160]{};
        std::snprintf(log_buf, sizeof(log_buf), "[GasCanRefuel] Removed gas station '%s'.", removed_name.c_str());
        g_cfg_host.log(VISE_LOG_INFO, log_buf);
        return true;
    }

} // namespace gascan
