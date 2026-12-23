#include "record.h"

#include "lucent/json.h"
#include "lucent/text.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace self_update {
namespace {

namespace fs = std::filesystem;

constexpr const char *kRecordName = "record.json";
constexpr std::uintmax_t kSmallBytes = std::uintmax_t{4} * 1024 * 1024;
// A second start that never worked is no accident of the first.
constexpr int kStartsGiven = 1;

// A path of the package stays inside the program's folder.
bool stays_inside(const std::string &file) {
  const fs::path path = fs::path{std::u8string{file.begin(), file.end()}};
  return !file.empty() && path.is_relative() && !path.has_root_name() &&
         std::ranges::none_of(path, [](const fs::path &part) {
           return part == "..";
         });
}

} // namespace

std::optional<std::string> read_small(const fs::path &file) {
  std::error_code ec;
  const std::uintmax_t size = fs::file_size(file, ec);
  if (ec || size > kSmallBytes) {
    return std::nullopt;
  }
  std::ifstream in{file, std::ios::binary};
  std::string text{std::istreambuf_iterator<char>{in}, {}};
  return in.bad() || !in.is_open() ? std::nullopt : std::optional{std::move(text)};
}

std::string write_whole(const fs::path &file, std::string_view text) {
  fs::path fresh = file;
  fresh += ".new";
  {
    std::ofstream out{fresh, std::ios::binary | std::ios::trunc};
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) {
      std::error_code ignored;
      fs::remove(fresh, ignored);
      return "cannot write " + lucent::text::utf8(file);
    }
  }
  std::error_code ec;
  fs::rename(fresh, file, ec);
  return ec ? "cannot write " + lucent::text::utf8(file) + ": " + ec.message() : std::string{};
}

std::optional<Record> read_record(const fs::path &work) {
  const std::optional<std::string> text = read_small(work / kRecordName);
  std::string error;
  const std::optional<lucent::json::Value> document =
      text ? lucent::json::parse(*text, error) : std::nullopt;
  if (!document) {
    return std::nullopt;
  }
  Record record;
  const auto string_in = [&document](std::string_view key) {
    const lucent::json::Value *value = document->find(key);
    const std::string *found = value != nullptr ? value->string() : nullptr;
    return found != nullptr ? *found : std::string{};
  };
  record.from = string_in("from");
  record.to = string_in("to");
  record.program = string_in("program");
  if (!record.program.empty() && !stays_inside(record.program)) {
    return std::nullopt;
  }
  const lucent::json::Value *replacing = document->find("replacing");
  record.replacing =
      replacing != nullptr && replacing->boolean() != nullptr && *replacing->boolean();
  const lucent::json::Value *starts = document->find("starts");
  record.starts = starts != nullptr ? static_cast<int>(starts->integer().value_or(0)) : 0;
  const lucent::json::Value *files = document->find("files");
  if (files != nullptr && files->array() != nullptr) {
    for (const lucent::json::Value &file : *files->array()) {
      if (file.string() == nullptr || !stays_inside(*file.string())) {
        return std::nullopt;
      }
      record.files.push_back(*file.string());
    }
  }
  return record.from.empty() || record.to.empty() ? std::nullopt : std::optional{std::move(record)};
}

std::string write_record(const fs::path &work, const Record &record) {
  using lucent::text::json_quote;
  std::string text = "{\"from\": " + json_quote(record.from) +
                     ", \"to\": " + json_quote(record.to) +
                     ", \"program\": " + json_quote(record.program) +
                     ", \"replacing\": " + (record.replacing ? "true" : "false") +
                     ", \"starts\": " + std::to_string(record.starts) + ", \"files\": [";
  for (const std::string &file : record.files) {
    text += (text.ends_with('[') ? "" : ", ") + json_quote(file);
  }
  return write_whole(work / kRecordName, text + "]}\n");
}

void remove_record(const fs::path &work) {
  std::error_code ignored;
  fs::remove(work / kRecordName, ignored);
}

Next next_step(const std::optional<Record> &record, std::string_view version) {
  if (!record) {
    return Next::Clean;
  }
  if (version == record->to) {
    return record->starts >= kStartsGiven ? Next::GoBack : Next::Watch;
  }
  return record->replacing && version == record->from ? Next::Restore : Next::Clean;
}

} // namespace self_update
