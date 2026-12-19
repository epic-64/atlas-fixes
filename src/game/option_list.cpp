#include "game/option_list.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace af::options {
namespace {

constexpr float kNone = std::numeric_limits<float>::quiet_NaN();

}  // namespace

const char* CategoryName(Category c) {
    switch (c) {
        case Category::Display: return "Display";
        case Category::Graphics: return "Graphics";
        case Category::Sound: return "Sound";
        case Category::Mouse: return "Mouse and combat";
        case Category::Keys: return "Keys";
        case Category::Gamepad: return "Gamepad";
        case Category::Camera: return "Camera";
        case Category::Hud: return "HUD and names";
        case Category::Chat: return "Chat and messages";
        case Category::Mod: return "atlas-fixes";
        default: return "";
    }
}

// clang-format off
const std::vector<Option>& All() {
    static const std::vector<Option> list = {
        {Category::Display, Kind::Choice, Store::Widget, "Resolution", "Higher is sharper and slower. Your screen's own size looks best.", "ResolutionsComboBox", 0, 0, kNone, Unit::Count, nullptr, nullptr},
        {Category::Display, Kind::Choice, Store::Widget, "Window", "A borderless window fills the screen too, and lets you switch to other programs quickly.", "WindowModeComboBox", 0, 0, kNone, Unit::Count, nullptr, "Full screen|Borderless|Window"},
        {Category::Display, Kind::Switch, Store::OnOff, "V-sync", "Stops the picture from tearing. The frame rate can't go above your screen's.", "VSyncModeComboBox", 0, 1, 0, Unit::X, nullptr, nullptr},
        {Category::Display, Kind::Slider, Store::Widget, "Brightness", "You see it change right away.", "GammaCorrectionSlider", 0, 100, 50, Unit::Percent, nullptr, nullptr, false, 1},
        {Category::Display, Kind::Switch, Store::Widget, "HDR", "For screens that can show it. Needs a restart of the game.", "EnableHDRCheckBox", 0, 1, 0, Unit::X, nullptr, nullptr},
        {Category::Display, Kind::Slider, Store::Box, "First extra brightness", "A key switches to it where the world allows it. See \"Extra brightness 1\" under Keys.", "Gamma1Editbox", 0.5f, 5.0f, 2.2f, Unit::X, "Extra brightness", nullptr},
        {Category::Display, Kind::Slider, Store::Box, "Second extra brightness", "The same for a second key.", "Gamma2Editbox", 0.5f, 5.0f, 3.0f, Unit::X, "Extra brightness", nullptr},
        {Category::Graphics, Kind::Choice, Store::Widget, "Overall quality", "Sets most of what's below at once.", "GraphicsQualityComboBox", 0, 0, kNone, Unit::Count, nullptr, "Low|Medium|High|Epic|Custom"},
        {Category::Graphics, Kind::Choice, Store::Widget, "Shadows", "How sharp shadows are and how far away they're drawn.", "ShadowsComboBox", 0, 0, 2, Unit::Count, "What you notice most", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Choice, Store::Widget, "View distance", "How far away trees, rocks and buildings are drawn.", "ViewDistanceComboBox", 0, 0, 2, Unit::Count, "What you notice most", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Textures", "How sharp surfaces are. Uses video memory.", "TexturesComboBox", 0, 0, 3, Unit::Count, "What you notice most", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Edge smoothing", "Takes the jagged look off edges.", "AntiAliasingComboBox", 0, 0, 3, Unit::Count, "What you notice most", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Picture effects", "Depth of field, glow and other effects added to the finished picture.", "PostProcessingComboBox", 0, 0, 3, Unit::Count, "What you notice most", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Slider, Store::Widget, "Render scale", "How big the picture is drawn before it's fitted to the resolution. Lower is faster and blurrier.", "ResolutionScaleSlider", 0, 100, 90, Unit::Percent, "What you notice most", nullptr, true, 25},
        {Category::Graphics, Kind::Slider, Store::Widget, "Sky and clouds", "How detailed the clouds are.", "TrueSkyQualitySlider", 0, 100, 100, Unit::Percent, "What you notice most", nullptr, true},
        {Category::Graphics, Kind::Slider, Store::Widget, "Object detail", "How detailed things stay as they get further away.", "LODScalarSlider", 0, 100, 100, Unit::Percent, "What you notice most", nullptr, true},
        {Category::Graphics, Kind::Slider, Store::Widget, "Ship distance", "How far away ships are drawn in full.", "ShipDrawDistanceMultiplierSlider", 0, 100, 65, Unit::Percent, "What you notice most", nullptr},
        {Category::Graphics, Kind::Slider, Store::Widget, "Amount of grass", "How thick the ground cover is.", "GroundClutterDensitySlider", 0, 100, 100, Unit::Percent, "Grass and plants", nullptr, true},
        {Category::Graphics, Kind::Slider, Store::Widget, "Grass distance", "How far away the ground cover is drawn. 100% is the normal distance.", "GroundClutterDistanceSlider", 0, 200, 100, Unit::Percent, "Grass and plants", nullptr, true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Terrain shadows", "Shadows that hills and mountains cast.", "TerrainShadowComboBox", 0, 0, 1, Unit::Count, "Light and shadow", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Ambient light", "How well light from the surroundings is worked out.", "IBLQualityComboBox", 0, 0, 2, Unit::Count, "Light and shadow", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Soft shading in corners", "Darkens creases and corners, for more depth.", "SSAOCheckbox", 0, 1, 1, Unit::X, "Light and shadow", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Distant shadows", "Soft shadows far away, past the sharp ones.", "DistanceFieldShadowingCheckbox", 0, 1, 1, Unit::X, "Light and shadow", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Light glow", "Bright lights spill over into what's around them.", "DisableBloomCheckbox", 0, 1, 1, Unit::X, "Light and shadow", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Sun rays", "Beams of light through trees and sails.", "DisableLightShaftsCheckbox", 0, 1, 1, Unit::X, "Light and shadow", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Mirror reflections", "Sharp reflections on flat surfaces. Slow.", "EnablePlanarReflectionsCheckbox", 0, 1, 0, Unit::X, "Light and shadow", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Motion blur", "Blurs the picture when you turn quickly.", "MotionBlurCheckbox", 0, 1, 0, Unit::X, "The look of the picture", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Film grain", "A fine noise over the picture, as in old films.", "FilmGrainCheckbox", 0, 1, 0, Unit::X, "The look of the picture", nullptr},
        {Category::Graphics, Kind::Switch, Store::Widget, "Colour grading", "Tints the picture to suit the place and the time of day.", "EnableColorGradingCheckbox", 0, 1, 1, Unit::X, "The look of the picture", nullptr},
        {Category::Graphics, Kind::Switch, Store::Widget, "Detailed graphics", "The game's extra detail, as a whole.", "DetailGraphicsCheckbox", 0, 1, 1, Unit::X, "Detail", nullptr},
        {Category::Graphics, Kind::Switch, Store::Widget, "Detailed fire and smoke", "Needs a restart of the game.", "HighQualityVFXCheckbox", 0, 1, 1, Unit::X, "Detail", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Sea spray", "Drops flying off the waves.", "OceanSprayCheckbox", 0, 1, 0, Unit::X, "Detail", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Sharp slanted surfaces", "Keeps ground and planks sharp when you see them at an angle.", "HighQualityAnisotropicFilteringCheckbox", 0, 1, 1, Unit::X, "Detail", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Detailed models far away", "Swaps in simpler models later.", "HighQualityLODsCheckbox", 0, 1, 0, Unit::X, "Detail", nullptr, true},
        {Category::Graphics, Kind::Choice, Store::Widget, "Islands kept loaded", "How much of the world around you stays in memory.", "WorldTileBufferComboBox", 0, 0, 3, Unit::Count, "Loading and animation", "Low|Medium|High|Epic", true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Load islands from further away", "Uses more memory.", "ExtraLevelStreamingDistanceCheckbox", 0, 1, 0, Unit::X, "Loading and animation", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Simple islands far away", "Distant land loads in a simpler form.", "UseLowQualityFarLevelStreamingCheckbox", 0, 1, 0, Unit::X, "Loading and animation", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Fewer animation steps far away", "Distant creatures move less smoothly. Faster.", "AllowAnimationStaggeringCheckbox", 0, 1, 1, Unit::X, "Loading and animation", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Simple animations", "Everyone moves less smoothly. Faster.", "LowQualityAnimationsCheckbox", 0, 1, 0, Unit::X, "Loading and animation", nullptr, true},
        {Category::Graphics, Kind::Switch, Store::Widget, "Simple movement far away", "Distant characters take shortcuts in how they walk. Faster.", "SimpleDistanceMovementCheckbox", 0, 1, 0, Unit::X, "Loading and animation", nullptr},
        {Category::Sound, Kind::Slider, Store::Widget, "Everything", "All sound together.", "AudioVolumeSlider", 0, 100, 100, Unit::Percent, nullptr, nullptr},
        {Category::Sound, Kind::Slider, Store::Widget, "Music", "", "MusicVolumeSlider", 0, 100, 100, Unit::Percent, nullptr, nullptr},
        {Category::Sound, Kind::Slider, Store::Widget, "Effects", "Footsteps, weapons, creatures, cannons.", "SFXVolumeSlider", 0, 100, 100, Unit::Percent, nullptr, nullptr},
        {Category::Sound, Kind::Slider, Store::Widget, "Surroundings", "Wind, waves and birds.", "AmbientSoundVolumeSlider", 0, 100, 100, Unit::Percent, nullptr, nullptr},
        {Category::Sound, Kind::Slider, Store::Widget, "Voices", "Other players talking. Can go louder than normal.", "VoiceVolumeSlider", 0, 200, 100, Unit::Percent, nullptr, nullptr},
        {Category::Sound, Kind::Switch, Store::Inverted, "Menu music", "", "DisableMenuMusicCheckbox", 0, 1, 1, Unit::X, "Single sounds", nullptr},
        {Category::Sound, Kind::Switch, Store::Widget, "Opening an inventory", "", "InventoryAccessSoundCheckbox", 0, 1, 1, Unit::X, "Single sounds", nullptr},
        {Category::Sound, Kind::Switch, Store::Widget, "Crafting", "", "InventoryCraftingSoundCheckbox", 0, 1, 1, Unit::X, "Single sounds", nullptr},
        {Category::Sound, Kind::Switch, Store::Widget, "Choosing on an action wheel", "", "PlayActionWheelClickSoundCheckbox", 0, 1, 1, Unit::X, "Single sounds", nullptr},
        {Category::Mouse, Kind::Slider, Store::Widget, "Turning speed", "How far you turn when you move the mouse sideways.", "LookLeftRightSensitivitySlider", 0.2f, 3.2f, 1.0f, Unit::X, nullptr, nullptr},
        {Category::Mouse, Kind::Slider, Store::Widget, "Looking up and down speed", "", "LookUpDownSensitivitySlider", 0.2f, 3.2f, 1.0f, Unit::X, nullptr, nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Invert up and down", "Pushing the mouse away looks down.", "InvertMouseYCheckBox", 0, 1, 0, Unit::X, nullptr, nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Lock on by itself", "Attacking locks onto the enemy in front of you.", "LockOnAttackAutoLockCheckBox", 0, 1, 1, Unit::X, "Fighting hand to hand", nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Move on to the next enemy", "When the one you're locked onto is gone.", "LockOnAutoFindNewTargetTargetCheckBox", 0, 1, 1, Unit::X, "Fighting hand to hand", nullptr},
        {Category::Mouse, Kind::Slider, Store::Widget, "Pull towards the enemy", "How strongly your attacks turn to the enemy.", "AttackAimMagnetismSlider", 0, 100, 100, Unit::Percent, "Fighting hand to hand", nullptr},
        {Category::Mouse, Kind::Switch, Store::Inverted, "Show the lock", "A mark on the enemy you're locked onto.", "HideLockOnIndicatorCheckbox", 0, 1, 1, Unit::X, "Fighting hand to hand", nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Crosshair", "", "AllowCrosshairCheckbox", 0, 1, 1, Unit::X, "Aiming", nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Hit markers", "A small cross when you hit something.", "AllowHitMarkersCheckbox", 0, 1, 1, Unit::X, "Aiming", nullptr},
        {Category::Mouse, Kind::Switch, Store::Widget, "Damage numbers", "They float up from what you hit.", "ShowFloatingDamageTextCheckBox", 0, 1, 1, Unit::X, "Aiming", nullptr},
        {Category::Camera, Kind::Slider, Store::Widget, "Field of view", "How much you see to the sides. 100% is normal.", "FOVSlider", 75, 125, 100, Unit::Percent, nullptr, nullptr},
        {Category::Camera, Kind::Slider, Store::Widget, "Camera shake", "How much hits and explosions shake the picture.", "CameraShakeScaleSlider", 0, 100, 65, Unit::Percent, nullptr, nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Head bobbing", "The picture moves with your steps.", "CameraBobCheckbox", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Camera moves with your blows", "In first person.", "MeleeCameraSwingAnimsCheckbox", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Ride in first person", "", "FirstPersonRidingCheckbox", 0, 1, 0, Unit::X, "First and third person", nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Fight in third person", "Changes over when you go into combat mode.", "CombatModeForceThirdPersonCheckbox", 0, 1, 0, Unit::X, "First and third person", nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Camera over the shoulder", "Puts you to one side of the picture in third person.", "ForceTPVCameraOffsetCheckbox", 0, 1, 0, Unit::X, "First and third person", nullptr},
        {Category::Camera, Kind::Switch, Store::Inverted, "Smooth third person camera", "The camera follows you softly.", "DisableTPVCameraInterpolationCheckbox", 0, 1, 1, Unit::X, "First and third person", nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Blood on the screen", "When you're hurt.", "EnableBloodEffectsCheckbox", 0, 1, 1, Unit::X, "What you go through", nullptr},
        {Category::Camera, Kind::Switch, Store::Widget, "Dizziness", "The picture swims when you're about to pass out.", "DisableTorporEffectCheckbox", 0, 1, 1, Unit::X, "What you go through", nullptr},
        {Category::Hud, Kind::Slider, Store::Widget, "Size of the game's menus", "And of what's left of its HUD.", "UIScalingSlider", 50, 100, 100, Unit::Percent, nullptr, nullptr},
        {Category::Hud, Kind::Slider, Store::Widget, "Size of item slots", "In the game's own hotbar and lists.", "UIQuickbarScalingSlider", 50, 100, 65, Unit::Percent, nullptr, nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Names over heads", "All of them together.", "FloatingNamesCheckbox", 0, 1, 1, Unit::X, "Names and health", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Names of players", "", "HideFloatingPlayerNamesCheckbox", 0, 1, 1, Unit::X, "Names and health", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Names of your crew", "", "HideCrewNamePlatesCheckbox", 0, 1, 0, Unit::X, "Names and health", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Health bars", "", "HealthbarsVisibilityCheckbox", 0, 1, 1, Unit::X, "Names and health", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Island names", "When you reach an island.", "HUDHideIslandInfoCheckbox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Ship information", "The game's own: your ship's planks, sails and speed.", "HUDHideShipInfoCheckBox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "What you're looking at", "Name and health of the thing in front of you.", "HUDHideObjectTargetInfoCheckBox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Small map at the sextant", "Shows where you are while its effect lasts.", "ShowSextantMapCheckbox", 0, 1, 0, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Your ship on the map", "An arrow for the way it's heading.", "ShipDirectionMarkerCheckBox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Extra information stays on", "Press its key once, instead of holding it.", "ToggleExtendedHUDInfoCheckbox", 0, 1, 0, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "World's name and version", "", "HideServerInfoCheckbox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "World information box", "", "HideServerInfoBoxCheckbox", 0, 1, 1, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Temperature in Fahrenheit", "", "TemperatureFCheckbox", 0, 1, 0, Unit::X, "On the screen", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Coloured item names", "By how good the item is.", "ColorizedItemNamesCheckbox", 0, 1, 1, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Item names by a quick press", "A tap of the key shows or hides them.", "QuickToggleItemNamesCheckbox", 0, 1, 1, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Item tips right away", "Without waiting a moment.", "NoTooltipDelayCheckbox", 0, 1, 0, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Menus slide and fade", "", "DisableMenuTransitionsCheckbox", 0, 1, 1, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Item selector button", "For the gamepad.", "HideGamepadItemSelectionModifierCheckbox", 0, 1, 1, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Start with the basic items", "New characters begin with them.", "DefaultCharacterItemsCheckbox", 0, 1, 1, Unit::X, "Items and menus", nullptr},
        {Category::Hud, Kind::Switch, Store::Widget, "Tutorial hints", "The game's tips while you play.", "TutorialHintsCheckbox", 0, 1, 1, Unit::X, "Help", nullptr},
        {Category::Hud, Kind::Switch, Store::Inverted, "Tutorial button", "In the game's menus.", "HideGamepediaCheckbox", 0, 1, 1, Unit::X, "Help", nullptr},
        {Category::Hud, Kind::Action, Store::Widget, "Show all tutorials again", "As if you'd never seen them.", "ResetTutorialsButton", 0, 0, kNone, Unit::X, "Help", nullptr, false, -1, "Show again"},
        {Category::Chat, Kind::Switch, Store::Widget, "Chat box", "", "ShowChatCheckbox", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Speech bubbles", "What players say appears over their heads.", "ChatBubblesCheckbox", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Steam names in the chat", "", "ChatShowSteamNameCheckbox", 0, 1, 0, Unit::X, nullptr, nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Company names in the chat", "", "ChatShowTribeNameCheckbox", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Press once to talk", "Instead of holding the key.", "ToggleToTalkCheckBox", 0, 1, 0, Unit::X, "Talking", nullptr},
        {Category::Chat, Kind::Switch, Store::Inverted, "Show who's talking", "", "HUDHideTalkingIconCheckBox", 0, 1, 1, Unit::X, "Talking", nullptr},
        {Category::Chat, Kind::Switch, Store::Inverted, "Game messages", "Such as a ship sinking or a creature dying.", "HUDHideGameplayNotificationsCheckBox", 0, 1, 1, Unit::X, "Messages", nullptr},
        {Category::Chat, Kind::Switch, Store::Inverted, "Items you get and lose", "The game's own list.", "HUDHideItemNotificationsCheckBox", 0, 1, 1, Unit::X, "Messages", nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "How you're doing", "Such as being hungry or cold.", "StatusNotificationMessagesCheckbox", 0, 1, 1, Unit::X, "Messages", nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Players who join and leave", "", "JoinNotificationsCheckbox", 0, 1, 0, Unit::X, "Messages", nullptr},
        {Category::Chat, Kind::Switch, Store::Widget, "Entering a company's land", "", "HideCompanyTerritoryMessageCheckbox", 0, 1, 1, Unit::X, "Messages", nullptr},
        {Category::Chat, Kind::Choice, Store::Widget, "Internet speed", "How much the game may send and receive.", "ClientNetSpeedComboBox", 0, 0, 3, Unit::Count, "Playing online", nullptr},
        {Category::Chat, Kind::Choice, Store::Widget, "Movement updates", "How closely ships and loose things follow the server.", "RBSyncSettingComboBox", 0, 0, 3, Unit::Count, "Playing online", "Lowest|Low|Medium|High|Highest"},
        {Category::Chat, Kind::Switch, Store::Widget, "Streaming mode", "Hides what would tell viewers where you are.", "EnableStreamStealthModeCheckbox", 0, 1, 0, Unit::X, "Playing online", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "HUD size", "", "hud:size", 70, 200, 130, Unit::Percent, nullptr, nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "HUD in one row", "Health, needs and effects side by side, instead of in two rows.", "hud:singleRow", 0, 1, 1, Unit::X, nullptr, nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Our own style for prompts and names", "", "text:restyle", 0, 1, 0, Unit::X, "Text in the world", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Size of the game's text", "When it's not in our style.", "text:gameScale", 0.6f, 1.0f, 0.85f, Unit::Share, "Text in the world", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Hide building information", "Name, health and pickup timer of what you look at.", "text:hideStructureInfo", 0, 1, 1, Unit::X, "Text in the world", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Area name only on arrival", "The discovery area, top right, for a few seconds when you get there, instead of all the time.", "text:areaNameBriefly", 0, 1, 1, Unit::X, "Text in the world", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Hide the ship's information box", "When you look at a ship.", "text:hideShipInfo", 0, 1, 1, Unit::X, "Text in the world", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Show the repair window from", "When you look at something with this much durability left, or less. 100% shows it at any damage, 0% never.", "text:repairFrom", 0, 100, 75, Unit::Percent, "Text in the world", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Wild creatures of even strength", "Each kind always has its usual level. For new creatures only.", "gameplay:fixedWildLevels", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Free camera outside combat", "You face where you walk, and the camera turns around you.", "gameplay:freeCamera", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Camera sways with the ship", "How much of its rocking you take on while aboard. 0 keeps the view level.", "gameplay:shipSway", 0, 100, 50, Unit::Percent, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Skeleton camps on the islands", "A few small camps of the Army of the Damned on each island, weak skeletons that drop gold. A camp you've cleared stays empty for an hour.", "skeletons:enabled", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Climb the rigging", "Up the nets of a small mast, to its crow's nest.", "gameplay:climbRigging", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Nobody gets left behind", "Sailors who follow you and fall behind or get stuck turn up behind you, and come aboard when you do.", "crew:stayTogether", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Companions don't die", "Sailors who follow you are knocked out instead, and wake up on your ship, weak, to rest for 5 minutes.", "crew:knockedOut", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "The crew climbs after you", "When you climb a wall with picks, sailors who follow you climb it too, one behind the other.", "crew:climbAfterYou", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Ship menus only at bow and stern", "The anchor at the stern, the ship's details at the bow. With a repair hammer in hand, every part has its menu.", "gameplay:shipSpots", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Filling meals", "How many times the game's food and vitamins you get from what you eat. The extra vitamins stop where they're in balance.", "gameplay:foodTimes", 1, 10, 6, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Cheaper building", "Walls, ceilings, floors, roofs, pillars, doors, gates, stairs and the like take fewer materials.", "gameplay:cheapBuilding", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Cost of building pieces", "How much of the game's cost is left, with cheaper building on. Every material takes at least 1.", "gameplay:buildingCost", 10, 100, 30, Unit::Percent, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Gather with a weapon in hand", "Pick berries and the like without putting it away.", "gameplay:harvestWithWeapon", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Repair anywhere", "Tools, weapons and armour you carry, without a crafting station. The materials stay the same.", "gameplay:repairAnywhere", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Hotbar keys work at once", "Weapons and tools are taken in hand as you press the key. The game waits for you to let go, and ignores presses over 0.3 seconds.", "gameplay:hotkeys", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "No wait on the hotbar", "Use an item as soon as you put it on the hotbar. The game makes you wait a few seconds first.", "gameplay:noSlotWait", 0, 1, 1, Unit::X, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Knockback when you're hit", "How much of the game's push is left. Below 100 a hit doesn't throw you off your feet.", "combat:knockbackYou", 0, 100, 15, Unit::Percent, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Knockback of beasts, foes and crew", "How much of the game's push is left. Below 100 a hit doesn't throw them off their feet.", "combat:knockbackOthers", 0, 100, 30, Unit::Percent, "Playing", nullptr},
        {Category::Mod, Kind::Slider, Store::Setting, "Save backups to keep", "Made when the game starts. 0 turns that off.", "saves:keepBackups", 0, 50, 10, Unit::Count, "Playing", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Talk to the crew", "Hold B and speak, or press Enter and write. What you say goes to ElevenLabs and Claude (Anthropic), charged to your accounts. Off, nothing is sent anywhere and B and Enter are the game's.", "talk:enabled", 0, 1, 1, Unit::X, "Crew (AI)", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "They speak up by themselves", "About pay, hunger, wounds or cold, once neglected for 10 minutes; at most every 20 minutes.", "talk:unasked", 0, 1, 1, Unit::X, "Crew (AI)", nullptr},
        // In the order of talk::kModels
        {Category::Mod, Kind::Choice, Store::Setting, "Claude model", "Who answers for the crew. Opus is the most capable. Sonnet costs half as much, Haiku a fortieth.", "talk:model", 0, 2, 0, Unit::Count, "Crew (AI)", "Opus 5.5|Sonnet 5.5|Haiku 5.5"},
        // In the order of talk::kLanguages
        {Category::Mod, Kind::Choice, Store::Setting, "The language you speak", "Set it, and an accent isn't taken for another language. They answer in it too.", "talk:language", 0, 14, 0, Unit::Count, "Crew (AI)", "Recognise it|English|German|French|Spanish|Italian|Portuguese|Dutch|Polish|Russian|Turkish|Swedish|Japanese|Korean|Chinese"},
        {Category::Mod, Kind::Switch, Store::Setting, "Inventory", "", "inventory:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Tabs at the top", "", "hub:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Skills", "", "skills:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Atlas", "", "atlas:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Start screen", "", "start:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
        {Category::Mod, Kind::Switch, Store::Setting, "Options", "This screen. To get it back: Insert, then the Inventory tab.", "options:enabled", 0, 1, 1, Unit::X, "Our screens instead of the game's", nullptr},
    };
    return list;
}

const std::vector<KeyUse>& KeyUses() {
    static const std::vector<KeyUse> list = {
        {KeyGroup::Move, "MoveForward", "Forward"},
        {KeyGroup::Move, "MoveBackward", "Back"},
        {KeyGroup::Move, "StrafeLeft", "Left"},
        {KeyGroup::Move, "StrafeRight", "Right"},
        {KeyGroup::Move, "Run", "Run (hold)"},
        {KeyGroup::Move, "RunToggle", "Run (press once)"},
        {KeyGroup::Move, "Jump", "Jump"},
        {KeyGroup::Move, "Crouch", "Crouch"},
        {KeyGroup::Move, "Prone", "Lie down"},
        {KeyGroup::Move, "TurnLeft", "Turn left"},
        {KeyGroup::Move, "TurnRight", "Turn right"},
        {KeyGroup::Move, "LookUp", "Look up"},
        {KeyGroup::Move, "LookDown", "Look down"},
        {KeyGroup::Move, "AltAttack", "Walk (hold)"},
        {KeyGroup::Fight, "Fire", "Attack"},
        {KeyGroup::Fight, "Targeting", "Aim, or second attack"},
        {KeyGroup::Fight, "AltFire", "Hit with the fist or gun"},
        {KeyGroup::Fight, "FireSecondary", "Attack 2"},
        {KeyGroup::Fight, "FireTertiary", "Attack 3"},
        {KeyGroup::Fight, "FireQuaternary", "Attack 4"},
        {KeyGroup::Fight, "AutoAim", "Lock onto an enemy"},
        {KeyGroup::Fight, "Reload", "Reload"},
        {KeyGroup::Fight, "ReloadAll", "Reload everything"},
        {KeyGroup::Fight, "SwitchToNextLoadedWeapon", "Next loaded weapon"},
        {KeyGroup::Fight, "WeaponAccessory", "Weapon attachment"},
        {KeyGroup::Fight, "GiveDefaultWeapon", "Fists"},
        {KeyGroup::Items, "Use", "Use"},
        {KeyGroup::Items, "AccessInventory", "Open what you look at"},
        {KeyGroup::Items, "UseItem1", "Slot 1"},
        {KeyGroup::Items, "UseItem2", "Slot 2"},
        {KeyGroup::Items, "UseItem3", "Slot 3"},
        {KeyGroup::Items, "UseItem4", "Slot 4"},
        {KeyGroup::Items, "UseItem5", "Slot 5"},
        {KeyGroup::Items, "UseItem6", "Slot 6"},
        {KeyGroup::Items, "UseItem7", "Slot 7"},
        {KeyGroup::Items, "UseItem8", "Slot 8"},
        {KeyGroup::Items, "UseItem9", "Slot 9"},
        {KeyGroup::Items, "UseItem10", "Slot 10"},
        {KeyGroup::Items, "DropItem", "Drop an item"},
        {KeyGroup::Items, "UpgradeItem", "Upgrade an item"},
        {KeyGroup::Items, "ForceCraftButton", "Craft from a slot (hold)"},
        {KeyGroup::Items, "Poop", "Relieve yourself"},
        {KeyGroup::Screens, "ShowMyInventory", "Inventory"},
        {KeyGroup::Screens, "ShowMyCraftables", "Crafting"},
        {KeyGroup::Screens, "ShowTribeManager", "Company"},
        {KeyGroup::Screens, "ToggleMap", "Map"},
        {KeyGroup::Screens, "OpenMapMarkers", "Place a map marker"},
        {KeyGroup::Screens, "ZoomInMap", "Zoom in on the map"},
        {KeyGroup::Screens, "ZoomOutMap", "Zoom out on the map"},
        {KeyGroup::Screens, "HideMapText", "Marker names on or off"},
        {KeyGroup::Screens, "ShowExtendedInfo", "Extra information"},
        {KeyGroup::Screens, "ToggleHUDHidden", "HUD on or off"},
        {KeyGroup::Screens, "ToggleConsole", "Console"},
        {KeyGroup::Screens, "SetGamma1", "Extra brightness 1"},
        {KeyGroup::Screens, "SetGamma2", "Extra brightness 2"},
        {KeyGroup::Camera, "TogglePerspective", "First or third person"},
        {KeyGroup::Camera, "OrbitCam", "Look at yourself"},
        {KeyGroup::Camera, "OrbitCamToggle", "Look around yourself"},
        {KeyGroup::Camera, "ZoomIn", "Camera closer"},
        {KeyGroup::Camera, "ZoomOut", "Camera further away"},
        {KeyGroup::Talk, "ToggleAutoChat", "Chat box on or off"},
        {KeyGroup::Talk, "ShowTribeChat", "Write to the company"},
        {KeyGroup::Talk, "ShowLocalChat", "Write to those nearby"},
        {KeyGroup::Talk, "PushToTalk", "Talk"},
        {KeyGroup::Talk, "PushToYell", "Shout (hold)"},
        {KeyGroup::Talk, "PushToWhisper", "Whisper (hold)"},
        {KeyGroup::Talk, "EmoteKey1", "Gesture 1"},
        {KeyGroup::Talk, "EmoteKey2", "Gesture 2"},
        {KeyGroup::Crew, "CallFollow", "Everyone follow me"},
        {KeyGroup::Crew, "CallStay", "Everyone stay"},
        {KeyGroup::Crew, "CallFollowOne", "You, follow me"},
        {KeyGroup::Crew, "CallStayOne", "You, stay"},
        {KeyGroup::Crew, "CallFollowDistanceCycleOne", "How closely it follows"},
        {KeyGroup::Crew, "CallMoveTo", "Everyone go there"},
        {KeyGroup::Crew, "CallAttackTarget", "Attack this one"},
        {KeyGroup::Crew, "CallSetAggressive", "Everyone attack on sight"},
        {KeyGroup::Crew, "CallAggressive", "Attack my target"},
        {KeyGroup::Crew, "CallNeutral", "Everyone defend"},
        {KeyGroup::Crew, "CallPassive", "Everyone stay peaceful"},
        {KeyGroup::Crew, "GroupAddOrRemoveTame", "Add a creature to the group, or remove it"},
        {KeyGroup::Crew, "CharacterActionWheel", "Choose a whistle"},
        {KeyGroup::Ship, "AddThrottleForward", "More sail"},
        {KeyGroup::Ship, "AddThrottleBackward", "Less sail"},
        {KeyGroup::Ship, "AddSteeringLeft", "Steer left"},
        {KeyGroup::Ship, "AddSteeringRight", "Steer right"},
        {KeyGroup::Ship, "ShipThrottle_FullSpeed", "Full speed"},
        {KeyGroup::Ship, "ShipThrottle_FullStop", "Full stop"},
        {KeyGroup::Ship, "ActivateTurningSail", "Turn the sails"},
        {KeyGroup::Ship, "ToggleAllGunports", "Open or close all gunports"},
        {KeyGroup::Ship, "ToggleLadders", "Ladders up or down"},
        {KeyGroup::Ship, "ShowAllGroupIcons", "Show all stations"},
        {KeyGroup::Orders, "CaptainOrder3", "Attack this ship"},
        {KeyGroup::Orders, "CaptainOrder4", "Attack this spot"},
        {KeyGroup::Orders, "CaptainOrder2", "Fire at will"},
        {KeyGroup::Orders, "CaptainOrder1", "Stand down"},
        {KeyGroup::Orders, "CaptainOrder5", "Red alert"},
        {KeyGroup::Orders, "CaptainOrder6", "End the red alert"},
        {KeyGroup::Orders, "CaptainExtraActions2", "Next cannon ammunition"},
        {KeyGroup::Orders, "CaptainExtraActions3", "Next swivel gun ammunition"},
        {KeyGroup::Orders, "CaptainExtraActions1", "Torches on or off"},
        {KeyGroup::Feats, "ShowFeats", "Show the feats"},
        {KeyGroup::Feats, "UseFeat1", "Feat 1"},
        {KeyGroup::Feats, "UseFeat2", "Feat 2"},
        {KeyGroup::Feats, "UseFeat3", "Feat 3"},
        {KeyGroup::Feats, "UseFeat4", "Feat 4"},
        {KeyGroup::Feats, "UseFeat5", "Feat 5"},
        {KeyGroup::Feats, "UseFeat6", "Feat 6"},
        {KeyGroup::Feats, "UseFeat7", "Feat 7"},
        {KeyGroup::Feats, "UseFeat8", "Feat 8"},
        {KeyGroup::Feats, "UseFeat9", "Feat 9"},
        {KeyGroup::Feats, "UseFeat10", "Feat 10"},
        {KeyGroup::Submarine, "SubRaise", "Up"},
        {KeyGroup::Submarine, "SubLower", "Down"},
        {KeyGroup::Submarine, "SubActivateLeftClaw", "Left claw"},
        {KeyGroup::Submarine, "SubActivateRightClaw", "Right claw"},
        {KeyGroup::Submarine, "SubActivateHarpoon", "Harpoon"},
        {KeyGroup::Submarine, "SubActivateLight", "Light"},
    };
    return list;
}
// clang-format on

int Find(const char* field) {
    const auto& all = All();
    for (size_t i = 0; i < all.size(); ++i)
        if (strcmp(all[i].field, field) == 0) return int(i);
    return -1;
}

bool Changed(const Option& o, float value) {
    if (std::isnan(o.standard) || std::isnan(value)) return false;
    // Half of what one more on screen would be.
    const float step = o.kind == Kind::Slider && (o.unit == Unit::X || o.unit == Unit::Share) ? 0.005f : 0.5f;
    return std::fabs(value - o.standard) >= step;
}

std::string Format(const Option& o, float value) {
    if (std::isnan(value)) return "";
    char text[32];
    if (o.unit == Unit::X) snprintf(text, sizeof(text), "%.2f", value);
    else if (o.unit == Unit::Share) snprintf(text, sizeof(text), "%.0f%%", value * 100);
    else snprintf(text, sizeof(text), o.unit == Unit::Percent ? "%.0f%%" : "%.0f", value);
    return text;
}

const char* KeyGroupName(KeyGroup g) {
    switch (g) {
        case KeyGroup::Move: return "Moving";
        case KeyGroup::Fight: return "Fighting";
        case KeyGroup::Items: return "Things and items";
        case KeyGroup::Screens: return "Screens and map";
        case KeyGroup::Camera: return "Camera";
        case KeyGroup::Talk: return "Talking";
        case KeyGroup::Crew: return "Crew and creatures";
        case KeyGroup::Ship: return "Sailing";
        case KeyGroup::Orders: return "Captain's orders";
        case KeyGroup::Feats: return "Feats";
        case KeyGroup::Submarine: return "Submarine";
        default: return "";
    }
}

std::string KeyName(const std::string& name) {
    struct Pair {
        const char* from;
        const char* to;
    };
    static const Pair names[] = {
        {"None", ""}, {"SpaceBar", "Space"}, {"LeftShift", "Left Shift"}, {"RightShift", "Right Shift"}, {"LeftControl", "Left Ctrl"},
        {"RightControl", "Right Ctrl"}, {"LeftAlt", "Left Alt"}, {"RightAlt", "Right Alt"}, {"LeftMouseButton", "Left mouse button"},
        {"RightMouseButton", "Right mouse button"}, {"MiddleMouseButton", "Middle mouse button"}, {"ThumbMouseButton", "Mouse button 4"},
        {"ThumbMouseButton2", "Mouse button 5"}, {"MouseScrollUp", "Mouse wheel up"}, {"MouseScrollDown", "Mouse wheel down"},
        {"BackSpace", "Backspace"}, {"PageUp", "Page Up"}, {"PageDown", "Page Down"}, {"CapsLock", "Caps Lock"}, {"NumLock", "Num Lock"},
        {"ScrollLock", "Scroll Lock"}, {"Left", "Arrow left"}, {"Right", "Arrow right"}, {"Up", "Arrow up"}, {"Down", "Arrow down"},
        {"Zero", "0"}, {"One", "1"}, {"Two", "2"}, {"Three", "3"}, {"Four", "4"}, {"Five", "5"}, {"Six", "6"}, {"Seven", "7"}, {"Eight", "8"},
        {"Nine", "9"}, {"Add", "Keypad +"}, {"Subtract", "Keypad -"}, {"Multiply", "Keypad *"}, {"Divide", "Keypad /"}, {"Decimal", "Keypad ."},
        {"NumPadZero", "Keypad 0"}, {"NumPadOne", "Keypad 1"}, {"NumPadTwo", "Keypad 2"}, {"NumPadThree", "Keypad 3"}, {"NumPadFour", "Keypad 4"},
        {"NumPadFive", "Keypad 5"}, {"NumPadSix", "Keypad 6"}, {"NumPadSeven", "Keypad 7"}, {"NumPadEight", "Keypad 8"}, {"NumPadNine", "Keypad 9"},
        {"Semicolon", ";"}, {"Equals", "="}, {"Comma", ","}, {"Hyphen", "-"}, {"Underscore", "_"}, {"Period", "."}, {"Slash", "/"}, {"Tilde", "`"},
        {"LeftBracket", "["}, {"Backslash", "\\"}, {"RightBracket", "]"}, {"Apostrophe", "'"}, {"Quote", "\""},
    };
    for (const Pair& p : names)
        if (name == p.from) return p.to;
    return name;
}

std::string PlainGamepadText(const std::string& text) {
    struct Pair {
        const char* from;
        const char* to;
    };
    static const Pair buttons[] = {
        {"button_a", "A"}, {"button_b", "B"}, {"button_x", "X"}, {"button_y", "Y"}, {"bumper_left", "left bumper"}, {"bumper_right", "right bumper"},
        {"trigger_left", "left trigger"}, {"trigger_right", "right trigger"}, {"stick_left", "left stick"}, {"stick_right", "right stick"},
    };
    std::string out;
    for (size_t i = 0; i < text.size();) {
        if (text[i] != '<') {
            out += text[i++];
            continue;
        }
        const size_t close = text.find('>', i);
        if (close == std::string::npos) break;
        const std::string tag = text.substr(i, close - i);
        for (const Pair& b : buttons)
            if (tag.find(b.from) != std::string::npos) {
                out += b.to;
                break;
            }
        i = close + 1;
    }
    for (size_t at; (at = out.find("  ")) != std::string::npos;) out.erase(at, 1);
    return out;
}

}  // namespace af::options
