/* region.c fragment at file scope, before rg_call: the array builtins that call a function per element (every, some, forEach, reduce) with a function literal the root makes
   just for that call (`arr.every(function (x) { return x >= limit; })`).

   The closure is never made: the builtin's loop runs in the region over a plain dense array, the callback's body expanded in it (an instance of its own, every call of
   one function being the same code), and the variables it captures are the root's variable slots, which live in the frame's variable area where a closure would see
   them. The callback may read anything but run no code and write nothing except an int into a captured slot, so the array cannot change under the loop and a
   reference the loop borrows stays valid.

   Anything the loop does not handle -- a guard of the callback body, an interrupt poll -- continues in the engine: the closure is made then (the variable slots are in
   the frame already), and the engine's own loop of the builtin resumes at the element being run (qjs_aot_array_cb_resume / qjs_aot_array_reduce_resume). That is exact
   because an exit of the callback body can only come before the body's first store (a store makes every later exit a generation failure, the poisoned stub). Before the
   loop starts a guard that fails leaves for the generic body at the method read, before any effect.

   QJS_AOT_REGION_NOARRCB=1 turns it off. */

static int rg_cb_off(void) { return getenv("QJS_AOT_REGION_NOARRCB") != NULL; }

typedef struct RCbPlan {
  int callidx;                  /* the call_method instruction that takes the closure */
  const JSAotGenFunc *cg;       /* the callback */
  int cpool;                    /* the pool index the closure is made from */
  int special, reduce, hasinit, meth;
} RCbPlan;

/* The builtin method names, in the order of RCtx.cbmeth's bits: the name, the prelude's cache of the engine's function, its `which`, and whether the magic tells the family apart */
static const struct { const char *name; const char *cache; int which; int special; int reduce; } rg_cb_meths[] = {
  { "every", "e_arrevery_fn", 3, 0, 0 }, { "some", "e_arrevery_fn", 3, 1, 0 }, { "forEach", "e_arrevery_fn", 3, 2, 0 }, { "reduce", "e_arrreduce_fn", 4, 0, 1 },
};
#define RG_NCBMETH 4

static int rg_cb_meth_of(const char *m) {
  int k;
  for (k = 0; k < RG_NCBMETH; k++) if (strcmp(rg_cb_meths[k].name, m) == 0) return k;
  return -1;
}

/* The ops an expanded callback may use: moves and constants, arithmetic, comparison, branches, returns, the parameters and the captured variables. None runs code or touches an object. */
static int rg_cb_op_ok(int rop) {
  switch (rop) {
    case ROP_get_arg: case ROP_get_arg2: case ROP_get_var_ref: case ROP_load_const: case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32: case ROP_load_undefined: case ROP_load_null:
    case ROP_load_true: case ROP_load_false: case ROP_move: case ROP_move_s: case ROP_move_xfer: case ROP_unary: case ROP_binary: case ROP_binary_imm: case ROP_binary_imm_s:
    case ROP_binary_cpool: case ROP_add_imm_s: case ROP_sub_imm_s: case ROP_compare: case ROP_branch: case ROP_branch_s: case ROP_branch_if: case ROP_branch_if_not:
    case ROP_branch_cmp_reg_reg: case ROP_branch_cmp_reg_reg_s: case ROP_return: case ROP_return_undefined:
    case ROP_mul: case ROP_add: case ROP_sub: case ROP_bitand: case ROP_bitor: case ROP_bitxor: case ROP_shl: case ROP_sar: case ROP_shr:
    case ROP_lt: case ROP_lte: case ROP_gt: case ROP_gte: case ROP_eq: case ROP_neq: case ROP_strict_eq: case ROP_strict_neq: case ROP_not: case ROP_inc: case ROP_dec: case ROP_neg:
    case ROP_add_imm_self_s: case ROP_sub_imm_self_s: case ROP_mul_add: case ROP_mul_sub: case ROP_add_mul: case ROP_sub_mul:
      return 1;
    default:
      return 0;
  }
}

