#include "vehicle_fuel.hpp"
#include "gascan_inventory.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>

namespace gascan {

    namespace {

        constexpr uint32_t kFuelCapBoneHash = 0xFA2741C9u;
        constexpr uint32_t kFuelTankBoneHash = 0x278DD8A3u;
        constexpr uint32_t kElectricTagHash = 0xFA032743u;

        struct FuelCapOverride {
            float outward_nudge = 0.0f;
            float offset_x = 0.0f;
            float offset_y = 0.0f;
            float offset_z = 0.0f;
        };

        vise::Host g_veh_host(nullptr);
        std::unordered_map<uint64_t, FuelCapOverride> g_cap_overrides;
        std::filesystem::file_time_type g_overrides_last_write{};
        bool g_overrides_loaded_once = false;
        double g_overrides_poll_timer = 0.0;
        uint32_t g_overrides_revision = 0u;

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

        std::filesystem::path get_overrides_file_path() {
            HMODULE hMod = nullptr;
            GetModuleHandleExA(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(&get_overrides_file_path),
                &hMod
            );
            char path_buf[MAX_PATH]{};
            GetModuleFileNameA(hMod, path_buf, MAX_PATH);
            std::filesystem::path p(path_buf);
            return p.parent_path() / "GasCanRefuel_overrides.ini";
        }

        bool seh_array_contains_tag(uintptr_t arr, uint32_t target_tag) noexcept {
            __try {
                const uint32_t count = *reinterpret_cast<const uint32_t*>(arr + 0x08u);
                const uint32_t cap = *reinterpret_cast<const uint32_t*>(arr + 0x0Cu);
                const uint32_t stride = *reinterpret_cast<const uint32_t*>(arr + 0x10u);

                if (count == 0u || count > cap || count > 256u || stride != sizeof(uint32_t) ||
                    !is_mem_readable(arr + 0x28u, static_cast<size_t>(count) * sizeof(uint32_t))) {
                    return false;
                }

                const auto* hashes = reinterpret_cast<const uint32_t*>(arr + 0x28u);
                for (uint32_t i = 0u; i < count; ++i) {
                    if (hashes[i] == target_tag) {
                        return true;
                    }
                }
                return false;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

    } // namespace

    void set_vehicle_host(vise::Host host) noexcept {
        g_veh_host = host;
    }

    uint32_t get_overrides_revision() noexcept {
        return g_overrides_revision;
    }

    void poll_hot_reload_overrides(double dt_sec) {
        g_overrides_poll_timer += dt_sec;
        if (g_overrides_loaded_once && g_overrides_poll_timer < 1.0) {
            return;
        }
        g_overrides_poll_timer = 0.0;

        std::error_code ec;
        const auto file_path = get_overrides_file_path();

        if (!std::filesystem::exists(file_path, ec)) {
            if (!g_overrides_loaded_once) {
                std::ofstream out(file_path);
                if (out.is_open()) {
                    out << "# GasCanRefuel - Fuel cap position overrides (Hot-Reloadable)\n"
                        << "# Format: <model_name_or_hex_hash> = <outward_m> [, <dx>, <dy>, <dz>]\n"
                        << "# Check vise.log for '[GasCanRefuel] Vehicle model: 0x...'\n";
                }
                g_overrides_loaded_once = true;
            }
            return;
        }

        auto write_time = std::filesystem::last_write_time(file_path, ec);
        if (ec || (g_overrides_loaded_once && write_time == g_overrides_last_write)) {
            return;
        }

        std::ifstream in(file_path);
        if (!in.is_open()) return;

        std::unordered_map<uint64_t, FuelCapOverride> parsed_hashes;
        std::string line;
        while (std::getline(in, line)) {
            auto comment_pos = line.find_first_of("#;");
            if (comment_pos != std::string::npos) line.erase(comment_pos);

            auto eq_pos = line.find('=');
            if (eq_pos == std::string::npos) continue;

            std::string key_str = line.substr(0, eq_pos);
            std::string val_str = line.substr(eq_pos + 1);

            auto trim = [](std::string& s) {
                size_t a = s.find_first_not_of(" \t\r\n");
                size_t b = s.find_last_not_of(" \t\r\n");
                s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
                };
            trim(key_str);
            trim(val_str);
            if (key_str.empty() || val_str.empty()) continue;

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
                        parsed_hashes[model_hash] = ov;
                    }
                }
                catch (...) {}
            }
            else {
                uint64_t name_hash = murmur3_64_model(key_str.c_str());
                if (name_hash != 0u) {
                    parsed_hashes[name_hash] = ov;
                }
            }
        }

        g_cap_overrides = std::move(parsed_hashes);
        g_overrides_last_write = write_time;
        g_overrides_loaded_once = true;
        ++g_overrides_revision;

