/*
 * Copyright (c) Ammar Ahmed.
 * SPDX-License-Identifier: MIT
 *
 * ===========================================================================
 * RNQJS EXTENSIONS -- functions Node's node-api declares that the vendored
 * cpp/vendor/quickjs-api.c does not implement.
 * ===========================================================================
 *
 * This file is #included at the very end of cpp/vendor/quickjs-api.c, so it
 * sees that file's internal types (napi_env__, CreateScopedResult, the
 * CHECK_ARG family). That single #include line is the ONLY edit to the
 * vendored source, which keeps the delta greppable and the origin re-syncable.
 *
 * Every function here was added because a specific unmodified Node test in
 * test/js-native-api failed to build or link without it. The test that
 * motivates each one is named in its comment. Nothing here is speculative,
 * and nothing here returns napi_ok without doing the work -- a function that
 * lies about succeeding is worse than one that reports napi_generic_failure.
 *
 * Version gating follows Node's headers exactly: include/js_native_api.h is
 * Node's own file, so if a function is behind `#if NAPI_VERSION >= 10` there
 * it is behind the same guard here.
 */

#include "rnqjs_napi.h"

/* ------------------------------------------------------------------------ */
/* version management                                                       */
/* ------------------------------------------------------------------------ */

/*
 * Declared by Node but never implemented in the vendored source, so every
 * addon calling it failed to link. test_general/test_general.c calls it and
 * asserts the result is >= 8 and <= NAPI_VERSION.
 *
 * We report NAPI_VERSION -- the level the binding was compiled to claim --
 * rather than a hardcoded number, so the claim and the compiled surface can
 * never disagree. See docs/napi-parity.md for what that level actually
 * delivers.
 */
napi_status NAPI_CDECL napi_get_version(node_api_basic_env env,
                                        uint32_t *result) {
    CHECK_ARG(env)
    /* Node returns NODE_API_SUPPORTED_VERSION_MAX (10 as of Node 27.0), not
     * the compile-time NAPI_VERSION of the addon. We do the same, and the
     * constant is declared in rnqjs_napi.h so the claim has exactly one home.
     * See docs/napi-parity.md for what level 10 actually delivers here. */
    *result = RNQJS_NODE_API_SUPPORTED_VERSION_MAX;
    return napi_clear_last_error((napi_env)env);
}

/* ------------------------------------------------------------------------ */
/* errors: SyntaxError (NAPI_VERSION >= 9)                                  */
/* ------------------------------------------------------------------------ */

#if NAPI_VERSION >= 9

/*
 * Motivated by test_error/test_error.c, which calls both of these.
 *
 * RNQJS-FIX(real-error-constructors), 2026-07-26: these used to build a plain
 * Error and overwrite `name`, so the result was NOT `instanceof SyntaxError`.
 * That was recorded as an accepted deviation on the belief that Node's test
 * only checks `.name` -- which is wrong: test_error/test.js:113 does
 * `assert.ok(err instanceof SyntaxError)`. Both now go through
 * rnqjs_new_error_of_type (quickjs-api.c), which calls the real global
 * constructor, and the deviation is withdrawn.
 */
static napi_status rnqjs_make_named_error(napi_env env,
                                          const char *name,
                                          napi_value code,
                                          napi_value msg,
                                          napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(msg)
    CHECK_ARG(result)

    JSValue msgv = *(JSValue *)msg;
    RETURN_STATUS_IF_FALSE(JS_IsString(msgv), napi_string_expected)

    JSValue error = rnqjs_new_error_of_type(env, name);
    if (JS_IsException(error)) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);

    JS_SetPropertyStr(env->context, error, "message", JS_DupValue(env->context, msgv));
    if (code != NULL) {
        JSValue codev = *(JSValue *)code;
        RETURN_STATUS_IF_FALSE(JS_IsString(codev), napi_string_expected)
        JS_SetPropertyStr(env->context, error, "code", JS_DupValue(env->context, codev));
    }
    return CreateScopedResult(env, error, result);
}

napi_status NAPI_CDECL node_api_create_syntax_error(napi_env env,
                                                    napi_value code,
                                                    napi_value msg,
                                                    napi_value *result) {
    return rnqjs_make_named_error(env, "SyntaxError", code, msg, result);
}

