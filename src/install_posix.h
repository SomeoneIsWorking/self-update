// install_posix.h — what the Linux and the macOS installer share.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace self_update {

// How this process was started, its own name first.
std::vector<std::string> &arguments();

// The file or folder is on the disk, not only in memory. Why not, else empty.
std::string flush(const std::filesystem::path &path);

// Starts `program`, which names its version in the file `answer` and ends. Empty when it is
// `version`, else why the new version is no use here.
std::string ask_version(const std::filesystem::path &program, char *const *argv, char *const *env,
                        const std::filesystem::path &answer, const std::string &version);

} // namespace self_update
