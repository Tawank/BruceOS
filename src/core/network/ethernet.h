#pragma once

#include <stdbool.h>

/* Starts the board's onboard Ethernet interface, if present. */
void ethernet__start(void);
bool ethernet__bridge_available(void);
bool ethernet__set_promiscuous(bool enabled);