napi_status NAPI_CDECL node_api_throw_syntax_error(napi_env env,
                                                   const char *code,
                                                   const char *msg) {
    CHECK_ARG(env)
    CHECK_ARG(msg)

    if (JS_HasException(env->context)) return napi_pending_exception;

    JSValue error = rnqjs_new_error_of_type(env, "SyntaxError");
    if (JS_IsException(error))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    JS_SetPropertyStr(env->context, error, "message", JS_NewString(env->context, msg));
    if (code != NULL)
        JS_SetPropertyStr(env->context, error, "code", JS_NewString(env->context, code));
    JS_Throw(env->context, error);
    return napi_clear_last_error(env);
}

#endif /* NAPI_VERSION >= 9 */

/* ------------------------------------------------------------------------ */
/* prototype mutation (NAPI_VERSION >= 9)                                   */
/* ------------------------------------------------------------------------ */

#if NAPI_VERSION >= 9

/* Motivated by test_general/test_general.c (`setPrototype`). */
napi_status NAPI_CDECL node_api_set_prototype(napi_env env,
                                              napi_value object,
                                              napi_value value) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(value)

    JSValue obj = *(JSValue *)object;
    JSValue proto = *(JSValue *)value;
    RETURN_STATUS_IF_FALSE(JS_IsObject(obj), napi_object_expected)
    RETURN_STATUS_IF_FALSE(JS_IsObject(proto) || JS_IsNull(proto), napi_object_expected)

    /* JS_SetPrototype returns <0 on error, 0 if the assignment was refused
     * (non-extensible target), 1 on success. Node throws for the refusal case;
     * napi_generic_failure with no pending exception is the closest honest
     * answer available through this API. */
    int r = JS_SetPrototype(env->context, obj, proto);
    if (r < 0) return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    if (r == 0) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    return napi_clear_last_error(env);
}

#endif /* NAPI_VERSION >= 9 */

/* ------------------------------------------------------------------------ */
/* property keys (NAPI_VERSION >= 10)                                       */
/* ------------------------------------------------------------------------ */

#if NAPI_VERSION >= 10

/*
 * Motivated by test_string/test_string.c.
 *
 * In V8 these differ from napi_create_string_* by interning the result into
 * the string table so that repeated property access avoids a hash. quickjs
 * interns strings used as property keys at the point of use (JS_ValueToAtom),
 * and exposes no way to pre-intern a JSValue that stays a JSValue. So these
 * are exact aliases of the corresponding napi_create_string_* functions:
 * semantically identical, without the performance benefit. Recorded as a
 * deviation in docs/napi-parity.md -- observable only as a missed
 * optimisation, never as a wrong answer.
 */
napi_status NAPI_CDECL node_api_create_property_key_latin1(napi_env env,
                                                           const char *str,
                                                           size_t length,
                                                           napi_value *result) {
    return napi_create_string_latin1(env, str, length, result);
}

napi_status NAPI_CDECL node_api_create_property_key_utf8(napi_env env,
                                                         const char *str,
                                                         size_t length,
                                                         napi_value *result) {
    return napi_create_string_utf8(env, str, length, result);
}

napi_status NAPI_CDECL node_api_create_property_key_utf16(napi_env env,
                                                          const char16_t *str,
                                                          size_t length,
                                                          napi_value *result) {
    return napi_create_string_utf16(env, str, length, result);
}

#endif /* NAPI_VERSION >= 10 */

/* ------------------------------------------------------------------------ */
/* external strings (NAPI_EXPERIMENTAL)                                     */
/* ------------------------------------------------------------------------ */

#if NAPI_VERSION >= 10

/*
 * Motivated by test_string/test_string.c.
 *
 * V8 can adopt a caller-owned buffer as the backing store of a string and call
 * `finalize_callback` when it is collected. quickjs strings own their storage
 * unconditionally; there is no external-string representation at all.
 *
 * Node's API anticipates exactly this: the `copied` out-parameter exists so an
 * engine may refuse to externalise and copy instead. We always copy and always
 * set *copied = true, and we run the finalizer IMMEDIATELY -- correct,
 * because after copying the caller's buffer is no longer referenced by anyone,
 * which is precisely what the finalizer is told.
 *
 * This is a real semantic difference from Node (the finalizer runs at copy
 * time, not at collection time) and is recorded in docs/napi-parity.md. It is
 * the behaviour Node's own test expects when copied === true.
 */
