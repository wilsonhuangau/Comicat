#pragma once

#include <string>

namespace yomi {
// "0.1.0"
const char* appVersion();
// "v0.1.0 · 11-23 14:31": version plus build time, to tell builds apart on the device.
std::string versionLabel();
}  // namespace yomi
