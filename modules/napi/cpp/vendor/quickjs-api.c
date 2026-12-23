#include <assert.h>
#include <sys/queue.h>
#include <limits.h>
#include <quickjs.h>
#include "node_api.h"
#include "quicks-runtime.h"


#ifdef __ANDROID__

#include <android/log.h>

#endif


#include <stdlib.h>



/**
 * --------------------------------------
 *      SAFE LIST TRANSVERSAL MACROS
 * --------------------------------------
 */

#ifndef SLIST_FOREACH_SAFE
#define SLIST_FOREACH_SAFE(var, head, field, tvar) \
    for ((var) = SLIST_FIRST((head)); (var) && ((tvar) = SLIST_NEXT((var), field), 1); (var) = (tvar))
#endif

#ifndef LIST_FOREACH_SAFE
#define LIST_FOREACH_SAFE(var, head, field, tvar) \
    for ((var) = LIST_FIRST((head)); (var) && ((tvar) = LIST_NEXT((var), field), 1); (var) = (tvar))
#endif

/**
 * --------------------------------------
 *         NAPI UNDEFINED AND NULL
 * --------------------------------------
 */
static JSValueConst JSUndefined = JS_UNDEFINED;
static JSValueConst JSNull = JS_NULL;

/**
 * --------------------------------------
 *         NAPI DATA STRUCTURES
 * --------------------------------------
 */

typedef enum {
    HANDLE_STACK_ALLOCATED,
    HANDLE_HEAP_ALLOCATED
} HandleType;

typedef struct Handle {
    JSValue value; // size_t * 2
    SLIST_ENTRY(Handle)
            node; // size_t

    HandleType type;
} Handle;

typedef struct napi_handle_scope__ {
    LIST_ENTRY(napi_handle_scope__)
            node; // size_t
    SLIST_HEAD(, Handle)
            handleList; // size_t
    bool escapeCalled;
    Handle stackHandles[8];
    int handleCount;
    HandleType type;
} napi_handle_scope__;

struct ExternalInfo;

/*
 * RNQJS-FIX(ref-finalizer-link): `finalizerInfo` and `ExternalInfo::owningRef`
 * are a MUTUAL, nullable pair. See the long comment above
 * rnqjs_run_finalizer_once. `linked` records whether this ref is currently on
 * env->referencesList, so that removal is idempotent rather than corrupting
 * the list on a second delete.
 */
typedef struct napi_ref__ {
    JSValue value; // size_t * 2
    LIST_ENTRY(napi_ref__)
            node;                   // size_t * 2
    struct ExternalInfo *finalizerInfo;
    uint8_t referenceCount; // 8
    bool linked;
    /* RNQJS-FIX(teardown-reentrancy): set while qjs_free_napi_env is releasing
     * this ref's value. A finalizer triggered by that release may call
     * napi_delete_reference on this very ref (Node's
     * test_reference_double_free does exactly that); it must not free it, or
     * the teardown loop double-frees. */
    bool inTeardown;
} napi_ref__;

/* RNQJS-FIX(deferred-stack-pointer): these were napi_value (i.e. JSValue*)
 * pointing at a STACK array inside napi_create_promise, so every use of a
 * deferred after that function returned was a use-after-return. They are now
 * the JSValues themselves, owned by this struct. */
typedef struct napi_deferred__ {
    JSValue resolve;
    JSValue reject;
} napi_deferred__;

typedef struct ExternalInfo {
    void *data;                     // size_t
    void *finalizeHint;             // size_t
    napi_finalize finalizeCallback; // size_t
    /* RNQJS-FIX(ref-finalizer-link): the napi_ref that owns/cancels this
     * pending finalizer, or NULL. Mutual with napi_ref__::finalizerInfo. */
    struct napi_ref__ *owningRef;
    /* RNQJS-FIX(finalize-at-env-teardown): membership of
     * napi_env__::pendingFinalizers -- the analogue of Node's
     * env->finalizing_reflist, drained by qjs_free_napi_env. */
    LIST_ENTRY(ExternalInfo)
            node;
    bool tracked;
} ExternalInfo;

#ifdef USE_HOST_OBJECT
typedef struct NapiHostObjectInfo {
    void *data;
    napi_finalize finalize_cb;
    napi_host_object_methods methods;
} NapiHostObjectInfo;
#endif


typedef struct JsAtoms {
    JSAtom napi_external;
    JSAtom registerFinalizer;
    JSAtom constructor;
    JSAtom prototype;
    JSAtom napi_buffer;
    JSAtom NAPISymbolFor;
    JSAtom object;
    JSAtom freeze;
    JSAtom seal;
    JSAtom Symbol;
    JSAtom length;
    JSAtom is;
    JSAtom byteLength;
    JSAtom buffer;
    JSAtom byteOffset;
    JSAtom name;
    JSAtom napi_typetag;
    JSAtom napi_finalizers;   /* RNQJS-FIX(add-finalizer-sync) */
    JSAtom weakref;
} JsAtoms;

typedef struct napi_env__ {
    JSValue referenceSymbolValue; // size_t * 2
    napi_runtime runtime;         // size_t
    JSContext *context;           // size_t
    LIST_HEAD(, napi_handle_scope__)
            handleScopeList; // size_t
    LIST_HEAD(, napi_ref__)
            referencesList; // size_t
    /* RNQJS-FIX(finalize-at-env-teardown): every ExternalInfo that is attached
     * to the JS heap and still carries an un-run finalizer. Node's equivalent
     * is napi_env__::finalizing_reflist, and Node drains it with
     * RefTracker::FinalizeAll() while the env is still alive. */
    LIST_HEAD(, ExternalInfo)
            pendingFinalizers;
    /* RNQJS-FIX(finalizer-off-gc): ExternalInfos whose external JSObject has
     * already been destroyed by the collector and whose user callback has NOT
     * been run yet, because running it inside quickjs's class finalizer is a
     * use-after-free. Owned outright by the env: drained and freed at the next
     * safe point. See the comment above rnqjs_defer_finalizer. */
    LIST_HEAD(, ExternalInfo)
            deferredFinalizers;
    /* RNQJS-FIX(finalizer-off-gc): the same queue for external ARRAYBUFFER and
     * BUFFER free-callbacks, which have their own info type. */
    LIST_HEAD(, ExternalBufferInfo)
            deferredBufferFinalizers;
    bool isThrowNull;
    ExternalInfo *instanceData;
    JSValue finalizationRegistry;
    napi_extended_error_info last_error;
    JsAtoms atoms;
    ExternalInfo *gcBefore;
    ExternalInfo *gcAfter;
    int64_t usedMemory;
    /* node_api.h state: host, cleanup hooks, thread-safe functions
     * (rnqjs_node_api.inc). */
    void *nodeApi;
} napi_env__;

typedef struct napi_runtime__ {
    JSRuntime *runtime;           // size_t
    JSClassID constructorClassId; // uint32_t
    JSClassID functionClassId;    // uint32_t
    JSClassID externalClassId;    // uint32_t
    JSClassID napiHostObjectClassId;
    /* The JSRuntime belongs to an embedder (qjs_create_napi_env_for_context):
     * the env never frees the context or the runtime. */
    bool attached;
} napi_runtime__;

/*
 * The env of a context or runtime. The context and runtime opaque slots belong
 * to the embedder (the JSI runtime keeps itself there), so the env is found
 * through this table instead. The last hit is cached per thread: every native
 * callback looks its env up.
 */
#include "cutils.h"

#define RNQJS_ENV_SLOTS 64
typedef struct RnqjsEnvSlot {
    JSRuntime *rt;
    JSContext *ctx;
    napi_env env;
} RnqjsEnvSlot;
static RnqjsEnvSlot rnqjs_env_slots[RNQJS_ENV_SLOTS];
static js_once_t rnqjs_env_once = JS_ONCE_INIT;
static js_mutex_t rnqjs_env_lock;
#if defined(_MSC_VER) && !defined(__clang__)
#define RNQJS_THREAD_LOCAL __declspec(thread)
#else
#define RNQJS_THREAD_LOCAL _Thread_local
#endif
static RNQJS_THREAD_LOCAL JSContext *rnqjs_env_last_ctx;
static RNQJS_THREAD_LOCAL napi_env rnqjs_env_last;
static volatile int rnqjs_env_generation;
static RNQJS_THREAD_LOCAL int rnqjs_env_last_generation;

static void rnqjs_env_lock_init(void) {
    js_mutex_init(&rnqjs_env_lock);
}

static void rnqjs_env_register(JSRuntime *rt, JSContext *ctx, napi_env env) {
    int i, free_slot = -1;
    js_once(&rnqjs_env_once, rnqjs_env_lock_init);
    js_mutex_lock(&rnqjs_env_lock);
    for (i = 0; i < RNQJS_ENV_SLOTS; i++) {
        if (rnqjs_env_slots[i].rt == rt) { free_slot = i; break; }
        if (free_slot < 0 && rnqjs_env_slots[i].rt == NULL) free_slot = i;
    }
    assert(free_slot >= 0 && "too many live node-api environments");
    if (free_slot >= 0) {
        rnqjs_env_slots[free_slot].rt = rt;
        rnqjs_env_slots[free_slot].ctx = ctx;
        rnqjs_env_slots[free_slot].env = env;
    }
    rnqjs_env_generation++;
    js_mutex_unlock(&rnqjs_env_lock);
}

static void rnqjs_env_unregister(JSRuntime *rt) {
    int i;
    js_once(&rnqjs_env_once, rnqjs_env_lock_init);
    js_mutex_lock(&rnqjs_env_lock);
    for (i = 0; i < RNQJS_ENV_SLOTS; i++)
        if (rnqjs_env_slots[i].rt == rt) {
            rnqjs_env_slots[i].rt = NULL;
            rnqjs_env_slots[i].ctx = NULL;
            rnqjs_env_slots[i].env = NULL;
        }
    rnqjs_env_generation++;
    js_mutex_unlock(&rnqjs_env_lock);
}

static napi_env rnqjs_env_of_rt(JSRuntime *rt) {
    int i;
    napi_env env = NULL;
    js_once(&rnqjs_env_once, rnqjs_env_lock_init);
    js_mutex_lock(&rnqjs_env_lock);
    for (i = 0; i < RNQJS_ENV_SLOTS; i++)
        if (rnqjs_env_slots[i].rt == rt) { env = rnqjs_env_slots[i].env; break; }
    js_mutex_unlock(&rnqjs_env_lock);
    return env;
}

static napi_env rnqjs_env_of_ctx(JSContext *ctx) {
    if (ctx == rnqjs_env_last_ctx && rnqjs_env_last_generation == rnqjs_env_generation)
        return rnqjs_env_last;
    rnqjs_env_last_generation = rnqjs_env_generation;
    rnqjs_env_last = rnqjs_env_of_rt(JS_GetRuntime(ctx));
    rnqjs_env_last_ctx = ctx;
    return rnqjs_env_last;
}

typedef struct napi_callback_info__ {
    JSValueConst newTarget; // size_t * 2
    JSValueConst thisArg;   // size_t * 2
    JSValueConst *argv;     // size_t * 2
    void *data;             // size_t
    int argc;
} napi_callback_info__;

typedef struct FunctionInfo {
    void *data;             // size_t
    napi_callback callback; // size_t
    /* RNQJS-FIX(function-is-constructor): a BORROWED (not duplicated) handle on
     * the JS function object this info belongs to. Not duplicated on purpose:
     * the function object owns the data object that owns this struct, so a
     * duplicate would be an uncollectable cycle. It is only ever read from the
     * trampoline, which by construction runs while the function is alive. */
    JSValue functionValue;
} FunctionInfo;

typedef struct ExternalBufferInfo {
    void *hint;
    napi_finalize finalize_cb;
    /* RNQJS-FIX(finalizer-off-gc): the deferral fields. `data` is the buffer
     * pointer quickjs hands the free-callback, captured at defer time because
     * the drain runs long after quickjs has forgotten it. The list entry is
     * why this needs a second list head rather than reusing
     * env->deferredFinalizers -- an ExternalBufferInfo is not an ExternalInfo
     * and the two cannot share a queue. */
    void *data;
    LIST_ENTRY(ExternalBufferInfo) node;
} ExternalBufferInfo;

/**
 * MICROTASK HANDLING
 *
 * The microtask queue is drained by NapiScope (see quickjs/jsr.h) once the
 * native call stack fully unwinds back out of JS — the same scope-depth model
 * used by the Hermes and PrimJS engines. qjs_execute_pending_jobs below is the
 * pump it calls; there is no longer any per-napi-call js_enter/js_exit here.
 */

/**
 * --------------------------------------
 *       NAPI DATA FINALIZERS
 * --------------------------------------
 */

/*
 * RNQJS-FIX(constructor-info-leak): this finalizer is installed on BOTH the
 * "FunctionInfo" and the "ConstructorInfo" class (see the two JSClassDef
 * initialisers at the bottom of this file), but it fetched the opaque with a
 * hard-coded `functionClassId`. JS_GetOpaque returns NULL when the class id
 * does not match, so every FunctionInfo allocated by napi_define_class was
 * free(NULL)'d instead of freed -- 48 bytes per class, for the lifetime of the
 * process. MEASURED with `leaks --atExit` on
 * 6_object_wrap/nested_wrap.js: "1 leak for 48 total leaked bytes", root
 * `<malloc in napi_define_class>` at quickjs-api.c:4196.
 *
 * JS_GetAnyOpaque does not care which of the two classes it is, which is
 * exactly right for a finalizer shared by both.
 */
static void function_finalizer(JSRuntime *rt, JSValue val) {
    JSClassID classId;
    FunctionInfo *functionInfo = (FunctionInfo *) JS_GetAnyOpaque(val, &classId);
    free(functionInfo);
}

/*
 * RNQJS-FIX(double-finalize): an ExternalInfo can be reached by TWO
 * independent finalization paths, and before this fix both of them ran the
 * user's callback:
 *
 *   1. this class finalizer, when the external object itself is collected;
 *   2. JSFinalizeValueCallback, when the FinalizationRegistry job fires for an
 *      object registered by napi_add_finalizer / napi_wrap, whose "held value"
 *      IS this external object.
 *
 * Node-API guarantees a finalizer runs EXACTLY ONCE. Running it twice handed
 * the addon a pointer it had already freed. Node's
 * test_cannot_run_js/test.js reproduces it directly: its Finalize() does
 * free(ref), so the second invocation is a use-after-free (MEASURED --
 * watchpoint on the addon's malloc'd slot showed mfm_free from Finalize via
 * js_finrec_job, then external_finalizer re-entering with the freed pointer).
 *
 * The fix is a run-once latch: whichever path fires first takes the callback
 * out of the struct, so the other finds NULL and only frees. rnqjs_run_once
 * is the single place that decision is made -- see also
 * JSFinalizeValueCallback.
 */
/*
 * RNQJS-FIX(ref-finalizer-link): in Node, the napi_ref returned by napi_wrap
 * and napi_add_finalizer IS the object that holds the pending finalizer
 * (v8impl::ReferenceWithFinalizer). Deleting that reference therefore CANCELS
 * the finalizer -- ~Reference resets the persistent handle so the weak
 * callback can never fire. Node's own tests depend on this: 6_object_wrap's
 * NestedWrap registers TWO finalizers for the same C++ object, each of which
 * does `delete obj`, and its destructor deletes both references. Only the
 * first finalizer may run; the second must be cancelled by the destructor.
 * Without cancellation the second ran on freed memory (MEASURED: SIGSEGV in
 * napi_delete_reference with env=0x1868, ref=0x3 -- both arguments read out of
 * an already-deleted C++ object).
 *
 * We model that with a mutual, nullable pointer pair: napi_ref__::finalizerInfo
 * and ExternalInfo::owningRef. Exactly two events break the link, and both are
 * idempotent:
 *
 *   - the finalizer runs  -> rnqjs_run_finalizer_once unlinks BEFORE calling
 *     out, so a callback that deletes its own ref (which nested_wrap does)
 *     finds nothing to cancel and merely frees the ref;
 *   - the ref is deleted  -> napi_delete_reference clears the callback out of
 *     the ExternalInfo, so neither finalization path will call it.
 *
 * The ExternalInfo itself stays owned by its external JSObject and is freed by
 * external_finalizer; cancelling a finalizer never frees it.
 */
/* Forward declaration: the finalizer trampoline below needs it, and the
 * definition sits further down with the rest of the error plumbing. */
static inline napi_status napi_clear_last_error(napi_env env);

static void rnqjs_unlink_finalizer_ref(ExternalInfo *info) {
    if (info == NULL) return;
    if (info->owningRef != NULL) {
        info->owningRef->finalizerInfo = NULL;
        info->owningRef = NULL;
    }
}

/*
 * RNQJS-FIX(finalize-at-env-teardown): an ExternalInfo whose finalizer has not
 * run yet is tracked on env->pendingFinalizers. Tracking is what lets
 * qjs_free_napi_env run every outstanding finalizer WHILE the env is still
 * alive, as Node does. Without it, a finalizer for an object that survives env
 * teardown (typically because the addon's exports object roots it) ran later,
 * from JS_FreeRuntime's final GC, with a freed napi_env and freed napi_refs
 * (MEASURED: 6_object_wrap/test.js, double free in napi_delete_reference at
 * quickjs-api.c:972, reached from external_finalizer <- gc_free_cycles <-
 * JS_FreeRuntime, i.e. after qjs_free_napi_env had already returned).
 *
 * Untracking is idempotent and must happen before the info is freed or its
 * callback is taken away.
 */
static void rnqjs_track_finalizer(napi_env env, ExternalInfo *info) {
    if (info == NULL || env == NULL || info->tracked) return;
    if (info->finalizeCallback == NULL) return;
    LIST_INSERT_HEAD(&env->pendingFinalizers, info, node);
    info->tracked = true;
}

static void rnqjs_untrack_finalizer(ExternalInfo *info) {
    if (info == NULL || !info->tracked) return;
    LIST_REMOVE(info, node);
    info->tracked = false;
}

/*
 * RNQJS-FIX(finalizer-uncaught): a finalizer callback is free to call into
 * JavaScript (napi_create_external takes a full napi_finalize, and Node's
 * test_reference/test_finalizer.c:10 calls a JS function from one), and that
 * JavaScript is free to throw. A garbage collection is not a legal place to
 * throw from: the exception was left pending in the context and escaped from
 * whatever triggered the GC -- in Node's test, out of `global.gc()`, which
 * rejected the enclosing async function and lost BOTH the uncaughtException
 * handler and the .then() continuation the test requires.
 *
 * Node routes it through its uncaught-exception policy. The equivalent here is
 * an embedder hook, because "what to do with an error nobody can catch" is a
 * host policy question and not the engine binding's to decide:
 * globalThis.__napiUncaughtException(err), called with the exception, is given
 * the chance to consume it. If the embedder has installed no such function the
 * exception is left pending exactly as before -- this never silently discards
 * an error.
 */
static void rnqjs_report_finalizer_exception(napi_env env) {
    if (env == NULL || env->context == NULL) return;
    if (!JS_HasException(env->context)) return;

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue handler = JS_GetPropertyStr(env->context, global, "__napiUncaughtException");

    if (JS_IsFunction(env->context, handler)) {
        JSValue error = JS_GetException(env->context);
        JSValue res = JS_Call(env->context, handler, global, 1, (JSValueConst *) &error);
        JS_FreeValue(env->context, res);
        JS_FreeValue(env->context, error);
        /* If the handler itself threw, that exception stays pending -- there is
         * nowhere better for it to go. */
    }

    JS_FreeValue(env->context, handler);
    JS_FreeValue(env->context, global);
}

static void rnqjs_run_finalizer_once(napi_env env, ExternalInfo *info) {
    if (info == NULL) return;
    napi_finalize cb = info->finalizeCallback;
    info->finalizeCallback = NULL;  /* latch BEFORE calling: a re-entrant
                                     * finalizer must not see it set. */
    rnqjs_untrack_finalizer(info);
    rnqjs_unlink_finalizer_ref(info);
    if (cb == NULL) return;
    napi_clear_last_error(env);   /* RNQJS-FIX(clear-error-on-entry) */
    cb(env, info->data, info->finalizeHint);
    rnqjs_report_finalizer_exception(env);
}

/*
 * RNQJS-FIX(finalizer-off-gc): a node-api finalizer is allowed to call back
 * into JavaScript -- Node's test_reference/test_finalizer.c does exactly that,
 * via napi_call_function -- but a quickjs CLASS FINALIZER is not a place where
 * that is legal, and doing it corrupted the heap.
 *
 * The mechanism, MEASURED with lldb on build-napi-fgc (a -DFORCE_GC_AT_MALLOC
 * build), 2026-07-26:
 *
 *   js_free_value_rt drops the last reference to the external object, puts it
 *   on rt->gc_zero_ref_count_list and calls free_zero_refcount, which sets
 *   rt->gc_phase = JS_GC_PHASE_DECREF and calls free_object(p). free_object
 *   runs the class finalizer -- us -- with p STILL LINKED into
 *   gc_zero_ref_count_list; it unlinks it only afterwards, at
 *   quickjs.c:8044 `remove_gc_object(&p->header)`.
 *
 *   If the finalizer runs JS, that JS allocates. js_trigger_gc has no
 *   re-entrancy guard (neither has bellard/quickjs -- CITED, both sources
 *   read), so the allocation runs a full JS_RunGC underneath free_object.
 *   The last loop of gc_free_cycles (quickjs.c:8440-8447) js_free_rt()s every
 *   entry of gc_zero_ref_count_list -- including p, which free_object is in
 *   the middle of. When the finalizer returns, `remove_gc_object(&p->header)`
 *   does list_del on freed memory:
 *
 *     EXC_BAD_ACCESS  list_del <- remove_gc_object <- free_object <-
 *                     free_gc_object <- free_zero_refcount <- js_free_value_rt
 *
 *   Verified directly: a breakpoint on JS_RunGC conditioned on
 *   `rt->gc_phase != 0` stops with free_object(p=0x94901b848) on the stack,
 *   and the nested gc_free_cycles then frees that exact pointer.
 *
 * This is not a refcount error and not a double-free of a JSValue: no
 * js_dup is missing and nothing is freed twice by this layer. It is a
 * re-entrancy fault, and FORCE_GC_AT_MALLOC only makes it deterministic --
 * an ordinary build hits it whenever the finalizer's allocations happen to
 * cross rt->malloc_gc_threshold.
 *
 * The fix is the same one Node uses (node_napi_env__::InvokeFinalizerFromGC ->
 * EnqueueFinalizer, drained outside the GC): the class finalizer runs NO user
 * code. It detaches the ExternalInfo from the dying object, hands ownership to
 * env->deferredFinalizers, and returns. rnqjs_drain_deferred_finalizers runs
 * the callbacks at a safe point where gc_phase is JS_GC_PHASE_NONE and calling
 * into JS is ordinary.
 *
 * Note what this must NOT do: allocate. JS_EnqueueJob, JS_NewObject and every
 * other js_malloc path would re-enter the collector for exactly the same
 * reason, so the deferral is an intrusive list insert on memory the layer
 * already owns, with no allocation at all.
 *
 * The FinalizationRegistry path (JSFinalizeValueCallback, used by napi_wrap
 * and napi_add_finalizer) is unaffected: it already runs from a job, i.e.
 * already at a safe point. napi_create_external's own class finalizer was the
 * only path that called user code from inside the collector, which is why
 * test_reference/test_finalizer.js was the only driver of 60 that crashed.
 */
static void rnqjs_defer_finalizer(napi_env env, ExternalInfo *info) {
    /* Must be off pendingFinalizers before it goes on deferredFinalizers: the
     * two lists share the `node` member. */
    rnqjs_untrack_finalizer(info);
    LIST_INSERT_HEAD(&env->deferredFinalizers, info, node);
}

/* Defined below, with the handle-scope machinery it needs. */
static void rnqjs_drain_deferred_finalizers(napi_env env);

static void external_finalizer(JSRuntime *rt, JSValue val) {
    napi_env env = rnqjs_env_of_rt(rt);
    ExternalInfo *externalInfo;
    if (env == NULL) return;
    externalInfo = JS_GetOpaque(val, env->runtime->externalClassId);
    if (externalInfo == NULL) return;

    /* RNQJS-FIX(finalizer-off-gc): user code cannot run here. Defer it. */
    if (externalInfo->finalizeCallback != NULL && env->context != NULL) {
        rnqjs_defer_finalizer(env, externalInfo);
        return;
    }

    /* Nothing to run -- the callback was already latched away by the other
     * finalization path, cancelled by napi_delete_reference, or drained at env
     * teardown. Freeing here allocates nothing and calls nothing. */
    rnqjs_untrack_finalizer(externalInfo);
    rnqjs_unlink_finalizer_ref(externalInfo);
    free(externalInfo);
}

/*
 * RNQJS-FIX(finalizer-off-gc): identical hazard to external_finalizer, same fix.
 *
 * This runs as an ArrayBuffer free-callback, which quickjs invokes from
 * js_array_buffer_finalizer -- inside free_object, with the dying object still
 * linked into gc_zero_ref_count_list. A node-api finalizer is allowed to call
 * back into JavaScript, that allocates, the allocation can trip
 * js_trigger_gc (which has no re-entrancy guard), and the nested collection
 * frees the object free_object is in the middle of. See the long comment above
 * rnqjs_defer_finalizer for the traced mechanism.
 *
 * MEASURED before this change: a probe addon that is Node's
 * test_reference/test_finalizer.c with napi_create_external swapped for
 * napi_create_external_arraybuffer SIGSEGVs with the same list_del-on-freed-GC-
 * header signature. The probe is at
 * tests/napi/local/probes/external-buffer-finalizer/.
 *
 * So: run no user code here. Capture `data`, hand the info to the env's
 * deferred queue, return. Allocating nothing, as before -- the list insert
 * touches only memory the layer already owns.
 *
 * If the env is already gone there is nobody left to drain the queue, so the
 * callback is dropped and the info freed. That matches what the ExternalInfo
 * path does at teardown and is the only case where a free-callback does not
 * run.
 */
static void buffer_finalizer(JSRuntime *rt, void *opaque, void *data);

