#include "render/inventory_screen.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <format>
#include <cstdio>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // BeginDragDropTargetCustom

#include "game/inventory.h"
#include "game/state.h"
#include "render/fonts.h"
#include "render/icons.h"
#include "render/screen_kit.h"
#include "render/ui_kit.h"

namespace af::inventory_screen {
namespace {

using namespace af::ui;
using state::EquipSlot;
using state::InventoryItem;
using state::ItemType;

constexpr int kWeightStat = 7;  // EPrimalCharacterStatusValue::Weight
constexpr const char* kPayload = "AF_ITEM";
constexpr const char* kTransferPayload = "AF_TRANSFER";  // between the player and a station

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

// The screens' fonts: the same roles as the HUD's, at the larger screen sizes.
const fonts::Set& ScreenFonts() {
    static fonts::Set set;
    const fonts::Set& base = fonts::Get();
    set = base;
    if (base.screenText) {
        set.text = base.screenText;
        set.label = base.screenLabel;
        set.title = base.screenTitle;
        set.heading = base.screenHeading;
    }
    return set;
}

// --- State ---------------------------------------------------------------------------------

struct Payload {
    state::ItemId id;
    bool equipped;
    EquipSlot slot;
};

enum class Tab { Items, Character, Crafting };
enum class RFilter;
enum class RSort;

struct {
    Tab tab = Tab::Items;
    // Crafting tab
    char recipeSearch[64] = "";
    RFilter recipeFilter{};
    RSort recipeSort{};
    state::ItemId selectedRecipe, hoveredRecipe;
    std::array<float, state::kStatusNames.size()> levelFlash{};  // 1 right after a level-up, fades
    // Crafting station
    const void* stationKey = nullptr;
    char stationSearch[64] = "";
    bool stationCanMake = false;  // only makeable recipes
    bool stationBag = false;      // the Inventory tab instead of Recipes
    state::ItemId stationRecipe;
    // Storage box
    const void* storageKey = nullptr;
    char storageSearch[64] = "";
    Sort storageSort = Sort::Type;
    // Creature page
    const void* creatureKey = nullptr;
    bool creatureItems = false;  // the Items tab instead of the page about them
    int amount = 1;  // in the popup that asks how many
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

void MoveAll(const std::vector<const InventoryItem*>& items, bool put) {
    for (const InventoryItem* it : items) Do(put ? inventory::Op::StationPut : inventory::Op::StationTake, *it, std::max(it->quantity, 1));
}

// What a double-click does: the item's main action.
void DefaultAction(const InventoryItem& it) {
    if (it.equipped) Do(inventory::Op::Unequip, it);
    else if (it.canEquip && it.equipSlot != EquipSlot::None) Do(inventory::Op::Equip, it);
    else if (it.canUse) Do(inventory::Op::Use, it);
}

// Why an item can't go on every hotbar slot ("" if it can), e.g. at the weapon limit.
std::string HotbarLimit(const InventoryItem& it) {
    constexpr uint16_t kAll = (1u << state::kHotbarSlots) - 1;
    if (!it.canSlot || it.hotbarSlots == kAll) return {};
    std::string kind = it.slotType.empty() ? "item" : it.slotType;
    for (char& c : kind) c = char(std::tolower(static_cast<unsigned char>(c)));
    return it.hotbarSlots ? "Hotbar " + kind + " limit reached: swap it for one" : "Hotbar " + kind + " limit reached";
}

// The "Slot 1..0" entries of a hotbar menu, only the allowed ones enabled.
void HotbarMenuItems(const InventoryItem& it) {
    if (std::string why = HotbarLimit(it); !why.empty()) ImGui::TextDisabled("%s", why.c_str());
    for (int i = 0; i < state::kHotbarSlots; ++i) {
        char k[16];
        snprintf(k, sizeof(k), "Slot %d", (i + 1) % 10);
        bool allowed = (it.hotbarSlots >> i) & 1;
        if (ImGui::MenuItem(k, nullptr, it.hotbarSlot == i, allowed)) Do(inventory::Op::SetHotbar, it, i);
    }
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

// A round number badge in a slot's top-left corner, sized to its text.
void Badge(ImDrawList* dl, ImVec2 corner, const char* text, Rgb color, float alpha, float A, float S) {
    ImFont* font = ScreenFonts().label;
    float size = font->FontSize * 0.85f;  // a touch smaller than labels: it sits on the icon
    ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0, text);
    float r = std::max(ts.x, ts.y * 0.8f) / 2 + 3 * S;
    ImVec2 c(corner.x + r + 2 * S, corner.y + r + 2 * S);
    dl->AddCircleFilled(c, r, Col(color, alpha), 20);
    dl->AddText(font, size, ImVec2(std::round(c.x - ts.x / 2), CentredTextY(font, size, c.y)), Col(kPanel, A), text);
}

// One item slot: icon, quantity, hotbar key, durability and spoil bars, quality edge.
void ItemSlot(ImDrawList* dl, ImVec2 a, ImVec2 b, const InventoryItem& it, bool hovered, bool selected, float A, float S,
              bool showHotkey = true) {
    const fonts::Set& f = ScreenFonts();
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
        Badge(dl, a, k, kXp, 0.85f * A, A, S);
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
    ImFont* font = ScreenFonts().label;
    ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, label);
    dl->AddText(font, font->FontSize, ImVec2(std::round((a.x + b.x - ts.x) / 2), CentredTextY(font, (a.y + b.y) / 2)),
                Col(kWhite, 0.28f * A), label);
}

void FormatWeight(char* out, size_t n, float w) {
    if (w >= 100) snprintf(out, n, "%.0f", w);
    else snprintf(out, n, "%.1f", w);
}

// What the repair entry says: "Repair", or why it can't be done now. Null: nothing to repair.
const char* RepairLabel(const InventoryItem& it) {
    switch (it.repair) {
    case state::Repair::Ready: return "Repair";
    case state::Repair::Missing: return "Repair (not enough resources)";
    case state::Repair::Worn: return "Repair (take it off first)";
    case state::Repair::Station: return "Repair (at a crafting station)";
    case state::Repair::Queued: return "Repairing...";
    default: return nullptr;
    }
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
            HotbarMenuItems(it);
            ImGui::EndMenu();
        }
        if (it.hotbarSlot >= 0 && ImGui::MenuItem("Take off hotbar")) Do(inventory::Op::ClearHotbar, it);
    }
    if (const char* repair = RepairLabel(it))
        if (ImGui::MenuItem(repair, nullptr, false, it.repair == state::Repair::Ready)) Do(inventory::Op::Repair, it);
    ImGui::Separator();
    if (ImGui::MenuItem("Drop")) Do(inventory::Op::Drop, it);
}

// Padding of the context menus: they open from grids that set theirs to zero.
const ImVec2 kMenuPadding(12, 10);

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
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMenuPadding.x * S, kMenuPadding.y * S));
    if (ImGui::BeginPopupContextItem("ctx")) {
        g.selected = it->id;
        ContextMenu(*it);
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
        Payload p{it->id, it->equipped, it->equipSlot};
        ImGui::SetDragDropPayload(kPayload, &p, sizeof(p));
        ImGui::EndDragDropSource();
    }
    return hovered;
}

// The dropped payload, copied: EndDragDropTarget clears ImGui's copy right after delivery.
const Payload* AcceptPayload(bool& hovering) {
    static Payload dropped;
    hovering = false;
    if (!ImGui::BeginDragDropTarget()) return nullptr;
    hovering = true;
    const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
    bool delivered = p && p->Data && p->DataSize == sizeof(Payload);
    if (delivered) dropped = *static_cast<const Payload*>(p->Data);
    ImGui::EndDragDropTarget();
    return delivered ? &dropped : nullptr;
}

const InventoryItem* Find(const state::Inventory& inv, state::ItemId id) {
    for (const auto* list : {&inv.items, &inv.equipped})
        for (const InventoryItem& it : *list)
            if (it.id == id) return &it;
    return nullptr;
}

// A pill-shaped toggle; returns true when clicked.
bool Chip(const char* label, bool on, float S, ImFont* font = nullptr) {
    if (!font) font = ScreenFonts().label;
    ImVec2 ts = font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, label);
    ImVec2 size(std::round(ts.x + font->FontSize * 1.5f), std::round(font->FontSize + 11 * S));
    ImVec2 a = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton(label, size);
    bool hovered = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 b(a.x + size.x, a.y + size.y);
    dl->AddRectFilled(a, b, Col(on ? Mix(kPanel, kXp, 0.35f) : kPanel, on ? 0.95f : (hovered ? 0.9f : 0.6f)), size.y / 2);
    dl->AddRect(a, b, Col(on ? kXp : kWhite, on ? 0.8f : 0.12f), size.y / 2, 0, 1.0f * S);
    dl->AddText(font, font->FontSize, ImVec2(std::round(a.x + (size.x - ts.x) / 2), CentredTextY(font, a.y + size.y / 2)),
                Col(kWhite, on ? 1.0f : 0.75f), label);
    return clicked;
}

void SectionLabel(ImDrawList* dl, ImVec2 pos, const char* text, float A) {
    ImFont* font = ScreenFonts().label;
    dl->AddText(font, font->FontSize, ImVec2(std::round(pos.x), std::round(pos.y)), Col(kWhite, 0.58f * A), text);
}

// A full-width button in the details column.
bool ColorButton(const char* label, Rgb base, Rgb text, float width, float S) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 7 * S));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(base.r, base.g, base.b, 0.95f));
    Rgb hover = Mix(base, kWhite, 0.12f);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(hover.r, hover.g, hover.b, 1));
    Rgb active = Mix(base, kWhite, 0.2f);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(active.r, active.g, active.b, 1));
    ImGui::PushID(label);  // the label is drawn by us: ImGui centres the line box, not the capitals
    bool clicked = ImGui::Button("##action", ImVec2(width, 0));
    ImGui::PopID();
    ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImFont* font = ImGui::GetFont();
    const char* end = ImGui::FindRenderedTextEnd(label);
    float size = ImGui::GetFontSize(), tw = font->CalcTextSizeA(size, FLT_MAX, 0, label, end).x;
    ImGui::GetWindowDrawList()->AddText(font, size, ImVec2(std::round((a.x + b.x - tw) / 2), CentredTextY(font, size, (a.y + b.y) / 2)),
                                        ImGui::GetColorU32(ImVec4(text.r, text.g, text.b, 1)), label, end);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    return clicked;
}
bool ActionButton(const char* label, bool primary, float width, float S) {
    return ColorButton(label, primary ? Mix(kPanel, kXp, 0.45f) : Mix(kPanel, kWhite, 0.08f), kWhite, width, S);
}

float TextWidth(ImFont* font, const char* text);
std::string Shorten(ImFont* font, std::string text, float maxW);

// What using it does: the stat or buff on the left, the amount on the right (green for good,
// red for bad), a buff's description wrapped under it. Returns the y below them.
float EffectRows(ImDrawList* dl, const std::vector<state::ItemEffect>& list, float x, float y, float w, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    for (const state::ItemEffect& e : list) {
        const Rgb c = e.good > 0 ? kGood : e.good < 0 ? kDanger : kWhite;
        const float aw = e.amount.empty() ? 0 : TextWidth(f.text, e.amount.c_str());
        dl->AddText(f.text, f.text->FontSize, ImVec2(x + w - aw, y), Col(c, (e.good ? 1.0f : 0.8f) * A), e.amount.c_str());
        const std::string what = Shorten(f.text, e.what, w - aw - 12 * S);
        dl->AddText(f.text, f.text->FontSize, ImVec2(x, y), Col(kWhite, 0.9f * A), what.c_str());
        y += f.text->FontSize + 3 * S;
        if (!e.about.empty()) {
            const ImVec2 size = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, w, e.about.c_str());
            dl->AddText(f.label, f.label->FontSize, ImVec2(x, y), Col(kWhite, 0.62f * A), e.about.c_str(), nullptr, w);
            y += size.y + 4 * S;
        }
        y += 3 * S;
    }
    return y;
}

// Needed resources as rows: icon, name, and what you have against what it takes (red when
// short). Returns the y below them.
float IngredientRows(ImDrawList* dl, const std::vector<state::Ingredient>& list, float x, float y, float w, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    for (const state::Ingredient& ing : list) {
        bool enough = ing.have >= ing.need;
        ImVec2 ia(x, y), ib(x + 28 * S, y + 28 * S);
        dl->AddRectFilled(ia, ib, Col(kPanel, 0.8f * A), 6 * S);
        GameIcon(dl, ing.icon, ing.name, ImVec2(ia.x + 3 * S, ia.y + 3 * S), ImVec2(ib.x - 3 * S, ib.y - 3 * S), Col(kWhite, A), A);
        char cnt[32];
        snprintf(cnt, sizeof(cnt), "%d / %d", ing.have, ing.need);
        float cw = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, cnt).x;
        float ty = CentredTextY(f.text, y + 14 * S);
        dl->AddText(f.text, f.text->FontSize, ImVec2(x + w - cw, ty), Col(enough ? kWhite : kDanger, (enough ? 0.85f : 1.0f) * A), cnt);
        std::string name = ing.name;
        float maxW = w - 40 * S - cw - 10 * S;
        while (name.size() > 3 && f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, name.c_str()).x > maxW)
            name = name.substr(0, name.size() - 4) + "...";
        dl->AddText(f.text, f.text->FontSize, ImVec2(x + 40 * S, ty), Col(kWhite, 0.9f * A), name.c_str());
        y += 34 * S;
    }
    return y;
}

// The details column: the item large, what it is, its numbers, and what you can do with it.
void Details(const InventoryItem* it, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.22f * A), 12 * S);
    const float pad = 16 * S, w = b.x - a.x - 2 * pad;
    if (!it) {
        const char* msg = "Point at an item to see it here";
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
        dl->AddText(f.label, f.label->FontSize, ImVec2(std::round((a.x + b.x - ts.x) / 2), a.y + 40 * S),
                    Col(kWhite, 0.4f * A), msg);
        return;
    }
    ImGui::PushID("details");
    float x = a.x + pad, y = a.y + pad;
    const float icon = 88 * S;
    ItemSlot(dl, ImVec2(x, y), ImVec2(x + icon, y + icon), *it, false, false, A, S);
    float tx = x + icon + 14 * S;
    ImGui::PushTextWrapPos(b.x - pad - ImGui::GetWindowPos().x);  // window-local
    ImGui::SetCursorScreenPos(ImVec2(tx, y + 4 * S));
    Rgb nameColor = it->qualityColor ? Mix(FromArgb(it->qualityColor), kWhite, 0.25f) : kWhite;
    ImGui::PushFont(f.heading);
    ImGui::TextColored(ImVec4(nameColor.r, nameColor.g, nameColor.b, 1), "%s", it->name.c_str());
    ImGui::PopFont();
    if (!it->category.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(tx, ImGui::GetCursorScreenPos().y + 2 * S));
        ImGui::TextDisabled("%s", it->category.c_str());
    }
    y += icon + 16 * S;

    // Numbers.
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    char wt[32];
    FormatWeight(wt, sizeof(wt), it->weight);
    if (it->maxQuantity > 1) ImGui::Text("Stack %d / %d", it->quantity, it->maxQuantity);
    ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y));
    ImGui::Text("Weight %s", wt);
    if (it->durability >= 0) {
        Rgb c = DurabilityColor(it->durability);
        ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y));
        ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1), it->durability == 0 ? "Broken" : "Durability %.0f%%",
                           it->durability * 100);
    }
    if (it->spoilLeft >= 0) {
        char t[16];
        FormatRemaining(t, sizeof(t), it->spoilLeft);
        Rgb c = Spoil(it->spoilTime > 0 ? it->spoilLeft / it->spoilTime : 1);
        ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y));
        ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1), it->quantity > 1 ? "Next spoils in %s" : "Spoils in %s", t);
    }
    if (!it->effects.empty()) {
        float ey = ImGui::GetCursorScreenPos().y + 8 * S;
        SectionLabel(dl, ImVec2(x, ey), "When used", A);
        ey = EffectRows(dl, it->effects, x, ey + f.label->FontSize + 6 * S, w, A, S);
        ImGui::SetCursorScreenPos(ImVec2(x, ey - 4 * S));
    }
    if (!it->worn.empty()) {
        float ey = ImGui::GetCursorScreenPos().y + 8 * S;
        SectionLabel(dl, ImVec2(x, ey), "When worn", A);
        ey = EffectRows(dl, it->worn, x, ey + f.label->FontSize + 6 * S, w, A, S);
        ImGui::SetCursorScreenPos(ImVec2(x, ey - 4 * S));
    }
    if (!it->repairNeeds.empty() && (it->repair == state::Repair::Ready || it->repair == state::Repair::Missing)) {
        float ry = ImGui::GetCursorScreenPos().y + 8 * S;
        SectionLabel(dl, ImVec2(x, ry), "Repair needs", A);
        ry = IngredientRows(dl, it->repairNeeds, x, ry + f.label->FontSize + 6 * S, w, A, S);
        ImGui::SetCursorScreenPos(ImVec2(x, ry - 8 * S));
    }
    if (!it->description.empty()) {
        ImGui::PushFont(f.label);
        ImGui::SetCursorScreenPos(ImVec2(x, ImGui::GetCursorScreenPos().y + 10 * S));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.68f));
        ImGui::TextUnformatted(it->description.c_str());  // wraps at the pushed position
        ImGui::PopStyleColor();
        ImGui::PopFont();
    }
    ImGui::PopTextWrapPos();

    // Actions, from the bottom of the column up.
    std::vector<std::pair<const char*, int>> actions;  // label, kind
    if (const char* main = DefaultActionName(*it)) actions.push_back({main, 0});
    if (it->quantity > 1) {
        actions.push_back({"Split in half", 1});
        actions.push_back({"Split one off", 2});
    }
    if (!it->equipped && it->canSlot) actions.push_back({it->hotbarSlot >= 0 ? "Take off hotbar" : "Put on hotbar...", 3});
    if (const char* repair = RepairLabel(*it)) actions.push_back({repair, 5});
    actions.push_back({"Drop", 4});
    float bh = ImGui::GetFontSize() + 14 * S, by = b.y - pad - actions.size() * (bh + 6 * S) + 6 * S;
    for (size_t i = 0; i < actions.size(); ++i) {
        ImGui::SetCursorScreenPos(ImVec2(x, by + i * (bh + 6 * S)));
        auto [label, kind] = actions[i];
        ImGui::BeginDisabled(kind == 5 && it->repair != state::Repair::Ready);
        bool clicked = ActionButton(label, kind == 0, w, S);
        ImGui::EndDisabled();
        if (!clicked) continue;
        switch (kind) {
        case 0: DefaultAction(*it); break;
        case 1: Do(inventory::Op::SplitHalf, *it); break;
        case 2: Do(inventory::Op::SplitOne, *it); break;
        case 3:
            if (it->hotbarSlot >= 0) Do(inventory::Op::ClearHotbar, *it);
            else ImGui::OpenPopup("hotbar");
            break;
        case 5: Do(inventory::Op::Repair, *it); break;
        default: Do(inventory::Op::Drop, *it); break;
        }
    }
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    if (ImGui::BeginPopup("hotbar")) {
        HotbarMenuItems(*it);
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor();
    ImGui::PopID();
}

void TextAt(ImDrawList* dl, ImFont* font, float x, float y, ImU32 color, const std::string& text);
std::string Fit(ImFont* font, std::string text, float maxW);

// --- Character page ----------------------------------------------------------------------

