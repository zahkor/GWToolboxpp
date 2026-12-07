#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <ToolboxUIPlugin.h>


// Click-cast unit frames (HealBot/Clique style) for the Guild Wars party.
// Each party member gets a health bar. A click on it casts the bound skill
// slot of the player's own skillbar directly on that member.
class HealBot : public ToolboxUIPlugin {
public:
    enum class Button : uint8_t { Left = 0, Right = 1, Middle = 2, Count = 3 };
    enum class Modifier : uint8_t { None = 0, Shift = 1, Ctrl = 2, Alt = 3, Count = 4 };

    // Skill slot index 0-7 on the player's bar, or kUnbound.
    static constexpr int kUnbound = -1;
    static constexpr int kSlotCount = 8;

    struct Binding {
        int slot = kUnbound;
        // true: only select the target (no cast). Takes priority over slot.
        bool target_only = false;
    };

    // Decoded display name, filled asynchronously by the game's string decoder.
    // Shared so a late callback never touches a destroyed Member.
    struct DecodedName {
        std::string utf8;
        bool ready = false;
    };

    struct Member {
        uint32_t agent_id = 0;
        std::shared_ptr<DecodedName> name;
    };

    HealBot() = default;
    ~HealBot() override = default;

    const char* Name() const override { return "HealBot"; }
    const char* Icon() const override { return nullptr; }

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    bool CanTerminate() override { return true; }
    void Terminate() override;

    void LoadSettings(const wchar_t* folder) override;
    void SaveSettings(const wchar_t* folder) override;
    void DrawSettings() override;
    void Draw(IDirect3DDevice9* device) override;

private:
    using BindingTable = std::array<std::array<Binding, static_cast<size_t>(Button::Count)>,
                                    static_cast<size_t>(Modifier::Count)>;

    static const char* ButtonLabel(Button button);
    static const char* ModifierLabel(Modifier modifier);
    static std::string BindingKey(Modifier modifier, Button button, const char* field);

    void RefreshMembers();
    void DrawMemberBar(Member& member, float bar_width);
    void HandleClick(uint32_t agent_id, Button button);
    void ApplyDefaultBindings();
    Modifier CurrentModifier() const;

    BindingTable bindings{};
    std::vector<Member> members;
    std::vector<uint32_t> last_member_ids;

    // Appearance
    float bar_width = 160.0f;
    float bar_height = 22.0f;
    float spacing = 2.0f;
    bool hide_in_outpost = true;
    bool show_percent = true;
    bool show_status_flags = true;
    bool color_by_profession = true;
    bool include_allies = false;
};
