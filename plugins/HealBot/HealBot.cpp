#include "HealBot.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <GWCA/Constants/Constants.h>
#include <GWCA/GameContainers/Array.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/GameEntities/Party.h>
#include <GWCA/GameEntities/Player.h>
#include <GWCA/GameEntities/Skill.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/GameThreadMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/PartyMgr.h>
#include <GWCA/Managers/PlayerMgr.h>
#include <GWCA/Managers/SkillbarMgr.h>
#include <GWCA/Managers/UIMgr.h>

#include <imgui.h>

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static HealBot instance;
    return &instance;
}

namespace {
    constexpr std::array<const char*, 3> kButtonLabels = {"Left click", "Right click", "Middle click"};
    constexpr std::array<const char*, 4> kModifierLabels = {"None", "Shift", "Ctrl", "Alt"};
    constexpr std::array<const char*, 4> kModifierKeys = {"none", "shift", "ctrl", "alt"};
    constexpr std::array<const char*, 3> kButtonKeys = {"left", "right", "middle"};

    ImU32 ProfessionColor(const GW::Constants::ProfessionByte profession)
    {
        using P = GW::Constants::ProfessionByte;
        switch (profession) {
            case P::Warrior: return IM_COL32(190, 140, 40, 255);
            case P::Ranger: return IM_COL32(60, 150, 50, 255);
            case P::Monk: return IM_COL32(70, 130, 200, 255);
            case P::Necromancer: return IM_COL32(60, 150, 110, 255);
            case P::Mesmer: return IM_COL32(150, 70, 180, 255);
            case P::Elementalist: return IM_COL32(200, 60, 60, 255);
            case P::Assassin: return IM_COL32(150, 100, 190, 255);
            case P::Ritualist: return IM_COL32(60, 170, 170, 255);
            case P::Paragon: return IM_COL32(210, 170, 40, 255);
            case P::Dervish: return IM_COL32(120, 130, 60, 255);
            default: return IM_COL32(110, 110, 110, 255);
        }
    }

    ImU32 HealthColor(const float hp)
    {
        if (hp > 0.6f) {
            return IM_COL32(60, 170, 60, 255);
        }
        if (hp > 0.3f) {
            return IM_COL32(210, 170, 40, 255);
        }
        return IM_COL32(200, 50, 50, 255);
    }

    const GW::AgentLiving* LivingOf(const uint32_t agent_id)
    {
        const GW::Agent* agent = GW::Agents::GetAgentByID(agent_id);
        if (agent == nullptr || !agent->GetIsLivingType()) {
            return nullptr;
        }
        return agent->GetAsAgentLiving();
    }

    std::string WideToUtf8(const wchar_t* wide)
    {
        if (wide == nullptr || wide[0] == L'\0') {
            return {};
        }
        const int size = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (size <= 1) {
            return {};
        }
        std::string out(static_cast<size_t>(size), '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), size, nullptr, nullptr);
        out.resize(static_cast<size_t>(size) - 1);
        return out;
    }

    // Drops guild tag brackets such as "Name [TAG]" that the decoder may append.
    std::string StripTag(std::string name)
    {
        const size_t bracket = name.find(" [");
        if (bracket != std::string::npos) {
            name.erase(bracket);
        }
        return name;
    }

    // Owns one shared_ptr reference for the lifetime of an async decode.
    struct DecodeRequest {
        std::shared_ptr<HealBot::DecodedName> target;
    };

    void __cdecl OnNameDecoded(void* param, const wchar_t* decoded)
    {
        std::unique_ptr<DecodeRequest> request{static_cast<DecodeRequest*>(param)};
        if (request == nullptr || request->target == nullptr) {
            return;
        }
        request->target->utf8 = StripTag(WideToUtf8(decoded));
        request->target->ready = true;
    }

    bool InExplorableOrOutpost()
    {
        const auto type = GW::Map::GetInstanceType();
        return type != GW::Constants::InstanceType::Loading && GW::Map::GetIsMapLoaded();
    }
} // namespace

const char* HealBot::ButtonLabel(const Button button)
{
    return kButtonLabels[static_cast<size_t>(button)];
}

const char* HealBot::ModifierLabel(const Modifier modifier)
{
    return kModifierLabels[static_cast<size_t>(modifier)];
}

std::string HealBot::BindingKey(const Modifier modifier, const Button button, const char* field)
{
    return std::string("bind_") + kModifierKeys[static_cast<size_t>(modifier)] + "_" +
           kButtonKeys[static_cast<size_t>(button)] + "_" + field;
}

void HealBot::ApplyDefaultBindings()
{
    for (auto& per_modifier : bindings) {
        for (auto& binding : per_modifier) {
            binding = Binding{};
        }
    }
    // Sensible starting point: left = slot 1, right = slot 2, middle = slot 3.
    bindings[static_cast<size_t>(Modifier::None)][static_cast<size_t>(Button::Left)].slot = 0;
    bindings[static_cast<size_t>(Modifier::None)][static_cast<size_t>(Button::Right)].slot = 1;
    bindings[static_cast<size_t>(Modifier::None)][static_cast<size_t>(Button::Middle)].slot = 2;
    // Ctrl + left click only targets, so you can still hand-pick a target.
    bindings[static_cast<size_t>(Modifier::Ctrl)][static_cast<size_t>(Button::Left)].target_only = true;
}

void HealBot::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    ToolboxUIPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    ApplyDefaultBindings();
}

