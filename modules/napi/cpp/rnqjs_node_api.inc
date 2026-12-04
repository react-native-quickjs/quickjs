/*
 * node_api.h on a host event loop (qjs_napi_host): async work, thread-safe
 * functions, cleanup hooks, module loading and the rest of the surface that
 * Node implements over libuv. The threading itself is the host's; this file
 * keeps Node's semantics on top of it.
 *
 * Included at the end of quickjs-api.c for the env internals.
 */

#include "node_api.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef struct RnqjsHook {
    struct RnqjsHook *next;
    napi_cleanup_hook fun;                 /* a napi_add_env_cleanup_hook hook */
    napi_async_cleanup_hook_handle handle; /* or an async one */
    void *arg;
} RnqjsHook;

struct napi_async_cleanup_hook_handle__ {
    napi_env env;
    napi_async_cleanup_hook hook;
    void *arg;
};

typedef struct RnqjsNodeApi {
    qjs_napi_host *host;
    /* LIFO, as Node runs cleanup hooks. */
    RnqjsHook *hooks;
    struct napi_threadsafe_function__ *tsfns;
    int referencedTsfns;
    char *moduleFileName;
    bool tornDown;
} RnqjsNodeApi;

static RnqjsNodeApi *rnqjs_node_api(napi_env env) {
    return env != NULL ? (RnqjsNodeApi *) env->nodeApi : NULL;
}

/* -------------------------------------------------------------------------
 * Errors raised outside any JavaScript caller
 * ---------------------------------------------------------------------- */

static void rnqjs_print_error(napi_env env, napi_value err) {
    napi_value text = NULL;
    char buf[1024];
    size_t len = 0;
    if (env != NULL && err != NULL && napi_coerce_to_string(env, err, &text) == napi_ok &&
        napi_get_value_string_utf8(env, text, buf, sizeof(buf), &len) == napi_ok)
        fprintf(stderr, "napi_fatal_exception: %.*s\n", (int) len, buf);
    else
        fprintf(stderr, "napi_fatal_exception: (the error cannot be printed)\n");
}

static void rnqjs_fatal_exception(napi_env env, napi_value err) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    if (api != NULL && api->host != NULL && api->host->fatal_exception != NULL) {
        api->host->fatal_exception(api->host->data, env, err);
        return;
    }
    rnqjs_print_error(env, err);
    abort();
}

/* Runs fn on the JS thread with a handle scope open, as Node does for a
 * callback that has no JavaScript caller. An exception it leaves is uncaught. */
static void rnqjs_run_callback(napi_env env, void (*fn)(napi_env env, void *arg), void *arg) {
    napi_handle_scope scope = NULL;
    bool pending = false;
    if (env == NULL || env->context == NULL) return;
    napi_open_handle_scope(env, &scope);
    fn(env, arg);
    if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
        napi_value err = NULL;
        napi_get_and_clear_last_exception(env, &err);
        rnqjs_fatal_exception(env, err);
    }
    napi_close_handle_scope(env, scope);
    rnqjs_drain_deferred_finalizers(env);
}

NAPI_NO_RETURN void NAPI_CDECL napi_fatal_error(const char *location, size_t location_len,
                                                const char *message, size_t message_len) {
    if (location_len == NAPI_AUTO_LENGTH) location_len = location != NULL ? strlen(location) : 0;
    if (message_len == NAPI_AUTO_LENGTH) message_len = message != NULL ? strlen(message) : 0;
    fprintf(stderr, "FATAL ERROR: %.*s %.*s\n", (int) location_len, location ? location : "",
            (int) message_len, message ? message : "");
    fflush(stderr);
    abort();
}

