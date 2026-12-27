#include "prompt_ui.hpp"
#include "config/mod_config.hpp"

namespace gascan {

    namespace {
        constexpr int32_t  kDefaultPromptDefinition = static_cast<int32_t>(0x86466347u);
        constexpr int32_t  kAlternatePromptDefinition = static_cast<int32_t>(0xC0B37A4Cu);
        constexpr uint64_t kHashViseSetInteractionText = 0x5649534549505431ULL;
    }

    void set_interaction_text(const vise::game::NativeInvoker& inv, int32_t id, const char* text) noexcept {
        if (id == 0 || !text) return;
        vise::NativeCall nc{};
        nc.push_i32(id);
        nc.push_u64(reinterpret_cast<uint64_t>(text));
        inv.call_raw(kHashViseSetInteractionText, nc);
    }

    int32_t create_world_prompt(const vise::game::NativeInvoker& inv, vise::Vec3 world_pos, const char* text) noexcept {
        vise::NativeHandle null_ent{};
        vise::Vec3 zero{ 0.0f, 0.0f, 0.0f };
        int32_t def = get_mod_config().alternate_key ? kAlternatePromptDefinition : kDefaultPromptDefinition;

        int32_t id = inv.call<int32_t>(
            vise::natives::PLAYER::_REGISTER_STANDALONE_INTERACTION,
            def, world_pos, null_ent, zero, false, false, 0, false
        );
        if (id == 0) return 0;

        set_interaction_text(inv, id, text);
        inv.call<void>(vise::natives::PLAYER::_GRANT_INTERACTION, id);
        return id;
    }

    void destroy_prompt(const vise::game::NativeInvoker& inv, int32_t& prompt_id) noexcept {
        if (prompt_id != 0 && inv.ready()) {
            if (inv.call<bool>(vise::natives::PLAYER::IS_PLAYER_CONTROL_ON, prompt_id)) {
                inv.call<void>(vise::natives::PLAYER::_UNREGISTER_STANDALONE_INTERACTION, prompt_id);
            }
        }
        prompt_id = 0;
    }

} // namespace gascan
