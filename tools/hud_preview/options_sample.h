#pragma once

#include <string>

#include "game/state.h"

namespace af::preview {

// The options menu with a few settings changed: "options" with any of: plain, picture, note,
// waiting, sailing; then "#<category>" or "?<search>".
void LoadOptions(const std::string& scenario, state::Snapshot& s);
// Carries out what the screen asked for, on the sample.
void ApplyOptions(state::Options& s);

}  // namespace af::preview
