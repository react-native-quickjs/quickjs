/*
 * Copyright (c) Ammar Ahmed.
 * SPDX-License-Identifier: MIT
 *
 * rnqjs_napi.h -- the embedder half of modules/napi.
 *
 * ## Why this exists separately from node_api.h
 *
 * Node-API says nothing about how a runtime comes into existence: in Node that
 * is Node's job, and an addon never sees it. An embedder does need it, so the
 * lifecycle lives here, in an rnqjs-prefixed header, and NOT in
 * include/node_api.h -- which is Node's file, copied verbatim, and must stay
 * that way for the 1:1 claim to mean anything.
 *
 * ## Who includes what
 *
 *   An addon           -> <node_api.h> only. Never this file.
 *   An embedder (app,  -> this file, to create a runtime and an env and to
 *   test harness)         evaluate script.
 *
 * ## Contract
 *
 * Inputs/Outputs: see each function.
 * Threading: a napi_env is bound to the thread that created it. There is no
 *   threadsafe-function support (see docs/napi-port.md); calls from another
 *   thread are undefined behaviour, not a checked error.
 * Ordering: qjs_free_napi_env must precede qjs_free_runtime. Freeing the
 *   runtime with a live env leaks the env and may run finalizers against a
 *   destroyed JSRuntime.
 * Microtasks: nothing drains the job queue implicitly. The embedder calls
 *   qjs_execute_pending_jobs when it returns to its own event loop. This is
 *   deliberate -- draining inside a native call would run promise
 *   continuations while JS is still on the stack.
 *
 * ## What this deliberately does not do
 *
 * No event loop, no timers, no async work, no threadsafe functions, no module
 * resolution. Those are the host's, not the engine binding's.
 */
#ifndef RNQJS_NAPI_H
#define RNQJS_NAPI_H

#include "js_native_api.h"

EXTERN_C_START

/*
 * The highest node-api version level this binding claims. Node's own value
 * (NODE_API_SUPPORTED_VERSION_MAX in src/node_version.h) is 10 as of Node
 * 27.0, and napi_get_version reports this number.
 *
 * "Claims" is doing real work in that sentence: see docs/napi-parity.md for
 * the per-function table of what is implemented, what deviates, and what is
 * absent. Raise this only when the corresponding Node tests pass.
 */
#define RNQJS_NODE_API_SUPPORTED_VERSION_MAX 10
#define RNQJS_NODE_API_SUPPORTED_VERSION_MIN 1
#define RNQJS_NODE_API_DEFAULT_MODULE_API_VERSION 8

/* Opaque. Holds the JSRuntime plus the JSClassIDs the binding registers. */
typedef struct napi_runtime__ *napi_runtime;

/* One JSRuntime. Heap, GC and atom table live here; envs share it. */
NAPI_EXTERN napi_status NAPI_CDECL qjs_create_runtime(napi_runtime *runtime);
NAPI_EXTERN napi_status NAPI_CDECL qjs_free_runtime(napi_runtime runtime);

/* One JSContext plus the node-api bookkeeping (handle scopes, references,
 * instance data, the last-error slot). This is what an addon receives. */
NAPI_EXTERN napi_status NAPI_CDECL qjs_create_napi_env(napi_env *env,
                                                       napi_runtime runtime);
NAPI_EXTERN napi_status NAPI_CDECL qjs_free_napi_env(napi_env env);

/*
 * An env on a context the embedder already owns, such as the JSI runtime's.
 * The env installs no globals of its own and leaves the context's opaque
 * slots and promise-rejection tracker alone. qjs_free_napi_env runs the
 * outstanding finalizers but frees neither the context nor its runtime; the
 * env's own memory is released when the embedder frees the runtime. One env
 * per runtime.
 */
struct JSContext;
struct uv_loop_s;

/*
 * Host integration: what the embedder's event loop provides to the
 * node_api.h functions that need one. The same contract as Hermes's
 * hermes_napi_host. Fields left NULL make the functions that need them return
 * napi_generic_failure (async work, thread-safe functions) or keep the default
 * (napi_fatal_exception aborts, ref/unref are bookkeeping only). The struct must
 * outlive the env.
 */
