#include "_localization.hpp"
#include "embedded_locales.gen.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <cctype>
#include <sstream>
#include <vector>

namespace gascan {

    namespace {

        std::vector<LocalePack> g_locales;
        std::vector<const char*> g_menu_options;
        bool g_initialized = false;
        size_t g_active_index = 0;

        std::string trim_copy(std::string_view sv) {
            size_t a = 0;
            while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
            size_t b = sv.size();
            while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
            return std::string(sv.substr(a, b - a));
        }

        std::string to_lower_copy(std::string_view sv) {
            std::string out;
            out.reserve(sv.size());
            for (char c : sv) {
                unsigned char uc = static_cast<unsigned char>(c);
                if (uc == '_') c = '-';
                out.push_back(static_cast<char>(std::tolower(uc)));
            }
            return out;
        }

        void apply_ini_key(LocalePack& p, const std::string& key_low, const std::string& val) {
            if (key_low == "code") p.code = to_lower_copy(val);
            else if (key_low == "name") p.native_name = val;
            else if (key_low == "refuelvehicle") p.prompt_refuel = val;
            else if (key_low == "tankfull") p.prompt_tank_full = val;
            else if (key_low == "gascanempty") p.prompt_can_empty = val;
            else if (key_low == "stop") p.prompt_stop = val;
            else if (key_low == "can") p.prompt_can = val;
            else if (key_low == "refillcan") p.prompt_refill_can = val;
            else if (key_low == "canfull") p.prompt_can_full = val;
            else if (key_low == "nomoney") p.prompt_no_money = val;
            else if (key_low == "title") p.menu_title = val;
            else if (key_low == "description") p.menu_desc = val;
            else if (key_low == "hdrfuel") p.hdr_fuel = val;
            else if (key_low == "hdrrange") p.hdr_range = val;
            else if (key_low == "hdrcontrols") p.hdr_controls = val;
            else if (key_low == "hdrstations") p.hdr_stations = val;
            else if (key_low == "hdractions") p.hdr_actions = val;
            else if (key_low == "capacitylabel") p.capacity_label = val;
            else if (key_low == "capacitydesc") p.capacity_desc = val;
            else if (key_low == "pourratelabel") p.pour_rate_label = val;
            else if (key_low == "pourratedesc") p.pour_rate_desc = val;
            else if (key_low == "uiintervallabel") p.ui_interval_label = val;
            else if (key_low == "uiintervaldesc") p.ui_interval_desc = val;
            else if (key_low == "dotradiuslabel") p.dot_radius_label = val;
            else if (key_low == "dotradiusdesc") p.dot_radius_desc = val;
            else if (key_low == "interactradiuslabel") p.interact_radius_label = val;
            else if (key_low == "interactradiusdesc") p.interact_radius_desc = val;
            else if (key_low == "lockplayerlabel") p.lock_player_label = val;
            else if (key_low == "lockplayerdesc") p.lock_player_desc = val;
            else if (key_low == "altkeylabel") p.alt_key_label = val;
            else if (key_low == "altkeydesc") p.alt_key_desc = val;
            else if (key_low == "holdmodelabel") p.hold_mode_label = val;
            else if (key_low == "holdmodedesc") p.hold_mode_desc = val;
            else if (key_low == "holdmslabel") p.hold_ms_label = val;
            else if (key_low == "holdmsdesc") p.hold_ms_desc = val;
            else if (key_low == "pumppricelabel") p.pump_price_label = val;
            else if (key_low == "pumppricedesc") p.pump_price_desc = val;
            else if (key_low == "pumpdotradiuslabel") p.pump_dot_radius_label = val;
            else if (key_low == "pumpdotradiusdesc") p.pump_dot_radius_desc = val;
            else if (key_low == "pumpinteractradiuslabel") p.pump_interact_radius_label = val;
            else if (key_low == "pumpinteractradiusdesc") p.pump_interact_radius_desc = val;
            else if (key_low == "addstationlabel") p.add_station_label = val;
            else if (key_low == "addstationdesc") p.add_station_desc = val;
            else if (key_low == "remstationlabel") p.rem_station_label = val;
            else if (key_low == "remstationdesc") p.rem_station_desc = val;
            else if (key_low == "langlabel") p.lang_label = val;
            else if (key_low == "langdesc") p.lang_desc = val;
            else if (key_low == "langauto") p.lang_auto_option = val;
            else if (key_low == "resetsettingslabel") p.reset_settings_label = val;
            else if (key_low == "resetsettingsdesc") p.reset_settings_desc = val;
            else if (key_low == "resetoverrideslabel") p.reset_overrides_label = val;
            else if (key_low == "resetoverridesdesc") p.reset_overrides_desc = val;
            else if (key_low == "resetstationslabel") p.reset_stations_label = val;
            else if (key_low == "resetstationsdesc") p.reset_stations_desc = val;
            else if (key_low == "resetalllabel") p.reset_all_label = val;
            else if (key_low == "resetalldesc") p.reset_all_desc = val;
        }

        LocalePack parse_embedded_ini(const char* fallback_code, std::string_view ini_text, const LocalePack* base_en) {
            LocalePack pack = base_en ? *base_en : LocalePack{};
            pack.code = to_lower_copy(fallback_code);
            if (pack.native_name.empty()) pack.native_name = pack.code;

            std::istringstream iss{ std::string(ini_text) };
            std::string line;
            while (std::getline(iss, line)) {
                size_t comment = line.find_first_of(";#");
                if (comment != std::string::npos) line.erase(comment);
                std::string trimmed = trim_copy(line);
                if (trimmed.empty() || (trimmed.front() == '[' && trimmed.back() == ']')) continue;

                size_t eq = trimmed.find('=');
                if (eq == std::string::npos) continue;

                std::string key = to_lower_copy(trim_copy(std::string_view(trimmed).substr(0, eq)));
                std::string val = trim_copy(std::string_view(trimmed).substr(eq + 1));
                if (!key.empty() && !val.empty()) {
                    apply_ini_key(pack, key, val);
                }
            }
            return pack;
        }

