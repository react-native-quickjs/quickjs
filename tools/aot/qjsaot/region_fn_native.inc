/* region.c fragment at file scope, before region_emit1: calls and constructs whose callee is not a compiled target (M5).

   A call the bundle resolves to no compiled function (a native, or a callee the profile saw but the unit does not have) is a plain GENERIC call out of
   line, with the same rules as an out-of-line compiled call: the values the frames still use are held (rg_ool_live), the backtrace position is set
   (rg_emit_cap), the result is owned by a slot of the region (a kind 2 record, released when the site runs again or parked in the owned list when it is
   carried over a loop edge, as pop's), an exception leaves through RG_FREE_OWNED, and the facts word is tested after the call. No fact is needed: the
   engine looks the method up and calls whatever it finds, every time.

   Knob QJS_AOT_REGION_NONATIVE=1 (generator): the old refusal. */

static int rg_nat_off(void) { return getenv("QJS_AOT_REGION_NONATIVE") != NULL; }

/* QJS_AOT_REGION_NATKNOCK=1 (generator, a vkit knob): the unit reads QJS_AOT_NATKNOCK at run time and breaks one mechanism so a case can show it has teeth:
   ident (the builtin test of the inline character read is skipped), cache (the method is looked up once per site, not every call), exc (an exception
   from the native is swallowed: the region returns undefined), live (the values the frames still use are not held across the call). */
static int rg_nat_kn(void) { return getenv("QJS_AOT_REGION_NATKNOCK") != NULL; }
static void rg_nat_kn_decl(FILE *o) {
  fprintf(o, "        static int nk_ = -1;\n        if (__builtin_expect(nk_ < 0, 0)) { const char *e_ = getenv(\"QJS_AOT_NATKNOCK\"); nk_ = !e_ ? 0 : !strcmp(e_, \"ident\") ? 1 : !strcmp(e_, \"cache\") ? 2 : !strcmp(e_, \"exc\") ? 3 : !strcmp(e_, \"live\") ? 4 : 0; }\n");
}

/* An instruction that could run code (and so change the receiver's method): the method read is made at the call here, so nothing may sit between them. */
static int rg_nat_effect(const Q2Insn *x) {
  char nm[64];
  if (x->rop == ROP_get_private) return 0;   /* a private field read stores nothing and runs no code */
  e_rop_name((uint16_t)x->rop, nm, sizeof(nm));
  return strstr(nm, "call") || strstr(nm, "construct") || strstr(nm, "put") || strstr(nm, "set") || strstr(nm, "delete") || strstr(nm, "define") ||
         strstr(nm, "throw") || strstr(nm, "yield") || strstr(nm, "await") || strstr(nm, "eval") || strstr(nm, "apply") || strstr(nm, "import") ||
         strstr(nm, "spread") || strstr(nm, "new") || strstr(nm, "super") || strstr(nm, "special") || strstr(nm, "with") || strstr(nm, "for_") ||
         strstr(nm, "iter") || strstr(nm, "gen") || strstr(nm, "class") || strstr(nm, "close") || strstr(nm, "private");
}


/* A function whose run changes nothing a re-run could see twice: it stores nothing, makes no construct, and calls only functions of the same kind (depth-limited). An exit in the middle of a
   pending method read resumes at the read, so code that sits between the read and the call is re-executed: it may be this kind only. */
static int rg_fn_pure(const JSAotGenFunc *g, int depth) {
  Q2Func q;
  int k, ok = 1;
  if (g == NULL || depth <= 0) return 0;
  if (q2_build(g, &q) < 0 || !q.ok) { q2_free(&q); return 0; }
  for (k = 0; k < q.ninsns && ok; k++) {
    char nm[64];
    const Q2Insn *x = &q.insns[k];
    if (!rg_nat_effect(x)) continue;
    e_rop_name((uint16_t)x->rop, nm, sizeof(nm));
    if (strstr(nm, "call_method") != NULL && strstr(nm, "apply") == NULL && x->ndef >= 1) {
      const JSAotGenFunc *tg[RG_MAXT];
      int nt = qjs_aot_bundle_targets(g, x->pc, tg, RG_MAXT), t;
      if (nt <= 0) { ok = 0; break; }
      for (t = 0; t < nt && ok; t++) ok = rg_fn_pure(tg[t], depth - 1);
    } else ok = 0;
  }
  q2_free(&q);
  return ok;
}
/* Whether instruction k of the caller is code that can run and be seen twice: a call to functions that are all pure is not. */
static int rg_nat_between(RCtx *c, RInst *I, int k) {
  const Q2Insn *x = &I->q.insns[k];
  char nm[64];
  if (!rg_nat_effect(x)) return 0;
  e_rop_name((uint16_t)x->rop, nm, sizeof(nm));
  if (getenv("QJS_AOT_REGION_NOPURE") == NULL && strstr(nm, "call_method") != NULL && x->nuse >= 2 && (int32_t)x->use[0] >= 0 && (int32_t)x->use[0] < I->q.nvalues && I->mname != NULL && I->mname[x->use[0]][0]) {
    int id_, mg_;
    if (rg_math_site(c, I, x, I->mname[x->use[0]], &id_, &mg_)) return 0;   /* an inline Math builtin on numbers runs nothing */
  }
  if (getenv("QJS_AOT_REGION_NOPURE") == NULL && strstr(nm, "call_method") != NULL && strstr(nm, "apply") == NULL && x->ndef >= 1 && I->g != NULL) {
    const JSAotGenFunc *tg[RG_MAXT];
    int nt = qjs_aot_bundle_targets(I->g, x->pc, tg, RG_MAXT), t;
    if (nt <= 0) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: pure: call at pc %d has no targets\n", x->pc); return 1; }
    for (t = 0; t < nt; t++) if (!rg_fn_pure(tg[t], 3)) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: pure: target %d of the call at pc %d (line %d) is not pure\n", t, x->pc, tg[t]->line); return 1; }
    return 0;
  }
  if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: pure: pc %d op %s is an effect (ndef %d)\n", x->pc, nm, x->ndef);
  return 1;
}

