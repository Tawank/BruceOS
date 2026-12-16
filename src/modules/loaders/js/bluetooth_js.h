#pragma once
#include "mquickjs.h"

JSValue native_bleScan(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
JSValue native_bleBonded(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
JSValue native_bleForget(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
JSValue native_bleConnect(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
JSValue native_bleStatus(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
JSValue native_bleDisconnect(JSContext *ctx, JSValue *self, int argc, JSValue *argv);
