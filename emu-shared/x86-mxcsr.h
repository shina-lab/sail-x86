#pragma once

#include "integers.h"

struct MXCSRState {
  u32 mxcsr = 0x1F80;
  u32 pending_flags = 0; // Arithmetic results awaiting collection by Sail.
};
