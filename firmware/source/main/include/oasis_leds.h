#pragma once

#if defined(OASIS_HW_UROS)
#include "oasis_leds_uros.h"
#elif defined(OASIS_HW_ERIS)
#include "oasis_leds_eris.h"
#else
#error "No hardware variant selected. Build with: idf.py -DOASIS_HARDWARE_VARIANT=ERIS build  (or UROS)"
#endif