struct StatInfo {
    int index;        // EPrimalCharacterStatusValue
    const char* glyph;
    Rgb color;
    enum Kind { Pool, Percent, Plain } kind;  // current / max, a multiplier, a plain number
};
// The stats a player levels, in the order the game lists them.
constexpr StatInfo kLevelStats[] = {
    {0, icons::kHeart, kHealth, StatInfo::Pool},        {1, icons::kZap, kStamina, StatInfo::Pool},
    {3, icons::kWind, kOxygen, StatInfo::Pool},         {4, icons::kDrumstick, kFood, StatInfo::Pool},
    {5, icons::kDroplet, kWater, StatInfo::Pool},       {7, icons::kWeight, kWeight, StatInfo::Pool},
    {8, icons::kSwords, kCombat, StatInfo::Percent},    {9, icons::kFootprints, kXp, StatInfo::Percent},
    {10, icons::kShield, kCold, StatInfo::Plain},       {11, icons::kHammer, kGold, StatInfo::Percent},
    {2, icons::kMoon, kTorpor, StatInfo::Pool},
};

void FormatGain(char* out, size_t n, const StatInfo& st, float gain) {
    if (st.kind == StatInfo::Percent) snprintf(out, n, "+%.1f%%", gain * 100);
    else if (gain < 10) snprintf(out, n, "+%.1f", gain);
    else snprintf(out, n, "+%.0f", gain);
}

// A round "+" button; returns true when clicked.
bool PlusButton(const char* id, ImVec2 c, float r, bool enabled, float A, float S) {
    ImGui::SetCursorScreenPos(ImVec2(c.x - r, c.y - r));
    ImGui::BeginDisabled(!enabled);
    bool clicked = ImGui::InvisibleButton(id, ImVec2(2 * r, 2 * r));
    bool hovered = ImGui::IsItemHovered();
    bool held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (enabled) {
        Rgb fill = Mix(kPanel, kGold, held ? 0.75f : hovered ? 0.6f : 0.45f);
        dl->AddCircleFilled(c, r, Col(fill, A), 32);
        dl->AddCircle(c, r, Col(kGold, (0.6f + 0.4f * Pulse(3)) * A), 32, 1.5f * S);
        Icon(dl, icons::kPlus, c, r * 1.1f, Col(kWhite, A));
    } else {
        dl->AddCircle(c, r, Col(kWhite, 0.12f * A), 32, 1.0f * S);
        Icon(dl, icons::kPlus, c, r * 1.1f, Col(kWhite, 0.2f * A));
    }
    return clicked && enabled;
}

void DrawCharacter(const state::Snapshot& s, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Player& p = s.player;
    const state::Inventory& inv = s.inventory;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float dt = ImGui::GetIO().DeltaTime;
    for (float& v : g.levelFlash) v = std::max(0.0f, v - dt * 1.5f);

    // --- Left column: level, experience, points to spend, condition ------------------------
    const float leftW = 330 * S;
    float x = a.x, y = a.y;
    {
        // Level in a ring of its progress.
        const float r = 46 * S;
        ImVec2 c(x + r + 4 * S, y + r + 4 * S);
        dl->AddCircleFilled(c, r, Col({0, 0, 0}, 0.3f * A), 48);
        dl->AddCircle(c, r - 3 * S, Col(kWhite, 0.08f * A), 48, 5 * S);
        float frac = std::clamp(p.xpFrac, 0.0f, 1.0f);
        if (frac > 0.002f) {
            dl->PathArcTo(c, r - 3 * S, -kPi / 2, -kPi / 2 + frac * 2 * kPi, 48);
            dl->PathStroke(Col(kXp, A), ImDrawFlags_None, 5 * S);
        }
        char lvl[16];
        snprintf(lvl, sizeof(lvl), "%d", p.level);
        ImVec2 ts = f.title->CalcTextSizeA(f.title->FontSize, FLT_MAX, 0, lvl);
        dl->AddText(f.title, f.title->FontSize, ImVec2(std::round(c.x - ts.x / 2), CentredTextY(f.title, c.y)), Col(kWhite, A), lvl);

        float tx = c.x + r + 18 * S;
        dl->AddText(f.heading, f.heading->FontSize, ImVec2(tx, c.y - f.heading->FontSize - 2 * S), Col(kWhite, A), "Level");
        char xp[64];
        if (inv.xpNext > 0) snprintf(xp, sizeof(xp), "%.0f / %.0f XP", inv.xp, inv.xpNext);
        else snprintf(xp, sizeof(xp), "%.0f XP", inv.xp);
        dl->AddText(f.label, f.label->FontSize, ImVec2(tx, c.y + 4 * S), Col(kWhite, 0.55f * A), xp);
        y += 2 * r + 22 * S;

        if (p.levelUpsAvailable > 0) {
            char pts[48];
            snprintf(pts, sizeof(pts), p.levelUpsAvailable == 1 ? "1 point to spend" : "%d points to spend",
                     p.levelUpsAvailable);
            ImVec2 pts_s = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, pts);
            ImVec2 pa(x, y), pb(x + pts_s.x + 52 * S, y + 34 * S);
            dl->AddRectFilled(pa, pb, Col(Mix(kPanel, kGold, 0.25f), 0.95f * A), 17 * S);
            dl->AddRect(pa, pb, Col(kGold, (0.55f + 0.45f * Pulse(3)) * A), 17 * S, 0, 1.5f * S);
            Icon(dl, icons::kStar, ImVec2(pa.x + 20 * S, (pa.y + pb.y) / 2), 16 * S, Col(kGold, A));
            dl->AddText(f.text, f.text->FontSize, ImVec2(pa.x + 36 * S, CentredTextY(f.text, (pa.y + pb.y) / 2)),
                        Col(kWhite, A), pts);
            y += 34 * S + 26 * S;
        } else {
            dl->AddText(f.label, f.label->FontSize, ImVec2(x, y), Col(kWhite, 0.58f * A), "No points to spend");
            y += f.label->FontSize + 26 * S;
        }

        // Condition: the meters that say how you're doing. The HUD shows most only when they matter.
        constexpr const char* glyphs[4] = {icons::kCarrot, icons::kBeef, icons::kCherry, icons::kFish};
        const float iconW = f.label->FontSize * 1.4f;
        float nameW = 0;
        for (const char* n : kVitaminFood) nameW = std::max(nameW, f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, n).x);
        auto meter = [&](int stat, const char* glyph, const char* name, Rgb color, const char* note) {
            const float frac = p.max[stat] > 0 ? std::clamp(p.current[stat] / p.max[stat], 0.0f, 1.0f) : 0.0f;
            Icon(dl, glyph, ImVec2(x + f.label->FontSize * 0.55f, y + f.label->FontSize / 2), f.label->FontSize * 0.95f, Col(color, A));
            dl->AddText(f.label, f.label->FontSize, ImVec2(x + iconW, y), Col(kWhite, 0.75f * A), name);
            const float labelW = iconW + nameW + 14 * S;
            float bx = x + labelW, bw = leftW - labelW - 70 * S, bh = 6 * S, by = y + f.label->FontSize / 2 - bh / 2;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), Col({0, 0, 0}, 0.5f * A), bh / 2);
            if (frac > 0.003f)
                dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::max(bh, bw * frac), by + bh), Col(color, A), bh / 2);
            char pct[16];
            snprintf(pct, sizeof(pct), "%.0f%%", frac * 100);
            dl->AddText(f.label, f.label->FontSize, ImVec2(bx + bw + 10 * S, y), Col(note ? kWarn : kWhite, (note ? 1.0f : 0.6f) * A),
                        note ? note : pct);
            y += f.label->FontSize + 10 * S;
        };
        SectionLabel(dl, ImVec2(x, y), "Condition", A);
        y += f.label->FontSize + 10 * S;
        meter(4, icons::kDrumstick, "Food", kFood, p.In(state::StatusState::Starvation) ? "starving" : p.In(state::StatusState::Overeat) ? "too full" : nullptr);
        meter(5, icons::kDroplet, "Water", kWater, p.In(state::StatusState::Dehydration) ? "parched" : p.In(state::StatusState::Overdrink) ? "too full" : nullptr);
        meter(2, icons::kMoon, "Torpor", kTorpor, nullptr);  // passing out when full
        if (!inv.stats[3].shown || !inv.stats[3].levelable) meter(3, icons::kWind, "Oxygen", kOxygen, nullptr);  // else it's among the stats
        y += 12 * S;
        SectionLabel(dl, ImVec2(x, y), "Vitamins", A);
        y += f.label->FontSize + 10 * S;
        for (int v = 0; v < 4; ++v) {  // in their own colours; "low" / "high" beside them says the rest
            const bool low = p.In(state::VitaminState(v, 0)) || p.In(state::VitaminState(v, 1));
            const bool high = p.In(state::VitaminState(v, 2)) || p.In(state::VitaminState(v, 3));
            meter(12 + v, glyphs[v], kVitaminFood[v], kVitamin[v], low ? "low" : high ? "high" : nullptr);
        }
        y += 6 * S;
        char temp[32];
        snprintf(temp, sizeof(temp), "%.0f\xC2\xB0", p.current[6]);  // degrees, as the game shows it
        bool cold = p.In(state::StatusState::Cold) || p.In(state::StatusState::Hypothermia);
        bool hot = p.In(state::StatusState::Hot) || p.In(state::StatusState::Hyperthermia);
        Rgb tc = cold ? kCold : hot ? kHot : kWhite;
        Icon(dl, cold ? icons::kThermoCold : hot ? icons::kThermoHot : icons::kThermometer,
             ImVec2(x + 8 * S, y + f.label->FontSize / 2), 16 * S, Col(tc, 0.9f * A));
        dl->AddText(f.label, f.label->FontSize, ImVec2(x + 24 * S, y), Col(kWhite, 0.75f * A), "Temperature");
        float lw = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, "Temperature").x;
        std::string around = temp;
        if (p.wetness > 0.01f) around += std::format(" \xC2\xB7 {:.0f}% wet", p.wetness * 100);
        if (p.indoors) around += " \xC2\xB7 sheltered";
        dl->AddText(f.label, f.label->FontSize, ImVec2(x + 24 * S + lw + 12 * S, y), Col(tc, A), around.c_str());
        y += f.label->FontSize + 22 * S;

        // What everything worn adds up to: armour, protection from cold and heat, bonuses.
        std::vector<std::pair<state::ItemEffect, float>> sums;
        for (const InventoryItem& it : inv.equipped)
            for (const state::ItemEffect& e : it.worn) {
                auto at = std::find_if(sums.begin(), sums.end(), [&](const auto& q) { return q.first.what == e.what; });
                if (at == sums.end()) at = sums.insert(sums.end(), {e, 0.0f});
                at->second += float(std::atof(e.amount.c_str()));
            }
        const float rowW = f.text->FontSize + 6 * S;
        std::vector<state::ItemEffect> rows;
        for (auto& [e, sum] : sums) {
            if (std::fabs(sum) < 0.05f) continue;
            const bool percent = e.amount.ends_with('%'), whole = std::fabs(sum - std::round(sum)) < 0.05f;
            e.amount = std::format("{}{:.{}f}{}", sum < 0 ? "" : "+", sum, whole ? 0 : 1, percent ? "%" : "");
            if (e.good) e.good = sum > 0 ? 1 : -1;
            rows.push_back(e);
        }
        const int room = int((b.y - y - f.label->FontSize - 10 * S) / rowW);
        if (!rows.empty() && room > 0) {
            if (int(rows.size()) > room) rows.resize(size_t(room));
            SectionLabel(dl, ImVec2(x, y), "From what you wear", A);
            EffectRows(dl, rows, x, y + f.label->FontSize + 10 * S, leftW - 20 * S, A, S);
        }
    }

    // --- Right: the stats, one row each, with what the next point adds -----------------------
    {
        const float sx = a.x + leftW + 40 * S, sw = b.x - sx;
        dl->AddLine(ImVec2(sx - 20 * S, a.y), ImVec2(sx - 20 * S, b.y), Col(kWhite, 0.07f * A), 1.0f * S);
        float ry = a.y;
        SectionLabel(dl, ImVec2(sx, ry), "Stats", A);
        SectionLabel(dl, ImVec2(b.x - 230 * S, ry), "Points", A);
        SectionLabel(dl, ImVec2(b.x - 150 * S, ry), "Next point", A);
        ry += f.label->FontSize + 10 * S;
        const float rowH = 60 * S;
        bool canSpend = p.levelUpsAvailable > 0;
        int row = 0;
        for (const StatInfo& st : kLevelStats) {
            const state::StatLevel& lv = inv.stats[st.index];
            if (!lv.shown || !lv.levelable) continue;  // the game doesn't let players level it
            ImVec2 ra(sx, ry + row * rowH), rb(b.x, ra.y + rowH - 6 * S);
            ++row;
            float flash = g.levelFlash[st.index];
            dl->AddRectFilled(ra, rb, Col(Mix({0, 0, 0}, st.color, 0.25f * flash), (0.22f + 0.3f * flash) * A), 10 * S);
            float cy = (ra.y + rb.y) / 2;

            // Icon, name, value.
            Icon(dl, st.glyph, ImVec2(ra.x + 22 * S, cy), 20 * S, Col(st.color, A));
            float nx = ra.x + 46 * S;
            dl->AddText(f.text, f.text->FontSize, ImVec2(nx, cy - f.text->FontSize + 1 * S), Col(kWhite, A),
                        state::kStatusNames[st.index]);
            float cur = p.current[st.index], max = p.max[st.index];
            char val[48];
            if (st.kind == StatInfo::Pool) snprintf(val, sizeof(val), "%.0f / %.0f", cur, max);
            else if (st.kind == StatInfo::Percent) snprintf(val, sizeof(val), "%.0f%%", (1 + max) * 100);
            else snprintf(val, sizeof(val), "%.0f", max);
            dl->AddText(f.label, f.label->FontSize, ImVec2(nx, cy + 3 * S), Col(kWhite, 0.6f * A), val);
            if (st.kind == StatInfo::Pool && max > 0) {  // a slim bar of how full it is
                float bx = nx + 110 * S, bw = std::max(40 * S, (b.x - 250 * S) - bx - 20 * S), bh = 4 * S;
                float by = cy + 3 * S + f.label->FontSize / 2 - bh / 2;
                float frac = std::clamp(cur / max, 0.0f, 1.0f);
                dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), Col({0, 0, 0}, 0.5f * A), bh / 2);
                if (frac > 0.003f)
                    dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::max(bh, bw * frac), by + bh), Col(st.color, 0.85f * A), bh / 2);
                if (st.index <= 1 && p.usable[st.index] < 0.999f)  // what a condition locks away (survival)
                    dl->AddRectFilled(ImVec2(bx + bw * p.usable[st.index], by), ImVec2(bx + bw, by + bh), Col({0.42f, 0.44f, 0.48f}, 0.6f * A), bh / 2);
            }

            // Points spent, the next point's gain, and the button.
            char pts[16], gain[24];
            snprintf(pts, sizeof(pts), "%d", lv.points);
            dl->AddText(f.text, f.text->FontSize, ImVec2(b.x - 230 * S, CentredTextY(f.text, cy)), Col(kWhite, 0.8f * A), pts);
            // CanLevelUp is also false while there are no points to spend (it checks for the
            // experience), so a stat only counts as maxed when there are points and it's refused.
            bool maxed = canSpend && !lv.canLevel;
            if (!maxed) {
                FormatGain(gain, sizeof(gain), st, lv.gain);
                dl->AddText(f.text, f.text->FontSize, ImVec2(b.x - 150 * S, CentredTextY(f.text, cy)),
                            Col(canSpend ? kGold : kWhite, (canSpend ? 1.0f : 0.45f) * A), gain);
            } else {
                dl->AddText(f.label, f.label->FontSize, ImVec2(b.x - 150 * S, CentredTextY(f.label, cy)),
                            Col(kWhite, 0.35f * A), "maxed");
            }
            ImGui::PushID(st.index);
            if (PlusButton("plus", ImVec2(rb.x - 26 * S, cy), 15 * S, canSpend && lv.canLevel, A, S)) {
                inventory::Request({inventory::Op::LevelUp, {}, st.index});
                g.levelFlash[st.index] = 1;
            }
            ImGui::PopID();
        }
        // Effects: what conditions do to you (in amber), then every buff and debuff the game has
        // on you with what it does, in two columns under the stats.
        float ey = ry + row * rowH + 18 * S;
        SectionLabel(dl, ImVec2(sx, ey), "Effects", A);
        ey += f.label->FontSize + 10 * S;
        struct Entry {
            const char* glyph = nullptr;        // ours, or
            const state::Buff* buff = nullptr;  // the game's icon
            std::string name, left, about, numbers;
        };
        std::vector<Entry> entries;
        constexpr const char* kEffectGlyphs[] = {icons::kDrumstick, icons::kCarrot, icons::kThermoHot, icons::kThermoCold, icons::kDroplet};
        for (const state::Player::Effect& e : p.effects) entries.push_back({kEffectGlyphs[std::clamp(e.kind, 0, 4)], nullptr, e.name, "", e.what, ""});
        for (const state::Buff& buff : p.buffs) {
            if (buff.condition) continue;  // among the effects
            char left[48] = "";
            if (buff.remaining >= 0) {
                const int secs = int(buff.remaining + 0.5f);
                if (secs >= 3600) snprintf(left, sizeof left, "%d h %d min", secs / 3600, secs / 60 % 60);
                else if (secs >= 60) snprintf(left, sizeof left, "%d min %d s", secs / 60, secs % 60);
                else snprintf(left, sizeof left, "%d s", secs);
            }
            entries.push_back({nullptr, &buff, buff.stacks > 1 ? buff.name + " \xC3\x97" + std::to_string(buff.stacks) : buff.name, left, buff.about, buff.numbers});
        }
        const float colGapE = 30 * S, colW = std::floor((sw - colGapE) / 2);
        const float iconSz = f.text->FontSize * 1.3f, textW = colW - iconSz - 12 * S;
        auto height = [&](const std::string& s) { return s.empty() ? 0.0f : f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, textW, s.c_str()).y + 3 * S; };
        float cx = sx, cyE = ey;
        bool second = false;
        size_t shown = 0;
        for (const Entry& e : entries) {
            const float h = f.text->FontSize + 4 * S + height(e.about) + height(e.numbers) + 10 * S;
            // Room for this one, and in the last column for "and 3 more" if it isn't the last.
            auto fits = [&] { return cyE + h <= b.y + 10 * S - (second && shown + 1 < entries.size() ? f.label->FontSize + 10 * S : 0); };
            if (!fits() && !second) second = true, cx = sx + colW + colGapE, cyE = ey;
            if (!fits()) break;
            const float tx = cx + iconSz + 12 * S, mid = cyE + f.text->FontSize / 2 + 2 * S;
            if (e.glyph) Icon(dl, e.glyph, ImVec2(cx + iconSz / 2, mid), iconSz * 0.85f, Col(kWarn, A));
            else GameIcon(dl, e.buff->icon, e.buff->name, ImVec2(cx, mid - iconSz / 2), ImVec2(cx + iconSz, mid + iconSz / 2), Col(kWhite, A), A);
            const float leftTextW = e.left.empty() ? 0 : TextWidth(f.label, e.left.c_str());
            TextAt(dl, f.text, tx, cyE, e.glyph ? Col(kWarn, A) : Col(kWhite, 0.92f * A), Fit(f.text, e.name, textW - leftTextW - (leftTextW > 0 ? 12 * S : 0)));
            if (leftTextW > 0) TextAt(dl, f.label, tx + textW - leftTextW, mid - f.label->FontSize / 2, Col(kWhite, 0.5f * A), e.left);
            float ty = cyE + f.text->FontSize + 4 * S;
            if (!e.about.empty()) dl->AddText(f.label, f.label->FontSize, ImVec2(tx, ty), Col(kWhite, 0.62f * A), e.about.c_str(), nullptr, textW);
            ty += height(e.about);
            if (!e.numbers.empty()) dl->AddText(f.label, f.label->FontSize, ImVec2(tx, ty), Col(kXp, 0.9f * A), e.numbers.c_str(), nullptr, textW);
            cyE += h;
            ++shown;
        }
        if (entries.empty()) TextAt(dl, f.label, sx, ey, Col(kWhite, 0.5f * A), "None");
        else if (shown < entries.size()) TextAt(dl, f.label, cx, cyE, Col(kWhite, 0.5f * A), "and " + std::to_string(entries.size() - shown) + " more");
    }
}