napi_status NAPI_CDECL napi_fatal_exception(napi_env env, napi_value err) {
    CHECK_ARG(env)
    CHECK_ARG(err)
    rnqjs_fatal_exception(env, err);
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Version, loop, module file
 * ---------------------------------------------------------------------- */

napi_status NAPI_CDECL napi_get_node_version(node_api_basic_env env,
                                             const napi_node_version **version) {
    static const napi_node_version node_version = {22, 12, 0, "node"};
    CHECK_ARG(env)
    CHECK_ARG(version)
    *version = &node_version;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_get_uv_event_loop(node_api_basic_env env, struct uv_loop_s **loop) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    CHECK_ARG(env)
    CHECK_ARG(loop)
    if (api == NULL || api->host == NULL || api->host->uv_loop == NULL)
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    *loop = api->host->uv_loop;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL node_api_get_module_file_name(node_api_basic_env env, const char **result) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    CHECK_ARG(env)
    CHECK_ARG(result)
    *result = api != NULL && api->moduleFileName != NULL ? api->moduleFileName : "";
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Async contexts and callback scopes. There are no async hooks to report to,
 * so these only keep the handles valid.
 * ---------------------------------------------------------------------- */

struct napi_async_context__ { int unused; };
struct napi_callback_scope__ { int unused; };

napi_status NAPI_CDECL napi_async_init(napi_env env, napi_value async_resource,
                                       napi_value async_resource_name,
                                       napi_async_context *result) {
    (void) async_resource;
    (void) async_resource_name;
    CHECK_ARG(env)
    CHECK_ARG(result)
    *result = (napi_async_context) calloc(1, sizeof(struct napi_async_context__));
    if (*result == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_async_destroy(napi_env env, napi_async_context async_context) {
    CHECK_ARG(env)
    CHECK_ARG(async_context)
    free(async_context);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_make_callback(napi_env env, napi_async_context async_context,
                                          napi_value recv, napi_value func, size_t argc,
                                          const napi_value *argv, napi_value *result) {
    (void) async_context;
    return napi_call_function(env, recv, func, argc, argv, result);
}

napi_status NAPI_CDECL napi_open_callback_scope(napi_env env, napi_value resource_object,
                                                napi_async_context context,
                                                napi_callback_scope *result) {
    (void) resource_object;
    (void) context;
    CHECK_ARG(env)
    CHECK_ARG(result)
    *result = (napi_callback_scope) calloc(1, sizeof(struct napi_callback_scope__));
    if (*result == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_close_callback_scope(napi_env env, napi_callback_scope scope) {
    CHECK_ARG(env)
    CHECK_ARG(scope)
    free(scope);
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Cleanup hooks
 * ---------------------------------------------------------------------- */

static napi_status rnqjs_push_hook(napi_env env, napi_cleanup_hook fun,
                                   napi_async_cleanup_hook_handle handle, void *arg) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    RnqjsHook *hook;
    if (api == NULL || api->tornDown) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    hook = (RnqjsHook *) calloc(1, sizeof(RnqjsHook));
    if (hook == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    hook->fun = fun;
    hook->handle = handle;
    hook->arg = arg;
    hook->next = api->hooks;
    api->hooks = hook;
    return napi_clear_last_error(env);
}

/* Unlinks the first hook that matches; false when there is none. */
static bool rnqjs_remove_hook(RnqjsNodeApi *api, napi_cleanup_hook fun,
                              napi_async_cleanup_hook_handle handle, void *arg) {
    RnqjsHook **link;
    for (link = &api->hooks; *link != NULL; link = &(*link)->next) {
        RnqjsHook *hook = *link;
        if (hook->fun == fun && hook->handle == handle && hook->arg == arg) {
            *link = hook->next;
            free(hook);
            return true;
        }
    }
    return false;
}

napi_status NAPI_CDECL napi_add_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun,
                                                 void *arg) {
    CHECK_ARG(env)
    CHECK_ARG(fun)
    return rnqjs_push_hook(env, fun, NULL, arg);
}

napi_status NAPI_CDECL napi_remove_env_cleanup_hook(node_api_basic_env env, napi_cleanup_hook fun,
                                                    void *arg) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    CHECK_ARG(env)
    CHECK_ARG(fun)
    if (api != NULL) rnqjs_remove_hook(api, fun, NULL, arg);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_add_async_cleanup_hook(node_api_basic_env env,
                                                   napi_async_cleanup_hook hook, void *arg,
                                                   napi_async_cleanup_hook_handle *remove_handle) {
    napi_async_cleanup_hook_handle handle;
    napi_status status;
    CHECK_ARG(env)
    CHECK_ARG(hook)
    handle = (napi_async_cleanup_hook_handle) calloc(1, sizeof(*handle));
    if (handle == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    handle->env = env;
    handle->hook = hook;
    handle->arg = arg;
    status = rnqjs_push_hook(env, NULL, handle, arg);
    if (status != napi_ok) {
        free(handle);
        return status;
    }
    if (remove_handle != NULL) *remove_handle = handle;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_remove_async_cleanup_hook(napi_async_cleanup_hook_handle remove_handle) {
    RnqjsNodeApi *api;
    if (remove_handle == NULL) return napi_invalid_arg;
    api = rnqjs_node_api(remove_handle->env);
    if (api != NULL) rnqjs_remove_hook(api, NULL, remove_handle, remove_handle->arg);
    free(remove_handle);
    return napi_ok;
}

/* -------------------------------------------------------------------------
 * Async work
 * ---------------------------------------------------------------------- */

struct napi_async_work__ {
    napi_env env;
    napi_async_execute_callback execute;
    napi_async_complete_callback complete;
    void *data;
    napi_status status;
};

static void rnqjs_work_execute(void *work_data) {
    napi_async_work work = (napi_async_work) work_data;
    work->execute(work->env, work->data);
}

static void rnqjs_work_complete_in_scope(napi_env env, void *arg) {
    napi_async_work work = (napi_async_work) arg;
    work->complete(env, work->status, work->data);
}

static void rnqjs_work_complete(void *work_data, napi_status status) {
    napi_async_work work = (napi_async_work) work_data;
    RnqjsNodeApi *api = rnqjs_node_api(work->env);
    if (work->complete == NULL || api == NULL || api->tornDown) return;
    work->status = status;
    rnqjs_run_callback(work->env, rnqjs_work_complete_in_scope, work);
}

napi_status NAPI_CDECL napi_create_async_work(napi_env env, napi_value async_resource,
                                              napi_value async_resource_name,
                                              napi_async_execute_callback execute,
                                              napi_async_complete_callback complete, void *data,
                                              napi_async_work *result) {
    napi_async_work work;
    (void) async_resource;
    (void) async_resource_name;
    CHECK_ARG(env)
    CHECK_ARG(execute)
    CHECK_ARG(result)
    work = (napi_async_work) calloc(1, sizeof(struct napi_async_work__));
    if (work == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    work->env = env;
    work->execute = execute;
    work->complete = complete;
    work->data = data;
    *result = work;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_delete_async_work(napi_env env, napi_async_work work) {
    CHECK_ARG(env)
    CHECK_ARG(work)
    free(work);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_queue_async_work(node_api_basic_env env, napi_async_work work) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    CHECK_ARG(env)
    CHECK_ARG(work)
    if (api == NULL || api->host == NULL || api->host->post_work == NULL || api->tornDown)
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    api->host->post_work(api->host->data, work, rnqjs_work_execute, rnqjs_work_complete);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_cancel_async_work(node_api_basic_env env, napi_async_work work) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    CHECK_ARG(env)
    CHECK_ARG(work)
    if (api == NULL || api->host == NULL || api->host->cancel_work == NULL ||
        !api->host->cancel_work(api->host->data, work))
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Thread-safe functions
 *
 * Calls queue under the function's lock from any thread; one task on the JS
 * thread drains the queue. The function is finalized on the JS thread once
 * every thread released it or one aborted it, or when the env is torn down.
 * Its memory outlives the finalizer while a drain task is still on its way.
 * ---------------------------------------------------------------------- */

struct napi_threadsafe_function__ {
    napi_env env;
    struct napi_threadsafe_function__ *next; /* the env's list, JS thread only */
    napi_ref func;
    void *context;
    napi_threadsafe_function_call_js call_js;
    void *finalize_data;
    napi_finalize finalize_cb;

    js_mutex_t lock;
    js_cond_t space; /* signalled when the queue shrinks or the function closes */
    void **queue;
    size_t head, size, capacity;
    size_t max_queue_size; /* 0: unlimited */
    size_t thread_count;
    bool closing;   /* no more calls: released to zero, aborted or torn down */
    bool aborted;
    bool finalized; /* the finalizer ran; only the memory is left */
    int tasks;      /* drain tasks posted and not yet run */
    bool referenced;
};

static void rnqjs_tsfn_set_referenced(napi_threadsafe_function tsfn, bool referenced) {
    RnqjsNodeApi *api = rnqjs_node_api(tsfn->env);
    if (tsfn->referenced == referenced || api == NULL) return;
    tsfn->referenced = referenced;
    if (referenced) {
        if (api->referencedTsfns++ == 0 && api->host != NULL && api->host->ref_loop != NULL)
            api->host->ref_loop(api->host->data);
    } else {
        if (--api->referencedTsfns == 0 && api->host != NULL && api->host->unref_loop != NULL)
            api->host->unref_loop(api->host->data);
    }
}

static bool rnqjs_tsfn_push(napi_threadsafe_function tsfn, void *data) {
    if (tsfn->size == tsfn->capacity) {
        size_t capacity = tsfn->capacity ? tsfn->capacity * 2 : 16, i;
        void **queue = (void **) malloc(capacity * sizeof(void *));
        if (queue == NULL) return false;
        for (i = 0; i < tsfn->size; i++)
            queue[i] = tsfn->queue[(tsfn->head + i) % tsfn->capacity];
        free(tsfn->queue);
        tsfn->queue = queue;
        tsfn->head = 0;
        tsfn->capacity = capacity;
    }
    tsfn->queue[(tsfn->head + tsfn->size) % tsfn->capacity] = data;
    tsfn->size++;
    return true;
}

static bool rnqjs_tsfn_pop(napi_threadsafe_function tsfn, void **data) {
    if (tsfn->size == 0) return false;
    *data = tsfn->queue[tsfn->head];
    tsfn->head = (tsfn->head + 1) % tsfn->capacity;
    tsfn->size--;
    return true;
}

static void rnqjs_tsfn_free(napi_threadsafe_function tsfn) {
    js_mutex_destroy(&tsfn->lock);
    js_cond_destroy(&tsfn->space);
    free(tsfn->queue);
    free(tsfn);
}

typedef struct RnqjsTsfnCall {
    napi_threadsafe_function tsfn;
    void *data;
} RnqjsTsfnCall;

static void rnqjs_tsfn_call_in_scope(napi_env env, void *arg) {
    RnqjsTsfnCall *call = (RnqjsTsfnCall *) arg;
    napi_threadsafe_function tsfn = call->tsfn;
    napi_value js_cb = NULL;
    if (tsfn->func != NULL) napi_get_reference_value(env, tsfn->func, &js_cb);
    if (tsfn->call_js != NULL) {
        tsfn->call_js(env, js_cb, tsfn->context, call->data);
    } else if (js_cb != NULL) {
        napi_value undefined = NULL, ignored = NULL;
        napi_get_undefined(env, &undefined);
        napi_call_function(env, undefined, js_cb, 0, NULL, &ignored);
    }
}

static void rnqjs_tsfn_finalize_in_scope(napi_env env, void *arg) {
    napi_threadsafe_function tsfn = (napi_threadsafe_function) arg;
    if (tsfn->finalize_cb != NULL) tsfn->finalize_cb(env, tsfn->finalize_data, tsfn->context);
}

/* JS thread. Hands the items still queued to call_js with a NULL env so their
 * data can be freed, runs the finalizer and unlinks the function from its env. */
static void rnqjs_tsfn_finalize(napi_threadsafe_function tsfn) {
    napi_env env = tsfn->env;
    RnqjsNodeApi *api = rnqjs_node_api(env);
    napi_threadsafe_function *link;
    void *data;
    bool free_now;

    js_mutex_lock(&tsfn->lock);
    tsfn->closing = true;
    js_cond_broadcast(&tsfn->space);
    js_mutex_unlock(&tsfn->lock);

    for (;;) {
        bool have;
        js_mutex_lock(&tsfn->lock);
        have = rnqjs_tsfn_pop(tsfn, &data);
        js_mutex_unlock(&tsfn->lock);
        if (!have) break;
        if (tsfn->call_js != NULL) tsfn->call_js(NULL, NULL, tsfn->context, data);
    }

    rnqjs_run_callback(env, rnqjs_tsfn_finalize_in_scope, tsfn);
    if (tsfn->func != NULL && env->context != NULL) napi_delete_reference(env, tsfn->func);
    tsfn->func = NULL;
    rnqjs_tsfn_set_referenced(tsfn, false);
    if (api != NULL)
        for (link = &api->tsfns; *link != NULL; link = &(*link)->next)
            if (*link == tsfn) {
                *link = tsfn->next;
                break;
            }

    js_mutex_lock(&tsfn->lock);
    tsfn->finalized = true;
    free_now = tsfn->tasks == 0;
    js_mutex_unlock(&tsfn->lock);
    if (free_now) rnqjs_tsfn_free(tsfn);
}

/* JS thread: the drain task. */
static void rnqjs_tsfn_dispatch(void *task_data) {
    napi_threadsafe_function tsfn = (napi_threadsafe_function) task_data;
    RnqjsNodeApi *api = rnqjs_node_api(tsfn->env);
    bool finalize = false, free_now = false;

    for (;;) {
        RnqjsTsfnCall call;
        bool have;
        js_mutex_lock(&tsfn->lock);
        have = !tsfn->finalized && !tsfn->aborted && rnqjs_tsfn_pop(tsfn, &call.data);
        if (have) js_cond_signal(&tsfn->space);
        js_mutex_unlock(&tsfn->lock);
        if (!have || api == NULL || api->tornDown) break;
        call.tsfn = tsfn;
        rnqjs_run_callback(tsfn->env, rnqjs_tsfn_call_in_scope, &call);
    }

    js_mutex_lock(&tsfn->lock);
    tsfn->tasks--;
    if (tsfn->finalized)
        free_now = tsfn->tasks == 0;
    else
        finalize = tsfn->closing && (tsfn->aborted || tsfn->size == 0);
    js_mutex_unlock(&tsfn->lock);

    if (free_now)
        rnqjs_tsfn_free(tsfn);
    else if (finalize && api != NULL && !api->tornDown)
        rnqjs_tsfn_finalize(tsfn);
}

/* Called with the lock held. */
static bool rnqjs_tsfn_post_locked(napi_threadsafe_function tsfn) {
    RnqjsNodeApi *api = rnqjs_node_api(tsfn->env);
    if (api == NULL || api->host == NULL || api->host->post_task == NULL) return false;
    tsfn->tasks++;
    api->host->post_task(api->host->data, tsfn, rnqjs_tsfn_dispatch);
    return true;
}

napi_status NAPI_CDECL napi_create_threadsafe_function(
        napi_env env, napi_value func, napi_value async_resource,
        napi_value async_resource_name, size_t max_queue_size, size_t initial_thread_count,
        void *thread_finalize_data, napi_finalize thread_finalize_cb, void *context,
        napi_threadsafe_function_call_js call_js_cb, napi_threadsafe_function *result) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    napi_threadsafe_function tsfn;
    (void) async_resource;
    (void) async_resource_name;
    CHECK_ARG(env)
    CHECK_ARG(result)
    if (initial_thread_count == 0) return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    if (func == NULL && call_js_cb == NULL)
        return napi_set_last_error(env, napi_invalid_arg, NULL, 0, NULL);
    if (func != NULL) {
        napi_valuetype type;
        napi_status status = napi_typeof(env, func, &type);
        if (status != napi_ok) return status;
        if (type != napi_function) return napi_set_last_error(env, napi_function_expected, NULL, 0, NULL);
    }
    if (api == NULL || api->host == NULL || api->host->post_task == NULL || api->tornDown)
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);

    tsfn = (napi_threadsafe_function) calloc(1, sizeof(struct napi_threadsafe_function__));
    if (tsfn == NULL) return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    if (func != NULL && napi_create_reference(env, func, 1, &tsfn->func) != napi_ok) {
        free(tsfn);
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    }
    tsfn->env = env;
    tsfn->context = context;
    tsfn->call_js = call_js_cb;
    tsfn->finalize_data = thread_finalize_data;
    tsfn->finalize_cb = thread_finalize_cb;
    tsfn->max_queue_size = max_queue_size;
    tsfn->thread_count = initial_thread_count;
    js_mutex_init(&tsfn->lock);
    js_cond_init(&tsfn->space);
    tsfn->next = api->tsfns;
    api->tsfns = tsfn;
    rnqjs_tsfn_set_referenced(tsfn, true);
    *result = tsfn;
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_get_threadsafe_function_context(napi_threadsafe_function func,
                                                           void **result) {
    if (func == NULL || result == NULL) return napi_invalid_arg;
    *result = func->context;
    return napi_ok;
}

napi_status NAPI_CDECL napi_call_threadsafe_function(napi_threadsafe_function func, void *data,
                                                    napi_threadsafe_function_call_mode is_blocking) {
    napi_status status = napi_ok;
    if (func == NULL) return napi_invalid_arg;
    js_mutex_lock(&func->lock);
    while (!func->closing && func->max_queue_size > 0 && func->size >= func->max_queue_size) {
        if (is_blocking == napi_tsfn_nonblocking) {
            js_mutex_unlock(&func->lock);
            return napi_queue_full;
        }
        js_cond_wait(&func->space, &func->lock);
    }
    if (func->closing) {
        status = napi_closing;
    } else if (!rnqjs_tsfn_push(func, data)) {
        status = napi_generic_failure;
    } else if (func->size == 1 && !rnqjs_tsfn_post_locked(func)) {
        status = napi_generic_failure;
    }
    js_mutex_unlock(&func->lock);
    return status;
}

napi_status NAPI_CDECL napi_acquire_threadsafe_function(napi_threadsafe_function func) {
    napi_status status = napi_ok;
    if (func == NULL) return napi_invalid_arg;
    js_mutex_lock(&func->lock);
    if (func->closing)
        status = napi_closing;
    else
        func->thread_count++;
    js_mutex_unlock(&func->lock);
    return status;
}

napi_status NAPI_CDECL napi_release_threadsafe_function(napi_threadsafe_function func,
                                                       napi_threadsafe_function_release_mode mode) {
    napi_status status = napi_ok;
    if (func == NULL) return napi_invalid_arg;
    js_mutex_lock(&func->lock);
    if (func->thread_count == 0) {
        status = napi_invalid_arg;
    } else {
        bool was_closing = func->closing;
        func->thread_count--;
        if (mode == napi_tsfn_abort) {
            func->aborted = true;
            func->closing = true;
        }
        if (func->thread_count == 0) func->closing = true;
        if (func->closing && !was_closing) {
            js_cond_broadcast(&func->space);
            /* The drain task finalizes; post one unless it is already on its way. */
            if (func->size == 0 || func->aborted) rnqjs_tsfn_post_locked(func);
        }
    }
    js_mutex_unlock(&func->lock);
    return status;
}

napi_status NAPI_CDECL napi_unref_threadsafe_function(node_api_basic_env env,
                                                     napi_threadsafe_function func) {
    CHECK_ARG(env)
    CHECK_ARG(func)
    rnqjs_tsfn_set_referenced(func, false);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL napi_ref_threadsafe_function(node_api_basic_env env,
                                                   napi_threadsafe_function func) {
    CHECK_ARG(env)
    CHECK_ARG(func)
    if (!func->finalized) rnqjs_tsfn_set_referenced(func, true);
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Addon loading
 * ---------------------------------------------------------------------- */

static const napi_module *rnqjs_last_registered_module;

void NAPI_CDECL napi_module_register(napi_module *mod) {
    rnqjs_last_registered_module = mod;
}

const struct napi_module *NAPI_CDECL qjs_napi_get_last_registered_module(void) {
    return rnqjs_last_registered_module;
}

typedef napi_value(NAPI_CDECL *RnqjsInitFunc)(napi_env env, napi_value exports);

static napi_status rnqjs_load_failed(napi_env env, const char *path, const char *reason) {
    char message[1024];
    snprintf(message, sizeof(message), "Failed to load module '%s': %s", path, reason);
    napi_throw_error(env, NULL, message);
    return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
}

napi_status NAPI_CDECL qjs_napi_load_module(napi_env env, const char *path, napi_value *result) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    RnqjsInitFunc init = NULL;
    napi_value exports = NULL, returned = NULL;
    napi_valuetype type = napi_undefined;
    char *file_name;
    size_t path_len;
    CHECK_ARG(env)
    CHECK_ARG(path)
    CHECK_ARG(result)

    rnqjs_last_registered_module = NULL;
#ifdef _WIN32
    {
        wchar_t *wide;
        int count = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
        HMODULE library;
        if (count <= 0) return rnqjs_load_failed(env, path, "the path is not UTF-8");
        wide = (wchar_t *) malloc((size_t) count * sizeof(wchar_t));
        if (wide == NULL) return rnqjs_load_failed(env, path, "out of memory");
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, count);
        /* An addon that ships a sibling DLL finds it next to itself. */
        library = LoadLibraryExW(wide, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        free(wide);
        if (library == NULL) {
            char reason[512];
            DWORD error = GetLastError();
            if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0,
                               reason, sizeof(reason), NULL) == 0)
                snprintf(reason, sizeof(reason), "error %lu", (unsigned long) error);
            return rnqjs_load_failed(env, path, reason);
        }
        init = (RnqjsInitFunc) (void *) GetProcAddress(library, "napi_register_module_v1");
    }
#else
    {
        void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (library == NULL) {
            const char *reason = dlerror();
            return rnqjs_load_failed(env, path, reason != NULL ? reason : "dlopen failed");
        }
        init = (RnqjsInitFunc) dlsym(library, "napi_register_module_v1");
    }
#endif
    /* The library is never unloaded, as in Node. */
    if (init == NULL && rnqjs_last_registered_module != NULL)
        init = (RnqjsInitFunc) rnqjs_last_registered_module->nm_register_func;
    if (init == NULL) return rnqjs_load_failed(env, path, "it is not a Node-API module");

    /* node_api_get_module_file_name returns a file URL, as in Node. */
    path_len = strlen(path);
    file_name = (char *) malloc(path_len + 9);
    if (file_name != NULL && api != NULL) {
#ifdef _WIN32
        size_t i;
        memcpy(file_name, "file:///", 8);
        memcpy(file_name + 8, path, path_len + 1);
        for (i = 8; file_name[i] != 0; i++)
            if (file_name[i] == '\\') file_name[i] = '/';
#else
        memcpy(file_name, "file://", 7);
        memcpy(file_name + 7, path, path_len + 1);
#endif
        free(api->moduleFileName);
        api->moduleFileName = file_name;
    } else {
        free(file_name);
    }

    if (napi_create_object(env, &exports) != napi_ok)
        return napi_set_last_error(env, napi_generic_failure, NULL, 0, NULL);
    returned = init(env, exports);
    {
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending)
            return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    if (returned != NULL && napi_typeof(env, returned, &type) == napi_ok && type != napi_undefined)
        exports = returned;
    *result = exports;
    rnqjs_drain_deferred_finalizers(env);
    return napi_clear_last_error(env);
}

napi_status NAPI_CDECL qjs_napi_run_deferred_finalizers(napi_env env) {
    CHECK_ARG(env)
    rnqjs_drain_deferred_finalizers(env);
    return napi_clear_last_error(env);
}

/* -------------------------------------------------------------------------
 * Env lifecycle
 * ---------------------------------------------------------------------- */

static bool rnqjs_node_api_attach(napi_env env, qjs_napi_host *host) {
    RnqjsNodeApi *api = (RnqjsNodeApi *) calloc(1, sizeof(RnqjsNodeApi));
    if (api == NULL) return false;
    api->host = host;
    env->nodeApi = api;
    return true;
}

/* Start of qjs_free_napi_env: the cleanup hooks (LIFO), then every thread-safe
 * function still alive, while the context can still run them. */
static void rnqjs_node_api_teardown(napi_env env) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    if (api == NULL || api->tornDown) return;
    while (api->hooks != NULL) {
        RnqjsHook *hook = api->hooks;
        api->hooks = hook->next;
        if (hook->handle != NULL)
            /* The hook calls napi_remove_async_cleanup_hook, which frees the handle. */
            hook->handle->hook(hook->handle, hook->arg);
        else
            hook->fun(hook->arg);
        free(hook);
    }
    while (api->tsfns != NULL) rnqjs_tsfn_finalize(api->tsfns);
    api->tornDown = true;
}

/* With the env's memory. */
static void rnqjs_node_api_free(napi_env env) {
    RnqjsNodeApi *api = rnqjs_node_api(env);
    if (api == NULL) return;
    free(api->moduleFileName);
    free(api);
    env->nodeApi = NULL;
}

/* -------------------------------------------------------------------------
 * Buffers over an existing ArrayBuffer: a Uint8Array view, which is what a
 * Buffer is in Node, sharing the ArrayBuffer's memory.
 * ---------------------------------------------------------------------- */

napi_status NAPI_CDECL node_api_create_buffer_from_arraybuffer(napi_env env, napi_value arraybuffer,
                                                               size_t byte_offset,
                                                               size_t byte_length,
                                                               napi_value *result) {
    JSValue args[3], view;
    size_t ab_length = 0;
    CHECK_ARG(env)
    CHECK_ARG(arraybuffer)
    CHECK_ARG(result)
    args[0] = *((JSValue *) arraybuffer);
    if (!JS_IsArrayBuffer(args[0]))
        return napi_set_last_error(env, napi_arraybuffer_expected, NULL, 0, NULL);
    JS_GetArrayBuffer(env->context, &ab_length, args[0]);
    if (byte_offset > ab_length || byte_length > ab_length - byte_offset) {
        napi_throw_range_error(env, "ERR_OUT_OF_RANGE", "The byte offset + length is out of range");
        return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    }
    args[1] = JS_NewInt64(env->context, (int64_t) byte_offset);
    args[2] = JS_NewInt64(env->context, (int64_t) byte_length);
    view = JS_NewTypedArray(env->context, 3, args, JS_TYPED_ARRAY_UINT8);
    if (JS_IsException(view)) return napi_set_last_error(env, napi_pending_exception, NULL, 0, NULL);
    return CreateScopedResult(env, view, result);
}