        char msg[128]{};
        std::snprintf(msg, sizeof(msg), "[GasCanRefuel] Reloaded %zu vehicle cap override(s).",
            g_cap_overrides.size());
        g_veh_host.log(VISE_LOG_DEBUG, msg);
    }

    vise::NativeHandle find_nearest_vehicle(const vise::game::NativeInvoker& inv) noexcept {
        auto last_veh = inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYERS_LAST_VEHICLE);
        if (last_veh.valid()) {
            return last_veh;
        }
        return {};
    }

    bool is_electric_vehicle(const vise::game::NativeInvoker& inv, vise::NativeHandle veh) noexcept {
        static vise::NativeHandle s_cached_veh{};
        static bool s_cached_result = false;

        if (s_cached_veh.lo == veh.lo && s_cached_veh.hi == veh.hi) {
            return s_cached_result;
        }

        alignas(16) uint64_t buf[8]{};
        inv.call<void>(vise::natives::VEHICLE::_GET_ALL_VEHICLE_TAGS, veh, buf);

        const uintptr_t arr = static_cast<uintptr_t>(buf[0]);
        bool is_elec = (arr >= 0x10000u && is_mem_readable(arr, 0x30u))
            ? seh_array_contains_tag(arr, kElectricTagHash)
            : false;

        s_cached_veh = veh;
        s_cached_result = is_elec;
        return is_elec;
    }

    bool get_fuel_cap_location(const vise::game::NativeInvoker& inv, vise::NativeHandle veh,
        vise::Vec3& out_world, vise::Vec3& out_local) {
        int32_t bone_idx = inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME, veh, kFuelCapBoneHash);
        if (bone_idx == -1) {
            bone_idx = inv.call<int32_t>(vise::natives::ENTITY::GET_ENTITY_BONE_INDEX_BY_NAME, veh, kFuelTankBoneHash);
        }
        if (bone_idx == -1) return false;

        out_world = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_WORLD_POSITION_OF_ENTITY_BONE, veh, bone_idx);
        auto vpos = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_COORDS, veh, true);
        auto rvec = inv.call<vise::Vec3>(vise::natives::ENTITY::_GET_ENTITY_RIGHT_VECTOR, veh);
        auto fvec = inv.call<vise::Vec3>(vise::natives::ENTITY::GET_ENTITY_FORWARD_VECTOR, veh);

        vise::Vec3 uvec{
            rvec.y * fvec.z - rvec.z * fvec.y,
            rvec.z * fvec.x - rvec.x * fvec.z,
            rvec.x * fvec.y - rvec.y * fvec.x
        };

        float dx = out_world.x - vpos.x;
        float dy = out_world.y - vpos.y;
        float dz = out_world.z - vpos.z;

        out_local.x = dx * rvec.x + dy * rvec.y + dz * rvec.z;
        out_local.y = dx * fvec.x + dy * fvec.y + dz * fvec.z;
        out_local.z = dx * uvec.x + dy * uvec.y + dz * uvec.z;

        uint64_t model = inv.call<uint64_t>(vise::natives::ENTITY::GET_ENTITY_MODEL, veh);

        static uint64_t s_last_logged_model = 0u;
        if (model != 0u && model != s_last_logged_model) {
            s_last_logged_model = model;
            uint32_t label_hash = inv.call<uint32_t>(vise::natives::VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL, model);
            char buf[160]{};
            std::snprintf(buf, sizeof(buf), "[GasCanRefuel] Vehicle model: 0x%016llX (label=0x%08X)",
                static_cast<unsigned long long>(model), label_hash);
            g_veh_host.log(VISE_LOG_DEBUG, buf);
        }

        auto it = g_cap_overrides.find(model);
        if (it == g_cap_overrides.end()) {
            it = g_cap_overrides.find(static_cast<uint64_t>(static_cast<uint32_t>(model)));
        }
        if (it != g_cap_overrides.end()) {
            const FuelCapOverride& ov = it->second;
            float horiz_len = std::hypot(out_local.x, out_local.y);
            if (horiz_len > 0.05f && std::abs(ov.outward_nudge) > 0.0001f) {
                float scale = (horiz_len + ov.outward_nudge) / horiz_len;
                out_local.x *= scale;
                out_local.y *= scale;
            }
            out_local.x += ov.offset_x;
            out_local.y += ov.offset_y;
            out_local.z += ov.offset_z;
            out_world.x = vpos.x + out_local.x * rvec.x + out_local.y * fvec.x + out_local.z * uvec.x;
            out_world.y = vpos.y + out_local.x * rvec.y + out_local.y * fvec.y + out_local.z * uvec.y;
            out_world.z = vpos.z + out_local.x * rvec.z + out_local.y * fvec.z + out_local.z * uvec.z;
        }
        return true;
    }
} // namespace gascan