// --- Crafting page -------------------------------------------------------------------------

using state::Recipe;

enum class RFilter { All, CanMake, Weapons, Armor, Consumables, Structures, Other, Count };
constexpr const char* kRFilterNames[] = {"All", "Can make", "Weapons", "Armour", "Use", "Structures", "Other"};

bool Matches(const Recipe& r, RFilter f) {
    switch (f) {
    case RFilter::All: return true;
    case RFilter::CanMake: return r.canMake > 0 && !r.needsStation;
    case RFilter::Weapons: return r.type == ItemType::Weapon || r.type == ItemType::Ammo || r.type == ItemType::Attachment;
    case RFilter::Armor: return r.type == ItemType::Equipment;
    case RFilter::Consumables: return r.type == ItemType::Consumable;
    case RFilter::Structures: return r.type == ItemType::Structure;
    default:
        return r.type == ItemType::Resource || r.type == ItemType::Skin || r.type == ItemType::Artifact;
    }
}

enum class RSort { CanMake, Name, Type, Count };
constexpr const char* kRSortNames[] = {"Can make", "Name", "Type"};

const Recipe* FindRecipe(const state::Inventory& inv, state::ItemId id) {
    for (const Recipe& r : inv.recipes)
        if (r.id == id) return &r;
    return nullptr;
}

void Craft(const Recipe& r, int count) {
    if (count > 0) inventory::Request({inventory::Op::Craft, r.id, count});
}

// One recipe cell: icon (dimmed when the resources aren't there), how many you can make,
// a station mark for recipes that can't be made here, and how many are queued.
void RecipeSlot(ImDrawList* dl, ImVec2 a, ImVec2 b, const Recipe& r, bool hovered, bool selected, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    float rad = 8 * S;
    bool can = r.canMake > 0 && !r.needsStation;
    dl->AddRectFilled(a, b, Col(Mix(kPanel, can ? kXp : kWhite, can ? 0.1f : 0.03f), (hovered ? 0.95f : 0.8f) * A), rad);
    if (hovered) dl->AddRectFilled(a, b, Col(kWhite, 0.06f * A), rad);
    dl->AddRect(a, b, Col(can ? kXp : kWhite, (can ? (hovered ? 0.6f : 0.35f) : (hovered ? 0.2f : 0.07f)) * A), rad, 0, 1.0f * S);
    if (selected) dl->AddRect(a, b, Col(kWhite, 0.85f * A), rad, 0, 2.0f * S);
    float pad = (b.x - a.x) * 0.14f;
    GameIcon(dl, r.icon, r.name, ImVec2(a.x + pad, a.y + pad * 0.8f), ImVec2(b.x - pad, b.y - pad * 1.2f),
             Col(kWhite, (can ? 1.0f : 0.35f) * A), A);
    if (r.needsStation)
        Icon(dl, icons::kAnvil, ImVec2(b.x - 11 * S, a.y + 11 * S), 13 * S, Col(kWhite, 0.55f * A));
    else if (r.canMake > 0) {
        char q[16];
        snprintf(q, sizeof(q), r.canMake >= 100 ? "99+" : "%d", r.canMake);
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, q);
        ShadowText(dl, f.label, ImVec2(b.x - 5 * S - ts.x, b.y - 4 * S - ts.y), Col(kGood, A), A, q);
    }
    if (r.queued > 0) {
        char q[16];
        snprintf(q, sizeof(q), "%d", r.queued);
        Badge(dl, a, q, kGold, 0.9f * A, A, S);
    }
}

void FormatDuration(char* out, size_t n, float seconds) {
    if (seconds < 60) snprintf(out, n, "%.0fs", std::max(seconds, 0.0f));
    else snprintf(out, n, "%dm %02ds", int(seconds) / 60, int(seconds) % 60);
}

// The recipe column: what it makes, what it needs against what you have, and craft buttons.
void RecipeDetails(const Recipe* r, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.22f * A), 12 * S);
    const float pad = 16 * S, w = b.x - a.x - 2 * pad;
    if (!r) {
        const char* msg = "Point at a recipe to see it here";
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
        dl->AddText(f.label, f.label->FontSize, ImVec2(std::round((a.x + b.x - ts.x) / 2), a.y + 40 * S), Col(kWhite, 0.58f * A), msg);
        return;
    }
    ImGui::PushID("recipe");
    float x = a.x + pad, y = a.y + pad;
    const float icon = 88 * S;
    RecipeSlot(dl, ImVec2(x, y), ImVec2(x + icon, y + icon), *r, false, false, A, S);
    float tx = x + icon + 14 * S;
    ImGui::PushTextWrapPos(b.x - pad - ImGui::GetWindowPos().x);
    ImGui::SetCursorScreenPos(ImVec2(tx, y + 4 * S));
    ImGui::PushFont(f.heading);
    ImGui::TextUnformatted(r->name.c_str());
    ImGui::PopFont();
    if (!r->category.empty()) {
        ImGui::SetCursorScreenPos(ImVec2(tx, ImGui::GetCursorScreenPos().y + 2 * S));
        ImGui::TextDisabled("%s", r->category.c_str());
    }
    ImGui::PopTextWrapPos();
    if (r->craftTime > 0) {
        char t[24];
        FormatDuration(t, sizeof(t), r->craftTime);
        float cy = ImGui::GetCursorScreenPos().y + 4 * S;
        Icon(dl, icons::kClock, ImVec2(tx + 7 * S, cy + f.label->FontSize / 2), 13 * S, Col(kWhite, 0.55f * A));
        dl->AddText(f.label, f.label->FontSize, ImVec2(tx + 20 * S, cy), Col(kWhite, 0.6f * A), t);
    }
    y += icon + 18 * S;

    // Ingredients.
    SectionLabel(dl, ImVec2(x, y), "Needs", A);
    y += f.label->FontSize + 8 * S;
    y = IngredientRows(dl, r->ingredients, x, y, w, A, S);
    if (r->ingredients.empty()) {
        dl->AddText(f.label, f.label->FontSize, ImVec2(x, y), Col(kWhite, 0.58f * A), "Nothing");
        y += 34 * S;
    }

    if (!r->worn.empty()) {
        y += 6 * S;
        SectionLabel(dl, ImVec2(x, y), "When worn", A);
        y = EffectRows(dl, r->worn, x, y + f.label->FontSize + 6 * S, w, A, S);
    }

    if (!r->description.empty()) {
        ImGui::PushTextWrapPos(b.x - pad - ImGui::GetWindowPos().x);
        ImGui::PushFont(f.label);
        ImGui::SetCursorScreenPos(ImVec2(x, y + 8 * S));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 0.6f));
        ImGui::TextUnformatted(r->description.c_str());
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::PopTextWrapPos();
    }

    // Craft buttons, from the bottom up.
    float bh = ImGui::GetFontSize() + 14 * S;
    if (r->needsStation) {
        const char* msg = "Made at a crafting station";
        ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
        float my = b.y - pad - ts.y;
        Icon(dl, icons::kAnvil, ImVec2(x + 8 * S, my + ts.y / 2), 15 * S, Col(kWhite, 0.6f * A));
        dl->AddText(f.label, f.label->FontSize, ImVec2(x + 24 * S, my), Col(kWhite, 0.6f * A), msg);
    } else {
        bool can = r->canMake > 0;
        char all[32];
        snprintf(all, sizeof(all), "Craft all (%d)", std::min(r->canMake, 100));
        float by = b.y - pad - 2 * bh - 6 * S;
        ImGui::BeginDisabled(!can);
        ImGui::SetCursorScreenPos(ImVec2(x, by));
        if (ActionButton("Craft", true, w, S)) Craft(*r, 1);
        float half = (w - 6 * S) / 2;
        ImGui::SetCursorScreenPos(ImVec2(x, by + bh + 6 * S));
        ImGui::BeginDisabled(r->canMake < 5);
        if (ActionButton("Craft 5", false, half, S)) Craft(*r, 5);
        ImGui::EndDisabled();
        ImGui::SameLine(0, 6 * S);
        if (ActionButton(all, false, half, S)) Craft(*r, std::min(r->canMake, 100));
        ImGui::EndDisabled();
        if (!can) {
            const char* msg = "Not enough resources";
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
            dl->AddText(f.label, f.label->FontSize, ImVec2(x, by - ts.y - 8 * S), Col(kDanger, 0.9f * A), msg);
        }
    }
    ImGui::PopID();
}

void DrawCrafting(const state::Snapshot& s, ImVec2 a, ImVec2 b, float detailsW, float colGap, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Inventory& inv = s.inventory;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float gap = 6 * S, cell = 62 * S, qCell = 56 * S;
    const float qY = b.y - qCell, bodyBottom = qY - 22 * S - f.label->FontSize;
    const float gx0 = a.x, gx1 = b.x - detailsW - colGap;
    g.hoveredRecipe = {};

    // --- Filters, search, sort --------------------------------------------------------------
    float my = a.y;
    ImGui::PushFont(f.label);
    float cx = gx0;
    for (int i = 0; i < int(RFilter::Count); ++i) {
        float w = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, kRFilterNames[i]).x + std::round(f.label->FontSize * 1.5f);  // Chip's width
        if (cx > gx0 && cx + w > gx1) {
            cx = gx0;
            my += std::round(f.label->FontSize + 11 * S) + 6 * S;
        }
        ImGui::SetCursorScreenPos(ImVec2(cx, my));
        if (Chip(kRFilterNames[i], g.recipeFilter == RFilter(i), S)) g.recipeFilter = RFilter(i);
        cx += w + 6 * S;
    }
    my += std::round(f.label->FontSize + 11 * S) + 10 * S;
    ImGui::SetCursorScreenPos(ImVec2(gx0, my));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 5 * S));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0.65f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0.6f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(kXp.r, kXp.g, kXp.b, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(kXp.r, kXp.g, kXp.b, 0.45f));
    float sortW = 120 * S;
    ImGui::SetNextItemWidth(gx1 - gx0 - sortW - 8 * S);
    screen_kit::BeforeClear(g.recipeSearch);
    ImGui::InputTextWithHint("##rsearch", "Search recipes", g.recipeSearch, sizeof(g.recipeSearch));
    g_typing = ImGui::IsItemActive();
    const ImVec2 boxA = ImGui::GetItemRectMin(), boxB = ImGui::GetItemRectMax();
    ImGui::SameLine(0, 8 * S);
    ImGui::SetNextItemWidth(sortW);
    if (ImGui::BeginCombo("##rsort", kRSortNames[int(g.recipeSort)])) {
        for (int i = 0; i < int(RSort::Count); ++i)
            if (ImGui::Selectable(kRSortNames[i], g.recipeSort == RSort(i))) g.recipeSort = RSort(i);
        ImGui::EndCombo();
    }
    screen_kit::ClearButton("##rsearchclear", g.recipeSearch, boxA, boxB, S, A);
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    my += ImGui::GetFrameHeight() + 12 * S;

    std::vector<const Recipe*> shown;
    std::string needle = Lower(g.recipeSearch);
    for (const Recipe& r : inv.recipes) {
        if (!Matches(r, g.recipeFilter)) continue;
        if (!needle.empty() && Lower(r.name).find(needle) == std::string::npos && Lower(r.category).find(needle) == std::string::npos)
            continue;
        shown.push_back(&r);
    }
    auto byName = [](const Recipe* x, const Recipe* y) { return Lower(x->name) < Lower(y->name); };
    switch (g.recipeSort) {
    case RSort::CanMake:  // makeable here first, then the ones for a station, each by name
        std::stable_sort(shown.begin(), shown.end(), [&](auto* x, auto* y) {
            auto rank = [](const Recipe* r) { return r->needsStation ? 2 : r->canMake > 0 ? 0 : 1; };
            return rank(x) != rank(y) ? rank(x) < rank(y) : byName(x, y);
        });
        break;
    case RSort::Name: std::stable_sort(shown.begin(), shown.end(), byName); break;
    case RSort::Type:
        std::stable_sort(shown.begin(), shown.end(), [&](auto* x, auto* y) { return x->type != y->type ? x->type < y->type : byName(x, y); });
        break;
    default: break;
    }

    // --- The recipe grid ----------------------------------------------------------------------
    {
        const float gridW = gx1 - gx0 - 10 * S;
        const int cols = std::max(3, int((gridW + gap) / (cell + gap)));
        const float c = std::floor((gridW - (cols - 1) * gap) / cols);
        ImGui::SetCursorScreenPos(ImVec2(gx0, my));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##recipes", ImVec2(gx1 - gx0, std::max(c, bodyBottom - my)), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        ImDrawList* gdl = ImGui::GetWindowDrawList();
        ImVec2 g0 = ImGui::GetCursorScreenPos();
        int rows = (int(shown.size()) + cols - 1) / cols;
        for (size_t i = 0; i < shown.size(); ++i) {
            const Recipe& r = *shown[i];
            int col = int(i) % cols, rowI = int(i) / cols;
            ImVec2 ca(g0.x + col * (c + gap), g0.y + rowI * (c + gap)), cb(ca.x + c, ca.y + c);
            ImGui::PushID(int(i));
            ImGui::SetCursorScreenPos(ca);
            ImGui::InvisibleButton("recipe", ImVec2(c, c), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
            bool hovered = ImGui::IsItemHovered();
            if (hovered) g.hoveredRecipe = r.id;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g.selectedRecipe = r.id;
            bool can = r.canMake > 0 && !r.needsStation;
            if (hovered && can && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) Craft(r, 1);
            ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMenuPadding.x * S, kMenuPadding.y * S));
            if (ImGui::BeginPopupContextItem("ctx")) {
                g.selectedRecipe = r.id;
                if (ImGui::MenuItem("Craft", nullptr, false, can)) Craft(r, 1);
                if (ImGui::MenuItem("Craft 5", nullptr, false, can && r.canMake >= 5)) Craft(r, 5);
                char all[32];
                snprintf(all, sizeof(all), "Craft all (%d)", std::min(r.canMake, 100));
                if (ImGui::MenuItem(all, nullptr, false, can)) Craft(r, std::min(r.canMake, 100));
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            RecipeSlot(gdl, ca, cb, r, hovered, g.selectedRecipe == r.id, A, S);
            ImGui::PopID();
        }
        if (shown.empty()) {
            const char* msg = inv.recipes.empty() ? "No recipes learned" : "Nothing matches";
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
            gdl->AddText(f.label, f.label->FontSize, ImVec2(g0.x + (gridW - ts.x) / 2, g0.y + 30 * S), Col(kWhite, 0.58f * A), msg);
        }
        ImGui::SetCursorScreenPos(g0);
        ImGui::Dummy(ImVec2(gridW, std::max(1.0f, rows * (c + gap))));
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
    }

    // --- Right: the recipe under the cursor, else the selected one ---------------------------
    {
        const Recipe* r = FindRecipe(inv, g.hoveredRecipe);
        if (!r) r = FindRecipe(inv, g.selectedRecipe);
        RecipeDetails(r, ImVec2(b.x - detailsW, a.y), ImVec2(b.x, bodyBottom), A, S);
    }

    // --- Bottom: the craft queue --------------------------------------------------------------
    {
        float lineY = qY - 14 * S - f.label->FontSize;
        dl->AddLine(ImVec2(a.x, lineY), ImVec2(b.x, lineY), Col(kWhite, 0.07f * A), 1.0f * S);
        float ly = qY - f.label->FontSize - 6 * S;
        SectionLabel(dl, ImVec2(a.x, ly), "Crafting", A);
        if (inv.craftQueue.empty()) {
            const char* msg = "Nothing in the queue. Double-click a recipe to craft one.";
            dl->AddText(f.label, f.label->FontSize, ImVec2(a.x, qY + (qCell - f.label->FontSize) / 2), Col(kWhite, 0.58f * A), msg);
        }
        float qx = a.x;
        for (size_t i = 0; i < inv.craftQueue.size() && i < 14; ++i) {
            const state::CraftJob& job = inv.craftQueue[i];
            ImVec2 ja(qx, qY), jb(qx + qCell, qY + qCell);
            dl->AddRectFilled(ja, jb, Col(Mix(kPanel, kXp, i == 0 ? 0.14f : 0.04f), 0.85f * A), 8 * S);
            dl->AddRect(ja, jb, Col(i == 0 ? kXp : kWhite, (i == 0 ? 0.6f : 0.08f) * A), 8 * S, 0, 1.0f * S);
            float p = qCell * 0.14f;
            GameIcon(dl, job.icon, job.name, ImVec2(ja.x + p, ja.y + p * 0.8f), ImVec2(jb.x - p, jb.y - p * 1.2f), Col(kWhite, A), A);
            char q[16] = "";  // a repair has no count: a hammer says what it is
            if (job.repair) Icon(dl, icons::kHammer, ImVec2(jb.x - 12 * S, ja.y + 12 * S), 15 * S, Col(kGold, A));
            else snprintf(q, sizeof(q), "%d", job.count);
            ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, q);
            ShadowText(dl, f.label, ImVec2(jb.x - 5 * S - ts.x, jb.y - 4 * S - ts.y), Col(kWhite, 0.95f * A), A, q);
            if (i == 0) SlotBar(dl, ja, jb, jb.y - 7 * S, job.progress, kXp, A, S);
            qx += qCell + 8 * S;
        }
        if (!inv.craftQueue.empty()) {  // what's being made, and how long it has left
            const state::CraftJob& job = inv.craftQueue.front();
            char line[160];
            const Recipe* r = FindRecipe(inv, job.id);
            if (r && r->craftTime > 0) {
                char t[24];
                FormatDuration(t, sizeof(t), r->craftTime * (1 - job.progress));
                snprintf(line, sizeof(line), "%s  \xC2\xB7  %.0f%%  \xC2\xB7  %s left", job.name.c_str(), job.progress * 100, t);
            } else {
                snprintf(line, sizeof(line), "%s%s  \xC2\xB7  %.0f%%", job.repair ? "Repairing " : "", job.name.c_str(), job.progress * 100);
            }
            float lx = a.x + f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, "Crafting").x + 14 * S;
            dl->AddText(f.label, f.label->FontSize, ImVec2(lx, ly), Col(kWhite, 0.75f * A), line);
        }

        // Right end: cancel everything.
        if (!inv.craftQueue.empty()) {
            ImGui::PushFont(f.label);
            const float chipW = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, "Cancel all").x + f.label->FontSize * 1.5f;
            const float chipH = std::round(f.label->FontSize + 11 * S);
            ImGui::SetCursorScreenPos(ImVec2(b.x - chipW, qY + (qCell - chipH) / 2));
            if (Chip("Cancel all", false, S)) inventory::Request({inventory::Op::ClearQueue, {}, -1});
            ImGui::PopFont();
        }
    }
}

// The items that pass the filter and the search, sorted.
std::vector<const InventoryItem*> Shown(const std::vector<InventoryItem>& items, Filter filter, const char* search, Sort sort) {
    std::vector<const InventoryItem*> shown;
    std::string needle = Lower(search);
    for (const InventoryItem& it : items) {
        if (!Matches(it, filter)) continue;
        if (!needle.empty() && Lower(it.name).find(needle) == std::string::npos &&
            Lower(it.category).find(needle) == std::string::npos)
            continue;
        shown.push_back(&it);
    }
    switch (sort) {  // the game keeps the newest last: "Newest" shows those first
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
    return shown;
}

// A search box and a sorting menu beside it, `width` wide together.
void SearchAndSort(const char* hint, char* search, size_t size, Sort& sort, float width, float sortW, float S) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 5 * S));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0.65f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0, 0, 0, 0.6f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(kXp.r, kXp.g, kXp.b, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(kXp.r, kXp.g, kXp.b, 0.45f));
    ImGui::SetNextItemWidth(width - sortW - 8 * S);
    screen_kit::BeforeClear(search);
    ImGui::InputTextWithHint("##search", hint, search, size);
    g_typing = ImGui::IsItemActive();
    const ImVec2 boxA = ImGui::GetItemRectMin(), boxB = ImGui::GetItemRectMax();
    ImGui::SameLine(0, 8 * S);
    ImGui::SetNextItemWidth(sortW);
    if (ImGui::BeginCombo("##sort", kSortNames[int(sort)])) {
        for (int i = 0; i < int(Sort::Count); ++i)
            if (ImGui::Selectable(kSortNames[i], sort == Sort(i))) sort = Sort(i);
        ImGui::EndCombo();
    }
    screen_kit::ClearButton("##searchclear", search, boxA, boxB, S);
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(2);
}