napi_status NAPI_CDECL
node_api_create_external_string_latin1(napi_env env,
                                       char *str,
                                       size_t length,
                                       node_api_basic_finalize finalize_callback,
                                       void *finalize_hint,
                                       napi_value *result,
                                       bool *copied) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    napi_status s = napi_create_string_latin1(env, str, length, result);
    if (s != napi_ok) return s;
    if (copied) *copied = true;
    if (finalize_callback) finalize_callback((node_api_basic_env)env, str, finalize_hint);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL
node_api_create_external_string_utf16(napi_env env,
                                      char16_t *str,
                                      size_t length,
                                      node_api_basic_finalize finalize_callback,
                                      void *finalize_hint,
                                      napi_value *result,
                                      bool *copied) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    napi_status s = napi_create_string_utf16(env, str, length, result);
    if (s != napi_ok) return s;
    if (copied) *copied = true;
    if (finalize_callback) finalize_callback((node_api_basic_env)env, str, finalize_hint);
    return napi_clear_last_error(env);
}

#endif /* NAPI_VERSION >= 10 */

/* --------------------------------------------------------------------- */
/* object construction with a prototype (NAPI_EXPERIMENTAL)              */
/* --------------------------------------------------------------------- */

#ifdef NAPI_EXPERIMENTAL

/*
 * Motivated by test_object/test_object.c.
 *
 * V8 uses this to build an object and its shape in one step. quickjs has no
 * equivalent bulk path through the public API, so this is the straightforward
 * loop. Same observable result, without the shape-construction saving.
 */
napi_status NAPI_CDECL
node_api_create_object_with_properties(napi_env env,
                                       napi_value prototype_or_null,
                                       napi_value *property_names,
                                       napi_value *property_values,
                                       size_t property_count,
                                       napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    if (property_count > 0) {
        CHECK_ARG(property_names)
        CHECK_ARG(property_values)
    }

    JSValue obj;
    if (prototype_or_null == NULL) {
        obj = JS_NewObject(env->context);
    } else {
        JSValue proto = *(JSValue *)prototype_or_null;
        RETURN_STATUS_IF_FALSE(JS_IsObject(proto) || JS_IsNull(proto), napi_object_expected)
        obj = JS_NewObjectProto(env->context, proto);
    }
    if (JS_IsException(obj))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);

    for (size_t i = 0; i < property_count; i++) {
        JSValue key = *(JSValue *)property_names[i];
        JSValue val = *(JSValue *)property_values[i];
        JSAtom atom = JS_ValueToAtom(env->context, key);
        if (atom == JS_ATOM_NULL) {
            JS_FreeValue(env->context, obj);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }
        int r = JS_DefinePropertyValue(env->context, obj, atom,
                                       JS_DupValue(env->context, val),
                                       JS_PROP_C_W_E);
        JS_FreeAtom(env->context, atom);
        if (r < 0) {
            JS_FreeValue(env->context, obj);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }
    }
    return CreateScopedResult(env, obj, result);
}

/* --------------------------------------------------------------------- */
/* SharedArrayBuffer (NAPI_EXPERIMENTAL)                                 */
/* --------------------------------------------------------------------- */

/*
 * Motivated by test_sharedarraybuffer/test_sharedarraybuffer.c and
 * test_dataview/test_dataview.c (which only calls the predicate).
 *
 * quickjs-ng has a SharedArrayBuffer class but no public C constructor for it,
 * so we go through the global constructor. This is observably identical for a
 * fresh SAB and costs one property lookup plus one construct.
 *
 * NOTE: the runtime must have the SharedArrayBuffer intrinsic. It does by
 * default in vendor/quickjs-ng. Without it, `new SharedArrayBuffer` throws and
 * we surface napi_pending_exception rather than pretending to succeed.
 */
