#pragma once

#include "core_sdk/external_modules.h"

int extmod_app_main(int argc, char **argv);
void extmod_app__gps(void);
void extmod_app__radio(bruce_external_radio_t radio);
void extmod_app__port(bruce_external_port_t type, const char *title);
void extmod_app__i2c(bruce_external_i2c_t type, const char *title);
bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting);