// Number keys put the item under the cursor on that hotbar slot (again: take it off).
void HotbarKeys(const state::Inventory& inv) {
    if (const InventoryItem* it = Find(inv, g.hovered); it && !it->equipped && it->canSlot && !g_typing) {
        for (int i = 0; i < state::kHotbarSlots; ++i) {
            ImGuiKey key = i == 9 ? ImGuiKey_0 : ImGuiKey(ImGuiKey_1 + i);  // keys 1..9, then 0
            if (ImGui::IsKeyPressed(key, false) && (it->hotbarSlot == i || ((it->hotbarSlots >> i) & 1)))
                inventory::Request({it->hotbarSlot == i ? inventory::Op::ClearHotbar : inventory::Op::SetHotbar, it->id, i});
        }
    }
}

float TextWidth(ImFont* font, const char* text) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text).x; }

// A thin bar that ends at `right`, filled to `frac`. Returns where it starts.
float MeterBar(ImDrawList* dl, float right, float cy, float frac, Rgb color, float A, float S) {
    const float bw = 180 * S, bh = 6 * S, bx = right - bw, by = cy - bh / 2;
    dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), Col(Mix(kPanel, kWhite, 0.1f), 0.8f * A), bh / 2);
    if (frac > 0.003f) dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + std::max(bh, bw * frac), by + bh), Col(color, A), bh / 2);
    return bx;
}

// How many items the player carries and their weight, ending at `right`. Returns where it starts.
float WeightBar(ImDrawList* dl, const state::Snapshot& s, float right, float cy, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Inventory& inv = s.inventory;
    float cur = s.player.current[kWeightStat], max = s.player.max[kWeightStat];
    float frac = max > 0 ? std::clamp(cur / max, 0.0f, 1.0f) : 0.0f;
    bool over = max > 0 && cur >= max;
    Rgb color = over ? kDanger : Mix(kWeight, kWarn, std::clamp((frac - 0.75f) / 0.15f, 0.0f, 1.0f));
    char w[48], count[48];
    snprintf(w, sizeof(w), "%.0f / %.0f", cur, max);
    if (inv.maxItems > 0) snprintf(count, sizeof(count), "%d / %d items", int(inv.items.size()), inv.maxItems);
    else snprintf(count, sizeof(count), "%d items", int(inv.items.size()));
    ImVec2 wts = f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, w);
    ImVec2 cts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, count);
    float wx = right - wts.x;
    dl->AddText(f.text, f.text->FontSize, ImVec2(wx, CentredTextY(f.text, cy)), Col(over ? kDanger : kWhite, (over ? 1.0f : 0.9f) * A), w);
    const float bx = MeterBar(dl, wx - 12 * S, cy, frac, color, A, S);
    Icon(dl, icons::kWeight, ImVec2(bx - 14 * S, cy), 16 * S, Col(color, A));
    dl->AddText(f.label, f.label->FontSize, ImVec2(bx - 34 * S - cts.x, CentredTextY(f.label, cy)), Col(kWhite, 0.55f * A), count);
    return bx - 34 * S - cts.x;
}

// How full a container or station is, ending at `right`. Returns where it starts.
float SlotsBar(ImDrawList* dl, int used, int slots, float right, float cy, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    char count[48];
    if (slots > 0) snprintf(count, sizeof(count), "%d / %d slots", used, slots);
    else snprintf(count, sizeof(count), "%d items", used);
    const float x = right - TextWidth(f.text, count);
    dl->AddText(f.text, f.text->FontSize, ImVec2(x, CentredTextY(f.text, cy)), Col(kWhite, 0.9f * A), count);
    if (slots <= 0) return x;
    const float frac = std::clamp(float(used) / float(slots), 0.0f, 1.0f);
    return MeterBar(dl, x - 12 * S, cy, frac, Mix(kWeight, kWarn, std::clamp((frac - 0.85f) / 0.15f, 0.0f, 1.0f)), A, S);
}

// --- Crafting station ----------------------------------------------------------------------

std::string Shorten(ImFont* font, std::string text, float maxW) {
    if (font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text.c_str()).x <= maxW) return text;
    while (text.size() > 1 && font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, (text + "...").c_str()).x > maxW) {
        while (text.size() > 1 && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();  // whole
        text.pop_back();                                                                                       // characters
    }
    return text + "...";
}

float ChipWidth(const char* label) {
    ImFont* font = ScreenFonts().label;
    return std::round(TextWidth(font, label) + font->FontSize * 1.5f);
}

// An item being dragged between the player and the station.
struct Transfer {
    state::ItemId id;
    int quantity;
    bool put;  // into the station
};

const Transfer* DraggedTransfer() {
    const ImGuiPayload* p = ImGui::GetDragDropPayload();
    return p && p->IsDataType(kTransferPayload) ? static_cast<const Transfer*>(p->Data) : nullptr;
}

// An item that a click, or a drag, moves to the other side: into the station, or to the player.
// With `pick`, a click only selects it, and a double-click moves it.
void TransferSlot(ImDrawList* dl, ImVec2 a, ImVec2 b, const InventoryItem& it, bool put, float A, float S, bool pick = false) {
    const inventory::Op op = put ? inventory::Op::StationPut : inventory::Op::StationTake;
    const int all = std::max(it.quantity, 1);
    const bool can = !put || it.accepted;
    ImGui::SetCursorScreenPos(a);
    // On release, so that pressing can also start a drag.
    const bool pressed = ImGui::InvisibleButton("move", ImVec2(b.x - a.x, b.y - a.y), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    bool hovered = ImGui::IsItemHovered();
    if (pick) {
        if (hovered) g.hovered = it.id;
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g.selected = it.id;
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && can) Do(op, it, all);
    } else if (pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        Do(op, it, all);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMenuPadding.x * S, kMenuPadding.y * S));
    if (ImGui::BeginPopupContextItem("ctx")) {
        if (ImGui::MenuItem(put ? "Put in" : "Take", nullptr, false, can)) Do(op, it, all);
        if (all > 1 && ImGui::MenuItem(put ? "Put in half" : "Take half", nullptr, false, can)) Do(op, it, all / 2);
        if (all > 1 && ImGui::MenuItem(put ? "Put in one" : "Take one", nullptr, false, can)) Do(op, it, 1);
        ImGui::EndPopup();
    } else if (hovered && !pick && !DraggedTransfer()) {
        ImGui::SetTooltip("%s", it.name.c_str());
    }
    ImGui::PopStyleVar();
    if (can && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
        const Transfer t{it.id, all, put};
        ImGui::SetDragDropPayload(kTransferPayload, &t, sizeof(t));
        ImGui::EndDragDropSource();
        const ImVec2 m = ImGui::GetMousePos();
        const float r = (b.x - a.x) * 0.4f;
        GameIcon(ImGui::GetForegroundDrawList(), it.icon, it.name, ImVec2(m.x - r, m.y - r), ImVec2(m.x + r, m.y + r), Col(kWhite, 0.9f * A), A);
    }
    ItemSlot(dl, a, b, it, hovered, pick && g.selected == it.id, A, S);
}

// Where a dragged item may be let go: anywhere on the other side.
void TransferTarget(const char* id, ImVec2 a, ImVec2 b, bool put, float A, float S) {
    const Transfer* dragged = DraggedTransfer();
    if (!dragged || dragged->put != put) return;
    const float m = 8 * S;
    ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x - m, a.y - m), ImVec2(b.x + m, b.y + m), Col(kXp, 0.6f * A), 12 * S, 0, 2.0f * S);
    if (!ImGui::BeginDragDropTargetCustom(ImRect(a, b), ImGui::GetID(id))) return;
    if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kTransferPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
        const Transfer t = *static_cast<const Transfer*>(p->Data);
        inventory::Request({put ? inventory::Op::StationPut : inventory::Op::StationTake, t.id, t.quantity});
    }
    ImGui::EndDragDropTarget();
}

// A station that makes everything by itself (a campfire): it has no queue, and works on each
// recipe at the same time.
bool AllAutomatic(const state::Station& st) {
    return !st.recipes.empty() && std::all_of(st.recipes.begin(), st.recipes.end(), [](const Recipe& r) { return r.automatic; });
}

// How many a recipe's main button, and a double-click on it, makes: what makes itself gets
// all its ingredients, anything else is one more in the queue.
int MostToMake(const Recipe& r) { return r.automatic ? r.canMake : std::min(r.canMake, 100); }
int DefaultToMake(const Recipe& r) { return r.automatic ? MostToMake(r) : std::min(r.canMake, 1); }
bool CanMakeHere(const Recipe& r) { return r.canMake > 0 && (r.automatic || !r.needsStation); }

void StationMake(const Recipe& r, int count) {
    if (CanMakeHere(r) && count > 0) inventory::Request({inventory::Op::StationCraft, r.id, count});
}

const Recipe* FindRecipe(const std::vector<Recipe>& list, state::ItemId id) {
    for (const Recipe& r : list)
        if (r.id == id) return &r;
    return nullptr;
}

// Recipes tab, left: what can be made here, each with how many.
void StationRecipes(const state::Station& st, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    float y = a.y;
    ImGui::PushFont(f.label);
    ImGui::SetCursorScreenPos(ImVec2(a.x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 12 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 5 * S));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.45f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0.65f));
    const float chipW = ChipWidth("Can make");
    ImGui::SetNextItemWidth(b.x - a.x - chipW - 8 * S);
    screen_kit::BeforeClear(g.stationSearch);
    ImGui::InputTextWithHint("##ssearch", "Search", g.stationSearch, sizeof(g.stationSearch));
    g_typing = ImGui::IsItemActive();
    screen_kit::ClearButton("##ssearchclear", g.stationSearch, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), S, A);
    const float searchH = ImGui::GetFrameHeight(), chipH = std::round(f.label->FontSize + 11 * S);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    ImGui::SetCursorScreenPos(ImVec2(b.x - chipW, std::round(y + (searchH - chipH) / 2)));
    if (Chip("Can make", g.stationCanMake, S)) g.stationCanMake = !g.stationCanMake;
    ImGui::PopFont();
    y += searchH + 14 * S;

    std::vector<const Recipe*> shown;
    const std::string needle = Lower(g.stationSearch);
    for (const Recipe& r : st.recipes)
        if ((!g.stationCanMake || r.canMake > 0) && (needle.empty() || Lower(r.name).find(needle) != std::string::npos))
            shown.push_back(&r);
    std::stable_sort(shown.begin(), shown.end(), [](auto* x, auto* z) { return Lower(x->name) < Lower(z->name); });
    if (!FindRecipe(st.recipes, g.stationRecipe)) {  // start on something that can be made
        auto first = std::find_if(shown.begin(), shown.end(), [](auto* r) { return r->canMake > 0; });
        g.stationRecipe = first != shown.end() ? (*first)->id : shown.empty() ? state::ItemId{} : shown.front()->id;
    }

    ImGui::SetCursorScreenPos(ImVec2(a.x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("##srecipes", ImVec2(b.x - a.x, b.y - y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    ImDrawList* ldl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float w = b.x - a.x - 10 * S, h = 52 * S, step = h + 4 * S;
    for (size_t i = 0; i < shown.size(); ++i) {
        const Recipe& r = *shown[i];
        ImVec2 ra(o.x, o.y + i * step), rb(ra.x + w, ra.y + h);
        ImGui::PushID(int(i));
        ImGui::SetCursorScreenPos(ra);
        if (ImGui::InvisibleButton("row", ImVec2(w, h))) g.stationRecipe = r.id;
        const bool hovered = ImGui::IsItemHovered();
        if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) StationMake(r, DefaultToMake(r));
        const bool on = g.stationRecipe == r.id, can = r.canMake > 0;
        if (on) {
            ldl->AddRectFilled(ra, rb, Col(Mix(kPanel, kXp, 0.2f), 0.95f * A), 8 * S);
            ldl->AddRect(ra, rb, Col(kXp, 0.7f * A), 8 * S, 0, 1.0f * S);
        } else if (hovered) {
            ldl->AddRectFilled(ra, rb, Col(kWhite, 0.06f * A), 8 * S);
        }
        const float cy = (ra.y + rb.y) / 2, ic = 38 * S;
        GameIcon(ldl, r.icon, r.name, ImVec2(ra.x + 8 * S, cy - ic / 2), ImVec2(ra.x + 8 * S + ic, cy + ic / 2),
                 Col(kWhite, (can ? 1.0f : 0.4f) * A), A);
        char n[16];
        snprintf(n, sizeof(n), r.canMake >= 100 ? "99+" : "%d", r.canMake);
        const float nw = TextWidth(f.text, n), tx = ra.x + ic + 20 * S;
        ldl->AddText(f.text, f.text->FontSize, ImVec2(rb.x - 12 * S - nw, CentredTextY(f.text, cy)),
                     Col(can ? kGood : kWhite, (can ? 1.0f : 0.5f) * A), n);
        ldl->AddText(f.text, f.text->FontSize, ImVec2(tx, CentredTextY(f.text, cy)), Col(kWhite, (can ? 0.95f : 0.6f) * A),
                     Shorten(f.text, r.name, rb.x - 24 * S - nw - tx).c_str());
        ImGui::PopID();
    }
    if (shown.empty())
        ldl->AddText(f.label, f.label->FontSize, ImVec2(o.x, o.y + 6 * S), Col(kWhite, 0.58f * A),
                     st.recipes.empty() ? "Nothing to make here" : "Nothing matches");
    ImGui::SetCursorScreenPos(o);
    ImGui::Dummy(ImVec2(w, std::max(1.0f, shown.size() * step)));
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
}

// Recipes tab, middle: the chosen recipe, what it takes and from where, and buttons that make it.
void StationRecipe(const state::Station& st, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.28f * A), 12 * S);
    const float pad = 22 * S, x = a.x + pad, right = b.x - pad, w = right - x;
    float y = a.y + pad;
    const Recipe* r = FindRecipe(st.recipes, g.stationRecipe);
    if (!r) {
        dl->AddText(f.text, f.text->FontSize, ImVec2(x, y), Col(kWhite, 0.6f * A), "Nothing to make here");
        return;
    }
    const float icon = 96 * S, tx = x + icon + 18 * S;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + icon, y + icon), Col(Mix(kPanel, kWhite, 0.05f), 0.9f * A), 10 * S);
    GameIcon(dl, r->icon, r->name, ImVec2(x + 10 * S, y + 10 * S), ImVec2(x + icon - 10 * S, y + icon - 10 * S), Col(kWhite, A), A);
    dl->AddText(f.title, f.title->FontSize, ImVec2(tx, y + 12 * S), Col(kWhite, A), Shorten(f.title, r->name, right - tx).c_str());
    char line[96] = "";
    if (st.shop) {
        snprintf(line, sizeof(line), "Paid from your inventory");
    } else if (r->craftTime > 0) {
        char t[24];
        FormatDuration(t, sizeof(t), r->craftTime);
        snprintf(line, sizeof(line), r->automatic ? "%s each, made by itself" : "%s each", t);
    } else if (r->automatic) {
        snprintf(line, sizeof(line), "Made by itself");
    }
    dl->AddText(f.label, f.label->FontSize, ImVec2(tx, y + 18 * S + f.title->FontSize), Col(kWhite, 0.65f * A), line);
    y += icon + 20 * S;

    SectionLabel(dl, ImVec2(x, y), "Needs", A);
    y += f.label->FontSize + 8 * S;
    const float bh = ImGui::GetFontSize() + 14 * S, rowGap = 6 * S;
    const float below = 14 * S + bh + 12 * S + 2 * f.label->FontSize;  // the buttons, and two lines of text
    const float rows = float(std::max<size_t>(r->ingredients.size(), 1));
    const float rowH = std::min(60 * S, (b.y - pad - below - y) / rows - rowGap);
    bool inside = !r->ingredients.empty();  // there's enough for one in the station already
    for (const state::Ingredient& ing : r->ingredients) {
        const int total = ing.carried + (r->automatic ? 0 : ing.have);  // what's in there already cooks by itself
        inside &= ing.have >= ing.need;
        ImVec2 ra(x, y), rb(right, y + rowH);
        dl->AddRectFilled(ra, rb, Col(Mix(kPanel, kWhite, 0.05f), 0.9f * A), 8 * S);
        const float cy = (ra.y + rb.y) / 2, ic = 40 * S;
        GameIcon(dl, ing.icon, ing.name, ImVec2(x + 10 * S, cy - ic / 2), ImVec2(x + 10 * S + ic, cy + ic / 2), Col(kWhite, A), A);
        char count[40], where[64];
        snprintf(count, sizeof(count), "%d / %d", total, ing.need);
        if (st.shop) snprintf(where, sizeof(where), "%d on you", ing.carried);
        else if (r->automatic) snprintf(where, sizeof(where), "%d on you, %d already inside", ing.carried, ing.have);
        else snprintf(where, sizeof(where), "%d inside, %d on you", ing.have, ing.carried);
        const float cw = TextWidth(f.heading, count), nx = x + ic + 24 * S, nw = right - 28 * S - cw - nx;
        dl->AddText(f.heading, f.heading->FontSize, ImVec2(right - 14 * S - cw, CentredTextY(f.heading, cy)),
                    Col(total >= ing.need ? kWhite : kDanger, A), count);
        dl->AddText(f.text, f.text->FontSize, ImVec2(nx, cy - f.text->FontSize + 1 * S), Col(kWhite, 0.95f * A),
                    Shorten(f.text, ing.name, nw).c_str());
        dl->AddText(f.label, f.label->FontSize, ImVec2(nx, cy + 2 * S), Col(kWhite, 0.62f * A), Shorten(f.label, where, nw).c_str());
        y += rowH + rowGap;
    }

    // Each button acts right away. The wide one is what a double-click on the recipe does.
    y += 14 * S - rowGap;
    const bool unlit = st.canToggle && !st.active, can = CanMakeHere(*r);
    const int most = MostToMake(*r);
    const char* verb = r->automatic ? "Put in" : "Make";
    struct Button {
        char label[32];
        int count;
        bool primary;
    } buttons[4]{};
    int n = 0;
    auto add = [&](int count, bool primary, const char* format, auto... args) {
        snprintf(buttons[n].label, sizeof(buttons[n].label), format, args...);
        buttons[n].count = count;
        buttons[n++].primary = primary;
    };
    if (r->automatic) {
        add(most, true, can ? "%s all (%d)" : "%s all", verb, most);
        for (int count : {1, 5, 10}) add(count, false, "%d", count);
    } else {
        add(1, true, "%s 1", verb);
        for (int count : {5, 10}) add(count, false, "%d", count);
        add(most, false, can ? "All (%d)" : "All", most);
    }
    const float space = 8 * S;
    float widths[4], wide = w;
    for (int i = 0; i < n; ++i) {
        widths[i] = std::max(56 * S, std::round(ImGui::CalcTextSize(buttons[i].label).x + 28 * S));
        if (!buttons[i].primary) wide -= widths[i] + space;
    }
    float bx = x;
    for (int i = 0; i < n; ++i) {
        const float bw = buttons[i].primary ? wide : widths[i];
        ImGui::SetCursorScreenPos(ImVec2(bx, y));
        ImGui::PushID(i);  // not the label: it changes with the count
        ImGui::BeginDisabled(!can || buttons[i].count > most);
        if (ActionButton(buttons[i].label, buttons[i].primary, bw, S)) StationMake(*r, buttons[i].count);
        ImGui::EndDisabled();
        ImGui::PopID();
        bx += bw + space;
    }
    y += bh + 12 * S;

    const char* note;
    Rgb color = kWhite;
    float alpha = 0.65f;
    if (r->canMake <= 0) {
        note = !r->automatic ? "Not enough resources" : inside ? "All you had is inside" : "You carry none of what it needs";
        if (!r->automatic || !inside) color = kDanger, alpha = 1;
    } else if (!can) {
        note = unlit ? "Light it first" : "Can't be made here right now";
        color = kWarn, alpha = 1;
    } else if (r->automatic) {
        note = unlit ? "Or double-click the recipe. It starts once it's lit." : "Or double-click the recipe";
    } else if (st.shop) {
        note = "Or double-click the recipe";
    } else {
        note = "Or double-click the recipe. What's missing inside comes from your inventory.";
    }
    dl->AddText(f.label, f.label->FontSize, ImVec2(x, y), Col(color, alpha * A), note, nullptr, w);
}

