#pragma once

#include "mquickjs.h"

JSValue native_tone(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_playFile(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
