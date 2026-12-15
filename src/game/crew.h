#pragma once

// The crew for talking to (src/talk): who's within earshot and what they're doing, and the orders
// they're given. Only in the player's own world; on servers it stays out of the way.
namespace af::crew {

bool Init();    // after ue::Resolve()
void Update();  // game thread, every tick

}  // namespace af::crew