/* The text of a cached atom: one per site, valid for the runtime that made it (a unit can serve another runtime, which makes its own). */
static void rg_nat_atom(FILE *o, int id, const char *name) {
  fprintf(o, "        static JSRuntime *nrt_%d; static JSAtom nat_%d;\n        if (__builtin_expect(nrt_%d != *(JSRuntime *const *)((const char *)ctx + QJS_AOT_OFF_CTX_RT), 0)) { nat_%d = JS_NewAtom(ctx, ", id, id, id, id);
  rg_cstr(o, name);
  fprintf(o, "); nrt_%d = JS_GetRuntime(ctx); }\n", id);
}

/* The string builtins a region reads in place, by their bit in `strintr`. */
static const char *const rg_str_intrs[3][2] = {
    {"charCodeAt", "QJS_AOT_INTR_STR_CHARCODEAT"}, {"charAt", "QJS_AOT_INTR_STR_CHARAT"}, {"codePointAt", "QJS_AOT_INTR_STR_CODEPOINTAT"}};

/* `recv.name(args)` with no resolved target. exit_pc is the pc of the method read (an exit before the call resumes there). */
static int rg_native_call(RCtx *c, int ii, const char *method, const Q2Insn *call, const char *resvar, int exit_pc) {
  RInst *I = c->in[ii];
  FILE *o = c->o;
  int recv_val = (int)call->use[1], k, ki, held_, at = (int)(call - I->q.insns), rd, reg, si;
  const char *fast = NULL;
  for (si = 0; si < 3; si++) if (strcmp(method, rg_str_intrs[si][0]) == 0) { fast = rg_str_intrs[si][1]; break; }
  if (rg_nat_off()) return rg_fail(c, "pc %d: .%s has no resolved targets (a native or unknown call the profile executed)", call->pc, method);
  if (!rg_trust_on()) return rg_fail(c, "pc %d: .%s has no resolved targets (a native call needs TRUST)", call->pc, method);
  if (call->ndef < 1 || (int32_t)call->def[0] < 0 || (int32_t)call->def[0] >= I->q.nvalues || I->q.values[call->def[0]].reg < 0) return rg_fail(c, "pc %d: the call's result has no register", call->pc);
  if (call->win_n > 8 || (call->win_n > 0 && call->win_val == NULL)) return rg_fail(c, "pc %d: a native call with %d arguments", call->pc, call->win_n);
  if (strlen(method) > 38) return rg_fail(c, "pc %d: method name too long", call->pc);
  /* the method is read at the call: nothing that could change it may run between the read and the call */
  rd = rg_insn_at(&I->q, exit_pc);
  if (rd < 0 || rd >= at) return rg_fail(c, "pc %d: .%s: the method read is not before the call", call->pc, method);
  for (k = rd + 1; k < at; k++)
    if (rg_nat_between(c, I, k)) return rg_fail(c, "pc %d: .%s: code that can run sits between the method read and the call (pc %d)", call->pc, method, I->q.insns[k].pc);
  if (fast != NULL && call->win_n == 1 && rg_prof_on() && getenv("QJS_AOT_REGION_NOSTRINTR") == NULL) {
    /* `s.charCodeAt(i)` / `s.charAt(i)` / `s.codePointAt(i)`: the engine's builtin, bound once at init (String.prototype's own property, with the facts of the chain from a string),
       read in place from a flat string; any other receiver or index leaves before anything ran. No code runs, nothing is owned */
    c->strintr |= 1u << si;
    rg_noeff_add(c, I->id, call->pc);
    if (c->emit) {
      char xr_[32], rv_[48];
      snprintf(rv_, sizeof(rv_), "%sv%d", I->pfx, recv_val);
      rg_xlabel(c, rg_xit_x(c, ii, exit_pc), call->pc, "str-intr", xr_, sizeof(xr_));
      fprintf(o, "    { /* .%s() at pc %d: the builtin, in place */\n", method, call->pc);
      fprintf(o, "      JSValue o_; if (__builtin_expect(!q2_intr_str(ctx, %s, %s, q2_numv(%sv%u), &o_), 0)) goto %s;\n      %s = o_; }\n", fast, rv_, I->pfx, (unsigned)call->win_val[0], xr_, resvar);
      reg = I->q.values[call->def[0]].reg;
      if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%s", resvar);
    }
    return 1;
  }
  held_ = (I->ploop || I->curloop) && rg_carried_up(c, ii, (int)call->def[0]);
  ki = rg_cons(c, I->id, call->pc);
  if (ki < 0) return rg_fail(c, "pc %d: too many held values in one region", call->pc);
  c->cons[ki].kind = 2;
  {
    /* The permanent record of a refused expansion: every generic out-of-line call says why the bundle gives it no target. */
    int nt_ = 0, unk_ = 0, bi_ = 0, thr_ = 0, have_;
    char cl_[40] = "", why_[160];
    have_ = qjs_aot_bundle_call_record(I->g, call->pc, &nt_, &unk_, &bi_, &thr_, cl_, sizeof(cl_));
    if (!have_) snprintf(why_, sizeof(why_), "the bundle has no call record (no profile call at the site)");
    else if (bi_) snprintf(why_, sizeof(why_), "the callee is a builtin or a native, not a compiled function");
    else if (unk_) snprintf(why_, sizeof(why_), "the callee value is not a set of known functions");
    else if (nt_ == 0) snprintf(why_, sizeof(why_), "the site has no points-to targets (the selector pruned it)");
    else if (nt_ > 8) snprintf(why_, sizeof(why_), "%d targets (more than eight)", nt_);
    else snprintf(why_, sizeof(why_), "the special-form path did not take it (nt=%d thru=%d)", nt_, thr_);
    if (!c->emit) e_report_gcall(c->hex, I->g->name, call->pc, method, why_);
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: generic call .%s pc %d in %s: %s\n", method, call->pc, I->g->name[0] ? I->g->name : "<anon>", why_);
  }
  if (!c->emit) { c->opaque = 1; c->ool = 1; c->nnative++; return 1; }   /* an out-of-line call runs code the region cannot see */
  rg_mark_eff(c, ii);
  {
    char xr[32], xn[32], xo[32], rel_[96], rv[48];
    snprintf(rv, sizeof(rv), "%sv%d", I->pfx, recv_val);
    snprintf(rel_, sizeof(rel_), held_ ? "rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, rn_%d)" : "JS_FreeValue(ctx, rn_%d)", ki);
    rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "native-recv", xr, sizeof(xr));
    /* The null/undefined receiver leaves at the method read itself, not at a stretched exit past it (rg_xit may return the instance's snapshot, taken after a pure method read that the engine
       would have thrown on): the generic body redoes the read and throws its own message. QJS_AOT_KO_NULLEXIT=1 uses the stretched exit again. */
    if (getenv("QJS_AOT_KO_NULLEXIT") == NULL) rg_xlabel(c, rg_xit_x(c, ii, exit_pc), call->pc, "native-null", xn, sizeof(xn));
    else snprintf(xn, sizeof(xn), "%s", xr);
    fprintf(o, "    { /* .%s() at pc %d: a native or unresolved callee, called out of line */\n", method, call->pc);
    fprintf(o, "        JSValue av_[%d];\n", call->win_n > 0 ? call->win_n : 1);
    for (k = 0; k < call->win_n; k++) fprintf(o, "        av_[%d] = %sv%u;\n", k, I->pfx, (unsigned)call->win_val[k]);
    /* a receiver the engine's read would throw on: the generic body throws it, with its message */
    fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) == JS_TAG_UNDEFINED || JS_VALUE_GET_TAG(%s) == JS_TAG_NULL, 0)) goto %s;\n", rv, rv, xn);
    rg_nat_atom(o, call->pc, method);
    if (rg_nat_kn()) rg_nat_kn_decl(o);
    if (fast != NULL && call->win_n == 1) {
      /* a character of a flat string, read in place when the method is the engine's own (the current value of String.prototype's property, tested by its
         function pointer on every call); anything else (a rope not yet flattened, a replaced method, an index out of the int range) takes the call below */
      fprintf(o, "        { JSValue fl_ = %s, fm_, o_;\n          static Q2StrCell sc_%d;\n", rv, call->pc);
      fprintf(o, "          if (JS_VALUE_GET_TAG(av_[0]) == JS_TAG_INT && q2_flat_str(&fl_) && q2_strproto_hit(ctx, fl_, &sc_%d, (uint32_t)nat_%d, &fm_) &&\n", call->pc, call->pc);
      fprintf(o, "              (%sq2_is_intr(fm_, %s, 0)) && q2_intr_str(ctx, %s, fl_, q2_numv(av_[0]), &o_)) { %s = o_; goto nd_%d_%d; } }\n", rg_nat_kn() ? "nk_ == 1 || " : "", fast, fast, resvar, ii, call->pc);
    }
    if (strcmp(method, "indexOf") == 0 && call->win_n == 1)
      /* the search of a plain array runs no code, so the live values need no reference and the frames no record */
      fprintf(o, "        { static uint32_t ix_ = ~0u; JSValue o_; if (q2_array_indexof_m(ctx, %s, (uint32_t)nat_%d, &ix_, av_[0], &o_)) { %s = o_; goto nd_%d_%d; } }\n", rv, call->pc, resvar, ii, call->pc);
    if (rg_nat_kn()) fprintf(o, "        if (nk_ != 4) {\n");
    rg_ool_live(c, ii, call, 0, o);
    if (rg_nat_kn()) fprintf(o, "        }\n");
    rg_emit_cap(c, ii, call->pc, o);
    if (rg_nat_kn()) fprintf(o, "        { static JSValue nc_; static int nh_; JSValue r_; if (nk_ == 2) { if (!nh_) { nh_ = 1; nc_ = JS_GetProperty(ctx, %s, nat_%d); } r_ = JS_Call(ctx, nc_, %s, %d, av_); } else r_ = JS_Invoke(ctx, %s, nat_%d, %d, av_);\n", rv, call->pc, rv, call->win_n, rv, call->pc, call->win_n);
    else if (strcmp(method, "call") == 0 && call->win_n >= 1 && getenv("QJS_AOT_REGION_NOFNCALL") == NULL) {
      /* f.call(thisArg, ...): cache the shape check that f inherits the builtin Function.prototype.call, then call f directly without JS_Invoke or js_function_call */
      fprintf(o, "        { static Q2FnCall fnc_%d; JSValue r_;\n", call->pc);
      fprintf(o, "          if (__builtin_expect(q2_fn_call_ok(ctx, &fnc_%d, %s, (uint32_t)nat_%d), 1)) r_ = JS_Call(ctx, %s, av_[0], %d, %s);\n",
              call->pc, rv, call->pc, rv, call->win_n - 1, call->win_n > 1 ? "av_ + 1" : "NULL");
      fprintf(o, "          else r_ = JS_Invoke(ctx, %s, nat_%d, %d, av_);\n", rv, call->pc, call->win_n);
    }
    else if (getenv("QJS_AOT_REGION_NOSTRCALL") == NULL) {
      /* a string receiver finds the method on String.prototype through the site's cell (no property lookup), held across the call */
      fprintf(o, "        { static Q2StrCell sx_%d; JSValue r_, sm_;\n", call->pc);
      fprintf(o, "          if (q2_strproto_hit(ctx, %s, &sx_%d, (uint32_t)nat_%d, &sm_)) { sm_ = JS_DupValue(ctx, sm_); r_ = JS_Call(ctx, sm_, %s, %d, av_); JS_FreeValue(ctx, sm_); }\n", rv, call->pc, call->pc, rv, call->win_n);
      fprintf(o, "          else r_ = JS_Invoke(ctx, %s, nat_%d, %d, av_);\n", rv, call->pc, call->win_n);
    }
    else fprintf(o, "        { JSValue r_ = JS_Invoke(ctx, %s, nat_%d, %d, av_);\n", rv, call->pc, call->win_n);
    rg_emit_uncap(c, ii, o);
    fprintf(o, "          if (__builtin_expect(JS_IsException(r_), 0)) { %sRG_FREE_OWNED(); return JS_EXCEPTION; }\n", rg_nat_kn() ? "if (nk_ == 3) { JS_FreeValue(ctx, JS_GetException(ctx)); RG_FREE_OWNED(); return JS_UNDEFINED; } " : "");
    fprintf(o, "          %s; rn_%d = r_; %s = r_; }\n", rel_, ki, resvar);
    rg_xlabel(c, rg_xit_x(c, ii, call->next), call->pc, "native-facts", xo, sizeof(xo));
    fprintf(o, "        if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1), 0)) goto %s;\n", c->hex, xo);
    fprintf(o, "        nd_%d_%d: (void)0;\n    }\n", ii, call->pc);
    reg = I->q.values[call->def[0]].reg;
    if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%s", resvar);
  }
  return 1;
}

