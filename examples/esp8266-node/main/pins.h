// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>

/* Never multiplex UART0 (1,3), flash (6..11), BOOT (0) or GPIO15.
 * GPIO2 is the active-low onboard LED; leave its reset strap alone at boot. */
static inline bool oc_gpio_allowed(int pin)
{
    return pin == 2 || pin == 4 || pin == 5 || (pin >= 12 && pin <= 14) || pin == 16;
}

static inline bool oc_pulls_supported(int pin, bool up, bool down)
{
    return pin == 16 ? !up : !down;
}
