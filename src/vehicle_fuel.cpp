#include "vehicle_fuel.hpp"
#include "gascan_inventory.hpp"
#include "config/mod_config.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <cmath>
#include <array>
#include <cstdio>
#include <cstring>

namespace gascan {

    namespace {

        constexpr uint32_t kFuelCapBoneHash = 0xFA2741C9u;
        constexpr uint32_t kFuelTankBoneHash = 0x278DD8A3u;
        constexpr uint32_t kElectricTagHash = 0xFA032743u;

        vise::Host g_veh_host(nullptr);

        bool seh_array_contains_tag(uintptr_t arr, uint32_t target_tag) noexcept {
            __try {
                if (!is_mem_readable(arr, 0x30u)) return false;

                uint32_t count = 0;
                uint32_t cap = 0;
                uint32_t stride = 0;
                std::memcpy(&count, reinterpret_cast<const void*>(arr + 0x08u), sizeof(count));
                std::memcpy(&cap, reinterpret_cast<const void*>(arr + 0x0Cu), sizeof(cap));
                std::memcpy(&stride, reinterpret_cast<const void*>(arr + 0x10u), sizeof(stride));

                if (count == 0u || count > cap || count > 256u || stride != sizeof(uint32_t) ||
                    !is_mem_readable(arr + 0x28u, static_cast<size_t>(count) * sizeof(uint32_t))) {
                    return false;
                }

                for (uint32_t i = 0u; i < count; ++i) {
                    uint32_t hash = 0;
                    std::memcpy(&hash, reinterpret_cast<const void*>(
                        arr + 0x28u + static_cast<size_t>(i) * sizeof(hash)), sizeof(hash));
                    if (hash == target_tag) {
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

    vise::NativeHandle find_nearest_vehicle(const vise::game::NativeInvoker& inv) noexcept {
        auto last_veh = inv.call<vise::NativeHandle>(vise::natives::PLAYER::GET_PLAYERS_LAST_VEHICLE);
        if (last_veh.valid() &&
            inv.call<bool>(vise::natives::ENTITY::DOES_ENTITY_EXIST, last_veh)) {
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

        alignas(16) std::array<uint64_t, 8> buf{};
        if (!inv.invoke_void(vise::natives::VEHICLE::_GET_ALL_VEHICLE_TAGS,
                veh, buf.data())) {
            return false;
        }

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
            char buf[128]{};
            std::snprintf(buf, sizeof(buf), "[GasCanRefuel] Vehicle model hash: 0x%016llX",
                static_cast<unsigned long long>(model));
            g_veh_host.log(VISE_LOG_DEBUG, buf);
        }

        FuelCapOverride ov{};
        if (find_fuel_cap_override(model, ov)) {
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
