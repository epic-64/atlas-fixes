#include "render/inventory_screen.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include <imgui.h>

#include "game/inventory.h"
#include "game/state.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/ui_kit.h"

namespace af::inventory_screen {
namespace {

using namespace af::ui;
using state::EquipSlot;
using state::InventoryItem;
using state::ItemType;

constexpr int kWeightStat = 7;  // EPrimalCharacterStatusValue::Weight
constexpr const char* kPayload = "AF_ITEM";

// --- Filters and sorting ---------------------------------------------------------------------

enum class Filter { All, Weapons, Armor, Consumables, Resources, Structures, Other, Count };
constexpr const char* kFilterNames[] = {"All", "Weapons", "Armour", "Use", "Resources", "Structures", "Other"};

bool Matches(const InventoryItem& it, Filter f) {
    switch (f) {
    case Filter::All: return true;
    case Filter::Weapons:
        return it.type == ItemType::Weapon || it.type == ItemType::Ammo || it.type == ItemType::Attachment;
    case Filter::Armor: return it.type == ItemType::Equipment;
    case Filter::Consumables: return it.type == ItemType::Consumable;
    case Filter::Resources: return it.type == ItemType::Resource;
    case Filter::Structures: return it.type == ItemType::Structure;
    default: return it.type == ItemType::Skin || it.type == ItemType::Artifact;
    }
}

enum class Sort { Game, Name, Type, Weight, Count };
constexpr const char* kSortNames[] = {"Newest", "Name", "Type", "Weight"};

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The worn-equipment row, in body order.
struct WornSlot {
    EquipSlot slot;
    const char* label;
};
constexpr WornSlot kWorn[] = {{EquipSlot::Hat, "Head"},     {EquipSlot::Shirt, "Body"}, {EquipSlot::Gloves, "Hands"},
                              {EquipSlot::Pants, "Legs"},   {EquipSlot::Boots, "Feet"}, {EquipSlot::Shield, "Shield"}};

// --- State ---------------------------------------------------------------------------------

struct Payload {
    state::ItemId id;
    bool equipped;
    EquipSlot slot;
};

struct {
    char search[64] = "";
    Filter filter = Filter::All;
    Sort sort = Sort::Game;
    state::ItemId selected;
    state::ItemId hovered;  // this frame's item under the cursor
    float alpha = 0;
} g;

// Shared with the window procedure (game thread).
std::atomic<bool> g_active{false}, g_captureAll{false}, g_typing{false}, g_overItem{false};
std::atomic<float> g_x0{0}, g_y0{0}, g_x1{0}, g_y1{0};

void Do(inventory::Op op, const InventoryItem& it, int slot = -1) { inventory::Request({op, it.id, slot}); }

// What a double-click does: the item's main action.
void DefaultAction(const InventoryItem& it) {
    if (it.equipped) Do(inventory::Op::Unequip, it);
    else if (it.canEquip && it.equipSlot != EquipSlot::None) Do(inventory::Op::Equip, it);
    else if (it.canUse) Do(inventory::Op::Use, it);
}

const char* DefaultActionName(const InventoryItem& it) {
    if (it.equipped) return "Take off";
    if (it.canEquip && it.equipSlot != EquipSlot::None) return "Wear";
    if (it.canUse) return it.type == ItemType::Structure ? "Place" : it.type == ItemType::Weapon ? "Hold" : "Use";
    return nullptr;
}

Rgb Spoil(float frac) { return frac > 0.5f ? Mix(kWarn, kGood, (frac - 0.5f) / 0.5f) : Mix(kDanger, kWarn, frac / 0.5f); }

// --- Drawing -------------------------------------------------------------------------------

// A thin bar along the bottom of a slot.
void SlotBar(ImDrawList* dl, ImVec2 a, ImVec2 b, float y, float frac, Rgb color, float A, float S) {
    float bw = (b.x - a.x) - 12 * S, bh = 3 * S;
    ImVec2 p(a.x + 6 * S, y);
    dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), Col({0, 0, 0}, 0.6f * A), bh / 2);
    if (frac > 0.005f) dl->AddRectFilled(p, ImVec2(p.x + std::max(bh, bw * frac), p.y + bh), Col(color, 0.95f * A), bh / 2);
}

