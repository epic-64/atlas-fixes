// Stand-in for game/skills.cpp in the offline preview: requests are printed, and carried out
// on the sample.
#include <cstdio>

#include "game/skills.h"
#include "skills_sample.h"

namespace af::skills {

void Learn(std::vector<const void*> classes) {
    printf("skills: learn %zu skills\n", classes.size());
    preview::Learn(std::move(classes));
}

}  // namespace af::skills
