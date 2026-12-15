// The preview shows made-up talk (see main.cpp): nobody listens or answers.
#include <chrono>

#include "talk/talk.h"

namespace af::talk {

void StartListening() {}
void StopListening(bool) {}
void Say(std::string) {}
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

}  // namespace af::talk
