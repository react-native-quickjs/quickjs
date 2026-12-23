/* region.c fragment, included inside the emit switch of region_emit1: call and call_method. */
        case ROP_call:
        rg_plain_call: {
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
            if (npt_ != 1 && vbc_ == NULL && rg_prof_target(I, in, ptg_)) npt_ = 1;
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
            /* a callee no constant path holds (a closure variable, a local): the one function the bundle names, expanded behind a test of the value (a bytecode
               function whose code is that function's compiled code) */
            int idg_ = !cpok_ && vbc_ == NULL && rg_trust_on() && rg_prof_on() && getenv("QJS_AOT_REGION_NOIDCALL") == NULL;
            if (idg_) { pn_ = 1; snprintf(pg_[0], sizeof(pg_[0]), "%s", npt_ == 1 && ptg_[0] != NULL && ptg_[0]->name[0] ? ptg_[0]->name : "<fn>"); }
            if (getenv("QJS_AOT_REGION_NOPLAININL") == NULL && npt_ == 1 && ptg_[0] != NULL && na_ <= 8 && (cpok_ || idg_) && pn_ >= 1 && pn_ <= 4 &&
                ptg_[0]->func_kind == 0 && ((ptg_[0]->light_var_count == 0 && ptg_[0]->ctl_count == 0) || (ptg_[0]->ctl_count >= 1 && ptg_[0]->ctl_count <= 2 && ptg_[0]->light_var_count <= 16 && ptg_[0]->var_count <= 16 && ptg_[0]->reg_count + ptg_[0]->var_count + ptg_[0]->arg_count <= 250 && getenv("QJS_AOT_REGION_NOTRYINL") == NULL)) && I->depth < 12) {
              inl_ = 1;
              for (a_ = ii; a_ >= 0 && inl_; a_ = c->in[a_]->par) { if (c->in[a_]->g == ptg_[0]) inl_ = 0; if (a_ == 0) break; }
            }
            if (!inl_ && getenv("QJS_AOT_REGION_WHY") && !c->emit) fprintf(stderr, "why: call pc %d of %s: targets %d cpok %d pn %d na %d\n", in->pc, I->g->name, npt_, cpok_, pn_, na_);
            if (!inl_ && getenv("QJS_AOT_REGION_WHY") && !c->emit && npt_ == 1 && ptg_[0] != NULL) fprintf(stderr, "why: call pc %d of %s not expanded: cpok %d pn %d func_kind %d vars %d ctl %d depth %d\n", in->pc, ptg_[0]->name, cpok_, pn_, ptg_[0]->func_kind, ptg_[0]->light_var_count, ptg_[0]->ctl_count, I->depth);
            if (inl_) {
              int ci_ = c->nin;
              RInst *J_;
              qc_ = idg_ ? 0 : rg_cp_add(c, pg_, pn_);
              if (qc_ < 0) inl_ = 0;
              if (inl_ && !idg_ && vbc_ == NULL && c->cphd[qc_] && memcmp(c->cpdg[qc_], ptg_[0]->digest, 16) != 0) inl_ = 0;   /* one path, one function */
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
                if (rg_has_loop(&J_->q) && (!c->loopinl || J_->q.nvalues > 400 || getenv("QJS_AOT_REGION_NOPLAINLOOP") != NULL)) inl_ = 0;   /* a small callee with a loop is expanded in place, as a method is; without it the region is tried again */
                for (ji_ = 0; inl_ && ji_ < J_->q.ninsns; ji_++) {
                  int rp_ = J_->q.insns[ji_].rop;
                  if (mthis_ == NULL && (rp_ == ROP_load_this || rp_ == ROP_get_this_field || rp_ == ROP_get_this_field2)) inl_ = 0;   /* without a receiver, a sloppy callee's `this` is the global object */
                }
                J_->key = I->key * 1000003ull + (uint64_t)in->pc * 131u + 5u;
                if (inl_ && rg_trust_on() && g_ncut > 0 && (rg_cut_has(J_->key) || rg_cut_has(rg_fncut_key(ptg_[0])))) inl_ = 0;   /* cut: called out of line */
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
                  snprintf(J_->self, sizeof(J_->self), "%s", mthis_ != NULL ? mthis_ : "JS_UNDEFINED");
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
                  if (idg_) snprintf(J_->co, sizeof(J_->co), "((JSObject *)JS_VALUE_GET_PTR(%sv%d))", I->pfx, u0);   /* the tested callee value */
                  else snprintf(J_->co, sizeof(J_->co), "rgp_o_%s[%d]", c->hex, qc_);
                  J_->kcls = 0;
                  J_->ctp = 0;
                  J_->ool = 0;
                  J_->fresh = 0;
                  J_->cons = 0;
                  J_->ploop = I->ploop || I->curloop;
                  if (c->emit && idg_) {
                    char ih_[33];
                    rg_hexof(ptg_[0], ih_);
                    fprintf(o, "#ifdef Q2_NATIVE_%s\n        if (__builtin_expect(!q2_call_entry(%sv%d, (const void *)aot_f_%s), 0)) goto %s;\n#else\n        goto %s;\n#endif\n", ih_, I->pfx, u0, ih_, xl, xl);
                  }
                  if (c->emit && mthis_ != NULL) fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;   /* a sloppy callee boxes a primitive receiver */\n", mthis_, xl);
                  if (!c->emit && !idg_ && vbc_ == NULL && !c->cphd[qc_]) { memcpy(c->cpdg[qc_], ptg_[0]->digest, 16); c->cphd[qc_] = 1; }   /* a bound function's body is checked where it is bound */
                  rg_noeff_add(c, I->id, in->pc);   /* the call itself runs nothing the region does not see */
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
            if (npt_ != 1 && rg_prof_target(I, in, ptg_)) npt_ = 1;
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
            rg_ool_live(c, ii, in, 1, o);
            rg_emit_cap(c, ii, in->pc, o);
            if (phx_[0]) {
              char csln_[48] = "";
              int cs_ = qjs_aot_cs_site(c->hex, in->pc, phx_);
              if (cs_ >= 0) snprintf(csln_, sizeof(csln_), "        E_CS_NOTE(%d);\n", cs_);
              fprintf(o, "#ifdef Q2_NATIVE_%s\n        { %sJSValue r_ = E_SEL(q2_call_entry(%sv%d, (const void *)aot_f_%s), aot_n_%s(ctx, f, (JSObject *)JS_VALUE_GET_PTR(%sv%d), %s, av_, %d), JS_Call(ctx, %sv%d, %s, %d, av_));\n#else\n",
                      phx_, csln_, I->pfx, u0, phx_, phx_, I->pfx, u0, mthis_ != NULL ? mthis_ : "JS_UNDEFINED", in->win_n, I->pfx, u0, mthis_ != NULL ? mthis_ : "JS_UNDEFINED", in->win_n);
            }
            fprintf(o, "        { JSValue r_ = JS_Call(ctx, %sv%d, %s, %d, av_);\n", I->pfx, u0, mthis_ != NULL ? mthis_ : "JS_UNDEFINED", in->win_n);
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
          RFInit fi_;
          if (I->fresh && I->cons > 0 && in->ndef >= 1 && dv >= 0 && rg_field_init_vals(I, in, &fi_)) {
            /* the fields the initializer defines (public and private) get its constants and held values, stored as the constructor's own stores are (nothing else sees
               the object yet, and a define on a fresh object adds the field whatever its prototype holds) */
            RCons *K = &c->cons[I->cons - 1];
            int q_, cpq_[32];
            /* the constant paths first: each is held by the region behind its facts; one that starts at the initializer's cell (the class's own name) needs that cell to
               hold the global the path names, tested here before anything is stored, so a failed test leaves with the object untouched */
            for (q_ = 0; q_ < fi_.n; q_++) {
              int q1_;
              cpq_[q_] = -1;
              if (fi_.kind[q_] != 3) continue;
              cpq_[q_] = rg_cp_add(c, fi_.path[q_], fi_.npath[q_]);
              q1_ = fi_.cslot[q_] >= 0 ? rg_cp_add(c, fi_.path[q_], 1) : -2;
              if (cpq_[q_] < 0 || q1_ == -1) return rg_fail(c, "pc %d: .%s: too many constant paths", in->pc, fi_.nm[q_]);
              if (c->emit && q1_ >= 0) {
                char cp_[48];
                fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_OBJECT, 0)) goto %s;\n", I->pfx, u0, xl);
                fprintf(o, "        { JSValue t_ = q2_vref_get((JSObject *)JS_VALUE_GET_PTR(%sv%d), %d);\n"
                           "          if (__builtin_expect(JS_VALUE_GET_TAG(t_) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(t_) != JS_VALUE_GET_PTR(%s), 0)) goto %s; }   /* the initializer's cell is the global %s */\n",
                        I->pfx, u0, fi_.cslot[q_], rg_cp_text(c, q1_, cp_, sizeof(cp_)), xl, fi_.path[q_][0]);
              }
            }
            for (q_ = 0; q_ < fi_.n; q_++) {
              int ni;
              for (ni = 0; ni < K->nn && strcmp(K->names[ni], fi_.nm[q_]) != 0; ni++) {}
              if (ni == K->nn) {
                if (c->emit) return rg_fail(c, "pc %d: .%s was not seen by the first pass", in->pc, fi_.nm[q_]);
                if (K->nn >= 32) return rg_fail(c, "pc %d: too many fields in a constructed object", in->pc);
                snprintf(K->names[K->nn++], sizeof(K->names[0]), "%s", fi_.nm[q_]);
                K->nolead = 1;
              }
              if (K->esc) return rg_fail(c, "pc %d: .%s is defined by the fields initializer after the object was seen", in->pc, fi_.nm[q_]);
              /* a private field is a slot of the final shape: an object the engine defines field by field would need the private symbol, which the region does not hold */
              if (c->emit && fi_.nm[q_][0] == '#' && !K->virt && !K->direct) return rg_fail(c, "pc %d: .%s: a private field of an object not made in its final shape", in->pc, fi_.nm[q_]);
              K->seen |= 1u << ni;
              K->fiset |= 1u << ni;
              if (fi_.kind[q_] >= 2) K->fibad |= 1u << ni;
              if (fi_.kind[q_] == 1) K->fidbl |= 1u << ni;
              if (fi_.kind[q_] == 3) K->firef |= 1u << ni;
              if (!c->emit) continue;
              if (K->virt && rg_virt_brand(K, ni)) continue;   /* the slot holds undefined as the block is made */
              if (K->virt) {
                /* a virtual field: its local (an int field holds an int constant, a double field either) */
                if (fi_.kind[q_] >= 2 || (fi_.kind[q_] == 1 && K->vty[ni] == RT_I32)) return rg_fail(c, "pc %d: .%s: a fields initializer value the field's local cannot hold", in->pc, fi_.nm[q_]);
                if (K->vty[ni] == RT_I32) fprintf(o, "        vf_%d_%d = %d; vs_%d |= %uu;\n", I->cons - 1, ni, (int)fi_.iv[q_], I->cons - 1, 1u << ni);
                else fprintf(o, "        vf_%d_%d = %a; vs_%d |= %uu;\n", I->cons - 1, ni, fi_.kind[q_] == 0 ? (double)fi_.iv[q_] : fi_.dv[q_], I->cons - 1, 1u << ni);
              } else if (fi_.kind[q_] == 3) {
                /* a held value: stored as the constructor's own store of a value is (a count unless the object is a nursery cell) */
                char cp_[48];
                rg_cp_text(c, cpq_[q_], cp_, sizeof(cp_));
                if (K->direct)
                  fprintf(o, "        { JSValue nv_ = %s, *sp_ = q2_slotp(%sv%d, %du * QJS_AOT_SIZEOF_JSPROPERTY); if (Q2_YCR(%sv%d)) *sp_ = nv_; else { JSValue old_ = *sp_; q2_dup_p(nv_); *sp_ = nv_; if (JS_VALUE_HAS_REF_COUNT(old_)) JS_FreeValue(ctx, old_); } }   /* the fields initializer: .%s */\n",
                          cp_, I->pfx, u1, ni, I->pfx, u1, fi_.nm[q_]);
                else
                  fprintf(o, "        { JSValue nv_ = %s; q2_dup_p(nv_);\n          if (__builtin_expect(JS_DefinePropertyValue(ctx, %sv%d, rgc_at_%s_%d[%d], nv_, JS_PROP_C_W_E) <= 0, 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; } }   /* the fields initializer: .%s */\n",
                          cp_, I->pfx, u1, c->hex, I->cons - 1, ni, xl, fi_.nm[q_]);
              } else if (K->direct)
                /* the object was made in its final shape: the slot is the field's place in the list and holds undefined; a constant takes no count */
                fprintf(o, "        *q2_slotp(%sv%d, %du * QJS_AOT_SIZEOF_JSPROPERTY) = %s;   /* the fields initializer: .%s */\n", I->pfx, u1, ni, fi_.val[q_], fi_.nm[q_]);
              else
                fprintf(o, "        if (__builtin_expect(JS_DefinePropertyValue(ctx, %sv%d, rgc_at_%s_%d[%d], %s, JS_PROP_C_W_E) <= 0, 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; }   /* the fields initializer: .%s */\n",
                        I->pfx, u1, c->hex, I->cons - 1, ni, fi_.val[q_], xl, fi_.nm[q_]);
            }
            if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* the fields initializer: the fields are defined */\n", I->pfx, dv);
            break;
          }
          if (callee < 0 || u1 < 0 || in->ndef < 1) return rg_fail(c, "pc %d: a call of a shape the region does not know", in->pc);
          /* a call the profile never made (a class constructor's call of its field initialiser, in a class without fields): the region leaves there */
          if (I->mname[callee][0] == 0 && rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* call: never executed in the profile */\n", xl); break; }
          if (I->mname[callee][0] == 0) {
            /* a callee that is no method read but that the bundle names (a private method, held in a closure cell): the value called with this receiver */
            const JSAotGenFunc *mtg_[2];
            if (rg_trust_on() && in->ndef >= 1 && dv >= 0 && qjs_aot_bundle_targets(I->g, in->pc, mtg_, 2) == 1) {
              snprintf(mthisb_, sizeof(mthisb_), "%sv%d", I->pfx, u1);
              mthis_ = mthisb_;
              goto rg_plain_call;
            }
          }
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
