#pragma once

#include <string>

// Regular pirate ships on the open sea, where the plain game has the Ships of the Damned.
//
// So far only a test: puts one pirate sloop into the water near the player and writes what it
// does to the log.

namespace af::pirates {

bool Init();
void Update();  // game thread, every tick

void SpawnTestShip();      // any thread; done on the next tick
std::string TestStatus();  // any thread; one line on how the test is going, or empty

}  // namespace af::pirates
