#include "network_app.h"
#include "network_devices.h"
#include "network_internal.h"

#include <string.h>

#include "core_sdk/runtime.h"

/* The GUI has screens for "network [list]", "network info [<connection>]",
 * "network devices", "network mobile", and "network vlan". */
int network_app_main(int argc, char **argv) {
    const char *command = argc > 1 ? argv[1] : "list";

    bool list = strcmp(command, "list") == 0 && argc <= 2;
    bool info = strcmp(command, "info") == 0 && argc <= 3;
    bool mobile = strcmp(command, "mobile") == 0 && argc == 2;

    if (strcmp(command, "vlan") == 0 && argc <= 3) {
        return network_app__vlan(runtime__is_gui_requested(), argc == 3 ? argv[2] : NULL);
    }

    if (runtime__is_gui_requested() && strcmp(command, "devices") == 0 && argc == 2) {
        return network_devices__show();
    }

    if (!runtime__is_gui_requested() || !(list || info || mobile)) return network_app__cli(argc, argv);

    if (mobile) return network_app__mobile_gui();

    if (list || argc < 3) return network_app__list_gui();

    netif__info_t found;
    int id = network_app__find(argv[2], &found);
    return id >= 0 ? network_app__interface_gui(id) : network_app__missing_gui(argv[2]);
}
