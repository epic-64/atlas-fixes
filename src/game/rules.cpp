#include "game/rules.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace af::rules {
namespace {

// The essentials first, in the order they're shown in.
const std::vector<Rule> kRules = {
    {Category::Creatures, Kind::Number, "Difficulty", "Level of creatures and quality of loot", "DifficultyValue", "DifficultySlider", 0.0f, 1.0f, 0.2f, Unit::X, true, nullptr},
    {Category::Survival, Kind::Number, "Experience", "How fast you level", "XPValue", "XPSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Gathering, Kind::Number, "Harvest amount", "Yield from trees, rocks and bushes", "HarvestAmountValue", "HarvestAmountSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Creatures, Kind::Number, "Taming speed", "Higher is faster", "TamingSpeedValue", "TamingSpeedSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Combat, Kind::Number, "Damage you deal", "", "PlayerDamageValue", "PlayerDamageSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Combat, Kind::Number, "Damage you take", "The game calls this \"player resistance\"", "PlayerResistanceValue", "PlayerResistanceSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Survival, Kind::Number, "Hunger", "How fast you get hungry", "PlayerCharacterFoodDrainValue", "PlayerCharacterFoodDrainSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Survival, Kind::Number, "Thirst", "How fast you get thirsty", "PlayerCharacterWaterDrainValue", "PlayerCharacterWaterDrainSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::DayNight, Kind::Number, "Night speed", "Higher makes nights shorter", "NightTimeSpeedValue", "NightTimeSpeedSlider", 0.0f, 3.0f, 1.0f, Unit::X, true, nullptr},
    {Category::Survival, Kind::Switch, "Single player balance", "Faster pace for one player or a small group", "UseSingleplayerSettingsCheckbox", nullptr, 0, 1, 1, Unit::X, true, nullptr},
    {Category::Survival, Kind::Switch, "Corpse beacon", "A beam of light where you died", "UseCorpseLocatorCheckbox", nullptr, 0, 1, 1, Unit::X, true, nullptr},
    {Category::Combat, Kind::Number, "Damage creatures deal", "", "DinoDamageValue", "DinoDamageSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Combat, Kind::Number, "Damage creatures take", "The game calls this \"creature resistance\"", "DinoResistanceValue", "DinoResistanceSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Combat, Kind::Number, "Damage structures deal", "Spiked walls and the like", "StructureDamageValue", "StructureDamageSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Combat, Kind::Number, "Damage structures take", "The game calls this \"structure resistance\"", "StructureResistanceValue", "StructureResistanceSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Combat, Kind::Number, "Turret damage to creatures", "", "DinoTurretDamage_Value", "DinoTurretDamage_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Combat, Kind::Switch, "Spikes hurt riderless creatures", "Spiked walls damage wild and riderless creatures", "PassiveDefensesDamageRiderlessDinosCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Combat, Kind::Switch, "No friendly fire", "Your company can't hurt its own people, creatures and structures", "DisableFriendlyFireCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Stamina use", "How fast you get tired", "PlayerCharacterStaminaDrainValue", "PlayerCharacterStaminaDrainSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Health recovery", "How fast you heal", "PlayerCharacterHealthRecoveryValue", "PlayerCharacterHealthRecoverySlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Experience from kills", "", "KillXPMultiplier_Value", "KillXPMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Experience from gathering", "", "HarvestXPMultiplier_Value", "HarvestXPMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Experience from crafting", "", "CraftXPMultiplier_Value", "CraftXPMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Experience over time", "", "GenericXPMultiplier_Value", "GenericXPMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Number, "Experience from special events", "", "SpecialXPMultiplier_Value", "SpecialXPMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Survival, Kind::Whole, "Most experience you can have", "0 leaves it to the game", "OverrideMaxExperiencePointsPlayer", nullptr, 0, 0, 0, Unit::Count, false, nullptr},
    {Category::Survival, Kind::Switch, "No diseases", "", "PreventDiseasesCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Survival, Kind::Switch, "Diseases end when you die", "They are gone when you respawn", "NonPermanentDiseasesCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Survival, Kind::Switch, "Reset your stats any time", "Without gaining a level in between", "AllowUnlimitedRespecsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Survival, Kind::Switch, "Hardcore", "You go back to level 1 when you die", "ServerHardcoreCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::DayNight, Kind::Number, "Day and night speed", "Both together: higher makes a full day shorter", "DayCycleSpeedValue", "DayCycleSpeedSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::DayNight, Kind::Number, "Day speed", "Higher makes days shorter", "DayTimeSpeedValue", "DayTimeSpeedSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Resource toughness", "More strikes to use up a tree or rock, and more from it", "HarvestHealthValue", "HarvestHealthSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Resource respawn time", "Lower brings trees and rocks back sooner", "ResourcesRespawnPeriodValue", "ResourcesRespawnPeriodSlider", 0.01f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Your gathering damage", "Higher gathers with fewer strikes", "PlayerHarvestingDamage_Value", "PlayerHarvestingDamage_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Creature gathering damage", "Higher gathers with fewer strikes", "DinoHarvestingDamage_Value", "DinoHarvestingDamage_Slider", 0.01f, 6.0f, 3.2f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "No respawn near players", "How far from you resources come back", "ResourceNoReplenishRadiusPlayers_Value", "ResourceNoReplenishRadiusPlayers_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "No respawn near structures", "How far from structures resources come back", "ResourceNoReplenishRadiusStructures_Value", "ResourceNoReplenishRadiusStructures_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Crop growth speed", "", "CropGrowthSpeed_Value", "CropGrowthSpeed_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Crop decay speed", "How fast crops in plots rot", "CropDecaySpeed_Value", "CropDecaySpeed_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Spoiling time", "Higher keeps food fresh longer, 0 is the normal time", "GlobalSpoilingTime_Value", "GlobalSpoilingTime_Slider", 0.0f, 6.0f, 0.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Dropped item lifetime", "How long dropped items stay, 0 is the normal time", "GlobalItemDecompositionTime_Value", "GlobalItemDecompositionTime_Slider", 0.0f, 6.0f, 0.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Corpse lifetime", "How long corpses stay, 0 is the normal time", "GlobalCorpseDecompositionTime_Value", "GlobalCorpseDecompositionTime_Slider", 0.0f, 6.0f, 0.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Fuel use", "Changes how fast fires use up fuel", "FuelConsumptionIntervalMultiplier_Value", "FuelConsumptionIntervalMultiplier_Slider", 0.2f, 5.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Loot crate quality", "", "SupplyCrateLootQualityValue", "SupplyCrateLootQualitySlider", 0.01f, 5.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Fishing loot quality", "", "FishingLootQualityValue", "FishingLootQualitySlider", 0.01f, 5.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Crafting skill bonus", "How much your crafting skill improves items", "CraftingSkillBonusValue", "CraftingSkillBonusSlider", 0.01f, 1.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Switch, "Own recipes", "You can invent recipes and cook them", "AllowCustomRecipesCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Own recipe strength", "", "CustomRecipeEffectiveness_Value", "CustomRecipeEffectiveness_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Number, "Own recipe skill bonus", "How much your crafting speed adds to them", "CustomRecipeSkill_Value", "CustomRecipeSkill_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Switch, "No loot crates", "Artifact crates still appear", "DisableLootCratesCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Gathering, Kind::Switch, "Only listed skills", "Hides every skill that isn't on the game's skill list", "OnlyAllowSpecifiedEngramsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Number of creatures", "How many live in the world", "DinoCountValue", "DinoCountSlider", 0.0f, 1.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Highest creature level 150", "Whatever the map", "MaxDifficultyCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Creature hunger", "How fast they get hungry", "DinoCharacterFoodDrainValue", "DinoCharacterFoodDrainSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Creature stamina use", "How fast they get tired", "DinoCharacterStaminaDrainValue", "DinoCharacterStaminaDrainSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Creature health recovery", "How fast they heal", "DinoCharacterHealthRecoveryValue", "DinoCharacterHealthRecoverySlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Titan hunger", "How fast tamed titans get hungry", "RaidDinoCharacterFoodDrainMultiplier_Value", "RaidDinoCharacterFoodDrainMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Tamed titans can eat", "Otherwise they starve in the end", "AllowRaidDinoFeedingCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Whole, "Most experience creatures can have", "0 leaves it to the game", "OverrideMaxExperiencePointsDino", nullptr, 0, 0, 0, Unit::Count, false, nullptr},
    {Category::Creatures, Kind::Switch, "No taming", "", "DisableDinoTamingCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "No riding", "", "DisableDinoRidingCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Flyers in caves", "", "ForceAllowCaveFlyersCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Flyers can carry in PvE", "They can pick up creatures and players", "AllowFlyerCarryPvECheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Strangers on flyer platforms", "Creatures from other companies don't slide off", "FlyerPlatformAllowUnalignedDinoBasingCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Keep creatures you neglect", "They can't be claimed by others after some days away", "DisableDinoDecayPvECheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Number, "Creature claim time", "How long you can be away before others can claim them", "PvEDinoDecayPeriod_Value", "PvEDinoDecayPeriod_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Creatures, Kind::Switch, "Wild pirates", "Pirate camps to fight for islands", "EnableWildPiratesCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Time between matings", "Lower lets them mate sooner", "MatingInterval_Value", "MatingInterval_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Time between eggs", "", "LayEggInterval_Value", "LayEggInterval_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Hatching speed", "Higher is faster", "EggHatchSpeed_Value", "EggHatchSpeed_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Growing speed", "Higher grows babies up faster", "BabyMatureSpeed_Value", "BabyMatureSpeed_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Baby food use", "How fast babies eat", "BabyFoodConsumptionSpeed_Value", "BabyFoodConsumptionSpeed_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Time between cuddles", "How long until a baby wants you again", "BabyCuddleIntervalMultiplier_Value", "BabyCuddleIntervalMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Late cuddle allowance", "How late you can be before its imprint suffers", "BabyCuddleGracePeriodMultiplier_Value", "BabyCuddleGracePeriodMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Imprint loss speed", "How fast it drops when you are too late", "BabyCuddleLoseImprintQualitySpeedMultiplier_Value", "BabyCuddleLoseImprintQualitySpeedMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Imprint strength", "How much imprinting adds to its stats, 0 is nothing", "BabyImprintingStatScaleMultiplier_Value", "BabyImprintingStatScaleMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Switch, "Anyone can cuddle", "Not just the one who imprinted the baby", "AllowAnyoneBabyImprintCuddleCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Switch, "No imprint bonus for riders", "", "DisableImprintDinoBuffCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Breeding, Kind::Number, "Time between droppings", "", "PoopInterval_Value", "PoopInterval_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Stats, Kind::Number, "Health", "", "PerLevelStatsPlayer_Health_Value", "PerLevelStatsPlayer_Health_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Stamina", "", "PerLevelStatsPlayer_Stamina_Value", "PerLevelStatsPlayer_Stamina_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Torpidity", "", "PerLevelStatsPlayer_Torpidity_Value", "PerLevelStatsPlayer_Torpidity_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Oxygen", "", "PerLevelStatsPlayer_Oxygen_Value", "PerLevelStatsPlayer_Oxygen_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Food", "", "PerLevelStatsPlayer_Food_Value", "PerLevelStatsPlayer_Food_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Water", "", "PerLevelStatsPlayer_Water_Value", "PerLevelStatsPlayer_Water_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Temperature", "", "PerLevelStatsPlayer_Temperature_Value", "PerLevelStatsPlayer_Temperature_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Weight", "", "PerLevelStatsPlayer_Weight_Value", "PerLevelStatsPlayer_Weight_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Melee damage", "", "PerLevelStatsPlayer_Damage_Value", "PerLevelStatsPlayer_Damage_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Speed", "", "PerLevelStatsPlayer_Speed_Value", "PerLevelStatsPlayer_Speed_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Fortitude", "", "PerLevelStatsPlayer_TemperatureFortitude_Value", "PerLevelStatsPlayer_TemperatureFortitude_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to you"},
    {Category::Stats, Kind::Number, "Health", "", "PerLevelStatsDinoWild_Health_Value", "PerLevelStatsDinoWild_Health_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Stamina", "", "PerLevelStatsDinoWild_Stamina_Value", "PerLevelStatsDinoWild_Stamina_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Torpidity", "", "PerLevelStatsDinoWild_Torpidity_Value", "PerLevelStatsDinoWild_Torpidity_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Oxygen", "", "PerLevelStatsDinoWild_Oxygen_Value", "PerLevelStatsDinoWild_Oxygen_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Food", "", "PerLevelStatsDinoWild_Food_Value", "PerLevelStatsDinoWild_Food_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Water", "", "PerLevelStatsDinoWild_Water_Value", "PerLevelStatsDinoWild_Water_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Temperature", "", "PerLevelStatsDinoWild_Temperature_Value", "PerLevelStatsDinoWild_Temperature_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Weight", "", "PerLevelStatsDinoWild_Weight_Value", "PerLevelStatsDinoWild_Weight_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Melee damage", "", "PerLevelStatsDinoWild_Damage_Value", "PerLevelStatsDinoWild_Damage_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Speed", "", "PerLevelStatsDinoWild_Speed_Value", "PerLevelStatsDinoWild_Speed_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Fortitude", "", "PerLevelStatsDinoWild_TemperatureFortitude_Value", "PerLevelStatsDinoWild_TemperatureFortitude_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a level adds to wild creatures"},
    {Category::Stats, Kind::Number, "Health", "", "PerLevelStatsDinoTamed_Health_Value", "PerLevelStatsDinoTamed_Health_Slider", 0.01f, 6.01f, 0.2f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Stamina", "", "PerLevelStatsDinoTamed_Stamina_Value", "PerLevelStatsDinoTamed_Stamina_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Torpidity", "", "PerLevelStatsDinoTamed_Torpidity_Value", "PerLevelStatsDinoTamed_Torpidity_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Oxygen", "", "PerLevelStatsDinoTamed_Oxygen_Value", "PerLevelStatsDinoTamed_Oxygen_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Food", "", "PerLevelStatsDinoTamed_Food_Value", "PerLevelStatsDinoTamed_Food_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Water", "", "PerLevelStatsDinoTamed_Water_Value", "PerLevelStatsDinoTamed_Water_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Temperature", "", "PerLevelStatsDinoTamed_Temperature_Value", "PerLevelStatsDinoTamed_Temperature_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Weight", "", "PerLevelStatsDinoTamed_Weight_Value", "PerLevelStatsDinoTamed_Weight_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Melee damage", "", "PerLevelStatsDinoTamed_Damage_Value", "PerLevelStatsDinoTamed_Damage_Slider", 0.01f, 6.01f, 0.17f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Speed", "", "PerLevelStatsDinoTamed_Speed_Value", "PerLevelStatsDinoTamed_Speed_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Fortitude", "", "PerLevelStatsDinoTamed_TemperatureFortitude_Value", "PerLevelStatsDinoTamed_TemperatureFortitude_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What a point adds to tamed creatures"},
    {Category::Stats, Kind::Number, "Health", "", "PerLevelStatsDinoTamedAdd_Health_Value", "PerLevelStatsDinoTamedAdd_Health_Slider", 0.01f, 6.01f, 0.14f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Stamina", "", "PerLevelStatsDinoTamedAdd_Stamina_Value", "PerLevelStatsDinoTamedAdd_Stamina_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Torpidity", "", "PerLevelStatsDinoTamedAdd_Torpidity_Value", "PerLevelStatsDinoTamedAdd_Torpidity_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Oxygen", "", "PerLevelStatsDinoTamedAdd_Oxygen_Value", "PerLevelStatsDinoTamedAdd_Oxygen_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Food", "", "PerLevelStatsDinoTamedAdd_Food_Value", "PerLevelStatsDinoTamedAdd_Food_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Water", "", "PerLevelStatsDinoTamedAdd_Water_Value", "PerLevelStatsDinoTamedAdd_Water_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Temperature", "", "PerLevelStatsDinoTamedAdd_Temperature_Value", "PerLevelStatsDinoTamedAdd_Temperature_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Weight", "", "PerLevelStatsDinoTamedAdd_Weight_Value", "PerLevelStatsDinoTamedAdd_Weight_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Melee damage", "", "PerLevelStatsDinoTamedAdd_Damage_Value", "PerLevelStatsDinoTamedAdd_Damage_Slider", 0.01f, 6.01f, 0.14f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Speed", "", "PerLevelStatsDinoTamedAdd_Speed_Value", "PerLevelStatsDinoTamedAdd_Speed_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Fortitude", "", "PerLevelStatsDinoTamedAdd_TemperatureFortitude_Value", "PerLevelStatsDinoTamedAdd_TemperatureFortitude_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What being tamed adds to creatures"},
    {Category::Stats, Kind::Number, "Health", "", "PerLevelStatsDinoTamedAff_Health_Value", "PerLevelStatsDinoTamedAff_Health_Slider", 0.01f, 6.01f, 0.44f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Stamina", "", "PerLevelStatsDinoTamedAff_Stamina_Value", "PerLevelStatsDinoTamedAff_Stamina_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Torpidity", "", "PerLevelStatsDinoTamedAff_Torpidity_Value", "PerLevelStatsDinoTamedAff_Torpidity_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Oxygen", "", "PerLevelStatsDinoTamedAff_Oxygen_Value", "PerLevelStatsDinoTamedAff_Oxygen_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Food", "", "PerLevelStatsDinoTamedAff_Food_Value", "PerLevelStatsDinoTamedAff_Food_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Water", "", "PerLevelStatsDinoTamedAff_Water_Value", "PerLevelStatsDinoTamedAff_Water_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Temperature", "", "PerLevelStatsDinoTamedAff_Temperature_Value", "PerLevelStatsDinoTamedAff_Temperature_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Weight", "", "PerLevelStatsDinoTamedAff_Weight_Value", "PerLevelStatsDinoTamedAff_Weight_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Melee damage", "", "PerLevelStatsDinoTamedAff_Damage_Value", "PerLevelStatsDinoTamedAff_Damage_Slider", 0.01f, 6.01f, 0.44f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Speed", "", "PerLevelStatsDinoTamedAff_Speed_Value", "PerLevelStatsDinoTamedAff_Speed_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Stats, Kind::Number, "Fortitude", "", "PerLevelStatsDinoTamedAff_TemperatureFortitude_Value", "PerLevelStatsDinoTamedAff_TemperatureFortitude_Slider", 0.01f, 6.01f, 1.0f, Unit::X, false, "What taming them well adds on top"},
    {Category::Building, Kind::Number, "Structures per platform", "How many fit on a platform or a ship", "PerPlatformMaxStructuresMultiplier_Value", "PerPlatformMaxStructuresMultiplier_Slider", 0.01f, 5.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Building, Kind::Number, "Structures close together", "Most that can stand in one area", "MaxStructuresInRangeValue", "MaxStructuresInRange", 0.0f, 8000.0f, 6000.0f, Unit::Count, false, nullptr},
    {Category::Building, Kind::Number, "Resource-free area around bases", "How close to a base resources can come back", "StructurePreventResourceRadiusMultiplier_Value", "StructurePreventResourceRadiusMultiplier_Slider", 0.01f, 6.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Building, Kind::Number, "Wait before repairs", "After a structure was last damaged", "StructureDamageRepairCooldown_Value", "StructureDamageRepairCooldown_Slider", 0.01f, 500.0f, 180.0f, Unit::Seconds, false, nullptr},
    {Category::Building, Kind::Number, "Structure decay time", "How long you can be away before others can demolish them", "PvEStructureDecayPeriodValue", "PvEStructureDecayPeriodSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Structures never decay", "", "DisableStructureDecayPvECheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Build into the ground", "Structures can clip into terrain", "DisableStructurePlacementCollisionCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Several floors on platforms", "", "AllowMultiplePlatformFloorsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Turrets and spikes on platforms", "", "OverideStructurePlatformPreventionCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Build in caves in PvE", "", "AllowCaveBuildingPvECheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "No building in rich areas", "Keeps places with many resources free", "EnableExtraStructurePreventionVolumesCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Building, Kind::Switch, "Creative mode", "Puts creative mode in the pause menu", "ShowCreativeModeCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "PvE", "Players can't fight each other", "ServerPvECheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Number, "Distance from the host", "How far friends can go from you when you host", "ListenServerTetherDistanceMultiplier", "ListenServerTetherDistanceMultiplierSlider", 0.0f, 3.0f, 1.0f, Unit::X, false, nullptr},
    {Category::Online, Kind::Whole, "Most players in a company", "0 is no limit", "MaxNumberOfPlayersInTribe", nullptr, 0, 0, 0, Unit::Count, false, nullptr},
    {Category::Online, Kind::Switch, "Say when players leave", "", "NotifyPlayerLeftCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Say when players join", "", "NotifyPlayerJoinedCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Voice chat everywhere", "Heard in the whole world, not just nearby", "GlobalVoiceChatCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Text chat only nearby", "", "ProximityChatCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Show admin commands", "In the chat, to everyone", "AdminLoggingCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "No alliances", "", "PreventTribeAlliancesCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Company wars in PvE", "Companies can agree on a war for a while", "PvEAllowTribeWarCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Wars can be called off", "Before they have started", "PvEAllowTribeWarCancelCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Protect players who are away", "No raids on companies that are offline", "PreventOfflinePvPCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Number, "Time until that protection", "After everyone in the company has left", "PreventOfflinePvPInterval", "PreventOfflinePvPInterval_Slider", 0.01f, 600.0f, 0.01f, Unit::Seconds, false, nullptr},
    {Category::Online, Kind::Switch, "Creatures decay under it too", "While that protection is on", "PvPDinoDecayCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Number, "Damage to structures in caves", "", "PvPZoneStructureDamage_Value", "PvPZoneStructureDamage_Slider", 0.01f, 20.0f, 6.0f, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Longer respawn after repeated deaths", "When the same company kills you again", "IncreasePvPRespawnIntervalCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Online, Kind::Number, "Repeated within", "", "IncreasePvPRespawnIntervalCheckPeriod_Value", "IncreasePvPRespawnIntervalCheckPeriod_Slider", 0.01f, 1000.0f, 300.0f, Unit::Seconds, false, nullptr},
    {Category::Online, Kind::Number, "Extra respawn time", "", "IncreasePvPRespawnIntervalBaseAmount_Value", "IncreasePvPRespawnIntervalBaseAmount_Slider", 1.0f, 101.0f, 60.0f, Unit::Seconds, false, nullptr},
    {Category::Online, Kind::Number, "Extra time grows by", "For each further death", "IncreasePvPRespawnInterval_Value", "IncreasePvPRespawnInterval_Slider", 0.01f, 6.0f, 2.0f, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "PvE at set times", "Switches between PvE and PvP by the clock", "AutoPvETimerCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "Use real time for it", "Instead of the time in the game", "AutoPvEUseSystemTimeCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Number, "PvE starts at", "", "AutoPvEStartTimeSeconds_Value", "AutoPvEStartTimeSeconds_Slider", 0.0f, 8.64e+04f, 0.0f, Unit::Clock, false, nullptr},
    {Category::Online, Kind::Number, "PvE ends at", "", "AutoPvEStopTimeSeconds_Value", "AutoPvEStopTimeSeconds_Slider", 0.0f, 8.64e+04f, 0.0f, Unit::Clock, false, nullptr},
    {Category::Online, Kind::Switch, "Nothing from other servers", "No characters, creatures or items", "NoTributesDownloadsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "No characters from other servers", "", "PreventDownloadSurvivorsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "No items from other servers", "", "PreventDownloadItemsCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Online, Kind::Switch, "No creatures from other servers", "", "PreventDownloadDinosCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Third person view", "", "ThirdPersonCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Crosshair", "", "ServerCrosshairCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Health bars", "", "EnableHealthbarsCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Damage numbers", "They pop up where you hit", "ShowFloatingDamageTextCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Your position on the map", "", "ShowMapPlayerLocationCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "No HUD at all", "", "ServerForceNoHUDCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "Brightness setting in PvP", "Players can change it", "EnablePvPGammaCheckbox", nullptr, 0, 1, 1, Unit::X, false, nullptr},
    {Category::Display, Kind::Switch, "No brightness setting in PvE", "Players can't change it", "DisablePvEGammaCheckbox", nullptr, 0, 1, 0, Unit::X, false, nullptr},};

std::string Trimmed(float value) {  // up to three decimals, at least one
    char text[48];
    snprintf(text, sizeof(text), "%.3f", value);
    std::string s = text;
    while (s.size() > 2 && s.back() == '0' && s[s.size() - 2] != '.') s.pop_back();
    return s;
}

}  // namespace

const std::vector<Rule>& All() { return kRules; }

const char* CategoryName(Category c) {
    constexpr const char* kNames[] = {"Essentials", "Combat", "Survival", "Day and night", "Gathering and crafting", "Creatures",
                                      "Breeding", "Level-up stats", "Building", "PvP and online", "Display"};
    return kNames[int(c)];
}

bool Changed(const Rule& r, float value) { return std::fabs(value - r.standard) > 0.0006f; }

std::string Format(const Rule& r, float value) {
    char text[48];
    switch (r.unit) {
        case Unit::Count: snprintf(text, sizeof(text), "%.0f", value); return text;
        case Unit::Seconds: return (value >= 1 || value <= 0 ? (snprintf(text, sizeof(text), "%.0f", value), std::string(text)) : Trimmed(value)) + " s";
        case Unit::Clock: {
            const int minutes = int(std::lround(value / 60));
            snprintf(text, sizeof(text), "%02d:%02d", minutes / 60, minutes % 60);
            return text;
        }
        default: return Trimmed(value);
    }
}

bool Parse(const Rule& r, const std::string& text, float& value) {
    std::string s = text;
    std::replace(s.begin(), s.end(), ',', '.');
    char* end = nullptr;
    const float first = std::strtof(s.c_str(), &end);
    if (end == s.c_str() || !std::isfinite(first) || first < 0) return false;
    if (r.unit == Unit::Clock) {  // "6:30", or just "6"
        const float minutes = *end == ':' ? std::strtof(end + 1, nullptr) : 0;
        value = std::clamp((first * 60 + std::clamp(minutes, 0.0f, 59.0f)) * 60, 0.0f, 86400.0f);
        return true;
    }
    value = std::min(first, 1e9f);
    if (r.kind == Kind::Whole || r.unit == Unit::Count) value = std::round(value);
    return true;
}

std::string GameText(const Rule& r, float value) {
    if (r.kind != Kind::Whole) return Trimmed(value);
    char text[48];
    snprintf(text, sizeof(text), "%.0f", value);
    return text;
}

}  // namespace af::rules
