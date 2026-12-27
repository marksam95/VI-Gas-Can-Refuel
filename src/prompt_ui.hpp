#pragma once

#include <cstdint>
#include <vise_game.hpp>
#include <vise_natives.hpp>

namespace gascan {

    void set_interaction_text(const vise::game::NativeInvoker& inv, int32_t id, const char* text) noexcept;
    int32_t create_world_prompt(const vise::game::NativeInvoker& inv, vise::Vec3 world_pos, const char* text) noexcept;
    void destroy_prompt(const vise::game::NativeInvoker& inv, int32_t& prompt_id) noexcept;

} // namespace gascan