// Items in slots, grouped by what they are to the station. Returns the height of it all.
// `fill`: empty slots too, and sections that stay put when there's nothing in them.
float StationSections(const state::Station& st, const std::vector<const InventoryItem*>& items, bool put, bool fill, int cols,
                      float c, float gap, float A, float S) {
    constexpr const char* kRoleNames[] = {"Fuel", "Ingredients", "Products", "Other"};
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    float y = o.y;
    for (int role = 0; role < int(state::StationRole::Count); ++role) {
        std::vector<const InventoryItem*> list;
        for (const InventoryItem* it : items)
            if (int(it->role) == role) list.push_back(it);
        const bool fixed = fill && state::StationRole(role) != state::StationRole::Other &&
                           (st.usesFuel || state::StationRole(role) != state::StationRole::Fuel);
        if (list.empty() && !fixed) continue;
        if (y > o.y) y += 8 * S;
        // What's carried and fits no section is only ever a blueprint: see StationBag.
        SectionLabel(dl, ImVec2(o.x, y), put && state::StationRole(role) == state::StationRole::Other ? "Blueprints" : kRoleNames[role], A);
        y += f.label->FontSize + 6 * S;
        const int rows = std::max(1, (int(list.size()) + cols - 1) / cols);
        for (int i = 0; i < (fill ? rows * cols : int(list.size())); ++i) {
            ImVec2 sa(o.x + (i % cols) * (c + gap), y + (i / cols) * (c + gap)), sb(sa.x + c, sa.y + c);
            if (i >= int(list.size())) {
                EmptySlot(dl, sa, sb, nullptr, false, A, S);
                continue;
            }
            ImGui::PushID(int(list[i]->id.id1));
            ImGui::PushID(int(list[i]->id.id2));
            TransferSlot(dl, sa, sb, *list[i], put, A, S);
            ImGui::PopID();
            ImGui::PopID();
        }
        y += rows * (c + gap);
    }
    ImGui::SetCursorScreenPos(o);
    ImGui::Dummy(ImVec2(cols * (c + gap) - gap, std::max(1.0f, y - gap - o.y)));
    return y - o.y;
}

// Inventory tab: what the player carries that means something to this station.
void StationBag(const state::Inventory& inv, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Station& st = inv.station;
    const bool blueprints = !AllAutomatic(st);  // put inside, they're recipes
    std::vector<const InventoryItem*> items;
    for (const InventoryItem& it : inv.items)
        if (it.role != state::StationRole::Other || (blueprints && it.blueprint)) items.push_back(&it);
    std::reverse(items.begin(), items.end());  // newest first, as on the inventory screen

    const float gap = 6 * S, gridW = b.x - a.x - 10 * S;
    const int cols = std::max(3, int((gridW + gap) / (68 * S + gap)));
    const float c = std::floor((gridW - (cols - 1) * gap) / cols);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    ImGui::BeginChild("##sbag", ImVec2(b.x - a.x, b.y - a.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    StationSections(st, items, true, false, cols, c, gap, A, S);
    if (items.empty())
        ImGui::GetWindowDrawList()->AddText(f.text, f.text->FontSize, o, Col(kWhite, 0.6f * A), "You carry nothing that's of use here");
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

// Right: the station itself: its fire, what's inside, and its queue.
void StationSide(const state::Station& st, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = b.x - a.x, bh = ImGui::GetFontSize() + 14 * S, chipH = std::round(f.label->FontSize + 11 * S);
    float y = a.y;

    {  // Status, and under it what to do about the fire: light it, add fuel
        const float textH = 66 * S, inset = 12 * S, tx = a.x + 58 * S;
        const bool buttons = st.canToggle || st.usesFuel;
        const float h = textH + (buttons ? bh + inset - 4 * S : 0);
        const bool hasFuel = st.fuelLeft > 0, carries = !st.fuelName.empty();
        const int n = std::min(5, std::max(st.fuelCarried, 1));
        dl->AddRectFilled(ImVec2(a.x, y), ImVec2(b.x, y + h), Col(Mix(kPanel, kWhite, 0.05f), 0.9f * A), 10 * S);
        Icon(dl, st.usesFuel ? icons::kFlame : icons::kAnvil, ImVec2(a.x + 30 * S, y + textH / 2), 28 * S,
             st.usesFuel ? Col(st.active ? kHot : kWhite, (st.active ? 1.0f : 0.5f) * A) : Col(kXp, A));
        const char* status = st.usesFuel    ? (st.active ? "Burning" : hasFuel ? "Not lit" : "No fuel")
                             : st.canToggle ? (st.active ? "On" : "Off")
                                            : (st.queue.empty() ? "Idle" : "Working");
        // Lit without fuel inside, it would go right out again: Light puts some in first.
        const bool refuel = st.usesFuel && !st.active && !hasFuel;
        char sub[96];
        if (!st.usesFuel) snprintf(sub, sizeof(sub), "Needs no fuel");
        else if (hasFuel) {
            char t[24];
            FormatDuration(t, sizeof(t), st.fuelLeft);
            snprintf(sub, sizeof(sub), "%s of fuel", t);
        } else if (st.active) snprintf(sub, sizeof(sub), "Fuel running out");
        else if (!carries) snprintf(sub, sizeof(sub), "You carry none either");
        else if (st.canToggle) snprintf(sub, sizeof(sub), "Light puts in %d %s", n, st.fuelName.c_str());
        else snprintf(sub, sizeof(sub), "Put some in first");
        dl->AddText(f.text, f.text->FontSize, ImVec2(tx, y + textH / 2 - f.text->FontSize), Col(kWhite, A), status);
        dl->AddText(f.label, f.label->FontSize, ImVec2(tx, y + textH / 2 + 2 * S), Col(kWhite, 0.65f * A),
                    Shorten(f.label, sub, b.x - inset - tx).c_str());

        const float space = 8 * S, full = w - 2 * inset, half = std::floor((full - space) / 2), by = y + textH - 4 * S;
        float bx = a.x + inset;
        if (st.canToggle) {
            const float bw = st.usesFuel ? half : full;
            const char* label = st.usesFuel ? (st.active ? "Put out" : "Light") : st.active ? "Turn off" : "Turn on";
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            ImGui::BeginDisabled(refuel && !carries);
            if (ActionButton(label, !st.active, bw, S))
                inventory::Request(refuel ? inventory::Action{inventory::Op::StationToggle, st.fuelItem, n}
                                          : inventory::Action{inventory::Op::StationToggle, {}, -1});
            ImGui::EndDisabled();
            bx += bw + space;
        }
        if (st.usesFuel) {
            char label[96];
            if (carries) snprintf(label, sizeof(label), "Add %d %s", n, st.fuelName.c_str());
            else snprintf(label, sizeof(label), "Add fuel");
            const float bw = a.x + inset + full - bx;
            ImGui::SetCursorScreenPos(ImVec2(bx, by));
            ImGui::BeginDisabled(!carries);
            ImGui::PushID("fuel");
            if (ActionButton(Shorten(ImGui::GetFont(), label, bw - 16 * S).c_str(), false, bw, S))
                inventory::Request({inventory::Op::StationPut, st.fuelItem, n});
            ImGui::PopID();
            ImGui::EndDisabled();
        }
        y += h + 8 * S;
    }
    y += 6 * S;

    // The queue, or what's in progress, from the bottom up: the first few jobs.
    const bool automatic = AllAutomatic(st);
    const size_t jobs = std::min<size_t>(st.queue.size(), 3);
    const float jobH = 54 * S, jobStep = jobH + 6 * S;
    const float qTop = b.y - std::max<size_t>(jobs, 1) * jobStep + 6 * S, headY = qTop - chipH - 8 * S;
    const char* title = automatic ? "In progress" : "Queue";
    char head[48];
    if (st.queue.size() > jobs) snprintf(head, sizeof(head), "%s, %d more", title, int(st.queue.size() - jobs));
    else snprintf(head, sizeof(head), "%s", title);
    dl->AddText(f.label, f.label->FontSize, ImVec2(a.x, CentredTextY(f.label, headY + chipH / 2)), Col(kWhite, 0.65f * A), head);
    if (st.queue.empty()) {
        dl->AddText(f.label, f.label->FontSize, ImVec2(a.x, qTop), Col(kWhite, 0.58f * A), automatic ? "Nothing right now" : "Nothing queued");
    } else if (!automatic) {
        ImGui::PushFont(f.label);
        ImGui::SetCursorScreenPos(ImVec2(b.x - ChipWidth("Cancel all"), headY));
        if (Chip("Cancel all", false, S)) inventory::Request({inventory::Op::StationClearQueue, {}, -1});
        ImGui::PopFont();
    }
    for (size_t i = 0; i < jobs; ++i) {
        const state::CraftJob& job = st.queue[i];
        ImVec2 ja(a.x, qTop + i * jobStep), jb(b.x, ja.y + jobH);
        dl->AddRectFilled(ja, jb, Col(Mix(kPanel, kWhite, 0.05f), 0.9f * A), 8 * S);
        const float ic = 38 * S, cy = (ja.y + jb.y) / 2, tx = ja.x + ic + 20 * S, r = jb.x - 12 * S;
        GameIcon(dl, job.icon, job.name, ImVec2(ja.x + 8 * S, cy - ic / 2), ImVec2(ja.x + 8 * S + ic, cy + ic / 2), Col(kWhite, A), A);
        char t[24] = "";
        const Recipe* recipe = FindRecipe(st.recipes, job.id);
        int count = job.count;
        if (recipe && recipe->automatic && !recipe->ingredients.empty()) {  // how many the ingredients inside are good for
            int left = 1 << 20;
            for (const state::Ingredient& ing : recipe->ingredients) left = std::min(left, ing.have / std::max(ing.need, 1));
            count = std::max(count, left);
        }
        if (!job.running) snprintf(t, sizeof(t), "waiting");
        else if (recipe && recipe->craftTime > 0) FormatDuration(t, sizeof(t), recipe->craftTime * (1 - job.progress));
        const float tw = TextWidth(f.label, t), ty = job.running ? ja.y + 20 * S : cy;
        const std::string name = job.name + (job.repair ? " (repair)" : " \xC3\x97" + std::to_string(count));
        dl->AddText(f.text, f.text->FontSize, ImVec2(tx, CentredTextY(f.text, ty)), Col(kWhite, 0.95f * A),
                    Shorten(f.text, name, r - tw - 10 * S - tx).c_str());
        dl->AddText(f.label, f.label->FontSize, ImVec2(r - tw, CentredTextY(f.label, ty)), Col(kWhite, 0.65f * A), t);
        if (!job.running) continue;
        const float py = jb.y - 14 * S, ph = 4 * S;
        dl->AddRectFilled(ImVec2(tx, py), ImVec2(r, py + ph), Col({0, 0, 0}, 0.6f * A), ph / 2);
        if (job.progress > 0.01f)
            dl->AddRectFilled(ImVec2(tx, py), ImVec2(tx + std::max(ph, (r - tx) * job.progress), py + ph), Col(kXp, A), ph / 2);
    }

    // What's inside.
    dl->AddText(f.text, f.text->FontSize, ImVec2(a.x, CentredTextY(f.text, y + chipH / 2)), Col(kWhite, 0.95f * A), "Inside");
    // Products first and fuel last: what's wanted most comes along if there isn't room for all.
    using Role = state::StationRole;
    std::vector<const InventoryItem*> all;
    for (Role role : {Role::Product, Role::Other, Role::Ingredient, Role::Fuel})
        for (const InventoryItem& it : st.items)
            if (it.role == role && !it.fixed) all.push_back(&it);
    if (!all.empty()) {
        const bool products = all.front()->role == Role::Product, rest = all.back()->role != Role::Product;
        ImGui::PushFont(f.label);
        float x = b.x - ChipWidth("Take all");
        ImGui::SetCursorScreenPos(ImVec2(x, y));
        if (Chip("Take all", false, S)) MoveAll(all, false);
        if (rest && ImGui::IsItemHovered()) ImGui::SetTooltip(st.usesFuel ? "Ingredients and fuel too" : "Ingredients too");
        if (products && rest) {
            x -= ChipWidth("Take products") + 8 * S;
            ImGui::SetCursorScreenPos(ImVec2(x, y));
            if (Chip("Take products", false, S)) inventory::Request({inventory::Op::StationTakeAll, {}, -1});
        }
        ImGui::PopFont();
    }
    y += chipH + 10 * S;

    const int cols = 5;
    const float gap = 6 * S, gridW = w - 10 * S, c = std::floor((gridW - (cols - 1) * gap) / cols);
    const float hintY = headY - 12 * S - f.label->FontSize, gridH = std::max(c, hintY - 8 * S - y);
    std::vector<const InventoryItem*> items;
    for (const InventoryItem& it : st.items) items.push_back(&it);
    ImGui::SetCursorScreenPos(ImVec2(a.x, y));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    ImGui::BeginChild("##sinside", ImVec2(w, gridH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    StationSections(st, items, false, true, cols, c, gap, A, S);
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (!items.empty())
        dl->AddText(f.label, f.label->FontSize, ImVec2(a.x, hintY), Col(kWhite, 0.58f * A), "Click or drag to take");
}

void DrawStation(const state::Snapshot& s, ImVec2 a, ImVec2 b, float A, float S) {
    const state::Inventory& inv = s.inventory;
    if (g.stationKey != inv.station.key) {  // another station: start fresh
        g.stationKey = inv.station.key;
        g.stationRecipe = {};
        g.stationSearch[0] = 0;
        g.stationCanMake = false;  // the tab stays: whoever prefers the inventory does so everywhere
    }
    const state::Station& st = inv.station;
    const fonts::Set& f = ScreenFonts();
    const float gap = 24 * S, leftW = 340 * S, rightW = 372 * S, weightH = std::round(f.text->FontSize + 4 * S);
    const ImVec2 side(b.x - rightW, a.y);

    if (st.shop) {  // nothing to put in or take out: only what it makes
        StationRecipes(st, a, ImVec2(a.x + leftW, b.y), A, S);
        StationRecipe(st, ImVec2(a.x + leftW + gap, a.y), b, A, S);
        return;
    }
    const bool bag = g.stationBag || st.recipes.empty();
    ImGui::SetCursorScreenPos(a);
    if (!st.recipes.empty()) {
        if (Chip("Recipes", !bag, S, f.text)) g.stationBag = false;
        ImGui::SameLine(0, 8 * S);
    }
    if (Chip("Inventory", bag, S, f.text)) g.stationBag = true;
    const float tabH = std::round(f.text->FontSize + 11 * S), top = a.y + tabH + 14 * S;
    if (bag)
        ImGui::GetWindowDrawList()->AddText(f.label, f.label->FontSize, ImVec2(ImGui::GetItemRectMax().x + 18 * S, CentredTextY(f.label, a.y + tabH / 2)),
                                            Col(kWhite, 0.62f * A), "Click or drag to put in, right-click for less");

    if (bag) {
        StationBag(inv, ImVec2(a.x, top), ImVec2(side.x - gap, b.y - weightH - 12 * S), A, S);
        // What you carry, on your side: the header has the station's own.
        const float cy = b.y - weightH / 2, x = WeightBar(ImGui::GetWindowDrawList(), s, side.x - gap, cy, A, S);
        ImGui::GetWindowDrawList()->AddText(f.text, f.text->FontSize, ImVec2(x - 12 * S - TextWidth(f.text, "You"), CentredTextY(f.text, cy)),
                                            Col(kWhite, 0.9f * A), "You");
    } else {
        StationRecipes(st, ImVec2(a.x, top), ImVec2(a.x + leftW, b.y), A, S);
        StationRecipe(st, ImVec2(a.x + leftW + gap, a.y), ImVec2(side.x - gap, b.y), A, S);
    }
    StationSide(st, side, b, A, S);
    TransferTarget("##put", side, b, true, A, S);
    TransferTarget("##take", a, ImVec2(side.x - gap, b.y), false, A, S);
}

// --- Storage box -----------------------------------------------------------------------------

// The same kind of thing, so that stacks of it belong together. A blueprint isn't what it makes.
bool SameKind(const InventoryItem& a, const InventoryItem& b) { return a.cls == b.cls && a.blueprint == b.blueprint; }

int CountKind(const std::vector<InventoryItem>& items, const InventoryItem& kind) {
    int n = 0;
    for (const InventoryItem& it : items)
        if (SameKind(it, kind)) n += std::max(it.quantity, 1);
    return n;
}

// What "Put away" moves: carried items the box already holds some of. The hotbar stays as it is.
bool BelongsIn(const state::Storage& box, const InventoryItem& it) {
    return it.hotbarSlot < 0 && it.accepted && CountKind(box.items, it) > 0;
}

// One side's items in a scrolling grid, with empty slots up to `slots`, or to fill the view.
void StorageGrid(const char* id, const std::vector<const InventoryItem*>& items, const state::Storage& box, bool put, int slots, ImVec2 a,
                 ImVec2 b, const char* none, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const float gap = 6 * S, gridW = b.x - a.x - 10 * S;  // room for the scrollbar
    const int cols = std::max(3, int((gridW + gap) / (64 * S + gap)));
    const float c = std::floor((gridW - (cols - 1) * gap) / cols);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.97f));
    ImGui::BeginChild(id, ImVec2(b.x - a.x, b.y - a.y), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const int count = int(items.size()), viewRows = std::max(1, int((b.y - a.y + gap) / (c + gap)));
    int cells = viewRows * cols;
    if (slots > 0) cells = slots;
    cells = std::max(cells, count);
    for (int i = 0; i < cells; ++i) {
        const ImVec2 sa(o.x + (i % cols) * (c + gap), o.y + (i / cols) * (c + gap)), sb(sa.x + c, sa.y + c);
        if (i >= count) {
            if (ImGui::IsRectVisible(sa, sb)) EmptySlot(dl, sa, sb, nullptr, false, A, S);
            continue;
        }
        const InventoryItem& it = *items[i];
        ImGui::PushID(int(it.id.id1));
        ImGui::PushID(int(it.id.id2));
        TransferSlot(dl, sa, sb, it, put, A, S, true);
        ImGui::PopID();
        ImGui::PopID();
        if (put && !it.accepted) dl->AddRectFilled(sa, sb, Col(kPanel, 0.6f * A), 8 * S);  // not for this box
        if (put && BelongsIn(box, it)) {
            const float r = 10 * S;
            const ImVec2 m(sb.x - r - 2 * S, sa.y + r + 2 * S);
            dl->AddRectFilled(ImVec2(m.x - r, m.y - r), ImVec2(m.x + r, m.y + r), Col(kGold, 0.95f * A), 5 * S);
            Icon(dl, icons::kArchive, m, 13 * S, Col(kPanel, A));
        }
    }
    if (items.empty()) {
        const ImVec2 at(std::round(o.x + (gridW - TextWidth(f.text, none)) / 2), std::round(o.y + c + gap + (c - f.text->FontSize) / 2));
        dl->AddText(f.text, f.text->FontSize, at, Col(kWhite, 0.7f * A), none);
    }
    ImGui::SetCursorScreenPos(o);
    ImGui::Dummy(ImVec2(gridW, std::max(1.0f, ((cells + cols - 1) / cols) * (c + gap) - gap)));
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

// The item picked or pointed at, on either side, and buttons that move it. They keep their
// place whatever the item, so that they can be found without looking.
void StorageItem(const state::Inventory& inv, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Storage& box = inv.storage;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.22f * A), 12 * S);
    const float pad = 16 * S, x = a.x + pad, w = b.x - a.x - 2 * pad, mid = (a.x + b.x) / 2;
    auto find = [](const std::vector<InventoryItem>& list, state::ItemId id) -> const InventoryItem* {
        for (const InventoryItem& it : list)
            if (id.Valid() && it.id == id) return &it;
        return nullptr;
    };
    const InventoryItem* it = nullptr;
    bool put = true;
    for (state::ItemId id : {g.hovered, g.selected}) {
        if (it) break;
        it = find(inv.items, id);
        put = it != nullptr;
        if (!it) it = find(box.items, id);
    }
    if (!it) {
        float y = a.y + 40 * S;
        for (const char* line : {"Click an item to pick it,", "double-click or drag to move it,", "right-click for less"}) {
            dl->AddText(f.label, f.label->FontSize, ImVec2(std::round(mid - TextWidth(f.label, line) / 2), y), Col(kWhite, 0.62f * A), line);
            y += f.label->FontSize + 5 * S;
        }
        return;
    }
    ImGui::PushID("storage item");
    float y = a.y + pad;
    const float icon = 96 * S;
    GameIcon(dl, it->icon, it->name, ImVec2(mid - icon / 2, y), ImVec2(mid + icon / 2, y + icon), Col(kWhite, A), A);
    y += icon + 10 * S;
    const Rgb nameColor = it->qualityColor ? Mix(FromArgb(it->qualityColor), kWhite, 0.25f) : kWhite;
    const std::string name = Shorten(f.heading, it->name, w);
    dl->AddText(f.heading, f.heading->FontSize, ImVec2(std::round(mid - TextWidth(f.heading, name.c_str()) / 2), y), Col(nameColor, A), name.c_str());
    y += f.heading->FontSize + 10 * S;

    const int all = std::max(it->quantity, 1);
    auto row = [&](const char* label, const std::string& value, Rgb color) {
        dl->AddText(f.label, f.label->FontSize, ImVec2(x, y), Col(kWhite, 0.68f * A), label);
        dl->AddText(f.label, f.label->FontSize, ImVec2(x + w - TextWidth(f.label, value.c_str()), y), Col(color, A), value.c_str());
        y += f.label->FontSize + 4 * S;
    };
    char t[32];
    row("On you", std::to_string(CountKind(inv.items, *it)), kWhite);
    row("In the box", std::to_string(CountKind(box.items, *it)), kWhite);
    FormatWeight(t, sizeof(t), it->weight);
    row(all > 1 ? "Weight of this stack" : "Weight", t, kWhite);
    if (it->durability >= 0) {
        snprintf(t, sizeof(t), "%.0f%%", it->durability * 100);
        row("Durability", it->durability == 0 ? "Broken" : t, DurabilityColor(it->durability));
    }
    if (it->spoilLeft >= 0) {
        FormatRemaining(t, sizeof(t), it->spoilLeft);
        row(all > 1 ? "Next spoils in" : "Spoils in", t, Spoil(it->spoilTime > 0 ? it->spoilLeft / it->spoilTime : 1));
    }
    if (!it->effects.empty()) {
        y += 6 * S;
        SectionLabel(dl, ImVec2(x, y), "When used", A);
        y = EffectRows(dl, it->effects, x, y + f.label->FontSize + 6 * S, w, A, S);
    }
    if (!it->worn.empty()) {
        y += 6 * S;
        SectionLabel(dl, ImVec2(x, y), "When worn", A);
        y = EffectRows(dl, it->worn, x, y + f.label->FontSize + 6 * S, w, A, S);
    }

    // Buttons, from the bottom up.
    const std::vector<InventoryItem>& side = put ? inv.items : box.items;
    std::vector<const InventoryItem*> kind;  // every stack of it on this side
    for (const InventoryItem& other : side)
        if (SameKind(other, *it) && (&other == it || other.hotbarSlot < 0)) kind.push_back(&other);
    const inventory::Op op = put ? inventory::Op::StationPut : inventory::Op::StationTake;
    const bool can = !put || it->accepted;
    const float bh = ImGui::GetFontSize() + 14 * S, gap = 8 * S;
    y = b.y - pad - 3 * bh - 2 * gap;
    if (!can) {
        const char* why = "The box won't take this now";
        dl->AddText(f.label, f.label->FontSize, ImVec2(std::round(mid - TextWidth(f.label, why) / 2), y - f.label->FontSize - 6 * S), Col(kWarn, A), why);
    }
    ImGui::BeginDisabled(!can);
    char label[64];
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    if (all > 1) snprintf(label, sizeof(label), put ? "Put in %d" : "Take %d", all);
    else snprintf(label, sizeof(label), put ? "Put in" : "Take");
    if (ActionButton(label, true, w, S)) Do(op, *it, all);
    y += bh + gap;
    ImGui::BeginDisabled(all < 2);
    const float third = std::floor((w - 2 * gap) / 3);
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    if (ActionButton("1", false, third, S)) Do(op, *it, 1);
    ImGui::SetCursorScreenPos(ImVec2(x + third + gap, y));
    if (ActionButton("Half", false, third, S)) Do(op, *it, all / 2);
    ImGui::SetCursorScreenPos(ImVec2(x + 2 * (third + gap), y));
    if (ActionButton("Other", false, third, S)) {
        g.amount = std::max(1, all / 2);
        ImGui::OpenPopup("amount");
    }
    ImGui::EndDisabled();
    y += bh + gap;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    int total = 0;
    for (const InventoryItem* stack : kind) total += std::max(stack->quantity, 1);
    snprintf(label, sizeof(label), put ? "Put in all %d" : "Take all %d", total);
    if (kind.size() > 1 && ActionButton(label, false, w, S)) MoveAll(kind, put);
    ImGui::EndDisabled();

    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.98f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 14 * S));
    if (ImGui::BeginPopup("amount")) {
        g.amount = std::clamp(g.amount, 1, all);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8 * S);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10 * S, 7 * S));
        ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 18 * S);
        const Rgb track = Mix(kPanel, kWhite, 0.1f), grab = Mix(kPanel, kXp, 0.8f);
        for (ImGuiCol c : {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive})
            ImGui::PushStyleColor(c, ImVec4(track.r, track.g, track.b, 1));
        for (ImGuiCol c : {ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive}) ImGui::PushStyleColor(c, ImVec4(grab.r, grab.g, grab.b, 1));
        ImGui::SetNextItemWidth(300 * S);
        ImGui::SliderInt("##amount", &g.amount, 1, all, "%d", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(3);
        snprintf(label, sizeof(label), put ? "Put in %d" : "Take %d", g.amount);
        if (ActionButton(label, true, 300 * S, S)) {
            Do(op, *it, g.amount);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopID();
}

// Title rows of the two sides: you with your weight, and the box with its slots.
void StorageHeader(const state::Snapshot& s, float x0, float leftEnd, float rightStart, float right, float cy, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const state::Storage& box = s.inventory.storage;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText(f.title, f.title->FontSize, ImVec2(x0, CentredTextY(f.title, cy)), Col(kWhite, A), "You");
    WeightBar(dl, s, leftEnd, cy, A, S);

    const float end = SlotsBar(dl, int(box.items.size()), box.maxItems, right, cy, A, S);
    float x = rightStart;
    if (box.icon) {
        const float r = 18 * S;
        GameIcon(dl, box.icon, box.name, ImVec2(x, cy - r), ImVec2(x + 2 * r, cy + r), Col(kWhite, A), A);
        x += 2 * r + 12 * S;
    }
    dl->AddText(f.title, f.title->FontSize, ImVec2(x, CentredTextY(f.title, cy)), Col(kWhite, A), Shorten(f.title, box.name, end - x - 16 * S).c_str());
}

// You on the left, the box on the right, and what moves things between them in the middle.
// `a` to `b` is the body, below the header.
void DrawStorage(const state::Snapshot& s, ImVec2 a, ImVec2 b, float sideW, float gap, float A, float S) {
    const state::Inventory& inv = s.inventory;
    const state::Storage& box = inv.storage;
    if (g.storageKey != box.key) {  // another box: start fresh
        g.storageKey = box.key;
        g.storageSearch[0] = 0;
        g.filter = Filter::All;
        g.selected = {};
    }
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float chipH = std::round(f.label->FontSize + 11 * S);

    // Filters, search and sorting work on both sides.
    ImGui::PushFont(f.label);
    ImGui::SetCursorScreenPos(a);
    for (int i = 0; i < int(Filter::Count); ++i) {
        if (Chip(kFilterNames[i], g.filter == Filter(i), S)) g.filter = Filter(i);
        ImGui::SameLine(0, 6 * S);
    }
    const float sortW = 120 * S, searchX = std::max(ImGui::GetCursorScreenPos().x + 18 * S, b.x - sideW);
    ImGui::SetCursorScreenPos(ImVec2(searchX, a.y));
    SearchAndSort("Search both sides", g.storageSearch, sizeof(g.storageSearch), g.storageSort, b.x - searchX, sortW, S);
    const float top = a.y + std::max(chipH, ImGui::GetFrameHeight() + 4 * S) + 12 * S, bottom = b.y;
    ImGui::PopFont();

    const std::vector<const InventoryItem*> mine = Shown(inv.items, g.filter, g.storageSearch, g.storageSort);
    const std::vector<const InventoryItem*> inside = Shown(box.items, g.filter, g.storageSearch, g.storageSort);
    StorageGrid("##mine", mine, box, true, 0, ImVec2(a.x, top), ImVec2(a.x + sideW, bottom), inv.items.empty() ? "Nothing carried" : "Nothing matches", A, S);
    StorageGrid("##box", inside, box, false, box.maxItems, ImVec2(b.x - sideW, top), ImVec2(b.x, bottom), box.items.empty() ? "The box is empty" : "Nothing matches", A, S);

    // Middle: the item, then moving many at once. These follow the filter and the search,
    // except putting away, which is about the whole bag.
    const float mx = a.x + sideW + gap, mw = b.x - sideW - gap - mx, pad = 16 * S;
    const float bh = ImGui::GetFontSize() + 14 * S, rowGap = 8 * S;
    const float awayH = 2 * pad + f.text->FontSize + f.label->FontSize + bh + 16 * S;
    const float awayY = b.y - 2 * (bh + rowGap) - awayH;
    StorageItem(inv, ImVec2(mx, top), ImVec2(mx + mw, awayY - 12 * S), A, S);

    std::vector<const InventoryItem*> away, loose;
    std::vector<const InventoryItem*> kinds;
    float weight = 0;
    for (const InventoryItem& it : inv.items) {
        if (!BelongsIn(box, it)) continue;
        away.push_back(&it);
        weight += it.weight;
        if (std::none_of(kinds.begin(), kinds.end(), [&](const InventoryItem* k) { return SameKind(*k, it); })) kinds.push_back(&it);
    }
    for (const InventoryItem* it : mine)
        if (it->hotbarSlot < 0 && it->accepted) loose.push_back(it);

    dl->AddRectFilled(ImVec2(mx, awayY), ImVec2(mx + mw, awayY + awayH), Col(Mix(kPanel, kGold, away.empty() ? 0.04f : 0.12f), 0.9f * A), 12 * S);
    char text[64];
    float y = awayY + pad;
    const float cx = mx + pad;
    if (away.empty()) snprintf(text, sizeof(text), "Nothing to put away");
    else snprintf(text, sizeof(text), kinds.size() == 1 ? "%d kind belongs here" : "%d kinds belong here", int(kinds.size()));
    dl->AddText(f.text, f.text->FontSize, ImVec2(cx, y), Col(kWhite, (away.empty() ? 0.75f : 1.0f) * A), text);
    y += f.text->FontSize + 4 * S;
    const float now = s.player.current[kWeightStat];
    if (away.empty()) snprintf(text, sizeof(text), "None of this is in the box yet");
    else snprintf(text, sizeof(text), "Your weight: %.0f to %.0f", now, std::max(0.0f, now - weight));
    dl->AddText(f.label, f.label->FontSize, ImVec2(cx, y), Col(kWhite, 0.68f * A), text);
    y += f.label->FontSize + 12 * S;
    ImGui::SetCursorScreenPos(ImVec2(cx, y));
    ImGui::BeginDisabled(away.empty());
    if (ColorButton("Put away", away.empty() ? Mix(kPanel, kWhite, 0.08f) : kGold, away.empty() ? kWhite : kPanel, mw - 2 * pad, S)) MoveAll(away, true);
    ImGui::EndDisabled();

    const bool some = g.filter != Filter::All || g.storageSearch[0];
    y = b.y - 2 * bh - rowGap;
    ImGui::SetCursorScreenPos(ImVec2(mx, y));
    ImGui::BeginDisabled(loose.empty());
    if (some) snprintf(text, sizeof(text), "Put in what's shown (%d)###put", int(loose.size()));
    else snprintf(text, sizeof(text), "Put all in###put");
    if (ActionButton(text, false, mw, S)) MoveAll(loose, true);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Except what's on your hotbar");
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(ImVec2(mx, y + bh + rowGap));
    ImGui::BeginDisabled(inside.empty());
    if (some) snprintf(text, sizeof(text), "Take what's shown (%d)###take", int(inside.size()));
    else snprintf(text, sizeof(text), "Take all###take");
    if (ActionButton(text, away.empty() && !inside.empty(), mw, S)) MoveAll(inside, false);  // a loot crate: what you're here for
    ImGui::EndDisabled();

    TransferTarget("##put", ImVec2(b.x - sideW, top), ImVec2(b.x, bottom), true, A, S);
    TransferTarget("##take", ImVec2(a.x, top), ImVec2(a.x + sideW, bottom), false, A, S);
    HotbarKeys(inv);
}

// --- Ship page -----------------------------------------------------------------------------

// Sizes the page is laid out with, at scale 1.
constexpr float kShipHead = 62, kShipCard = 138, kShipActions = 84, kShipUpgrade = 92, kShipGap = 14;
constexpr int kShipColumns = 3;

int ShipRows(const state::Ship& ship) { return (int(ship.upgrades.size()) + kShipColumns - 1) / kShipColumns; }

float ShipHeight(const state::Ship& ship, float pad, float S) {
    const int rows = std::max(ShipRows(ship), 1);
    return 2 * pad + ScreenFonts().heading->FontSize +
           (kShipHead + 30 + kShipCard + kShipGap + kShipActions + 26 + 12 + rows * kShipUpgrade + (rows - 1) * kShipGap) * S;
}

void TextAt(ImDrawList* dl, ImFont* font, float x, float y, ImU32 color, const std::string& text) {
    dl->AddText(font, font->FontSize, ImVec2(std::round(x), std::round(y)), color, text.c_str());
}
float TextW(ImFont* font, const std::string& text) { return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0, text.c_str()).x; }
std::string Fit(ImFont* font, std::string text, float maxW) {
    while (text.size() > 3 && TextW(font, text) > maxW) text = text.substr(0, text.size() - 4) + "...";
    return text;
}