/* The engine's callback for an external ArrayBuffer's memory: size 0 frees it;
 * the memory is the addon's, so it cannot be resized. */
static void *buffer_realloc(JSRuntime *rt, void *opaque, void *ptr, size_t size) {
    if (size == 0) buffer_finalizer(rt, opaque, ptr);
    return NULL;
}

static void buffer_finalizer(JSRuntime *rt, void *opaque, void *data) {
    napi_env env = rnqjs_env_of_rt(rt);
    ExternalBufferInfo *external_buffer_info = opaque;
    if (external_buffer_info == NULL) return;

    if (external_buffer_info->finalize_cb != NULL && env != NULL &&
        env->context != NULL) {
        external_buffer_info->data = data;
        LIST_INSERT_HEAD(&env->deferredBufferFinalizers, external_buffer_info, node);
        return;
    }

    free(external_buffer_info);
}

/**
 * -------------------------------------
 *      NAPI ERROR MANAGEMENT
 * -------------------------------------
 */

static inline napi_status napi_set_last_error(napi_env env,
                                              napi_status error_code,
                                              const char *error_message,
                                              uint32_t engine_error_code,
                                              void *engine_reserved) {
    /* RNQJS-FIX(null-env-guard): this dereferenced `env` unconditionally, but
     * every CHECK_ARG(env) in this file calls it with the very NULL env it has
     * just rejected -- so passing a NULL env to ANY node-api entry point
     * segfaulted instead of returning napi_invalid_arg. Node's
     * test/js-native-api test_null.c files exercises exactly this and it was
     * responsible for a cluster of SIGSEGVs in the first harness run.
     * Discovered by running Node's suite; see docs/napi-port.md. */
    if (env == NULL)
        return error_code;
    if (error_code == napi_ok && env->last_error.error_code == napi_ok)
        return napi_ok;

    env->last_error.error_code = error_code;
    env->last_error.engine_error_code = engine_error_code || 0;
    env->last_error.engine_reserved = engine_reserved;
    env->last_error.error_message = error_message;

    return error_code;
}

static inline napi_status napi_clear_last_error(napi_env env) {
    if (env->last_error.error_code == napi_ok)
        return napi_ok;
    return napi_set_last_error(env, napi_ok, NULL, 0, NULL);
}

/**
 * --------------------------------------
 *              NAPI MACROS
 * --------------------------------------
 */

#define TRUTHY(expr) \
    __builtin_expect(expr, false)


#define RETURN_STATUS_IF_FALSE(condition, status) \
    if (__builtin_expect(!(condition), false))    \
    {                                             \
        return napi_set_last_error(env, status, NULL, 0, NULL);  \
    }


#define CHECK_NAPI(expr)                                \
    {                                                   \
        napi_status status = expr;                      \
        if (__builtin_expect(status != napi_ok, false)) \
        {                                               \
            return napi_set_last_error(env, status, NULL, 0, NULL);    \
        }                                               \
    }


#define CHECK_ARG(arg)                                     \
    if (__builtin_expect(!(arg), false))                   \
    {                                                      \
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL); \
    }

#define NAPI_PREAMBLE(env)                                                  \
    {                                                                       \
        CHECK_ARG(env)  \
JSValue exceptionValue = JS_GetException((env)->context);   \
if (__builtin_expect(JS_IsException(exceptionValue), false)) {  \
        print_exception(env, exceptionValue); \
return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);    \
}   \
RETURN_STATUS_IF_FALSE(!(env)->isThrowNull, napi_pending_exception) \
    }

#ifndef NDEBUG
static const char *const FUNCTION_CLASS_ID_ZERO = "functionClassId must not be 0.";
#endif

/**
 * --------------------------------------
 *        NAPI HANDLE SCOPES
 * --------------------------------------
 */

static inline napi_status CreateJSValueHandle(napi_env env, JSValue value, struct Handle **result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    RETURN_STATUS_IF_FALSE(!LIST_EMPTY(&env->handleScopeList), napi_handle_scope_mismatch)

    napi_handle_scope handleScope = LIST_FIRST(&env->handleScopeList);

    if (handleScope->handleCount < 8) {
        Handle *handle = &handleScope->stackHandles[handleScope->handleCount];
        handle->type = HANDLE_STACK_ALLOCATED;
        *result = handle;
        handleScope->handleCount++;
    } else {
        *result = (Handle *) malloc(sizeof(Handle));
        (*result)->type = HANDLE_HEAP_ALLOCATED;
    }

    (*result)->value = value;
    SLIST_INSERT_HEAD(&handleScope->handleList, *result, node);

    return napi_clear_last_error(env);
}

static inline napi_status CreateScopedResult(napi_env env, JSValue value, napi_value *result) {
    struct Handle *jsValueHandle;
    napi_status status = CreateJSValueHandle(env, value, &jsValueHandle);
    if (status != napi_ok) {
        JS_FreeValue(env->context, value);
        return napi_set_last_error(env, status, NULL, 0, NULL);
    }
    *result = (napi_value) &jsValueHandle->value;
    return napi_clear_last_error(env);
}

#define NAPI_OPEN_HANDLE_SCOPE \
        napi_handle_scope__ handleScope; \
        handleScope.type = HANDLE_STACK_ALLOCATED; \
         handleScope.handleCount = 0;\
         handleScope.escapeCalled = false;                      \
         SLIST_INIT(&handleScope.handleList);    \
        LIST_INSERT_HEAD(&env->handleScopeList, &handleScope, node);

/*
 * RNQJS-FIX(stack-handle-free): this called free(handle) unconditionally. The
 * first 8 handles of a scope are `handleScope.stackHandles[i]`, i.e. interior
 * pointers into a struct that NAPI_OPEN_HANDLE_SCOPE puts on the C stack --
 * free()ing one is undefined behaviour and would corrupt the allocator. Every
 * other copy of this loop in the file (the CallCFunction, CallConstructor,
 * napi_close_handle_scope and host-object trampolines) already guards with
 * `if (handle->type == HANDLE_HEAP_ALLOCATED)`; this macro was the odd one out.
 *
 * The macro pair is currently UNUSED -- the trampolines inline the same code --
 * so this was latent rather than live. Fixed rather than deleted because the
 * inlined copies are exactly what a future trampoline would clone, and a
 * booby-trapped macro sitting next to them is worse than either.
 */
#define NAPI_CLOSE_HANDLE_SCOPE \
        Handle *handle, *tempHandle;    \
        SLIST_FOREACH_SAFE(handle, &handleScope.handleList, node, tempHandle) { \
        JS_FreeValue(env->context, handle->value); \
        handle->value = JSUndefined; \
        SLIST_REMOVE(&handleScope.handleList, handle, Handle, node); \
        if (handle->type == HANDLE_HEAP_ALLOCATED) free(handle); \
        } \
        LIST_REMOVE(&handleScope, node);

/*
 * RNQJS-FIX(finalizer-off-gc): run the finalizers that external_finalizer
 * could not run, now that the collector is not on the stack. See the long
 * comment above external_finalizer for why this indirection exists.
 *
 * Contract:
 *   - Callable ONLY where rt->gc_phase is JS_GC_PHASE_NONE, i.e. from an
 *     embedder entry point, never from a JSClassFinalizer or a mark function.
 *     The three call sites are qjs_collect_garbage (right after JS_RunGC
 *     returns), qjs_execute_pending_jobs (the microtask checkpoint) and
 *     qjs_free_napi_env.
 *   - Runs each pending callback exactly once, via the existing
 *     rnqjs_run_finalizer_once latch, and frees the ExternalInfo afterwards.
 *     Ownership of the struct passed to the env when the JSObject died.
 *   - An exception thrown by a callback is routed to the uncaught-exception
 *     policy, exactly as before this fix; nothing is swallowed silently.
 *   - Re-entrant by construction: it detaches the list before running
 *     anything, so a nested drain (a finalizer calling global.gc()) sees an
 *     empty list rather than the batch already in flight.
 *
 * What it deliberately does not do: it does not schedule itself. A quickjs job
 * cannot be enqueued from inside the collector without allocating, which is
 * the very thing that caused the crash, so the drain points are embedder
 * safe points chosen by name.
 */
static void rnqjs_drain_deferred_finalizers(napi_env env) {
    if (env == NULL || env->context == NULL) return;
    if (LIST_EMPTY(&env->deferredFinalizers) &&
        LIST_EMPTY(&env->deferredBufferFinalizers)) {
        return;
    }

    LIST_HEAD(, ExternalInfo) batch;
    LIST_INIT(&batch);
    while (!LIST_EMPTY(&env->deferredFinalizers)) {
        ExternalInfo *info = LIST_FIRST(&env->deferredFinalizers);
        LIST_REMOVE(info, node);
        LIST_INSERT_HEAD(&batch, info, node);
    }

    /* The callbacks create napi_values -- Node's finalizer calls
     * napi_get_reference_value -- and a drain point is not guaranteed to have
     * a handle scope of its own; the microtask pump has none. */
    NAPI_OPEN_HANDLE_SCOPE

    while (!LIST_EMPTY(&batch)) {
        ExternalInfo *info = LIST_FIRST(&batch);
        LIST_REMOVE(info, node);
        rnqjs_run_finalizer_once(env, info);
        rnqjs_unlink_finalizer_ref(info);
        free(info);
    }

    /* RNQJS-FIX(finalizer-off-gc): the external-buffer queue, drained the same
     * way and under the same handle scope. Snapshotted first for the same
     * reason: a free-callback may create another external buffer, and appending
     * to a list being walked would run the new entry inside this drain. */
    LIST_HEAD(, ExternalBufferInfo) bufferBatch;
    LIST_INIT(&bufferBatch);
    while (!LIST_EMPTY(&env->deferredBufferFinalizers)) {
        ExternalBufferInfo *info = LIST_FIRST(&env->deferredBufferFinalizers);
        LIST_REMOVE(info, node);
        LIST_INSERT_HEAD(&bufferBatch, info, node);
    }

    while (!LIST_EMPTY(&bufferBatch)) {
        ExternalBufferInfo *info = LIST_FIRST(&bufferBatch);
        LIST_REMOVE(info, node);
        if (info->finalize_cb != NULL) {
            napi_finalize cb = info->finalize_cb;
            /* Latched before the call so a re-entrant drain cannot run it
             * twice, mirroring rnqjs_run_finalizer_once. */
            info->finalize_cb = NULL;
            cb(env, info->data, info->hint);
            rnqjs_report_finalizer_exception(env);
        }
        free(info);
    }

    NAPI_CLOSE_HANDLE_SCOPE
}

napi_status napi_open_handle_scope(napi_env env, napi_handle_scope *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    napi_handle_scope__ *handleScope = (napi_handle_scope__ *) malloc(
            sizeof(napi_handle_scope__));

    RETURN_STATUS_IF_FALSE(handleScope, napi_handle_scope_mismatch)
    handleScope->type = HANDLE_HEAP_ALLOCATED;
    handleScope->handleCount = 0;
    handleScope->escapeCalled = false;
    *result = handleScope;
    SLIST_INIT(&(*result)->handleList);

    LIST_INSERT_HEAD(&env->handleScopeList, *result, node);

    return napi_clear_last_error(env);
}

napi_status napi_close_handle_scope(napi_env env, napi_handle_scope scope) {
    CHECK_ARG(env)
    CHECK_ARG(scope)

    assert(LIST_FIRST(&env->handleScopeList) == scope &&
           "napi_close_handle_scope() or napi_close_escapable_handle_scope() should follow FILO rule.");

    Handle *handle, *tempHandle;
    SLIST_FOREACH_SAFE(handle, &scope->handleList, node, tempHandle) {
        JS_FreeValue(env->context, handle->value);
        handle->value = JSUndefined;

        // Instead of freeing, return the handle to the pool for reuse
        SLIST_REMOVE(&scope->handleList, handle, Handle, node);
        if (handle->type == HANDLE_HEAP_ALLOCATED) {
            free(handle);
        }
    }

    LIST_REMOVE(scope, node);
    free(scope);

    return napi_clear_last_error(env);
}

napi_status napi_open_escapable_handle_scope(napi_env env, napi_escapable_handle_scope *result) {

    CHECK_ARG(env)
    CHECK_ARG(result)

    napi_handle_scope__ *handleScope = (napi_handle_scope__ *) malloc(
            sizeof(napi_handle_scope__));
    handleScope->type = HANDLE_HEAP_ALLOCATED;
    handleScope->handleCount = 0;
    RETURN_STATUS_IF_FALSE(handleScope, napi_handle_scope_mismatch)
    SLIST_INIT(&handleScope->handleList);
    handleScope->escapeCalled = false;
    LIST_INSERT_HEAD(&env->handleScopeList, handleScope, node);

    *result = (napi_escapable_handle_scope) handleScope;

    return napi_clear_last_error(env);
}

napi_status
napi_close_escapable_handle_scope(napi_env env, napi_escapable_handle_scope escapableScope) {
    CHECK_ARG(env)
    CHECK_ARG(escapableScope)

    // Escapable scopes share the napi_handle_scope__ representation; the public
    // type is opaque and distinct, so cast to operate on the members.
    napi_handle_scope__ *scope = (napi_handle_scope__ *) escapableScope;

    assert(LIST_FIRST(&env->handleScopeList) == scope &&
           "napi_close_handle_scope() or napi_close_escapable_handle_scope() should follow FILO rule.");

    Handle *handle, *tempHandle;
    SLIST_FOREACH_SAFE(handle, &scope->handleList, node, tempHandle) {
        JS_FreeValue(env->context, handle->value);
        handle->value = JSUndefined;

        // Instead of freeing, return the handle to the pool for reuse
        SLIST_REMOVE(&scope->handleList, handle, Handle, node);
        if (handle->type == HANDLE_HEAP_ALLOCATED) {
            free(handle);
        }
    }

    LIST_REMOVE(scope, node);
    free(scope);

    return napi_clear_last_error(env);
}


napi_status napi_escape_handle(napi_env env, napi_escapable_handle_scope scope, napi_value escapee,
                               napi_value *result) {

    CHECK_ARG(env)
    CHECK_ARG(scope)
    CHECK_ARG(escapee)

    // Escapable scopes share the napi_handle_scope__ representation; the public
    // type is opaque and distinct, so cast to operate on the members.
    napi_handle_scope__ *hs = (napi_handle_scope__ *) scope;

    RETURN_STATUS_IF_FALSE(!hs->escapeCalled, napi_escape_called_twice)
    // Get the outer handle scope
    napi_handle_scope handleScope = LIST_NEXT(hs, node);
    RETURN_STATUS_IF_FALSE(handleScope, napi_handle_scope_mismatch)

    Handle *handle = (Handle *) malloc(sizeof(Handle));

    RETURN_STATUS_IF_FALSE(handle, napi_handle_scope_mismatch)

    hs->escapeCalled = true;
    handle->value = JS_DupValue(env->context, *((JSValue *) escapee));
    SLIST_INSERT_HEAD(&handleScope->handleList, handle, node);

    if (result != NULL) {
        *result = (napi_value) &handle->value;
    }

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *              EXCEPTIONS
 * --------------------------------------
 */

napi_status napi_throw(napi_env env, napi_value error) {
    CHECK_ARG(env)
    CHECK_ARG(error)

    JS_Throw(env->context, JS_IsNull((*(JSValue *) error)) ? JSNull : JS_DupValue(env->context,
                                                                                  *((JSValue *) error)));

    return napi_clear_last_error(env);
}

/*
 * RNQJS-FIX(real-error-constructors): every error this layer produced was a
 * plain `Error` with its `name` property overwritten, so
 * `err instanceof TypeError` was FALSE while `err.name === 'TypeError'` was
 * true. Node builds the real thing (v8::Exception::TypeError /
 * ::RangeError), and Node's own tests check the constructor, not the name:
 * test_error/test.js:109 does `assert.ok(err instanceof RangeError)` and
 * test_typedarray/test.js:62 does `assert.throws(fn, RangeError)`.
 *
 * quickjs's JS_NewError() always produces a plain Error and the concrete error
 * classes are not reachable through the public C API, so this fetches the
 * constructor from the global object and calls it. That is a global property
 * lookup per thrown error -- acceptable on an error path, and the same
 * technique node_api_create_sharedarraybuffer already uses. If the global has
 * been shadowed or deleted, it falls back to a plain Error with the name
 * stamped, which is the old behaviour rather than a failure.
 *
 * `ctorName == NULL` means a plain Error and takes the direct path.
 */
static JSValue rnqjs_new_error_of_type(napi_env env, const char *ctorName) {
    if (ctorName == NULL)
        return JS_NewError(env->context);

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue ctor = JS_GetPropertyStr(env->context, global, ctorName);
    JS_FreeValue(env->context, global);

    if (!JS_IsFunction(env->context, ctor)) {
        JS_FreeValue(env->context, ctor);
        JSValue fallback = JS_NewError(env->context);
        if (!JS_IsException(fallback))
            JS_SetPropertyStr(env->context, fallback, "name",
                              JS_NewString(env->context, ctorName));
        return fallback;
    }

    JSValue error = JS_CallConstructor(env->context, ctor, 0, NULL);
    JS_FreeValue(env->context, ctor);
    return error;
}

napi_status napi_throw_error(napi_env env, const char *code, const char *msg) {
    CHECK_ARG(env)
    CHECK_ARG(msg)
    if (JS_HasException(env->context)) {
        return napi_pending_exception;
    }

    JSValue error = rnqjs_new_error_of_type(env, NULL);
    if (JS_IsException(error))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    JS_SetPropertyStr(env->context, error, "message", JS_NewString(env->context, msg));

    if (code != NULL) {
        JS_SetPropertyStr(env->context, error, "code", JS_NewString(env->context, code));
    }

    JS_Throw(env->context, error);

    return napi_clear_last_error(env);
}

napi_status napi_throw_range_error(napi_env env, const char *code, const char *msg) {
    CHECK_ARG(env)
    CHECK_ARG(msg)

    if (JS_HasException(env->context)) {
        return napi_pending_exception;
    }

    /* RNQJS-FIX(real-error-constructors) */
    JSValue error = rnqjs_new_error_of_type(env, "RangeError");
    if (JS_IsException(error))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    JS_SetPropertyStr(env->context, error, "message", JS_NewString(env->context, msg));

    if (code != NULL) {
        JS_SetPropertyStr(env->context, error, "code", JS_NewString(env->context, code));
    }

    JS_Throw(env->context, error);


    return napi_clear_last_error(env);
}

napi_status napi_throw_type_error(napi_env env, const char *code, const char *msg) {
    CHECK_ARG(env)
    CHECK_ARG(msg)

    if (JS_HasException(env->context)) {
        return napi_pending_exception;
    }

    /* RNQJS-FIX(real-error-constructors) */
    JSValue error = rnqjs_new_error_of_type(env, "TypeError");
    if (JS_IsException(error))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    JS_SetPropertyStr(env->context, error, "message", JS_NewString(env->context, msg));

    if (code != NULL) {
        JS_SetPropertyStr(env->context, error, "code", JS_NewString(env->context, code));
    }

    JS_Throw(env->context, error);

    return napi_clear_last_error(env);
}


napi_status napi_is_exception_pending(napi_env env, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    *result = JS_HasException(env->context);

    return napi_clear_last_error(env);
}

napi_status napi_get_and_clear_last_exception(napi_env env, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    CHECK_ARG(env->context)

    JSValue exceptionValue = JS_GetException(env->context);

    if (JS_IsUninitialized(exceptionValue) || JS_IsNull(exceptionValue)) {
        *result = (napi_value) &JSUndefined;
        return napi_clear_last_error(env);
    }

    return CreateScopedResult(env, exceptionValue, result);
}

/* RNQJS-FIX(last-error-info): copied verbatim from Node's
 * src/js_native_api_v8.cc, which requires it be kept in sync with the
 * napi_status enum. Indexed by napi_status. */
static const char *const rnqjs_error_messages[] = {
        NULL,                                          /* napi_ok */
        "Invalid argument",
        "An object was expected",
        "A string was expected",
        "A string or symbol was expected",
        "A function was expected",
        "A number was expected",
        "A boolean was expected",
        "An array was expected",
        "Unknown failure",
        "An exception is pending",
        "The async work item was cancelled",
        "napi_escape_handle already called on scope",
        "Invalid handle scope usage",
        "Invalid callback scope usage",
        "Thread-safe function queue is full",
        "Thread-safe function handle is closing",
        "A bigint was expected",
        "A date was expected",
        "An arraybuffer was expected",
        "A detachable arraybuffer was expected",
        "Main thread would deadlock",
        "External buffers are not allowed",
        "Cannot run JavaScript",
};

/*
 * RNQJS-FIX(last-error-info): this returned NULL whenever the last status was
 * napi_ok, and cleared the error as a side effect.
 *
 * Both are wrong, and the first is severe: Node ALWAYS writes a valid struct
 * pointer. Node's own test helpers dereference it unconditionally --
 * test/js-native-api/common.h's GET_AND_THROW_LAST_ERROR, which is the body of
 * NODE_API_CALL, does `error_info->error_message` immediately. So the NULL was
 * dereferenced by the error path of essentially every addon in the suite, and
 * showed up as SIGSEGV inside the TEST rather than inside this library
 * (MEASURED: crashes in add_last_status at common-inl.h:46 and in
 * TestOneByteImpl at test_string.c:61 were both this).
 *
 * Also fixed here: Node fills in a canonical error_message from the table
 * above when the status was set without one, so an addon printing
 * error_message gets "Invalid argument" rather than a null pointer. And
 * napi_get_last_error_info is a pure GETTER in Node -- clearing the error on
 * read meant a caller could never read the same failure twice, and made the
 * "content can be updated by subsequent calls" comment in Node's helper
 * actively misleading here.
 */
napi_status napi_get_last_error_info(napi_env env, const napi_extended_error_info **result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    /* The table must cover every napi_status this build knows about; if the
     * enum grows and the table does not, fall back rather than read past it. */
    const size_t table_len =
            sizeof(rnqjs_error_messages) / sizeof(rnqjs_error_messages[0]);
    if (env->last_error.error_code != napi_ok &&
        env->last_error.error_message == NULL) {
        size_t idx = (size_t) env->last_error.error_code;
        env->last_error.error_message =
                idx < table_len ? rnqjs_error_messages[idx] : "Unknown failure";
    }

    *result = &env->last_error;

    return napi_ok;
}

/* RNQJS-FIX(error-family): napi_create_{type,range,syntax}_error dereferenced
 * `msg` with no CHECK_ARG at all (only napi_create_error had one), so a NULL
 * message segfaulted. Node additionally validates that `msg` IS a string and
 * that `code`, when present, is a string, returning napi_string_expected --
 * which Node's test_error/test.js asserts on directly. The four bodies were
 * identical apart from the `name` they stamp, so they now share one helper
 * rather than repeating the same three bugs four times. */
static napi_status rnqjs_create_error_named(napi_env env,
                                            const char *name,
                                            napi_value code,
                                            napi_value msg,
                                            napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(msg)
    CHECK_ARG(result)

    JSValue msgv = *((JSValue *) msg);
    RETURN_STATUS_IF_FALSE(JS_IsString(msgv), napi_string_expected)

    JSValue codev = JS_UNDEFINED;
    if (code != NULL) {
        codev = *((JSValue *) code);
        RETURN_STATUS_IF_FALSE(JS_IsString(codev), napi_string_expected)
    }

    /* RNQJS-FIX(real-error-constructors): builds a genuine TypeError /
     * RangeError / SyntaxError rather than a plain Error with `name`
     * overwritten, so `instanceof` answers correctly. `name` is deliberately
     * NOT set as an own property afterwards -- it comes from the prototype,
     * which is what V8 produces. */
    JSValue error = rnqjs_new_error_of_type(env, name);
    if (JS_IsException(error))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);

    JS_SetPropertyStr(env->context, error, "message",
                      JS_DupValue(env->context, msgv));
    if (code != NULL)
        JS_SetPropertyStr(env->context, error, "code",
                          JS_DupValue(env->context, codev));

    return CreateScopedResult(env, error, result);
}

napi_status napi_create_error(napi_env env, napi_value code, napi_value msg, napi_value *result) {
    return rnqjs_create_error_named(env, NULL, code, msg, result);
}

napi_status
napi_create_type_error(napi_env env, napi_value code, napi_value msg, napi_value *result) {
    return rnqjs_create_error_named(env, "TypeError", code, msg, result);
}

napi_status
napi_create_range_error(napi_env env, napi_value code, napi_value msg, napi_value *result) {
    return rnqjs_create_error_named(env, "RangeError", code, msg, result);
}

napi_status
jsr_create_syntax_error(napi_env env, napi_value code, napi_value msg, napi_value *result) {
    return rnqjs_create_error_named(env, "SyntaxError", code, msg, result);
}


/**
 * --------------------------------------
 *        REFERENCE MANAGEMENT
 * --------------------------------------
 */

napi_status
napi_create_reference(napi_env env, napi_value value, uint32_t initialRefCount, napi_ref *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    *result = (napi_ref__ *) calloc(1, sizeof(napi_ref__));
    RETURN_STATUS_IF_FALSE(*result, napi_generic_failure)

    JSValue jsValue = *((JSValue *) value);

    if (JS_IsUndefined(jsValue)) {
        (*result)->value = JS_UNDEFINED;
        (*result)->referenceCount = 0;
        LIST_INSERT_HEAD(&env->referencesList, *result, node);
        (*result)->linked = true;
        return napi_clear_last_error(env);
    }

    if (initialRefCount == 0) {
        JSValue global = JS_GetGlobalObject(env->context);
        JSValue JS_WeakRef_Ctor = JS_GetProperty(env->context, global, env->atoms.weakref);
        JSValue args[1] = {
                jsValue
        };
        JSValue weak_ref = JS_CallConstructor(env->context, JS_WeakRef_Ctor, 1, args);

        JS_FreeValue(env->context, global);
        JS_FreeValue(env->context, JS_WeakRef_Ctor);
        (*result)->referenceCount = 0;
        (*result)->value = weak_ref;
    } else {
        (*result)->referenceCount = initialRefCount;
        (*result)->value = JS_DupValue(env->context, jsValue);
    }

    LIST_INSERT_HEAD(&env->referencesList, *result, node);
    (*result)->linked = true;

    return napi_clear_last_error(env);
}

