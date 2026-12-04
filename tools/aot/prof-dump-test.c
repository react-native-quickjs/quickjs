/*
 * prof-dump-test.c -- JS_AotProfileEnable and JS_AotProfileDump.
 *
 * An app turns the profiler on from its own code (no QJS_AOT_PROFILE_OUT) and
 * writes the profile while it runs. This loads a qjsc bytecode file, runs its
 * hot function, dumps, runs it again and dumps again, then frees the runtime.
 * Checks: each dump is a complete profile naming the hot function; the second
 * counts more ops than the first (the dump does not consume the records); a
 * runtime enabled with no teardown file writes nothing at teardown and frees
 * cleanly (the engine asserts an empty heap).
 *
 *   prof-dump-test <program.bc> <outdir>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "quickjs.h"

static unsigned long long hot_ops(const char *path)
{
    char line[4096];
    unsigned long long ops = 0;
    int header = 0;
    FILE *f = fopen(path, "r");
    if (f == NULL)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        char *p;
        if (strncmp(line, "qjsprof 1 ", 10) == 0)
            header = 1;
        if (line[0] == 'F' && strstr(line, " name=hot ") && (p = strstr(line, " ops=")))
            ops = strtoull(p + 5, NULL, 10);
    }
    fclose(f);
    return header ? ops : 0;
}

static int run(JSContext *ctx, const char *code)
{
    JSValue v = JS_Eval(ctx, code, strlen(code), "<run>", JS_EVAL_TYPE_GLOBAL);
    int ok = !JS_IsException(v);
    JS_FreeValue(ctx, v);
    return ok;
}

int main(int argc, char **argv)
{
    char a[4096], b[4096];
    size_t len;
    uint8_t *buf;
    FILE *f;
    JSRuntime *rt;
    JSContext *ctx;
    JSValue obj;
    unsigned long long n1, n2;

    if (argc != 3)
        return 2;
    snprintf(a, sizeof(a), "%s/first.qjsprof", argv[2]);
    snprintf(b, sizeof(b), "%s/second.qjsprof", argv[2]);
    f = fopen(argv[1], "rb");
    if (f == NULL)
        return 2;
    fseek(f, 0, SEEK_END);
    len = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = malloc(len);
    if (fread(buf, 1, len, f) != len)
        return 2;
    fclose(f);

    rt = JS_NewRuntime();
    if (JS_AotProfileDump(rt, a) != -1) {
        printf("FAIL dump before enable succeeded\n");
        return 1;
    }
    if (JS_AotProfileEnable(rt, NULL) != 0) {
        printf("FAIL enable\n");
        return 1;
    }
    ctx = JS_NewContext(rt);
    /* qjsc's container: "NSBCNGS\0" and a 4-byte format version, then the
       engine's serialised object. */
    if (len > 12 && memcmp(buf, "NSBCNGS", 8) == 0)
        obj = JS_ReadObject(ctx, buf + 12, len - 12, JS_READ_OBJ_BYTECODE);
    else
        obj = JS_ReadObject(ctx, buf, len, JS_READ_OBJ_BYTECODE);
    free(buf);
    if (JS_IsException(obj)) {
        printf("FAIL load\n");
        return 1;
    }
    obj = JS_EvalFunction(ctx, obj);
    if (JS_IsException(obj) || !run(ctx, "for (var i = 0; i < 200; i++) hot(i);")) {
        printf("FAIL run\n");
        return 1;
    }
    JS_FreeValue(ctx, obj);
    if (JS_AotProfileDump(rt, a) != 0 || !run(ctx, "for (var i = 0; i < 200; i++) hot(i);") ||
        JS_AotProfileDump(rt, b) != 0) {
        printf("FAIL dump\n");
        return 1;
    }
    n1 = hot_ops(a);
    n2 = hot_ops(b);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    if (n1 == 0 || n2 <= n1) {
        printf("FAIL ops first=%llu second=%llu\n", n1, n2);
        return 1;
    }
    printf("ok   ops first=%llu second=%llu\n", n1, n2);
    return 0;
}