void ShipBar(ImDrawList* dl, float x, float y, float w, float frac, Rgb color, float A, float S) {
    const float h = 7 * S;
    frac = std::clamp(frac, 0.0f, 1.0f);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), Col({0, 0, 0}, 0.5f * A), h / 2);
    if (frac > 0.003f) dl->AddRectFilled(ImVec2(x, y), ImVec2(x + std::max(h, w * frac), y + h), Col(color, A), h / 2);
}

// One of the numbers at the top: what it is, how many of how many, a bar and a remark.
struct ShipFact {
    const char *glyph, *label;
    std::string value, of, note;
    float frac;
    Rgb color, noteColor;
};
void DrawShipFact(const ShipFact& c, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = 18 * S, x = a.x + pad, w = b.x - a.x - 2 * pad;
    dl->AddRectFilled(a, b, Col({0, 0, 0}, 0.28f * A), 12 * S);
    float y = a.y + 15 * S;
    Icon(dl, c.glyph, ImVec2(x + 9 * S, y + f.label->FontSize / 2), 18 * S, Col(c.color, 0.95f * A));
    TextAt(dl, f.label, x + 28 * S, y, Col(kWhite, 0.72f * A), c.label);
    y += f.label->FontSize + 8 * S;
    TextAt(dl, f.title, x, y, Col(kWhite, A), c.value);
    if (!c.of.empty()) TextAt(dl, f.text, x + TextW(f.title, c.value) + 7 * S, y + f.title->FontSize - f.text->FontSize - 3 * S, Col(kWhite, 0.6f * A), c.of);
    if (!c.note.empty())
        TextAt(dl, f.label, b.x - pad - TextW(f.label, c.note), y + f.title->FontSize - f.label->FontSize - 3 * S, Col(c.noteColor, A), c.note);
    ShipBar(dl, x, b.y - 24 * S, w, c.frac, c.color, A, S);
}

std::string Counted(int n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }

// What the repair button does now, or why it can't.
std::string RepairNote(const state::Ship& ship, bool& bad) {
    bad = false;
    if (!ship.damaged) return ship.repairing ? "Repairing " + Counted(ship.repairing, "part", "parts") : "Nothing is damaged";
    if (!ship.canRepairAll) return "Only in your own game";
    std::string note = Counted(ship.damaged, "part", "parts") + " damaged";
    const int short_ = ship.damaged - ship.cooling - ship.affordable;
    if (ship.cooling == ship.damaged) return note + ", hit too recently";
    if (short_ > 0) {
        bad = true;
        return ship.affordable ? note + ", materials for " + std::to_string(ship.affordable) : note + ", not enough materials";
    }
    return ship.cooling ? note + ", " + std::to_string(ship.cooling) + " hit too recently" : note;
}

