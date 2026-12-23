#include "install.h"

#include <cstdlib>

namespace self_update {

void checkpoint(std::string_view name) {
  if (environment("SELF_UPDATE_DIE_AT") == name) {
    std::_Exit(99);
  }
}

} // namespace self_update