/* An op the region otherwise takes for one that runs no code has run some (an accessor): what was learned of any object's shape before it no longer holds. */
static void rg_code_ran(RCtx *c, FILE *o) {
  c->dsx_ep++;
  c->ncellm = 0;
  if (c->emit && rg_rmemo_on()) fprintf(o, "          rggen_++;\n");
}
/* `recv.name` read out of line by the engine: an accessor (a getter runs code the region cannot see) or a property no class position proves. The result is owned by the site's slot. */
int qjs_aot_bundle_getter_atom(uint32_t atom);
int qjs_aot_prof_site_absent(const uint8_t dg[16], int site, int pc);
static int rg_native_get(RCtx *c, int ii, const Q2Insn *in, const char *nm, int u0, int dv) {
  RInst *I = c->in[ii];
  FILE *o = c->o;
  int ki, held_, reg;
  if (rg_nat_off()) return rg_fail(c, "pc %d: .%s has no proven position", in->pc, nm);
  if (!rg_trust_on()) return rg_fail(c, "pc %d: .%s: a native read needs TRUST", in->pc, nm);
  if (dv < 0 || dv >= I->q.nvalues || I->q.values[dv].reg < 0) return rg_fail(c, "pc %d: the read's result has no register", in->pc);
  if (strlen(nm) > 38) return rg_fail(c, "pc %d: property name too long", in->pc);
  held_ = (I->ploop || I->curloop) && rg_carried_up(c, ii, dv);
  ki = rg_cons(c, I->id, in->pc);
  if (ki < 0) return rg_fail(c, "pc %d: too many held values in one region", in->pc);
  c->cons[ki].kind = 2;
  if (!c->emit) { c->opaque = 1; c->ool = 1; c->nnative++; rg_code_ran(c, o); return 1; }
  rg_mark_eff(c, ii);
  {
    char xn[32], xo[32], rel_[96], rv[48];
    snprintf(rv, sizeof(rv), "%sv%d", I->pfx, u0);
    snprintf(rel_, sizeof(rel_), held_ ? "rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, rn_%d)" : "JS_FreeValue(ctx, rn_%d)", ki);
    rg_xlabel(c, rg_xit_x(c, ii, in->pc), in->pc, "native-null", xn, sizeof(xn));
    fprintf(o, "    { /* .%s at pc %d: read out of line (an accessor or an unproven position) */\n", nm, in->pc);
    fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) == JS_TAG_UNDEFINED || JS_VALUE_GET_TAG(%s) == JS_TAG_NULL, 0)) goto %s;\n", rv, rv, xn);
    rg_nat_atom(o, in->pc, nm);
    /* a data property of a plain receiver (own, or on a plain prototype chain) reads through the site's shape cache: no code runs, so the live values
       need no reference and no engine call is made; anything else takes the engine read */
    fprintf(o, "        { static Q2NC nc_%d[Q2_NC_N]; JSValue r_;\n", in->pc);
    {
      /* a getter of the program that returns a field of its receiver is read as that field: no code runs, so the live values need no reference. Where the profile's cache never held a
         shape the getter is tried first, elsewhere after the plain read */
      int ga_, gs_ = -1, get_, first_;
      char gr_[160];
      for (ga_ = 0; ga_ < in->narg && in->arg[ga_].kind != 'a'; ga_++) {}
      for (int k_ = 0; k_ < in->narg; k_++) if (in->arg[k_].kind == 's') { gs_ = (int)in->arg[k_].val; break; }
      get_ = ga_ < in->narg && in->own == 0 && qjs_aot_bundle_getter_atom((uint32_t)in->arg[ga_].val) && getenv("QJS_AOT_NOGETTERFAST") == NULL;
      first_ = get_ && gs_ >= 0 && I->g != NULL && qjs_aot_prof_site_absent(I->g->digest, gs_, in->pc);
      snprintf(gr_, sizeof(gr_), "q2_getter_read(ctx, %s, nat_%d, ({ static Q2GetterC g_; &g_; }), &r_)", rv, in->pc);
      if (first_) fprintf(o, "        if (__builtin_expect(%s, 1)) q2_dup_p(r_);\n        else ", gr_);
      fprintf(o, "        if (__builtin_expect(q2_nc_read(%s, nat_%d, nc_%d, &r_), 1)) q2_dup_p(r_);\n", rv, in->pc, in->pc);
      if (get_ && !first_) fprintf(o, "        else if (%s) q2_dup_p(r_);\n", gr_);
    }
    fprintf(o, "        else {\n");
    rg_ool_live(c, ii, in, 0, o);
    rg_emit_cap(c, ii, in->pc, o);
    fprintf(o, "          r_ = JS_GetProperty(ctx, %s, nat_%d);\n", rv, in->pc);
    rg_emit_uncap(c, ii, o);
    rg_code_ran(c, o);
    fprintf(o, "          if (__builtin_expect(JS_IsException(r_), 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n        }\n");
    fprintf(o, "          %s; rn_%d = r_; %sv%d = r_; }\n", rel_, ki, I->pfx, dv);
    rg_xlabel(c, rg_xit_x(c, ii, in->next), in->pc, "native-facts", xo, sizeof(xo));
    fprintf(o, "        if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1), 0)) goto %s;\n    }\n", c->hex, xo);
    reg = I->q.values[dv].reg;
    if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%d", I->pfx, dv);
  }
  return 1;
}

