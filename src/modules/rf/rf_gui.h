#pragma once

/* The RF app on screen: listens on module `name` (NULL: the first free
 * one) until closed, also in the background. */
int rf_gui__run(const char *name);