void HealBot::SignalTerminate()
{
    ToolboxUIPlugin::SignalTerminate();
}

void HealBot::Terminate()
{
    members.clear();
    last_member_ids.clear();
    ToolboxUIPlugin::Terminate();
}

void HealBot::LoadSettings(const wchar_t* folder)
{
    ToolboxUIPlugin::LoadSettings(folder);
    LoadSetting("bar_width", bar_width);
    LoadSetting("bar_height", bar_height);
    LoadSetting("spacing", spacing);
    LoadSetting("hide_in_outpost", hide_in_outpost);
    LoadSetting("show_percent", show_percent);
    LoadSetting("show_status_flags", show_status_flags);
    LoadSetting("color_by_profession", color_by_profession);
    LoadSetting("include_allies", include_allies);

    for (size_t m = 0; m < static_cast<size_t>(Modifier::Count); ++m) {
        for (size_t b = 0; b < static_cast<size_t>(Button::Count); ++b) {
            const auto modifier = static_cast<Modifier>(m);
            const auto button = static_cast<Button>(b);
            LoadSetting(BindingKey(modifier, button, "slot").c_str(), bindings[m][b].slot);
            LoadSetting(BindingKey(modifier, button, "target_only").c_str(), bindings[m][b].target_only);
        }
    }
}

void HealBot::SaveSettings(const wchar_t* folder)
{
    SaveSetting("bar_width", bar_width);
    SaveSetting("bar_height", bar_height);
    SaveSetting("spacing", spacing);
    SaveSetting("hide_in_outpost", hide_in_outpost);
    SaveSetting("show_percent", show_percent);
    SaveSetting("show_status_flags", show_status_flags);
    SaveSetting("color_by_profession", color_by_profession);
    SaveSetting("include_allies", include_allies);

    for (size_t m = 0; m < static_cast<size_t>(Modifier::Count); ++m) {
        for (size_t b = 0; b < static_cast<size_t>(Button::Count); ++b) {
            const auto modifier = static_cast<Modifier>(m);
            const auto button = static_cast<Button>(b);
            SaveSetting(BindingKey(modifier, button, "slot").c_str(), bindings[m][b].slot);
            SaveSetting(BindingKey(modifier, button, "target_only").c_str(), bindings[m][b].target_only);
        }
    }
    ToolboxUIPlugin::SaveSettings(folder);
}

