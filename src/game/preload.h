#pragma once

// Classes loaded without stopping the game. StaticLoadClass reads a class's package and all it
// pulls in (meshes, sounds...) from disk right away, on the game thread: the first campfire a
// sailor built froze the game for 14 s. Here the package is asked for with LoadPackageAsync, the
// engine reads it over the next frames, and the class is kept loaded (in the root set) once it's
// there.

namespace af::preload {

bool Init();

// Game thread. Classes wanted soon: their packages start loading once a world is up.
void Want(const wchar_t* path);
// Game thread. The class at `path` ("/Game/.../X.X_C") if it's loaded; else null, and its package
// starts loading if it hasn't.
void* Class(const wchar_t* path);
void Update();  // game thread, every tick

}  // namespace af::preload
