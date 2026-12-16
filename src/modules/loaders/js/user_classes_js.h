#ifndef __USER_CLASSES_JS_H__
#define __USER_CLASSES_JS_H__

// MUST BE IN THE SAME ORDER AS IN THE mqjs_stdlib.c FILE they cannot be guarded by #ifdef LITE_VERSION
//
// The generated js_c_finalizer_table holds one entry per *registered* class
// with a finalizer, in registration order, and mquickjs indexes it with
// class_id - JS_CLASS_USER. So the registered classes must be numbered from
// JS_CLASS_USER + 0 with no gaps, and every one of them needs a finalizer;
// classes still under #if 0 in mqjs_stdlib.c go after them.
#define JS_CLASS_SPRITE (JS_CLASS_USER + 0)
#define JS_CLASS_TEXTVIEWER (JS_CLASS_USER + 1)
/* total number of registered classes */
#define JS_CLASS_COUNT (JS_CLASS_USER + 2)

/* Not registered yet (#if 0 in mqjs_stdlib.c). */
#define JS_CLASS_TIMERS_STATE (JS_CLASS_USER + 2)
#define JS_CLASS_GIF (JS_CLASS_USER + 3)
#define JS_CLASS_BUFFER (JS_CLASS_USER + 4)

#endif
