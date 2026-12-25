/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 *
 * codefit: how much of the code the engine's compiler left behind
 * (JS_WriteJITCode) still belongs to a bundle.
 *
 *   codefit <app.code> <bundle.bc>
 *
 * A function keeps its code as long as its bytecode is the same, which is what
 * the engine checks when the app runs. This makes the same comparison with the
 * engine's own functions, so it needs the engine as one piece: the file is not
 * read by anything outside of it. It runs on the build machine, for code of any
 * processor. Prints one line:
 *
 *   functions <with code> fit <of them in the bundle> bytes <of code> fit <bytes> other <functions outside the bundle>
 *
 * `other` counts functions of scripts that are not in this bundle: code the app
 * makes from text while it runs, and that of a second bundle.
 */
#include "quickjs.c"

static uint8_t *fit_read(const char *name, size_t *size) {
  FILE *f = fopen(name, "rb");
  uint8_t *p = NULL;
  long n;

  if (f != NULL && fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) >= 0 &&
      fseek(f, 0, SEEK_SET) == 0 && (p = malloc((size_t)n + 1)) != NULL &&
      fread(p, 1, (size_t)n, f) != (size_t)n) {
    free(p);
    p = NULL;
  }
  if (p != NULL) *size = (size_t)n;
  if (f != NULL) fclose(f);
  return p;
}

typedef struct {
  const JSJitImage *image;
  JSContext *ctx;
  uint8_t *in; /* by node: its script is in the bundle */
  uint8_t *same;
} Fit;

static void fit_mark(Fit *t, uint32_t no, JSFunctionBytecode *b) {
  const JSImNode *n = &t->image->node[no];
  uint32_t i;
  JSImSig s;

  t->in[no] = 1;
  if (b != NULL && n->npiece != 0 && n->sig != 0 &&
      n->sig <= t->image->h->nsig) {
    im_sig(t->ctx, b, &s);
    t->same[no] = memcmp(s.d, t->image->sig[n->sig - 1].d, sizeof(s.d)) == 0;
  }
  for (i = 0; i < n->n; i++) {
    uint32_t key = t->image->node[n->first + i].key;
    JSFunctionBytecode *c = NULL;

    if (b != NULL && key < (uint32_t)b->cpool_count &&
        JS_VALUE_GET_TAG(b->cpool[key]) == JS_TAG_FUNCTION_BYTECODE)
      c = JS_VALUE_GET_PTR(b->cpool[key]);
    fit_mark(t, n->first + i, c);
  }
}

int main(int argc, char **argv) {
  size_t ncode, nbc;
  uint8_t *code, *bc;
  const JSImHead *h;
  JSJitImage M = {0};
  Fit t = {0};
  JSRuntime *rt;
  JSValue v;
  JSFunctionBytecode *b;
  uint32_t i, j, key, have = 0, fit = 0, other = 0;
  uint64_t bytes = 0, fit_bytes = 0;

  if (argc != 3) {
    fprintf(stderr, "usage: codefit <app.code> <bundle.bc>\n");
    return 2;
  }
  if ((code = fit_read(argv[1], &ncode)) == NULL ||
      (bc = fit_read(argv[2], &nbc)) == NULL) {
    fprintf(stderr, "codefit: cannot read the files\n");
    return 1;
  }
  h = (const JSImHead *)code;
  if (ncode < sizeof(*h) || memcmp(h->magic, IM_MAGIC, 8) != 0 ||
      h->code_off > ncode || im_head_size(h) + h->nrec > h->code_off) {
    fprintf(stderr, "codefit: %s holds no code\n", argv[1]);
    return 1;
  }
  M.file = code;
  if (!im_parts(&M)) {
    fprintf(stderr, "codefit: %s is damaged\n", argv[1]);
    return 1;
  }
  rt = JS_NewRuntime();
  t.ctx = JS_NewContext(rt);
  t.image = &M;
  t.in = calloc(h->nnode + 1, 1);
  t.same = calloc(h->nnode + 1, 1);
  /* the bundle's container: src/bytecode/QuickJSBytecode.h */
  if (nbc < 12 || memcmp(bc, "NSBCNGS", 8) != 0) {
    fprintf(stderr, "codefit: %s is not a bytecode bundle\n", argv[2]);
    return 1;
  }
  v = JS_ReadObject(t.ctx, bc + 12, nbc - 12, JS_READ_OBJ_BYTECODE);
  if (JS_VALUE_GET_TAG(v) != JS_TAG_FUNCTION_BYTECODE) {
    fprintf(stderr, "codefit: %s was not written by this engine's compiler\n",
            argv[2]);
    return 1;
  }
  b = JS_VALUE_GET_PTR(v);
  key = im_root_key(rt, b);
  for (i = 0; i < h->nroot && M.node[i].key != key; i++)
    ;
  if (i < h->nroot) fit_mark(&t, i, b);
  for (i = 0; i < h->nnode; i++) {
    const JSImNode *n = &M.node[i];
    uint64_t size = 0;

    if (n->npiece == 0) continue;
    for (j = 0; j < n->npiece; j++) size += M.piece[n->piece + j].code_len;
    have++;
    bytes += size;
    if (t.same[i]) {
      fit++;
      fit_bytes += size;
    } else if (!t.in[i]) {
      other++;
    }
  }
  printf("functions %u fit %u bytes %llu fit %llu other %u\n", have, fit,
         (unsigned long long)bytes, (unsigned long long)fit_bytes, other);
  return 0;
}