napi_status NAPI_CDECL node_api_is_sharedarraybuffer(napi_env env,
                                                     napi_value value,
                                                     bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)
    /*
     * RNQJS-FIX(sab-predicate): the previous body did
     *     JS_GetPropertyStr(ctx, JS_GetGlobalObject(ctx), "SharedArrayBuffer")
     * and never freed the global object -- one leaked JSValue per call
     * (MEASURED: contributed to the "Memory leak: N bytes lost" lines the
     * engine's own reporter prints at teardown). It also compared prototypes,
     * which answers true for `Object.create(SharedArrayBuffer.prototype)` --
     * an ordinary object that is not a SAB at all. The class-id test in
     * cpp/compat/qjs_custom_compat.h is exact and allocation-free after the
     * first call.
     */
    *result = JS_IsSharedArrayBuffer2(env->context, *(JSValue *)value) != 0;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL node_api_create_sharedarraybuffer(napi_env env,
                                                         size_t byte_length,
                                                         void **data,
                                                         napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue ctor = JS_GetPropertyStr(env->context, global, "SharedArrayBuffer");
    JS_FreeValue(env->context, global);
    if (!JS_IsFunction(env->context, ctor)) {
        JS_FreeValue(env->context, ctor);
        JS_ThrowTypeError(env->context, "SharedArrayBuffer is not available in this runtime");
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    JSValue len = JS_NewInt64(env->context, (int64_t)byte_length);
    JSValue sab = JS_CallConstructor(env->context, ctor, 1, (JSValueConst *)&len);
    JS_FreeValue(env->context, len);
    JS_FreeValue(env->context, ctor);
    if (JS_IsException(sab))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);

    if (data) {
        size_t sz = 0;
        *data = JS_GetArrayBuffer(env->context, &sz, sab);
    }
    return CreateScopedResult(env, sab, result);
}

#endif /* NAPI_EXPERIMENTAL */

/* ------------------------------------------------------------------------ */
/* embedder API (rnqjs_napi.h, not part of node-api)                        */
/* ------------------------------------------------------------------------ */

/*
 * A full synchronous collection. Needed so tests/napi can provide global.gc()
 * -- Node exposes the same capability under --expose-gc -- without the test
 * harness having to reach into napi_env__ and guess at struct layout.
 * Providing it here is what lets the harness be a pure consumer of the public
 * headers, which was the point of the exercise.
 */
napi_status NAPI_CDECL qjs_collect_garbage(napi_env env) {
    CHECK_ARG(env)
    JS_RunGC(JS_GetRuntime(env->context));
    /* RNQJS-FIX(finalizer-off-gc): the collection above may have destroyed
     * external objects whose node-api finalizers could not be run from inside
     * the collector. JS_RunGC has returned, so rt->gc_phase is
     * JS_GC_PHASE_NONE and this is an ordinary place to call into JS. Running
     * them here keeps the observable behaviour of an explicit collection what
     * it has always been: when global.gc() returns, the finalizers for what it
     * collected have run. */
    rnqjs_drain_deferred_finalizers(env);
    return napi_clear_last_error(env);
}

/* ------------------------------------------------------------------------ */
/* deferred finalizers (NAPI_EXPERIMENTAL)                                   */
/* ------------------------------------------------------------------------ */

#ifdef NAPI_EXPERIMENTAL

/*
 * Motivated by test_general/test_general.c and test_finalizer/test_finalizer.c,
 * which fail to load without it (dlopen: symbol not found).
 *
 * Node's contract: run `finalize_cb` at a later, safe point where calling back
 * into JS and touching references is allowed -- specifically NOT inside the GC
 * finalizer that scheduled it. The microtask queue is the exact analogue in
 * quickjs, so we enqueue a job.
 *
 * JS_EnqueueJob passes JSValues, not pointers, so the payload is carried on a
 * per-env list and the job drains it. The list is intrusive and unlocked: a
 * napi_env is single-threaded by contract (see rnqjs_napi.h), and Node's own
 * rule is that node_api_post_finalizer is called from the env's thread.
 *
 * Ordering: FIFO, matching Node. Draining takes the whole list first and then
 * runs it, so a finalizer that posts another finalizer schedules it for the
 * NEXT drain rather than extending the current one -- which is what prevents
 * an unbounded loop from starving the queue.
 */
typedef struct RnqjsPostedFinalizer {
    napi_env env;
    napi_finalize cb;
    void *data;
    void *hint;
    struct RnqjsPostedFinalizer *next;
} RnqjsPostedFinalizer;

static RnqjsPostedFinalizer *rnqjs_posted_head = NULL;
static RnqjsPostedFinalizer *rnqjs_posted_tail = NULL;