// One item slot: icon, quantity, hotbar key, durability and spoil bars, quality edge.
void ItemSlot(ImDrawList* dl, ImVec2 a, ImVec2 b, const InventoryItem& it, bool hovered, bool selected, float A, float S,
              bool showHotkey = true) {
    const fonts::Set& f = fonts::Get();
    float r = 8 * S;
    Rgb quality = it.qualityColor ? FromArgb(it.qualityColor) : kWhite;
    dl->AddRectFilled(a, b, Col(Mix(kPanel, quality, it.qualityColor ? 0.16f : 0.05f), (hovered ? 0.95f : 0.8f) * A), r);
    if (hovered) dl->AddRectFilled(a, b, Col(kWhite, 0.06f * A), r);
    if (it.qualityColor) dl->AddRect(a, b, Col(quality, 0.55f * A), r, 0, 1.0f * S);
    else dl->AddRect(a, b, Col(kWhite, (hovered ? 0.22f : 0.08f) * A), r, 0, 1.0f * S);
    if (selected) dl->AddRect(a, b, Col(kWhite, 0.85f * A), r, 0, 2.0f * S);
    if (it.inHand) dl->AddRect(a, b, Col(kXp, 0.95f * A), r, 0, 2.0f * S);

    float pad = (b.x - a.x) * 0.14f;
    bool broken = it.durability == 0;
    ImU32 tint = broken ? Col({1.0f, 0.45f, 0.45f}, 0.6f * A) : Col(kWhite, A);
    GameIcon(dl, it.icon, it.name, ImVec2(a.x + pad, a.y + pad * 0.8f), ImVec2(b.x - pad, b.y - pad * 1.2f), tint, A);
    if (it.blueprint) ShadowText(dl, f.label, ImVec2(a.x + 5 * S, b.y - 20 * S), Col({0.55f, 0.75f, 1.0f}, A), A, "BP");

    if (it.maxQuantity > 1 || it.quantity > 1) {
        char q[16];
        snprintf(q, sizeof(q), "%d", it.quantity);
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, q);
        ShadowText(dl, f.label, ImVec2(b.x - 5 * S - ts.x, b.y - 4 * S - ts.y), Col(kWhite, 0.95f * A), A, q);
    }
    if (showHotkey && it.hotbarSlot >= 0) {
        char k[4];
        snprintf(k, sizeof(k), "%d", (it.hotbarSlot + 1) % 10);
        ImVec2 c(a.x + 10 * S, a.y + 10 * S);
        dl->AddCircleFilled(c, 7.5f * S, Col(kXp, 0.85f * A), 16);
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, k);
        dl->AddText(f.label, f.label->FontSize, ImVec2(std::round(c.x - ts.x / 2), std::round(c.y - ts.y / 2)),
                    Col(kPanel, A), k);
    }
    float barY = b.y - 7 * S;
    if (it.durability >= 0) {
        SlotBar(dl, a, b, barY, it.durability, DurabilityColor(it.durability), A, S);
        barY -= 5 * S;
    }
    if (it.spoilLeft >= 0 && it.spoilTime > 0) SlotBar(dl, a, b, barY, it.spoilLeft / it.spoilTime, Spoil(it.spoilLeft / it.spoilTime), A, S);
}

void EmptySlot(ImDrawList* dl, ImVec2 a, ImVec2 b, const char* label, bool target, float A, float S) {
    float r = 8 * S;
    dl->AddRectFilled(a, b, Col(kPanel, 0.45f * A), r);
    dl->AddRect(a, b, Col(target ? kXp : kWhite, (target ? 0.9f : 0.07f) * A), r, 0, (target ? 2.0f : 1.0f) * S);
    if (!label || !*label) return;
    ImFont* font = fonts::Get().label;
    ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, label);
    dl->AddText(font, font->FontSize, ImVec2(std::round((a.x + b.x - ts.x) / 2), std::round((a.y + b.y - ts.y) / 2)),
                Col(kWhite, 0.28f * A), label);
}