void HealBot::DrawSettings()
{
    ToolboxUIPlugin::DrawSettings();

    ImGui::Separator();
    ImGui::Text("Appearance");
    ImGui::DragFloat("Bar width", &bar_width, 1.0f, 60.0f, 600.0f, "%.0f");
    ImGui::DragFloat("Bar height", &bar_height, 0.5f, 10.0f, 80.0f, "%.0f");
    ImGui::DragFloat("Spacing", &spacing, 0.5f, 0.0f, 20.0f, "%.0f");
    ImGui::Checkbox("Hide in outpost", &hide_in_outpost);
    ImGui::Checkbox("Show HP percent", &show_percent);
    ImGui::Checkbox("Show status flags (hex/cond/poison/...)", &show_status_flags);
    ImGui::Checkbox("Color by profession (off = color by HP)", &color_by_profession);
    ImGui::Checkbox("Include allies / minions / pets", &include_allies);

    ImGui::Separator();
    ImGui::Text("Click bindings (slot = skill slot 1-8 of YOUR skillbar)");
    ImGui::TextDisabled("Casting only works with your own skills; heroes' skills cannot be cast through the API.");

    if (ImGui::Button("Reset bindings to defaults")) {
        ApplyDefaultBindings();
    }

    for (size_t m = 0; m < static_cast<size_t>(Modifier::Count); ++m) {
        const auto modifier = static_cast<Modifier>(m);
        if (!ImGui::TreeNodeEx(ModifierLabel(modifier), m == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
            continue;
        }
        for (size_t b = 0; b < static_cast<size_t>(Button::Count); ++b) {
            Binding& binding = bindings[m][b];
            ImGui::PushID(static_cast<int>(m * 10 + b));
            ImGui::Text("%s", ButtonLabel(static_cast<Button>(b)));
            ImGui::SameLine(110.0f);
            ImGui::PushItemWidth(90.0f);
            int combo_index = binding.slot + 1; // 0 = unbound
            const char* preview = binding.slot == kUnbound ? "Unbound" : nullptr;
            char buffer[16];
            if (preview == nullptr) {
                std::snprintf(buffer, sizeof(buffer), "Slot %d", binding.slot + 1);
                preview = buffer;
            }
            if (ImGui::BeginCombo("##slot", preview)) {
                if (ImGui::Selectable("Unbound", combo_index == 0)) {
                    binding.slot = kUnbound;
                }
                for (int slot = 0; slot < kSlotCount; ++slot) {
                    char label[16];
                    std::snprintf(label, sizeof(label), "Slot %d", slot + 1);
                    if (ImGui::Selectable(label, binding.slot == slot)) {
                        binding.slot = slot;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::PopItemWidth();
            ImGui::SameLine();
            ImGui::Checkbox("Target only", &binding.target_only);
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
}

HealBot::Modifier HealBot::CurrentModifier() const
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyShift) {
        return Modifier::Shift;
    }
    if (io.KeyCtrl) {
        return Modifier::Ctrl;
    }
    if (io.KeyAlt) {
        return Modifier::Alt;
    }
    return Modifier::None;
}

void HealBot::RefreshMembers()
{
    std::vector<uint32_t> ids;

    const GW::PartyInfo* party = GW::PartyMgr::GetPartyInfo();
    if (party != nullptr) {
        // Players: the player agent id comes from the player array through login_number.
        for (const auto& player : party->players) {
            const GW::Player* info = GW::PlayerMgr::GetPlayerByID(player.login_number);
            if (info != nullptr && info->agent_id != 0) {
                ids.push_back(info->agent_id);
            }
        }
        for (const auto& hero : party->heroes) {
            ids.push_back(hero.agent_id);
        }
        for (const auto& henchman : party->henchmen) {
            ids.push_back(henchman.agent_id);
        }
        if (include_allies) {
            for (const uint32_t other : party->others) {
                ids.push_back(other);
            }
        }
    }

    if (ids == last_member_ids) {
        return;
    }
    last_member_ids = ids;

    members.clear();
    members.reserve(ids.size());
    for (const uint32_t id : ids) {
        Member member;
        member.agent_id = id;
        member.name = std::make_shared<DecodedName>();
        const wchar_t* enc_name = GW::Agents::GetAgentEncName(id);
        if (enc_name != nullptr && enc_name[0] != L'\0') {
            auto* request = new DecodeRequest{member.name};
            GW::UI::AsyncDecodeStr(enc_name, OnNameDecoded, request);
        }
        members.push_back(std::move(member));
    }
}

void HealBot::HandleClick(const uint32_t agent_id, const Button button)
{
    const Binding binding = bindings[static_cast<size_t>(CurrentModifier())][static_cast<size_t>(button)];
    if (binding.slot == kUnbound && !binding.target_only) {
        return;
    }

    // GW API calls must run on the game thread.
    GW::GameThread::Enqueue([agent_id, binding]() {
        if (!GW::Agents::GetAgentByID(agent_id)) {
            return;
        }
        if (binding.target_only) {
            GW::Agents::ChangeTarget(agent_id);
            return;
        }
        if (binding.slot < 0 || binding.slot >= kSlotCount) {
            return;
        }
        GW::SkillbarMgr::UseSkill(static_cast<uint32_t>(binding.slot), agent_id);
    });
}

void HealBot::DrawMemberBar(Member& member, const float bar_width_px)
{
    const GW::AgentLiving* living = LivingOf(member.agent_id);

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 size{bar_width_px, bar_height};
    const ImVec2 end{origin.x + size.x, origin.y + size.y};

    ImGui::PushID(static_cast<int>(member.agent_id));
    ImGui::InvisibleButton("##bar", size,
                           ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, end, IM_COL32(20, 20, 20, 200));

    float hp = 0.0f;
    bool dead = true;
    if (living != nullptr) {
        hp = std::clamp(living->hp, 0.0f, 1.0f);
        dead = living->GetIsDead() || hp <= 0.0f;
    }

    if (!dead) {
        const ImU32 fill = color_by_profession && living != nullptr
                               ? ProfessionColor(living->primary)
                               : HealthColor(hp);
        draw->AddRectFilled(origin, ImVec2{origin.x + size.x * hp, end.y}, fill);
    }
    draw->AddRect(origin, end, hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(0, 0, 0, 255));

    // Target highlight
    if (GW::Agents::GetTargetId() == member.agent_id) {
        draw->AddRect(origin, end, IM_COL32(255, 220, 60, 255), 0.0f, 0, 2.0f);
    }

    static const std::string kEmpty;
    const std::string& name = (member.name != nullptr && member.name->ready) ? member.name->utf8 : kEmpty;
    char text[96];
    if (dead) {
        std::snprintf(text, sizeof(text), "%s (dead)", name.empty() ? "..." : name.c_str());
    }
    else if (show_percent) {
        std::snprintf(text, sizeof(text), "%s  %d%%", name.empty() ? "..." : name.c_str(),
                      static_cast<int>(std::lround(hp * 100.0f)));
    }
    else {
        std::snprintf(text, sizeof(text), "%s", name.empty() ? "..." : name.c_str());
    }
    const ImVec2 text_size = ImGui::CalcTextSize(text);
    const ImVec2 text_pos{origin.x + 6.0f, origin.y + (size.y - text_size.y) * 0.5f};
    draw->AddText(ImVec2{text_pos.x + 1.0f, text_pos.y + 1.0f}, IM_COL32(0, 0, 0, 255), text);
    draw->AddText(text_pos, dead ? IM_COL32(170, 170, 170, 255) : IM_COL32(255, 255, 255, 255), text);

    if (show_status_flags && living != nullptr && !dead) {
        char flags[8];
        size_t count = 0;
        auto push = [&](const char flag) {
            if (count + 1 < sizeof(flags)) {
                flags[count++] = flag;
            }
        };
        if (living->GetIsHexed()) {
            push('H');
        }
        if (living->GetIsConditioned()) {
            push('C');
        }
        if (living->GetIsPoisoned()) {
            push('P');
        }
        if (living->GetIsBleeding()) {
            push('B');
        }
        if (living->GetIsDeepWounded()) {
            push('D');
        }
        flags[count] = '\0';
        if (count > 0) {
            const ImVec2 flag_size = ImGui::CalcTextSize(flags);
            draw->AddText(ImVec2{end.x - flag_size.x - 4.0f, text_pos.y}, IM_COL32(255, 120, 120, 255), flags);
        }
    }

    if (hovered) {
        constexpr std::array<ImGuiMouseButton, 3> mouse_buttons = {ImGuiMouseButton_Left, ImGuiMouseButton_Right,
                                                                  ImGuiMouseButton_Middle};
        for (size_t b = 0; b < mouse_buttons.size(); ++b) {
            if (ImGui::IsMouseClicked(mouse_buttons[b])) {
                HandleClick(member.agent_id, static_cast<Button>(b));
            }
        }
    }
    ImGui::PopID();
}

void HealBot::Draw(IDirect3DDevice9*)
{
    if (!InExplorableOrOutpost()) {
        return;
    }
    if (hide_in_outpost && GW::Map::GetInstanceType() == GW::Constants::InstanceType::Outpost) {
        return;
    }

    RefreshMembers();
    if (members.empty()) {
        return;
    }

    ImGui::SetNextWindowSize(ImVec2{bar_width + 16.0f, 0.0f}, ImGuiCond_FirstUseEver);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0.0f, spacing});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{4.0f, 4.0f});
    if (ImGui::Begin(Name(), GetVisiblePtr(), GetWinFlags(ImGuiWindowFlags_AlwaysAutoResize))) {
        for (Member& member : members) {
            DrawMemberBar(member, bar_width);
        }
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}
