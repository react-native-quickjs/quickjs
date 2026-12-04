/*
 * Copyright (c) Ammar Ahmed.
 * SPDX-License-Identifier: MIT
 *
 * RNQJS-FIX: engine-drift shim.
 *
 * The vendored node-api layer (cpp/vendor/quickjs-api.c) was written against a
 * private fork of quickjs-ng carrying four extra public functions in a block
 * marked "CUSTOM" at the bottom of quickjs.c. Our vendor/quickjs-ng is
 * the same upstream release (0.15.1) but WITHOUT that block. Rather than land
 * an engine patch for four functions, we re-express three of them (the fourth
 * is unused) in terms of the public API. See docs/napi-port.md.
 *
 * This header is force-included into quickjs-api.c by the build (-include), so
 * the vendored source itself stays byte-identical to its origin.
 */
#ifndef RNQJS_QJS_CUSTOM_COMPAT_H
#define RNQJS_QJS_CUSTOM_COMPAT_H

#include <quickjs.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Origin: `p->class_id == JS_CLASS_ARRAY_BUFFER || == JS_CLASS_SHARED_ARRAY_BUFFER`.
 *
 * CORRECTION (2026-07-26). An earlier version of this shim narrowed this to
 * ArrayBuffer only, on the reasoning that Node's napi_is_arraybuffer is V8's
 * IsArrayBuffer and therefore false for a SharedArrayBuffer. That reasoning was
 * right about napi_is_arraybuffer and WRONG as a blanket rule, because Node
 * decides per-function, not once. Reading src/js_native_api_v8.cc of Node 27:
 *
 *   narrow (ArrayBuffer only)   napi_is_arraybuffer            :3317
 *                               napi_detach_arraybuffer        :3941
 *                               napi_is_detached_arraybuffer   :3962
 *   broad  (AB or SAB)          napi_get_arraybuffer_info      :3411/3421
 *                               napi_create_typedarray         :3556/3558
 *                               napi_create_dataview           :3661/3663
 *
 * The narrowing therefore broke three of Node's drivers
 * (test_sharedarraybuffer/test.js, test_typedarray/test_sharedarraybuffer.js,
 * test_typedarray/test.js), which failed with "An arraybuffer was expected"
 * (MEASURED). This shim is now restored to the ORIGIN semantics -- broad -- and
 * the three narrow call sites in quickjs-api.c call JS_IsArrayBuffer directly,
 * each marked RNQJS-FIX(sab-breadth).
 *
 * quickjs-ng 0.15.1 has no public predicate for SharedArrayBuffer and does not
 * export JS_CLASS_SHARED_ARRAY_BUFFER, so the class id is derived once from a
 * throwaway zero-length instance and cached. Built-in class ids are
 * compile-time constants in quickjs-ng (see the JS_CLASS_* enum in quickjs.c),
 * identical for every runtime in the process, so a process-wide cache is
 * correct; a benign race can only compute the same value twice.
 */
static inline JSClassID rnqjs_shared_arraybuffer_class_id(JSContext *ctx) {
    static JSClassID cached = 0;
    if (cached != 0)
        return cached;
    /* Never run the derivation while an exception is in flight: it would be
     * clobbered by the constructor call below. */
    if (JS_HasException(ctx))
        return 0;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, global, "SharedArrayBuffer");
    JS_FreeValue(ctx, global);
    if (!JS_IsConstructor(ctx, ctor)) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    JSValue len = JS_NewInt32(ctx, 0);
    JSValue inst = JS_CallConstructor(ctx, ctor, 1, (JSValueConst *)&len);
    JS_FreeValue(ctx, len);
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(inst)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    cached = JS_GetClassID(inst);
    JS_FreeValue(ctx, inst);
    return cached;
}

static inline int JS_IsSharedArrayBuffer2(JSContext *ctx, JSValueConst val) {
    if (!JS_IsObject(val))
        return 0;
    JSClassID sab = rnqjs_shared_arraybuffer_class_id(ctx);
    return sab != 0 && JS_GetClassID(val) == sab;
}

static inline int JS_IsArrayBuffer2(JSContext *ctx, JSValueConst val) {
    if (JS_IsArrayBuffer(val))
        return 1;
    return JS_IsSharedArrayBuffer2(ctx, val);
}

/* Origin: js_new_string16_len(). Upstream 0.15.1 exposes exactly this as
 * JS_NewStringUTF16 (same semantics, including lone-surrogate preservation). */
static inline JSValue JS_NewString16(JSContext *ctx, const uint16_t *buf, int len) {
    return JS_NewStringUTF16(ctx, buf, len < 0 ? 0 : (size_t)len);
}

/*
 * Origin: js_weakref_deref(ctx, this_val, 0, NULL) — the internal C body of
 * WeakRef.prototype.deref. There is no public equivalent, so we call the
 * method through JS. Semantically identical (WeakRef.prototype.deref is not
 * observable-side-effecting) at the cost of one property load plus one call.
 * Used only on the napi_reference slow path for weak references, so the cost
 * is not on any hot path.
 *
 * Returns JS_UNDEFINED for a cleared target, JS_EXCEPTION on failure.
 */
static inline JSValue JS_WeakRef_Deref(JSContext *ctx, JSValueConst this_val) {
    JSValue fn, ret;
    if (!JS_IsObject(this_val))
        return JS_UNDEFINED;
    fn = JS_GetPropertyStr(ctx, this_val, "deref");
    if (JS_IsException(fn))
        return fn;
    if (!JS_IsFunction(ctx, fn)) {
        JS_FreeValue(ctx, fn);
        return JS_UNDEFINED;
    }
    ret = JS_Call(ctx, fn, this_val, 0, NULL);
    JS_FreeValue(ctx, fn);
    return ret;
}

/* JS_GetPropertyInt64_2 was a pass-through to JS_GetPropertyInt64 and is unused
 * by quickjs-api.c; intentionally not provided. */

#ifdef __cplusplus
}
#endif

#endif /* RNQJS_QJS_CUSTOM_COMPAT_H */
