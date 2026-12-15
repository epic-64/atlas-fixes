#include "game/grass.h"

#include <windows.h>

#include <chrono>
#include <cstring>

#include "core/log.h"
#include "core/pdb.h"
#include "game/safe_read.h"
#include "game/ue.h"

namespace af::grass {
namespace {

// void UShooterGameUserSettings::ApplySettings(bool bCheckForCommandLineOverrides): what the
// options menu's Apply runs. It rebuilds the ground cover only when the grass density setting
// differs from the one in use (the grass.density console variable), so it takes a real change.
using ApplyFn = void(__fastcall*)(void* settings, bool commandLine);
ApplyFn fnApply = nullptr;

struct {
    int32_t settings = -1, quality = -1, density = -1;
} off;

// Scalability::FQualityLevels: ResolutionQuality, then twelve levels. Stepped: all of them but
// textures (index 5), which would make every texture load again.
constexpr int kLevels = 12;
constexpr int kTextures = 5;
struct Levels {
    float resolution;
    int32_t level[kLevels];
};
static_assert(sizeof(Levels) == 0x34);

constexpr double kAfter = 5;  // seconds after the captain appears in a world

void* g_world = nullptr;
double g_since = 0;
bool g_done = false;

double Clock() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool Apply(void* settings) {
    __try {
        fnApply(settings, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool Put(void* base, int32_t offset, const T& value) {
    __try {
        std::memcpy(static_cast<uint8_t*>(base) + offset, &value, sizeof(T));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// What switching the quality down and up again in the menu does, but back to exactly what was
// set, category by category: nothing of a custom mix is lost.
void Refresh() {
    void* settings = nullptr;
    if (!SafeRead(ue::Engine(), off.settings, settings) || !settings || !ue::IsA(settings, "ShooterGameUserSettings")) {
        log::Error("grass: no game settings to apply");
        return;
    }
    Levels was{};
    float density = 0;
    if (!SafeRead(settings, off.quality, was) || !SafeRead(settings, off.density, density)) return;
    Levels other = was;
    for (int i = 0; i < kLevels; ++i)
        if (i != kTextures) other.level[i] = was.level[i] > 0 ? was.level[i] - 1 : was.level[i] + 1;
    const float nudged = density > 0.5f ? density - 0.01f : density + 0.01f;
    const auto started = Clock();
    const bool ok = Put(settings, off.quality, other) && Put(settings, off.density, nudged) && Apply(settings) &&
                    Put(settings, off.quality, was) && Put(settings, off.density, density) && Apply(settings);
    if (!ok) {  // whatever happened, the settings are to be the player's own
        Put(settings, off.quality, was);
        Put(settings, off.density, density);
        log::Error("grass: applying the graphics settings failed");
        return;
    }
    log::Info("grass: graphics settings applied again (grass density {:.2f}), {:.0f} ms", density, (Clock() - started) * 1000);
}

}  // namespace

bool Init() {
    off.settings = pdb::Offset("UEngine", "GameUserSettings");
    off.quality = pdb::Offset("UGameUserSettings", "ScalabilityQuality");
    off.density = pdb::Offset("UShooterGameUserSettings", "GroundClutterDensity");
    fnApply = reinterpret_cast<ApplyFn>(pdb::Address("UShooterGameUserSettings::ApplySettings", 1));
    if (off.settings < 0 || off.quality < 0 || off.density < 0 || !fnApply || pdb::SizeOf("Scalability::FQualityLevels") != sizeof(Levels)) {
        log::Error("grass: symbols missing");
        fnApply = nullptr;
        return false;
    }
    return true;
}

void Update() {
    if (!fnApply) return;
    void* world = ue::World();
    if (world != g_world) g_world = world, g_since = 0, g_done = false;
    if (g_done || !world || !ue::LocalPawn()) return;
    const double now = Clock();
    if (!g_since) g_since = now;
    if (now - g_since < kAfter) return;
    g_done = true;
    Refresh();
}

}  // namespace af::grass
