#pragma once

// Staging a downloaded JavaScript update for the next launch, in the app's
// `<data>/updates/`. See basalt-core's native/core/JsUpdates.h for the layout
// and for what the next launch does with it.
//
// Files land in `next.partial/` as they arrive. Only when every one is there
// and the whole set verifies -- signature, runtime, age, each file's digest --
// is the manifest written, last, and the directory renamed to `next/`. So a
// download that stops halfway, or one that doesn't verify, is never promoted:
// the launch ignores a directory with no manifest.

#include "AppIdentity.h"

#include <filesystem>
#include <string>

namespace basalt::updates {

// Empties `next.partial/` for a new download.
bool beginStaging(const std::filesystem::path &updatesDir, std::string &error);

// Writes one file of the update into `next.partial/`. `path` must stay inside
// it (see isContainedPath); anything else is refused, not written.
bool stageFile(const std::filesystem::path &updatesDir, const std::string &path, const std::string &bytes,
               std::string &error);

// Verifies what was staged against `manifestJson` and `identity`, and if it
// passes writes the manifest and moves it to `next/`, replacing any update
// already waiting there. On failure `next.partial/` is removed and nothing is
// staged.
bool commitStaging(const std::filesystem::path &updatesDir, const std::string &manifestJson,
                   const AppIdentity &identity, std::string &error);

} // namespace basalt::updates
