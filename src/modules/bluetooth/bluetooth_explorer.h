#pragma once

#include <stdbool.h>

/* Negative index lists services. Remote mode filters to saved readouts. */
int bluetooth_explorer__run(bool gui, bool remote, int index, bool monitor);
int bluetooth_explorer__desk(const char *action);