static JSValue rnqjs_drain_posted_finalizers(JSContext *ctx, int argc,
                                             JSValueConst *argv) {
    (void)ctx; (void)argc; (void)argv;
    RnqjsPostedFinalizer *list = rnqjs_posted_head;
    rnqjs_posted_head = rnqjs_posted_tail = NULL;
    while (list) {
        RnqjsPostedFinalizer *n = list->next;
        if (list->cb) list->cb(list->env, list->data, list->hint);
        free(list);
        list = n;
    }
    return JS_UNDEFINED;
}

napi_status NAPI_CDECL node_api_post_finalizer(node_api_basic_env basic_env,
                                               napi_finalize finalize_cb,
                                               void *finalize_data,
                                               void *finalize_hint) {
    napi_env env = (napi_env)basic_env;
    CHECK_ARG(env)
    CHECK_ARG(finalize_cb)

    RnqjsPostedFinalizer *e =
        (RnqjsPostedFinalizer *)malloc(sizeof(RnqjsPostedFinalizer));
    if (!e) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    e->env = env;
    e->cb = finalize_cb;
    e->data = finalize_data;
    e->hint = finalize_hint;
    e->next = NULL;

    bool was_empty = (rnqjs_posted_head == NULL);
    if (rnqjs_posted_tail) rnqjs_posted_tail->next = e;
    else rnqjs_posted_head = e;
    rnqjs_posted_tail = e;

    /* One job per batch, not per entry: a job already in flight will pick up
     * everything appended before it runs. */
    if (was_empty)
        JS_EnqueueJob(env->context, rnqjs_drain_posted_finalizers, 0, NULL);
    return napi_clear_last_error(env);
}

#endif /* NAPI_EXPERIMENTAL */

/* ------------------------------------------------------------------------ */
/* namespace: the four non-Node extensions, and their deprecated aliases    */
/* ------------------------------------------------------------------------ */

/*
 * ## The problem
 *
 * The vendored layer shipped four functions that are NOT part of node-api and
 * that nevertheless occupy the `napi_` prefix:
 *
 *     napi_create_syntax_error
 *     napi_create_uint64
 *     napi_has_own_named_property
 *     napi_is_float
 *
 * `napi_` is Node's namespace, not ours. Squatting in it means that the day
 * Node adds a function with one of these names, every addon built against our
 * headers gets a silent signature mismatch at link time -- or worse, links
 * successfully against the wrong body. `napi_create_syntax_error` is the sharp
 * one: Node already has napi_create_type_error and napi_create_range_error, so
 * a syntax-error sibling is a plausible future addition, not a hypothetical.
 * (Node 27 spells its version `node_api_create_syntax_error`, which this module
 * also provides -- see the NAPI_VERSION >= 9 block above. That one IS Node's
 * and stays.)
 *
 * ## The fix
 *
 * The definitions in cpp/vendor/quickjs-api.c are renamed to the `jsr_` prefix
 * -- the namespace the origin project already used for its non-node-api
 * surface. The old `napi_`-prefixed names are kept here as thin forwarding
 * aliases so that nothing that already links against them breaks. They are
 * marked deprecated so a consumer finds out at compile time rather than at the
 * next Node upgrade.
 *
 * ## What this deliberately does not do
 *
 * It does not remove the aliases. Removing them is a separate, breaking change
 * that needs a deprecation window; this commit only makes the correct name
 * available and the incorrect one noisy.
 *
 * The canonical declarations are in include/rnqjs_napi.h. Note that before this
 * change NONE of the four was declared in any installed header at all, so a
 * consumer could only reach them with a hand-written extern -- which is a large
 * part of why the rename is safe to make now rather than later.
 */

napi_status NAPI_CDECL napi_create_syntax_error(napi_env env,
                                                napi_value code,
                                                napi_value msg,
                                                napi_value *result) {
    return jsr_create_syntax_error(env, code, msg, result);
}

napi_status NAPI_CDECL napi_create_uint64(napi_env env,
                                          uint64_t value,
                                          napi_value *result) {
    return jsr_create_uint64(env, value, result);
}

napi_status NAPI_CDECL napi_has_own_named_property(napi_env env,
                                                   napi_value object,
                                                   const char *utf8name,
                                                   bool *result) {
    return jsr_has_own_named_property(env, object, utf8name, result);
}

napi_status NAPI_CDECL napi_is_float(napi_env env,
                                     napi_value value,
                                     bool *result) {
    return jsr_is_float(env, value, result);
}