typedef struct qjs_napi_host {
  /* Runs execute(work_data) on a worker thread, then complete(work_data,
   * status) on the JS thread: napi_ok, or napi_cancelled after cancel_work. */
  void (*post_work)(void *loop_data, void *work_data,
                    void (*execute)(void *work_data),
                    void (*complete)(void *work_data, napi_status status));
  /* Cancels work that has not started; true when complete will be called with
   * napi_cancelled. */
  bool (*cancel_work)(void *loop_data, void *work_data);
  /* Runs callback(task_data) on the JS thread, later, never inline. Callable
   * from any thread. */
  void (*post_task)(void *loop_data, void *task_data,
                    void (*callback)(void *task_data));
  /* Passed as loop_data to the callbacks above. */
  void *data;
  /* What napi_get_uv_event_loop returns; NULL makes it fail. */
  struct uv_loop_s *uv_loop;
  /* napi_fatal_exception and uncaught errors from callbacks the env runs on
   * the JS thread; NULL prints the error and aborts. */
  void (*fatal_exception)(void *data, napi_env env, napi_value err);
  /* Held while any thread-safe function of the env is referenced; never
   * nested within one env. Optional. */
  void (*ref_loop)(void *loop_data);
  void (*unref_loop)(void *loop_data);
} qjs_napi_host;

/*
 * The env of a context the embedder already owns, such as the JSI runtime's:
 * one per runtime, shared by every addon loaded into it. It installs no
 * globals and leaves the context's opaque slots and promise-rejection tracker
 * alone. The embedder calls qjs_free_napi_env before it frees the context; that
 * runs the cleanup hooks, finalizes the thread-safe functions and runs the
 * outstanding finalizers. The env's memory is released with the runtime.
 * napi_generic_failure if the runtime already has an env.
 */
NAPI_EXTERN napi_status NAPI_CDECL qjs_create_napi_env_for_context(
    napi_env *env, struct JSContext *context, qjs_napi_host *host);

/*
 * Loads the addon at `path` (dlopen, or LoadLibraryExW on Windows) into `env`:
 * calls its napi_register_module_v1 with a new exports object, or the init
 * function a legacy addon passed to napi_module_register while loading. The
 * caller holds a handle scope. On failure an exception is pending on `env`.
 */
NAPI_EXTERN napi_status NAPI_CDECL qjs_napi_load_module(napi_env env,
                                                        const char *path,
                                                        napi_value *result);

/* The module last passed to the deprecated napi_module_register, or NULL. */
NAPI_EXTERN const struct napi_module *NAPI_CDECL
qjs_napi_get_last_registered_module(void);

/*
 * Runs the finalizers the collector deferred (they cannot run inside it). The
 * embedder calls it at points where JavaScript may run: after a task on the JS
 * thread, after an addon call returns to its caller.
 */
NAPI_EXTERN napi_status NAPI_CDECL qjs_napi_run_deferred_finalizers(napi_env env);

/*
 * Evaluate `script` (a napi string) as a classic script -- not a module.
 * `file` appears in stack traces. On failure returns non-napi_ok with a
 * pending exception retrievable via napi_get_and_clear_last_exception.
 */
NAPI_EXTERN napi_status NAPI_CDECL qjs_execute_script(napi_env env,
                                                      napi_value script,
                                                      const char *file,
                                                      napi_value *result);

/* Run precompiled QuickJS bytecode. Only loadable by the exact engine build
 * that produced it -- see docs/bytecode.md. */
NAPI_EXTERN napi_status NAPI_CDECL qjs_run_bytecode(napi_env env,
                                                    const uint8_t *buf,
                                                    size_t buf_len,
                                                    const char *file,
                                                    napi_value *result);

/* Drain the microtask queue. Call when returning to the host event loop. */
NAPI_EXTERN napi_status NAPI_CDECL qjs_execute_pending_jobs(napi_env env);

/* Re-anchor the engine's stack-overflow guard to the current frame. Required
 * when entering JS from a thread or fibre whose stack base differs from the
 * one in effect at qjs_create_runtime. */
NAPI_EXTERN napi_status NAPI_CDECL qjs_update_stack_top(napi_env env);

NAPI_EXTERN napi_status NAPI_CDECL
qjs_runtime_before_gc_callback(napi_env env, napi_finalize cb, void *data);
NAPI_EXTERN napi_status NAPI_CDECL
qjs_runtime_after_gc_callback(napi_env env, napi_finalize cb, void *data);

/*
 * Force a full collection. quickjs's collector is a complete, synchronous
 * mark-sweep with no incremental phase, so one call collects everything
 * unreachable -- unlike V8, where a single gc() is not sufficient.
 *
 * Exposed because a test harness needs it (Node exposes global.gc under
 * --expose-gc for the same reason). Not something an app should call.
 */