/* `new G(args)` where G is a global the bundle has no single compiled constructor for (a native class, or a constructor the unit does not have): the
   constructor value is the value `cellv` the region read from the global's binding or from a closure variable (-1: read here, by name; -2 for a class at a path of fields, which no name finds: the region leaves), called by the engine, the result owned by the site's slot. A constructor that is not
   one leaves before any effect. */
static int rg_native_construct(RCtx *c, int ii, const Q2Insn *in, const char *gn, int cellv, int dv, const char *xl) {
  RInst *I = c->in[ii];
  FILE *o = c->o;
  int k, ki, held_;
  if (rg_nat_off()) return rg_fail(c, "pc %d: new %s has no single resolved target", in->pc, gn);
  if (!rg_trust_on()) return rg_fail(c, "pc %d: new %s: a native construct needs TRUST", in->pc, gn);
  if (dv < 0 || dv >= I->q.nvalues || I->q.values[dv].reg < 0) return rg_fail(c, "pc %d: the construct's result has no register", in->pc);
  if (in->win_n > 8 || (in->win_n > 0 && in->win_val == NULL)) return rg_fail(c, "pc %d: a native construct with %d arguments", in->pc, in->win_n);
  held_ = (I->ploop || I->curloop) && rg_carried_up(c, ii, dv);
  ki = rg_cons(c, I->id, in->pc);
  if (ki < 0) return rg_fail(c, "pc %d: too many held values in one region", in->pc);
  c->cons[ki].kind = 2;
  if (!c->emit && cellv >= 0 && I->q.values[cellv].insn >= 0 && I->q.insns[I->q.values[cellv].insn].rop == ROP_get_global && rg_gv_add(c, gn) < 0)
    return rg_fail(c, "pc %d: new %s: too many globals read as values", in->pc, gn);
  if (!c->emit) { c->opaque = 1; c->ool = 1; return 1; }
  {
    char xo[32], rel_[96];
    snprintf(rel_, sizeof(rel_), held_ ? "rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, rn_%d)" : "JS_FreeValue(ctx, rn_%d)", ki);
    fprintf(o, "    { /* new %s(...) at pc %d: a native or unresolved constructor, called out of line */\n", gn, in->pc);
    fprintf(o, "        JSValue av_[%d], cv_;\n", in->win_n > 0 ? in->win_n : 1);
    for (k = 0; k < in->win_n; k++) fprintf(o, "        av_[%d] = %sv%u;\n", k, I->pfx, (unsigned)in->win_val[k]);
    if (cellv == -2) fprintf(o, "        cv_ = JS_UNDEFINED; goto %s;\n", xl);
    else if (cellv >= 0) fprintf(o, "        cv_ = %sv%d;\n        if (__builtin_expect(!JS_IsConstructor(ctx, cv_), 0)) goto %s;\n", I->pfx, cellv, xl);
    else {
      rg_nat_atom(o, in->pc, gn);
      fprintf(o, "        if (__builtin_expect(!qjs_aot_global_get(ctx, (uint32_t)nat_%d, &cv_) || !JS_IsConstructor(ctx, cv_), 0)) goto %s;\n", in->pc, xl);
    }
    if (rg_nat_kn()) { rg_nat_kn_decl(o); fprintf(o, "        if (nk_ != 4) {\n"); }
    rg_ool_live(c, ii, in, 0, o);
    if (rg_nat_kn()) fprintf(o, "        }\n");
    rg_emit_cap(c, ii, in->pc, o);
    fprintf(o, "        cv_ = JS_DupValue(ctx, cv_);\n");
    fprintf(o, "        { JSValue r_ = JS_CallConstructor(ctx, cv_, %d, av_);\n          JS_FreeValue(ctx, cv_);\n", in->win_n);
    rg_emit_uncap(c, ii, o);
    fprintf(o, "          if (__builtin_expect(JS_IsException(r_), 0)) { %sRG_FREE_OWNED(); return JS_EXCEPTION; }\n", rg_nat_kn() ? "if (nk_ == 3) { JS_FreeValue(ctx, JS_GetException(ctx)); RG_FREE_OWNED(); return JS_UNDEFINED; } " : "");
    fprintf(o, "          %s; rn_%d = r_; %sv%d = r_; }\n", rel_, ki, I->pfx, dv);
    rg_xlabel(c, rg_xit_x(c, ii, in->next), in->pc, "native-facts", xo, sizeof(xo));
    fprintf(o, "        if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1), 0)) goto %s;\n    }\n", c->hex, xo);
    if (I->cur != NULL) {
      int reg = I->q.values[dv].reg;
      if (reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%d", I->pfx, dv);
    }
  }
  return 1;
}

/* Math.sqrt / abs / floor / ceil / round / sin / cos / min / max (S3): a call whose receiver is the constant path `Math`, whose profile shows only the engine's own
   builtin, with the argument count the builtin takes. The region binds Math.<name> as a constant path (a fact on both links) and its init checks the bound value
   is the engine's function (q2_is_intr), so a replaced Math.sqrt fails the init / breaks the facts word; the call itself is the unit's inline arithmetic
   (q2_intr), a non-number argument leaves at the method read. The result is a JSValue, normalised as the engine's (an integral double is an int); a typed
   consumer reads it through the load conversion. */
static RCtx *g_rgm_c;
static int rg_math_site(RCtx *c, RInst *I, const Q2Insn *call, const char *method, int *id, int *magic) {
  static const struct { const char *n; int id, magic, argc; } T[] = {
    {"sqrt", QJS_AOT_INTR_SQRT, -1, 1}, {"abs", QJS_AOT_INTR_ABS, -1, 1}, {"floor", QJS_AOT_INTR_FLOOR, -1, 1}, {"ceil", QJS_AOT_INTR_CEIL, -1, 1},
    {"round", QJS_AOT_INTR_ROUND, -1, 1}, {"sin", QJS_AOT_INTR_SIN, -1, 1}, {"cos", QJS_AOT_INTR_COS, -1, 1}, {"min", QJS_AOT_INTR_MIN, 0, 2}, {"max", QJS_AOT_INTR_MAX, 1, 2},
    {"clz32", QJS_AOT_INTR_CLZ32, -1, 1}, {"imul", QJS_AOT_INTR_IMUL, -1, 2},
  };
  const JSAotGenFunc *tg[RG_MAXT];
  char pn[4][40];
  int k, pnn = 0, sid;
  if (c == NULL || getenv("QJS_AOT_REGION_NOMATH") != NULL || !rg_trust_on() || call->nuse < 2 || call->win_val == NULL) return 0;
  for (k = 0; k < (int)(sizeof(T) / sizeof(T[0])); k++) if (strcmp(T[k].n, method) == 0) break;
  if (k == (int)(sizeof(T) / sizeof(T[0])) || call->win_n != T[k].argc) return 0;
  if (!rg_cpath(&I->q, (int)call->use[1], pn, &pnn) || pnn != 1 || strcmp(pn[0], "Math") != 0) return 0;
  if (qjs_aot_bundle_targets(I->g, call->pc, tg, RG_MAXT) > 0) return 0;
  sid = e_intrinsic_site(I->g->digest, call->next);
  if (getenv("QJS_AOT_REGION_WHY") && sid != T[k].id) fprintf(stderr, "math: .%s pc %d: site intrinsic %d, want %d\n", method, call->pc, sid, T[k].id);
  if (sid != T[k].id || !e_intrinsic_argc_ok(sid, call->win_n)) return 0;
  *id = T[k].id; *magic = T[k].magic;
  return 1;
}
/* Whether the method of the Math call `at` is read where the program reads it (instruction rd) and kept: when code with effects runs between the two (`Math.floor(next() * n)`), an exit
   at the call cannot go back to the read. */
static int rg_math_early(RCtx *c, RInst *I, int at, int rd, const char *method) {
  int id_, mg_, k;
  if (getenv("QJS_AOT_REGION_NOMATHEARLY") != NULL || at < 0 || !rg_math_site(c, I, &I->q.insns[at], method, &id_, &mg_)) return 0;
  for (k = rd + 1; k < at; k++) if (rg_nat_effect(&I->q.insns[k])) return 1;
  return 0;
}
static int rg_math_call(RCtx *c, int ii, const char *method, const Q2Insn *call, const char *resvar, int exit_pc, int id, int magic) {
  RInst *I = c->in[ii];
  FILE *o = c->o;
  int at = (int)(call - I->q.insns), rd, k, q, reg;
  char pn[2][40], xr[32], b[64];
  if (call->ndef < 1 || (int32_t)call->def[0] < 0 || (int32_t)call->def[0] >= I->q.nvalues || I->q.values[call->def[0]].reg < 0) return rg_fail(c, "pc %d: the call's result has no register", call->pc);
  rd = rg_insn_at(&I->q, exit_pc);
  if (rd < 0 || rd >= at) return rg_fail(c, "pc %d: .%s: the method read is not before the call", call->pc, method);
  if (rg_math_early(c, I, at, rd, method)) exit_pc = call->pc;   /* the method is in its register since the read: an exit resumes at the call */
  else for (k = rd + 1; k < at; k++)
    if (rg_nat_between(c, I, k)) return rg_fail(c, "pc %d: .%s: code that can run sits between the method read and the call (pc %d)", call->pc, method, I->q.insns[k].pc);
  snprintf(pn[0], 40, "Math");
  snprintf(pn[1], 40, "%s", method);
  q = rg_cp_add(c, pn, 2);
  if (q < 0) return rg_fail(c, "pc %d: too many constant paths", call->pc);
  if (!c->emit) { c->cpi[q] = id + 1; c->cpm[q] = magic; return 1; }
  rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "math-arg", xr, sizeof(xr));
  if (call->win_n > 1) snprintf(b, sizeof(b), "q2_numv(%sv%u)", I->pfx, (unsigned)call->win_val[1]); else snprintf(b, sizeof(b), "(Q2Num){3, 0, 0}");
  {
    /* a typed number argument and a typed result (the load conversion below unboxes it): the operation on the double, one IEEE operation equal to the engine's
       (sqrt is correctly rounded, abs/floor/ceil exact), handed over as a double the conversion takes without a test */
    const char *cf_ = id == QJS_AOT_INTR_SQRT ? "__builtin_sqrt" : id == QJS_AOT_INTR_ABS ? "__builtin_fabs" : id == QJS_AOT_INTR_FLOOR ? "__builtin_floor" : id == QJS_AOT_INTR_CEIL ? "__builtin_ceil" : NULL;
    int av_ = (int)call->win_val[0], at_ = rg_tyof(I, av_);
    if (cf_ != NULL && call->win_n == 1 && rg_tyof(I, (int)call->def[0]) == RT_F64 && (at_ == RT_F64 || at_ == RT_I32) && getenv("QJS_AOT_REGION_NOMATHTY") == NULL) {
      if (at_ == RT_F64) fprintf(o, "    %s = __JS_NewFloat64(%s(%sd%d));   /* Math.%s() at pc %d on a typed double */\n", resvar, cf_, I->pfx, av_, method, call->pc);
      else fprintf(o, "    %s = __JS_NewFloat64(%s((double)%si%d));   /* Math.%s() at pc %d on a typed int */\n", resvar, cf_, I->pfx, av_, method, call->pc);
    } else if ((id == QJS_AOT_INTR_MIN || id == QJS_AOT_INTR_MAX) && call->win_n == 2 && rg_tyof(I, (int)call->def[0]) == RT_F64 && (at_ == RT_F64 || at_ == RT_I32) && (rg_tyof(I, (int)call->win_val[1]) == RT_F64 || rg_tyof(I, (int)call->win_val[1]) == RT_I32) && getenv("QJS_AOT_REGION_NOMATHTY") == NULL) {
      char as_[48], bs_[48];
      int bv_ = (int)call->win_val[1];
      snprintf(as_, sizeof(as_), at_ == RT_I32 ? "(double)%si%d" : "%sd%d", I->pfx, av_);
      snprintf(bs_, sizeof(bs_), rg_tyof(I, bv_) == RT_I32 ? "(double)%si%d" : "%sd%d", I->pfx, bv_);
      fprintf(o, "    %s = __JS_NewFloat64(%s(%s, %s));   /* Math.%s() at pc %d on typed numbers */\n", resvar, id == QJS_AOT_INTR_MAX ? "q2_dmax" : "q2_dmin", as_, bs_, method, call->pc);
    } else if (id == QJS_AOT_INTR_FLOOR && call->win_n == 1 && at_ == RT_F64 && rg_tyof(I, (int)call->def[0]) == RT_I32 && getenv("QJS_AOT_REGION_NOMATHTY") == NULL) {
      /* a typed double whose floor the profile saw to be an int: truncated and stepped down; -0 and what is no int32 leave */
      fprintf(o, "    { double x_ = %sd%d; int32_t t_;   /* Math.floor() at pc %d on a typed double, an int */\n", I->pfx, av_, call->pc);
      fprintf(o, "      if (__builtin_expect(!(x_ >= -2147483648.0 && x_ < 2147483648.0), 0)) goto %s;\n      t_ = (int32_t)x_; t_ -= x_ < (double)t_;\n", xr);
      fprintf(o, "      if (__builtin_expect(t_ == 0 && __builtin_signbit(x_), 0)) goto %s;\n      %s = JS_MKVAL(JS_TAG_INT, t_); }\n", xr, resvar);
    } else {
  fprintf(o, "    { /* Math.%s() at pc %d: the engine's builtin, inline */\n      JSValue o_;\n", method, call->pc);
  fprintf(o, "      if (__builtin_expect(!q2_intr(%d, q2_numv(%sv%u), %s, &o_), 0)) goto %s;\n      %s = rg_numnorm(o_);\n    }\n", id, I->pfx, (unsigned)call->win_val[0], b, xr, resvar);
    }
  }
  reg = I->q.values[call->def[0]].reg;
  if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%s", resvar);
  return 1;
}
