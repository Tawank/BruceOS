#include "bluetooth_js.h"
#include "native_helpers_js.h"
#include "core_sdk/bluetooth_gatt.h"
#include "core_sdk/bluetooth.h"
#include "core_sdk/memory.h"

#include <stdio.h>
#include <string.h>

static JSValue bluetooth_js__devices(JSContext *ctx, bool saved) {
    bluetooth__device_t *devices = memory__calloc(32, sizeof(*devices));
    if (!devices) return JS_ThrowInternalError(ctx, "BLE scan allocation failed");
    int count = saved ? bluetooth__bonded_devices(devices, 32) : bluetooth__scan_ble(devices, 32, 0);
    if (count < 0) {
        memory__free(devices);
        return JS_ThrowInternalError(ctx, "BLE scan failed: %d", count);
    }
    JSGCRef array, item;
    JS_PushGCRef(ctx, &array);
    array.val = JS_NewArray(ctx, count);
    for (int i = 0; i < count && !JS_IsException(array.val); i++) {
        const uint8_t *a = devices[i].address;
        char address[18];
        snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
        JS_PushGCRef(ctx, &item);
        item.val = JS_NewObject(ctx);
        JSValue name = JS_NewString(ctx, devices[i].name);
        bool failed = JS_IsException(item.val) || JS_IsException(name) ||
                      JS_IsException(JS_SetPropertyStr(ctx, item.val, "name", name));
        JSValue mac = JS_NewString(ctx, address);
        failed = failed || JS_IsException(mac) ||
                 JS_IsException(JS_SetPropertyStr(ctx, item.val, "address", mac)) ||
                 JS_IsException(JS_SetPropertyStr(ctx, item.val, "type", JS_NewInt32(ctx, devices[i].address_type))) ||
                 JS_IsException(JS_SetPropertyStr(ctx, item.val, "rssi", JS_NewInt32(ctx, devices[i].rssi))) ||
                 JS_IsException(JS_SetPropertyUint32(ctx, array.val, i, item.val));
        JS_PopGCRef(ctx, &item);
        if (failed) array.val = JS_EXCEPTION;
    }
    memory__free(devices);
    return JS_PopGCRef(ctx, &array);
}

JSValue native_bleScan(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    return bluetooth_js__devices(ctx, false);
}

JSValue native_bleBonded(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    return bluetooth_js__devices(ctx, true);
}

static bool bluetooth_js__peer(JSContext *ctx, int argc, JSValue *argv, bluetooth__device_t *device) {
    if (argc < 2 || !JS_IsString(ctx, argv[0]) || !JS_IsNumber(ctx, argv[1])) return false;
    JSCStringBuf buf;
    int type;
    if (JS_ToInt32(ctx, &type, argv[1]) || type < 0 || type > 1 ||
        bluetooth__parse_address(JS_ToCString(ctx, argv[0], &buf), device->address) != BRUCE_OK) return false;
    device->address_type = type;
    return true;
}

JSValue native_bleForget(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    bluetooth__device_t device = {0};
    if (!bluetooth_js__peer(ctx, argc, argv, &device)) return JS_ThrowTypeError(ctx, "bluetooth.forget(address, type)");
    return JS_NewInt32(ctx, bluetooth__forget(&device));
}

JSValue native_bleConnect(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    bluetooth__device_t device = {0};
    if (!bluetooth_js__peer(ctx, argc, argv, &device)) return JS_ThrowTypeError(ctx, "bluetooth.connect(address, type)");
    if (argc < 3 || JS_IsUndefined(argv[2])) return JS_NewInt32(ctx, bluetooth__connect(&device, BLUETOOTH_LINK_CONNECT));
    JSCStringBuf buf;
    const char *mode = JS_ToCString(ctx, argv[2], &buf);
    if (!mode) return JS_EXCEPTION;
    bluetooth__link_mode_t action;
    if (!strcmp(mode, "keyboard")) action = BLUETOOTH_LINK_KEYBOARD;
    else if (!strcmp(mode, "pair")) action = BLUETOOTH_LINK_PAIR;
    else if (!strcmp(mode, "connect")) action = BLUETOOTH_LINK_CONNECT;
    else return JS_ThrowTypeError(ctx, "Expected connect, pair or keyboard");
    return JS_NewInt32(ctx, bluetooth__connect(&device, action));
}

JSValue native_bleStatus(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    bluetooth__link_t link;
    bruce_result_t result = bluetooth__link_status(&link);
    if (result != BRUCE_OK) return JS_NewInt32(ctx, result);
    return JS_NewInt32(ctx, link.state == BLUETOOTH_LINK_IDLE ? (int)link.result : (int)link.state);
}

JSValue native_bleDisconnect(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    return JS_NewInt32(ctx, bluetooth__disconnect());
}

