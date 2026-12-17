#pragma once

#include "OsemRegistration.h"

// The box's openSenseMap registration as one secret in NVS (plan §4.8.2, §5.1). It contains the
// access token of the box, so only its ids may be shown.

namespace osemreg {

bool isSet();
// False if nothing (valid) is stored; `out` is cleared then.
bool load(osem::Registration& out);
bool save(const osem::Registration& reg);
bool clear();

}  // namespace osemreg
