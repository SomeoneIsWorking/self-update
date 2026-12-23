// windows_text.h — UTF-8 to and from the UTF-16 that Windows calls take.
#pragma once

#include "lucent/text.h"

#include <string>
#include <string_view>

namespace self_update {

inline std::wstring wide(std::string_view text) {
  const std::u16string units = lucent::text::utf8_to_utf16(text);
  return {units.begin(), units.end()};
}

inline std::string narrow(std::wstring_view text) {
  return lucent::text::utf16_to_utf8(std::u16string{text.begin(), text.end()});
}

} // namespace self_update
