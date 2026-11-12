#pragma once

#include <string>

namespace pf {

class Renderer;

// Runs one isolated .pforge regression sample at a time and writes a separate
// profile/state log for each. Returns false if any sample fails.
bool runRegressionSampleSuite(Renderer &renderer, const std::string &audioPath,
                              std::string *error);

}  // namespace pf
