#pragma once

#include <string>

// Sailors' camps: a while after the player places a shipyard, a camp appears near it, a campfire
// with sailors looking for work, hired directly by handing them coins. Kept out of the save and put
// back on loading; new sailors turn up a while after one is hired.
//
// Also tests: a Crew Recruiter in front of the player, and sailors for hire placed right there.

namespace af::camps {

bool Init();
void Update();  // game thread, every tick

// Any thread; done on the next tick. They take the place of the ones before.
void PlaceTestRecruiter();
void PlaceTestSailors();
std::string TestStatus();   // any thread; one line on how the test is going, or empty

// For others that place things in the world (game thread; null or false if it can't).
void* LoadActorClass(const wchar_t* path);
bool GroundAt(void* world, const float from[3], float ground[3]);  // below or a little above `from`, not in water
void* SpawnActorAt(void* world, void* cls, const float at[3], float yaw);
// The ground anywhere from `above` cm over `from` to `below` cm under it; false in water or none.
bool GroundBetween(void* world, const float from[3], float above, float below, float ground[3], float dry = 50);
// A creature or person of class `cls` at `at` (on the ground: lifted to stand on it), at `level`
// (0: as the game picks), standing guard where it is.
void* SpawnCreatureAt(void* world, void* cls, const float at[3], float yaw, int level);
// A plain mesh from the game ("/Game/.../SM_X.SM_X"), stood on the ground at `at`.
void* SpawnMeshAt(void* world, const wchar_t* mesh, const float at[3], float yaw);
void RemoveActor(void* actor);  // destroys it if it's still there
bool IsDead(const void* character);
// The sea at x, y: its surface, and how deep it is there (cm; 0 on land, 1e6 where no bottom is found).
bool Sea(void* world, float x, float y, float& surface, float& depth);
// The actor's bounding box: middle and half size.
bool Bounds(void* actor, float origin[3], float extent[3]);
// Whether any structure of team `team` stands within `radius` cm of `at`.
bool BuiltNear(void* world, const float at[3], float radius, int team);

}  // namespace af::camps
