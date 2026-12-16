#pragma once

#include <stdint.h>

#include "mquickjs.h"

/* State one script keeps between native calls. Each script process has its
 * own; the loader points the VM's context opaque at it. */
typedef struct {
    uint8_t text_align; /* Bruce firmware API setTextAlign(): 0 left, 1 centre, 2 right. */
} js_state_t;

static inline js_state_t *js_state(JSContext *ctx) { return (js_state_t *)JS_GetContextOpaque(ctx); }
