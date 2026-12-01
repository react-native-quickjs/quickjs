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
        case ROP_get_var_ref: {
          int slot_ = in->narg >= 2 ? (int)in->arg[1].val : -1;
          int cellq_ = -1;
          if (dv < 0 || slot_ < 0) return rg_fail(c, "pc %d: get_var_ref", in->pc);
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
          if (c->emit && cellq_ < 0 && rg_fc_ok(c, I, slot_, -2)) {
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
