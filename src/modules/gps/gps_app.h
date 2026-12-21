#pragma once

#define GPS_APP__INTERVAL_MS 1000u
#define GPS_APP__MAX_FIX_AGE_MS 3000u

int gps_app_main(int argc, char **argv);
int gps_tracker_app__run(int argc, char **argv);
