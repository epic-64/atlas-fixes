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

}  // namespace af::camps