void DrawShip(const state::Ship& ship, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float dt = ImGui::GetIO().DeltaTime, gap = kShipGap * S;
    for (float& v : g.levelFlash) v = std::max(0.0f, v - dt * 1.5f);
    float y = a.y;

    // --- Header: which ship, and its level -------------------------------------------------
    {
        const float h = kShipHead * S, cy = y + h / 2;
        const ImVec2 ia(a.x, y), ib(a.x + h, y + h);
        dl->AddRectFilled(ia, ib, Col(Mix(kPanel, kWater, 0.22f), A), 14 * S);
        Icon(dl, icons::kShip, ImVec2((ia.x + ib.x) / 2, cy), 34 * S, Col(Mix(kWater, kWhite, 0.45f), A));

        const float xpW = 300 * S, rx = b.x - xpW;
        std::string level = "Level " + std::to_string(ship.level), xp;
        char t[64];
        if (ship.xpNext > 0) snprintf(t, sizeof(t), "%.0f / %.0f XP", ship.xp, ship.xpNext);
        else snprintf(t, sizeof(t), "%.0f XP", ship.xp);
        xp = t;
        const float ly = cy - (f.heading->FontSize + 8 * S + 7 * S) / 2;
        TextAt(dl, f.heading, rx, ly, Col(kWhite, A), level);
        TextAt(dl, f.label, b.x - TextW(f.label, xp), ly + (f.heading->FontSize - f.label->FontSize) * 0.8f, Col(kWhite, 0.72f * A), xp);
        ShipBar(dl, rx, ly + f.heading->FontSize + 8 * S, xpW, ship.xpNext > 0 ? ship.xp / ship.xpNext : 1, kXp, A, S);
        float nameEnd = rx - 30 * S;
        if (ship.levelPrice > 0) {  // the next level can be bought
            std::string buy = "Buy level for " + std::to_string(ship.levelPrice) + " gold";
            const float bw = TextW(f.text, buy) + 36 * S, bh = ImGui::GetFontSize() + 14 * S;
            ImGui::SetCursorScreenPos(ImVec2(rx - 28 * S - bw, std::round(cy - bh / 2)));
            ImGui::BeginDisabled(!ship.canPay);
            if (ColorButton((buy + "##level").c_str(), Mix(kPanel, kGold, 0.35f), kWhite, bw, S)) inventory::Request({inventory::Op::ShipBuyLevel, {}});
            ImGui::EndDisabled();
            nameEnd -= bw + 28 * S;
        }

        const float tx = ib.x + 18 * S, ty = cy - (f.title->FontSize + f.label->FontSize + 2 * S) / 2;
        TextAt(dl, f.title, tx, ty, Col(kWhite, A), Fit(f.title, ship.name, nameEnd - tx));
        snprintf(t, sizeof(t), "  \xC2\xB7  Quality %.0f%%", ship.quality * 100);
        TextAt(dl, f.label, tx, ty + f.title->FontSize + 2 * S, Col(kWhite, 0.72f * A), ship.condition + t);
        y += h + 15 * S;
        dl->AddLine(ImVec2(a.x, y), ImVec2(b.x, y), Col(kWhite, 0.07f * A), 1.0f * S);
        y += 15 * S;
    }

    // --- The numbers that matter -------------------------------------------------------------
    {
        const Rgb quiet = Mix(kPanel, kWhite, 0.74f);
        auto damage = [&](int n) { return n ? std::to_string(n) + " damaged" : std::string("All whole"); };
        const float load = ship.cargoMax > 0 ? ship.cargo / ship.cargoMax : 0;
        const int room = int(ship.cargoMax) - int(ship.cargo), berths = ship.crewMax - ship.crew;
        const ShipFact facts[] = {
            {icons::kWeight, "Cargo", std::to_string(int(ship.cargo + 0.5f)), "/ " + std::to_string(int(ship.cargoMax + 0.5f)),
             room >= 0 ? std::to_string(room) + " free" : std::to_string(-room) + " too much", load,
             load >= 1 ? kDanger : load > 0.85f ? kWarn : kXp, room < 0 ? kDanger : quiet},
            {icons::kUsers, "Crew", std::to_string(ship.crew), "/ " + std::to_string(ship.crewMax),
             berths >= 0 ? std::to_string(berths) + " free" : std::to_string(-berths) + " too many",
             ship.crewMax > 0 ? float(ship.crew) / float(ship.crewMax) : 0, berths < 0 ? kDanger : kXp, berths < 0 ? kDanger : quiet},
            {icons::kShield, "Planks", std::to_string(ship.planks), "/ " + std::to_string(ship.plankPlaces), damage(ship.planksDamaged),
             ship.planks ? ship.plankHealth : 0, DurabilityColor(ship.plankHealth), ship.planksDamaged ? kWarn : quiet},
            {icons::kWind, "Sails", std::to_string(ship.sails), "", ship.sails ? damage(ship.sailsDamaged) : "None yet",
             ship.sails ? ship.sailHealth : 0, DurabilityColor(ship.sailHealth), ship.sailsDamaged ? kWarn : quiet},
        };
        constexpr int n = int(std::size(facts));
        const float w = (b.x - a.x - (n - 1) * gap) / n;
        for (int i = 0; i < n; ++i) {
            const float x = a.x + i * (w + gap);
            DrawShipFact(facts[i], ImVec2(x, y), ImVec2(x + w, y + kShipCard * S), A, S);
        }
        y += kShipCard * S + gap;
    }

    // --- Repairing, and the chests on board ----------------------------------------------------
    {
        const float h = kShipActions * S, w = (b.x - a.x - gap) / 2, bw = 178 * S, bh = ImGui::GetFontSize() + 14 * S;
        auto panel = [&](float x, const char* button, bool primary, bool enabled, const std::string& title, const std::string& note, Rgb noteColor) {
            dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), Col({0, 0, 0}, 0.28f * A), 12 * S);
            const float cy = y + h / 2, tx = x + 18 * S, tw = w - bw - 54 * S;
            const float ty = cy - (f.text->FontSize + f.label->FontSize + 3 * S) / 2;
            TextAt(dl, f.text, tx, ty, Col(kWhite, A), Fit(f.text, title, tw));
            TextAt(dl, f.label, tx, ty + f.text->FontSize + 3 * S, Col(noteColor, A), Fit(f.label, note, tw));
            ImGui::SetCursorScreenPos(ImVec2(x + w - bw - 18 * S, std::round(cy - bh / 2)));
            ImGui::BeginDisabled(!enabled);
            const bool clicked = ActionButton(button, primary, bw, S);
            ImGui::EndDisabled();
            return clicked;
        };
        const Rgb quiet = Mix(kPanel, kWhite, 0.74f);

        bool bad = false;
        const std::string state = RepairNote(ship, bad);
        // The materials in short; pointing at the panel lists them against what there is.
        std::string needs;
        for (const state::Ingredient& ing : ship.repairNeeds) needs += (needs.empty() ? "Takes " : ", ") + std::to_string(ing.need) + " " + ing.name;
        if (needs.empty()) needs = ship.damaged ? "Takes nothing" : "Planks, sails and furniture";
        const ImVec2 ra(a.x, y), rb(a.x + w, y + h);
        if (panel(a.x, "Repair all", true, ship.canRepairAll && ship.affordable > 0, state, needs, bad ? kWarn : quiet))
            inventory::Request({inventory::Op::ShipRepairAll, {}});
        if (!ship.repairNeeds.empty() && ImGui::IsMouseHoveringRect(ra, rb) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16 * S, 14 * S));
            ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.98f));
            ImGui::SetNextWindowPos(ImVec2(ra.x, rb.y + 6 * S));
            ImGui::BeginTooltip();
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float tw = 340 * S;
            TextAt(ImGui::GetWindowDrawList(), f.label, at.x, at.y, Col(kWhite, 0.72f * A),
                   ship.fromShipBox ? "From you and the ship's resource box" : "From your inventory");
            const float end = IngredientRows(ImGui::GetWindowDrawList(), ship.repairNeeds, at.x, at.y + f.label->FontSize + 10 * S, tw, A, S);
            ImGui::Dummy(ImVec2(tw, end - at.y - 6 * S));
            ImGui::EndTooltip();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar();
        }

        const int reach = int(std::count_if(ship.boxes.begin(), ship.boxes.end(), [](const state::ShipBox& c) { return c.inReach; }));
        std::string chests = ship.boxes.empty() ? "No chests on board" : Counted(int(ship.boxes.size()), "chest", "chests") + " on board";
        std::string where = ship.boxes.empty() ? "Cargo goes into chests you place" : reach == 0 ? "Too far away: step closer to one" :
                            reach == int(ship.boxes.size()) ? (reach == 1 ? ship.boxes[0].name : "All within reach") : Counted(reach, "is", "are") + " within reach";
        const bool many = ship.boxes.size() > 1;
        const float cx = a.x + w + gap;
        if (panel(cx, many ? "Open cargo..." : "Open cargo", false, reach > 0, chests, where, quiet)) {
            if (many) ImGui::OpenPopup("chests");
            else inventory::Request({inventory::Op::ShipOpenBox, {}, 0});
        }
        ImGui::SetNextWindowPos(ImVec2(cx + w, y + h + 6 * S), ImGuiCond_Always, ImVec2(1, 0));
        const float rowH = 48 * S, listPad = 10 * S, rowsH = float(ship.boxes.size()) * (rowH + ImGui::GetStyle().ItemSpacing.y) + 2 * listPad;
        ImGui::SetNextWindowSize(ImVec2(w, std::min(rowsH, 400 * S)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(listPad, listPad));
        ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(kPanel.r, kPanel.g, kPanel.b, 0.98f));
        if (ImGui::BeginPopup("chests", rowsH <= 400 * S ? ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse : 0)) {
            ImDrawList* pdl = ImGui::GetWindowDrawList();
            const float rowW = ImGui::GetContentRegionAvail().x;
            for (size_t i = 0; i < ship.boxes.size(); ++i) {
                const state::ShipBox& box = ship.boxes[i];
                ImGui::PushID(int(i));
                const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + rowW, p.y + rowH);
                ImGui::BeginDisabled(!box.inReach);
                if (ImGui::InvisibleButton("chest", ImVec2(rowW, rowH))) {
                    inventory::Request({inventory::Op::ShipOpenBox, {}, int(i)});
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered()) pdl->AddRectFilled(p, q, Col(kWhite, 0.09f * A), 8 * S);
                ImGui::EndDisabled();
                const float dim = box.inReach ? 1.0f : 0.5f, cy = p.y + rowH / 2;
                GameIcon(pdl, box.icon, box.name, ImVec2(p.x + 8 * S, cy - 17 * S), ImVec2(p.x + 42 * S, cy + 17 * S), Col(kWhite, dim * A), dim * A);
                std::string count = !box.inReach ? "Too far away" : std::to_string(box.items) + (box.maxItems > 0 ? " / " + std::to_string(box.maxItems) : "") + " slots";
                const float cw = TextW(f.label, count);
                TextAt(pdl, f.text, p.x + 54 * S, CentredTextY(f.text, cy), Col(kWhite, dim * A), Fit(f.text, box.name, rowW - cw - 84 * S));
                TextAt(pdl, f.label, q.x - 12 * S - cw, CentredTextY(f.label, cy), Col(kWhite, 0.72f * A), count);
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        y += h + 26 * S;
    }

    // --- Upgrades --------------------------------------------------------------------------------
    TextAt(dl, f.heading, a.x, y, Col(kWhite, A), "Upgrades");
    {
        const std::string points = ship.points > 0 ? Counted(ship.points, "point", "points") + " to spend" : "No points to spend";
        const ImU32 color = ship.points > 0 ? Col(kGold, A) : Col(kWhite, 0.72f * A);
        const float px = b.x - TextW(f.text, points);
        TextAt(dl, f.text, px, CentredTextY(f.text, y + f.heading->FontSize / 2), color, points);
        if (ship.points > 0) Icon(dl, icons::kStar, ImVec2(px - 18 * S, y + f.heading->FontSize / 2), 18 * S, color);
    }
    y += f.heading->FontSize + 12 * S;
    if (ship.upgrades.empty()) TextAt(dl, f.text, a.x, y + 10 * S, Col(kWhite, 0.72f * A), "This ship can't be upgraded");
    const float w = (b.x - a.x - (kShipColumns - 1) * gap) / kShipColumns, h = kShipUpgrade * S;
    for (size_t i = 0; i < ship.upgrades.size(); ++i) {
        const state::ShipUpgrade& u = ship.upgrades[i];
        const ImVec2 ua(a.x + float(i % kShipColumns) * (w + gap), y + float(i / kShipColumns) * (h + gap)), ub(ua.x + w, ua.y + h);
        float& flash = g.levelFlash[size_t(u.stat)];
        dl->AddRectFilled(ua, ub, Col(Mix({0, 0, 0}, kGold, 0.35f * flash), (0.28f + 0.3f * flash) * A), 12 * S);
        const float cy = (ua.y + ub.y) / 2, icon = 44 * S, r = 19 * S, tx = ua.x + 16 * S + icon + 14 * S;
        GameIcon(dl, u.icon, u.name, ImVec2(ua.x + 16 * S, cy - icon / 2), ImVec2(ua.x + 16 * S + icon, cy + icon / 2), Col(kWhite, 0.95f * A), A);
        const float plusX = ub.x - 16 * S - r, tw = plusX - r - 10 * S - tx;
        const float ty = cy - (f.label->FontSize + f.heading->FontSize + 3 * S) / 2;
        TextAt(dl, f.label, tx, ty, Col(kWhite, 0.8f * A), Fit(f.label, u.name, tw));
        TextAt(dl, f.heading, tx, ty + f.label->FontSize + 3 * S, Col(kWhite, A), u.value);
        // With points to spend and the game refusing this one, it's at its cap.
        const bool maxed = ship.points > 0 && !u.canLevel;
        const std::string gain = maxed ? "maxed" : u.gain;
        TextAt(dl, f.text, tx + TextW(f.heading, u.value) + 12 * S, ty + f.label->FontSize + 3 * S + (f.heading->FontSize - f.text->FontSize) * 0.75f,
               maxed ? Col(kWhite, 0.6f * A) : Col(kXp, A), gain);
        ImGui::PushID(int(i));
        if (PlusButton("plus", ImVec2(plusX, cy), r, ship.points > 0 && u.canLevel, A, S)) {
            inventory::Request({inventory::Op::ShipLevelUp, {}, u.stat});
            flash = 1;
        }
        ImGui::PopID();
    }
}

// --- A tame's or crew member's page --------------------------------------------------------

const StatInfo* InfoFor(int stat) {
    for (const StatInfo& st : kLevelStats)
        if (st.index == stat) return &st;
    return nullptr;
}

// Label and value on a line, a bar under. Returns the height used.
float CreatureMeter(ImDrawList* dl, float x, float y, float w, const char* glyph, const char* label, float now, float max, Rgb c, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    const float cy = y + f.text->FontSize / 2;
    Icon(dl, glyph, ImVec2(x + f.text->FontSize / 2, cy), f.text->FontSize, Col(c, A));
    TextAt(dl, f.text, x + f.text->FontSize + 10 * S, y, Col(kWhite, 0.9f * A), label);
    char value[48];
    snprintf(value, sizeof value, "%.0f / %.0f", now, max);
    TextAt(dl, f.text, x + w - TextW(f.text, value), y, Col(kWhite, 0.9f * A), value);
    ShipBar(dl, x, y + f.text->FontSize + 8 * S, w, max > 0 ? now / max : 0, c, A, S);
    return f.text->FontSize + 8 * S + 7 * S;
}

// The title row: name, what they are and do, the two tabs; level and experience on the right.
void CreatureHeader(const state::Creature& c, float x0, float right, float y, float headH, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float cy = y + headH / 2;
    const std::string name = Fit(f.title, c.name, (right - x0) * 0.4f);
    TextAt(dl, f.title, x0, cy - f.title->FontSize * 0.62f, Col(kWhite, A), name);
    const std::string about = c.kind + " \xC2\xB7 " + c.doing;
    TextAt(dl, f.label, x0, cy + f.title->FontSize * 0.42f, Col(kWhite, 0.6f * A), about);
    const float chipH = std::round(f.text->FontSize + 11 * S);
    ImGui::SetCursorScreenPos(ImVec2(x0 + std::max(TextW(f.title, name), TextW(f.label, about)) + 32 * S, std::round(cy - chipH / 2)));
    if (Chip("About", !g.creatureItems, S, f.text)) g.creatureItems = false;
    if (c.points > 0) {  // a gold dot while there are points to spend
        ImVec2 tr(ImGui::GetItemRectMax().x - 3 * S, ImGui::GetItemRectMin().y + 3 * S);
        dl->AddCircleFilled(tr, 4.5f * S, Col(kGold, (0.7f + 0.3f * Pulse(3)) * A), 16);
    }
    ImGui::SameLine(0, 8 * S);
    if (Chip("Items", g.creatureItems, S, f.text)) g.creatureItems = true;

    // Level and experience
    const float bw = 260 * S, bx = right - bw;
    char level[32], xp[48];
    snprintf(level, sizeof level, "Level %d", c.level);
    TextAt(dl, f.heading, bx, cy - 6 * S - f.heading->FontSize, Col(kWhite, A), level);
    if (c.xpNext > 0) snprintf(xp, sizeof xp, "%.0f / %.0f XP", c.xp, c.xpNext);
    else snprintf(xp, sizeof xp, "%.0f XP", c.xp);
    TextAt(dl, f.label, right - TextW(f.label, xp), cy - 6 * S - f.label->FontSize, Col(kWhite, 0.6f * A), xp);
    ShipBar(dl, bx, cy + 2 * S, bw, c.xpNext > 0 ? c.xp / c.xpNext : 1, kXp, A, S);
    if (c.points > 0) {
        char pts[48];
        snprintf(pts, sizeof pts, c.points == 1 ? "1 point to spend" : "%d points to spend", c.points);
        const float pw = f.label->FontSize + 8 * S + TextW(f.label, pts), px = bx - 28 * S - pw;
        Icon(dl, icons::kStar, ImVec2(px + f.label->FontSize / 2, cy), f.label->FontSize, Col(kGold, A));
        TextAt(dl, f.label, px + f.label->FontSize + 8 * S, cy - f.label->FontSize / 2, Col(kGold, A), pts);
    }
}

// A choice row: a radio dot, the choice and what it means; true when clicked.
bool Choice(const char* id, float x, float y, float w, bool on, const char* name, const char* about, float A, float S, float& h) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    h = f.text->FontSize + f.label->FontSize + 22 * S;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), on ? Col(kXp, 0.14f * A) : Col(kWhite, (hovered ? 0.08f : 0.04f) * A), 10 * S);
    if (on) dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), Col(kXp, 0.6f * A), 10 * S, 0, 1.2f * S);
    const ImVec2 dot(x + 22 * S, y + h / 2);
    dl->AddCircle(dot, 8 * S, Col(on ? kXp : kWhite, (on ? 1 : 0.4f) * A), 24, 1.6f * S);
    if (on) dl->AddCircleFilled(dot, 4.5f * S, Col(kXp, A), 24);
    TextAt(dl, f.text, x + 44 * S, y + 9 * S, Col(kWhite, (on ? 1 : 0.88f) * A), name);
    TextAt(dl, f.label, x + 44 * S, y + h - 9 * S - f.label->FontSize, Col(kWhite, 0.55f * A), about);
    return clicked;
}

