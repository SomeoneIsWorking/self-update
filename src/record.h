// record.h — what an update leaves in its working folder, so that any later start knows how far it
// came: which version replaces which, and how often the new one started without working.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace self_update {

struct Record {
  std::string from;
  std::string to;
  // Files are being moved over the old ones (Windows; elsewhere it is one rename).
  bool replacing = false;
  // Starts of `to` that did not reach confirm_started().
  int starts = 0;
  // Windows: where in the unpacked package the new program lies.
  std::string program;
  // Windows: the package's files, relative to the program's folder, the program itself last.
  std::vector<std::string> files;
};

// The record in `work`; nothing when there is none or it cannot be read.
std::optional<Record> read_record(const std::filesystem::path &work);
// Written whole or not at all. Why it was not, else empty.
std::string write_record(const std::filesystem::path &work, const Record &record);
void remove_record(const std::filesystem::path &work);

enum class Next : std::uint8_t {
  Clean,   // no update is under way for this version: the working folder goes
  Watch,   // the new version runs, not yet confirmed: count this start
  GoBack,  // the new version started before and never worked: the old one returns
  Restore, // cut off while files were moved: the old ones return
};

// What a start of `version` does about the record it finds.
Next next_step(const std::optional<Record> &record, std::string_view version);

// `text` in `file`, whole or not at all. Why it was not, else empty.
std::string write_whole(const std::filesystem::path &file, std::string_view text);
std::optional<std::string> read_small(const std::filesystem::path &file);

} // namespace self_update
