#pragma once

// Which bundle a packaged app runs: the one it shipped with, or a JavaScript
// update staged in its data directory. See
// openspec/changes/add-js-updates/design.md, "Staging and launch".
//
// `<data>/updates/` holds:
//   next/     a downloaded, verified update for the next launch; its
//             update.json is written last, so a half-staged one has none
//   current/  the update that runs
//   pending   present while a launch of current/ hasn't rendered yet; if it is
//             still there at the next launch, that launch failed
//   abandoned the id of the last update given up on, so it isn't fetched again
//
// Everything is checked on every launch, not only when downloaded: anything
// that can write the person's files can rewrite this directory in between.

#include "AppIdentity.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace basalt::updates {

struct Choice {
  // What to run. The shipped bundle unless an update passed every check.
  std::string bundlePath;
  bool isUpdate = false;
  std::string updateId;
  std::int64_t published = 0;
  // Why an update present in the directory was not run, for the log; empty
  // when it ran or there was none.
  std::string refused;
};

// Runs the promote, abandon and verify steps against `updatesDir` and returns
// what to run. An identity with no update address or key leaves the directory
// untouched and answers the shipped bundle.
Choice chooseBundle(const std::string &shippedBundle, const AppIdentity &identity,
                    const std::filesystem::path &updatesDir);

// The bundle has rendered: the chosen update started, so it is no longer
// pending. Called from the first applied mount; harmless when no update ran.
void markStarted();

// The choice made at launch, for JavaScript asking what it runs.
const Choice &launchChoice();

} // namespace basalt::updates
