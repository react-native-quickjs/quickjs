/* region.c fragment, included inside the emit switch of region_emit1 before its default: closure variables.
   get_var_ref (a read of a captured variable, "ru": d, slot) in the ROOT: the cell of the function being run (the function object the frame names), read EVERY time (nothing is
   assumed about a variable another closure or an out-of-line call can write), a TDZ cell leaves at the read so the generic body raises the ReferenceError. The value is borrowed
   from the cell, and a cell write can free it while the region still holds it: so a reference is taken and parked in the owned list (freed at the region's end, an exit, or
   the loop's compaction), exactly as a store's replaced value is. An inlined callee reads its own cell vector, through the function object it was expanded for (rg_cellfn). */
        /* var_ref_check / var_ref_check_init ("u": slot): the TDZ test of a captured variable that has no read attached (the inner binding a class names inside its own body, a
           class declaration's initialisation). The cell is read in place; a state the interpreter would raise on (uninitialised for the check, initialised for the _init
           form) leaves the region so the generic body raises the ReferenceError. An inlined callee reads its own cell vector, like get_var_ref. */
        case ROP_var_ref_check: case ROP_var_ref_check_init: {
          int slot_ = in->narg >= 1 ? (int)in->arg[0].val : -1;
          if (slot_ < 0) return rg_fail(c, "pc %d: var_ref_check", in->pc);
          if (!is_root && I->co[0] == 0) return rg_fail(c, "pc %d: var_ref_check in an inlined callee whose function object is not known", in->pc);
          /* the check of a fixed function object's cell (one the init holds): once initialised a binding stays so, and the init checked it is */
          if (in->rop == ROP_var_ref_check && rg_fc_fixed(I, is_root)) {
            rg_fc_add(c, I, slot_, -1);
            if (c->emit && rg_fc_ok(c, I, slot_, -1)) break;
          }
          if (c->emit) {
            fprintf(o, "        { JSValue t_ = q2_vref_get(");
            rg_cellfn(o, I, is_root);
            fprintf(o, ", %d);\n"
                       "          if (__builtin_expect((JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED) %s 0, 0)) goto %s; }\n",
                    slot_, in->rop == ROP_var_ref_check ? "!=" : "==", xl);
          }
          break;
        }
        /* check_ctor: a class constructor run without `new` throws. An instance expanded from a construct has a new.target by construction, so the test never fires and
           nothing is emitted; a root or an instance expanded from a call does not know how it was entered: refused. */
        case ROP_check_ctor:
          if (is_root || I->par_kind != 1) return rg_fail(c, "pc %d: check_ctor outside an expanded construct (how the function was entered is not known)", in->pc);
          break;
        /* `super` in an expanded method or derived constructor: the home object, the function itself and new.target are only operands of the super lookup and the super construct, which the
           region resolves at init (rg_sup_add); the values are not made. An exit before the call resumes at the first of these ops (the call's read pc), so they run again in the generic body. */
        case ROP_special_object: case ROP_get_super: {
          int kind_ = in->rop == ROP_special_object && in->narg >= 2 ? (int)in->arg[1].val : -1;
          int dd_ = rg_defless_dst(in);
          if (dd_ < 0 || is_root || !rg_trust_on() || getenv("QJS_AOT_REGION_NOSUPER") != NULL ||
              (in->rop == ROP_special_object && !(kind_ == 4 || (I->dctor && (kind_ == 2 || kind_ == 3)))))
            return rg_fail(c, "pc %d: %s is not in the region subset (and the profile executed it) [kind %d root %d dctor %d nvar %d dv %d]", in->pc, in->rop == ROP_special_object ? "special_object" : "get_super", kind_, is_root, I->dctor, I->nvar_, dd_);
          if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* %s: resolved at init */\n", I->pfx, dd_, in->rop == ROP_special_object ? "special object" : "get_super");
          break;
        }
        case ROP_super_get: {
          int id_, cv_, k_, dd_ = rg_defless_dst(in);
          char key_[40];
          const Q2Insn *cl_ = NULL;
          if (dd_ < 0 || is_root || !rg_trust_on() || getenv("QJS_AOT_REGION_NOSUPER") != NULL || !rg_super_key_of(fn, in, key_, sizeof(key_)))
            return rg_fail(c, "pc %d: super_get is not in the region subset (and the profile executed it)", in->pc);
          cv_ = rg_base(fn, (Q2ValueId)dd_);
          for (k_ = I->curidx + 1; k_ < fn->ninsns && cl_ == NULL; k_++) {
            const Q2Insn *x_ = &fn->insns[k_];
            if (x_->rop == ROP_call_method && x_->nuse >= 1 && rg_base(fn, x_->use[0]) == cv_) cl_ = x_;
          }
          if (cl_ == NULL) return rg_fail(c, "pc %d: super_get whose value is not called", in->pc);
          {
            /* the call's own resume point: the first op of the lookup, which re-runs in the generic body */
            const Q2Insn *gs_ = NULL, *so_ = NULL;
            int h_ = in->nuse >= 2 ? rg_base(fn, in->use[1]) : -1;
            if (h_ >= 0 && h_ < fn->nvalues && fn->values[h_].insn >= 0) gs_ = &fn->insns[fn->values[h_].insn];
            if (gs_ != NULL && gs_->rop == ROP_get_super && gs_->nuse >= 2) {
              int sv_ = rg_base(fn, gs_->use[1]);
              if (sv_ >= 0 && sv_ < fn->nvalues && fn->values[sv_].insn >= 0) so_ = &fn->insns[fn->values[sv_].insn];
            }
            if (so_ == NULL || so_->rop != ROP_special_object || so_->narg < 2 || so_->arg[1].val != 4) return rg_fail(c, "pc %d: super_get whose home object is not the method's", in->pc);
            snprintf(I->mname[cv_], 40, "<super>");
            I->mpc[cv_] = so_->pc;
          }
          {
            const JSAotGenFunc *tg_[2];
            int nt_ = qjs_aot_bundle_targets(I->g, cl_->pc, tg_, 2);
            if (nt_ != 1) return rg_fail(c, "pc %d: super call with %d targets", cl_->pc, nt_);
            id_ = rg_sup_add(c, I, key_, 0, tg_[0]->digest);
            if (id_ < 0) return rg_fail(c, "pc %d: super call in a function the init does not hold (%s)", in->pc, I->co);
          }
          if (c->emit) fprintf(o, "        %sv%d = JS_MKPTR(JS_TAG_OBJECT, rg_su_%s_%d);   /* super.%s: held at init */\n", I->pfx, dd_, c->hex, id_, key_);
          break;
        }
        case ROP_put_var_ref: {
          int slot_ = in->narg >= 1 ? (int)in->arg[0].val : -1;
          char src_[40];
          if (slot_ < 0 || u0 < 0) return rg_fail(c, "pc %d: put_var_ref", in->pc);
          if (!I->cbk) {
            /* a captured variable of the root or of an inlined callee: the store the interpreter makes. A read of the cell holds its value for the region (get_var_ref), so the old one can go here */
            if (rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* put_var_ref: never executed in the profile */\n", xl); break; }
            if (rg_knobgen("QJS_AOT_REGION_NOPUTVARREF") || in->nredef > 0 || (!is_root && I->co[0] == 0)) return rg_fail(c, "pc %d: put_var_ref is not in the region subset", in->pc);
            if (c->emit) {
              fprintf(o, "        { JSValue *vp_ = q2_vref_ptr(");
              rg_cellfn(o, I, is_root);
              fprintf(o, ", %d), o_ = *vp_, n_ = %sv%d;\n          *vp_ = %s; Q2_FREEC(ctx, o_); }\n", slot_, I->pfx, u0, rg_ty_num(I, u0) ? "n_" : "Q2_DUPC(ctx, n_)");
            }
            c->ncellm = 0;   /* another slot or function can name the same cell */
            if (rg_ty_num(I, u0)) rg_cellm_set(c, I, slot_, u0);
            break;
          }
          if (slot_ >= I->g->closure_count || I->g->closure_type[slot_] != 0) return rg_fail(c, "pc %d: put_var_ref of a variable that is not a root local", in->pc);
          snprintf(src_, sizeof(src_), "%sv%d", I->pfx, u0);
          if (c->emit) {
            if (u0 >= fn->nvalues) return rg_fail(c, "pc %d: a captured variable is stored from no value", in->pc);
            fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s;\n", src_, xl);
            if (slot_ < 64 && (c->cb[I->cbk - 1].hput >> slot_ & 1)) fprintf(o, "        cbv_%d_%d = %s;\n", I->cbk - 1, slot_, src_);
            else fprintf(o, "        { JSValue *vp_ = q2_var_buf(f) + %d; if (__builtin_expect(JS_VALUE_HAS_REF_COUNT(*vp_) || JS_VALUE_GET_TAG(*vp_) == JS_TAG_UNINITIALIZED, 0)) goto %s; *vp_ = %s; }\n", (int)I->g->closure_idx[slot_], xl, src_);
          }
          I->cbeff = 1;   /* an exit after this cannot resume the builtin: the slot already holds the new value */
          break;
        }
        case ROP_get_var_ref: {
          int slot_ = in->narg >= 2 ? (int)in->arg[1].val : -1;
          int cellq_ = -1;
          if (dv < 0 || slot_ < 0) return rg_fail(c, "pc %d: get_var_ref", in->pc);
          if (I->cbk) {
            /* a variable of the root captured by an array builtin's callback: the slot of the root's variable area, which nothing but the callback itself writes while the loop runs, read without a reference */
            if (slot_ >= I->g->closure_count || I->g->closure_type[slot_] != 0) return rg_fail(c, "pc %d: get_var_ref of a variable that is not a root local", in->pc);
            if (c->emit && slot_ < 64 && (c->cb[I->cbk - 1].hoist >> slot_ & 1)) fprintf(o, "        %sv%d = cbv_%d_%d;\n", I->pfx, dv, I->cbk - 1, slot_);
            else if (c->emit) fprintf(o, "        { JSValue t_ = q2_var_buf(f)[%d]; if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s; %sv%d = t_; }\n", (int)I->g->closure_idx[slot_], xl, I->pfx, dv);
            break;
          }
          if (!is_root && I->co[0] == 0) return rg_fail(c, "pc %d: get_var_ref in an inlined callee whose function object is not known", in->pc);
          if (getenv("QJS_AOT_REGION_NOVARREF") != NULL) return rg_fail(c, "pc %d: get_var_ref is not in the region subset (and the profile executed it)", in->pc);
          rg_note_park(c, ii);
          {
            /* a class's own name: constant paths start at the global of that name (rg_cpath), so the cell must hold that global's bound value */
            char gn_[1][40]; int pn_ = 0, q_ = -1;
            if (rg_cpath(fn, dv, gn_, &pn_) && pn_ == 1 && (q_ = rg_cp_add(c, gn_, 1)) < 0) return rg_fail(c, "pc %d: get_var_ref of %s: too many constant paths", in->pc, gn_[0]);
            if (q_ >= 0) cellq_ = q_;
          }
          if (cellq_ >= 0 && rg_fc_fixed(I, is_root)) rg_fc_add(c, I, slot_, cellq_);
          if (cellq_ < 0 && rg_fc_fixed(I, is_root) && rg_fc_undef(I, slot_, dv)) rg_fc_add(c, I, slot_, -2);
          if (c->emit && rg_only_private_key(fn, (Q2ValueId)dv)) {
            /* a private name read only to key the private accesses: the symbol borrowed from its cell (no reference is taken; the accesses name their field, but an exit hands this register
               to the interpreter, which reads the field by it) */
            fprintf(o, "        %sv%d = q2_vref_get(", I->pfx, dv);
            rg_cellfn(o, I, is_root);
            fprintf(o, ", %d);\n", slot_);
          } else if (c->emit && cellq_ < 0 && rg_fc_ok(c, I, slot_, -2)) {
            /* a const cell the profile only saw empty (a class without fields: its field initialiser is never called): the init checked it holds undefined */
            fprintf(o, "        %sv%d = JS_UNDEFINED;   /* const cell %d, checked by the init */\n", I->pfx, dv, slot_);
          } else if (c->emit && cellq_ >= 0 && rg_fc_ok(c, I, slot_, cellq_)) {
            /* a class's own name in a fixed function object (one the init holds): the init checked the cell holds the constant path's value, and a const cell keeps it */
            char cp_[48];
            fprintf(o, "        %sv%d = %s;   /* the cell of %s, checked by the init */\n", I->pfx, dv, rg_cp_text(c, cellq_, cp_, sizeof(cp_)), c->cp[cellq_][0]);
          } else if (c->emit && cellq_ >= 0 && getenv("QJS_AOT_REGION_CELLOWN") == NULL) {
            /* the cell of a class's own name, which the guard proves holds the global the region holds for the whole run (a constant path, behind its facts): the
               value is that held constant, borrowed like any constant path, so the read takes no reference of its own */
            char cp_[48];
            fprintf(o, "        { JSValue t_ = q2_vref_get(");
            rg_cellfn(o, I, is_root);
            fprintf(o, ", %d);\n"
                       "          if (__builtin_expect(JS_VALUE_GET_TAG(t_) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(t_) != JS_VALUE_GET_PTR(%s), 0)) goto %s;   /* the cell is not the global %s */\n"
                       "          %sv%d = %s; }\n", slot_, rg_cp_text(c, cellq_, cp_, sizeof(cp_)), xl, c->cp[cellq_][0], I->pfx, dv, cp_);
          } else if (c->emit && getenv("QJS_AOT_REGION_VARREFSTALE") == NULL) {
            /* For bindings never written via var_ref in the bundle (const or module-init bindings), keep the pinned JSObject* and skip q2_vref_get after the first read.
               Otherwise cache the last object seen at this site via q2_fh_hold to skip rg_own_dup, the owned list slot, and rg_own_free. */
            if (qjs_aot_bundle_closure_immutable(I->g, slot_) && getenv("QJS_AOT_REGION_NOVRCONST") == NULL) {
              fprintf(o, "        { static JSObject *vc_, *vc_co_;\n"
                         "          JSObject *co_ = ");
              rg_cellfn(o, I, is_root);
              fprintf(o, ";\n"
                         "          if (__builtin_expect(co_ == vc_co_ && vc_ != NULL, 1)) {\n"
                         "            %sv%d = JS_MKPTR(JS_TAG_OBJECT, vc_);\n"
                         "          } else {\n"
                         "            JSValue t_ = q2_vref_get(co_, %d);\n"
                         "            if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED || rgon_ >= RG_OWNCAP, 0)) goto %s;\n"
                         "            %sv%d = t_;\n"
                         "            rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, t_);\n"
                         "            if (JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT) {\n"
                         "              vc_ = q2_fh_hold(ctx, t_, &vc_);\n"
                         "              vc_co_ = q2_fh_hold(ctx, JS_MKPTR(JS_TAG_OBJECT, co_), &vc_co_);\n"
                         "            }\n"
                         "          } }\n", I->pfx, dv, slot_, xl, I->pfx, dv);
            } else if (rg_fc_fixed(I, is_root) && I->g != NULL && slot_ < I->g->closure_count && I->g->closure_const != NULL && I->g->closure_const[slot_] &&
                       getenv("QJS_AOT_REGION_NOCONSTCELL") == NULL) {
              /* a const binding of a function object the init holds: the cell is that function's for good and is initialised once, so the object the first read found
                 (held from then on) is what every later read finds */
              fprintf(o, "        { static JSObject *vc_;\n"
                         "          if (__builtin_expect(vc_ != NULL, 1)) {\n"
                         "            %sv%d = JS_MKPTR(JS_TAG_OBJECT, vc_);\n"
                         "          } else {\n"
                         "            JSValue t_ = q2_vref_get(", I->pfx, dv);
              rg_cellfn(o, I, is_root);
              fprintf(o, ", %d);\n"
                         "            if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED || rgon_ >= RG_OWNCAP, 0)) goto %s;\n"
                         "            %sv%d = t_;\n"
                         "            rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, t_);\n"
                         "            if (JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT) vc_ = q2_fh_hold(ctx, t_, &vc_);\n"
                         "          } }\n", slot_, xl, I->pfx, dv);
            } else if (rg_fc_fixed(I, is_root)) {
              fprintf(o, "        { static JSObject *vc_; static void *vr_;\n"
                         "          JSObject *co_ = ");
              rg_cellfn(o, I, is_root);
              fprintf(o, ";\n"
                         "          JSValue t_ = __builtin_expect(vc_ != NULL, 1)\n"
                         "            ? **(JSValue **)((unsigned char *)vr_ + QJS_AOT_OFF_VARREF_PVALUE)\n"
                         "            : q2_vref_get(co_, %d);\n", slot_);
              fprintf(o, "          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT && (JSObject *)JS_VALUE_GET_PTR(t_) == vc_, 1)) {\n"
                         "            %sv%d = JS_MKPTR(JS_TAG_OBJECT, vc_);\n"
                         "          } else {\n"
                         "            if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED || rgon_ >= RG_OWNCAP, 0)) goto %s;\n"
                         "            %sv%d = t_;\n"
                         "            rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, t_);\n"
                         "            if (__builtin_expect(vc_ == NULL && JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT, 0)) {\n"
                         "              vr_ = (*(void *const **)((unsigned char *)co_ + QJS_AOT_OFF_OBJECT_FUNC_VAR_REFS))[%d];\n"
                         "              vc_ = q2_fh_hold(ctx, t_, &vc_);\n"
                         "            }\n"
                         "          } }\n", I->pfx, dv, xl, I->pfx, dv, slot_);
            } else {
              fprintf(o, "        { static JSObject *vc_;\n"
                         "          JSValue t_ = q2_vref_get(");
              rg_cellfn(o, I, is_root);
              fprintf(o, ", %d);\n"
                         "          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT && (JSObject *)JS_VALUE_GET_PTR(t_) == vc_, 1)) {\n"
                         "            %sv%d = JS_MKPTR(JS_TAG_OBJECT, vc_);\n"
                         "          } else {\n"
                         "            if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED || rgon_ >= RG_OWNCAP, 0)) goto %s;\n"
                         "            %sv%d = t_;\n"
                         "            rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, t_);\n"
                         "            if (__builtin_expect(vc_ == NULL && JS_VALUE_GET_TAG(t_) == JS_TAG_OBJECT, 0))\n"
                         "              vc_ = q2_fh_hold(ctx, t_, &vc_);\n"
                         "          } }\n", slot_, I->pfx, dv, xl, I->pfx, dv);
            }
            if (cellq_ >= 0) {
              char cp_[48];
              fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(%sv%d) != JS_VALUE_GET_PTR(%s), 0)) goto %s;   /* the cell is not the global %s */\n",
                      I->pfx, dv, I->pfx, dv, rg_cp_text(c, cellq_, cp_, sizeof(cp_)), xl, c->cp[cellq_][0]);
            }
          } else if (c->emit) {
            fprintf(o, "        if (__builtin_expect(rgon_ >= RG_OWNCAP, 0)) goto %s;   /* the owned list is full: leave before the read */\n", xl);
            fprintf(o, "        { JSValue t_ = q2_vref_get(");
            rg_cellfn(o, I, is_root);
            fprintf(o, ", %d);\n"
                       "          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n"
                       "          %s%sv%d = t_;\n"
                       "          rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, t_); }\n", slot_, xl,
                    /* QJS_AOT_REGION_VARREFSTALE (a vkit knock-out): the cell is read once, ever, and that value is used from then on */
                    getenv("QJS_AOT_REGION_VARREFSTALE") != NULL ? "{ static JSValue kc_; static int kd_; if (!kd_) { kc_ = t_; kd_ = 1; } t_ = kc_; } " : "", I->pfx, dv);
            if (cellq_ >= 0) {
              char cp_[48];
              fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(%sv%d) != JS_VALUE_GET_PTR(%s), 0)) goto %s;   /* the cell is not the global %s */\n",
                      I->pfx, dv, I->pfx, dv, rg_cp_text(c, cellq_, cp_, sizeof(cp_)), xl, c->cp[cellq_][0]);
            }
          }
          break;
        }
