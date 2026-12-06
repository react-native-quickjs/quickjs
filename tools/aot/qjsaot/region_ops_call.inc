/* region.c fragment, included inside the emit switch of region_emit1: call and call_method. */
        case ROP_call: {
          /* TRUST: a plain call `f(args)` of a function value (a global read each time): out of line, as an out-of-line method call (the values the
             frames still use are held, the result is held, the word is tested after it) with `this` undefined */
          char xo[32];
          int ka, reg;
          if (rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* call: never executed in the profile */\n", xl); break; }
          if (!rg_trust_on()) return rg_fail(c, "pc %d: call is not in the region subset (and the profile executed it)", in->pc);
          if (u0 < 0 || in->ndef < 1 || dv < 0 || (in->win_n > 0 && in->win_val == NULL) || in->win_n > 16) return rg_fail(c, "pc %d: a call of a shape the region does not know", in->pc);
          {
            /* a call of a constant path (a global written at most once, or a path of up to 4 links from one, every link watched by facts) that the bundle says
               reaches one function the unit has: the function's body expanded here, with `this` undefined, like a method's (no dispatch: the fact holds the callee) */
            const JSAotGenFunc *ptg_[2];
            char pg_[4][40];
            int npt_ = qjs_aot_bundle_targets(I->g, in->pc, ptg_, 2), pn_ = 0, qc_ = -1, inl_ = 0, a_, ji_, na_ = 0, cpok_;
            struct RVB *vbc_ = rg_vb_of(I, u0);
            char an_[16][40];
            if (vbc_ != NULL) {
              /* the callee is a bound function that was never made: the target is the bind's receiver, its arguments the bound ones then the call's */
              for (a_ = 0; a_ < vbc_->nb; a_++) snprintf(an_[na_++], 40, "%sv%d", I->pfx, vbc_->av[a_]);
              for (pn_ = 0; pn_ < c->cpn[vbc_->cp]; pn_++) snprintf(pg_[pn_], 40, "%s", c->cp[vbc_->cp][pn_]);
              cpok_ = 1;
            }
            for (a_ = 0; a_ < in->win_n && na_ < 16; a_++) snprintf(an_[na_++], 40, "%sv%u", I->pfx, (unsigned)in->win_val[a_]);
            if (vbc_ == NULL) cpok_ = rg_cpath(fn, u0, pg_, &pn_);
            if (vbc_ != NULL && npt_ != 1 && pn_ == 1) {
              /* the bundle leaves a bound function's call unresolved (the `bind` read may be anything to it): the target is the function the bound global holds, which the init checks (its digest) */
              char hx_[33];
              const JSAotGenFunc *bg_ = qjs_aot_bundle_global_func(pg_[0], hx_) ? qjs_aot_unit_func(hx_) : NULL;
              if (bg_ != NULL) { ptg_[0] = bg_; npt_ = 1; }
            }
            if (vbc_ != NULL && getenv("QJS_AOT_REGION_WHY") && !c->emit) { int nt2_ = 0, unk2_ = 0, bi2_ = 0, th2_ = 0; char cl2_[40] = ""; int h2_ = qjs_aot_bundle_call_record(I->g, in->pc, &nt2_, &unk2_, &bi2_, &th2_, cl2_, sizeof(cl2_)); fprintf(stderr, "why: bound call record %d nt %d unknown %d builtin %d thru %d (%s)\n", h2_, nt2_, unk2_, bi2_, th2_, cl2_); }
            if (vbc_ != NULL && getenv("QJS_AOT_REGION_WHY") && !c->emit) fprintf(stderr, "why: bound call pc %d targets %d na %d depth %d func_kind %d vars %d ctl %d\n", in->pc, npt_, na_, I->depth, npt_ > 0 && ptg_[0] ? ptg_[0]->func_kind : -1, npt_ > 0 && ptg_[0] ? ptg_[0]->light_var_count : -1, npt_ > 0 && ptg_[0] ? ptg_[0]->ctl_count : -1);
            if (getenv("QJS_AOT_REGION_NOPLAININL") == NULL && npt_ == 1 && ptg_[0] != NULL && na_ <= 8 && cpok_ && pn_ >= 1 && pn_ <= 4 &&
                ptg_[0]->func_kind == 0 && ((ptg_[0]->light_var_count == 0 && ptg_[0]->ctl_count == 0) || (ptg_[0]->ctl_count >= 1 && ptg_[0]->ctl_count <= 2 && ptg_[0]->light_var_count <= 16 && ptg_[0]->var_count <= 16 && ptg_[0]->reg_count + ptg_[0]->var_count + ptg_[0]->arg_count <= 250 && getenv("QJS_AOT_REGION_NOTRYINL") == NULL)) && I->depth < 12) {
              inl_ = 1;
              for (a_ = ii; a_ >= 0 && inl_; a_ = c->in[a_]->par) { if (c->in[a_]->g == ptg_[0]) inl_ = 0; if (a_ == 0) break; }
            }
            if (!inl_ && getenv("QJS_AOT_REGION_WHY") && !c->emit) fprintf(stderr, "why: call pc %d of %s: targets %d cpok %d pn %d na %d\n", in->pc, I->g->name, npt_, cpok_, pn_, na_);
            if (!inl_ && getenv("QJS_AOT_REGION_WHY") && !c->emit && npt_ == 1 && ptg_[0] != NULL) fprintf(stderr, "why: call pc %d of %s not expanded: cpok %d pn %d func_kind %d vars %d ctl %d depth %d\n", in->pc, ptg_[0]->name, cpok_, pn_, ptg_[0]->func_kind, ptg_[0]->light_var_count, ptg_[0]->ctl_count, I->depth);
            if (inl_) {
              int ci_ = c->nin;
              RInst *J_;
              qc_ = rg_cp_add(c, pg_, pn_);
              if (qc_ < 0) inl_ = 0;
              if (inl_ && vbc_ != NULL) {
                /* every expanded call of one bound function is the one body the init checks the function has */
                if (!c->bnd[vbc_->bnd].hasdg) { memcpy(c->bnd[vbc_->bnd].dg, ptg_[0]->digest, 16); c->bnd[vbc_->bnd].hasdg = 1; }
                else if (memcmp(c->bnd[vbc_->bnd].dg, ptg_[0]->digest, 16) != 0) inl_ = 0;
              }
              if (inl_) {
                c->nin++;
                J_ = rg_newinst(c, ci_);
                if (!c->emit || J_->g == NULL) {
                  memset(J_, 0, sizeof(*J_));
                  if (ptg_[0]->ctl_count > 0 && ptg_[0]->light_var_count > 1) {
                    /* a function with try/catch and several variable slots: its slots are registers of the region's view of it */
                    if (q2_build_vr(ptg_[0], &J_->q) < 0 || !J_->q.ok) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: call pc %d: the register view of %s does not build (%s)\n", in->pc, ptg_[0]->name, J_->q.why ? J_->q.why : "?"); q2_free(&J_->q); J_->g = NULL; J_->ool = 1; return rg_fail(c, "pc %d: the callee's register view does not build", in->pc); }
                    J_->vr = 1;
                  } else
                  if (q2_build(ptg_[0], &J_->q) < 0 || !J_->q.ok) { q2_free(&J_->q); J_->g = NULL; return rg_fail(c, "pc %d: the callee's IR does not build", in->pc); }
                  J_->g = ptg_[0];
                }
                if (rg_has_loop(&J_->q)) inl_ = 0;
                for (ji_ = 0; inl_ && ji_ < J_->q.ninsns; ji_++) {
                  int rp_ = J_->q.insns[ji_].rop;
                  if (rp_ == ROP_load_this || rp_ == ROP_get_this_field || rp_ == ROP_get_this_field2) inl_ = 0;
                }
                if (!inl_) {
                  /* not expanded after all: the instance slot stays (both passes make it), unused */
                  if (getenv("QJS_AOT_REGION_WHY") && !c->emit) fprintf(stderr, "why: call pc %d of %s not expanded after its IR was built (loop %d)\n", in->pc, ptg_[0]->name, rg_has_loop(&J_->q));
                  J_->id = ci_;
                  snprintf(J_->pfx, sizeof(J_->pfx), "r%d_", ci_);
                  J_->ool = 1;
                  J_->par = ii;
                } else {
                  J_->id = ci_;
                  J_->cls1 = 0;
                  J_->depth = I->depth + 1;
                  snprintf(J_->pfx, sizeof(J_->pfx), "r%d_", ci_);
                  snprintf(J_->self, sizeof(J_->self), "JS_UNDEFINED");
                  J_->nargs = na_;
                  for (a_ = 0; a_ < J_->nargs; a_++) snprintf(J_->arg[a_], sizeof(J_->arg[0]), "%s", an_[a_]);
                  J_->owner_g = -1;
                  J_->owner_t = 0;
                  J_->par = ii;
                  J_->par_call_pc = in->pc;
                  J_->par_read_pc = xpc;
                  J_->par_pc_after = in->next;
                  J_->par_dst = fn->values[dv].reg;
                  J_->par_dv = dv;
                  J_->par_kind = 0;
                  J_->par_cons = 0;
                  snprintf(J_->co, sizeof(J_->co), "rgp_o_%s[%d]", c->hex, qc_);
                  J_->kcls = 0;
                  J_->ctp = 0;
                  J_->ool = 0;
                  J_->fresh = 0;
                  J_->cons = 0;
                  J_->ploop = I->ploop || I->curloop;
                  if (c->emit) fprintf(o, "    { /* %s() inlined at pc %d */\n", pg_[0], in->pc);
                  if (!rg_walk_inst(c, ci_, rootcur, root)) return 0;
                  if (c->emit) { rg_res_get(o, I, dv, NULL, J_); fprintf(o, "    }\n"); }
                  break;
                }
              }
            }
          }
          if (!c->emit) { c->opaque = 1; c->ool = 1; }   /* an out-of-line call runs code the region cannot see */
          if (c->emit && rg_vb_of(I, u0) != NULL) { RStr ms_ = {0}; rg_vb_mat(&ms_, I, rg_vb_of(I, u0), c->hex); if (ms_.p) fputs(ms_.p, o); free(ms_.p); }   /* the call is not expanded: it needs the bound function */
          if (c->emit) {
            /* the one function the bundle says this call reaches, when the unit compiled it: its native entry directly (JS_Call's frame per level
               would make a recursion overflow the stack far sooner than the ordinary body), once the value is checked to be that function */
            const JSAotGenFunc *ptg_[2];
            int npt_ = qjs_aot_bundle_targets(I->g, in->pc, ptg_, 2), nb_ = in->win_n;
            char phx_[33] = "";
            if (npt_ == 1 && ptg_[0] != NULL && getenv("QJS_AOT_REGION_NODIRECTCALL") == NULL) { rg_hexof(ptg_[0], phx_); if (ptg_[0]->arg_count > nb_) nb_ = ptg_[0]->arg_count; }
            rg_note_park(c, ii);   /* the result is owned to the region's end (or until a back edge frees it) */
            fprintf(o, "        { JSValue av_[%d];\n", nb_ > 0 ? nb_ : 1);
            for (ka = 0; ka < in->win_n; ka++) fprintf(o, "        av_[%d] = %sv%u;\n", ka, I->pfx, (unsigned)in->win_val[ka]);
            for (; ka < nb_; ka++) fprintf(o, "        av_[%d] = JS_UNDEFINED;\n", ka);
            /* a value that is not a function leaves before the call: the generic body throws, with the frames a backtrace shows */
            fprintf(o, "        if (__builtin_expect(!JS_IsFunction(ctx, %sv%d), 0)) goto %s;\n", I->pfx, u0, xl);
            /* the callee runs here and its effects are taken: a later guard resumes after the call, never at the stretch start before it,
               which would run the callee again */
            if (getenv("QJS_AOT_REGION_NOCALLEFF") == NULL) rg_mark_eff(c, ii);
            rg_ool_live(c, ii, in, o);
            rg_emit_cap(c, ii, in->pc, o);
            if (phx_[0]) {
              char csln_[48] = "";
              int cs_ = qjs_aot_cs_site(c->hex, in->pc, phx_);
              if (cs_ >= 0) snprintf(csln_, sizeof(csln_), "        E_CS_NOTE(%d);\n", cs_);
              fprintf(o, "#ifdef Q2_NATIVE_%s\n        { %sJSValue r_ = q2_call_entry(%sv%d, (const void *)aot_f_%s) ? aot_n_%s(ctx, f, (JSObject *)JS_VALUE_GET_PTR(%sv%d), JS_UNDEFINED, av_, %d) : JS_Call(ctx, %sv%d, JS_UNDEFINED, %d, av_);\n#else\n",
                      phx_, csln_, I->pfx, u0, phx_, phx_, I->pfx, u0, in->win_n, I->pfx, u0, in->win_n);
            }
            fprintf(o, "        { JSValue r_ = JS_Call(ctx, %sv%d, JS_UNDEFINED, %d, av_);\n", I->pfx, u0, in->win_n);
            if (phx_[0]) fprintf(o, "#endif\n");
            rg_emit_uncap(c, ii, o);
            fprintf(o, "          if (__builtin_expect(JS_IsException(r_), 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n");
            fprintf(o, "          rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, r_); %sv%d = r_; } }\n", I->pfx, dv);
            reg = fn->values[dv].reg;
            if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%d", I->pfx, dv);
            rg_xlabel(c, rg_xit_x(c, ii, in->next), in->pc, "call-facts", xo, sizeof(xo));
            fprintf(o, "        if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1) || rgon_ >= RG_OWNCAP, 0)) goto %s;\n", c->hex, xo);
          }
          break;
        }
        case ROP_call_method: {
          char tmp[48];
          int callee = u0 >= 0 ? rg_base(fn, (Q2ValueId)u0) : u0, npop0 = c->npop;
          if (I->fresh && I->cons > 0 && rg_field_init_call(I, in) && in->ndef >= 1 && dv >= 0) {
            /* the object is built in its final shape with its private fields undefined: the initializer has nothing left to do */
            if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* the fields initializer: the fields are already defined */\n", I->pfx, dv);
            break;
          }
          if (callee < 0 || u1 < 0 || in->ndef < 1) return rg_fail(c, "pc %d: a call of a shape the region does not know", in->pc);
          /* a call the profile never made (a class constructor's call of its field initialiser, in a class without fields): the region leaves there */
          if (I->mname[callee][0] == 0 && rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* call: never executed in the profile */\n", xl); break; }
          if (I->mname[callee][0] == 0) {
            char rn_[48] = "?";
            int di_ = (int32_t)callee >= 0 && callee < fn->nvalues ? fn->values[callee].insn : -1;
            if (di_ >= 0 && di_ < fn->ninsns) {
              char an_[40] = "";
              e_rop_name((uint16_t)fn->insns[di_].rop, rn_, sizeof(rn_));
              if (rg_atom(&fn->insns[di_], an_, sizeof(an_))) { size_t l_ = strlen(rn_); snprintf(rn_ + l_, sizeof(rn_) - l_, " .%s, read at pc %d", an_, fn->insns[di_].pc); }
            }
            return rg_fail(c, "pc %d: a call whose callee is not a method read (%s, in %s)", in->pc, rn_, I->g->name[0] ? I->g->name : "<anon>");
          }
          if (rg_trust_on() && strcmp(I->mname[callee], "bind") == 0 && getenv("QJS_AOT_REGION_NOVBIND") == NULL && !rg_cold(I, in) && in->win_n >= 1 && in->win_n <= 9 && in->win_val != NULL &&
              dv >= 0 && fn->values[dv].reg >= 0 && fn->values[dv].reg < 256 && I->nvb < 4 && c->nbnd < 8) {
            /* `f.bind(thisArg, a...)` of a constant path f, whose result is only called: the bound function is not made, its calls expand f with the bound arguments in front */
            char pg_[4][40];
            int pn_ = 0, last_ = -1, qc_, bi_, a_, rb_ = rg_base(fn, (Q2ValueId)u1), di_ = (int32_t)rb_ >= 0 && rb_ < fn->nvalues ? fn->values[rb_].insn : -1;
            if (di_ >= 0 && rg_cpath(fn, u1, pg_, &pn_) && pn_ >= 1 && pn_ <= 4 && rg_vb_scan(fn, dv, I->curidx, &last_)) {
              struct RVB *vb_;
              qc_ = rg_cp_add(c, pg_, pn_);
              if (qc_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
              for (bi_ = 0; bi_ < c->nbnd && c->bnd[bi_].cp != qc_; bi_++) {}
              if (bi_ == c->nbnd) { c->bnd[bi_].cp = qc_; c->bnd[bi_].hasdg = 0; c->nbnd++; }
              vb_ = rg_vb_of(I, dv);
              if (vb_ == NULL) { vb_ = &I->vb[I->nvb++]; memset(vb_, 0, sizeof(*vb_)); }
              vb_->dv = dv; vb_->reg = fn->values[dv].reg; vb_->bidx = I->curidx; vb_->last = last_; vb_->nb = in->win_n - 1; vb_->bnd = bi_; vb_->cp = qc_; vb_->tv = (int)in->win_val[0];
              for (a_ = 0; a_ < vb_->nb; a_++) vb_->av[a_] = (int)in->win_val[a_ + 1];
              if (c->emit) fprintf(o, "        %sv%d = JS_UNINITIALIZED;   /* %s.bind(...): the bound function is made when something needs it */\n", I->pfx, dv, pg_[0]);
              if (I->cur != NULL) snprintf(I->cur[vb_->reg], 40, "%sv%d", I->pfx, dv);
              break;
            }
          }
          snprintf(tmp, sizeof(tmp), "%sv%d", I->pfx, (int)in->def[0]);
          if (!rg_call(c, ii, I->mname[callee], in, rootcur, root, I->mpc[callee], tmp)) return 0;
          break;
        }