void DrawCreature(const state::Creature& c, ImVec2 a, ImVec2 b, float A, float S) {
    const fonts::Set& f = ScreenFonts();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float gap = 40 * S, colW = std::floor((b.x - a.x - 2 * gap) / 3);
    using inventory::Op;

    // 1: how they are, and their levels
    float x = a.x, y = a.y;
    SectionLabel(dl, ImVec2(x, y), "Condition", A);
    y += f.label->FontSize + 12 * S;
    y += CreatureMeter(dl, x, y, colW, icons::kHeart, "Health", c.health, c.healthMax, kHealth, A, S) + 14 * S;
    y += CreatureMeter(dl, x, y, colW, icons::kDrumstick, "Food", c.food, c.foodMax, kFood, A, S) + 14 * S;
    y += CreatureMeter(dl, x, y, colW, icons::kWeight, "Carries", c.weight, c.weightMax, kWeight, A, S) + 28 * S;
    SectionLabel(dl, ImVec2(x, y), "Levels", A);
    y += f.label->FontSize + 10 * S;
    for (const state::CreatureStat& st : c.stats) {
        const StatInfo* info = InfoFor(st.stat);
        const float rh = 46 * S, cy = y + rh / 2;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + colW, y + rh), Col(kWhite, 0.04f * A), 8 * S);
        if (info) Icon(dl, info->glyph, ImVec2(x + 22 * S, cy), f.text->FontSize, Col(info->color, A));
        TextAt(dl, f.text, x + 44 * S, cy - f.text->FontSize / 2, Col(kWhite, 0.9f * A), state::kStatusNames[st.stat]);
        const float r = 13 * S, pcx = x + colW - 12 * S - r;
        char value[32], gain[32];
        if (st.percent) snprintf(value, sizeof value, "%.0f%%", st.value * 100), snprintf(gain, sizeof gain, "+%.1f%%", st.gain * 100);
        else snprintf(value, sizeof value, "%.0f", st.value), snprintf(gain, sizeof gain, st.gain < 10 ? "+%.1f" : "+%.0f", st.gain);
        const float gx = pcx - r - 10 * S - TextW(f.label, gain);
        TextAt(dl, f.label, gx, cy - f.label->FontSize / 2, Col(kGood, (c.points > 0 ? 1 : 0.6f) * A), gain);
        TextAt(dl, f.text, gx - 12 * S - TextW(f.text, value), cy - f.text->FontSize / 2, Col(kWhite, A), value);
        ImGui::PushID(st.stat);
        if (PlusButton("plus", ImVec2(pcx, cy), r, st.canLevel, A, S)) inventory::Request({Op::CreatureLevelUp, {}, st.stat});
        ImGui::PopID();
        y += rh + 6 * S;
    }

    // 2: orders, and wages
    x = a.x + colW + gap, y = a.y;
    SectionLabel(dl, ImVec2(x, y), "Orders", A);
    y += f.label->FontSize + 10 * S;
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    if (Chip("Follow me", c.followingYou, S, f.text) && !c.followingYou) inventory::Request({Op::CreatureOrder, {}, 5});
    ImGui::SameLine(0, 8 * S);
    if (Chip("Stay here", !c.followingYou, S, f.text) && c.followingYou) inventory::Request({Op::CreatureOrder, {}, 6});
    y += std::round(f.text->FontSize + 11 * S) + 20 * S;
    SectionLabel(dl, ImVec2(x, y), "In a fight", A);
    y += f.label->FontSize + 10 * S;
    struct Stance {
        int level;
        const char *name, *about;
    };
    const Stance stances[] = {{0, "Peaceful", "Never fights, not even back"},
                              {1, "Defends", "Fights back when attacked"},
                              {3, "Your target", "Fights what you fight"},
                              {2, "Attacks all", "Attacks any enemy in sight"}};
    for (const Stance& st : stances) {
        float h = 0;
        ImGui::PushID(st.level);
        if (Choice("stance", x, y, colW, c.stance == st.level, st.name, st.about, A, S, h) && c.stance != st.level)
            inventory::Request({Op::CreatureOrder, {}, st.level});  // SetAggression...: the same numbers
        ImGui::PopID();
        y += h + 6 * S;
    }
    if (c.wages) {
        y += 20 * S;
        const float h = f.text->FontSize + f.label->FontSize + 30 * S;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + colW, y + h), Col(c.unpaid ? kWarn : kWhite, (c.unpaid ? 0.12f : 0.045f) * A), 10 * S);
        dl->AddCircleFilled(ImVec2(x + 24 * S, y + 12 * S + f.text->FontSize / 2), 9 * S, Col(kGold, A), 24);
        char wage[64];
        snprintf(wage, sizeof wage, c.wageCoins == 1 ? "Wages: 1 gold coin a day" : "Wages: %d gold coins a day", c.wageCoins);
        TextAt(dl, f.text, x + 42 * S, y + 12 * S, Col(kWhite, 0.95f * A), wage);
        TextAt(dl, f.label, x + 42 * S, y + h - 12 * S - f.label->FontSize, c.unpaid ? Col(kWarn, A) : Col(kWhite, 0.6f * A),
               c.unpaid ? "Unpaid: put gold coins in their pockets (Items)" : "Paid from gold in their pockets or nearby");
    }

    // 3: worn and held
    x = a.x + 2 * (colW + gap), y = a.y;
    SectionLabel(dl, ImVec2(x, y), c.crew ? "Worn and held" : "Saddle and gear", A);
    y += f.label->FontSize + 12 * S;
    const float cell = 60 * S;
    if (c.equipped.empty()) {
        TextAt(dl, f.text, x, y, Col(kWhite, 0.5f * A), c.crew ? "Nothing" : "No saddle");
        y += f.text->FontSize + 16 * S;
    }
    for (const InventoryItem& it : c.equipped) {
        if (y + cell > b.y) break;
        ItemSlot(dl, ImVec2(x, y), ImVec2(x + cell, y + cell), it, false, false, A, S, false);
        TextAt(dl, f.text, x + cell + 14 * S, y + cell / 2 - f.text->FontSize / 2, Col(kWhite, 0.92f * A), Fit(f.text, it.name, colW - cell - 14 * S));
        y += cell + 10 * S;
    }
    y += 16 * S;
    for (const std::string& line : screen_kit::Wrap(f.label, "Their things are on the Items tab, beside yours.", colW)) {
        TextAt(dl, f.label, x, y, Col(kWhite, 0.5f * A), line);
        y += f.label->FontSize + 3 * S;
    }
}

}  // namespace

void Draw(const state::Snapshot& s) {
    const state::Inventory& inv = s.inventory;
    bool open = inv.open && inv.ours;
    float dt = ImGui::GetIO().DeltaTime;
    g.alpha = open ? Approach(g.alpha, 1.0f, 14.0f, dt) : 0.0f;
    g_active = open;
    g_typing = g_overItem = g_captureAll = false;
    const bool ship = inv.ship.open;
    inventory::SetCraftingVisible(open && !inv.remote && g.tab == Tab::Crafting);
    if (!open) return;
    const float S = fonts::Get().scale;
    const fonts::Set& f = ScreenFonts();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                   ImGuiWindowFlags_NoScrollWithMouse;

    const float A = g.alpha;
    g.hovered = {};

    // Geometry: one centred panel, below the hub's tab bar.
    const float pad = 22 * S, gap = 6 * S, cell = 62 * S, colGap = 26 * S;
    const float wornW = 210 * S, detailsW = 300 * S, hotCell = 56 * S, hotGap = 8 * S;
    const bool storage = inv.storage.open;  // two grids side by side: it needs more room
    const float height = ship ? ShipHeight(inv.ship, pad, S) : (storage ? 920 : 880) * S;
    ImVec2 size(std::min(screen.x - 120 * S, (storage ? 1680 : 1320) * S), 0);
    ImVec2 pos(std::round((screen.x - size.x) / 2), 0);
    pos.y = std::round(std::max(110 * S, (screen.y - height) / 2 + 40 * S));
    size.y = std::round(std::min(height, screen.y - pos.y - 50 * S));

    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, A);
    if (!ImGui::Begin("##af_inventory", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleVar(3);
        return;
    }
    ImGui::PushFont(f.text);  // buttons, search boxes and menus too
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetWindowPos(), p1(p0.x + size.x, p0.y + size.y);
    dl->AddRectFilled(p0, p1, Col(kPanel, 0.9f * A), 16 * S);
    dl->AddRect(p0, p1, Col(kWhite, 0.08f * A), 16 * S, 0, 1.0f * S);
    const float x0 = p0.x + pad, right = p1.x - pad;
    float y = p0.y + pad;
    const float midW = 280 * S, sideGap = 24 * S, sideW = std::floor((right - x0 - midW) / 2 - sideGap);  // a storage box's columns

    // --- Header: title, the inventory/crafting switch, item count and weight -------------
    const bool creature = inv.creature.open;
    if (creature && g.creatureKey != inv.creature.key) {  // someone else: start on the page about them
        if (g.creatureKey) g.creatureItems = false;
        g.creatureKey = inv.creature.key;
    }
    if (ship) {
        DrawShip(inv.ship, ImVec2(x0, y), ImVec2(right, p1.y - pad), A, S);
    } else if (creature) {
        const float headH = 56 * S;
        CreatureHeader(inv.creature, x0, right, y, headH, A, S);
        y += headH + 14 * S;
        dl->AddLine(ImVec2(x0, y), ImVec2(right, y), Col(kWhite, 0.07f * A), 1.0f * S);
        y += 18 * S;
        if (g.creatureItems) {  // you and them, with their names over the grids
            const float cy = y + 16 * S;
            StorageHeader(s, x0, x0 + sideW, right - sideW, right, cy, A, S);
            y += 32 * S + 16 * S;
        }
    } else {
        const float headH = 32 * S, chipH = std::round(f.text->FontSize + 11 * S);
        const bool station = inv.station.open;
        const char* title = storage ? "" : station ? inv.station.name.c_str() : g.tab == Tab::Character ? "Character" : g.tab == Tab::Crafting ? "Crafting" : "Inventory";
        dl->AddText(f.title, f.title->FontSize, ImVec2(x0, CentredTextY(f.title, y + headH / 2)),
                    Col(kWhite, A), title);
        if (storage) {
            StorageHeader(s, x0, x0 + sideW, right - sideW, right, y + headH / 2, A, S);
        } else if (!station) {
            // Tabs start at a fixed place, so they don't move when the title changes.
            float tw = f.title->CalcTextSizeA(f.title->FontSize, FLT_MAX, 0, "Character").x;
            ImGui::SetCursorScreenPos(ImVec2(x0 + tw + 28 * S, std::round(y + (headH - chipH) / 2)));
            if (Chip("Items", g.tab == Tab::Items, S, f.text)) g.tab = Tab::Items;
            ImGui::SameLine(0, 8 * S);
            // A dot on the tab while there are points to spend.
            if (Chip("Character", g.tab == Tab::Character, S, f.text)) g.tab = Tab::Character;
            if (s.player.levelUpsAvailable > 0) {  // a gold dot while there are points to spend
                ImVec2 tr(ImGui::GetItemRectMax().x - 3 * S, ImGui::GetItemRectMin().y + 3 * S);
                dl->AddCircleFilled(tr, 4.5f * S, Col(kGold, (0.7f + 0.3f * Pulse(3)) * A), 16);
            }
            ImGui::SameLine(0, 8 * S);
            if (Chip("Crafting", g.tab == Tab::Crafting, S, f.text)) g.tab = Tab::Crafting;
        }

        // The top right is about what's open: a station's slots, or else what you carry.
        // (A shop has no slots.)
        if (station && !inv.station.shop) SlotsBar(dl, int(inv.station.items.size()), inv.station.maxItems, right, y + headH / 2, A, S);
        else if (!station && !storage) WeightBar(dl, s, right, y + headH / 2, A, S);
        y += headH + 14 * S;
        dl->AddLine(ImVec2(x0, y), ImVec2(right, y), Col(kWhite, 0.07f * A), 1.0f * S);
        y += 16 * S;
    }
    const float bodyTop = y;
    if (ship) {
        // all drawn already
    } else if (creature && !g.creatureItems) {
        DrawCreature(inv.creature, ImVec2(x0, bodyTop), ImVec2(right, p1.y - pad), A, S);
    } else if (inv.station.open) {
        DrawStation(s, ImVec2(x0, bodyTop), ImVec2(right, p1.y - pad), A, S);
    } else if (storage) {
        DrawStorage(s, ImVec2(x0, bodyTop), ImVec2(right, p1.y - pad), sideW, sideGap, A, S);
    } else if (g.tab == Tab::Character) {
        DrawCharacter(s, ImVec2(x0, bodyTop), ImVec2(right, p1.y - pad), A, S);
    } else if (g.tab == Tab::Crafting) {
        DrawCrafting(s, ImVec2(x0, bodyTop), ImVec2(right, p1.y - pad), 340 * S, colGap, A, S);
    } else {
        const float hotY = p1.y - pad - hotCell;
        const float bodyBottom = hotY - 22 * S - f.label->FontSize;

        // --- Left: worn gear, one row per body slot -------------------------------------------
        {
            float wy = bodyTop;
            SectionLabel(dl, ImVec2(x0, wy), "Worn", A);
            wy += f.label->FontSize + 8 * S;
            const float slot = 56 * S, rowGap = 8 * S;
            const ImGuiPayload* dragging = ImGui::GetDragDropPayload();
            const Payload* dragged = dragging && dragging->IsDataType(kPayload) ? static_cast<const Payload*>(dragging->Data) : nullptr;
            for (int i = 0; i < int(std::size(kWorn)); ++i) {
                ImVec2 a(x0, wy + i * (slot + rowGap)), b(a.x + slot, a.y + slot);
                const InventoryItem* worn = nullptr;
                for (const InventoryItem& it : inv.equipped)
                    if (it.equipSlot == kWorn[i].slot) worn = &it;
                ImGui::PushID(100 + i);
                bool hovered = SlotInput("worn", a, ImVec2(x0 + wornW, b.y), worn, S);
                bool targeted = false;
                if (const Payload* p = AcceptPayload(targeted))
                    if (!p->equipped && p->slot == kWorn[i].slot) inventory::Request({inventory::Op::Equip, p->id});
                bool fits = dragged && !dragged->equipped && dragged->slot == kWorn[i].slot;
                if (worn) ItemSlot(dl, a, b, *worn, hovered, g.selected == worn->id, A, S, false);
                else EmptySlot(dl, a, b, nullptr, fits, A, S);
                if (worn && fits) dl->AddRect(a, b, Col(kXp, 0.9f * A), 8 * S, 0, 2.0f * S);
                // Its name beside it, under the body part.
                float tx = b.x + 12 * S;
                dl->AddText(f.label, f.label->FontSize, ImVec2(tx, a.y + 8 * S), Col(kWhite, 0.58f * A), kWorn[i].label);
                if (worn) {
                    std::string name = worn->name;
                    float maxW = x0 + wornW - tx;
                    while (name.size() > 3 && f.text->CalcTextSizeA(f.text->FontSize, FLT_MAX, 0, name.c_str()).x > maxW)
                        name = name.substr(0, name.size() - 4) + "...";
                    dl->AddText(f.text, f.text->FontSize, ImVec2(tx, a.y + 9 * S + f.label->FontSize), Col(kWhite, 0.92f * A),
                                name.c_str());
                }
                ImGui::PopID();
            }
        }

        // --- Middle: filters, search, sort and the grid ---------------------------------------
        const float gx0 = x0 + wornW + colGap, gx1 = right - detailsW - colGap;
        {
            float my = bodyTop;
            ImGui::PushFont(f.label);
            float cx = gx0;
            for (int i = 0; i < int(Filter::Count); ++i) {
                float w = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, kFilterNames[i]).x + std::round(f.label->FontSize * 1.5f);  // Chip's width
                if (cx > gx0 && cx + w > gx1) {  // wrap
                    cx = gx0;
                    my += std::round(f.label->FontSize + 11 * S) + 6 * S;
                }
                ImGui::SetCursorScreenPos(ImVec2(cx, my));
                if (Chip(kFilterNames[i], g.filter == Filter(i), S)) g.filter = Filter(i);
                cx += w + 6 * S;
            }
            my += std::round(f.label->FontSize + 11 * S) + 10 * S;
            ImGui::SetCursorScreenPos(ImVec2(gx0, my));
            SearchAndSort("Search", g.search, sizeof(g.search), g.sort, gx1 - gx0, 120 * S, S);
            ImGui::PopFont();
            my += ImGui::GetFrameHeight() + 12 * S;

            const std::vector<const InventoryItem*> shown = Shown(inv.items, g.filter, g.search, g.sort);
            const float gridW = gx1 - gx0 - 10 * S;  // room for the scrollbar
            const int cols = std::max(3, int((gridW + gap) / (cell + gap)));
            const float c = std::floor((gridW - (cols - 1) * gap) / cols);
            ImGui::SetCursorScreenPos(ImVec2(gx0, my));
            ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6 * S);
            ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
            ImGui::BeginChild("##grid", ImVec2(gx1 - gx0, std::max(c, bodyBottom - my)), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoBackground);
            ImDrawList* gdl = ImGui::GetWindowDrawList();
            ImVec2 g0 = ImGui::GetCursorScreenPos();
            int rows = (int(shown.size()) + cols - 1) / cols;
            for (size_t i = 0; i < shown.size(); ++i) {
                const InventoryItem& it = *shown[i];
                int col = int(i) % cols, row = int(i) / cols;
                ImVec2 a(g0.x + col * (c + gap), g0.y + row * (c + gap)), b(a.x + c, a.y + c);
                ImGui::PushID(int(i));
                bool hovered = SlotInput("item", a, b, &it, S);
                ItemSlot(gdl, a, b, it, hovered, g.selected == it.id, A, S);
                ImGui::PopID();
            }
            if (shown.empty()) {
                const char* msg = inv.items.empty() ? "Nothing carried" : "Nothing matches";
                ImVec2 ts = f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, msg);
                gdl->AddText(f.label, f.label->FontSize, ImVec2(g0.x + (gridW - ts.x) / 2, g0.y + 30 * S), Col(kWhite, 0.58f * A), msg);
            }
            ImGui::SetCursorScreenPos(g0);
            ImGui::Dummy(ImVec2(gridW, std::max(1.0f, rows * (c + gap))));
            ImGui::EndChild();
            bool targeted = false;  // dropping something worn on the grid takes it off
            if (const Payload* p = AcceptPayload(targeted))
                if (p->equipped) inventory::Request({inventory::Op::Unequip, p->id});
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor();
        }

        // --- Bottom: the hotbar, centred ---------------------------------------------------------
        {
            float hw = state::kHotbarSlots * hotCell + (state::kHotbarSlots - 1) * hotGap;
            float hx = std::round((p0.x + p1.x - hw) / 2);
            dl->AddLine(ImVec2(x0, hotY - 14 * S - f.label->FontSize), ImVec2(right, hotY - 14 * S - f.label->FontSize),
                        Col(kWhite, 0.07f * A), 1.0f * S);
            SectionLabel(dl, ImVec2(hx, hotY - f.label->FontSize - 6 * S), "Hotbar", A);
            std::array<const InventoryItem*, state::kHotbarSlots> slots{};
            for (const InventoryItem& it : inv.items)
                if (it.hotbarSlot >= 0 && it.hotbarSlot < state::kHotbarSlots) slots[it.hotbarSlot] = &it;
            const ImGuiPayload* dragging = ImGui::GetDragDropPayload();
            const InventoryItem* dragged =
                dragging && dragging->IsDataType(kPayload) ? Find(inv, static_cast<const Payload*>(dragging->Data)->id) : nullptr;
            if (dragged && dragged->equipped) dragged = nullptr;
            if (dragged) {  // say so if it can't go everywhere
                if (std::string why = HotbarLimit(*dragged); !why.empty()) {
                    float lx = hx + f.label->CalcTextSizeA(f.label->FontSize, FLT_MAX, 0, "Hotbar").x + 14 * S;
                    dl->AddText(f.label, f.label->FontSize, ImVec2(lx, hotY - f.label->FontSize - 6 * S), Col(kWarn, A), why.c_str());
                }
            }
            for (int i = 0; i < state::kHotbarSlots; ++i) {
                ImVec2 a(hx + i * (hotCell + hotGap), hotY), b(a.x + hotCell, a.y + hotCell);
                ImGui::PushID(200 + i);
                bool hovered = SlotInput("hot", a, b, slots[i], S);
                bool targeted = false;
                const bool canDrop = dragged && ((dragged->hotbarSlots >> i) & 1);
                if (const Payload* p = AcceptPayload(targeted)) {
                    const InventoryItem* item = Find(inv, p->id);
                    if (item && !item->equipped && ((item->hotbarSlots >> i) & 1))
                        inventory::Request({inventory::Op::SetHotbar, p->id, i});
                }
                if (slots[i]) ItemSlot(dl, a, b, *slots[i], hovered, g.selected == slots[i]->id, A, S, false);
                else EmptySlot(dl, a, b, nullptr, canDrop, A, S);
                if (slots[i] && targeted && canDrop) dl->AddRect(a, b, Col(kXp, 0.9f * A), 8 * S, 0, 2.0f * S);
                if (targeted && dragged && !canDrop) dl->AddRect(a, b, Col(kDanger, 0.9f * A), 8 * S, 0, 2.0f * S);
                char k[4];
                snprintf(k, sizeof(k), "%d", (i + 1) % 10);
                ShadowText(dl, f.label, ImVec2(a.x + 5 * S, a.y + 2 * S), Col(kWhite, 0.5f * A), A, k);
                ImGui::PopID();
            }
        }

        // --- Right: details of the item under the cursor, else the selected one ------------------
        {
            const InventoryItem* it = Find(inv, g.hovered);
            if (!it) it = Find(inv, g.selected);
            Details(it, ImVec2(right - detailsW, bodyTop), ImVec2(right, bodyBottom), A, S);
        }

        HotbarKeys(inv);
    }

    // For the window procedure.
    g_x0 = p0.x;
    g_y0 = p0.y;
    g_x1 = p1.x;
    g_y1 = p1.y;
    g_overItem = g.hovered.Valid();
    g_captureAll = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId) || ImGui::IsAnyItemActive() ||
                   ImGui::GetDragDropPayload() != nullptr;

    ImGui::PopFont();
    ImGui::End();
    ImGui::PopStyleVar(3);
}

bool Active() { return g_active; }

void ShowCharacter() { g.tab = Tab::Character; }

void ShowCrafting() { g.tab = Tab::Crafting; }

void ShowStationInventory() { g.stationBag = true; }
void ShowCreatureItems() { g.creatureItems = true; g.creatureKey = nullptr; }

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