void FormatWeight(char* out, size_t n, float w) {
    if (w >= 100) snprintf(out, n, "%.0f", w);
    else snprintf(out, n, "%.1f", w);
}

void Tooltip(const InventoryItem& it, float S) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * S, 10 * S));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8 * S);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1, 1, 1, 0.12f));
    if (ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(300 * S);
        Rgb nameColor = it.qualityColor ? Mix(FromArgb(it.qualityColor), kWhite, 0.25f) : kWhite;
        ImGui::TextColored(ImVec4(nameColor.r, nameColor.g, nameColor.b, 1), "%s", it.name.c_str());
        const fonts::Set& f = fonts::Get();
        ImGui::PushFont(f.label);
        if (!it.category.empty()) ImGui::TextDisabled("%s", it.category.c_str());
        if (!it.description.empty()) {
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.72f));
            ImGui::TextWrapped("%s", it.description.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        char w[32];
        FormatWeight(w, sizeof(w), it.weight);
        if (it.maxQuantity > 1) ImGui::Text("%d / %d   Weight %s", it.quantity, it.maxQuantity, w);
        else ImGui::Text("Weight %s", w);
        if (it.durability >= 0) {
            Rgb c = DurabilityColor(it.durability);
            ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1), it.durability == 0 ? "Broken" : "Durability %.0f%%",
                               it.durability * 100);
        }
        if (it.spoilLeft >= 0) {
            char t[16];
            FormatRemaining(t, sizeof(t), it.spoilLeft);
            Rgb c = Spoil(it.spoilTime > 0 ? it.spoilLeft / it.spoilTime : 1);
            ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1), it.quantity > 1 ? "Next spoils in %s" : "Spoils in %s", t);
        }
        ImGui::Spacing();
        std::string hint;
        if (const char* act = DefaultActionName(it)) hint = std::string("Double-click: ") + act + "   ";
        hint += "Right-click: more";
        if (!it.equipped && it.canSlot) hint += "   1-0: hotbar";
        ImGui::TextDisabled("%s", hint.c_str());
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

void ContextMenu(const InventoryItem& it) {
    bool wearable = it.canEquip && it.equipSlot != EquipSlot::None;
    if (it.canUse && !it.equipped && !wearable && ImGui::MenuItem(DefaultActionName(it))) Do(inventory::Op::Use, it);
    if (it.equipped) {
        if (ImGui::MenuItem("Take off")) Do(inventory::Op::Unequip, it);
    } else if (wearable) {
        if (ImGui::MenuItem("Wear")) Do(inventory::Op::Equip, it);
    }
    if (it.quantity > 1) {
        if (ImGui::MenuItem("Split in half")) Do(inventory::Op::SplitHalf, it);
        if (ImGui::MenuItem("Split one off")) Do(inventory::Op::SplitOne, it);
    }
    if (!it.equipped && it.canSlot) {
        if (ImGui::BeginMenu("Put on hotbar")) {
            for (int i = 0; i < state::kHotbarSlots; ++i) {
                char k[16];
                snprintf(k, sizeof(k), "Slot %d", (i + 1) % 10);
                if (ImGui::MenuItem(k, nullptr, it.hotbarSlot == i)) Do(inventory::Op::SetHotbar, it, i);
            }
            ImGui::EndMenu();
        }
        if (it.hotbarSlot >= 0 && ImGui::MenuItem("Take off hotbar")) Do(inventory::Op::ClearHotbar, it);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Drop")) Do(inventory::Op::Drop, it);
}

// An invisible button over a slot: hover, select, double-click, context menu, drag source.
// Returns true while hovered.
bool SlotInput(const char* id, ImVec2 a, ImVec2 b, const InventoryItem* it, float S) {
    ImGui::SetCursorScreenPos(a);
    ImGui::InvisibleButton(id, ImVec2(b.x - a.x, b.y - a.y), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (!it) return hovered;
    if (hovered) g.hovered = it->id;
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g.selected = it->id;
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) DefaultAction(*it);
    if (ImGui::BeginPopupContextItem("ctx")) {
        g.selected = it->id;
        ContextMenu(*it);
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
        Payload p{it->id, it->equipped, it->equipSlot};
        ImGui::SetDragDropPayload(kPayload, &p, sizeof(p));
        ImGui::EndDragDropSource();
    }
    if (hovered && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) && !ImGui::GetDragDropPayload())
        Tooltip(*it, S);
    return hovered;
}