        void ensure_initialized() {
            if (g_initialized) return;
            g_initialized = true;

            LocalePack en_pack{};
            for (const auto& entry : kEmbeddedLocales) {
                if (to_lower_copy(entry.code) == "en") {
                    en_pack = parse_embedded_ini("en", entry.ini_content, nullptr);
                    break;
                }
            }
            g_locales.push_back(en_pack);

            for (const auto& entry : kEmbeddedLocales) {
                std::string code = to_lower_copy(entry.code);
                if (code == "en") continue;
                g_locales.push_back(parse_embedded_ini(code.c_str(), entry.ini_content, &g_locales[0]));
            }

            g_menu_options.resize(g_locales.size() + 1);
            g_menu_options[0] = g_locales[0].lang_auto_option.c_str();
            for (size_t i = 0; i < g_locales.size(); ++i) {
                g_menu_options[i + 1] = g_locales[i].native_name.c_str();
            }
        }

        const char* detect_system_lang_code() noexcept {
            LANGID lang_id = GetUserDefaultUILanguage();
            switch (PRIMARYLANGID(lang_id)) {
            case LANG_ITALIAN:    return "it";
            case LANG_SPANISH:
                return (SUBLANGID(lang_id) == SUBLANG_SPANISH_MEXICAN) ? "es-mx" : "es";
            case LANG_FRENCH:     return "fr";
            case LANG_GERMAN:     return "de";
            case LANG_PORTUGUESE:
                return (SUBLANGID(lang_id) == SUBLANG_PORTUGUESE_BRAZILIAN) ? "pt-br" : "pt";
            case LANG_POLISH:     return "pl";
            case LANG_RUSSIAN:    return "ru";
            case LANG_JAPANESE:   return "ja";
            case LANG_KOREAN:     return "ko";
            case LANG_CHINESE:
                return (SUBLANGID(lang_id) == SUBLANG_CHINESE_TRADITIONAL ||
                    SUBLANGID(lang_id) == SUBLANG_CHINESE_HONGKONG ||
                    SUBLANGID(lang_id) == SUBLANG_CHINESE_MACAU) ? "zh-tw" : "zh-cn";
            default:              return "en";
            }
        }

        const char* detect_game_lang_code(uint32_t language_hash) noexcept {
            switch (language_hash) {
            case 0x08659ED8u: return "en";
            case 0x64CB58DAu: return "de";
            case 0xC15B10C4u: return "es";
            case 0xA39448F0u: return "es-mx";
            case 0xAA176149u: return "fr";
            case 0x16E0B732u: return "it";
            case 0x0FFE1DB5u: return "pl";
            case 0xBCC4F740u: return "pt-br";
            case 0xCF079985u: return "ru";
            case 0x1A5A82DAu: return "zh-tw";
            case 0xB45136C5u: return "zh-cn";
            case 0x05EB1317u: return "ko";
            default: return nullptr;
            }
        }

        size_t find_locale_index(std::string_view code) noexcept {
            std::string norm = to_lower_copy(trim_copy(code));
            for (size_t i = 0; i < g_locales.size(); ++i) {
                if (norm == g_locales[i].code) return i;
            }
            size_t dash = norm.find('-');
            if (dash != std::string::npos) {
                std::string primary = norm.substr(0, dash);
                for (size_t i = 0; i < g_locales.size(); ++i) {
                    if (primary == g_locales[i].code) return i;
                }
            }
            return 0;
        }

    } // namespace

    void update_active_locale(std::string_view lang_setting) {
        ensure_initialized();
        std::string norm = to_lower_copy(trim_copy(lang_setting));
        if (norm.empty() || norm == "auto") {
            g_active_index = find_locale_index(detect_system_lang_code());
        }
        else {
            g_active_index = find_locale_index(norm);
        }
    }

    bool update_active_locale_from_game(
        std::string_view lang_setting, uint32_t language_hash) {
        ensure_initialized();
        const std::string norm = to_lower_copy(trim_copy(lang_setting));
        if (!norm.empty() && norm != "auto") return false;

        const char* code = detect_game_lang_code(language_hash);
        if (code == nullptr) code = detect_system_lang_code();

        const size_t next_index = find_locale_index(code);
        if (next_index == g_active_index) return false;
        g_active_index = next_index;
        g_menu_options[0] = g_locales[g_active_index].lang_auto_option.c_str();
        return true;
    }

    const LocalePack& get_active_locale() noexcept {
        return g_locales[g_active_index];
    }

    size_t get_locale_menu_option_count() noexcept {
        return g_menu_options.size();
    }

    const char* const* get_locale_menu_options() noexcept {
        return g_menu_options.data();
    }

    int32_t get_locale_menu_index(std::string_view lang_setting) {
        std::string norm = to_lower_copy(trim_copy(lang_setting));
        if (norm.empty() || norm == "auto") return 0;

        for (size_t i = 0; i < g_locales.size(); ++i) {
            if (norm == g_locales[i].code) {
                return static_cast<int32_t>(i + 1);
            }
        }
        return 0;
    }

    const char* get_locale_setting_from_menu_index(int32_t index) noexcept {
        if (index <= 0 || static_cast<size_t>(index) > g_locales.size()) {
            return "auto";
        }
        return g_locales[static_cast<size_t>(index - 1)].code.c_str();
    }

} // namespace gascan