JSValue native_bleServices(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    int count = bluetooth_gatt__open();
    if (count < 0) return JS_ThrowInternalError(ctx, "BLE discovery failed: %d", count);
    JSGCRef array, row;
    JS_PushGCRef(ctx, &array);
    array.val = JS_NewArray(ctx, count);
    for (int i = 0; i < count && !JS_IsException(array.val); ++i) {
        bluetooth_gatt__item_t item;
        if (bluetooth_gatt__item(i, &item) != BRUCE_OK) {
            array.val = JS_ThrowInternalError(ctx, "BLE session ended");
            break;
        }
        JS_PushGCRef(ctx, &row);
        row.val = JS_NewObject(ctx);
        JSValue uuid = JS_NewString(ctx, item.uuid);
        bool failed = JS_IsException(row.val) || JS_IsException(uuid) ||
            JS_IsException(JS_SetPropertyStr(ctx, row.val, "uuid", uuid)) ||
            JS_IsException(JS_SetPropertyStr(ctx, row.val, "service", JS_NewInt32(ctx, item.service))) ||
            JS_IsException(JS_SetPropertyStr(ctx, row.val, "properties", JS_NewInt32(ctx, item.properties))) ||
            JS_IsException(JS_SetPropertyStr(ctx, row.val, "restricted", JS_NewBool(item.restricted))) ||
            JS_IsException(JS_SetPropertyUint32(ctx, array.val, i, row.val));
        JS_PopGCRef(ctx, &row);
        if (failed) array.val = JS_EXCEPTION;
    }
    if (JS_IsException(array.val)) bluetooth_gatt__close();
    return JS_PopGCRef(ctx, &array);
}

static JSValue bluetooth_js__value(JSContext *ctx, int index, bool next) {
    bluetooth_gatt__value_t value;
    int result = next ? bluetooth_gatt__take(&value) : bluetooth_gatt__read(index, &value);
    if (next && result == BRUCE_ERR_TIMEOUT) return JS_NULL;
    if (result != BRUCE_OK) return JS_ThrowInternalError(ctx, "BLE value failed: %d", result);
    char hex[BRUCE_GATT_MAX_VALUE * 2 + 1];
    static const char digits[] = "0123456789ABCDEF";
    for (int i = 0; i < value.length; ++i) {
        hex[2*i] = digits[value.data[i] >> 4];
        hex[2*i + 1] = digits[value.data[i] & 15];
    }
    hex[2*value.length] = 0;
    JSGCRef obj;
    JS_PushGCRef(ctx, &obj);
    obj.val = JS_NewObject(ctx);
    JSValue data = JS_NewString(ctx, hex);
    if (JS_IsException(obj.val) || JS_IsException(data) ||
        JS_IsException(JS_SetPropertyStr(ctx, obj.val, "hex", data)) ||
        JS_IsException(JS_SetPropertyStr(ctx, obj.val, "index", JS_NewInt32(ctx, value.index))))
        obj.val = JS_EXCEPTION;
    return JS_PopGCRef(ctx, &obj);
}

JSValue native_bleRead(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    int index;
    if (!argc || !JS_IsNumber(ctx, argv[0]) || JS_ToInt32(ctx, &index, argv[0]))
        return JS_ThrowTypeError(ctx, "bluetooth.read(index)");
    return bluetooth_js__value(ctx, index, false);
}

JSValue native_bleWatch(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    int index;
    if (argc < 2 || !JS_IsNumber(ctx, argv[0]) || JS_ToInt32(ctx, &index, argv[0]) || !JS_IsBool(argv[1]))
        return JS_ThrowTypeError(ctx, "bluetooth.watch(index, enable)");
    return JS_NewInt32(ctx, bluetooth_gatt__watch(index, JS_ToBool(ctx, argv[1])));
}

JSValue native_bleNext(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    return bluetooth_js__value(ctx, 0, true);
}

JSValue native_bleClose(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    bluetooth_gatt__close();
    return JS_UNDEFINED;
}

JSValue native_bleWrite(JSContext *ctx, JSValue *self, int argc, JSValue *argv) {
    int index, delay = 0;
    bool timed = argc > 2 && !JS_IsUndefined(argv[2]);
    if (argc < 2 || !JS_IsNumber(ctx, argv[0]) || JS_ToInt32(ctx, &index, argv[0]) ||
        !JS_IsTypedArray(ctx, argv[1]) || (timed && (argc < 4 || !JS_IsTypedArray(ctx, argv[2]) ||
        !JS_IsNumber(ctx, argv[3]) || JS_ToInt32(ctx, &delay, argv[3]) || delay <= 0)))
        return JS_ThrowTypeError(ctx, "bluetooth.write(index, bytes[, followUp, delayMs])");
    size_t length = 0, after_length = 0;
    const uint8_t *bytes = (const uint8_t *)JS_GetTypedArrayBuffer(ctx, &length, argv[1]);
    const uint8_t *after = timed ? (const uint8_t *)JS_GetTypedArrayBuffer(ctx, &after_length, argv[2]) : NULL;
    if (!bytes || (timed && (!after || after_length != length)))
        return JS_ThrowTypeError(ctx, "Expected equal length byte arrays");
    return JS_NewInt32(ctx, bluetooth_gatt__write(index, bytes, length, after, delay));
}