const Payload* AcceptPayload(bool& hovering) {
    hovering = false;
    if (!ImGui::BeginDragDropTarget()) return nullptr;
    hovering = true;
    const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    ImGui::EndDragDropTarget();
    return p ? static_cast<const Payload*>(p->Data) : nullptr;
}

const InventoryItem* Find(const state::Inventory& inv, state::ItemId id) {
    for (const auto* list : {&inv.items, &inv.equipped})
        for (const InventoryItem& it : *list)
            if (it.id == id) return &it;
    return nullptr;
}

// A pill-shaped toggle; returns true when clicked.
bool Chip(const char* label, bool on, float S) {
    const fonts::Set& f = fonts::Get();
    ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, label);
    ImVec2 size(ts.x + 20 * S, 24 * S);
    ImVec2 a = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(label, size);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + size.x, a.y + size.y);
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.35f) : kPanel, on ? 0.95f : (hovered ? 0.9f : 0.6f)), size.y / 2);
    dl->AddRect(a, b, Col(on ? kXp : kWhite, on ? 0.8f : 0.12f), size.y / 2, 0, 1.0f * S);
    dl->AddText(f.label, f.label->FontSize, ImVec2(std::round(a.x + 10 * S), std::round(a.y + (size.y - ts.y) / 2)),
                Col(kWhite, on ? 1.0f : 0.75f), label);
    return clicked;
}

void SectionLabel(ImDrawList* dl, ImVec2 pos, const char* text, float A) {
    ImFont* font = fonts::Get().label;
    dl->AddText(font, font->FontSize, ImVec2(std::round(pos.x), std::round(pos.y)), Col(kWhite, 0.45f * A), text);
}

}  // namespace

