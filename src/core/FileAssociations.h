#pragma once

#include <string>
#include <vector>

namespace FileAssociations {
bool setEnabled(bool enabled, const std::vector<std::string>& extensions, std::string& error);
}