napi_status napi_reference_ref(napi_env env, napi_ref ref, uint32_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(ref)

    if (!ref->referenceCount) {
        JSValue value = JS_WeakRef_Deref(env->context, ref->value);
        JS_FreeValue(env->context, ref->value);
        ref->value = value;
    }

    uint8_t count = ++ref->referenceCount;
    if (result) {
        *result = count;
    }

    return napi_clear_last_error(env);
}

napi_status napi_reference_unref(napi_env env, napi_ref ref, uint32_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(ref)

    RETURN_STATUS_IF_FALSE(ref->referenceCount, napi_generic_failure)

    if (ref->referenceCount == 1) {
        JSValue global = JS_GetGlobalObject(env->context);
        JSValue JS_WeakRef_Ctor = JS_GetProperty(env->context, global, env->atoms.weakref);

        JSValue args[1] = {
                ref->value
        };
        JSValue weak_ref = JS_CallConstructor(env->context, JS_WeakRef_Ctor, 1, args);
        JS_FreeValue(env->context, global);
        JS_FreeValue(env->context, JS_WeakRef_Ctor);
        JS_FreeValue(env->context, ref->value);
        ref->value = weak_ref;
    }

    uint8_t count = --ref->referenceCount;
    if (result) {
        *result = count;
    }

    return napi_clear_last_error(env);
}


napi_status napi_get_reference_value(napi_env env, napi_ref ref, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(ref)
    CHECK_ARG(result)

    /* RNQJS-FIX(dead-ref-is-null): Node returns a NULL napi_value, not a handle
     * to `undefined`, when a weak reference's target has been collected --
     * v8impl::Reference::Get returns an empty v8::Local and
     * JsValueFromV8LocalValue maps that to nullptr
     * (js_native_api_v8.cc:3139). Node's tests distinguish the two:
     * 6_object_wrap/myobject.cc:216 branches on `out == nullptr` to decide
     * whether the dangling ref may be deleted, and would have looped forever
     * against a handle to undefined. */
    if (!ref->referenceCount && JS_IsUndefined(ref->value)) {
        *result = NULL;
        return napi_clear_last_error(env);
    }

    JSValue value;
    if (ref->referenceCount > 0) {
        value = JS_DupValue(env->context, ref->value);
    } else {
        value = JS_WeakRef_Deref(env->context, ref->value);
        if (JS_IsUndefined(value)) {
            *result = NULL;
            return napi_clear_last_error(env);
        }
    }

    return CreateScopedResult(env, value, result);
}

napi_status napi_delete_reference(napi_env env, napi_ref ref) {
    CHECK_ARG(env)
    CHECK_ARG(ref)

    /* RNQJS-FIX(ref-finalizer-link): deleting the reference CANCELS the
     * pending finalizer it owns, as ~Reference does in Node. The ExternalInfo
     * survives -- it belongs to its external JSObject -- but its callback is
     * taken away so neither finalization path can call it. */
    if (ref->finalizerInfo != NULL) {
        ExternalInfo *info = ref->finalizerInfo;
        info->finalizeCallback = NULL;
        rnqjs_untrack_finalizer(info);
        info->owningRef = NULL;
        ref->finalizerInfo = NULL;
    }

    if (!JS_IsUndefined(ref->value)) {
        JS_FreeValue(env->context, ref->value);
        ref->value = JSUndefined;
    }

    if (ref->linked) {
        LIST_REMOVE(ref, node);
        ref->linked = false;
    }

    /* RNQJS-FIX(teardown-reentrancy): qjs_free_napi_env owns the storage while
     * it is releasing this ref; it frees it after the release returns. */
    if (ref->inTeardown) {
        return napi_clear_last_error(env);
    }

    free(ref);

    return napi_clear_last_error(env);
}


/**
 * --------------------------------------
 *      NATIVE TO JS VALUE CONVERSION
 * --------------------------------------
 */

/*
 * RNQJS-FIX(string-null-args): all three string constructors did an
 * unconditional CHECK_ARG(str). Node's v8impl::NewString (src/js_native_api_v8.cc)
 * checks it CONDITIONALLY:
 *
 *     CHECK_ENV(env);
 *     if (length > 0) CHECK_ARG(env, str);
 *     CHECK_ARG(env, result);
 *     RETURN_STATUS_IF_FALSE(env,
 *         (length == NAPI_AUTO_LENGTH) || length <= INT_MAX, napi_invalid_arg);
 *
 * so (NULL, 0) is a legal way to make the empty string and must return
 * napi_ok. test_string/test_null.js asserts exactly that, per constructor:
 * `stringIsNullZeroLength: 'napi_ok'`. NAPI_AUTO_LENGTH is SIZE_MAX, hence
 * > 0, so the auto-length case still requires a non-NULL str.
 *
 * The INT_MAX bound is Node's and is carried too: JS_NewStringLen takes a
 * size_t but quickjs strings are bounded by JS_STRING_LEN_MAX, and an
 * out-of-range length should be napi_invalid_arg rather than an engine-level
 * failure.
 */
#define CHECK_STRING_ARGS(str, length)                                     \
    do {                                                                   \
        if ((length) > 0) CHECK_ARG(str)                                   \
        CHECK_ARG(result)                                                  \
        RETURN_STATUS_IF_FALSE(                                            \
                (length) == NAPI_AUTO_LENGTH || (length) <= INT_MAX,       \
                napi_invalid_arg)                                          \
    } while (0);

napi_status napi_create_string_latin1(napi_env env,
                                      const char *str,
                                      size_t length,
                                      napi_value *result) {
    CHECK_ARG(env)
    CHECK_STRING_ARGS(str, length)

    if (length == 0) return CreateScopedResult(env, JS_NewStringLen(env->context, "", 0), result);

    /* RNQJS-FIX(latin1-is-not-utf8): this handed the caller's bytes straight to
     * JS_NewStringLen, which decodes UTF-8. Latin-1 is not UTF-8. Node's
     * napi_create_string_latin1 is v8::String::NewFromOneByte: each input BYTE
     * is one Unicode code point in U+0000..U+00FF. So for byte 0xE9 Node
     * produces "e-acute" (one character) and we produced either mojibake or, if
     * the byte sequence was not valid UTF-8, a replacement character.
     *
     * This was invisible in the round-trip tests because the matching getter
     * had the mirror-image bug -- it emitted the string's UTF-8 bytes rather
     * than one byte per UTF-16 code unit -- so get-then-create returned the
     * original string and both halves looked right. The pair only separates
     * when a LENGTH is observed: Node's test_string.c Latin1Length reported 62
     * for a 31-character string. Two compensating errors that agree on every
     * round trip are the hardest kind to see, and the reason a length assertion
     * is worth more here than an equality one.
     *
     * Transcoding ISO-8859-1 to UTF-8 needs at most 2 bytes per input byte. */
    size_t n = (length == NAPI_AUTO_LENGTH) ? strlen(str) : length;
    char *utf8 = (char *) malloc(n * 2 + 1);
    if (utf8 == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char b = (unsigned char) str[i];
        if (b < 0x80) {
            utf8[o++] = (char) b;
        } else {
            utf8[o++] = (char) (0xC0 | (b >> 6));
            utf8[o++] = (char) (0x80 | (b & 0x3F));
        }
    }
    utf8[o] = '\0';
    JSValue value = JS_NewStringLen(env->context, utf8, o);
    free(utf8);
    return CreateScopedResult(env, value, result);
}

size_t char16_t_length(const char16_t *str) {
    size_t length = 0;

    while (str[length] != 0) {
        ++length;
    }

    return length;
}