/* Whether the callback may be expanded in the builtin's loop: a plain function of at most `maxargs` parameters that reads whatever it likes, runs no code, writes nothing but
   an int to a captured variable slot of the root, has no loop of its own, and whose captured variables are all variables of the creating function (root slots below `nvars`). */
static int rg_cb_body_ok(const JSAotGenFunc *g, int nvars, int maxargs, int *nstores) {
  Q2Func q;
  int k, ok = 1;
  *nstores = 0;
  if (g == NULL || g->func_kind != 0 || g->ctl_count != 0 || g->light_var_count != 0 || g->arg_count > maxargs) return 0;
  for (k = 0; k < g->closure_count; k++)
    if (g->closure_type == NULL || g->closure_idx == NULL || g->closure_type[k] != 0 || (int)g->closure_idx[k] >= nvars) return 0;
  if (q2_build(g, &q) < 0 || !q.ok) { q2_free(&q); return 0; }
  if (rg_has_loop(&q)) ok = 0;
  for (k = 0; k < q.ninsns && ok; k++) {
    const Q2Insn *x = &q.insns[k];
    char nm[64];
    e_rop_name((uint16_t)x->rop, nm, sizeof(nm));
    if (x->rop == ROP_put_var_ref) { (*nstores)++; continue; }
    if (rg_cb_op_ok(x->rop) && x->rop != ROP_get_arg && x->rop != ROP_get_arg2 && x->rop != ROP_get_var_ref && x->rop != ROP_move && x->rop != ROP_move_s && x->rop != ROP_move_xfer) {
      /* an operation on anything but ints and booleans could run user code (valueOf) or allocate: the profile must have seen only those */
      int u;
      for (u = 0; u < x->nuse; u++) {
        uint32_t pt = q.values[x->use[u]].ptypes;
        if (pt != 0 && (pt & ~(Q2_T_INT32 | Q2_T_BOOL)) != 0) { ok = 0; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: array callback line %d: an operand of %s is not int in the profile\n", g->line, nm); }
      }
    }
    if (!rg_cb_op_ok(x->rop)) {
      if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: array callback line %d: %s is not allowed in an expanded callback\n", g->line, nm);
      ok = 0;
    }
  }
  q2_free(&q);
  return ok;
}

/* The captured variables the callback writes go back to the frame's variable area from the locals that held them in the loop. */
static void rg_cb_flush(const RCtx *c, int bi, const JSAotGenFunc *cg, FILE *o) {
  int k;
  for (k = 0; k < 64 && k < cg->closure_count; k++)
    if (c->cb[bi].hput >> k & 1) fprintf(o, "      q2_var_buf(f)[%d] = cbv_%d_%d;\n", (int)cg->closure_idx[k], bi, k);
}

/* The plan for the closure value `cdv` of the root: it is made by a make_closure of a function the unit has, used once, as the callback argument of a call to every / some /
   forEach (one argument) or reduce (one or two) on a method read the region defers, the callback fits rg_cb_body_ok, the root has the variable area its captures name. */
#define CBW(l) do { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: array callback plan refused at region_fn_arrcb.inc:%d\n", (l)); } while (0)
static int rg_cb_plan(RCtx *c, RInst *I, int ii, int cdv, RCbPlan *P) {
  const Q2Func *fn = &I->q;
  const Q2Insn *mk;
  int k, a, uses = 0, ci = -1, ns;
  static const uint8_t zero[16];
  char hex[33];
  if (ii != 0 || !rg_trust_on() || rg_cb_off() || I->g == NULL || I->ctlb != NULL || (int32_t)cdv < 0 || cdv >= fn->nvalues || fn->values[cdv].insn < 0) { CBW(__LINE__); return 0; }
  mk = &fn->insns[fn->values[cdv].insn];
  if (mk->rop != ROP_make_closure) { CBW(__LINE__); return 0; }
  for (a = 0; a < mk->narg && mk->arg[a].kind != 'c'; a++) {}
  if (a >= mk->narg || I->g->cpool_fn == NULL || mk->arg[a].val < 0 || mk->arg[a].val >= I->g->cpool_count) { CBW(__LINE__); return 0; }
  if (memcmp(I->g->cpool_fn[mk->arg[a].val], zero, 16) == 0) { CBW(__LINE__); return 0; }
  for (k = 0; k < 16; k++) snprintf(hex + 2 * k, 3, "%02x", I->g->cpool_fn[mk->arg[a].val][k]);
  P->cpool = (int)mk->arg[a].val;
  P->cg = qjs_aot_unit_func(hex);
  /* every use of the value */
  for (k = 0; k < fn->ninsns; k++) {
    const Q2Insn *x = &fn->insns[k];
    int u, w, hit = 0;
    for (u = 0; u < x->nuse; u++) if (x->use[u] == (Q2ValueId)cdv) hit++;
    for (w = 0; w < x->win_n && x->win_val != NULL; w++) if (x->win_val[w] == (Q2ValueId)cdv) hit++;
    for (u = 0; u < x->nredef; u++) if (x->redef_val[u] == (Q2ValueId)cdv) hit++;
    if (hit) { uses += hit; ci = k; }
  }
  {
    int b, s, j;
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      for (s = 0; s < B->nsucc; s++) for (j = 0; j < B->nedge_args[s]; j++) if (B->edge_arg[s][j] == (Q2ValueId)cdv) uses++;
    }
  }
  if (uses != 1 || ci < 0) { CBW(__LINE__); return 0; }
  {
    const Q2Insn *cl = &fn->insns[ci];
    int callee, m;
    if (cl->rop != ROP_call_method || cl->nuse < 2 || cl->ndef < 1 || cl->win_val == NULL || cl->win_n < 1 || cl->win_val[0] != (Q2ValueId)cdv) { CBW(__LINE__); return 0; }
    callee = rg_base(fn, (Q2ValueId)cl->use[0]);
    if (callee < 0 || callee >= fn->nvalues || I->mname == NULL || I->mname[callee][0] == 0) { CBW(__LINE__); return 0; }
    m = rg_cb_meth_of(I->mname[callee]);
    if (m < 0) { CBW(__LINE__); return 0; }
    if (rg_cb_meths[m].reduce ? (cl->win_n < 1 || cl->win_n > 2) : cl->win_n != 1) { CBW(__LINE__); return 0; }
    if ((int32_t)cl->def[0] < 0 || cl->def[0] >= (Q2ValueId)fn->nvalues || fn->values[cl->def[0]].reg < 0 || fn->values[cl->def[0]].reg >= 256) { CBW(__LINE__); return 0; }
    if (rg_cold(I, cl)) { CBW(__LINE__); return 0; }
    P->callidx = ci;
    P->meth = m;
    P->special = rg_cb_meths[m].special;
    P->reduce = rg_cb_meths[m].reduce;
    P->hasinit = P->reduce && cl->win_n == 2;
  }
  if (!rg_cb_body_ok(P->cg, I->g->light_var_count, P->reduce ? 4 : 3, &ns)) { CBW(__LINE__); return 0; }
  if (P->cg->closure_count > 0 && I->g->light_var_count <= 0) { CBW(__LINE__); return 0; }
  return 1;
}

