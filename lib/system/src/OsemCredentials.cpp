#include "OsemCredentials.h"

#include <string.h>

#include "PersistentStore.h"
#include "SystemInfo.h"

namespace osemreg {

bool load(osem::Registration& out) {
  osem::clear(out);
  const size_t len = persist::readSecret(persist::secret::kOsem, reinterpret_cast<uint8_t*>(&out), sizeof(out));
  if (len == sizeof(out) && osem::isValid(out)) return true;
  osem::clear(out);
  return false;
}

bool isSet() {
  auto reg = sysinfo::makeTemp<osem::Registration>();
  return reg && load(*reg);
}

bool save(const osem::Registration& reg) {
  return osem::isValid(reg) &&
         persist::setSecret(persist::secret::kOsem, reinterpret_cast<const uint8_t*>(&reg), sizeof(reg));
}

bool clear() { return persist::removeSecret(persist::secret::kOsem); }

}  // namespace osemreg
