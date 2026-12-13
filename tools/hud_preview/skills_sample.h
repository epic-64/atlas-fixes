#pragma once

// Skill trees for the offline preview. The real ones are the game's, so they aren't in this
// repository: point ATLAS_SKILLS at a tab-separated file to see them (see LoadSkills), else
// a small made-up tree is used.

#include <map>
#include <string>
#include <vector>

#include "game/state.h"

namespace af::preview {

// Fills `out`; `icons` gets a picture file for every icon pointer handed out.
void LoadSkills(state::Skills& out, std::map<const void*, std::string>& icons);

// Learns skills by class: the request is taken now and shows in `out` with the next Apply.
void Learn(std::vector<const void*> classes);
void ApplyLearned(state::Skills& out);

}  // namespace af::preview