/* `arr.every(cb)` and the like, as above. `call` is the call_method; the closure value was not made (rg_cb_plan was true at the make_closure, with the same answer here). */
static int rg_arrcb(RCtx *c, int ii, const Q2Insn *call, int exit_pc, char (*rootcur)[40], const Q2Func *root) {
  RInst *I = c->in[ii];
  RCbPlan P;
  int bi, ci, a, recv = (int)call->use[1], dst = (int)call->def[0], gi, na;
  const Q2Func *fn = &I->q;
  FILE *o = c->o;
  RInst *J;
  struct RCb *B;
  char xl0[32], arr_[48];
  if (!rg_cb_plan(c, I, ii, (int)call->win_val[0], &P) || P.callidx != (int)(call - fn->insns)) return rg_fail(c, "pc %d: an array builtin's callback that the region does not expand", call->pc);
  for (bi = 0; bi < c->ncb && !(c->cb[bi].inst == ii && c->cb[bi].pc == call->pc); bi++) {}
  if (bi == c->ncb) {
    if (c->ncb >= 8) return rg_fail(c, "pc %d: too many array builtin loops in one region", call->pc);
    memset(&c->cb[bi], 0, sizeof(c->cb[bi]));
    c->ncb++;
  }
  B = &c->cb[bi];
  B->inst = ii; B->pc = call->pc; B->special = P.special; B->reduce = P.reduce; B->cpool = P.cpool; B->recv = recv; B->dst = dst; B->hasinit = P.hasinit; B->meth = P.meth;
  c->cbmeth |= 1u << P.meth;
  gi = rg_guard(c, I->id, recv, call->pc, 1, rg_cb_meths[P.meth].name);
  if (gi < 0) return rg_fail(c, "too many guards");
  c->gd[gi].intr = 2;
  if (c->emit) rg_mark_eff(c, ii);
  if (!c->emit) c->arr_mut = c->arr_mut;   /* the loop writes no array and no object field */
  na = P.reduce ? 4 : 3;
  ci = c->nin++;
  J = rg_newinst(c, ci);
  if (!c->emit || J->g == NULL) {
    memset(J, 0, sizeof(*J));
    if (q2_build(P.cg, &J->q) < 0 || !J->q.ok) { q2_free(&J->q); J->g = NULL; return rg_fail(c, "pc %d: the callback's IR does not build", call->pc); }
    J->g = P.cg;
  }
  B->ci = ci;
  J->id = ci;
  J->depth = I->depth + 1;
  snprintf(J->pfx, sizeof(J->pfx), "r%d_", ci);
  snprintf(J->self, sizeof(J->self), "JS_UNDEFINED");
  J->nargs = na;
  for (a = 0; a < na; a++) snprintf(J->arg[a], sizeof(J->arg[0]), "cba_%d_%d", bi, a);
  J->owner_g = -1; J->owner_t = 0;
  J->key = I->key * 1000003ull + (uint64_t)call->pc * 131u + 7u;
  J->par = ii;
  J->par_call_pc = call->pc;
  J->par_read_pc = exit_pc;
  J->par_pc_after = call->next;
  J->par_dst = fn->values[dst].reg;
  J->par_dv = dst;
  J->par_kind = 4;
  J->par_cons = 0;
  snprintf(J->co, sizeof(J->co), "NULL");
  J->ool = 0; J->fresh = 0; J->cons = 0; J->kcls = 0; J->ctp = 0;
  J->ploop = 1;
  J->cbk = bi + 1;
  J->cbeff = 0;
  snprintf(arr_, sizeof(arr_), "%sv%d", I->pfx, recv);
  if (!c->emit) {
    if (!rg_walk_inst(c, ci, rootcur, root)) return 0;
    return 1;
  }
  rg_xlabel(c, rg_xit_x(c, ii, exit_pc), call->pc, "array-builtin", xl0, sizeof(xl0));
  fprintf(o, "    { /* %s.%s(callback) at pc %d: the builtin's loop, the callback expanded in it */\n", arr_, rg_cb_meths[P.meth].name, call->pc);
  fprintf(o, "      const unsigned char *ap_; uint32_t cn_; JSValue *lp_; uint32_t pq_ = Q2_POLL_BATCH; (void)pq_;\n");
  fprintf(o, "      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", arr_, xl0);
  fprintf(o, "      ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%s);\n", arr_);
  fprintf(o, "      if (__builtin_expect(!q2_array_plain(ctx, ap_, &cn_, &lp_) || QJS_AOT_ARR_HOLES(ap_), 0)) goto %s;\n", xl0);
  fprintf(o, "      cbl_%d = (int64_t)cn_; cbk_%d = 0;\n", bi, bi);
  fprintf(o, "      const void *eb_ = Q2_ARR_BASE(ap_); unsigned ek_ = Q2_ARR_KIND(ap_); (void)eb_; (void)ek_;\n");
  if (P.reduce) {
    char in_[48];
    if (P.hasinit) {
      snprintf(in_, sizeof(in_), "%sv%u", I->pfx, (unsigned)call->win_val[1]);
      fprintf(o, "      cbr_%d = %s;\n", bi, in_);
    } else {
      fprintf(o, "      if (__builtin_expect(cn_ == 0, 0)) goto %s;\n", xl0);
      fprintf(o, "      cbr_%d = Q2_ARR_AT_B(eb_, ek_, 0); cbk_%d = 1;\n", bi, bi);
    }
  } else {
    fprintf(o, "      cbr_%d = %s;\n", bi, P.special == 0 ? "JS_TRUE" : P.special == 1 ? "JS_FALSE" : "JS_UNDEFINED");
  }
  /* A captured variable the callback only reads holds one value for the whole loop (the callback is the only code that runs, and it does not write this slot): it is read once,
     before the loop, as the loop's first read would, so the loop's reads are of a local the compiler keeps in a register. */
  {
    uint64_t rd = 0, wr = 0;
    int k;
    B->hoist = 0; B->hput = 0;
    for (k = 0; k < J->q.ninsns; k++) {
      const Q2Insn *x = &J->q.insns[k];
      if (x->rop == ROP_get_var_ref && x->narg >= 2 && x->arg[1].val >= 0 && x->arg[1].val < 64) rd |= 1ull << x->arg[1].val;
      else if (x->rop == ROP_put_var_ref && x->narg >= 1 && x->arg[0].val >= 0 && x->arg[0].val < 64) wr |= 1ull << x->arg[0].val;
    }
    for (k = 0; k < 64; k++)
      if (((rd | wr) >> k & 1) && k < P.cg->closure_count && P.cg->closure_type[k] == 0) {
        B->hoist |= 1ull << k;
        fprintf(o, "      JSValue cbv_%d_%d = q2_var_buf(f)[%d]; if (__builtin_expect(JS_VALUE_GET_TAG(cbv_%d_%d) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n", bi, k, (int)P.cg->closure_idx[k], bi, k, xl0);
        /* a slot the callback writes lives in the local while the loop runs and goes back to the frame where the loop ends or the engine takes over; it is stored only an int over a value that holds no reference */
        if (wr >> k & 1) {
          B->hput |= 1ull << k;
          fprintf(o, "      if (__builtin_expect(JS_VALUE_HAS_REF_COUNT(cbv_%d_%d), 0)) goto %s;\n", bi, k, xl0);
        }
      }
  }
  fprintf(o, "      for (; cbk_%d < cbl_%d; cbk_%d++) {\n", bi, bi, bi);
  fprintf(o, "        if (__builtin_expect(Q2_POLL_HITB(ctx, pq_), 0)) goto cbs_%d;\n", bi);
  if (P.reduce) {
    fprintf(o, "        qjs_aot_vcopy(&cba_%d_0, cbr_%d); qjs_aot_vcopy(&cba_%d_1, Q2_ARR_AT_B(eb_, ek_, cbk_%d));\n", bi, bi, bi, bi);
    fprintf(o, "        cba_%d_2 = JS_MKVAL(JS_TAG_INT, (int32_t)cbk_%d); qjs_aot_vcopy(&cba_%d_3, %s);\n", bi, bi, bi, arr_);
  } else {
    fprintf(o, "        qjs_aot_vcopy(&cba_%d_0, Q2_ARR_AT_B(eb_, ek_, cbk_%d));\n", bi, bi);
    fprintf(o, "        cba_%d_1 = JS_MKVAL(JS_TAG_INT, (int32_t)cbk_%d); qjs_aot_vcopy(&cba_%d_2, %s);\n", bi, bi, bi, arr_);
  }
  if (!rg_walk_inst(c, ci, rootcur, root)) return 0;
  if (P.reduce) fprintf(o, "        qjs_aot_vcopy(&cbr_%d, %sres);\n", bi, J->pfx);
  else if (P.special < 2) fprintf(o, "        { JSValue t_ = %sres; int b_ = JS_VALUE_GET_TAG(t_) == JS_TAG_BOOL ? JS_VALUE_GET_INT(t_) != 0 : JS_ToBool(ctx, t_); if (b_ != %d) { cbr_%d = %s; break; } }\n", J->pfx, P.special == 0, bi, P.special == 0 ? "JS_FALSE" : "JS_TRUE");
  fprintf(o, "      }\n");
  rg_cb_flush(c, bi, P.cg, o);
  /* the loop is done: the result is held to the region's end when it is a reference (a reduce that returns an element, or the initial value) */
  fprintf(o, "      %sv%d = cbr_%d;\n", I->pfx, dst, bi);
  if (P.reduce) fprintf(o, "      rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, cbr_%d);\n", bi);
  fprintf(o, "      goto cbe_%d;\n", bi);
  /* the engine continues: the callback's closure is made (its variables are in the frame), the builtin's own loop resumes at the element being run; what runs is arbitrary
     as far as the region is concerned, so the values the frames still use are held and the facts are tested after, as for any call made out of line */
  fprintf(o, "      cbs_%d:;\n", bi);
  rg_cb_flush(c, bi, P.cg, o);
  {
    char xo[32];
    int reg;
    rg_note_park(c, ii);
    fprintf(o, "      { JSValue fn_, r_;\n");
    rg_ool_live(c, ii, call, 0, o);
    rg_emit_cap(c, ii, call->pc, o);
    fprintf(o, "        if (__builtin_expect(qjs_aot_make_closure(ctx, f, %du, &fn_) < 0, 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n", P.cpool);
    if (P.reduce) fprintf(o, "        r_ = qjs_aot_array_reduce_resume(ctx, JS_DupValue(ctx, %s), fn_, %d, JS_DupValue(ctx, cbr_%d), cbk_%d, cbl_%d);\n", arr_, P.special, bi, bi, bi);
    else fprintf(o, "        r_ = qjs_aot_array_cb_resume(ctx, JS_DupValue(ctx, %s), fn_, JS_UNDEFINED, %d, cbr_%d, cbk_%d, 0, cbl_%d);\n", arr_, P.special, bi, bi, bi);
    fprintf(o, "        JS_FreeValue(ctx, fn_);\n");
    rg_emit_uncap(c, ii, o);
    fprintf(o, "        if (__builtin_expect(JS_IsException(r_), 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n");
    fprintf(o, "        rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, r_); %sv%d = r_; }\n", I->pfx, dst);
    reg = fn->values[dst].reg;
    if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%d", I->pfx, dst);
    rg_xlabel(c, rg_xit_x(c, ii, call->next), call->pc, "array-builtin-facts", xo, sizeof(xo));
    fprintf(o, "      if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1) || rgon_ >= RG_OWNCAP, 0)) goto %s;\n", c->hex, xo);
  }
  fprintf(o, "    }\n    cbe_%d:;\n", bi);
  { int reg = fn->values[dst].reg; if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%d", I->pfx, dst); }
  return 1;
}

/* the function-scope state of each loop: the element being run, the length, the result so far, the callback's arguments */
static void rg_cb_decls(const RCtx *c, FILE *o) {
  int b, a;
  for (b = 0; b < c->ncb; b++) {
    fprintf(o, "    int64_t cbk_%d = 0, cbl_%d = 0; JSValue cbr_%d = JS_UNDEFINED; (void)cbk_%d; (void)cbl_%d; (void)cbr_%d;\n", b, b, b, b, b, b);
    for (a = 0; a < 4; a++) fprintf(o, "    JSValue cba_%d_%d = JS_UNDEFINED; (void)cba_%d_%d;\n", b, a, b, a);
  }
}