void Draw(const state::Snapshot& s, ImVec2 clientOrigin) {
    const state::Inventory& inv = s.inventory;
    bool open = inv.open && inv.ours;
    float dt = ImGui::GetIO().DeltaTime;
    g.alpha = open ? Approach(g.alpha, 1.0f, 14.0f, dt) : 0.0f;
    g_active = open;
    if (!open) {
        g_captureAll = g_typing = g_overItem = false;
        return;
    }
    const float A = g.alpha, S = fonts::Get().scale;
    const fonts::Set& f = fonts::Get();
    ImVec2 screen = ImGui::GetIO().DisplaySize;
    g.hovered = {};

    // Geometry: where the game laid out the panel we replace (its character view), or a
    // column on the left if that isn't known. The grid fills the width.
    const float gap = 6 * S, pad = 18 * S, scrollbar = 10 * S;
    ImVec2 pos(std::round(40 * S), std::round(100 * S));
    ImVec2 size(8 * 62 * S + 7 * gap + 2 * pad + scrollbar, std::round(screen.y - pos.y - 40 * S));
    if (inv.anchorW > 300 * S && inv.anchorH > 400 * S) {
        pos = ImVec2(std::round(inv.anchorX - clientOrigin.x), std::round(inv.anchorY - clientOrigin.y));
        size = ImVec2(std::round(inv.anchorW), std::round(inv.anchorH));
    }
    const float gridW = size.x - 2 * pad - scrollbar;
    const int cols = std::max(4, int((gridW + gap) / (62 * S + gap)));
    const float cell = std::floor((gridW - (cols - 1) * gap) / cols);

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, A);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse;
    if (!ImGui::Begin("##af_inventory", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleVar(3);
        return;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p0 = ImGui::GetWindowPos(), p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, Col(kPanel, 0.86f * A), 14 * S);
    dl->AddRect(p0, p1, Col(kWhite, 0.08f * A), 14 * S, 0, 1.0f * S);
    const float x0 = p0.x + pad, right = x0 + gridW;
    float y = p0.y + pad;

    // Header: title, item count, weight.
    {
        dl->AddText(f.text, f.text->FontSize, ImVec2(x0, y), Col(kWhite, A), "Inventory");
        char count[48];
        if (inv.maxItems > 0) snprintf(count, sizeof(count), "%d / %d items", int(inv.items.size()), inv.maxItems);
        else snprintf(count, sizeof(count), "%d items", int(inv.items.size()));
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, count);
        dl->AddText(f.label, f.label->FontSize, ImVec2(right - ts.x, y + (f.text->FontSize - ts.y) / 2),
                    Col(kWhite, 0.55f * A), count);
        y += f.text->FontSize + 8 * S;

        float cur = s.player.current[kWeightStat], max = s.player.max[kWeightStat];
        float frac = max > 0 ? std::clamp(cur / max, 0.0f, 1.0f) : 0.0f;
        bool over = max > 0 && cur >= max;
        Rgb color = over ? kDanger : Mix(kWeight, kWarn, std::clamp((frac - 0.75f) / 0.15f, 0.0f, 1.0f));
        Icon(dl, icons::kWeight, ImVec2(x0 + 8 * S, y + 7 * S), 16 * S, Col(color, A));
        float bx = x0 + 24 * S, bw = gridW - 24 * S - 92 * S, bh = 6 * S, by = y + 4 * S;
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), Col({0, 0, 0}, 0.5f * A), bh / 2);
        if (frac > 0.003f) dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::max(bh, bw * frac), by + bh), Col(color, A), bh / 2);
        char w[48];
        snprintf(w, sizeof(w), "%.0f / %.0f", cur, max);
        ImVec2 ts2 = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, w);
        dl->AddText(f.label, f.label->FontSize, ImVec2(right - ts2.x, y + 7 * S - ts2.y / 2),
                    Col(over ? kDanger : kWhite, (over ? 1.0f : 0.75f) * A), w);
        y += 22 * S;
    }

    // Worn equipment.
    {
        SectionLabel(dl, ImVec2(x0, y), "Worn", A);
        y += f.label->FontSize + 4 * S;
        const int n = int(std::size(kWorn));
        float slotW = (gridW - (n - 1) * gap) / n, slotH = cell;
        for (int i = 0; i < n; ++i) {
            ImVec2 a(x0 + i * (slotW + gap), y), b(a.x + slotW, a.y + slotH);
            const InventoryItem* worn = nullptr;
            for (const InventoryItem& it : inv.equipped)
                if (it.equipSlot == kWorn[i].slot) worn = &it;
            ImGui::PushID(100 + i);
            bool hovered = SlotInput("worn", a, b, worn, S);
            bool targeted = false;
            if (const Payload* p = AcceptPayload(targeted)) {
                if (!p->equipped && p->slot == kWorn[i].slot)
                    inventory::Request({inventory::Op::Equip, p->id});
            }
            const ImGuiPayload* dragging = ImGui::GetDragDropPayload();
            bool fits = dragging && dragging->IsDataType(kPayload) &&
                        static_cast<const Payload*>(dragging->Data)->slot == kWorn[i].slot &&
                        !static_cast<const Payload*>(dragging->Data)->equipped;
            if (worn) {
                float side = std::min(slotW, slotH);
                ImVec2 ia(a.x + (slotW - side) / 2, a.y), ib(ia.x + side, a.y + side);
                dl->AddRectFilled(a, b, Col(kPanel, 0.45f * A), 8 * S);
                ItemSlot(dl, ia, ib, *worn, hovered, g.selected == worn->id, A, S, false);
                if (fits) dl->AddRect(a, b, Col(kXp, 0.9f * A), 8 * S, 0, 2.0f * S);
            } else {
                EmptySlot(dl, a, b, kWorn[i].label, fits && targeted ? true : fits, A, S);
            }
            ImGui::PopID();
        }
        y += slotH + 14 * S;
    }

    // Filters, search and sort.
    {
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::PushFont(f.label);
        float cx = x0;
        for (int i = 0; i < int(Filter::Count); ++i) {
            float w = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, kFilterNames[i]).x + 20 * S;
            if (cx > x0 && cx + w > right) {  // wrap
                cx = x0;
                y += 24 * S + 6 * S;
            }
            ImGui::SetCursorScreenPos(ImVec2(cx, y));
            if (Chip(kFilterNames[i], g.filter == Filter(i), S)) g.filter = Filter(i);
            cx += w + 6 * S;
        }
        y += 24 * S + 8 * S;
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 5 * S));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.55f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0.65f));
        float sortW = 120 * S;
        ImGui::SetNextItemWidth(gridW - sortW - 8 * S);
        ImGui::InputTextWithHint("##search", "Search", g.search, sizeof(g.search));
        g_typing = ImGui::IsItemActive();
        ImGui::SameLine(0, 8 * S);
        ImGui::SetNextItemWidth(sortW);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0.45f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0.6f));
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(kXp.r, kXp.g, kXp.b, 0.3f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(kXp.r, kXp.g, kXp.b, 0.45f));
        if (ImGui::BeginCombo("##sort", kSortNames[int(g.sort)])) {
            for (int i = 0; i < int(Sort::Count); ++i)
                if (ImGui::Selectable(kSortNames[i], g.sort == Sort(i))) g.sort = Sort(i);
            ImGui::EndCombo();
        }
        ImGui::PopStyleColor(8);
        ImGui::PopStyleVar(2);
        ImGui::PopFont();
        y += ImGui::GetFrameHeight() + 10 * S;
    }

    // The items.
    std::vector<const InventoryItem*> shown;
    std::string needle = Lower(g.search);
    for (const InventoryItem& it : inv.items) {
        if (!Matches(it, g.filter)) continue;
        if (!needle.empty() && Lower(it.name).find(needle) == std::string::npos &&
            Lower(it.category).find(needle) == std::string::npos)
            continue;
        shown.push_back(&it);
    }
    // The game keeps the newest last; "Newest" shows those first.
    switch (g.sort) {
    case Sort::Game: std::reverse(shown.begin(), shown.end()); break;
    case Sort::Name:
        std::stable_sort(shown.begin(), shown.end(), [](auto* a, auto* b) { return Lower(a->name) < Lower(b->name); });
        break;
    case Sort::Type:
        std::stable_sort(shown.begin(), shown.end(), [](auto* a, auto* b) {
            return a->type != b->type ? a->type < b->type : Lower(a->name) < Lower(b->name);
        });
        break;
    case Sort::Weight:
        std::stable_sort(shown.begin(), shown.end(), [](auto* a, auto* b) { return a->weight > b->weight; });
        break;
    default: break;
    }

    const float hotbarH = (gridW - 9 * gap) / 10;
    const float bottom = p1.y - pad - hotbarH - f.label->FontSize - 6 * S - 14 * S;
    {
        ImGui::SetCursorScreenPos(ImVec2(x0, y));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##grid", ImVec2(gridW + 10 * S, std::max(cell, bottom - y)), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        ImDrawList* gdl = ImGui::GetWindowDrawList();
        ImVec2 g0 = ImGui::GetCursorScreenPos();
        int rows = (int(shown.size()) + cols - 1) / cols;
        for (size_t i = 0; i < shown.size(); ++i) {
            const InventoryItem& it = *shown[i];
            int c = int(i) % cols, r = int(i) / cols;
            ImVec2 a(g0.x + c * (cell + gap), g0.y + r * (cell + gap)), b(a.x + cell, a.y + cell);
            ImGui::PushID(int(i));
            bool hovered = SlotInput("item", a, b, &it, S);
            ItemSlot(gdl, a, b, it, hovered, g.selected == it.id, A, S);
            ImGui::PopID();
        }
        if (shown.empty()) {
            const char* msg = inv.items.empty() ? "Nothing carried" : "Nothing matches";
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
            gdl->AddText(f.label, f.label->FontSize, ImVec2(g0.x + (gridW - ts.x) / 2, g0.y + 30 * S), Col(kWhite, 0.4f * A), msg);
        }
        ImGui::SetCursorScreenPos(g0);
        ImGui::Dummy(ImVec2(gridW, std::max(1.0f, rows * (cell + gap))));
        ImGui::EndChild();
        // Dropping something worn on the grid takes it off.
        bool targeted = false;
        if (const Payload* p = AcceptPayload(targeted))
            if (p->equipped) inventory::Request({inventory::Op::Unequip, p->id});
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }

    // Hotbar.
    {
        float hy = p1.y - pad - hotbarH;
        SectionLabel(dl, ImVec2(x0, hy - f.label->FontSize - 4 * S), "Hotbar", A);
        std::array<const InventoryItem*, state::kHotbarSlots> slots{};
        for (const InventoryItem& it : inv.items)
            if (it.hotbarSlot >= 0 && it.hotbarSlot < state::kHotbarSlots) slots[it.hotbarSlot] = &it;
        for (int i = 0; i < state::kHotbarSlots; ++i) {
            ImVec2 a(x0 + i * (hotbarH + gap), hy), b(a.x + hotbarH, a.y + hotbarH);
            ImGui::PushID(200 + i);
            bool hovered = SlotInput("hot", a, b, slots[i], S);
            bool targeted = false;
            if (const Payload* p = AcceptPayload(targeted))
                if (!p->equipped) inventory::Request({inventory::Op::SetHotbar, p->id, i});
            const ImGuiPayload* dragging = ImGui::GetDragDropPayload();
            bool canDrop = dragging && dragging->IsDataType(kPayload) && !static_cast<const Payload*>(dragging->Data)->equipped;
            if (slots[i]) {
                ItemSlot(dl, a, b, *slots[i], hovered, g.selected == slots[i]->id, A, S, false);
                if (targeted && canDrop) dl->AddRect(a, b, Col(kXp, 0.9f * A), 8 * S, 0, 2.0f * S);
            } else {
                EmptySlot(dl, a, b, nullptr, targeted && canDrop, A, S);
            }
            char k[4];
            snprintf(k, sizeof(k), "%d", (i + 1) % 10);
            ShadowText(dl, f.label, ImVec2(a.x + 5 * S, a.y + 2 * S), Col(kWhite, 0.5f * A), A, k);
            ImGui::PopID();
        }
    }

    // Number keys put the item under the cursor on that hotbar slot (again: take it off).
    if (const InventoryItem* it = Find(inv, g.hovered); it && !it->equipped && it->canSlot && !g_typing) {
        for (int i = 0; i < state::kHotbarSlots; ++i) {
            ImGuiKey key = i == 9 ? ImGuiKey_0 : ImGuiKey(ImGuiKey_1 + i);  // keys 1..9, then 0
            if (ImGui::IsKeyPressed(key, false))
                inventory::Request({it->hotbarSlot == i ? inventory::Op::ClearHotbar : inventory::Op::SetHotbar, it->id, i});
        }
    }

    // For the window procedure.
    g_x0 = p0.x;
    g_y0 = p0.y;
    g_x1 = p1.x;
    g_y1 = p1.y;
    g_overItem = g.hovered.Valid();
    g_captureAll = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) || ImGui::IsAnyItemActive() ||
                   ImGui::GetDragDropPayload() != nullptr;

    ImGui::End();
    ImGui::PopStyleVar(3);
}

bool Active() { return g_active; }

bool WantsMouse(float x, float y) {
    if (!g_active) return false;
    return g_captureAll || (x >= g_x0 && x < g_x1 && y >= g_y0 && y < g_y1);
}

bool WantsKey(unsigned int vk) {
    if (!g_active) return false;
    if (g_typing) return vk != 0x1B;  // Escape still closes the game's screen
    return g_overItem && vk >= '0' && vk <= '9';
}

}  // namespace af::inventory_screen