NAPI_EXTERN napi_status NAPI_CDECL qjs_collect_garbage(napi_env env);

/* ------------------------------------------------------------------------ */
/* jsr_: convenience functions that are NOT node-api                         */
/* ------------------------------------------------------------------------ */

/*
 * These four are this binding's own additions. They are spelled `jsr_` and not
 * `napi_` on purpose: `napi_` is Node's namespace and a name we invent there
 * can collide with a future Node function. They were previously defined with
 * `napi_` names and declared in no header at all; the `napi_` spellings survive
 * as deprecated aliases (see cpp/rnqjs_napi_ext.inc) and will be removed after
 * a deprecation window.
 *
 * None of them is required to use this module. Each exists because it is
 * cheaper here than in the caller:
 *
 *   jsr_create_syntax_error      Node's own spelling is
 *                                node_api_create_syntax_error (NAPI_VERSION>=9)
 *                                and is also provided; prefer it. This alias is
 *                                kept only for existing callers.
 *   jsr_create_uint64            Node has napi_create_int64 but no uint64
 *                                convenience; the BigInt words API is the
 *                                portable alternative.
 *   jsr_has_own_named_property   Node makes you build a napi_value key and call
 *                                napi_has_own_property; this skips the
 *                                allocation.
 *   jsr_is_float                 True iff the value is a Number held in
 *                                floating-point form. This is an ENGINE
 *                                REPRESENTATION question, not an ECMAScript
 *                                one -- `1.0` may answer either way depending
 *                                on how it was produced. Do not use it to mean
 *                                "is not an integer".
 */
NAPI_EXTERN napi_status NAPI_CDECL jsr_create_syntax_error(napi_env env,
                                                           napi_value code,
                                                           napi_value msg,
                                                           napi_value *result);
NAPI_EXTERN napi_status NAPI_CDECL jsr_create_uint64(napi_env env,
                                                     uint64_t value,
                                                     napi_value *result);
NAPI_EXTERN napi_status NAPI_CDECL
jsr_has_own_named_property(napi_env env,
                           napi_value object,
                           const char *utf8name,
                           bool *result);
NAPI_EXTERN napi_status NAPI_CDECL jsr_is_float(napi_env env,
                                                napi_value value,
                                                bool *result);

/*
 * Deprecated `napi_`-namespaced spellings of the four above. Kept so existing
 * callers keep linking; do not use in new code. The bodies are one-line
 * forwarders in cpp/rnqjs_napi_ext.inc, so there is no behavioural difference
 * -- only the name.
 *
 * Define RNQJS_SILENCE_DEPRECATED_NAPI_EXTENSIONS to suppress the warning while
 * migrating. That escape hatch exists so a consumer can upgrade this module
 * without having to fix every call site in the same change.
 */
#if defined(RNQJS_SILENCE_DEPRECATED_NAPI_EXTENSIONS)
#define RNQJS_DEPRECATED_EXT(replacement)
#elif defined(__GNUC__) || defined(__clang__)
#define RNQJS_DEPRECATED_EXT(replacement)                                      \
  __attribute__((deprecated("not node-api; use " replacement " instead")))
#elif defined(_MSC_VER)
#define RNQJS_DEPRECATED_EXT(replacement)                                      \
  __declspec(deprecated("not node-api; use " replacement " instead"))
#else
#define RNQJS_DEPRECATED_EXT(replacement)
#endif

NAPI_EXTERN napi_status NAPI_CDECL napi_create_syntax_error(napi_env env,
                                                            napi_value code,
                                                            napi_value msg,
                                                            napi_value *result)
    RNQJS_DEPRECATED_EXT("node_api_create_syntax_error");
NAPI_EXTERN napi_status NAPI_CDECL napi_create_uint64(napi_env env,
                                                      uint64_t value,
                                                      napi_value *result)
    RNQJS_DEPRECATED_EXT("jsr_create_uint64");
NAPI_EXTERN napi_status NAPI_CDECL
napi_has_own_named_property(napi_env env,
                            napi_value object,
                            const char *utf8name,
                            bool *result)
    RNQJS_DEPRECATED_EXT("jsr_has_own_named_property");
NAPI_EXTERN napi_status NAPI_CDECL napi_is_float(napi_env env,
                                                 napi_value value,
                                                 bool *result)
    RNQJS_DEPRECATED_EXT("jsr_is_float");

EXTERN_C_END

#endif /* RNQJS_NAPI_H */