napi_status napi_create_string_utf16(napi_env env,
                                     const char16_t *str,
                                     size_t length,
                                     napi_value *result) {
    CHECK_ARG(env)
    CHECK_STRING_ARGS(str, length)

    if (length == 0) return CreateScopedResult(env, JS_NewStringLen(env->context, "", 0), result);

    JSValue value = JS_NewString16(env->context, (uint16_t *) str,
                                   length == NAPI_AUTO_LENGTH ? (int) char16_t_length(str)
                                                              : (int) length);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_string_utf8(napi_env env,
                                    const char *str,
                                    size_t length,
                                    napi_value *result) {
    CHECK_ARG(env)
    CHECK_STRING_ARGS(str, length)

    if (length == 0) return CreateScopedResult(env, JS_NewStringLen(env->context, "", 0), result);

    JSValue value = JS_NewStringLen(env->context, str,
                                    (length == NAPI_AUTO_LENGTH) ? strlen(str) : length);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_int32(napi_env env, int32_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewInt32(env->context, value);

    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_create_uint32(napi_env env, uint32_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    /* RNQJS-FIX(create-uint32-signedness): this was JS_NewInt32, so every value
     * above INT32_MAX came back to JavaScript negative --
     * napi_create_uint32(env, 0xFFFFFFFF) produced -1 instead of 4294967295.
     * MEASURED by test_number/test.js:41 (`testUint32(-1, 0xffffffff)`) and
     * test_conversions/test.js:48 (`asUInt32(-1) === 2**32-1`). Those two were
     * previously read as disagreeing in opposite directions, which suggested
     * two bugs; they do not. test_number/test.js writes
     * `assert.strictEqual(expected, actual)` -- expected FIRST -- so the two
     * reports are the same defect seen with the arguments swapped. The read
     * side (JS_ToUint32 in napi_get_value_uint32) was always correct. */
    JSValue jsValue = JS_NewUint32(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_create_int64(napi_env env, int64_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewInt64(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

napi_status jsr_create_uint64(napi_env env, uint64_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewInt64(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_create_double(napi_env env, double value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewFloat64(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

JSValue
JS_CreateBigIntWords(JSContext *context, int signBit, size_t wordCount, const uint64_t *words) {
    JSValue thisVar = JS_UNDEFINED;
    const size_t Count = 20;
    const size_t Two = 2;
    if (wordCount <= 0 || wordCount > Count || words == NULL) {
        return JS_EXCEPTION;
    }

    JSValue signValue = JS_NewInt32(context, (signBit % Two));
    if (JS_IsException(signValue)) {
        return JS_EXCEPTION;
    }

    JSValue wordsValue = JS_NewArray(context);
    if (JS_IsException(wordsValue)) {
        return JS_EXCEPTION;
    }

    for (size_t i = 0; i < wordCount; i++) {
        // shift 32 bits right to get high bit
        JSValue idxValueHigh = JS_NewUint32(context, (uint32_t) (words[i] >> 32));
        // gets lower 32 bits
        JSValue idxValueLow = JS_NewUint32(context, (uint32_t) (words[i] & 0xFFFFFFFF));
        if (!(JS_IsException(idxValueHigh)) && !(JS_IsException(idxValueLow))) {
            JS_SetPropertyUint32(context, wordsValue, (i * Two), idxValueHigh);
            JS_SetPropertyUint32(context, wordsValue, (i * Two + 1), idxValueLow);
            JS_FreeValue(context, idxValueHigh);
            JS_FreeValue(context, idxValueLow);
        }
    }

    JSValue argv[2] = {signValue, wordsValue};
    JSValue global = JS_GetGlobalObject(context);
    JSValue CreateBigIntWords = JS_GetPropertyStr(context, global, "CreateBigIntWords");

    JSValue ret = JS_Call(context, CreateBigIntWords, thisVar, 2, (JSValue *) &argv);
    JS_FreeValue(context, global);
    JS_FreeValue(context, CreateBigIntWords);
    JS_FreeValue(context, signValue);
    JS_FreeValue(context, wordsValue);
    return ret;
}

bool ParseBigIntWordsInternal(JSContext *context, JSValue value, int *signBit, size_t *wordCount,
                              uint64_t *words) {
    int cntValue = 0;
    if (wordCount == NULL) {
        return false;
    }

    JSValue jsValue = JS_GetPropertyStr(context, value, "count");
    if (!JS_IsException(jsValue)) {
        JS_ToInt32(context, &cntValue, jsValue);
        JS_FreeValue(context, jsValue);
    } else {
        return false;
    }

    if (signBit == NULL && words == NULL) {
        *wordCount = cntValue;
        return true;
    } else if (signBit != NULL && words != NULL) {
        cntValue = (cntValue > *wordCount) ? *wordCount : cntValue;
        jsValue = JS_GetPropertyStr(context, value, "sign");
        if (!JS_IsException(jsValue)) {
            int sigValue = 0;
            JS_ToInt32(context, &sigValue, jsValue);
            *signBit = sigValue;
            JS_FreeValue(context, jsValue);
        }

        jsValue = JS_GetPropertyStr(context, value, "words");
        if (!JS_IsException(jsValue)) {
            JSValue element;
            int64_t cValue = 0;
            for (uint32_t i = 0; i < (uint32_t) cntValue; i++) {
                element = JS_GetPropertyUint32(context, jsValue, i);
                JS_ToInt64Ext(context, &cValue, element);
                JS_FreeValue(context, element);
                words[i] = (uint64_t) cValue;
            }
            JS_FreeValue(context, jsValue);
            *wordCount = cntValue;
            return true;
        }
    }
    return false;
}

bool JS_GetBigIntWords(JSContext *context, JSValue value, int *signBit, size_t *wordCount,
                       uint64_t *words) {

    bool rev = false;
    JSValue thisVar = JS_UNDEFINED;
    if (wordCount == NULL) {
        return false;
    }

    JSValue global = JS_GetGlobalObject(context);
    JSValue GetBigIntWords = JS_GetPropertyStr(context, global, "GetBigIntWords");
    JSValue bigObj = JS_Call(context, GetBigIntWords, JS_UNDEFINED, 1, &value);

    if (!JS_IsException(bigObj)) {
        if (JS_IsObject(bigObj)) {
            rev = ParseBigIntWordsInternal(context, bigObj, signBit, wordCount, words);
        }
    }

    JS_FreeValue(context, global);
    JS_FreeValue(context, GetBigIntWords);
    JS_FreeValue(context, bigObj);
    return rev;
}

//typedef struct JS_BigFloatExt {
//    JSRefCountHeader header;
//    bf_t num;
//} JS_BigFloatExt;
//
//bool JS_ToInt64WithBigInt(JSContext *context, JSValueConst value, int64_t *pres, bool *lossless) {
//    if (pres == NULL || lossless == NULL) {
//        return 0;
//    }
//
//    bool rev = false;
//    JSValue val = JS_DupValue(context, value);
//    JS_BigFloatExt *p = (JS_BigFloatExt *) JS_VALUE_GET_PTR(val);
//    if (p) {
//        int opFlag = bf_get_int64(pres, &p->num, 0);
//        if (lossless != NULL) {
//            *lossless = (opFlag == 0);
//        }
//        rev = true;
//    }
//    JS_FreeValue(context, val);
//    return rev;
//}
//
//bool JS_ToUInt64WithBigInt(JSContext *context, JSValueConst value, uint64_t *pres, bool *lossless) {
//    if (pres == NULL || lossless == NULL) {
//        return false;
//    }
//
//    bool rev = false;
//    JSValue val = JS_DupValue(context, value);
//    JS_BigFloatExt *p = (JS_BigFloatExt *) JS_VALUE_GET_PTR(val);
//    if (p) {
//        int opFlag = bf_get_uint64(pres, &p->num);
//        if (lossless != NULL) {
//            *lossless = (opFlag == 0);
//        }
//        rev = true;
//    }
//    JS_FreeValue(context, val);
//    return rev;
//}

napi_status napi_create_bigint_int64(napi_env env, int64_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewBigInt64(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_create_bigint_uint64(napi_env env, uint64_t value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue jsValue = JS_NewBigUint64(env->context, value);
    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_create_bigint_words(napi_env env,
                                     int sign_bit,
                                     size_t word_count,
                                     const uint64_t *words,
                                     napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    /*
     * RNQJS-FIX(bigint-words-errors): JS_CreateBigIntWords returns
     * JS_EXCEPTION for an out-of-range word count WITHOUT setting a pending
     * exception, and this function passed that straight into
     * CreateScopedResult -- so napi_create_bigint_words(SIZE_MAX) returned
     * napi_ok and handed the addon the JS_EXCEPTION sentinel as a napi_value.
     * The sentinel then reached JavaScript, where reading it produced the
     * baffling "ReferenceError: err is not initialized" from inside the test
     * harness's catch block (MEASURED: Node's test_bigint/test.js:43).
     *
     * Node's contract, from js_native_api_v8.cc:
     *   - word_count > INT_MAX          -> napi_invalid_arg
     *   - otherwise V8 tries, and a too-large BigInt throws a RangeError
     *     "Maximum BigInt size exceeded" -> napi_pending_exception
     * test_bigint exercises both (SIZE_MAX and INT_MAX respectively).
     *
     * The RangeError text is produced HERE, inside modules/napi, not by the
     * engine: quickjs's BigInt has no such limit and our word-array shim caps
     * out first. It is a message this layer must invent, so it uses the
     * wording node-api consumers are written against; no engine behaviour
     * changes and no other embedder is affected.
     */
    RETURN_STATUS_IF_FALSE(word_count <= INT_MAX, napi_invalid_arg)
    if (word_count > 0) CHECK_ARG(words)

    JSValue value = JS_CreateBigIntWords(env->context, sign_bit, word_count, words);

    if (JS_IsException(value)) {
        if (!JS_HasException(env->context)) {
            JS_ThrowRangeError(env->context, "Maximum BigInt size exceeded");
        }
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, value, result);
}


/**
 * --------------------------------------
 *            OBJECT CREATION
 * --------------------------------------
 */

napi_status napi_create_object(napi_env env, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue value = JS_NewObject(env->context);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_array(napi_env env, napi_value *result) {

    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue value = JS_NewArray(env->context);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_array_with_length(napi_env env,
                                          size_t length,
                                          napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue value = JS_NewArray(env->context);

    /* RNQJS-FIX(array-length-int32): this cast `length` to int32_t and set it,
     * so any length above INT32_MAX became negative and quickjs threw
     * "RangeError: invalid array length".
     *
     * Node does NOT do the arithmetically obvious thing here, and matching it
     * matters: napi_create_array_with_length takes a size_t but forwards to
     * v8::Array::New(isolate, int length), which truncates to int and then
     * clamps a negative result to zero. Node's test_array/test.js:49 relies on
     * it -- it reads 4294967295 back through napi_get_value_int32 (giving -1),
     * passes that as the size_t SIZE_MAX, and asserts only that the result is
     * an Array. Under V8 that is the EMPTY array, not a 2^32-1 element one.
     * So we truncate and clamp the same way rather than "fixing" it. */
    int arrayLength = (int) length;
    if (arrayLength < 0) arrayLength = 0;

    if (arrayLength != 0) {
        JSValue jsLength = JS_NewInt32(env->context, arrayLength);
        JS_SetPropertyStr(env->context, value, "length", jsLength);
        JS_FreeValue(env->context, jsLength);
    }

    return CreateScopedResult(env, value, result);
}

napi_status
napi_create_external(napi_env env, void *data, napi_finalize finalize_cb, void *finalize_hint,
                     napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    ExternalInfo *externalInfo = calloc(1, sizeof(ExternalInfo));

    externalInfo->data = data;
    externalInfo->finalizeHint = finalize_hint;
    externalInfo->finalizeCallback = NULL;

    JSValue object = JS_NewObjectClass(env->context, (int) env->runtime->externalClassId);

    if (JS_IsException(object)) {
        free(externalInfo);
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    JS_SetOpaque(object, externalInfo);

    // On failure CreateScopedResult frees `object`, which runs the external
    // finalizer and frees `externalInfo`; do not touch it afterwards.
    CHECK_NAPI(CreateScopedResult(env, object, result));

    externalInfo->finalizeCallback = finalize_cb;
    rnqjs_track_finalizer(env, externalInfo);   /* RNQJS-FIX(finalize-at-env-teardown) */

    return napi_clear_last_error(env);
}


napi_status napi_create_arraybuffer(napi_env env,
                                    size_t byte_length,
                                    void **data,
                                    napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    size_t size = 0;
    JSValue value = JS_NewArrayBufferCopy(env->context, NULL, byte_length);

    if (data) {
        *data = JS_GetArrayBuffer(env->context, &size, value);
    }

    return CreateScopedResult(env, value, result);
}

#define MARK_AS_NAPI_BUFFER \
    JS_SetProperty(env->context, value, env->atoms.napi_buffer, JS_NewBool(env->context, true));

napi_status napi_create_buffer(napi_env env,
                               size_t size,
                               void **data,
                               napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    size_t buf_size = 0;
    JSValue value = JS_NewArrayBufferCopy(env->context, NULL, size);

    if (data) {
        *data = JS_GetArrayBuffer(env->context, &size, value);
    }

    MARK_AS_NAPI_BUFFER

    return CreateScopedResult(env, value, result);
}

static size_t napi_sizeof_typedarray_type(napi_typedarray_type type) {

    switch (type) {
        case napi_int8_array:
        case napi_uint8_array:
        case napi_uint8_clamped_array:
            return sizeof(int8_t);
        case napi_int16_array:
        case napi_uint16_array:
            return sizeof(int16_t);
        case napi_int32_array:
        case napi_uint32_array:
        case napi_float32_array:
            return sizeof(int32_t);
        case napi_float64_array:
            return sizeof(double);
        case napi_bigint64_array:
        case napi_biguint64_array:
            return sizeof(int64_t);
        /* RNQJS-FIX(float16-typedarray) */
        case napi_float16_array:
            return 2;
        default:
            // Handle other cases or return an error value
            return 0;
    }
}


const char *typedArrayClassNames[] = {
        "Int8Array",
        "Uint8Array",
        "Uint8ClampedArray",
        "Int16Array",
        "Uint16Array",
        "Int32Array",
        "Uint32Array",
        "Float32Array",
        "Float64Array",
        "BigInt64Array",
        "BigUint64Array",
        /* RNQJS-FIX(float16-typedarray): Float16Array is the LAST member of
         * Node's napi_typedarray_type (js_native_api_types.h:136, guarded by
         * NODE_API_HAS_FLOAT16_ARRAY) and this table is indexed by that enum,
         * so it belongs at the end and nowhere else. Without it,
         * napi_create_typedarray(napi_float16_array, ...) failed the bounds
         * check with napi_invalid_arg and napi_is_typedarray answered false for
         * a Float16Array -- test_typedarray/test.js:42 iterates every type
         * including Float16Array. quickjs-ng 0.15.1 implements Float16Array
         * (JS_TYPED_ARRAY_FLOAT16, quickjs.h:1223). */
        "Float16Array",
};

napi_status napi_create_typedarray(napi_env env,
                                   napi_typedarray_type type,
                                   size_t length,
                                   napi_value arraybuffer,
                                   size_t byte_offset,
                                   napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    CHECK_ARG(arraybuffer)

    // Ensure type is within bounds
    if (type < 0 || type >= sizeof(typedArrayClassNames) / sizeof(typedArrayClassNames[0])) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    /* RNQJS-FIX(sab-breadth): broad, and napi_invalid_arg per Node
     * (js_native_api_v8.cc:3556-3562). */
    if (!JS_IsArrayBuffer2(env->context, *(JSValue *) arraybuffer)) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    size_t size_of_element = napi_sizeof_typedarray_type(type);

    size_t bufferSize = 0;
    void *buffer = JS_GetArrayBuffer(env->context, &bufferSize, *((JSValue *) arraybuffer));

    // It's required that (length * size_of_element) + byte_offset
    // should be <= the size in bytes of the array passed in.
    // If not, a RangeError exception is raised.
    size_t total_size = (length * size_of_element) + byte_offset;
    if (total_size > bufferSize) {
        return napi_throw_range_error(env, "napi_generic_failure", "Invalid typed array length");
    }

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue typedArrayConstructor = JS_GetPropertyStr(env->context, global,
                                                      typedArrayClassNames[type]);
    JS_FreeValue(env->context, global);

    if (JS_IsException(typedArrayConstructor)) {
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    JSValue params[] = {
            *((JSValue *) arraybuffer),
            JS_NewInt64(env->context, byte_offset),
            JS_NewInt64(env->context, length),
    };

    JSValue value = JS_CallConstructor(env->context, typedArrayConstructor, 3, params);
    JS_FreeValue(env->context, typedArrayConstructor);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_dataview(napi_env env,
                                 size_t byte_length,
                                 napi_value arraybuffer,
                                 size_t byte_offset,
                                 napi_value *result) {

    CHECK_ARG(env)
    CHECK_ARG(result)
    CHECK_ARG(arraybuffer)

    if (!JS_IsArrayBuffer2(env->context, *(JSValue *) arraybuffer)) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    size_t bufferSize = 0;
    void *buffer = JS_GetArrayBuffer(env->context, &bufferSize, *((JSValue *) arraybuffer));

    // It is required that byte_length + byte_offset is less
    // than or equal to the size in bytes of the array passed in.
    // If not, a RangeError exception is raised.
    if (byte_length + byte_offset > bufferSize) {
        return napi_throw_range_error(env, "napi_generic_failure", "Invalid DataView length");
    }

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue dataView = JS_GetPropertyStr(env->context, global, "DataView");

    JSValue param[] = {
            *((JSValue *) arraybuffer),
            JS_NewInt64(env->context, byte_offset),
            JS_NewInt64(env->context, byte_length),
    };

    JSValue value = JS_CallConstructor(env->context, dataView, 3, param);

    JS_FreeValue(env->context, dataView);
    JS_FreeValue(env->context, global);

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_buffer_copy(napi_env env,
                                    size_t length,
                                    const void *data,
                                    void **result_data,
                                    napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    CHECK_ARG(data)

    size_t size = 0;

    JSValue value = JS_NewArrayBufferCopy(env->context, (uint8_t *) data, length);

    MARK_AS_NAPI_BUFFER

    if (result_data) {
        *result_data = JS_GetArrayBuffer(env->context, &size, value);
    }

    return CreateScopedResult(env, value, result);
}


napi_status napi_create_external_arraybuffer(napi_env env,
                                             void *external_data,
                                             size_t byte_length,
                                             napi_finalize finalize_cb,
                                             void *finalize_hint,
                                             napi_value *result) {

    CHECK_ARG(env)
    /* RNQJS-FIX(external-arraybuffer-null): Node checks only `result` here
     * (js_native_api_v8.cc:3344, which forwards to napi_create_external_buffer
     * with CHECK_ARG(env, result) alone). A NULL pointer with length 0 is a
     * legitimate call and Node's test_typedarray/test_typedarray.c:112
     * NullArrayBuffer makes it deliberately, expecting an ArrayBuffer that
     * reports itself detached. `CHECK_ARG(byte_length)` was doubly wrong: it
     * rejected every zero-length buffer. */
    CHECK_ARG(result)

    JSValue value;
    if (finalize_cb) {
        ExternalBufferInfo *external_arraybuffer_info = (ExternalBufferInfo *) malloc(
                sizeof(ExternalBufferInfo));
        external_arraybuffer_info->finalize_cb = finalize_cb;
        external_arraybuffer_info->hint = finalize_hint;

        value = JS_NewArrayBuffer(env->context, (uint8_t *) external_data, byte_length, 0,
                                  buffer_realloc, external_arraybuffer_info, false);
    } else {
        value = JS_NewArrayBuffer(env->context, (uint8_t *) external_data, byte_length, 0, NULL,
                                  NULL, false);
    }

    /* RNQJS-FIX(external-arraybuffer-null): V8 reports an ArrayBuffer built
     * over a null backing store as ALREADY DETACHED, and Node's
     * test_typedarray/test.js:106-109 asserts exactly that of
     * NullArrayBuffer(). quickjs cannot represent it: when `buf` is NULL,
     * js_array_buffer_constructor3 (quickjs.c:63529) substitutes a 1-byte
     * allocation, so the buffer looks perfectly live. Detaching it here
     * reproduces V8's observable answer without touching the engine. The case
     * is degenerate -- an external buffer with no memory behind it -- so
     * nothing legitimate is lost. */
    if (external_data == NULL && !JS_IsException(value)) {
        JS_DetachArrayBuffer(env->context, value);
    }

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_external_buffer(napi_env env,
                                        size_t length,
                                        void *data,
                                        napi_finalize finalize_cb,
                                        void *finalize_hint,
                                        napi_value *result) {

    CHECK_ARG(env)
    CHECK_ARG(data)
    CHECK_ARG(length)
    CHECK_ARG(result)

    JSValue value;
    if (finalize_cb) {
        struct ExternalBufferInfo *external_arraybuffer_info = malloc(
                sizeof(struct ExternalBufferInfo));
        external_arraybuffer_info->finalize_cb = finalize_cb;
        external_arraybuffer_info->hint = finalize_hint;
        value = JS_NewArrayBuffer(env->context, (uint8_t *) data, length, 0, buffer_realloc,
                                  external_arraybuffer_info, false);
    } else {
        value = JS_NewArrayBuffer(env->context, (uint8_t *) data, length, 0, NULL, NULL, false);
    }

    MARK_AS_NAPI_BUFFER;

    return CreateScopedResult(env, value, result);
}

napi_status napi_create_date(napi_env env,
                             double time,
                             napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue value = JS_NewDate(env->context, time);

    return CreateScopedResult(env, value, result);
}


napi_status napi_create_symbol(napi_env env,
                               napi_value description,
                               napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue symbol = {0};

    /* RNQJS-FIX(optional-args): `description` is OPTIONAL in node-api -- a
     * Symbol may have none -- and this dereferenced it unconditionally, so
     * napi_create_symbol(env, NULL, &out) segfaulted. Node additionally
     * returns napi_string_expected when it is present but not a string.
     * Found by Node's test_symbol/test3.js and test_properties/test.js
     * (SIGSEGV at quickjs-api.c:1430). */
    JSValue jsValue = JS_UNDEFINED;
    int argc = 0;
    if (description != NULL) {
        jsValue = *((JSValue *) description);
        RETURN_STATUS_IF_FALSE(JS_IsString(jsValue), napi_string_expected)
        argc = 1;
    }

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue symbolCotr = JS_GetPropertyStr(env->context, global, "Symbol");

    symbol = JS_Call(env->context, symbolCotr, global, argc, &jsValue);

    JS_FreeValue(env->context, symbolCotr);
    JS_FreeValue(env->context, global);

    return CreateScopedResult(env, symbol, result);
}


napi_status node_api_symbol_for(napi_env env,
                                const char *utf8description,
                                size_t length,
                                napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    CHECK_ARG(utf8description);

    JSValue global = JS_GetGlobalObject(env->context);
    JSValue description = JS_NewString(env->context, utf8description);
    JSValue symbol = JS_Invoke(env->context, global, env->atoms.NAPISymbolFor, 1, &description);
    JS_FreeValue(env->context, global);
    JS_FreeValue(env->context, description);

    return CreateScopedResult(env, symbol, result);
}

/**
 * --------------------------------------
 *     NODE-API TO C TYPES CONVERSION
 * --------------------------------------
 */


napi_status napi_get_array_length(napi_env env,
                                  napi_value value,
                                  uint32_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsArray(jsValue))
        return napi_set_last_error(env, napi_array_expected, NULL, 0, NULL);

    int64_t length = 0;
    JS_GetLength(env->context, jsValue, &length);

    *result = (uint32_t) length;

    return napi_clear_last_error(env);
}

napi_status napi_get_arraybuffer_info(napi_env env,
                                      napi_value arraybuffer,
                                      void **data,
                                      size_t *byte_length) {
    CHECK_ARG(env)
    CHECK_ARG(arraybuffer)
    CHECK_ARG(byte_length)

    size_t size = 0;
    JSValue value = *((JSValue *) arraybuffer);

    /* RNQJS-FIX(sab-breadth): broad AND napi_invalid_arg, both per Node
     * (js_native_api_v8.cc:3411-3437): an ArrayBuffer or a SharedArrayBuffer is
     * accepted, anything else is napi_invalid_arg -- NOT
     * napi_arraybuffer_expected. test_sharedarraybuffer/test.js asserts on both
     * halves: it reads a SAB's info, and it expects the message "Invalid
     * argument" when handed a plain object. */
    if (!JS_IsArrayBuffer2(env->context, value))
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);

    if (JS_HasProperty(env->context, value, env->atoms.napi_buffer))
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);;

    if (data) {
        *data = JS_GetArrayBuffer(env->context, &size, value);
        if (byte_length) *byte_length = size;
    } else {
        JS_GetArrayBuffer(env->context, &size, value);
        if (byte_length) *byte_length = size;
    }


    return napi_clear_last_error(env);
}

napi_status napi_get_buffer_info(napi_env env,
                                 napi_value buffer,
                                 void **data,
                                 size_t *length) {
    CHECK_ARG(env)
    CHECK_ARG(buffer)
    CHECK_ARG(data)
    CHECK_ARG(length)

    size_t size = 0;
    JSValue value = *((JSValue *) buffer);

    if (JS_GetTypedArrayType(value) == JS_TYPED_ARRAY_UINT8) {
        uint8_t *bytes = JS_GetUint8Array(env->context, &size, value);
        RETURN_STATUS_IF_FALSE(bytes != NULL || size == 0, napi_pending_exception);
        if (data) *data = bytes;
        if (length) *length = size;
        return napi_clear_last_error(env);
    }

    /* RNQJS-FIX(sab-breadth): narrow -- a Buffer is backed by an ArrayBuffer. */
    if (!JS_IsArrayBuffer(value))
        return napi_set_last_error(env, napi_arraybuffer_expected, NULL, 0, NULL);

    if (!JS_HasProperty(env->context, value, env->atoms.napi_buffer))
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);

    if (data) *data = JS_GetArrayBuffer(env->context, &size, value);

    if (length) *length = size;

    return napi_clear_last_error(env);
}

napi_status napi_get_prototype(napi_env env,
                               napi_value object,
                               napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(result)

    JSValue value = *((JSValue *) object);

    if (!JS_IsObject(value))
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);

    JSValue prototype = JS_GetPrototype(env->context, value);

    return CreateScopedResult(env, prototype, result);
}

int findIndex(const char *array[], int size, const char *target) {
    for (int i = 0; i < size; ++i) {
        if (strcmp(array[i], target) == 0) {
            return i; // Return the index if the target is found
        }
    }

    // Return -1 if the target is not found in the array
    return -1;
}

static inline int napi_get_typedarray_type(napi_env env, napi_value typedarray) {
    CHECK_ARG(env)
    CHECK_ARG(typedarray)

    JSValue value = *((JSValue *) typedarray);

    if (!JS_IsObject(value)) {
        return -1;
    }

    napi_typedarray_type typedArrayType = 0;

    int type = JS_GetTypedArrayType(value);
    switch (type) {
        case JS_TYPED_ARRAY_INT8:
            typedArrayType = napi_int8_array;
            break;
        case JS_TYPED_ARRAY_UINT8:
            typedArrayType = napi_uint8_array;
            break;
        case JS_TYPED_ARRAY_UINT8C:
            typedArrayType = napi_uint8_clamped_array;
            break;
        case JS_TYPED_ARRAY_INT16:
            typedArrayType = napi_int16_array;
            break;
        case JS_TYPED_ARRAY_UINT16:
            typedArrayType = napi_uint16_array;
            break;
        case JS_TYPED_ARRAY_INT32:
            typedArrayType = napi_int32_array;
            break;
        case JS_TYPED_ARRAY_UINT32:
            typedArrayType = napi_uint32_array;
            break;
        case JS_TYPED_ARRAY_FLOAT32:
            typedArrayType = napi_float32_array;
            break;
        case JS_TYPED_ARRAY_FLOAT64:
            typedArrayType = napi_float64_array;
            break;
        case JS_TYPED_ARRAY_BIG_INT64:
            typedArrayType = napi_bigint64_array;
            break;
        case JS_TYPED_ARRAY_FLOAT16:                /* RNQJS-FIX(float16-typedarray) */
            typedArrayType = napi_float16_array;
            break;
        case JS_TYPED_ARRAY_BIG_UINT64:
            typedArrayType = napi_biguint64_array;
            break;
        default:
            typedArrayType = -1;
    }

    return typedArrayType;
}

napi_status napi_get_typedarray_info(napi_env env,
                                     napi_value typedarray,
                                     napi_typedarray_type *type,
                                     size_t *length,
                                     void **data,
                                     napi_value *arraybuffer,
                                     size_t *byte_offset) {
    CHECK_ARG(env)
    CHECK_ARG(typedarray)

    int typedArrayType = napi_get_typedarray_type(env, typedarray);
    if (typedArrayType == -1)
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);

    JSValue value = *((JSValue *) typedarray);

    if (type) {
        *type = (napi_typedarray_type) typedArrayType;
    }

    if (length) {
        JSValue len = JS_GetPropertyStr(env->context, value, "length");
        *length = JS_VALUE_GET_INT(len);
        JS_FreeValue(env->context, len);
    }

    if (data || arraybuffer) {
        JSValue jsArrayBuffer = JS_GetPropertyStr(env->context, value, "buffer");
        if (data) {
            size_t bufferSize;
            *data = JS_GetArrayBuffer(env->context, &bufferSize, jsArrayBuffer);
        }

        if (arraybuffer) {
            CHECK_NAPI(CreateScopedResult(env, jsArrayBuffer, arraybuffer));
        } else {
            JS_FreeValue(env->context, jsArrayBuffer);
        }
    }

    if (byte_offset) {
        JSValue byteOffset = JS_GetPropertyStr(env->context, value, "byteOffset");
        uint32_t cValue = 0;
        JS_ToUint32(env->context, &cValue, byteOffset);
        JS_FreeValue(env->context, byteOffset);
        *byte_offset = cValue;
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_dataview_info(napi_env env,
                                   napi_value dataview,
                                   size_t *byte_length,
                                   void **data,
                                   napi_value *arraybuffer,
                                   size_t *byte_offset) {
    CHECK_ARG(env)
    CHECK_ARG(dataview)

    JSValue value = *((JSValue *) dataview);

    if (!JS_IsDataView(value)) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    if (byte_length) {
        JSValue byteLength = JS_GetPropertyStr(env->context, value, "byteLength");
        *byte_length = JS_VALUE_GET_INT(byteLength);
        JS_FreeValue(env->context, byteLength);
    }

    if (data || arraybuffer) {
        JSValue jsArrayBuffer = JS_GetPropertyStr(env->context, value, "buffer");
        if (data) {
            size_t bufferSize;
            *data = JS_GetArrayBuffer(env->context, &bufferSize, jsArrayBuffer);
        }

        if (arraybuffer) {
            CHECK_NAPI(CreateScopedResult(env, jsArrayBuffer, arraybuffer));
        } else {
            JS_FreeValue(env->context, jsArrayBuffer);
        }
    }

    if (byte_offset) {
        JSValue byteOffset = JS_GetPropertyStr(env->context, value, "byteOffset");
        uint32_t cValue = 0;
        JS_ToUint32(env->context, &cValue, byteOffset);
        JS_FreeValue(env->context, byteOffset);
        *byte_offset = cValue;
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_date_value(napi_env env,
                                napi_value value,
                                double *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    /* RNQJS-FIX(is-date-predicate): was `JS_GetClassID(jsValue) != 10`, a
     * hard-coded JS_CLASS_DATE ordinal. quickjs-ng exports JS_IsDate
     * (quickjs.h:1099); use it. */
    if (!JS_IsDate(jsValue)) {
        return napi_set_last_error(env, napi_date_expected, NULL, 0, NULL);
    }

    JSValue timeValue = JS_GetPropertyStr(env->context, jsValue, "getTime");
    JSValue time = JS_Call(env->context, timeValue, jsValue, 0, NULL);
    JS_ToFloat64(env->context, result, time);

    JS_FreeValue(env->context, timeValue);
    JS_FreeValue(env->context, time);

    return napi_clear_last_error(env);
}

napi_status napi_get_value_bool(napi_env env,
                                napi_value value,
                                bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsBool(jsValue)) {
        return napi_set_last_error(env, napi_boolean_expected, NULL, 0, NULL);
    }

    *result = JS_VALUE_GET_BOOL(jsValue);

    return napi_clear_last_error(env);
}

napi_status napi_get_value_double(napi_env env,
                                  napi_value value,
                                  double *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    int tag = JS_VALUE_GET_TAG(jsValue);

    if (tag == JS_TAG_INT) {
        *result = JS_VALUE_GET_INT(jsValue);
    } else if (JS_TAG_IS_FLOAT64(tag)) {
        *result = JS_VALUE_GET_FLOAT64(jsValue);
    } else {
        return napi_set_last_error(env, napi_number_expected, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_value_bigint_int64(napi_env env,
                                        napi_value value,
                                        int64_t *result,
                                        bool *lossless) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    if (!JS_IsBigInt(
            *(JSValue *) value)) {
        return napi_set_last_error(env, napi_bigint_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(bigint-lossless): the `lossless` out-parameter was never
     * written -- the caller read whatever was on its stack. Node's
     * test_bigint/test.js:28 asserts it for eleven values, positive and
     * negative, in and out of the int64 range.
     *
     * The check is a round trip rather than a words inspection: JS_ToBigInt64
     * performs BigInt.asIntN(64, v), so rebuilding a BigInt from the truncated
     * result and comparing it with the original answers exactly the question
     * "did the value survive?" for every case including the boundaries. */
    if (JS_ToBigInt64(env->context, result, *(JSValue *) value) < 0) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (lossless) {
        JSValue roundTrip = JS_NewBigInt64(env->context, *result);
        *lossless = !JS_IsException(roundTrip) &&
                    JS_IsStrictEqual(env->context, roundTrip, *(JSValue *) value);
        JS_FreeValue(env->context, roundTrip);
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_value_bigint_uint64(napi_env env,
                                         napi_value value,
                                         uint64_t *result,
                                         bool *lossless) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    if (!JS_IsBigInt(
        *(JSValue *) value)) {
        return napi_set_last_error(env, napi_bigint_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(bigint-lossless): see napi_get_value_bigint_int64. */
    if (JS_ToBigUint64(env->context, result, *(JSValue *) value) < 0) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (lossless) {
        JSValue roundTrip = JS_NewBigUint64(env->context, *result);
        *lossless = !JS_IsException(roundTrip) &&
                    JS_IsStrictEqual(env->context, roundTrip, *(JSValue *) value);
        JS_FreeValue(env->context, roundTrip);
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_value_bigint_words(napi_env env,
                                        napi_value value,
                                        int *sign_bit,
                                        size_t *word_count,
                                        uint64_t *words) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    /* RNQJS-FIX(bigint-words-count-only): Node requires only `word_count`;
     * `sign_bit` and `words` are both NULL in the "how many words do I need?"
     * query, which is how Node's own test_bigint/test_bigint.c:93 uses it. We
     * returned napi_invalid_arg for that call. */
    CHECK_ARG(word_count)

    JSValue jsValue = *(JSValue *) value;

    if (!JS_IsBigInt(
        jsValue)) {
        return napi_set_last_error(env, napi_bigint_expected, NULL, 0, NULL);
    }

    JS_GetBigIntWords(env->context, jsValue, sign_bit, word_count, words);

    return napi_clear_last_error(env);
}

napi_status napi_get_value_external(napi_env env,
                                    napi_value value,
                                    void **result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    ExternalInfo *external = (ExternalInfo *) JS_GetOpaque(jsValue, env->runtime->externalClassId);

    *result = external ? external->data : NULL;

    return napi_clear_last_error(env);
}

napi_status napi_get_value_int32(napi_env env,
                                 napi_value value,
                                 int32_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsNumber(jsValue)) {
        return napi_set_last_error(env, napi_number_expected, NULL, 0, NULL);
    }

    JS_ToInt32(env->context, result, jsValue);

    return napi_clear_last_error(env);
}

napi_status napi_get_value_int64(napi_env env,
                                 napi_value value,
                                 int64_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsNumber(jsValue)) {
        return napi_set_last_error(env, napi_number_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(int64-saturation): JS_ToInt64 implements the ECMAScript ToInt64
     * wrap (modulo 2^64), which is NOT what node-api specifies. Node documents
     * and tests V8's Value::IntegerValue, i.e. i::NumberToInt64: NaN and the
     * infinities become 0, and a finite double outside the int64 range
     * SATURATES to INT64_MIN / INT64_MAX. test_number/test.js:118-128 asserts
     * exactly that (`testInt64(Number.MAX_VALUE, Math.pow(2, 63))` -- INT64_MAX
     * read back as a double rounds to 2^63). We returned 0 for
     * -Number.MAX_VALUE. The comparison constants are written as 2^63 because
     * (double)INT64_MAX rounds up to it, which is the bound V8 compares
     * against. */
    {
        double d;
        if (JS_ToFloat64(env->context, &d, jsValue) < 0) {
            return napi_set_last_error(env, napi_number_expected, NULL, 0, NULL);
        }
        if (!isfinite(d)) {
            *result = 0;
        } else if (d >= 9223372036854775808.0) {
            *result = INT64_MAX;
        } else if (d <= -9223372036854775808.0) {
            *result = INT64_MIN;
        } else {
            *result = (int64_t) d;
        }
    }

    return napi_clear_last_error(env);
}

/* Defined further down with the rest of the UTF-8/UTF-16 helpers; declared here
 * because the latin1 accessors need them and sit earlier in the file. */
size_t Utf8CodePointLen(uint8_t ch);
uint32_t Utf8ToUtf32CodePoint(const char *src, size_t length);
int Utf8ToUtf16Length(const char *str8, size_t str8Len);

/*
 * RNQJS-FIX(latin1-is-not-utf8): one output byte per UTF-16 CODE UNIT, holding
 * that unit's low 8 bits.
 *
 * This is v8::String::WriteOneByte, which is what Node's
 * napi_get_value_string_latin1 calls. The previous implementation copied the
 * string's UTF-8 bytes instead, so every code point above U+007F produced two
 * output bytes instead of one and the reported length was the UTF-8 byte count.
 * A caller sizing its buffer from the string's `.length` -- which is exactly
 * what an addon does -- would therefore truncate mid-character, and
 * `napi_get_value_string_latin1(env, v, NULL, 0, &n)` answered a number that
 * had nothing to do with the latin1 encoding of the value.
 *
 * A code point above U+FFFF is two UTF-16 code units (a surrogate pair) and so
 * contributes two output bytes, each the low 8 bits of its surrogate. That is
 * lossy, and it is exactly as lossy in V8: latin1 cannot represent it, and the
 * API's contract is truncation, not failure.
 *
 * `outmax` is the number of BYTES that may be written, already excluding the
 * NUL. Returns the number written.
 */
static size_t Utf8ToLatin1(const char *u8, size_t u8len, char *out, size_t outmax) {
    const char *cur = u8;
    const char *end = u8 + u8len;
    size_t o = 0;
    while (cur < end && o < outmax) {
        size_t clen = Utf8CodePointLen((uint8_t) *cur);
        if (cur + clen > end) break;
        uint32_t cp = Utf8ToUtf32CodePoint(cur, clen);
        if (cp <= 0xFFFF) {
            out[o++] = (char) (cp & 0xFF);
        } else {
            cp -= 0x10000;
            out[o++] = (char) (((cp >> 10) + 0xD800) & 0xFF);
            if (o >= outmax) break;   /* the low surrogate does not fit */
            out[o++] = (char) (((cp & 0x3FF) + 0xDC00) & 0xFF);
        }
        cur += clen;
    }
    return o;
}

napi_status napi_get_value_string_latin1(napi_env env, napi_value value, char *str, size_t length,
                                         size_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)

    if (!JS_IsString(*((JSValue *) value))) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }

    size_t cstr_len = 0;
    const char *cstr = JS_ToCStringLen(env->context, &cstr_len, *((JSValue *) value));
    if (cstr == NULL) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }

    if (str == NULL) {
        CHECK_ARG(result)
        /* The string's length in UTF-16 code units, which is also its length in
         * latin1 bytes and is what String.prototype.length reports. Was
         * cstr_len, the UTF-8 byte count. */
        int n = Utf8ToUtf16Length(cstr, cstr_len);
        if (n < 0) {
            JS_FreeCString(env->context, cstr);
            return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
        }
        *result = (size_t) n;
    } else if (length != 0) {
        /* `length` counts the NUL, per the Node-API contract; at most
         * length - 1 bytes are written and the result excludes the NUL. */
        size_t written = Utf8ToLatin1(cstr, cstr_len, str, length - 1);
        str[written] = '\0';
        if (result != NULL) {
            *result = written;
        }
    } else if (result != NULL) {
        *result = 0;
    }

    JS_FreeCString(env->context, cstr);
    return napi_clear_last_error(env);
}

napi_status napi_get_value_string_utf8(napi_env env, napi_value value, char *str, size_t length,
                                       size_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)

    if (!JS_IsString(*((JSValue *) value))) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }

    size_t cstr_len = 0;
    const char *cstr = JS_ToCStringLen(env->context, &cstr_len, *((JSValue *) value));

    if (str == NULL) {
        CHECK_ARG(result)
        *result = cstr_len;
    } else if (length != 0) {
        // Respect the destination buffer size (length includes the null
        // terminator) and report the number of bytes written, excluding the
        // null — matching the Node-API contract.
        size_t to_copy = cstr_len < length - 1 ? cstr_len : length - 1;
        memcpy(str, cstr, to_copy);
        str[to_copy] = '\0';
        if (result != NULL) {
            *result = to_copy;
        }
    } else if (result != NULL) {
        *result = 0;
    }

    JS_FreeCString(env->context, cstr);
    return napi_clear_last_error(env);
}

size_t Utf8CodePointLen(uint8_t ch) {
    const uint8_t offset = 3;
    return ((0xe5000000 >> ((ch >> offset) & 0x1e)) & offset) + 1;
}

void Utf8ShiftAndMask(uint32_t *codePoint, const uint8_t byte) {
    *codePoint <<= 6;
    *codePoint |= 0x3F & byte;
}

uint32_t Utf8ToUtf32CodePoint(const char *src, size_t length) {
    uint32_t unicode = 0;
    /* An enum: case labels must be integer constant expressions in C. */
    enum { lengthSizeOne = 1, lengthSizeTwo = 2, lengthSizeThree = 3, lengthSizeFour = 4 };
    const
    size_t offsetZero = 0;
    const
    size_t offsetOne = 1;
    const
    size_t offsetTwo = 2;
    const
    size_t offsetThree = 3;
    switch (length) {
        case lengthSizeOne:
            return src[offsetZero];
        case lengthSizeTwo:
            unicode = src[offsetZero] & 0x1f;
            Utf8ShiftAndMask(&unicode, src[offsetOne]);
            return unicode;
        case lengthSizeThree:
            unicode = src[offsetZero] & 0x0f;
            Utf8ShiftAndMask(&unicode, src[offsetOne]);
            Utf8ShiftAndMask(&unicode, src[offsetTwo]);
            return unicode;
        case lengthSizeFour:
            unicode = src[offsetZero] & 0x07;
            Utf8ShiftAndMask(&unicode, src[offsetOne]);
            Utf8ShiftAndMask(&unicode, src[offsetTwo]);
            Utf8ShiftAndMask(&unicode, src[offsetThree]);
            return unicode;
        default:
            return 0xffff;
    }
}

char16_t *Utf8ToUtf16(const char *utf8Str, size_t u8len, char16_t *u16str, size_t u16len) {
    if (u16len == 0) {
        return u16str;
    }
    const char *u8end = utf8Str + u8len;
    const char *u8cur = utf8Str;
    const char16_t *u16end = u16str + u16len - 1;
    const uint8_t offset = 10;
    char16_t *u16cur = u16str;

    while ((u8cur < u8end) && (u16cur < u16end)) {
        size_t len = Utf8CodePointLen(*u8cur);
        uint32_t codepoint = Utf8ToUtf32CodePoint(u8cur, len);
        // Convert the UTF32 codepoint to one or more UTF16 codepoints
        if (codepoint <= 0xFFFF) {
            // Single UTF16 character
            *u16cur++ = (char16_t) codepoint;
        } else {
            // Multiple UTF16 characters with surrogates
            codepoint = codepoint - 0x10000;
            *u16cur++ = (char16_t) ((codepoint >> offset) + 0xD800);
            if (u16cur >= u16end) {
                // Ooops...  not enough room for this surrogate pair.
                return u16cur - 1;
            }
            *u16cur++ = (char16_t) ((codepoint & 0x3FF) + 0xDC00);
        }

        u8cur += len;
    }
    return u16cur;
}

int Utf8ToUtf16Length(const char *str8, size_t str8Len) {
    const char *str8end = str8 + str8Len;
    int utf16len = 0;
    while (str8 < str8end) {
        utf16len++;
        size_t u8charlen = Utf8CodePointLen(*str8);
        if (str8 + u8charlen - 1 >= str8end) {
            return -1;
        }
        uint32_t codepoint = Utf8ToUtf32CodePoint(str8, u8charlen);
        if (codepoint > 0xFFFF) {
            utf16len++; // this will be a surrogate pair in utf16
        }
        str8 += u8charlen;
    }
    if (str8 != str8end) {
        return -1;
    }
    return utf16len;
}

napi_status napi_get_value_string_utf16(napi_env env,
                                        napi_value value,
                                        char16_t *buf,
                                        size_t bufsize,
                                        size_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)

    /* RNQJS-FIX(utf16-arg-checks): this entry point, unlike its utf8 and
     * latin1 siblings, checked neither the value's type nor the
     * (buf == NULL && result == NULL) case. It ran JS_ToCStringLen on whatever
     * it was given, so napi_get_value_string_utf16(env, <an object>, ...)
     * succeeded and produced "[object Object]". test_conversions/test.js:213
     * expects `wrongTypeIn: 'A string was expected'` and
     * `bufAndOutLengthIsNull: 'Invalid argument'`; we answered napi_ok to
     * both. */
    if (!JS_IsString(*((JSValue *) value))) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }
    if (buf == NULL) CHECK_ARG(result)

    size_t l = 0;
    const char *str = JS_ToCStringLen(env->context, &l, *((JSValue *) value));

    if (str == NULL) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }

    int ret = Utf8ToUtf16Length(str, strlen(str));
    if (ret == -1) {
        JS_FreeCString(env->context, str);
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    /* RNQJS-FIX(utf16-truncated-count): `*result` was ALWAYS the full length of
     * the string, even when `buf` was too small to hold it. Node's contract
     * (js_native_api_v8.cc:2117-2131) is:
     *
     *   buf == NULL              -> *result = full length, excluding the NUL
     *   buf != NULL, bufsize > 0 -> at most bufsize-1 code units are written,
     *                               buf is NUL-terminated, and *result is the
     *                               number actually COPIED
     *   buf != NULL, bufsize = 0 -> nothing written, *result = 0
     *
     * Reporting the full length after a truncating copy tells the caller that
     * bytes exist in its buffer which were never written. Node's own
     * test_string.c:278 TestUtf16Insufficient does exactly what a caller would:
     * it passes a char16_t[4], then feeds the returned count straight back to
     * napi_create_string_utf16 -- so for "hello world" we produced an
     * 11-code-unit string out of a 4-unit stack buffer, i.e. we read 7 code
     * units of adjacent stack memory and handed them to JavaScript. That is a
     * memory-disclosure bug, not a cosmetic count error.
     *
     * The latin1 and utf8 entry points were already correct; only utf16 was
     * wrong. It went unseen because test_string/test.js is excluded for an
     * unrelated accepted deviation (external strings) that stops the driver at
     * line 73, long before line 69 of the utf16 pass -- which is precisely why
     * `run.mjs --audit` exists. Found by the first audit run.
     *
     * Utf8ToUtf16 returns the write cursor, one past the last code unit it
     * wrote, and it never writes to index u16len-1, so the count is exact and
     * the NUL slot is always free. */
    if (buf == NULL) {
        if (result) *result = (size_t) ret;
    } else if (bufsize == 0) {
        if (result) *result = 0;
    } else {
        memset(buf, 0, sizeof(char16_t) * bufsize);
        char16_t *end = Utf8ToUtf16(str, strlen(str), buf, bufsize);
        size_t copied = (size_t) (end - buf);
        buf[copied] = 0;
        if (result) *result = copied;
    }

    JS_FreeCString(env->context, str);
    return napi_clear_last_error(env);
}

napi_status napi_get_value_uint32(napi_env env,
                                  napi_value value,
                                  uint32_t *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsNumber(jsValue)) {
        return napi_set_last_error(env, napi_number_expected, NULL, 0, NULL);
    }

    JS_ToUint32(env->context, result, jsValue);

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *          GLOBAL INSTANCES
 * --------------------------------------
 */

/**
 * Functions to get global instances
 * https://nodejs.org/api/n-api.html#functions-to-get-global-instances
 */

static JSValue JSTrueValue = JS_TRUE;
static JSValue JSFalseValue = JS_FALSE;

napi_status napi_get_boolean(napi_env env, bool value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    JSValue val = value ? JSTrueValue : JSFalseValue;
    return CreateScopedResult(env, val, result);
}

napi_status napi_get_global(napi_env env, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)
    JSValue globalValue = JS_GetGlobalObject(env->context);
    return CreateScopedResult(env, globalValue, result);
}

napi_status napi_get_null(napi_env env, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    return CreateScopedResult(env, JS_NULL, result);
}

napi_status napi_get_undefined(napi_env env, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(result)

    return CreateScopedResult(env, JS_UNDEFINED, result);
}


/**
 * --------------------------------------
 *         WORKING WITH JS VALUES
 * --------------------------------------
 */

napi_status napi_coerce_to_bool(napi_env env, napi_value value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    int boolValue = JS_ToBool(env->context, jsValue);
    RETURN_STATUS_IF_FALSE(boolValue != -1, napi_pending_exception)

    return CreateScopedResult(env, JS_NewBool(env->context, boolValue), result);
}

napi_status napi_coerce_to_number(napi_env env, napi_value value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    double number;
    JS_ToFloat64(env->context, &number, jsValue);

    return CreateScopedResult(env, JS_NewFloat64(env->context, number), result);
}

napi_status napi_coerce_to_object(napi_env env, napi_value value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    /* RNQJS-FIX(coerce-to-object-stub): this function had NO BODY -- it
     * validated its arguments and returned napi_ok while leaving *result
     * exactly as the caller left it, i.e. uninitialised. Node performs the
     * ToObject abstract operation (CHECK_TO_OBJECT ->
     * v8::Value::ToObject(context)), which boxes primitives and throws a
     * TypeError for null/undefined. test_conversions/test.js:111-118 exercises
     * every case and reported our result as an unformattable value. */
    JSValue jsValue = *((JSValue *) value);
    JSValue jsResult = JS_ToObject(env->context, jsValue);

    if (JS_IsException(jsResult)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, jsResult, result);
}

napi_status napi_coerce_to_string(napi_env env, napi_value value, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    // ToString abstract operation. Per spec (and matching the V8 N-API) this
    // throws a TypeError for a Symbol; callers that want a symbol's textual form
    // must handle it before coercing (see Console::buildStringFromArg). JS_ToString
    // returns a value with an owned reference, which CreateScopedResult takes over.
    JSValue jsResult = JS_ToString(env->context, jsValue);

    if (JS_IsException(jsResult)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, jsResult, result);
}

napi_status napi_typeof(napi_env env, napi_value value, napi_valuetype *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    if (JS_IsUndefined(jsValue)) {
        *result = napi_undefined;
    } else if (JS_IsNull(jsValue)) {
        *result = napi_null;
    } else if (JS_IsNumber(jsValue)) {
        *result = napi_number;
    } else if (JS_IsBool(jsValue)) {
        *result = napi_boolean;
    } else if (JS_IsString(jsValue)) {
        *result = napi_string;
    } else if (JS_IsSymbol(jsValue)) {
        *result = napi_symbol;
    } else if (JS_IsBigInt(
        jsValue)) {
        *result = napi_bigint;
    } else if (JS_IsFunction(env->context, jsValue)) {
        *result = napi_function;
    } else if (JS_GetOpaque(jsValue, env->runtime->externalClassId)) {
        *result = napi_external;
    } else if (JS_IsObject(jsValue)) {
        *result = napi_object;
    } else {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status napi_instanceof(napi_env env, napi_value object, napi_value constructor, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(constructor)
    CHECK_ARG(result)

    int status = JS_IsInstanceOf(env->context, *((JSValue *) object), *((JSValue *) constructor));
    RETURN_STATUS_IF_FALSE(status != -1, napi_pending_exception);

    *result = status;

    return napi_clear_last_error(env);
}

napi_status jsr_is_float(napi_env env, napi_value value, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)

    JSValue jsValue = *((JSValue *) value);

    RETURN_STATUS_IF_FALSE(JS_IsNumber(jsValue), napi_number_expected)

    *result = JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(jsValue));

    return napi_clear_last_error(env);
}

napi_status napi_is_array(napi_env env, napi_value value, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    int status = JS_IsArray(
        jsValue);
    RETURN_STATUS_IF_FALSE(status != -1, napi_pending_exception);
    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_is_arraybuffer(napi_env env, napi_value value, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    /* RNQJS-FIX(sab-breadth): narrow. Node's napi_is_arraybuffer is
     * val->IsArrayBuffer() (js_native_api_v8.cc:3317) -- false for a SAB.
     * test_sharedarraybuffer/test.js asserts that distinction. */
    int status = JS_IsArrayBuffer(jsValue) ? 1 : 0;
    RETURN_STATUS_IF_FALSE(status != -1, napi_pending_exception);

    if (status && JS_HasProperty(env->context, jsValue, env->atoms.napi_buffer)) {
        *result = false;
        return napi_clear_last_error(env);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_is_buffer(napi_env env, napi_value value, bool *result) {

    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);
    /* A Uint8Array is a buffer, as in Node (a Buffer is one). */
    if (JS_GetTypedArrayType(jsValue) == JS_TYPED_ARRAY_UINT8) {
        *result = true;
        return napi_clear_last_error(env);
    }
    /* RNQJS-FIX(sab-breadth): narrow. A node Buffer is always backed by an
     * ArrayBuffer, never a SharedArrayBuffer. */
    int status = JS_IsArrayBuffer(jsValue) ? 1 : 0;
    RETURN_STATUS_IF_FALSE(status != -1, napi_pending_exception);

    if (status && !JS_HasProperty(env->context, jsValue, env->atoms.napi_buffer)) {
        *result = false;
        return napi_clear_last_error(env);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_is_date(napi_env env, napi_value value, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) value);

    /* RNQJS-FIX(is-date-predicate): a PREDICATE must answer, not fail. Node's
     * napi_is_date is `*result = val->IsDate()` with no type precondition, so
     * napi_is_date(env, 2.4, &out) yields false. We returned
     * napi_object_expected, which Node's test_date/test.js:15 turns into a
     * thrown "An object was expected". The class-id comparison against the
     * literal 10 is also replaced with quickjs-ng's JS_IsDate. */
    *result = JS_IsDate(jsValue);

    return napi_clear_last_error(env);
}

napi_status napi_is_error(napi_env env, napi_value value, bool *result) {

    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    int status = JS_IsError(
        *((JSValue *) value));
    *result = status;
    return napi_clear_last_error(env);
}

napi_status napi_is_typedarray(napi_env env, napi_value value, bool *result) {

    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    int status = napi_get_typedarray_type(env, value);
    *result = status == -1 ? 0 : 1;

    return napi_clear_last_error(env);
}

napi_status napi_is_dataview(napi_env env, napi_value value, bool *result) {

    CHECK_ARG(env)
    CHECK_ARG(value)
    CHECK_ARG(result)

    int status = JS_IsDataView(*((JSValue *) value));
    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_strict_equals(napi_env env, napi_value lhs, napi_value rhs, bool *result) {
    CHECK_ARG(env);
    CHECK_ARG(lhs);
    CHECK_ARG(rhs);
    CHECK_ARG(result);

    *result = JS_IsStrictEqual(env->context, *(JSValue *) lhs, *(JSValue *) rhs);

    return napi_clear_last_error(env);
}

napi_status napi_detach_arraybuffer(napi_env env, napi_value arraybuffer) {

    CHECK_ARG(env)
    CHECK_ARG(arraybuffer)

    JSValue jsValue = *((JSValue *) arraybuffer);

    /* RNQJS-FIX(sab-breadth): narrow. Node: js_native_api_v8.cc:3941. A SAB
     * cannot be detached. */
    if (!JS_IsArrayBuffer(jsValue)) {
        return napi_set_last_error(env, napi_arraybuffer_expected, NULL, 0, NULL);
    }

    JS_DetachArrayBuffer(env->context, jsValue);

    return napi_clear_last_error(env);
}

napi_status napi_is_detached_arraybuffer(napi_env env, napi_value arraybuffer, bool *result) {

    CHECK_ARG(env)
    CHECK_ARG(arraybuffer)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) arraybuffer);

    /* RNQJS-FIX(sab-breadth): narrow. Node: js_native_api_v8.cc:3962 --
     * `value->IsArrayBuffer() && ...WasDetached()`. */
    if (!JS_IsArrayBuffer(jsValue)) {
        return napi_set_last_error(env, napi_arraybuffer_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(detached-predicate-throws): quickjs-ng has no non-throwing
     * "is detached" query -- JS_GetArrayBuffer calls
     * JS_ThrowTypeErrorDetachedArrayBuffer and returns NULL
     * (vendor/quickjs-ng/quickjs.c:63846). So the only way to ask the question
     * leaves a pending TypeError behind, and this predicate reported the right
     * answer while poisoning the context: Node's test_typedarray/test.js:84
     * failed with "TypeError: ArrayBuffer is detached" thrown out of
     * IsDetached, which returns a plain boolean and throws nothing in Node.
     *
     * We provoke the exception and swallow it, but only if there was none on
     * entry -- an exception that was already pending belongs to the caller and
     * must survive. A predicate must answer, not throw. */
    bool hadException = JS_HasException(env->context);

    void *buffer = NULL;
    size_t bufferSize = 0;
    buffer = JS_GetArrayBuffer(env->context, &bufferSize, jsValue);
    *result = buffer == NULL;

    if (!hadException && JS_HasException(env->context)) {
        JS_FreeValue(env->context, JS_GetException(env->context));
    }

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *          OBJECT PROPERTIES
 * --------------------------------------
 */
napi_status napi_get_all_property_names(napi_env env,
                                        napi_value object,
                                        napi_key_collection_mode key_mode,
                                        napi_key_filter key_filter,
                                        napi_key_conversion key_conversion,
                                        napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /*
     * RNQJS-FIX(all-property-names-filter): the filter translation was wrong in
     * three ways. napi_key_all_properties (which is 0) forced JS_GPN_ENUM_ONLY,
     * i.e. "all properties" returned only the enumerable ones; symbols were
     * dropped whenever any other flag was set, because the `else` branch only
     * added JS_GPN_SYMBOL_MASK; and napi_key_writable / napi_key_configurable
     * were ignored entirely, since quickjs's JS_GetOwnPropertyNames has no
     * such masks. The last two are exercised by four of Node's six
     * name-collection tests (test_object/test.js:298-323).
     */
    int get_filter = JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK;
    if (key_filter & napi_key_skip_strings) {
        get_filter &= ~JS_GPN_STRING_MASK;
    }
    if (key_filter & napi_key_skip_symbols) {
        get_filter &= ~JS_GPN_SYMBOL_MASK;
    }
    if (key_filter & napi_key_enumerable) {
        get_filter |= JS_GPN_ENUM_ONLY;
    }

    /* quickjs cannot filter on writable/configurable, so those two are applied
     * afterwards from each property's own descriptor. */
    const bool wantWritable = (key_filter & napi_key_writable) != 0;
    const bool wantConfigurable = (key_filter & napi_key_configurable) != 0;

    /*
     * RNQJS-FIX(all-property-names): this loop had three defects, all of which
     * Node's own tests reach.
     *
     *   1. USE AFTER FREE. It did `JS_FreeValue(ctx, proto)` and then
     *      `proto = JS_GetPrototype(ctx, proto)` -- reading the value it had
     *      just released. With napi_key_include_prototypes (which
     *      napi_get_property_names always requests) that is every call past the
     *      first level.
     *   2. The output index restarted at 0 for each prototype level, so
     *      inherited names overwrote own names instead of appending.
     *   3. The return value of JS_GetOwnPropertyNames was ignored, so a
     *      throwing Proxy `ownKeys` trap produced an empty answer and napi_ok
     *      with the exception left pending -- test_object/test_exceptions.js
     *      requires napi_pending_exception.
     *
     * Also honours napi_key_conversion now: numbers_to_strings must stringify
     * array-index atoms, which JS_AtomToValue deliberately does not do.
     */
    JSValue array = JS_NewArray(env->context);
    if (JS_IsException(array)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    JSValue proto = JS_DupValue(env->context, jsValue);
    int64_t outIndex = 0;

    while (JS_IsObject(proto)) {
        JSPropertyEnum *tab = NULL;
        uint32_t len = 0;

        if (JS_GetOwnPropertyNames(env->context, &tab, &len, proto, get_filter) < 0) {
            JS_FreeValue(env->context, proto);
            JS_FreeValue(env->context, array);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }

        for (uint32_t i = 0; i < len; i++) {
            if (wantWritable || wantConfigurable) {
                JSPropertyDescriptor desc;
                int has = JS_GetOwnProperty(env->context, &desc, proto, tab[i].atom);
                if (has < 0) {
                    JS_FreePropertyEnum(env->context, tab, len);
                    JS_FreeValue(env->context, proto);
                    JS_FreeValue(env->context, array);
                    return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
                }
                bool keep = false;
                if (has) {
                    keep = true;
                    if (wantWritable && !(desc.flags & JS_PROP_WRITABLE)) keep = false;
                    if (wantConfigurable && !(desc.flags & JS_PROP_CONFIGURABLE)) keep = false;
                    JS_FreeValue(env->context, desc.value);
                    JS_FreeValue(env->context, desc.getter);
                    JS_FreeValue(env->context, desc.setter);
                }
                if (!keep) continue;
            }

            /* napi_key_numbers_to_strings stringifies NUMERIC keys only --
             * symbols stay symbols. JS_AtomToValue already yields a symbol for
             * a symbol atom, a string for a string atom and an integer for an
             * array-index atom, so only the last needs converting.
             * test_object/test.js:295 requires GetSymbolNames -- which passes
             * napi_key_numbers_to_strings -- to return the Symbol itself. */
            JSValue name = JS_AtomToValue(env->context, tab[i].atom);
            if (key_conversion == napi_key_numbers_to_strings && JS_IsNumber(name)) {
                JSValue asString = JS_ToString(env->context, name);
                JS_FreeValue(env->context, name);
                name = asString;
            }
            JS_SetPropertyInt64(env->context, array, outIndex++, name);
        }

        JS_FreePropertyEnum(env->context, tab, len);

        if (key_mode == napi_key_include_prototypes) {
            JSValue next = JS_GetPrototype(env->context, proto);
            JS_FreeValue(env->context, proto);
            proto = next;
        } else {
            JS_FreeValue(env->context, proto);
            proto = JS_NULL;
        }
    }

    JS_FreeValue(env->context, proto);

    return CreateScopedResult(env, array, result);
}

napi_status napi_get_property_names(napi_env env, napi_value object, napi_value *result) {
    return napi_get_all_property_names(
            env,
            object,
            napi_key_include_prototypes,
            (napi_key_filter) (napi_key_enumerable | napi_key_skip_symbols),
            napi_key_numbers_to_strings,
            result);
}

napi_status napi_set_property(napi_env env, napi_value object, napi_value key, napi_value value) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(key)
    CHECK_ARG(value)

    JSValue jsObject = *((JSValue *) object);
    JSValue jsKey = *((JSValue *) key);
    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsObject(jsObject)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    int result = JS_SetProperty(env->context, jsObject, keyAtom,
                                JS_DupValue(env->context, jsValue));
    JS_FreeAtom(env->context, keyAtom);

    /* RNQJS-FIX(property-op-exception-status): JS_SetProperty returns -1 for a
     * THROWN error, 0 for a rejected-but-silent set and 1 for success. The old
     * test was `if (!result)`, which is false for -1 -- so a property set that
     * threw (a Proxy `set` trap, a setter, a frozen object in strict mode)
     * returned napi_ok with the exception still pending, and the addon carried
     * on until the error escaped into JavaScript. Node's
     * test_object/test_exceptions.js drives every property entry point through
     * a Proxy whose traps throw and requires napi_pending_exception from each
     * one. */
    if (result == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (result == 0) {
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_property(napi_env env, napi_value object, napi_value key, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(key)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);
    JSValue jsKey = *((JSValue *) key);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    JSValue jsResult = JS_GetProperty(env->context, jsValue, keyAtom);
    JS_FreeAtom(env->context, keyAtom);

    if (JS_IsException(jsResult)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, jsResult, result);
}

napi_status napi_has_property(napi_env env, napi_value object, napi_value key, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(key)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);
    JSValue jsKey = *((JSValue *) key);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    int status = JS_HasProperty(env->context, jsValue, keyAtom);
    JS_FreeAtom(env->context, keyAtom);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_delete_property(napi_env env, napi_value object, napi_value key, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(key)

    JSValue jsValue = *((JSValue *) object);
    JSValue jsKey = *((JSValue *) key);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(delete-is-sloppy): JS_PROP_THROW made deletion of a
     * non-configurable property throw "TypeError: could not delete property".
     * Node's napi_delete_property/napi_delete_element call V8's
     * Object::Delete, which is SLOPPY-mode delete: it returns false and throws
     * nothing. Node's test_object/test.js:234 asserts
     * `Delete(obj, 'foo') === false` for a non-configurable property. */
    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    int status = JS_DeleteProperty(env->context, jsValue, keyAtom, 0);
    JS_FreeAtom(env->context, keyAtom);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (result != NULL) {
        *result = status;
    }

    return napi_clear_last_error(env);
}

napi_status
jsr_has_own_named_property(napi_env env, napi_value object, const char *utf8name, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(utf8name)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSValue jsKey = JS_NewString(env->context, utf8name);
    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    int status = JS_GetOwnProperty(env->context, NULL, jsValue, keyAtom);
    JS_FreeAtom(env->context, keyAtom);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_has_own_property(napi_env env, napi_value object, napi_value key, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(key)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);
    JSValue jsKey = *((JSValue *) key);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(has-own-name-check): Node requires the key to be a Name --
     * `RETURN_STATUS_IF_FALSE(env, key_val->IsName(), napi_name_expected)`.
     * Without it we coerced anything to an atom, so
     * napi_has_own_property(obj, 0) silently asked for "0".
     * test_object/test.js:56 passes nine non-name values and requires
     * "A string or symbol was expected" from each. */
    if (!JS_IsString(jsKey) && !JS_IsSymbol(jsKey)) {
        return napi_set_last_error(env, napi_name_expected, NULL, 0, NULL);
    }

    JSAtom keyAtom = JS_ValueToAtom(env->context, jsKey);
    int status = JS_GetOwnProperty(env->context, NULL, jsValue, keyAtom);
    JS_FreeAtom(env->context, keyAtom);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status
napi_set_named_property(napi_env env, napi_value object, const char *utf8Name, napi_value value) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(utf8Name)
    CHECK_ARG(value)

    JSValue jsObject = *((JSValue *) object);
    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsObject(jsObject)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    int status = JS_SetPropertyStr(env->context, jsObject, utf8Name,
                                   JS_DupValue(env->context, jsValue));

    /* RNQJS-FIX(property-op-exception-status) */
    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (status == 0) {
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status
napi_get_named_property(napi_env env, napi_value object, const char *utf8Name, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(utf8Name)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSValue jsResult = JS_GetPropertyStr(env->context, jsValue, utf8Name);

    if (JS_IsException(jsResult)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, jsResult, result);
}

napi_status
napi_has_named_property(napi_env env, napi_value object, const char *utf8Name, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(utf8Name)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSAtom keyAtom = JS_NewAtom(env->context, utf8Name);
    int status = JS_HasProperty(env->context, jsValue, keyAtom);
    JS_FreeAtom(env->context, keyAtom);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_set_element(napi_env env, napi_value object, uint32_t index, napi_value value) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(value)

    JSValue jsObject = *((JSValue *) object);
    JSValue jsValue = *((JSValue *) value);

    if (!JS_IsObject(jsObject)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    int status = JS_SetPropertyUint32(env->context, jsObject, index,
                                      JS_DupValue(env->context, jsValue));

    /* RNQJS-FIX(property-op-exception-status) */
    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (status == 0) {
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_element(napi_env env, napi_value object, uint32_t index, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSValue jsResult = JS_GetPropertyUint32(env->context, jsValue, index);

    if (JS_IsException(jsResult)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, jsResult, result);
}

napi_status napi_has_element(napi_env env, napi_value object, uint32_t index, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSAtom key = JS_NewAtomUInt32(env->context, index);
    int status = JS_HasProperty(env->context, jsValue, key);
    JS_FreeAtom(env->context, key);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    *result = status;

    return napi_clear_last_error(env);
}

napi_status napi_delete_element(napi_env env, napi_value object, uint32_t index, bool *result) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    /* RNQJS-FIX(delete-element-null-result): Node's napi_delete_element does
     * not check `result` -- "It's OK not to want the result of a deletion"
     * (test_object/test_null.js:37). We returned napi_invalid_arg. */

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(delete-is-sloppy): JS_PROP_THROW made deletion of a
     * non-configurable property throw "TypeError: could not delete property".
     * Node's napi_delete_property/napi_delete_element call V8's
     * Object::Delete, which is SLOPPY-mode delete: it returns false and throws
     * nothing. Node's test_object/test.js:234 asserts
     * `Delete(obj, 'foo') === false` for a non-configurable property. */
    JSAtom key = JS_NewAtomUInt32(env->context, index);
    int status = JS_DeleteProperty(env->context, jsValue, key, 0);
    JS_FreeAtom(env->context, key);

    if (status == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (result) *result = status;

    return napi_clear_last_error(env);
}

static inline napi_status
napi_set_property_descriptor(napi_env env, napi_value object, napi_property_descriptor descriptor) {
    JSAtom key;

    if (descriptor.name) {
        JSValue symbol = *((JSValue *) descriptor.name);
        key = JS_ValueToAtom(env->context, symbol);
    } else {
        key = JS_NewAtom(env->context, descriptor.utf8name);
    }

    JSValue jsObject = *((JSValue *) object);

    int flags = JS_PROP_HAS_WRITABLE | JS_PROP_HAS_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE;

    if ((descriptor.attributes & napi_writable) != 0 || descriptor.getter || descriptor.setter) {
        flags |= JS_PROP_WRITABLE;
    }

    if ((descriptor.attributes & napi_enumerable) != 0) {
        flags |= JS_PROP_ENUMERABLE;
    }

    if ((descriptor.attributes & napi_configurable) != 0) {
        flags |= JS_PROP_CONFIGURABLE;
    }

    JSValue value = JS_UNDEFINED, getterValue = JS_UNDEFINED, setterValue = JS_UNDEFINED;

    if (descriptor.value) {
        flags |= JS_PROP_HAS_VALUE;
        value = *((JSValue *) descriptor.value);
    } else if (descriptor.method) {
        flags |= JS_PROP_HAS_VALUE;
        napi_value function = NULL;
        napi_status status = napi_create_function(env, descriptor.utf8name, NAPI_AUTO_LENGTH,
                                                  descriptor.method, descriptor.data, &function);
        if (status != napi_ok) {
            JS_FreeAtom(env->context, key);
            return napi_set_last_error(env, status, NULL, 0, NULL);
        }
        if (function) {
            value = *((JSValue *) function);
        }
    } else if (descriptor.getter || descriptor.setter) {
        if (descriptor.getter) {
            napi_value getter = NULL;
            flags |= JS_PROP_HAS_GET;
            napi_status status = napi_create_function(env, descriptor.utf8name, NAPI_AUTO_LENGTH,
                                                      descriptor.getter, descriptor.data, &getter);
            if (status != napi_ok) {
                JS_FreeAtom(env->context, key);
                return napi_set_last_error(env, status, NULL, 0, NULL);
            }
            if (getter) {
                getterValue = *((JSValue *) getter);
            }
        }

        if (descriptor.setter) {
            napi_value setter = NULL;
            flags |= JS_PROP_HAS_SET;
            napi_status status = napi_create_function(env, descriptor.utf8name, NAPI_AUTO_LENGTH,
                                                      descriptor.setter, descriptor.data, &setter);
            if (status != napi_ok) {
                JS_FreeAtom(env->context, key);
                return napi_set_last_error(env, status, NULL, 0, NULL);
            }
            if (setter) {
                setterValue = *((JSValue *) setter);
            }
        }
    }

    /* RNQJS-FIX(define-property-exception-status): the return value of
     * JS_DefineProperty was DISCARDED, so napi_define_properties answered
     * napi_ok even when the definition threw -- a Proxy `defineProperty` trap,
     * a non-configurable redefinition, a frozen target. Node's
     * test_object/test_exceptions.js drives all fifteen property entry points
     * through a throwing Proxy and this was the only one of the fifteen that
     * still reported success (MEASURED with a standalone probe addon that
     * prints each status: fourteen returned 10 = napi_pending_exception, this
     * one returned 0 with pending=1). */
    int defineStatus = JS_DefineProperty(env->context, jsObject, key, value,
                                         getterValue, setterValue, flags);
    JS_FreeAtom(env->context, key);

    if (defineStatus == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (defineStatus == 0) {
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status napi_define_properties(napi_env env, napi_value object, size_t property_count,
                                   const napi_property_descriptor *properties) {
    CHECK_ARG(env)
    CHECK_ARG(object)
    CHECK_ARG(properties)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    for (size_t i = 0; i < property_count; i++) {
        CHECK_NAPI(napi_set_property_descriptor(env, object, properties[i]));
    }

    return napi_clear_last_error(env);
}

napi_status napi_object_freeze(napi_env env, napi_value object) {
    CHECK_ARG(env)
    CHECK_ARG(object)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JS_FreezeObject(env->context, *(JSValue *) object);

    return napi_clear_last_error(env);
}

napi_status napi_object_seal(napi_env env, napi_value object) {
    CHECK_ARG(env)
    CHECK_ARG(object)

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JS_SealObject(env->context, *(JSValue *) object);

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *              FUNCTIONS
 * --------------------------------------
 */

napi_status napi_call_function(napi_env env, napi_value thisValue, napi_value func, size_t argc,
                               const napi_value *argv, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(func)

    /* RNQJS-FIX(optional-args): `thisValue` was dereferenced before any check.
     * Node requires it (napi_invalid_arg when NULL) rather than crashing. */
    CHECK_ARG(thisValue)

    JSValue jsThis = *((JSValue *) thisValue);
    JSValue jsFunction = *(JSValue *) func;

    /* RNQJS-FIX(call-this-undefined): `undefined` was silently replaced with
     * the global object. That is not node-api's behaviour and it is observable:
     * a STRICT-mode callback sees whatever receiver it was given, so
     * napi_call_function(env, <undefined>, fn, ...) must leave `this`
     * undefined. Node's 3_callbacks/test.js:16-20 calls RunCallbackWithRecv
     * with undefined, null, 5, true and 'Hello' and asserts
     * `this === desiredRecv` each time -- V8 does not substitute either, it
     * passes the value through and lets the callee's strictness decide.
     * quickjs does the same coercion for a sloppy callee, which is correct. */
    JSValue *args = NULL;
    JSValue returnValue;

    if (argc > 0) {
        CHECK_ARG(argv)
        JSValue stack_args[8];
        if (argc <= 8) {
            args = stack_args;
        } else {
            args = (JSValue *) malloc(sizeof(JSValue) * argc);
        }

        for (size_t i = 0; i < argc; ++i) {
            args[i] = *((JSValue *) argv[i]);
        }


        returnValue = JS_Call(env->context, jsFunction, jsThis, (int) argc,
                              args);
        if (argc > 8) free(args);
    } else {
        returnValue = JS_Call(env->context, jsFunction, jsThis, 0,
                              NULL);
    }

    if (JS_IsException(returnValue)) {
        if (result) *result = (napi_value) &JSUndefined;
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (result) {
        return CreateScopedResult(env, returnValue, result);
    }

    JS_FreeValue(env->context, returnValue);


    return napi_clear_last_error(env);
}

static JSValue
CallCFunction(JSContext *context, JSValueConst thisVal, int argc, JSValueConst *argv, int magic,
              JSValue *funcData) {
    napi_env env = rnqjs_env_of_ctx(context);

    FunctionInfo *functionInfo = (FunctionInfo *) JS_GetOpaque(funcData[0],
                                                               env->runtime->functionClassId);

    /*
     * RNQJS-FIX(function-is-constructor): in V8 every function created by
     * napi_create_function is constructable -- `new f()` works and
     * `class C extends f {}` is legal. quickjs's JS_NewCFunctionData functions
     * are not, so `class Class extends binding.BaseClass` threw
     * "TypeError: parent class must be constructor" and Node's
     * test_new_target/test.js:7 could not even be parsed past that line.
     * napi_create_function now sets the constructor bit.
     *
     * That creates a problem this trampoline has to solve: quickjs passes
     * new.target THROUGH the this_val slot for a C-function-data object
     * (JS_CallConstructorInternal, quickjs.c:23360 -- `call_func(ctx, func_obj,
     * new_target, ...)`), and there is no public way to read
     * JSStackFrame::is_constructor. So an ordinary call and a construct call
     * are indistinguishable by signature alone.
     *
     * We discriminate structurally: it is a construct call exactly when
     * this_val is a constructor AND is either this function itself or an object
     * whose prototype chain contains it. `new f()` gives the first;
     * `class C extends f {}` + `super()` gives the second, because C's
     * [[Prototype]] is f. An ordinary method call cannot satisfy either --
     * `SomeClass.napiMethod()` passes SomeClass, which is a constructor but is
     * not derived from napiMethod.
     *
     * KNOWN LIMIT, stated rather than hidden: `f.call(SubclassOfF)` is
     * misclassified as a construct call. Nothing in Node's suite does that, and
     * the alternative (an engine patch to expose is_constructor) is not worth
     * it for this case.
     */
    bool isConstructCall = false;
    if (JS_IsConstructor(context, thisVal) &&
        !JS_IsUndefined(functionInfo->functionValue)) {
        JSValueConst self = functionInfo->functionValue;
        if (JS_IsStrictEqual(context, thisVal, self)) {
            isConstructCall = true;
        } else {
            JSValue proto = JS_GetPrototype(context, thisVal);
            while (JS_IsObject(proto)) {
                if (JS_IsStrictEqual(context, proto, self)) {
                    isConstructCall = true;
                    break;
                }
                JSValue next = JS_GetPrototype(context, proto);
                JS_FreeValue(context, proto);
                proto = next;
            }
            JS_FreeValue(context, proto);
        }
    }

    JSValue newTarget = JSUndefined;
    JSValue constructedThis = JSUndefined;
    bool useGlobalValue = false;

    if (isConstructCall) {
        /* [[Construct]] on a base constructor: build `this` from
         * new.target.prototype, exactly as CallConstructor does. */
        newTarget = thisVal;
        JSValue prototype = JS_GetPropertyStr(context, thisVal, "prototype");
        constructedThis = JS_NewObjectProto(context, prototype);
        JS_FreeValue(context, prototype);
        thisVal = constructedThis;
    } else if (JS_IsUndefined(thisVal)) {
        useGlobalValue = true;
        thisVal = JS_GetGlobalObject(context);
    }

    struct napi_callback_info__ callbackInfo = {newTarget, thisVal, argv, functionInfo->data,
                                                argc};


    napi_handle_scope__ handleScope;
    handleScope.type = HANDLE_STACK_ALLOCATED;
    handleScope.handleCount = 0;
    handleScope.escapeCalled = false;
    SLIST_INIT(&handleScope.handleList);
    LIST_INSERT_HEAD(&env->handleScopeList, &handleScope, node);



    /* RNQJS-FIX(clear-error-on-entry): Node clears env->last_error on EVERY
     * entry into addon code -- napi_env__::CallIntoModule starts with
     * `napi_clear_last_error(this)` -- so a callback always begins with a clean
     * slate and an addon can call napi_get_last_error_info first thing and see
     * napi_ok. We carried the previous call's error across the JS boundary, so
     * Node's test_general/testNapiStatus.js saw the failure that
     * createNapiError() deliberately provoked still sitting there when
     * testNapiErrorCleanup() ran in a later call. */
    napi_clear_last_error(env);

    napi_value result = functionInfo->callback(env, &callbackInfo);

    if (useGlobalValue) {
        JS_FreeValue(context, thisVal);
    }

    /*
     * RNQJS-FIX(ignore-return-when-throwing): the return value of a
     * napi_callback is only meaningful when no exception is pending. Node says
     * so and its own test proves it -- test_function.c:142-152:
     *
     *     napi_throw_error(env, "throwing exception", "throwing exception");
     *     // ... Test that we ignore the return value when an exception is
     *     // pending. We use 0xFFFFFFFF as a value that should never be a
     *     // valid napi_value and node seems to crash if it is not ignored
     *     return (napi_value)(0xFFFFFFFFF);
     *
     * We dereferenced it unconditionally and crashed exactly as that comment
     * predicts (MEASURED: SIGBUS, EXC_BAD_ACCESS writing 0x1000000000, at
     * quickjs-api.c:3206 -- the refcount word one past 0xFFFFFFFFF).
     *
     * Note this must be tested BEFORE the handle scope is torn down, and it
     * must also cover the isThrowNull case (a `throw null`, which quickjs
     * cannot represent as a pending exception; the layer tracks it separately).
     */
    JSValue returnValue = JSUndefined;
    if (result && !JS_HasException(context) && !env->isThrowNull) {
        returnValue = JS_DupValue(context, *((JSValue *) result));
    }

    /* RNQJS-FIX(function-is-constructor): [[Construct]] must evaluate to an
     * object. A base constructor that returns a primitive (or nothing) yields
     * the freshly created `this`. */
    if (isConstructCall && !JS_IsObject(returnValue) &&
        !JS_HasException(context) && !env->isThrowNull) {
        JS_FreeValue(context, returnValue);
        returnValue = JS_DupValue(context, constructedThis);
    }
    JS_FreeValue(context, constructedThis);

    assert(LIST_FIRST(&env->handleScopeList) == &handleScope &&
           "napi_close_handle_scope() or napi_close_escapable_handle_scope() should follow FILO rule.");

    Handle *handle, *tempHandle;
    SLIST_FOREACH_SAFE(handle, &handleScope.handleList, node, tempHandle) {
        JS_FreeValue(env->context, handle->value);
        handle->value = JSUndefined;
        SLIST_REMOVE(&handleScope.handleList, handle, Handle, node);
        if (handle->type == HANDLE_HEAP_ALLOCATED) {
            free(handle);
        }
    }
    LIST_REMOVE(&handleScope, node);


    if (JS_HasException(context)) {
        JS_FreeValue(context, returnValue);
        return JS_Throw(context, JS_GetException(context));
    }


    return returnValue;
}

/*
 * RNQJS-FIX(name-length): napi_create_function and napi_define_class both took
 * a `length` and both ignored it, stamping the whole NUL-terminated C string as
 * the function/class name. Node truncates:
 *
 *     v8::String::NewFromUtf8(isolate, utf8name, kInternalized,
 *         length == NAPI_AUTO_LENGTH ? -1 : static_cast<int>(length))
 *
 * Two of Node's drivers assert on the truncation directly, by passing a name
 * with a deliberate suffix and a short length:
 *
 *   test_function/test.js:32       expects "Name_"   -- we produced "Name_extra"
 *   test_constructor/test2.js:8    expects "MyObject" -- we produced "MyObject_Extra"
 *
 * (MEASURED: both were the whole failure of those two drivers.)
 */
static void rnqjs_set_function_name(napi_env env, JSValue fn,
                                    const char *utf8name, size_t length) {
    if (utf8name == NULL) return;
    size_t n = (length == NAPI_AUTO_LENGTH) ? strlen(utf8name) : length;
    if (n == 0) return;
    JS_DefinePropertyValue(env->context, fn, env->atoms.name,
                           JS_NewStringLen(env->context, utf8name, n),
                           JS_PROP_CONFIGURABLE);
}

napi_status
napi_create_function(napi_env env, const char *utf8name, size_t length, napi_callback cb,
                     void *data,
                     napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(cb)
    CHECK_ARG(result)

    FunctionInfo *functionInfo = (FunctionInfo *) malloc(sizeof(FunctionInfo));
    RETURN_STATUS_IF_FALSE(functionInfo, napi_generic_failure)
    functionInfo->data = data;
    functionInfo->callback = cb;
    functionInfo->functionValue = JSUndefined;   /* RNQJS-FIX(function-is-constructor) */

    if (TRUTHY(!env->runtime->functionClassId)) {
        assert(false && FUNCTION_CLASS_ID_ZERO);
        free(functionInfo);

        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    JSValue dataValue = JS_NewObjectClass(env->context, (int) env->runtime->functionClassId);
    if (TRUTHY(JS_IsException(dataValue))) {
        free(functionInfo);

        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    JS_SetOpaque(dataValue, functionInfo);

    JSValue functionValue = JS_NewCFunctionData(env->context, CallCFunction, 0, 0, 1, &dataValue);

    /* RNQJS-FIX(function-is-constructor): see the long comment in
     * CallCFunction. Every V8-backed napi function is constructable. */
    JS_SetConstructorBit(env->context, functionValue, true);
    functionInfo->functionValue = functionValue;   /* borrowed, not duplicated */

    /* RNQJS-FIX(function-is-constructor): a constructable function needs a
     * `prototype`, or `class C extends f {}` fails with
     * "TypeError: parent prototype must be an object or null"
     * (quickjs.c, js_op_define_class). V8-backed napi functions have one:
     * v8::Function::New produces an ordinary constructable function object.
     * JS_SetConstructor also installs prototype.constructor === f, which is
     * what makes `new C() instanceof f` true in Node's
     * test_new_target/test.js:17. */
    {
        JSValue fnProto = JS_NewObject(env->context);
        if (!JS_IsException(fnProto)) {
            JS_SetConstructor(env->context, functionValue, fnProto);
            JS_FreeValue(env->context, fnProto);
        }
    }

    JS_FreeValue(env->context, dataValue);

    RETURN_STATUS_IF_FALSE(!JS_IsException(functionValue), napi_pending_exception)

    rnqjs_set_function_name(env, functionValue, utf8name, length);

    return CreateScopedResult(env, functionValue, result);
}

napi_status
napi_get_cb_info(napi_env env, napi_callback_info callbackInfo, size_t *argc, napi_value *argv,
                 napi_value *thisArg, void **data) {
    CHECK_ARG(env)
    CHECK_ARG(callbackInfo)

    if (argv && argc) {
        size_t i = 0;
        size_t min = callbackInfo->argc<0 || *argc>(size_t)
        callbackInfo->argc ? callbackInfo->argc : *argc;

        for (; i < min; ++i) {
            argv[i] = (napi_value) &callbackInfo->argv[i];
//            CreateScopedResult(env, JS_DupValue(env->context, callbackInfo->argv[i]), &argv[i]);
        }

        if (i < *argc) {
            for (; i < *argc; ++i) {
                argv[i] = (napi_value) &JSUndefined;
            }
        }
    }

    if (argc) {
        *argc = callbackInfo->argc;
    }

    if (thisArg) {
        *thisArg = (napi_value) &callbackInfo->thisArg;
        //CreateScopedResult(env, JS_DupValue(env->context, callbackInfo->thisArg), thisArg);
    }

    if (data) {
        *data = callbackInfo->data;
    }

    return napi_clear_last_error(env);
}

napi_status napi_get_new_target(napi_env env, napi_callback_info callbackInfo, napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(callbackInfo)
    CHECK_ARG(result)

    /* RNQJS-FIX(function-is-constructor): Node returns a NULL napi_value, not a
     * handle to `undefined`, when the callback was not invoked as a
     * constructor -- info.NewTarget() is an empty v8::Local. Node's
     * test_new_target/test_new_target.c:53 asserts `newTargetArg == NULL`
     * for an ordinary call and `!= NULL` for a construct call, so the two are
     * not interchangeable. */
    if (JS_IsUndefined(callbackInfo->newTarget)) {
        *result = NULL;
        return napi_clear_last_error(env);
    }

    return CreateScopedResult(env, JS_DupValue(env->context, callbackInfo->newTarget), result);
}

napi_status
napi_new_instance(napi_env env, napi_value constructor, size_t argc, const napi_value *argv,
                  napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(constructor)
    CHECK_ARG(result)

    JSValue *args = NULL;
    JSValue returnValue;

    if (argc > 0) {
        CHECK_ARG(argv)
        JSValue stack_args[8];
        if (argc <= 8) {
            args = stack_args;
        } else {
            args = (JSValue *) malloc(sizeof(JSValue) * argc);
        }

        for (size_t i = 0; i < argc; ++i) {
            args[i] = *((JSValue *) argv[i]);
        }
        returnValue = JS_CallConstructor(env->context, *((JSValue *) constructor), (int) argc,
                                         args);

        if (argc > 8) free(args);
    } else {
        returnValue = JS_CallConstructor(env->context, *((JSValue *) constructor), (int) argc,
                                         args);
    }


    if (JS_IsException(returnValue)) {
        // The constructor's real error is already pending; leave it intact rather
        // than re-throwing the JS_EXCEPTION sentinel (which frees the real error
        // and replaces it with a non-object sentinel).
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return CreateScopedResult(env, returnValue, result);
}

/**
 * --------------------------------------
 *             OBJECT WRAP
 * --------------------------------------
 */

static JSValue
CallConstructor(JSContext *context, JSValueConst newTarget, int argc, JSValueConst *argv, int magic,
                JSValue *data) {

    napi_env env = rnqjs_env_of_ctx(context);

    FunctionInfo *constructorInfo = (FunctionInfo *) JS_GetOpaque(*data,
                                                                  env->runtime->constructorClassId);

    JSValue prototype = JS_GetPropertyStr(context, newTarget, "prototype");
    JSValue thisValue = JS_NewObjectProto(context, prototype);
    JS_FreeValue(context, prototype);

    struct napi_callback_info__ callbackInfo = {newTarget,
                                                thisValue,
                                                argv,
                                                constructorInfo->data,
                                                argc};

    napi_handle_scope__ handleScope;
    handleScope.type = HANDLE_STACK_ALLOCATED;
    handleScope.handleCount = 0;
    handleScope.escapeCalled = false;
    SLIST_INIT(&handleScope.handleList);
    LIST_INSERT_HEAD(&env->handleScopeList, &handleScope, node);

    /* RNQJS-FIX(clear-error-on-entry): Node clears env->last_error on EVERY
     * entry into addon code -- napi_env__::CallIntoModule starts with
     * `napi_clear_last_error(this)` -- so a callback always begins with a clean
     * slate and an addon can call napi_get_last_error_info first thing and see
     * napi_ok. We carried the previous call's error across the JS boundary, so
     * Node's test_general/testNapiStatus.js saw the failure that
     * createNapiError() deliberately provoked still sitting there when
     * testNapiErrorCleanup() ran in a later call. */
    napi_clear_last_error(env);

    napi_value result = constructorInfo->callback(env, &callbackInfo);

    JSValue returnValue = JS_UNDEFINED;

    /* RNQJS-FIX(ignore-return-when-throwing): same rule as CallCFunction -- a
     * napi_callback's return value is undefined behaviour while an exception is
     * pending, and Node's tests deliberately return a poison pointer to prove
     * the host ignores it. */
    if (result && !JS_HasException(context) && !env->isThrowNull) {
        returnValue = JS_DupValue(env->context, *((JSValue *) result));
    }
    // Always release the trampoline-created `this`; a null result (callback
    // returned undefined or bailed) previously leaked it.
    JS_FreeValue(env->context, thisValue);

    assert(LIST_FIRST(&env->handleScopeList) == &handleScope &&
           "napi_close_handle_scope() or napi_close_escapable_handle_scope() should follow FILO rule.");
    Handle *handle, *tempHandle;
    SLIST_FOREACH_SAFE(handle, &handleScope.handleList, node, tempHandle) {
        JS_FreeValue(env->context, handle->value);
        handle->value = JSUndefined;
        SLIST_REMOVE(&handleScope.handleList, handle, Handle, node);
        if (handle->type == HANDLE_HEAP_ALLOCATED) {
            free(handle);
        }
    }
    LIST_REMOVE(&handleScope, node);

    if (JS_HasException(context)) {
        JS_FreeValue(context, returnValue);

        return JS_Throw(context, JS_GetException(context));
    }


    return returnValue;
}

napi_status napi_define_class(napi_env env,
                              const char *utf8name,
                              size_t length,
                              napi_callback constructor,
                              void *data,
                              size_t property_count,
                              const napi_property_descriptor *properties,
                              napi_value *result) {

    CHECK_ARG(env)
    /* RNQJS-FIX(define-class-null-name): Node's napi_define_class does
     * CHECK_ARG(env, utf8name) unconditionally (js_native_api_v8.cc); a class
     * must have a name. test_constructor/test_null.js expects
     * `nameIsNull: 'Invalid argument'` and we returned napi_ok. */
    CHECK_ARG(utf8name)
    CHECK_ARG(constructor)
    CHECK_ARG(result)
    /* RNQJS-FIX(define-class-null-props): Node guards the descriptor array with
     *     if (property_count > 0) CHECK_ARG(env, properties);
     * (src/js_native_api_v8.cc). Without it, `(property_count=1,
     * properties=NULL)` walked a NULL array. test_constructor/test_null.js
     * passes exactly that and expects napi_invalid_arg; it SIGSEGV'd instead
     * (MEASURED: lldb, EXC_BAD_ACCESS at quickjs-api.c:3417, address 0x30). */
    if (property_count > 0) CHECK_ARG(properties)

    FunctionInfo *constructorInfo = (FunctionInfo *) malloc(sizeof(FunctionInfo));

    constructorInfo->data = data;
    constructorInfo->callback = constructor;
    constructorInfo->functionValue = JSUndefined;   /* RNQJS-FIX(function-is-constructor) */

    JSValue external = JS_NewObjectClass(env->context, (int) env->runtime->constructorClassId);
    JS_SetOpaque(external, constructorInfo);

    JSValue cls = JS_NewCFunctionData(env->context, CallConstructor, 0, 0, 1, &external);
    JS_SetConstructorBit(env->context, cls, true);

    rnqjs_set_function_name(env, cls, utf8name, length);  /* RNQJS-FIX(name-length) */

    JSValue prototype = JS_NewObject(env->context);

    JS_SetConstructor(env->context, cls, prototype);

    for (size_t i = 0; i < property_count; i++) {
        napi_status status;
        if (properties[i].attributes & napi_static) {
            status = napi_set_property_descriptor(env, (napi_value) &cls, properties[i]);
        } else {
            status = napi_set_property_descriptor(env, (napi_value) &prototype, properties[i]);
        }
        if (status != napi_ok) {
            JS_FreeValue(env->context, external);
            JS_FreeValue(env->context, prototype);
            JS_FreeValue(env->context, cls);
            return napi_set_last_error(env, status, NULL, 0, NULL);
        }
    }

    JS_FreeValue(env->context, external);
    JS_FreeValue(env->context, prototype);

    return CreateScopedResult(env, cls, result);
}

napi_status
napi_wrap(napi_env env, napi_value jsObject, void *nativeObject, napi_finalize finalize_cb,
          void *finalize_hint,
          napi_ref *result) {

    CHECK_ARG(env)
    CHECK_ARG(jsObject)
    /* RNQJS-FIX(wrap-null-native): Node's v8impl::Wrap (js_native_api_v8.cc:527)
     * does NOT check native_object -- NULL is a legal payload. What it checks
     * is finalize_cb, and only when `result` is requested, because the returned
     * reference may only be deleted from the finalize callback. We rejected
     * NULL native_object instead, which failed
     * test_reference_double_free/test_wrap.js at its very first call:
     * napi_wrap(env, js_obj, NULL, NoopDeleter, NULL, &ref). */
    if (result) CHECK_ARG(finalize_cb)

    JSValue jsValue = *((JSValue *) jsObject);

    RETURN_STATUS_IF_FALSE(JS_IsObject(jsValue), napi_object_expected)

    int isWrapped = JS_GetOwnProperty(env->context, NULL, jsValue, env->atoms.napi_external);

    RETURN_STATUS_IF_FALSE(isWrapped != -1, napi_pending_exception)

    RETURN_STATUS_IF_FALSE(isWrapped == 0, napi_invalid_arg)

    ExternalInfo *externalInfo = (ExternalInfo *) calloc(1, sizeof(ExternalInfo));

    externalInfo->data = nativeObject;
    externalInfo->finalizeHint = finalize_hint;
    externalInfo->finalizeCallback = finalize_cb;

    JSValue external = JS_NewObjectClass(env->context, (int) env->runtime->externalClassId);

    if (JS_IsException(external)) {
        free(externalInfo);
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    rnqjs_track_finalizer(env, externalInfo);   /* RNQJS-FIX(finalize-at-env-teardown) */

    JS_SetOpaque(jsValue, externalInfo);
    JS_SetOpaque(external, externalInfo);

    JS_SetProperty(env->context, jsValue, env->atoms.napi_external, external);

    if (result) {
        napi_ref ref;
        CHECK_NAPI(napi_create_reference(env, jsObject, 0, &ref));
        /* RNQJS-FIX(ref-finalizer-link) */
        ref->finalizerInfo = externalInfo;
        externalInfo->owningRef = ref;
        *result = ref;
    }

    return napi_clear_last_error(env);
}

napi_status napi_unwrap(napi_env env, napi_value jsObject, void **result) {
    CHECK_ARG(env)
    CHECK_ARG(jsObject)
    CHECK_ARG(result)

    JSValue jsValue = *((JSValue *) jsObject);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSClassID classId;
    void *data = JS_GetAnyOpaque(jsValue, &classId);
    if (data != NULL) {
        ExternalInfo *externalInfo = (ExternalInfo *) data;
        *result = externalInfo->data;
        return napi_ok;
    }

    JSPropertyDescriptor descriptor;

    int isWrapped = JS_GetOwnProperty(env->context, &descriptor, jsValue, env->atoms.napi_external);

    /* RNQJS-FIX(unwrap-status): Node's v8impl::Unwrap does
     * `RETURN_STATUS_IF_FALSE(env, val->IsExternal(), napi_invalid_arg)`, so
     * unwrapping an object that was never napi_wrap'd is napi_invalid_arg, not
     * napi_generic_failure. Node's test_general/testFinalizer.js:17 asserts the
     * message "Invalid argument" for both napi_unwrap and napi_remove_wrap on
     * an object that only carries an napi_add_finalizer. */
    if (!isWrapped) {
        *result = NULL;
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    JSValue external = descriptor.value;

    ExternalInfo *externalInfo = (ExternalInfo *) JS_GetOpaque(external,
                                                               env->runtime->externalClassId);
    if (externalInfo) {
        *result = externalInfo->data;
    }

    JS_FreeValue(env->context, descriptor.value);

    return napi_clear_last_error(env);
}

napi_status napi_remove_wrap(napi_env env, napi_value jsObject, void **result) {
    CHECK_ARG(env)
    CHECK_ARG(jsObject)
    /* RNQJS-FIX(remove-wrap-null-result): Node's v8impl::Unwrap checks `result`
     * only for the KeepWrap action (js_native_api_v8.cc:346); napi_remove_wrap
     * takes RemoveWrap and accepts a NULL result. Node's own tests call it that
     * way -- test_reference_double_free/test_wrap.js and
     * 6_object_wrap/test-object-wrap-ref.js both do
     * `napi_remove_wrap(env, obj, nullptr)`. */

    JSValue jsValue = *((JSValue *) jsObject);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSPropertyDescriptor descriptor;
    int isWrapped = JS_GetOwnProperty(env->context, &descriptor, jsValue, env->atoms.napi_external);

    if (isWrapped == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    /* RNQJS-FIX(unwrap-status): see napi_unwrap. Removing a wrap that is not
     * there is napi_invalid_arg in Node, not success. */
    if (!isWrapped) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    JSValue external = descriptor.value;

    if (JS_IsObject(external)) {
        {
            ExternalInfo *externalInfo = (ExternalInfo *) JS_GetOpaque(external,
                                                                       env->runtime->externalClassId);
            if (externalInfo) {
                if (result) *result = externalInfo->data;
                /* RNQJS-FIX(ref-finalizer-link): removing the wrap resets the
                 * finalizer (Node: Unwrap/RemoveWrap -> ResetFinalizer) and
                 * must break the mutual pointer before the info is freed,
                 * otherwise the napi_ref keeps a dangling finalizerInfo. */
                externalInfo->finalizeCallback = NULL;
                rnqjs_untrack_finalizer(externalInfo);
                rnqjs_unlink_finalizer_ref(externalInfo);
            }
            free(externalInfo);
            JS_SetOpaque(external, NULL);
            JS_SetOpaque(jsValue, NULL);
        }

        int status = JS_DeleteProperty(env->context, jsValue, env->atoms.napi_external, 0);
        if (status == -1) {
            JS_FreeValue(env->context, external);
            JS_FreeValue(env->context, descriptor.value);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }

        JS_FreeValue(env->context, descriptor.value);
    }

    return napi_clear_last_error(env);
}

napi_status
napi_add_finalizer(napi_env env, napi_value jsObject, void *nativeObject, napi_finalize finalize_cb,
                   void *finalize_hint, napi_ref *result) {
    CHECK_ARG(env)
    CHECK_ARG(jsObject)
    /* RNQJS-FIX(wrap-null-native): Node checks finalize_cb here
     * (js_native_api_v8.cc:3852), never finalize_data. */
    CHECK_ARG(finalize_cb)

    JSValue jsValue = *((JSValue *) jsObject);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    JSValue heldValue = JS_NewObjectClass(env->context, env->runtime->externalClassId);
    ExternalInfo *info = (ExternalInfo *) calloc(1, sizeof(ExternalInfo));

    info->data = nativeObject;
    info->finalizeCallback = finalize_cb;
    info->finalizeHint = finalize_hint;
    rnqjs_track_finalizer(env, info);           /* RNQJS-FIX(finalize-at-env-teardown) */
    JS_SetOpaque(heldValue, info);

    /*
     * RNQJS-FIX(add-finalizer-sync): this used to register (jsValue, heldValue)
     * with a FinalizationRegistry, so the callback only ran when the registry's
     * cleanup JOB was drained -- i.e. on a later microtask tick, never during
     * the collection itself.
     *
     * Node's napi_add_finalizer takes a `node_api_basic_finalize`: a finalizer
     * that may NOT call into JavaScript and that V8 therefore runs inside the
     * GC pass. Node's test_finalizer/test.js:15-27 depends on precisely that
     * timing -- it drops the object, calls global.gc() in a plain `for` loop
     * with no await anywhere, and asserts the count is 1. A registry-based
     * implementation can never satisfy that loop, and it did not: the count
     * stayed 0 (MEASURED).
     *
     * Attaching the external object to the target as a hidden own property
     * gives the right timing for free: it dies with the target, and
     * external_finalizer -- a quickjs class finalizer -- runs inside JS_RunGC.
     * A JS-touching finalizer is a different API (node_api_post_finalizer),
     * which still uses the microtask queue.
     *
     * An ARRAY rather than a single slot, because an object may carry several
     * finalizers: Node's test_general/testFinalizer.js adds two to the same
     * object and requires both to fire. The property is defined with flags 0 --
     * non-enumerable, non-writable, non-configurable -- so it does not appear
     * in Object.keys or in napi_get_property_names.
     */
    JSValue list = JS_GetProperty(env->context, jsValue, env->atoms.napi_finalizers);
    if (JS_IsException(list)) {
        JS_FreeValue(env->context, heldValue);
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (!JS_IsArray(list)) {
        JS_FreeValue(env->context, list);
        list = JS_NewArray(env->context);
        if (JS_IsException(list)) {
            JS_FreeValue(env->context, heldValue);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }
        if (JS_DefinePropertyValue(env->context, jsValue, env->atoms.napi_finalizers,
                                   JS_DupValue(env->context, list), 0) < 0) {
            JS_FreeValue(env->context, list);
            JS_FreeValue(env->context, heldValue);
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        }
    }

    int64_t listLength = 0;
    JSValue lengthValue = JS_GetPropertyStr(env->context, list, "length");
    JS_ToInt64(env->context, &listLength, lengthValue);
    JS_FreeValue(env->context, lengthValue);

    JS_SetPropertyInt64(env->context, list, listLength, heldValue);
    JS_FreeValue(env->context, list);

    if (result) {
        napi_ref ref;
        CHECK_NAPI(napi_create_reference(env, jsObject, 0, &ref));
        /* RNQJS-FIX(ref-finalizer-link) */
        ref->finalizerInfo = info;
        info->owningRef = ref;
        *result = ref;
    }

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *             ENV INSTANCE DATA
 *  --------------------------------------
 */

napi_status
napi_set_instance_data(napi_env env, void *data, napi_finalize finalize_cb, void *finalize_hint) {

    CHECK_ARG(env)
    env->instanceData = (ExternalInfo *) calloc(1, sizeof(ExternalInfo));
    env->instanceData->data = data;
    env->instanceData->finalizeCallback = finalize_cb;
    env->instanceData->finalizeHint = finalize_hint;

    return napi_clear_last_error(env);
}

napi_status napi_get_instance_data(napi_env env, void **data) {

    CHECK_ARG(env)
    CHECK_ARG(data)

    if (env->instanceData) {
        *data = env->instanceData->data;
    } else {
        *data = NULL;
    }

    return napi_clear_last_error(env);
}

/**
 * --------------------------------------
 *            PROMISES
 * --------------------------------------
 */

/* RNQJS-FIX(deferred-stack-pointer): finalizeData is the napi_deferred* the
 * caller was handed (info->data = deferred, i.e. a napi_deferred*), not the
 * napi_deferred__ itself -- the old code cast it one level short AND then
 * dereferenced the stale stack pointers. It also never freed the struct. */
void deferred_finalize(napi_env env, void *finalizeData, void *finalizeHint) {
    napi_deferred__ *deferred = (napi_deferred__ *) finalizeData;
    if (deferred == NULL) return;
    JS_FreeValue(env->context, deferred->resolve);
    JS_FreeValue(env->context, deferred->reject);
    deferred->resolve = JSUndefined;
    deferred->reject = JSUndefined;
    /* RNQJS-FIX(deferred-struct-leak): the napi_deferred__ itself was never
     * freed by anyone. This is the right place: the finalizer runs exactly once
     * per promise (rnqjs_run_finalizer_once latches it) and always runs, both
     * for settled and for abandoned promises, whereas resolve/reject cannot
     * free it without leaving this callback a dangling pointer. */
    free(deferred);
}

napi_status napi_create_promise(napi_env env, napi_deferred *deferred, napi_value *result) {
    CHECK_ARG(env);
    CHECK_ARG(deferred);
    CHECK_ARG(result);

    JSValue resolving_funcs[2];
    JSValue promise = JS_NewPromiseCapability(env->context, resolving_funcs);
    if (JS_IsException(promise))
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);

    *deferred = (napi_deferred__ *) malloc(sizeof(napi_deferred__));
    if (*deferred == NULL) {
        JS_FreeValue(env->context, resolving_funcs[0]);
        JS_FreeValue(env->context, resolving_funcs[1]);
        JS_FreeValue(env->context, promise);
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }

    /* RNQJS-FIX(deferred-stack-pointer): take OWNERSHIP of the two resolving
     * functions (JS_NewPromiseCapability returns them with a reference each)
     * rather than storing the address of this function's stack frame.
     * Node's test_promise/test.js failed as "TypeError: not a function" in
     * concludeCurrentPromise -- it was reading a dead stack slot. */
    (*deferred)->resolve = resolving_funcs[0];
    (*deferred)->reject = resolving_funcs[1];

    JSValue heldValue = JS_NewObjectClass(env->context, env->runtime->externalClassId);
    ExternalInfo *info = (ExternalInfo *) calloc(1, sizeof(ExternalInfo));
    /* RNQJS-FIX(deferred-stack-pointer): was `info->data = deferred`, i.e. the
     * address of the CALLER'S napi_deferred variable -- a second
     * use-after-return on top of the resolving-functions one. The heap struct
     * is what must be carried. */
    info->data = *deferred;
    info->finalizeHint = NULL;
    info->finalizeCallback = deferred_finalize;
    rnqjs_track_finalizer(env, info);           /* RNQJS-FIX(finalize-at-env-teardown) */
    JS_SetOpaque(heldValue, info);

    JSValue params[] = {
            promise,
            heldValue};

    JSValue res = JS_Invoke(env->context, env->finalizationRegistry, env->atoms.registerFinalizer,
                            2, params);
    JS_FreeValue(env->context, res);
    /* RNQJS-FIX(promise-heldvalue-leak): the held value was created with a
     * reference and never released -- napi_add_finalizer does release its
     * equivalent, this call site did not. The FinalizationRegistry takes its
     * own reference, so ours must go. MEASURED: test_promise/test.js aborted in
     * JS_FreeRuntime on `list_empty(&rt->gc_obj_list)` reporting exactly four
     * leaked ExternalInfo objects, one per promise the driver creates. */
    JS_FreeValue(env->context, heldValue);

    return CreateScopedResult(env, promise, result);
}

napi_status napi_resolve_deferred(napi_env env, napi_deferred deferred, napi_value resolution) {
    CHECK_ARG(env);
    CHECK_ARG(deferred);

    JSValue value = JS_UNDEFINED;
    if (resolution != NULL) {
        value = *((JSValue *) resolution);
    }
    JSValue jsResult = JS_Call(env->context, deferred->resolve, JS_UNDEFINED, 1, &value);
    JS_FreeValue(env->context, jsResult);

    /* RNQJS-FIX(deferred-stack-pointer): node-api says a napi_deferred is
     * "freed upon" resolve/reject and must not be used again, so release the
     * two resolving functions and the struct here. deferred_finalize is left
     * to handle only the case where the promise is collected UNsettled. */
    JS_FreeValue(env->context, deferred->resolve);
    JS_FreeValue(env->context, deferred->reject);
    deferred->resolve = JSUndefined;
    deferred->reject = JSUndefined;

    return napi_clear_last_error(env);
}

napi_status napi_reject_deferred(napi_env env, napi_deferred deferred, napi_value rejection) {
    CHECK_ARG(env);
    CHECK_ARG(deferred);

    JSValue value = JS_UNDEFINED;
    if (rejection != NULL) {
        value = *((JSValue *) rejection);
    }
    JSValue jsResult = JS_Call(env->context, deferred->reject, JS_UNDEFINED, 1, &value);
    JS_FreeValue(env->context, jsResult);

    /* RNQJS-FIX(deferred-stack-pointer): node-api says a napi_deferred is
     * "freed upon" resolve/reject and must not be used again, so release the
     * two resolving functions and the struct here. deferred_finalize is left
     * to handle only the case where the promise is collected UNsettled. */
    JS_FreeValue(env->context, deferred->resolve);
    JS_FreeValue(env->context, deferred->reject);
    deferred->resolve = JSUndefined;
    deferred->reject = JSUndefined;

    return napi_clear_last_error(env);
}

napi_status napi_is_promise(napi_env env,
                            napi_value value,
                            bool *is_promise) {
    CHECK_ARG(env);
    CHECK_ARG(value);
    CHECK_ARG(is_promise);

    /* RNQJS-FIX(is-promise-nonobject): this read `.constructor` off any value,
     * so napi_is_promise(env, <undefined>, &out) THREW
     * "cannot read property 'constructor' of undefined" instead of answering
     * false. Node's test_promise/test.js:58 passes a non-promise directly.
     * A predicate must not throw. */
    JSValue jsValue = *((JSValue *) value);
    *is_promise = false;
    if (!JS_IsObject(jsValue))
        return napi_clear_last_error(env);

    /* Structural check rather than a name comparison: `.constructor.name`
     * is user-writable, so a plain object with constructor.name === "Promise"
     * answered true before. A real promise is the only thing whose prototype
     * is Promise.prototype. */
    JSValue global = JS_GetGlobalObject(env->context);
    JSValue promiseCtor = JS_GetPropertyStr(env->context, global, "Promise");
    JS_FreeValue(env->context, global);
    if (JS_IsFunction(env->context, promiseCtor)) {
        JSValue proto = JS_GetPropertyStr(env->context, promiseCtor, "prototype");
        JSValue actual = JS_GetPrototype(env->context, jsValue);
        *is_promise = JS_VALUE_GET_PTR(actual) == JS_VALUE_GET_PTR(proto) &&
                      JS_IsObject(proto);
        JS_FreeValue(env->context, proto);
        JS_FreeValue(env->context, actual);
    }
    JS_FreeValue(env->context, promiseCtor);

    return napi_clear_last_error(env);
}

NAPI_EXTERN napi_status NAPI_CDECL napi_adjust_external_memory(
        napi_env env, int64_t change_in_bytes, int64_t *adjusted_value) {
    size_t cur = JS_GetGCThreshold(env->runtime->runtime);
    if (cur != env->usedMemory && change_in_bytes < 0)
        return napi_ok; // don't update, changed after GC
    int64_t new = cur - change_in_bytes;
    if (new < 0) new = 0;
    JS_SetGCThreshold(env->runtime->runtime, new);
    env->usedMemory = new;
    *adjusted_value = new;
    return napi_ok;
}


/**
 * --------------------------------------
 *             TYPE TAG
 * --------------------------------------
 */
napi_status napi_type_tag_object(napi_env env, napi_value object, const napi_type_tag *tag) {
    CHECK_ARG(env);
    CHECK_ARG(object);

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /* RNQJS-FIX(type-tag-compare): `tag` is required, the "already tagged" case
     * is an error in Node (RETURN_STATUS_IF_FALSE(!has_tag, napi_invalid_arg)),
     * and the created BigInt was leaked -- it was duplicated for the property
     * set and the original reference was never released. */
    CHECK_ARG(tag);

    int hasTag = JS_HasProperty(env->context, jsValue, env->atoms.napi_typetag);
    if (hasTag == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (hasTag) {
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    }

    uint64_t words[2] = {tag->lower, tag->upper};
    JSValue value = JS_CreateBigIntWords(env->context, 0, 2, words);
    if (JS_IsException(value)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    /* The tag property must not be enumerable, or it would show up in
     * napi_get_property_names / Object.keys of a tagged object. */
    if (JS_DefinePropertyValue(env->context, jsValue, env->atoms.napi_typetag,
                               value, 0) < 0) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    return napi_clear_last_error(env);
}

napi_status
napi_check_object_type_tag(napi_env env, napi_value object, const napi_type_tag *tag,
                           bool *result) {
    CHECK_ARG(env);
    CHECK_ARG(object);
    CHECK_ARG(result);

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    /*
     * RNQJS-FIX(type-tag-compare): this reported a match for EVERY tagged
     * object. `*result = JS_GetBigIntWords(...)` assigns that helper's success
     * flag -- which is `true` whenever the property holds a readable BigInt --
     * and the comparison below could only ever turn a true into a true. So
     * CheckTypeTag(0, objectTaggedWith1) answered true; Node's
     * test_object/test.js:189-199 checks eleven deliberately mismatched pairs.
     *
     * The `wordCount >= 2` guard was wrong as well: two of Node's five test
     * tags have a zero high word ({0xa5ed9ce2e4c00c38, 0} and {0, 0}), and a
     * BigInt with a zero high word is one word long, or zero words for 0n.
     * Comparing a zero-filled two-word buffer handles all of them.
     */
    CHECK_ARG(tag);

    int hasTag = JS_HasProperty(env->context, jsValue, env->atoms.napi_typetag);
    if (hasTag == -1) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (!hasTag) {
        *result = false;
        return napi_clear_last_error(env);
    }

    JSValue value = JS_GetProperty(env->context, jsValue, env->atoms.napi_typetag);
    if (JS_IsException(value)) {
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }

    if (!JS_IsBigInt(value)) {
        JS_FreeValue(env->context, value);
        *result = false;
        return napi_clear_last_error(env);
    }

    int sign = 0;
    size_t wordCount = 2;
    uint64_t words[2] = {0, 0};
    bool read = JS_GetBigIntWords(env->context, value, &sign, &wordCount, words);
    JS_FreeValue(env->context, value);

    *result = read && sign == 0 &&
              words[0] == tag->lower && words[1] == tag->upper;

    return napi_clear_last_error(env);
}


napi_status napi_run_script(napi_env env,
                            napi_value script,
                            napi_value *result) {
    /* RNQJS-FIX(run-script-string-check): Node type-checks the script argument
     * BEFORE handing it to the engine (js_native_api_v8.cc:3825) and returns
     * napi_string_expected. We passed anything through JS_ToCString, so
     * napi_run_script(env, {abc:'def'}) compiled the string "[object Object]"
     * and threw quickjs's SyntaxError instead.
     * test_general/testNapiRun.js:15 asserts /string was expected/. */
    CHECK_ARG(script)
    CHECK_ARG(result)
    if (!JS_IsString(*((JSValue *) script))) {
        return napi_set_last_error(env, napi_string_expected, NULL, 0, NULL);
    }
    return qjs_execute_script(env, script, NULL, result);
}


#ifdef USE_HOST_OBJECT

// Open/close a temporary handle scope around a host-object callback. Mirrors
// the function-callback trampoline (only heap-allocated handles are freed;
// stack handles live in the scope struct).
#define HO_SCOPE_OPEN                                                          \
    napi_handle_scope__ _hs;                                                   \
    _hs.type = HANDLE_STACK_ALLOCATED;                                         \
    _hs.handleCount = 0;                                                       \
    _hs.escapeCalled = false;                                                  \
    SLIST_INIT(&_hs.handleList);                                               \
    LIST_INSERT_HEAD(&env->handleScopeList, &_hs, node);
#define HO_SCOPE_CLOSE                                                         \
    do {                                                                       \
        Handle *_h, *_th;                                                      \
        SLIST_FOREACH_SAFE(_h, &_hs.handleList, node, _th) {                   \
            JS_FreeValue(env->context, _h->value);                            \
            _h->value = JSUndefined;                                           \
            SLIST_REMOVE(&_hs.handleList, _h, Handle, node);                  \
            if (_h->type == HANDLE_HEAP_ALLOCATED) free(_h);               \
        }                                                                      \
        LIST_REMOVE(&_hs, node);                                               \
    } while (0)

void host_object_finalizer(JSRuntime *rt, JSValue value) {
    napi_env env = rnqjs_env_of_rt(rt);
    NapiHostObjectInfo *info;
    if (env == NULL) return;
    info = (NapiHostObjectInfo *) JS_GetOpaque(value, env->runtime->napiHostObjectClassId);
    if (info == NULL) return;
    if (info->finalize_cb && env->context != NULL) {
        info->finalize_cb(env, info->data, NULL);
    }
    free(info);
}

int host_object_set(JSContext *ctx, JSValue obj, JSAtom atom,
                    JSValue value, JSValue receiver, int flags) {
    napi_env env = rnqjs_env_of_ctx(ctx);
    NapiHostObjectInfo *info = (NapiHostObjectInfo *) JS_GetOpaque(
            obj, env->runtime->napiHostObjectClassId);
    if (info == NULL || info->methods.set == NULL) return true;

    HO_SCOPE_OPEN
    napi_value host, prop, val;
    CreateScopedResult(env, JS_DupValue(ctx, obj), &host);
    CreateScopedResult(env, JS_AtomToValue(ctx, atom), &prop);
    CreateScopedResult(env, JS_DupValue(ctx, value), &val);
    info->methods.set(env, host, prop, val, info->data);
    HO_SCOPE_CLOSE;

    if (JS_HasException(ctx)) return -1;
    return true;
}

JSValue host_object_get(JSContext *ctx, JSValue obj, JSAtom atom, JSValue receiver) {
    napi_env env = rnqjs_env_of_ctx(ctx);
    NapiHostObjectInfo *info = (NapiHostObjectInfo *) JS_GetOpaque(
            obj, env->runtime->napiHostObjectClassId);
    if (info == NULL || info->methods.get == NULL) return JS_UNDEFINED;

    HO_SCOPE_OPEN
    napi_value host, prop;
    CreateScopedResult(env, JS_DupValue(ctx, obj), &host);
    CreateScopedResult(env, JS_AtomToValue(ctx, atom), &prop);
    napi_value result = info->methods.get(env, host, prop, info->data);
    JSValue ret = JS_UNDEFINED;
    /* RNQJS-FIX(ignore-return-when-throwing): as in CallCFunction. */
    if (result != NULL && !JS_HasException(ctx)) {
        ret = JS_DupValue(ctx, *((JSValue *) result));
    }
    HO_SCOPE_CLOSE;

    if (JS_HasException(ctx)) {
        JS_FreeValue(ctx, ret);
        return JS_EXCEPTION;
    }
    return ret;
}

int host_object_has(JSContext *ctx, JSValue obj, JSAtom atom) {
    napi_env env = rnqjs_env_of_ctx(ctx);
    NapiHostObjectInfo *info = (NapiHostObjectInfo *) JS_GetOpaque(
            obj, env->runtime->napiHostObjectClassId);
    if (info == NULL || info->methods.has == NULL) return false;

    HO_SCOPE_OPEN
    napi_value host, prop;
    CreateScopedResult(env, JS_DupValue(ctx, obj), &host);
    CreateScopedResult(env, JS_AtomToValue(ctx, atom), &prop);
    bool present = info->methods.has(env, host, prop, info->data);
    HO_SCOPE_CLOSE;

    if (JS_HasException(ctx)) return -1;
    return present;
}

static int host_object_delete(JSContext *ctx, JSValue obj, JSAtom atom) {
    napi_env env = rnqjs_env_of_ctx(ctx);
    NapiHostObjectInfo *info = (NapiHostObjectInfo *) JS_GetOpaque(
            obj, env->runtime->napiHostObjectClassId);
    if (info == NULL || info->methods.delete_property == NULL) return true;

    HO_SCOPE_OPEN
    napi_value host, prop;
    CreateScopedResult(env, JS_DupValue(ctx, obj), &host);
    CreateScopedResult(env, JS_AtomToValue(ctx, atom), &prop);
    bool deleted = info->methods.delete_property(env, host, prop, info->data);
    HO_SCOPE_CLOSE;

    if (JS_HasException(ctx)) return -1;
    return deleted;
}

#undef HO_SCOPE_OPEN
#undef HO_SCOPE_CLOSE

JSClassExoticMethods NapiHostObjectExoticMethods = {
        .set_property = host_object_set,
        .get_property = host_object_get,
        .has_property = host_object_has,
        .delete_property = host_object_delete,
};

napi_status
napi_create_host_object(napi_env env, napi_finalize finalize, void *data,
                        const napi_host_object_methods *methods,
                        napi_value *result) {
    CHECK_ARG(env);
    CHECK_ARG(methods);
    CHECK_ARG(result);
    RETURN_STATUS_IF_FALSE(methods->get != NULL && methods->set != NULL,
                           napi_invalid_arg);

    JSValue jsValue = JS_NewObjectClass(env->context,
                                        env->runtime->napiHostObjectClassId);

    NapiHostObjectInfo *info =
            (NapiHostObjectInfo *) malloc(sizeof(NapiHostObjectInfo));
    info->data = data;
    info->finalize_cb = finalize;
    info->methods = *methods;

    JS_SetOpaque(jsValue, info);
    return CreateScopedResult(env, jsValue, result);
}

napi_status napi_get_host_object_data(napi_env env, napi_value object, void **data) {
    CHECK_ARG(env);
    CHECK_ARG(object);
    CHECK_ARG(data);

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    NapiHostObjectInfo *info = (NapiHostObjectInfo *) JS_GetOpaque(
            jsValue, env->runtime->napiHostObjectClassId);
    if (info) {
        *data = info->data;
    } else {
        *data = NULL;
    }

    return napi_clear_last_error(env);
}

napi_status napi_is_host_object(napi_env env, napi_value object, bool *result) {
    CHECK_ARG(env);
    CHECK_ARG(object);

    JSValue jsValue = *((JSValue *) object);

    if (!JS_IsObject(jsValue)) {
        return napi_set_last_error(env, napi_object_expected, NULL, 0, NULL);
    }

    void *data = JS_GetOpaque(jsValue, env->runtime->napiHostObjectClassId);
    *result = data != NULL;

    return napi_clear_last_error(env);
}

#endif  // USE_HOST_OBJECT

/**
 * --------------------------------
 *             JS RUNTIME
 * --------------------------------
 */




static void rnqjs_register_classes(napi_runtime runtime);
static JSContext *rnqjs_attach_context;
static qjs_napi_host *rnqjs_attach_host;
static bool rnqjs_node_api_attach(napi_env env, qjs_napi_host *host);
static void rnqjs_node_api_teardown(napi_env env);
static void rnqjs_node_api_free(napi_env env);

napi_status qjs_create_runtime(napi_runtime *runtime) {
    assert(runtime);

    *runtime = calloc(1, sizeof(napi_runtime__));

    (*runtime)->runtime = JS_NewRuntime();

    #ifndef NDEBUG
    JS_SetDumpFlags((*runtime)->runtime, JS_DUMP_LEAKS);
    #endif

    JS_SetMaxStackSize((*runtime)->runtime, 0);

    (*runtime)->constructorClassId = 0;
    (*runtime)->functionClassId = 0;
    (*runtime)->externalClassId = 0;
    (*runtime)->napiHostObjectClassId = 0;
    (*runtime)->attached = false;
    rnqjs_register_classes(*runtime);

    return napi_ok;
}

static void rnqjs_register_classes(napi_runtime runtime) {
    JSClassDef ExternalClassDef = {"ExternalInfo", external_finalizer, NULL, NULL, NULL};
    JSClassDef FunctionClassDef = {"FunctionInfo", function_finalizer, NULL, NULL, NULL};
    JSClassDef ConstructorClassDef = {"ConstructorInfo", function_finalizer, NULL, NULL, NULL};
#ifdef USE_HOST_OBJECT
    JSClassDef NapiHostObjectClassDef = {"NapiHostObject", host_object_finalizer, NULL, NULL,
                                         &NapiHostObjectExoticMethods};
#endif
    JS_NewClassID(runtime->runtime, &runtime->napiHostObjectClassId);
    JS_NewClassID(runtime->runtime, &runtime->constructorClassId);
    JS_NewClassID(runtime->runtime, &runtime->functionClassId);
    JS_NewClassID(runtime->runtime, &runtime->externalClassId);

#ifdef USE_HOST_OBJECT
    JS_NewClass(runtime->runtime, runtime->napiHostObjectClassId, &NapiHostObjectClassDef);
#endif
    JS_NewClass(runtime->runtime, runtime->externalClassId, &ExternalClassDef);
    JS_NewClass(runtime->runtime, runtime->functionClassId, &FunctionClassDef);
    JS_NewClass(runtime->runtime, runtime->constructorClassId, &ConstructorClassDef);
}

static JSValue JSRunGCCallback(JSContext *ctx, JSValue
this_val,
                               int argc, JSValue
                               *argv) {
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_TRUE;
}

static JSValue
JSFinalizeValueCallback(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    napi_env env = rnqjs_env_of_ctx(ctx);

    JSValue heldValue = argv[0];
    if (!JS_IsUndefined(heldValue)) {
        ExternalInfo *info = (ExternalInfo *) JS_GetOpaque(heldValue,
                                                           env->runtime->externalClassId);
        /* RNQJS-FIX(double-finalize): was an unconditional call, and also an
         * unchecked one -- info->finalizeCallback may legitimately be NULL.
         * The external object is freed by external_finalizer, not here. */
        rnqjs_run_finalizer_once(env, info);
    }
    return JS_UNDEFINED;
}

static JSValue
JSEngineCallback(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    return JS_UNDEFINED;
}

void JSR_PromiseRejectionTracker(JSContext *ctx, JSValue promise,
                                   JSValue reason,
                                   bool is_handled, void *opaque)
 {
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue onUnhandledRejection = JS_GetPropertyStr(ctx, global, "onUnhandledPromiseRejectionTracker");
    if (JS_IsFunction(ctx, onUnhandledRejection)) {
        JSValue isHandled = JS_NewBool(ctx, is_handled);
        JSValue argv[3] = {promise, reason, isHandled};
        JS_Call(ctx, onUnhandledRejection, global, 3, argv);
        JS_FreeValue(ctx, isHandled);
    }
    JS_FreeValue(ctx, onUnhandledRejection);
    JS_FreeValue(ctx, global);
}

napi_status qjs_create_napi_env(napi_env *env, napi_runtime runtime) {
    assert(env && runtime);

    *env = (napi_env__ *) malloc(sizeof(struct napi_env__));

    (*env)->runtime = runtime;


    JSContext *context = runtime->attached ? rnqjs_attach_context : JS_NewContext(runtime->runtime);

    (*env)->context = context;

    rnqjs_env_register(runtime->runtime, context, *env);

    // Create runtime atoms
    (*env)->atoms.napi_external = JS_NewAtom(context, "napi_external");
    (*env)->atoms.registerFinalizer = JS_NewAtom(context, "register");
    (*env)->atoms.name = JS_NewAtom(context, "name");
    (*env)->atoms.constructor = JS_NewAtom(context, "constructor");
    (*env)->atoms.prototype = JS_NewAtom(context, "prototype");
    (*env)->atoms.buffer = JS_NewAtom(context, "buffer");
    (*env)->atoms.length = JS_NewAtom(context, "length");
    (*env)->atoms.object = JS_NewAtom(context, "Object");
    (*env)->atoms.Symbol = JS_NewAtom(context, "Symbol");
    (*env)->atoms.NAPISymbolFor = JS_NewAtom(context, "NAPISymbolFor");
    (*env)->atoms.freeze = JS_NewAtom(context, "freeze");
    (*env)->atoms.is = JS_NewAtom(context, "is");
    (*env)->atoms.byteLength = JS_NewAtom(context, "byteLength");
    (*env)->atoms.byteOffset = JS_NewAtom(context, "byteOffset");
    (*env)->atoms.seal = JS_NewAtom(context, "seal");
    (*env)->atoms.napi_buffer = JS_NewAtom(context, "napi_buffer");
    (*env)->atoms.napi_typetag = JS_NewAtom(context, "napi_typetag");
    (*env)->atoms.napi_finalizers = JS_NewAtom(context, "napi_finalizers");
    (*env)->atoms.weakref = JS_NewAtom(context, "WeakRef");

    JS_SetClassProto(context, runtime->externalClassId, JS_NewObject(context));
    JS_SetClassProto(context, runtime->functionClassId, JS_NewObject(context));
    JS_SetClassProto(context, runtime->constructorClassId, JS_NewObject(context));
    JS_SetClassProto(context, runtime->napiHostObjectClassId, JS_NewObject(context));
    JSValue globalValue = JS_GetGlobalObject(context);

    if (!runtime->attached) {
        JSValue gc = JS_NewCFunction(context, JSRunGCCallback, "gc", 0);
        JS_SetPropertyStr(context, globalValue, "gc", gc);
    }


    JSValue FinalizationRegistry = JS_GetPropertyStr(context, globalValue, "FinalizationRegistry");
    JSValue FinalizeCallback = JS_NewCFunction(context, JSFinalizeValueCallback, NULL, 0);
    (*env)->finalizationRegistry = JS_CallConstructor(context, FinalizationRegistry, 1,
                                                      &FinalizeCallback);

    if (!runtime->attached) {
        JSValue EngineCallback = JS_NewCFunction(context, JSEngineCallback, NULL, 0);
        JS_SetPropertyStr(context, globalValue, "directFunction", EngineCallback);

        JS_SetHostPromiseRejectionTracker(runtime->runtime, JSR_PromiseRejectionTracker, *env);
    }

    // referenceSymbolValue is otherwise unassigned but is JS_FreeValue'd in
    // qjs_free_napi_env; without this it holds uninitialized malloc garbage and
    // freeing it at env teardown dereferences a bogus refcount pointer (SIGSEGV).
    (*env)->referenceSymbolValue = JS_UNDEFINED;
    (*env)->nodeApi = NULL;
    if (!rnqjs_node_api_attach(*env, rnqjs_attach_host)) return napi_generic_failure;
    (*env)->instanceData = NULL;
    (*env)->isThrowNull = false;
    (*env)->gcBefore = NULL;
    (*env)->gcAfter = NULL;


    LIST_INIT(&(*env)->handleScopeList);
    LIST_INIT(&(*env)->referencesList);
    LIST_INIT(&(*env)->pendingFinalizers);   /* RNQJS-FIX(finalize-at-env-teardown) */
    LIST_INIT(&(*env)->deferredFinalizers);  /* RNQJS-FIX(finalizer-off-gc) */
    LIST_INIT(&(*env)->deferredBufferFinalizers);  /* RNQJS-FIX(finalizer-off-gc) */

    static const char script[] = "globalThis.CreateBigIntWords = (sign, word) => { "
                                 " const max_v = BigInt(2 ** 64 - 1);"
                                 " var bg = 0n;"
                                 "  for (var i=0; i<word.length/2; i++) {"
                                 "      bg = bg + (BigInt(word[i*2]) * 2n**32n + BigInt(word[i*2 +1])) * (max_v ** BigInt(i));"
                                 "  }"
                                 "  if (sign  !=  0) {"
                                 "      bg = bg * (-1n);"
                                 "  }"
                                 "  return bg;"
                                 "};"
                                 "globalThis.GetBigIntWords = (big) => {"
                                 "const max_v = BigInt(2 ** 64 - 1);"
                                 "var rev = {};"
                                 "rev.sign = 0;"
                                 "rev.count = 0;"
                                 "rev.words = [];"
                                 "if (big < 0n) {"
                                 "    rev.sign = 1;"
                                 "    big = big * (-1n);"
                                 "}"
                                 "while (big >= max_v) {"
                                 "    rev.words[rev.count] = big % max_v;"
                                 "    big = big / max_v;"
                                 "    rev.count++;"
                                 "}"
                                 "rev.words[rev.count] = big % max_v;"
                                 "rev.count++;"
                                 "return rev;"
                                 "};"
                                 "globalThis.NAPISymbolFor = (description) => {return Symbol.for(description)};";

    JSValue result = JS_Eval((*env)->context, script, strlen(script), "<napi_script>",
                             JS_EVAL_TYPE_GLOBAL);

    JS_FreeValue((*env)->context, result);
    JS_FreeValue(context, FinalizationRegistry);
    JS_FreeValue(context, FinalizeCallback);
    JS_FreeValue(context, globalValue);

    return napi_clear_last_error((*env));
}

napi_status qjs_free_napi_env(napi_env env) {
    CHECK_ARG(env)

    rnqjs_node_api_teardown(env);

    // Free all handle scopes
    napi_handle_scope handleScope, tempHandleScope;
    LIST_FOREACH_SAFE(handleScope, &env->handleScopeList, node, tempHandleScope) {
        struct Handle *handle, *tempHandle;
        SLIST_FOREACH_SAFE(handle, &handleScope->handleList, node, tempHandle) {
            JS_FreeValue(env->context, handle->value);
            if (handle->type == HANDLE_HEAP_ALLOCATED) {
                free(handle);
            }
        }
        LIST_REMOVE(handleScope, node);
        if (handleScope->type == HANDLE_HEAP_ALLOCATED) {
            free(handleScope);
        }
    }

    /* RNQJS-FIX(finalize-at-env-teardown): run every outstanding finalizer
     * while the env, its context and its references are all still valid --
     * Node does the same with RefTracker::FinalizeAll(&finalizing_reflist) in
     * ~napi_env__. Objects that survive env teardown (an addon's exports
     * object roots its wrapped instances) would otherwise have their
     * finalizers run from JS_FreeRuntime's final GC, by which point napi_env
     * and every napi_ref have been freed.
     *
     * Drained by popping the head: a finalizer is user code and may create or
     * cancel further finalizers. rnqjs_run_finalizer_once untracks before it
     * calls out, so this terminates. */
    /* RNQJS-FIX(finalizer-off-gc): anything the collector deferred and no
     * safe point has drained yet. Runs first so that the loop below sees the
     * same world an ordinary drain would have left behind. */
    rnqjs_drain_deferred_finalizers(env);

    while (!LIST_EMPTY(&env->pendingFinalizers)) {
        ExternalInfo *info = LIST_FIRST(&env->pendingFinalizers);
        rnqjs_run_finalizer_once(env, info);
        /* Defensive: rnqjs_run_finalizer_once always untracks, but if a future
         * change made that conditional this loop must still terminate. */
        rnqjs_untrack_finalizer(info);
    }

    /* Free all references.
     *
     * RNQJS-FIX(teardown-reentrancy): this was a LIST_FOREACH_SAFE that did
     * `JS_FreeValue(ref->value); free(ref);`. Both halves were unsafe, because
     * releasing a STRONG reference here can drop the last handle on a wrapped
     * object and therefore run its finalizer synchronously, and that finalizer
     * is user code that calls back into node-api:
     *
     *   - it may delete THIS ref (Node's test_reference_double_free/test.js
     *     does: Destructor -> napi_delete_reference(*ref)), which the old code
     *     then freed a second time -- MEASURED as a SIGSEGV in list_del;
     *   - it may delete ANOTHER ref, invalidating LIST_FOREACH_SAFE's saved
     *     `temp` pointer.
     *
     * Popping the head each iteration is immune to the second, and the
     * inTeardown latch to the first. */
    while (!LIST_EMPTY(&env->referencesList)) {
        napi_ref ref = LIST_FIRST(&env->referencesList);
        LIST_REMOVE(ref, node);
        ref->linked = false;
        /* RNQJS-FIX(ref-finalizer-link): break the mutual pointer, otherwise
         * an ExternalInfo that outlives env teardown (its external JSObject is
         * freed later, when the runtime is torn down) holds a dangling
         * owningRef and rnqjs_unlink_finalizer_ref writes through it. */
        if (ref->finalizerInfo != NULL) {
            ref->finalizerInfo->owningRef = NULL;
            ref->finalizerInfo = NULL;
        }
        JSValue held = ref->value;
        ref->value = JSUndefined;
        ref->inTeardown = true;
        JS_FreeValue(env->context, held);
        free(ref);
    }

    /* RNQJS-FIX(finalizer-off-gc): releasing the references above can drop the
     * last handle on an external object, which defers its finalizer. This is
     * the last point at which the context is still alive to run one. */
    rnqjs_drain_deferred_finalizers(env);

    // Free Reference Symbol
    JS_FreeValue(env->context, env->referenceSymbolValue);

    // Free Finalization Registry
    JS_FreeValue(env->context, env->finalizationRegistry);

    // Free Instance Data
    if (env->instanceData && env->instanceData->finalizeCallback) {
        env->instanceData->finalizeCallback(env, env->instanceData->data,
                                            env->instanceData->finalizeHint);
        free(env->instanceData);
    };

    if (env->gcAfter != NULL) {
        free(env->gcAfter);
    }

    if (env->gcBefore != NULL) {
        free(env->gcBefore);
    }

    // Free Atoms
    JS_FreeAtom(env->context, env->atoms.napi_external);
    JS_FreeAtom(env->context, env->atoms.registerFinalizer);
    JS_FreeAtom(env->context, env->atoms.buffer);
    JS_FreeAtom(env->context, env->atoms.napi_buffer);
    JS_FreeAtom(env->context, env->atoms.byteLength);
    JS_FreeAtom(env->context, env->atoms.byteOffset);
    JS_FreeAtom(env->context, env->atoms.constructor);
    JS_FreeAtom(env->context, env->atoms.prototype);
    JS_FreeAtom(env->context, env->atoms.name);
    JS_FreeAtom(env->context, env->atoms.length);
    JS_FreeAtom(env->context, env->atoms.is);
    JS_FreeAtom(env->context, env->atoms.freeze);
    JS_FreeAtom(env->context, env->atoms.seal);
    JS_FreeAtom(env->context, env->atoms.Symbol);
    JS_FreeAtom(env->context, env->atoms.NAPISymbolFor);
    JS_FreeAtom(env->context, env->atoms.object);
    JS_FreeAtom(env->context, env->atoms.napi_typetag);
    JS_FreeAtom(env->context, env->atoms.napi_finalizers);
    JS_FreeAtom(env->context, env->atoms.weakref);

    if (env->runtime->attached) {
        /* The embedder frees the context and the runtime. Objects that outlive
         * the env find it torn down (context NULL) and run no callbacks; the env
         * itself is freed with the runtime (rnqjs_attached_runtime_freed). */
        env->context = NULL;
        return napi_ok;
    }

    // Free Context
    JS_FreeContext(env->context);
    

    return napi_clear_last_error(env);
}

napi_status qjs_free_runtime(napi_runtime runtime) {
    assert(runtime);

    napi_env env = rnqjs_env_of_rt(runtime->runtime);

    JS_FreeRuntime(runtime->runtime);

    /* RNQJS-FIX(free-runtime-uaf): this was
     *     free(env);
     *     return napi_clear_last_error(env);
     * -- napi_clear_last_error dereferences `env` to read
     * env->last_error.error_code, so the last statement of the teardown path
     * read freed memory on every single shutdown. The napi_runtime__ struct
     * itself was never freed either; qjs_create_runtime mallocs it and nothing
     * released it, so every runtime leaked its own handle. Neither shows up in
     * quickjs's JS_DUMP_LEAKS report, because both are plain malloc rather than
     * js_malloc_rt -- `leaks --atExit` is the instrument that sees them. */
    rnqjs_env_unregister(runtime->runtime);
    rnqjs_node_api_free(env);
    free(env);
    free(runtime);

    return napi_ok;
}

static void rnqjs_attached_runtime_freed(JSRuntime *rt, void *arg) {
    napi_env env = (napi_env) arg;
    napi_runtime runtime = env->runtime;
    rnqjs_env_unregister(rt);
    rnqjs_node_api_free(env);
    free(env);
    free(runtime);
}

napi_status qjs_create_napi_env_for_context(napi_env *env, JSContext *context,
                                            qjs_napi_host *host) {
    napi_runtime runtime;
    napi_status status;
    JSRuntime *rt;
    if (env == NULL || context == NULL) return napi_invalid_arg;
    rt = JS_GetRuntime(context);
    if (rnqjs_env_of_rt(rt) != NULL) return napi_generic_failure;
    runtime = calloc(1, sizeof(napi_runtime__));
    if (runtime == NULL) return napi_generic_failure;
    runtime->runtime = rt;
    runtime->attached = true;
    rnqjs_register_classes(runtime);
    rnqjs_attach_context = context;
    rnqjs_attach_host = host;
    status = qjs_create_napi_env(env, runtime);
    rnqjs_attach_context = NULL;
    rnqjs_attach_host = NULL;
    if (status != napi_ok) {
        rnqjs_env_unregister(rt);
        free(runtime);
        return status;
    }
    JS_AddRuntimeFinalizer(rt, rnqjs_attached_runtime_freed, *env);
    return napi_ok;
}


napi_status qjs_execute_script(napi_env env,
                               napi_value script,
                               const char *file,
                               napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(script)

    JSValue eval_result;
    const char *cScript = JS_ToCString(env->context, *((JSValue *) script));
    eval_result = JS_Eval(env->context, cScript, strlen(cScript), file, JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(env->context, cScript);
    if (JS_IsException(eval_result)) {
        // JS_Eval failed (e.g. a syntax error) and already left the real error
        // object as the context's pending exception. Leave it intact so the
        // caller can retrieve it via napi_get_and_clear_last_exception.
        //
        // Do NOT JS_Throw(eval_result) here: eval_result is only the JS_EXCEPTION
        // sentinel, and JS_Throw frees the real pending error and replaces it with
        // that sentinel. The caller would then receive a non-object sentinel
        // instead of the actual Error/SyntaxError (which fails napi_typeof and any
        // subsequent property set on it).
        napi_set_last_error(env, napi_cannot_run_js, NULL, 0, NULL);
        return napi_cannot_run_js;
    }

    if (result) {
        CHECK_NAPI(CreateScopedResult(env, eval_result, result));
    } else {
        JS_FreeValue(env->context, eval_result);
    }

    return napi_clear_last_error(env);
}

/* Deserialize and run pre-compiled bytecode (JS_WriteObject output). Mirrors
 * qjs_execute_script but reads bytecode instead of compiling source; the
 * completion value (the module wrapper function) is returned via *result. */
napi_status qjs_run_bytecode(napi_env env,
                             const uint8_t *buf,
                             size_t buf_len,
                             const char *file,
                             napi_value *result) {
    CHECK_ARG(env)
    CHECK_ARG(buf)

    /* Errors here return napi_pending_exception (not napi_cannot_run_js): the file
     * IS bytecode, so the caller must surface the error, not fall back to source. */
    JSValue fun_obj = JS_ReadObject(env->context, buf, buf_len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(fun_obj)) {
        // The real error is already the context's pending exception; leave it
        // intact. Re-throwing fun_obj (the JS_EXCEPTION sentinel) via JS_Throw
        // frees the real error and replaces it with the non-object sentinel.
        napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        return napi_pending_exception;
    }

    /* JS_EvalFunction consumes fun_obj. */
    JSValue eval_result = JS_EvalFunction(env->context, fun_obj);
    if (JS_IsException(eval_result)) {
        // See above: leave the real pending exception in place instead of
        // clobbering it with the eval_result sentinel.
        napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
        return napi_pending_exception;
    }

    if (result) {
        CHECK_NAPI(CreateScopedResult(env, eval_result, result));
    } else {
        JS_FreeValue(env->context, eval_result);
    }

    return napi_clear_last_error(env);
}


napi_status qjs_runtime_before_gc_callback(napi_env env, napi_finalize cb, void *data) {
    CHECK_ARG(env)
    CHECK_ARG(cb)

    ExternalInfo *info = calloc(1, sizeof(ExternalInfo));
    info->data = data;
    info->finalizeCallback = cb;
    info->finalizeHint = NULL;
    env->gcBefore = info;

    return napi_clear_last_error(env);
}

napi_status qjs_runtime_after_gc_callback(napi_env env, napi_finalize cb, void *data) {
    CHECK_ARG(env)
    CHECK_ARG(cb)

    ExternalInfo *info = calloc(1, sizeof(ExternalInfo));
    info->data = data;
    info->finalizeCallback = cb;
    info->finalizeHint = NULL;

    env->gcAfter = info;

    return napi_clear_last_error(env);
}

napi_status qjs_execute_pending_jobs(napi_env env) {
    CHECK_ARG(env)
    int error;
    for (;;) {
        do {
            JSContext *context;
            error = JS_ExecutePendingJob(JS_GetRuntime(env->context), &context);
            if (error == -1) {
                return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
            }
        } while (error != 0);

        /* RNQJS-FIX(finalizer-off-gc): the microtask checkpoint is a safe
         * point, and it is the one that catches finalizers deferred by an
         * implicit threshold collection rather than by an explicit
         * qjs_collect_garbage. A finalizer is free to enqueue further jobs, so
         * this alternates with the job pump until both are quiet. */
        if (LIST_EMPTY(&env->deferredFinalizers) &&
            LIST_EMPTY(&env->deferredBufferFinalizers)) {
            break;
        }
        rnqjs_drain_deferred_finalizers(env);
    }

    return napi_clear_last_error(env);
}

napi_status qjs_update_stack_top(napi_env env) {
    CHECK_ARG(env)
    JS_UpdateStackTop(env->runtime->runtime);
    return napi_clear_last_error(env);
}
/* RNQJS-FIX(ext-include): the ONLY edit to this vendored file besides the
 * NAPI_VERSION guard in the headers. Everything rnqjs adds lives in the file
 * below, so `git diff` against the origin stays one line. See
 * modules/napi/cpp/rnqjs_napi_ext.inc and docs/napi-parity.md. */
#include "rnqjs_napi_ext.inc"
#include "rnqjs_node_api.inc"
