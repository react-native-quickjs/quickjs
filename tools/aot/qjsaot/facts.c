/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * The facts pass and the monomorphic site groups.
 *
 * The speculative body gets its speed from doing every check before any effect.
 * Two kinds of check repeat constantly and can be proved unnecessary:
 *
 *   SHAPE(v, G)   v is an object whose shape is the one group G's sites were
 *                 profiled with, established by an earlier guarded access;
 *   AVAIL(key)=w  the memory location `key` (an argument slot, a local, a
 *                 closure cell, a named field, an element, a global, `this`)
 *                 still holds the SSA value w, so a second read of that
 *                 location is a copy of w: no load, no shape test, no tag
 *                 guard.
 *
 * One forward pass over the blocks in reverse postorder computes them. The
 * in-set of a block is the intersection of its predecessors' out-sets, so a
 * fact survives only if every path in established it; a predecessor the pass has
 * not reached yet (a back edge) counts as the empty set, which is why a loop
 * header starts with nothing (loop-invariant facts are hoisting's job, not this
 * pass's).
 *
 * The result is per instruction: `fwd[insn]` is the value an instruction copies,
 * `access[insn]` says it is a guarded access of a group's shape, `skip[insn]`
 * says that test is already implied by a SHAPE fact, and `miss_exits[insn]` says
 * its miss must leave the speculative body. Nothing is emitted here; the
 * emitter reads these and `--types` prints them.
 *
 * ---- what counts as a safepoint, and why ----
 *
 * A safepoint drops every SHAPE fact and applies the runs_js kills. Applied literally to `runs_js` in the role table that would make a
 * property read kill the load fact it just established, so no field read could
 * ever be forwarded and the point of the pass (one load per location) would be lost.
 * The role table's `runs_js` describes what the *interpreter handler* may do,
 * including its slow path; the pass has to model the code the speculative body
 * will actually contain:
 *
 *   - A load or store of a local, an argument, a closure variable or `this`, a
 *     constant and a move cannot run JS (a TDZ read throws and leaves), so it
 *     is no safepoint.
 *   - A grouped field access (every site in a group) has an inline
 *     fast path that runs no JS: a tag and shape test and a slot load or store.
 *     Its miss is an exit to the generic body, which does not
 *     come back, so on the path that continues no JS ran and the facts hold.
 *     The pass marks it `miss_exits`, and the emitter must emit its miss as an
 *     exit. A miss that continued instead would rejoin with facts a getter or
 *     setter may have broken, and a forwarded value cannot be repaired on the
 *     cold arm alone, because the code after the join is shared.
 *   - Everything else that is not pure -- an ungrouped field access, a global
 *     or element access (whose misses continue), calls, op calls,
 *     fallbacks, allocation -- is a safepoint and kills everything except
 *     `this`, which is fixed for the activation.
 *
 * The `access`/`skip`/`miss_exits` marks are what makes this checkable: the gate
 * counts `skip` and `fwd` (the design's "shape checks skipped" and "loads
 * forwarded"), so a change that turns every access into a safepoint again shows
 * up as zero, not as a silent loss of speed.
 *
 * Everything else is deliberately conservative where the bytecode does not tell
 * us enough: a fact dropped needlessly costs a reload, a fact kept wrongly is a
 * miscompile.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "analysis.h"
#include "emit.h"
#include "quickjs-regvm.h"

/* The profile's site and coverage records, from qjsaot.c. */
int qjs_aot_prof_site(
    const uint8_t dg[16], int site, int *nshapes, uint64_t shapes[4]);
int qjs_aot_prof_site_own(const uint8_t dg[16], int site);
int qjs_aot_prof_site_proto(const uint8_t dg[16], int site);
int qjs_aot_prof_site_multirecv(const uint8_t dg[16], int site);
int qjs_aot_prof_site_slots(const uint8_t dg[16], int site, int nshapes, int *slots,
                            int cap);
const void *qjs_aot_prof_shape(int id, int *proto, char *digest, int *nfields,
                               const char ***fields, unsigned **flags);
int qjs_aot_prof_site_proto2(const uint8_t dg[16], int site);
int qjs_aot_prof_unexecuted(const uint8_t dg[16], int pc);
int qjs_aot_prof_copy_cold(const uint8_t dg[16], int pc);
int qjs_aot_coldcopy_off(void);
unsigned long long qjs_aot_prof_pc_count(const uint8_t dg[16], int pc);
int qjs_aot_prof_pc_hot(const uint8_t dg[16], int pc);
unsigned long long qjs_aot_prof_entries(const uint8_t dg[16]);
unsigned long long qjs_aot_prof_site_calls(const uint8_t dg[16], int next_pc);

/* A cell fact's value in the shape-fact list: no receiver value is this large. */
#define E_CELLV(site) (0x40000000 + (site))
/* The shape fact of `this` of the activation. */
#define E_THISV 0x10000000
/* "No object of layout `lay` is a prototype": held with the shape facts, under a value no receiver has,
   so it is kept across a call exactly as a contracted layout's shape facts are. */
#define E_NOPROTOV(lay) (E_THISV + 1 + (lay))
/* An array fact's value in the same list: `rv` is a dense array whose base pointer and count
   are in locals. Group 0. */
#define E_ARRV(rv) (0x20000000 + (rv))
/* An in-bounds index of an array region: the array fact's group, offset by the index value (it dies with the array fact). */
#define E_BNDGRP 0x100000

/* ---- the fact set -------------------------------------------------------- */

/* A set of facts, as two flat lists. Both are tiny (a handful of entries per
   block in real code), so linear search beats a hash table and keeps the
   intersection simple. */
typedef struct FactSet {
  int nshape, capshape;
  int *shape_val; /* the receiver value */
  int *shape_grp; /* the group */
  int navail, capavail;
  EAvail *avail;
} FactSet;

static void fs_clear(FactSet *s) {
  s->nshape = 0;
  s->navail = 0;
}

static void fs_free(FactSet *s) {
  free(s->shape_val);
  free(s->shape_grp);
  free(s->avail);
  memset(s, 0, sizeof(*s));
}

static int fs_has_shape(const FactSet *s, int val, int grp) {
  int i;
  for (i = 0; i < s->nshape; i++) {
    if (s->shape_val[i] == val && s->shape_grp[i] == grp) return 1;
  }
  return 0;
}

/* every fact about one value is dropped (the region's locals now describe another kind of array) */
static void fs_drop_val(FactSet *s, int val) {
  int i, w = 0;
  for (i = 0; i < s->nshape; i++) {
    if (s->shape_val[i] == val) continue;
    s->shape_val[w] = s->shape_val[i];
    s->shape_grp[w] = s->shape_grp[i];
    w++;
  }
  s->nshape = w;
}

static int fs_add_shape(FactSet *s, int val, int grp) {
  if (val < 0 || grp < 0) return 0;
  if (fs_has_shape(s, val, grp)) return 0;
  if (s->nshape >= s->capshape) {
    /* The two arrays share one capacity, so both are grown to the same new one
       before either is written. Growing them one at a time would leave the
       second array null, because the first call raises the capacity the second
       one then tests the length against. */
    int cap = s->capshape > 0 ? s->capshape * 2 : 8;
    int *v = realloc(s->shape_val, sizeof(*v) * (size_t)cap);
    int *g;
    if (v == NULL) return -1;
    s->shape_val = v;
    g = realloc(s->shape_grp, sizeof(*g) * (size_t)cap);
    if (g == NULL) return -1;
    s->shape_grp = g;
    s->capshape = cap;
  }
  s->shape_val[s->nshape] = val;
  s->shape_grp[s->nshape] = grp;
  s->nshape++;
  return 0;
}

static int key_eq(const EKey *a, const EKey *b) {
  return a->kind == b->kind && a->a == b->a && a->b == b->b;
}

static Q2ValueId fs_get_avail(const FactSet *s, const EKey *k) {
  int i;
  for (i = 0; i < s->navail; i++) {
    if (key_eq(&s->avail[i].key, k)) return s->avail[i].val;
  }
  return Q2_NO_VALUE;
}

/* Add or replace. One fact per location: a location holds one value. */
static int fs_set_avail(FactSet *s, const EKey *k, Q2ValueId v) {
  int i;
  if (v == Q2_NO_VALUE) return 0;
  for (i = 0; i < s->navail; i++) {
    if (key_eq(&s->avail[i].key, k)) {
      s->avail[i].val = v;
      return 0;
    }
  }
  if (s->navail >= s->capavail) {
    int cap = s->capavail > 0 ? s->capavail * 2 : 8;
    EAvail *q = realloc(s->avail, sizeof(*q) * (size_t)cap);
    if (q == NULL) return -1;
    s->avail = q;
    s->capavail = cap;
  }
  s->avail[s->navail].key = *k;
  s->avail[s->navail].val = v;
  s->navail++;
  return 0;
}

/* Drop every AVAIL fact the predicate accepts. */
typedef int (*KeyPred)(void *arg, const EKey *k);

static void fs_kill(FactSet *s, KeyPred pred, void *arg) {
  int i, w = 0;
  for (i = 0; i < s->navail; i++) {
    if (pred(arg, &s->avail[i].key)) continue;
    s->avail[w++] = s->avail[i];
  }
  s->navail = w;
}

/* in = a ∩ b. A SHAPE fact survives only if both have it; an AVAIL fact only if
   both hold it with the same value. */
static int fs_intersect(FactSet *dst, const FactSet *a, const FactSet *b) {
  int i;
  fs_clear(dst);
  for (i = 0; i < a->nshape; i++) {
    if (fs_has_shape(b, a->shape_val[i], a->shape_grp[i]) &&
        fs_add_shape(dst, a->shape_val[i], a->shape_grp[i]) < 0)
      return -1;
  }
  for (i = 0; i < a->navail; i++) {
    if (fs_get_avail(b, &a->avail[i].key) == a->avail[i].val &&
        fs_set_avail(dst, &a->avail[i].key, a->avail[i].val) < 0)
      return -1;
  }
  return 0;
}

/* ---- kill predicates ----------------------------------------------------- */

static int kp_arg_slot(void *arg, const EKey *k) {
  return k->kind == E_K_ARG && k->a == *(const int64_t *)arg;
}

static int kp_local_slot(void *arg, const EKey *k) {
  return k->kind == E_K_LOCAL && k->a == *(const int64_t *)arg;
}

static int kp_any_local(void *arg, const EKey *k) {
  (void)arg;
  return k->kind == E_K_LOCAL;
}

static int kp_varref_slot(void *arg, const EKey *k) {
  return k->kind == E_K_VARREF && k->a == *(const int64_t *)arg;
}

static int kp_global_atom(void *arg, const EKey *k) {
  return k->kind == E_K_GLOBAL && k->a == *(const int64_t *)arg;
}

/* Two different atoms never alias, so a store kills only its own atom -- on any
   receiver, because two receivers may be the same object. */
static int kp_field_atom(void *arg, const EKey *k) {
  return k->kind == E_K_FIELD && k->b == *(const int64_t *)arg;
}

/* An object's `length` is read by get_length and stored by the field ops: a store to a field of that name on any receiver may be to the same object. */
static int kp_len(void *arg, const EKey *k) {
  (void)arg;
  return k->kind == E_K_ELEM && k->b == E_ELEM_LEN;
}
int qjs_aot_bundle_atom_name(uint32_t atom, char *out, size_t cap);
static int fc_len_atom(int64_t atom) {
  char nm[16];
  return atom > 0 && qjs_aot_bundle_atom_name((uint32_t)atom, nm, sizeof(nm)) && strcmp(nm, "length") == 0;
}

static int kp_elem(void *arg, const EKey *k) {
  (void)arg;
  return k->kind == E_K_ELEM;
}

/* A safepoint: everything reachable from the heap may have changed, and a
   refill may have freed a shape and handed its address to another one. `this`
   is fixed for the activation and survives. */
static int kp_safepoint(void *arg, const EKey *k) {
  (void)arg;
  return k->kind != E_K_THIS;
}

/* ---- the operands of a property access ---------------------------------- */

/* A register operand's value, or Q2_NO_VALUE when it is a destination or not a
   register. */
/* The value an element key names: the old value of a post-increment of a number is the number itself, so `a[i++]` after `a[i]` reads
   the same element. */
static const Q2Func *g_fc_fn;

/* Whether a value is a number (or an increment's result on a number). The types pass has not run
   when the facts are computed, so a loop variable is proved from where it comes from: the profile,
   a numeric constant, or an increment of a value that is itself such; a block parameter is a
   number when every edge into it carries one (the parameter itself, met again on the way round, is
   assumed to be). */
static int fc_isnum(const Q2Func *fn, Q2ValueId v, Q2ValueId *stk, int depth) {
  const Q2Value *val;
  int i;
  if (v == Q2_NO_VALUE || v >= (Q2ValueId)fn->nvalues || depth >= 8) return 0;
  val = &fn->values[v];
  if (val->type != 0 && (val->type & ~(uint32_t)(Q2_T_INT32 | Q2_T_NUM)) == 0) return 1;
  if (val->ptypes != 0 && (val->ptypes & ~(uint32_t)(Q2_T_INT32 | Q2_T_NUM)) == 0) return 1;
  if (val->is_const) return val->con_kind == Q2_CON_INT || val->con_kind == Q2_CON_DOUBLE;
  if (val->insn >= 0) {
    const Q2Insn *d = &fn->insns[val->insn];
    if ((d->rop == ROP_post_inc || d->rop == ROP_post_dec || d->rop == ROP_inc || d->rop == ROP_dec) && d->nuse == 1)
      return fc_isnum(fn, d->use[0], stk, depth + 1);
    return 0;
  }
  if (val->param_of < 0 || val->block < 0 || val->block >= fn->nblocks) return 0;
  for (i = 0; i < depth; i++)
    if (stk[i] == v) return 1;
  stk[depth] = v;
  {
    const Q2Block *bb = &fn->blocks[val->block];
    int pi, pidx = -1;
    for (pi = 0; pi < bb->nparams; pi++)
      if (bb->param_val[pi] == v) pidx = pi;
    if (pidx < 0 || bb->npreds <= 0) return 0;
    for (pi = 0; pi < bb->npreds; pi++) {
      const Q2Block *pb = &fn->blocks[bb->preds[pi]];
      int k, found = 0;
      for (k = 0; k < pb->nsucc; k++) {
        if (pb->succ_block[k] != val->block) continue;
        if (pb->edge_arg == NULL || pb->edge_arg[k] == NULL || pidx >= pb->nedge_args[k]) return 0;
        found = 1;
        if (!fc_isnum(fn, pb->edge_arg[k][pidx], stk, depth + 1)) return 0;
      }
      if (!found) return 0;
    }
  }
  return 1;
}

static int fc_number(const Q2Func *fn, Q2ValueId v) {
  Q2ValueId stk[8];
  return fc_isnum(fn, v, stk, 0);
}

static Q2ValueId fcanon(Q2ValueId v) {
  const Q2Func *fn = g_fc_fn;
  int guard;
  for (guard = 0; fn != NULL && v != Q2_NO_VALUE && v < (Q2ValueId)fn->nvalues && guard < 8; guard++) {
    int ii = fn->values[v].insn;
    const Q2Insn *d;
    Q2ValueId u;
    if (ii < 0) break;
    d = &fn->insns[ii];
    if ((d->rop != ROP_post_inc && d->rop != ROP_post_dec) || d->ndef != 2 || d->def[0] != v || d->nuse != 1) break;
    u = d->use[0];
    if (u >= (Q2ValueId)fn->nvalues || !fc_number(fn, u)) break;
    v = u;
  }
  return v;
}

static Q2ValueId regval(const Q2Insn *in, int idx) {
  if (idx < 0 || idx >= in->narg) return Q2_NO_VALUE;
  if (in->arg[idx].kind != 'r') return Q2_NO_VALUE;
  return in->argval[idx];
}

/* The nearest operand of the given kind at or before `idx`, or -1. */
static int arg_nearest(const Q2Insn *in, int idx, char kind) {
  int i;
  if (idx >= in->narg) idx = in->narg - 1;
  for (i = idx; i >= 0; i--) {
    if (in->arg[i].kind == kind) return i;
  }
  return -1;
}

/* One property access: the PIC site it uses and the location it reads or
   writes. */
typedef struct SiteRef {
  int site;     /* the PIC index, or REG_IC_NONE */
  int64_t recv; /* a value id, E_RECV_THIS or E_RECV_LOCAL(slot) */
  int slot;     /* the receiver is an object in a frame slot (a local or an argument): tested where it is read, nothing is known of it afterwards */
  int64_t atom;
  int is_store;
} SiteRef;

/* The receiver key of a field access whose site is operand `si`.
   `def_recv` is the value a chain's second link reads from. */
static int64_t site_recv(const Q2Insn *in, int si, Q2ValueId def_recv) {
  int ai, ri;

  /* "rras" and "rasr": the register operand just before the atom. */
  ai = arg_nearest(in, si - 1, 'a');
  if (ai >= 0) {
    ri = arg_nearest(in, ai - 1, 'r');
    if (ri >= 0) {
      Q2ValueId v = regval(in, ri);
      if (v != Q2_NO_VALUE) return (int64_t)v;
      /* The operand is written by this instruction. `get_this_field` writes
         `this` into it, so the receiver is `this`; a chain's second link reads
         its receiver from the first link's result. */
      if (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2)
        return E_RECV_THIS;
      if (def_recv != Q2_NO_VALUE) return (int64_t)def_recv;
      return -1;
    }
    (void)0;
  }
  /* "ruas": the receiver is a local slot, not a register. */
  if (in->rop == ROP_get_local_field) {
    int u = arg_nearest(in, si - 1, 'u');
    if (u >= 0) return E_RECV_LOCAL(in->arg[u].val);
  }
  if (in->rop >= ROP_get_local_field_0 && in->rop <= ROP_get_local_field_3)
    return E_RECV_LOCAL((int64_t)(in->rop - ROP_get_local_field_0));
  if (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2)
    return E_RECV_THIS;
  return -1;
}

/* Collect the property accesses of one instruction (a chain has two). Returns
   the count, 0 to 2. */
/* A receiver the access emitters can test: an SSA value, or `this` of a get_this_field. */
static int recv_groupable(int64_t recv) { return recv >= 0 || recv == E_RECV_THIS; }

/* A read whose receiver is a variable or argument slot of the frame. Those of a copied callee are left to the generic read. */
static int slot_recv_op(const Q2Insn *in) {
  return in->own == 0 && (in->rop == ROP_get_local_field || in->rop == ROP_get_arg_field ||
                          (in->rop >= ROP_get_local_field_0 && in->rop <= ROP_get_local_field_3)) &&
         getenv("QJS_AOT_NOSLOTGROUP") == NULL;
}

static int site_refs(const Q2Insn *in, SiteRef out[2]) {
  const ERole *role = e_roles[in->rop];
  int n = 0, i;

  if (!slot_recv_op(in) && (role == NULL || role->mem != E_MEM_FIELD)) return 0;
  for (i = 0; i < in->narg && n < 2; i++) {
    Q2ValueId def_recv = Q2_NO_VALUE;
    int ai;
    if (in->arg[i].kind != 's') continue;
    out[n].site = (int)in->arg[i].val;
    out[n].atom = 0;
    ai = arg_nearest(in, i - 1, 'a');
    if (ai >= 0) out[n].atom = in->arg[ai].val;
    if (n == 1) {
      /* The value the first link wrote, which is this link's receiver. */
      if (in->ndef >= 1) def_recv = in->def[0];
    }
    out[n].recv = site_recv(in, i, def_recv);
    out[n].slot = slot_recv_op(in);
    out[n].is_store =
        in->op == Q2_OP_PUT_FIELD || in->rop == ROP_put_field ||
        in->rop == ROP_put_field_xfer;
    n++;
  }
  return n;
}

/* ---- the safepoint / cold-arm classification ---------------------------- */

/* The kind of an instruction for the pass.
 *
 * E_SK_PURE     no safepoint: it cannot run JS or allocate.
 * E_SK_NOJS     a memory access that cannot run JS: no safepoint.
 * E_SK_FIELD    a field access: no safepoint when every site it uses is
 *                grouped (its miss then exits), a safepoint otherwise.
 * E_SK_SAFE     a safepoint.
 */
#define E_SK_PURE 0
#define E_SK_NOJS 1
#define E_SK_FIELD 2
#define E_SK_SAFE 3

static const Q2Func *g_facts_fn;
int qjs_aot_pool_num(const struct JSAotGenFunc *g, uint32_t idx, double *out);
static int insn_kind(const Q2Insn *in) {
  const ERole *role = e_roles[in->rop];
  /* A constant-pool operand that is a number: the speculative body lowers the op for numbers
     and leaves for anything else, like the other arithmetic with an immediate. */
  if (in->rop == ROP_binary_cpool && g_facts_fn != NULL && in->narg > 4 && in->arg[3].val == REG_CONST_CPOOL) {
    double c;
    if (qjs_aot_pool_num(q2_insn_g(g_facts_fn, in), (uint32_t)in->arg[4].val, &c)) return E_SK_PURE;
  }
  /* the guard of a copied callee leaves for the call or falls into the copy */
  if (in->inlg || in->vk == Q2_VK_DEF) return E_SK_PURE;
  if (slot_recv_op(in)) return E_SK_FIELD;
  if (role == NULL) return E_SK_SAFE;
  if (role->pure) return E_SK_PURE;
  switch (in->op) {
    case Q2_OP_GET_FIELD:
    case Q2_OP_PUT_FIELD:
      return E_SK_FIELD;
    case Q2_OP_GET_LOCAL:
    case Q2_OP_PUT_LOCAL:
    case Q2_OP_GET_ARG:
    case Q2_OP_GET_ARG2:
    case Q2_OP_PUT_ARG:
    case Q2_OP_GET_VAR_REF:
    case Q2_OP_LOAD_THIS:
    case Q2_OP_CONST:
    case Q2_OP_MOVE:
      /* Each only reads or writes a frame slot, an argument or a closure
         cell, and cannot run JS. A TDZ read throws and leaves the activation,
         so no fact is needed past it. */
      return E_SK_NOJS;
    default:
      return E_SK_SAFE;
  }
}

/* ---- loads and stores the pass tracks ----------------------------------- */

typedef struct Access {
  int kind;      /* E_K_*, or 0 when the instruction is neither */
  EKey key;     /* the location */
  Q2ValueId val; /* the value read (load) or written (store) */
  int is_store;
  int fwd_ok;    /* the whole instruction is this one location's load */
} Access;

/* The location of an argument, local, closure cell or `this` read by an instruction of an inlined COPY is the CALLEE's, not the
   root's: a copy's `get_var_ref 0` reads the callee closure's cell 0, a different variable from the root's cell 0 (the key
   was the slot alone, so the second read took the first's value: octane typescript called the wrong function). The key's
   spare field holds the owning copy (`in->own`, 0 for the root). A store still kills by slot over every owner, which only
   over-kills. */
static int insn_load(const Q2Insn *in, Access *a) {
  memset(a, 0, sizeof(*a));
  switch (in->rop) {
    case ROP_get_arg:
      a->kind = E_K_ARG;
      a->key.kind = E_K_ARG;
      a->key.b = in->own;
      a->key.a = in->narg > 1 ? in->arg[1].val : -1;
      break;
    case ROP_get_arg2:
      /* Two slots, two destinations: the pass tracks neither (one fact per
         instruction would have to pick one). */
      return 0;
    case ROP_get_local:
      a->kind = E_K_LOCAL;
      a->key.kind = E_K_LOCAL;
      a->key.b = in->own;
      a->key.a = in->narg > 1 ? in->arg[1].val : -1;
      break;
    case ROP_get_local_s0:
    case ROP_get_local_s1:
    case ROP_get_local_s2:
    case ROP_get_local_s3:
      a->kind = E_K_LOCAL;
      a->key.kind = E_K_LOCAL;
      a->key.b = in->own;
      a->key.a = in->rop - ROP_get_local_s0;
      break;
    case ROP_get_var_ref:
      a->kind = E_K_VARREF;
      a->key.kind = E_K_VARREF;
      a->key.b = in->own;
      a->key.a = in->narg > 1 ? in->arg[1].val : -1;
      break;
    case ROP_get_global: {
      int ai = arg_nearest(in, in->narg - 1, 'a');
      a->kind = E_K_GLOBAL;
      a->key.kind = E_K_GLOBAL;
      a->key.a = ai >= 0 ? in->arg[ai].val : -1;
      break;
    }
    case ROP_load_this:
      a->kind = E_K_THIS;
      a->key.kind = E_K_THIS;
      a->key.b = in->own;
      break;
    case ROP_get_element: {
      Q2ValueId obj = regval(in, 1), idx = regval(in, 2);
      if (obj == Q2_NO_VALUE || idx == Q2_NO_VALUE) return 0;
      a->kind = E_K_ELEM;
      a->key.kind = E_K_ELEM;
      a->key.a = (int64_t)obj;
      a->key.b = (int64_t)fcanon(idx);
      break;
    }
    case ROP_get_length: {
      Q2ValueId obj = regval(in, 1);
      if (obj == Q2_NO_VALUE) return 0;
      a->kind = E_K_ELEM;
      a->key.kind = E_K_ELEM;
      a->key.a = (int64_t)obj;
      a->key.b = E_ELEM_LEN;
      break;
    }
    default: {
      /* A property read: one location, keyed by (receiver, atom). */
      SiteRef ref[2];
      int nr = site_refs(in, ref);
      if (nr != 1) return 0; /* a chain: two locations, no single move */
      if (ref[0].site < 0 || (unsigned)ref[0].site == REG_IC_NONE) return 0;
      if (ref[0].recv < 0 || ref[0].atom == 0) return 0;
      a->kind = E_K_FIELD;
      a->key.kind = E_K_FIELD;
      a->key.a = ref[0].recv;
      a->key.b = ref[0].atom;
      break;
    }
  }
  if (in->ndef < 1) return 0;
  a->val = in->def[0];
  a->fwd_ok = 1;
  return 1;
}

static int insn_store(const Q2Insn *in, Access *a) {
  memset(a, 0, sizeof(*a));
  a->is_store = 1;
  switch (in->rop) {
    case ROP_put_arg:
    case ROP_put_arg_xfer:
      a->kind = E_K_ARG;
      a->key.kind = E_K_ARG;
      a->key.b = in->own;
      a->key.a = in->narg > 0 ? in->arg[0].val : -1;
      a->val = regval(in, 1);
      break;
    case ROP_put_local:
    case ROP_put_local_xfer:
      a->kind = E_K_LOCAL;
      a->key.kind = E_K_LOCAL;
      a->key.b = in->own;
      a->key.a = in->narg > 0 ? in->arg[0].val : -1;
      a->val = regval(in, 1);
      break;
    case ROP_put_local_s0:
    case ROP_put_local_s1:
    case ROP_put_local_s2:
    case ROP_put_local_s3:
      a->kind = E_K_LOCAL;
      a->key.kind = E_K_LOCAL;
      a->key.b = in->own;
      a->key.a = in->rop - ROP_put_local_s0;
      a->val = regval(in, 0);
      break;
    case ROP_put_local_xfer_s0:
    case ROP_put_local_xfer_s1:
    case ROP_put_local_xfer_s2:
    case ROP_put_local_xfer_s3:
      a->kind = E_K_LOCAL;
      a->key.kind = E_K_LOCAL;
      a->key.b = in->own;
      a->key.a = in->rop - ROP_put_local_xfer_s0;
      a->val = regval(in, 0);
      break;
    case ROP_put_var_ref:
      a->kind = E_K_VARREF;
      a->key.kind = E_K_VARREF;
      a->key.b = in->own;
      a->key.a = in->narg > 0 ? in->arg[0].val : -1;
      a->val = regval(in, 1);
      break;
    case ROP_put_global:
      a->kind = E_K_GLOBAL;
      a->key.kind = E_K_GLOBAL;
      a->key.a = in->narg > 0 ? in->arg[0].val : -1;
      a->val = regval(in, 1);
      break;
    case ROP_put_element:
    case ROP_put_element_xfer: {
      Q2ValueId obj = regval(in, 0), idx = regval(in, 1);
      if (obj == Q2_NO_VALUE || idx == Q2_NO_VALUE) return 0;
      a->kind = E_K_ELEM;
      a->key.kind = E_K_ELEM;
      a->key.a = (int64_t)obj;
      a->key.b = (int64_t)fcanon(idx);
      a->val = regval(in, 2);
      break;
    }
    case ROP_put_field:
    case ROP_put_field_xfer: {
      SiteRef ref[2];
      int nr = site_refs(in, ref);
      int vi = arg_nearest(in, in->narg - 1, 'r');
      if (nr != 1) return 0;
      if (ref[0].recv < 0 || ref[0].atom == 0) return 0;
      a->kind = E_K_FIELD;
      a->key.kind = E_K_FIELD;
      a->key.a = ref[0].recv;
      a->key.b = ref[0].atom;
      a->val = vi >= 0 ? regval(in, vi) : Q2_NO_VALUE;
      break;
    }
    default:
      return 0;
  }
  return 1;
}

/* ---- site groups -------------------------------------------- */

static int build_groups(const Q2Func *fn, EFacts *f) {
  int i, k, n = 0, cap = 0, ng = 0;
  ESiteInfo *sites = NULL;
  EGroup *groups = NULL;
  int64_t *gshape = NULL;
  uint64_t (*gset)[4] = NULL;

  for (i = 0; i < fn->ninsns; i++) {
    const Q2Insn *in = &fn->insns[i];
    SiteRef ref[2];
    int nr = site_refs(in, ref), r;
    for (r = 0; r < nr; r++) {
      int m, dup = 0;
      if (ref[r].site < 0 || (unsigned)ref[r].site == REG_IC_NONE) continue;
      for (m = 0; m < n; m++) {
        if (sites[m].site == ref[r].site) {
          dup = 1;
          break;
        }
      }
      if (dup) continue; /* one entry per PIC cell */
      if (n == cap) {
        int nc = cap > 0 ? cap * 2 : 16;
        ESiteInfo *q = realloc(sites, sizeof(*q) * (size_t)nc);
        if (q == NULL) goto oom;
        sites = q;
        cap = nc;
      }
      sites[n].site = ref[r].site;
      sites[n].own = e_site_own(fn, ref[r].site);
      sites[n].insn = i;
      sites[n].group = E_GROUP_NONE;
      sites[n].recv = ref[r].recv < 0 ? Q2_NO_VALUE : (Q2ValueId)ref[r].recv;
      sites[n].poly = 0;
      sites[n].proto = 0;
      {
        Access stw;
        sites[n].write = insn_store(in, &stw) && stw.kind == E_K_FIELD;
        sites[n].hot = !in->own && qjs_aot_prof_pc_hot(e_dg(fn, in), in->opc);
      }
      n++;
    }
  }
  for (k = 0; k < n; k++) {
    int ns = 0, g = E_GROUP_NONE, j, osite;
    uint64_t shapes[4];
    const Q2Insn *in = &fn->insns[sites[k].insn];
    const uint8_t *dg = e_site_dg(fn, sites[k].site, &osite);
    if (!qjs_aot_prof_site(dg, osite, &ns, shapes)) continue;
    if (ns >= 2 && ns <= 4 && qjs_aot_prof_site_own(dg, osite) &&
        (sites[k].write || getenv("QJS_AOT_NOMULTIRECV") != NULL || !qjs_aot_prof_site_multirecv(dg, osite)) &&
        !qjs_aot_prof_unexecuted(dg, in->opc)) {
      /* Shapes that all hold the field in one slot make a group like one shape does: a receiver of any of them is read at the same offset, so a test
         that finds one of them serves every later access of the group on that receiver. */
      int sl[4], a, same = sites[k].own == 0 && fn->g->func_kind == 0 && getenv("QJS_AOT_NOMULTIGROUP") == NULL &&
                           qjs_aot_prof_site_slots(dg, osite, ns, sl, 4) && sl[0] >= 0;
      for (a = 1; same && a < ns; a++) same = sl[a] == sl[0];
      if (!same) {
        sites[k].poly = 1; /* served by the polymorphic cache, not grouped */
        continue;
      }
      for (a = 0; a < ns; a++) {
        int c;
        for (c = a + 1; c < ns; c++)
          if (shapes[c] < shapes[a]) { uint64_t x = shapes[a]; shapes[a] = shapes[c]; shapes[c] = x; }
      }
      for (j = 0; j < ng; j++)
        if (groups[j].multi == ns && memcmp(gset[j], shapes, sizeof(shapes[0]) * (size_t)ns) == 0) { g = j; break; }
      goto grouped;
    }
    if (ns != 1) continue; /* never filled, or too many shapes: no group */
    if (!sites[k].write && getenv("QJS_AOT_NOMULTIRECV") == NULL && qjs_aot_prof_site_multirecv(dg, osite)) continue; /* the receivers vary: the one recorded shape would exit for the rest */
    /* Only an own readable or writable slot has a fixed offset to group on. */
    if (qjs_aot_prof_site_proto(dg, osite) && !sites[k].write &&
        getenv("QJS_AOT_NOPROTOGROUP") == NULL) {
      sites[k].proto = 1;
    } else if (qjs_aot_prof_site_proto2(dg, osite) && !sites[k].write &&
               getenv("QJS_AOT_NOPROTOGROUP") == NULL) {
      sites[k].proto = 2;
    } else if (!qjs_aot_prof_site_own(dg, osite)) {
      continue;
    }
    /* A generator or async function is entered in the middle: a read the profile ran often may lie in a part this run has not come to,
       and the entry would refuse every resume until it does. Such a function's inherited reads test their own cell where they run. (An
       own slot is asked of the shape itself when its cell is empty.) */
    if (sites[k].proto != 0 && fn->g->func_kind != 0 && getenv("QJS_AOT_COROHOT") == NULL) sites[k].hot = 0;
    if (qjs_aot_prof_unexecuted(dg, in->opc)) continue;
    for (j = 0; j < ng; j++) {
      if (groups[j].multi == 0 && gshape[j] == (int64_t)shapes[0] && groups[j].own == sites[k].own) {
        g = j;
        break;
      }
    }
    ns = 0;
  grouped:
    if (g == E_GROUP_NONE) {
      EGroup *q = realloc(groups, sizeof(*q) * (size_t)(ng + 1));
      int64_t *s2;
      uint64_t (*s4)[4];
      if (q == NULL) goto oom;
      groups = q;
      s4 = realloc(gset, sizeof(*s4) * (size_t)(ng + 1));
      if (s4 == NULL) goto oom;
      gset = s4;
      memcpy(gset[ng], shapes, sizeof(shapes));
      s2 = realloc(gshape, sizeof(*s2) * (size_t)(ng + 1));
      if (s2 == NULL) goto oom;
      gshape = s2;
      gshape[ng] = (int64_t)shapes[0];
      groups[ng].shape = ns == 0 ? (int64_t)shapes[0] : -1;
      groups[ng].multi = ns;
      groups[ng].own = sites[k].own;
      groups[ng].first_site = sites[k].site;
      groups[ng].nsites = 0;
      groups[ng].sites = NULL;
      g = ng++;
    }
    {
      EGroup *gr = &groups[g];
      int *q = realloc(gr->sites, sizeof(*q) * (size_t)(gr->nsites + 1));
      if (q == NULL) goto oom;
      gr->sites = q;
      gr->sites[gr->nsites++] = sites[k].site;
      /* The entry check reads the lowest site's cell, so the order the
         instructions happen to be in cannot change what is emitted. */
      if (sites[k].site < gr->first_site) gr->first_site = sites[k].site;
    }
    sites[k].group = g;
  }
  f->sites = sites;
  f->nsites = n;
  f->groups = groups;
  f->ngroups = ng;
  free(gshape);
  free(gset);
  return 0;
oom:
  free(sites);
  if (groups != NULL) {
    for (k = 0; k < ng; k++) free(groups[k].sites);
    free(groups);
  }
  free(gshape);
  free(gset);
  return -1;
}

/* ---- the transfer ------------------------------------------------------- */

/* Apply one instruction's transfer to `s`. */
/* What a store may have changed: the facts it kills (not the location it defines). */
static void apply_store_kills(FactSet *s, const Access *stp) {
  const Access st = *stp;
  switch (st.kind) {
    case E_K_ARG: {
      int64_t slot = st.key.a;
      fs_kill(s, kp_arg_slot, &slot);
      break;
    }
    case E_K_LOCAL: {
      int64_t slot = st.key.a;
      fs_kill(s, kp_local_slot, &slot);
      break;
    }
    case E_K_VARREF: {
      int64_t slot = st.key.a;
      fs_kill(s, kp_varref_slot, &slot);
      break;
    }
    case E_K_GLOBAL: {
      int64_t atom = st.key.a;
      fs_kill(s, kp_global_atom, &atom);
      break;
    }
    case E_K_FIELD: {
      /* Different atoms never alias; the same atom on another receiver may be
         the same object, so it kills them all. */
      int64_t atom = st.key.b;
      fs_kill(s, kp_field_atom, &atom);
      if (fc_len_atom(atom)) fs_kill(s, kp_len, NULL);
      break;
    }
    case E_K_ELEM: {
      /* Any element store may move, extend or reshape the store. */
      fs_kill(s, kp_elem, NULL);
      break;
    }
    default:
      break;
  }
}

/* A numeric element access that runs on a checked dense-array region: the profile saw only
   numbers at the pc (no hole, no out-of-range read, no growing store, no typed array), so its
   miss is an exit and it is no safepoint. */
int e_facts_pure_ok = 0;
int (*e_facts_pure_call)(const Q2Func *fn, const Q2Insn *in) = NULL;

/* A `new C(...)` of a field-fill constructor in a body whose construct exits on every miss (frameless and inlined bodies): its fast
   arm takes a block from the cache and stores the fields, and the constructor it falls back to stores into the new object only, so
   no JS that could change another object's shape runs. The loaded values die with it (the allocation may collect); the shape facts of
   the live receivers stay. */
int (*e_facts_pure_ctor)(const Q2Func *fn, const Q2Insn *in) = NULL;
static int pure_ctor_ok(const Q2Func *fn, const Q2Insn *in) {
  return e_facts_pure_ctor != NULL && in->rop == ROP_construct && e_facts_pure_ctor(fn, in);
}

static int pure_call_ok(const Q2Func *fn, const Q2Insn *in) {
  return e_facts_pure_ok && e_facts_pure_call != NULL &&
         (in->rop == ROP_call || in->rop == ROP_call_method) && e_facts_pure_call(fn, in);
}

/* The typed-array class an element site was seen with: 1 + the class's index among the typed arrays
   (Uint8Clamped first), or 0 for a dense array or a site no region can serve (two classes, a half-float
   or a BigInt array). The element sites of the same array must agree: the region keeps one class. */
int e_ta_class(const Q2Func *fn, const Q2Insn *in) {
  int i;
  if (in->rop != ROP_get_element && in->rop != ROP_put_element && in->rop != ROP_put_element_xfer) return 0;
  if (fn->prof == NULL) return 0;
  for (i = 0; i < fn->nprof; i++) {
    unsigned m, k;
    if (fn->prof[i].pc != in->pc) continue;
    if (!(fn->prof[i].elem & Q2_ELEM_TA)) return 0;
    /* The site saw a JS array as well (the profile keeps the storage kind of every array receiver): a region of one typed-array class
       would leave on every array, and the function would be switched off. The two-way element read serves both. */
    if (fn->prof[i].pk != 0) return 0;
    m = fn->prof[i].ta;
    if (m == 0 || (m & (m - 1)) != 0) return 0;
    k = (unsigned)__builtin_ctz(m);
    /* Uint8Clamped, Int8, Uint8, Int16, Uint16, Int32, Uint32, Float32, Float64 */
    if (k <= 6 || k == 10 || k == 11) return (int)k + 1;
    return 0;
  }
  return 0;
}

/* Whether an element site saw both plain dense arrays of numbers and 32-bit integer arrays, and nothing else. */
int e_ta_mix(const Q2Func *fn, const Q2Insn *in) {
  int i;
  if (in->rop != ROP_get_element && in->rop != ROP_put_element && in->rop != ROP_put_element_xfer) return 0;
  if (fn->prof == NULL || getenv("QJS_AOT_NOTAMIX") != NULL) return 0;
  for (i = 0; i < fn->nprof; i++) {
    unsigned e = fn->prof[i].elem;
    if (fn->prof[i].pc != in->pc) continue;
    return (e & Q2_ELEM_TA) != 0 && (e & (Q2_ELEM_INT | Q2_ELEM_FLOAT)) != 0 &&
           (e & (Q2_ELEM_HOLEY | Q2_ELEM_OBJECT | Q2_ELEM_MIXED | Q2_ELEM_BOOL)) == 0 && fn->prof[i].pk == Q2_PK_GENERIC &&
           fn->prof[i].ta != 0 && (fn->prof[i].ta & ~((1u << 5) | (1u << 6))) == 0;
  }
  return 0;
}

/* The packed storage kind an element site was seen with, as a group code: E_GRP_PK_I32 or
   E_GRP_PK_F64 when the site saw exactly one packed kind and no hole, object, mixed or typed-array
   element, else 0 (today's code). The profile's `pk=` records the kind of the array the site
   accessed, so a site that saw a generic array too is not packed. */
int e_pk_grp(const Q2Func *fn, const Q2Insn *in, int *kindp) {
  int i;
  if (in->rop != ROP_get_element && in->rop != ROP_put_element && in->rop != ROP_put_element_xfer) return 0;
  if (fn->prof == NULL) return 0;
  for (i = 0; i < fn->nprof; i++) {
    unsigned p;
    if (fn->prof[i].pc != in->pc) continue;
    if (fn->prof[i].elem & (Q2_ELEM_HOLEY | Q2_ELEM_TA | Q2_ELEM_OBJECT | Q2_ELEM_MIXED)) return 0;
    p = fn->prof[i].pk;
    if (p == Q2_PK_I32) { if (kindp) *kindp = 1; return E_GRP_PK_I32; }
    /* int32 and double storage both seen: an array widens from int32 to double and never back, so the double kind is the one the
       steady state runs on; an array still of int32 kind leaves at the entry check */
    if (p == Q2_PK_F64 || p == (Q2_PK_I32 | Q2_PK_F64)) { if (kindp) *kindp = 2; return E_GRP_PK_F64; }
    return 0;
  }
  return 0;
}

static int elem_region_ok(const Q2Func *fn, const Q2Insn *in) {
  int i;
  if (in->rop != ROP_get_element && in->rop != ROP_put_element &&
      in->rop != ROP_put_element_xfer)
    return 0;
  if (in->nuse < (in->rop == ROP_get_element ? 2 : 3)) return 0;
  if (fn->prof == NULL) return 0;
  for (i = 0; i < fn->nprof; i++) {
    if (fn->prof[i].pc != in->pc) continue;
    /* An array whose storage kind was recorded: it is a dense region only when the site never saw
       packed storage (the dense entry check refuses a non-zero kind byte). A site that saw both
       packed kinds saw the storage change, so no single entry check holds for the whole loop and
       it is no region either; a site that saw a packed kind and the generic one keeps the dense
       route, which refuses a packed array at run time and takes the single-access helper's path. */
    if ((fn->prof[i].pk & (Q2_PK_I32 | Q2_PK_F64)) != 0 && e_pk_grp(fn, in, NULL) == 0) {
      unsigned packed = fn->prof[i].pk & (Q2_PK_I32 | Q2_PK_F64);
      if (packed == (Q2_PK_I32 | Q2_PK_F64)) return 0;
    }
    /* A typed array of one class: reads and stores are numbers by construction. */
    if (e_ta_mix(fn, in)) return 1;
    if ((fn->prof[i].elem & Q2_ELEM_TA) != 0)
      return e_ta_class(fn, in) != 0 && (fn->prof[i].elem & (Q2_ELEM_HOLEY | Q2_ELEM_OBJECT | Q2_ELEM_MIXED)) == 0;
    /* No miss and no typed array was seen. A read may yield any element (a number or an
       object); a store is a region access only for numbers, since the inline store replaces
       an element without releasing a reference. */
    if (fn->prof[i].elem == 0 ||
        (fn->prof[i].elem & (Q2_ELEM_HOLEY | Q2_ELEM_TA)) != 0)
      return 0;
    if (in->rop == ROP_get_element) return 1;
    return (fn->prof[i].elem & (Q2_ELEM_INT | Q2_ELEM_FLOAT | Q2_ELEM_BOOL)) != 0 &&
           (fn->prof[i].elem & (Q2_ELEM_OBJECT | Q2_ELEM_MIXED)) == 0;
  }
  return 0;
}

/* A global read the profile executed: the cache cell either hits or the body leaves at the
   read (the generic body does the lookup, which can throw or run a getter), so it is no
   safepoint. */
static int e_facts_virtual_planning;
static int global_exit_ok(const Q2Func *fn, const Q2Insn *in) {
  int ns = 0;
  uint64_t shapes[4];
  if (in->rop != ROP_get_global || in->narg < 4 || in->arg[3].kind != 's' ||
      (unsigned)in->arg[3].val == REG_IC_NONE ||
      getenv("QJS_AOT_NOGLOBALEXIT") != NULL)
    return 0;
  /* Filled at exactly one generation of the global object in the profiled run: the cell holds
     unless the global object changes, which that run did not see. */
  {
    int osite;
    const uint8_t *dg = e_site_dg(fn, (int)in->arg[3].val, &osite);
    if (!qjs_aot_prof_site(dg, osite, &ns, shapes)) {
      if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "    global_exit_ok pc %d: no site profile (site %d)\n", in->pc, (int)in->arg[3].val);
      return 0;
    }
    if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "    global_exit_ok pc %d: ns=%d\n", in->pc, ns);
  }
  /* A site that ran many times and was filled only a couple of times saw the global object
     change at startup, not in its steady state. */
  {
    /* The sampler lands on the op after the one it charges, so the next op's count stands in for a read that
       has none of its own. */
    unsigned long long cnt = qjs_aot_prof_pc_count(e_dg(fn, in), in->opc);
    if (cnt == 0) cnt = qjs_aot_prof_pc_count(e_dg(fn, in), in->onext);
    if (ns == 1 && cnt == 0 && fn->nvweb == 0 && !e_facts_virtual_planning)
      return 0; /* (the profile has no sample here; with unmade objects a cold read leaves the same way) */
    /* (ns == 0: the cell was never filled with a shape in the profiled run, e.g. a global found through the global cells; the read
       still hits its cell or leaves, so a site the run executed is as good as one filled once) */
    return ns <= 1 || (ns <= 3 && cnt >= 16384);
  }
}

/* The receiver of a region access, through the forwarded copies recorded so far. */
static int region_recv(const Q2Func *fn, const EFacts *f, const Q2Insn *in) {
  int rv = (int)in->use[0];
  while (rv >= 0 && rv < fn->nvalues && fn->values[rv].insn >= 0 &&
         f->fwd[fn->values[rv].insn] != Q2_NO_VALUE)
    rv = (int)f->fwd[fn->values[rv].insn];
  return rv;
}

/* Whether the instruction is a safepoint, ignoring forwarding (a forwarded load is
   never one): the classification `transfer` applies, for the loop eligibility test. */
int qjs_aot_layout_site(const uint8_t dg[16], int site, int *layout, int *slot);
/* A method read (get_field2 at a site that read from the direct prototype) in a function with polymorphic arms, outside every group: served from the
   method table or the cache walk, and a miss leaves the body, so it is no safepoint (see EFacts.pmexit). */
static int pm_exit_load(const Q2Func *fn, EFacts *f, const Q2Insn *in, const SiteRef *ref, int nr, int grouped_exit) {
  int osite_p, lay_p = 0, slot_p = 0;
  const uint8_t *dg_p;
  if (!grouped_exit || !e_facts_pm_exit_on || nr != 1 || ref[0].site < 0 || !recv_groupable(ref[0].recv) || in->own != 0 || in->rop != ROP_get_field2)
    return 0;
  dg_p = e_site_dg(fn, ref[0].site, &osite_p);
  return dg_p != NULL && qjs_aot_prof_site_proto(dg_p, osite_p) && !qjs_aot_layout_site(dg_p, osite_p, &lay_p, &slot_p) &&
         (getenv("QJS_AOT_NOMULTIRECV") != NULL || !qjs_aot_prof_site_multirecv(dg_p, osite_p)) &&
         e_facts_site_group(f, ref[0].site) < 0 && !e_facts_site_poly(f, ref[0].site);
}

/* A plain global store of a copied callee (`__SINK__ += v` in a callee) that the profile ran: the store goes through the cell the global
   cache holds, or the copy leaves before it and the callee resumes there (the generic body stores), so it runs no JavaScript and is no
   safepoint. QJS_AOT_NOCOPYPUTG=1 turns it off. */
int e_copy_put_global_ok(const struct JSAotGenFunc *cg, const Q2Insn *in) {
  return in->rop == ROP_put_global && in->narg >= 3 && in->arg[0].kind == 'a' && in->arg[0].off >= 0 && in->arg[1].kind == 'r' &&
         (int)in->arg[2].val == 0 && !qjs_aot_prof_unexecuted(cg->digest, in->opc >= 0 ? in->opc : in->pc) &&
         getenv("QJS_AOT_NOCOPYPUTG") == NULL;
}
static int global_store_exit_ok(const Q2Func *fn, const Q2Insn *in) {
  return in->own > 0 && in->own <= fn->ninl && fn->inl != NULL && e_copy_put_global_ok(fn->inl[in->own - 1].g, in);
}

static int is_safepoint(const Q2Func *fn, EFacts *f, const Q2Insn *in, int grouped_exit) {
  int kind = insn_kind(in);
  if (grouped_exit && elem_region_ok(fn, in)) return 0;
  if (grouped_exit && global_exit_ok(fn, in)) return 0;
  if (grouped_exit && global_store_exit_ok(fn, in)) return 0;
  if (grouped_exit && e_copy_objis_site(fn, in)) return 0;
  if (grouped_exit && pure_call_ok(fn, in)) return 0;
  if (kind == E_SK_FIELD) {
    SiteRef ref[2];
    int nr = site_refs(in, ref), r, grouped = nr > 0;
    if (!grouped_exit) grouped = 0;
    for (r = 0; r < nr; r++)
      if (ref[r].site < 0 || !(recv_groupable(ref[r].recv) || ref[r].slot) ||
          (e_facts_site_group(f, ref[r].site) < 0 &&
           !(e_facts_poly_on && nr == 1 && ref[r].recv >= 0 && e_facts_poly_op(in) &&
             e_facts_site_poly(f, ref[r].site))))
        grouped = 0;
    if (!grouped && pm_exit_load(fn, f, in, ref, nr, grouped_exit)) grouped = 1;
    kind = grouped ? E_SK_NOJS : E_SK_SAFE;
  }
  /* A push or pop writes the array's count: a loop holding an array region in locals must not be
     hoisted over it, so it stays a safepoint here (transfer drops the region facts at it). */
  if (kind == E_SK_SAFE && grouped_exit && in->op == Q2_OP_CALL &&
      e_intrinsic_lowerable(fn, in) && !e_arrayop_site(fn, in))
    kind = E_SK_NOJS;
  return kind == E_SK_SAFE;
}

int qjs_aot_layout_site(const uint8_t dg[16], int site, int *layout, int *slot);
int qjs_aot_layout_claim_of(int layout, int slot);
/* The contracted layout a group's shape is, or 0. Every own site of the group must be an own data
   access of the one layout (the group's sites all saw one shape, so a prototype read in it is a
   read of an object in that layout too). `*pure` is set when no site is a prototype read: the
   group is then contracted outright and consults no cache cell. The emitter decides the same way
   (see e_compute_group_layouts). */
int e_facts_group_layout(const Q2Func *fn, const EFacts *f, int g, int *pure) {
  const EGroup *gr;
  int q, lay = 0, nproto = 0;
  if (pure != NULL) *pure = 0;
  if (g < 0 || g >= f->ngroups) return 0;
  gr = &f->groups[g];
  if (gr->own || gr->nsites <= 0 || getenv("QJS_AOT_NOCONTRACT") != NULL) return 0;
  for (q = 0; q < gr->nsites; q++) {
    int osite, l = 0, sl = 0;
    const uint8_t *dg = e_site_dg(fn, gr->sites[q], &osite);
    if (e_facts_site_proto(f, gr->sites[q]) != 0) {
      nproto++;
      continue;
    }
    if (!qjs_aot_layout_site(dg, osite, &l, &sl) || (lay != 0 && lay != l)) return 0;
    lay = l;
  }
  if (pure != NULL) *pure = lay != 0 && nproto == 0;
  return lay;
}
int qjs_aot_store_xfer(const uint8_t dg[16], int site);
static int xfer_site(const Q2Func *fn, int site) {
  int osite;
  const uint8_t *dg = e_site_dg(fn, site, &osite);
  return dg != NULL && qjs_aot_store_xfer(dg, osite);
}
#define E_CLAIMG 4096
static int group_layout(const Q2Func *fn, const EFacts *f, int g) {
  return e_facts_group_layout(fn, f, g >= E_CLAIMG ? g - E_CLAIMG : g, NULL);
}

/* The earlier chain result that still holds `in`'s first link, or Q2_NO_VALUE: `in` is a grouped
   get_field_chain whose first link (receiver, atom) is current in the avail set as the first
   result of another chain. Only such a result is taken: it is a TAG local in every body. */
static Q2ValueId chain_fwd_value(
    const Q2Func *fn, const EFacts *f, const Q2Insn *in, const FactSet *s, const SiteRef *ref, int nr) {
  EKey k;
  Q2ValueId w;
  const Q2Insn *di;
  if ((in->rop != ROP_get_field_chain && in->rop != ROP_get_field_chain_own) || nr != 2 || in->ndef < 2)
    return Q2_NO_VALUE;
  if (ref[0].site < 0 || (unsigned)ref[0].site == REG_IC_NONE || ref[0].recv < 0 || ref[0].atom == 0 ||
      !recv_groupable(ref[1].recv) || e_facts_site_group(f, ref[0].site) < 0 ||
      e_facts_site_group(f, ref[1].site) < 0)
    return Q2_NO_VALUE;
  memset(&k, 0, sizeof(k));
  k.kind = E_K_FIELD;
  k.a = ref[0].recv;
  k.b = ref[0].atom;
  w = fs_get_avail(s, &k);
  if (w == Q2_NO_VALUE || w < 0 || w >= fn->nvalues || w == in->def[0] || fn->values[w].insn < 0) return Q2_NO_VALUE;
  di = &fn->insns[fn->values[w].insn];
  if ((di->rop != ROP_get_field_chain && di->rop != ROP_get_field_chain_own) || di->ndef < 2 || di->def[0] != w)
    return Q2_NO_VALUE;
  return w;
}

/* The writes of a local slot that insn_store does not describe as one location and value: the fused read-modify-write ops update
   their slot in memory; a checked or probing store and the TDZ ops write a slot the pass does not key, so they drop every local fact. */
static void apply_local_write_kills(FactSet *s, const Q2Insn *in) {
  if ((in->rop == ROP_local_rmw_branch || in->rop == ROP_local_rmw_imm) && in->narg > 1) {
    Access lk;
    memset(&lk, 0, sizeof(lk));
    lk.kind = E_K_LOCAL;
    lk.key.kind = E_K_LOCAL;
    lk.key.a = (int64_t)in->arg[1].val;
    apply_store_kills(s, &lk);
  } else if (in->rop == ROP_local_rmw_branch || in->rop == ROP_local_rmw_imm || in->rop == ROP_put_local_check ||
             in->rop == ROP_put_local_probe || in->rop == ROP_local_uninit || in->rop == ROP_local_check_init) {
    fs_kill(s, kp_any_local, NULL);
  }
}

static int transfer(const Q2Func *fn, EFacts *f, int insn, FactSet *s,
                    int grouped_exit) {
  const Q2Insn *in = &fn->insns[insn];
  apply_local_write_kills(s, in);
  /* A copy's prologue move (and its return move) makes the destination the same object as the source: what is known of one
     is known of the other. Only the facts are carried; the moves and their registers stay as they are. */
  if (in->op == Q2_OP_MOVE && in->own != 0 && in->ndef == 1 && in->nuse == 1 && getenv("QJS_AOT_NOMOVEFACTS") == NULL) {
    int n0 = s->nshape, n1 = s->navail, j;
    int sv = (int)in->use[0], dv = (int)in->def[0];
    for (j = 0; j < n0; j++)
      if (s->shape_val[j] == sv && fs_add_shape(s, dv, s->shape_grp[j]) < 0) return -1;
    for (j = 0; j < n1; j++) {
      EAvail a = s->avail[j];
      if ((a.key.kind == E_K_FIELD || a.key.kind == E_K_ELEM) && a.key.a == sv) {
        a.key.a = dv;
        if (fs_set_avail(s, &a.key, a.val) < 0) return -1;
      }
    }
  }
  Access ld, st;
  int kind = insn_kind(in);
  int have_ld = insn_load(in, &ld);
  int forwarded = 0;

  /* 1. A load of a location that still holds a value is a copy of it: no
     access, no shape check, no tag guard. */
  if (have_ld) {
    Q2ValueId w = fs_get_avail(s, &ld.key);
    if (w != Q2_NO_VALUE && w != ld.val) {
      f->fwd[insn] = w;
      f->nfwd++;
      forwarded = 1;
    }
  }
  if (forwarded) {
    /* The copy still has to be current in its register: the emitter stores a
       tagged value there. Nothing ran, so the instruction is no safepoint
       and no fact changes. */
    return 0;
  }

  /* A numeric element access on a dense array: its miss exits, so it is no safepoint; the
     receiver is a checked array afterwards. */
  if (grouped_exit && elem_region_ok(fn, in)) {
    int rv = region_recv(fn, f, in);
    kind = E_SK_NOJS;
    f->elemreg[insn] = 1;
    f->miss_exits[insn] = 1;
    if (rv >= 0 && rv < fn->nvalues) {
      /* the fact names the region's class (0: a dense array, 1..12: a typed array's class,
         101/102: a packed array of int32/float64 elements): the locals hold one array kind at a
         time, so a second access to the same receiver in the same kind needs no entry */
      int cls = e_ta_class(fn, in);
      if (cls == 0) {
        int pk = 0;
        if (e_pk_grp(fn, in, &pk) != 0) cls = 100 + pk;
        else if (e_ta_mix(fn, in)) cls = -E_GRP_MIX32;
      }
      if (fs_has_shape(s, E_ARRV(rv), cls)) {
        f->arrskip[insn] = 1;
        if (in->nuse > 1 && fs_has_shape(s, E_ARRV(rv), E_BNDGRP + (int)fcanon(in->use[1]))) f->bndskip[insn] = 1;
      } else {
        fs_drop_val(s, E_ARRV(rv));
        if (fs_add_shape(s, E_ARRV(rv), cls) < 0) return -1;
      }
      if (in->nuse > 1 && fs_add_shape(s, E_ARRV(rv), E_BNDGRP + (int)fcanon(in->use[1])) < 0) return -1;
      if (cls == 0 && (in->rop == ROP_put_element || in->rop == ROP_put_element_xfer)) {
        Access os;
        if (insn_store(in, &os) && os.kind == E_K_ELEM) {
          Q2ValueId w = fs_get_avail(s, &os.key);
          if (w != Q2_NO_VALUE) f->oldelem[insn] = (int32_t)w + 1;
        }
      }
      f->arr_used[rv] = 1;
      if (cls == 101 || cls == 102) f->arr_pk[rv] = 1;   /* a packed region: it has its own storage locals */
    }
  }

  if (grouped_exit && global_exit_ok(fn, in)) {
    kind = E_SK_NOJS;
    f->miss_exits[insn] = 1;
  }
  if (grouped_exit && global_store_exit_ok(fn, in)) {
    kind = E_SK_NOJS;
    f->miss_exits[insn] = 1;
  }
  if (grouped_exit && e_copy_objis_site(fn, in)) {
    kind = E_SK_NOJS;
    f->miss_exits[insn] = 1;
  }

  /* A call whose callees all have safepoint-free inline bodies: the body runs in place or
     the call exits, so no JS ran. What the callee may have stored dies with the loaded
     values; the shape, cache-cell and array facts stay. */
  if (grouped_exit && pure_call_ok(fn, in)) {
    kind = E_SK_NOJS;
    f->purecall[insn] = 1;
    f->miss_exits[insn] = 1;
    fs_kill(s, kp_safepoint, NULL);
  }

  if (grouped_exit && pure_ctor_ok(fn, in)) {
    kind = E_SK_NOJS;
    fs_kill(s, kp_safepoint, NULL);
  }

  /* A field access is no safepoint only when every site it uses is grouped:
     only then is its miss an exit. */
  if (kind == E_SK_FIELD) {
    SiteRef ref[2];
    int nr = site_refs(in, ref), r, grouped = nr > 0;
    /* Without `grouped_exit` a grouped access is a safepoint: its miss
       continues into the generic lowering instead of exiting, so whatever it
       ran may have broken every fact. The continuing-miss mode of the speculative body is this one. */
    if (!grouped_exit) grouped = 0;
    for (r = 0; r < nr; r++)
      if (ref[r].site < 0 || !(recv_groupable(ref[r].recv) || ref[r].slot) ||
          (e_facts_site_group(f, ref[r].site) < 0 &&
           !(e_facts_poly_on && nr == 1 && ref[r].recv >= 0 && e_facts_poly_op(in) &&
             e_facts_site_poly(f, ref[r].site))))
        grouped = 0;
    if (!grouped && pm_exit_load(fn, f, in, ref, nr, grouped_exit)) {
      grouped = 1;
      f->pmexit[insn] = 1;
    }
    kind = grouped ? E_SK_NOJS : E_SK_SAFE;
    f->miss_exits[insn] = (uint8_t)grouped;
  }

  /* An intrinsic call (a builtin on numbers) cannot run JS: with the exit
     fallback it is no safepoint, so the facts survive it. Without
     `grouped_exit` its miss would continue into the real call. */
  if (kind == E_SK_SAFE && grouped_exit && in->op == Q2_OP_CALL &&
      e_intrinsic_lowerable(fn, in)) {
    kind = E_SK_NOJS;
    f->miss_exits[insn] = 1;
    /* An array push or pop runs no JS and changes no shape, but it writes the array: its count and
       `length` slot, and the element at the end. Every loaded value and element is stale, and the base
       and count a region holds in locals no longer describe the array (a pop leaves the count too
       large). The object shape facts stay. */
    if (e_arrayop_site(fn, in)) {
      int z, w = 0;
      fs_kill(s, kp_safepoint, NULL);
      for (z = 0; z < s->nshape; z++) {
        if (s->shape_val[z] >= E_ARRV(0) && s->shape_val[z] < E_CELLV(0)) continue;
        s->shape_val[w] = s->shape_val[z];
        s->shape_grp[w] = s->shape_grp[z];
        w++;
      }
      s->nshape = w;
    }
  }

  /* 2. A guarded access of a receiver whose shape is known skips its tag and
     shape test; either way the shape is known afterwards. */
  if (kind != E_SK_SAFE) {
    SiteRef ref[2];
    int nr = site_refs(in, ref), r;
    Q2ValueId cw = chain_fwd_value(fn, f, in, s, ref, nr);
    if (cw != Q2_NO_VALUE) f->cfwd[insn] = (int32_t)cw + 1;
    for (r = 0; r < nr; r++) {
      int g = ref[r].site >= 0 ? e_facts_site_group(f, ref[r].site) : -1;
      int rv;
      if (g < 0 || !recv_groupable(ref[r].recv)) continue;
      f->access[insn] = 1;
      if (cw != Q2_NO_VALUE) {
        /* The first link is not executed: nothing is learned of its receiver. The second link's
           receiver is the earlier result, whose shape fact (if it still holds) skips the test. */
        if (r == 0) {
          f->skip[insn] |= 1;
          f->cellskip[insn] |= 1;
          continue;
        }
        if (fs_has_shape(s, cw, g)) {
          f->skip[insn] |= 2;
          f->nskip++;
        }
        if (fs_add_shape(s, cw, g) < 0) return -1;
        if (fs_add_shape(s, in->def[0], g) < 0) return -1;
        if (fs_has_shape(s, E_CELLV(ref[r].site), g)) f->cellskip[insn] |= 2;
        if (fs_add_shape(s, E_CELLV(ref[r].site), g) < 0) return -1;
        continue;
      }
      /* A receiver that is a forwarded copy of another value is that value. */
      rv = ref[r].recv == E_RECV_THIS ? E_THISV : (int)ref[r].recv;
      while (rv >= 0 && rv < E_THISV && rv < fn->nvalues && fn->values[rv].insn >= 0 &&
             f->fwd[fn->values[rv].insn] != Q2_NO_VALUE)
        rv = (int)f->fwd[fn->values[rv].insn];
      /* The receiver copy a fused `this.f` read defines is `this`. */
      if (rv >= 0 && rv < E_THISV && rv < fn->nvalues && fn->values[rv].insn >= 0) {
        const Q2Insn *di = &fn->insns[fn->values[rv].insn];
        if ((di->rop == ROP_get_this_field || di->rop == ROP_get_this_field2) && di->ndef == 2 &&
            di->def[1] == (Q2ValueId)rv)
          rv = E_THISV;
      }
      if (fs_has_shape(s, rv, g)) {
        f->skip[insn] |= (uint8_t)(1u << r);
        f->nskip++;
      } else if (fs_has_shape(s, rv, E_CLAIMG + g)) {
        f->claimskip[insn] |= (uint8_t)(1u << r);
      }
      /* a transition store leaves the receiver in the shape of whichever branch ran (the group's overwrite or the cached add), so it proves nothing */
      if (!(ref[r].is_store && ref[r].site >= 0 && xfer_site(fn, ref[r].site)) && fs_add_shape(s, rv, g) < 0) return -1;
      if (!ref[r].is_store && in->ndef == nr && r < in->ndef && in->def[r] != Q2_NO_VALUE &&
          in->def[r] < E_ARRV(0)) {
        int l = 0, sl = 0, osite, own = group_layout(fn, f, g), cl = 0, gg;
        const uint8_t *dg = e_site_dg(fn, ref[r].site, &osite);
        if (own != 0 && e_facts_site_proto(f, ref[r].site) == 0 && qjs_aot_layout_site(dg, osite, &l, &sl) &&
            l == own)
          cl = qjs_aot_layout_claim_of(l, sl);
        if (cl != 0 && (unsigned)in->def[r] < (unsigned)fn->nvalues) {
          /* the body trusts this load: it depends on the holder's bit, and on the loaded object's
             layout too when the promise names one */
          f->vclaim[in->def[r]] = (uint8_t)cl;
          f->claimdeps |= 1ULL << (l - 1);
          if ((cl & 0x80) == 0 && (cl & 0x3f) != 0) f->claimdeps |= 1ULL << ((cl & 0x3f) - 1);
        }
        if (cl >= 1 && cl <= 63)
          for (gg = 0; gg < f->ngroups; gg++)
            if (group_layout(fn, f, gg) == cl && fs_add_shape(s, in->def[r], E_CLAIMG + gg) < 0) return -1;
        /* never null: the value is an object of that layout, whatever the test was */
        if ((cl & 0xC0) == 0x40)
          for (gg = 0; gg < f->ngroups; gg++)
            if (group_layout(fn, f, gg) == (cl & 0x3f) && fs_add_shape(s, in->def[r], gg) < 0) return -1;
      }
      if (ref[r].is_store && in->rop == ROP_put_field && in->extcall == 0 && nr == 1) {
        int pure = 0, lay = e_facts_group_layout(fn, f, g, &pure);
        if (lay != 0 && pure) {
          f->noproto[insn] = fs_has_shape(s, E_NOPROTOV(lay), g) ? 2 : 1;
          if (fs_add_shape(s, E_NOPROTOV(lay), g) < 0) return -1;
          /* The store drops the prototype test on the promise that no object of the layout is a prototype (an object that becomes
             one breaks the layout): the entry must refuse a body whose layout is already broken, as for a claimed load. Otherwise a
             prototype made before the first entry (a fact group's watched object, Object.create(o)) takes the direct store and the
             watchpoints never see it. */
          if (lay >= 1 && lay <= 63) f->claimdeps |= 1ULL << (lay - 1);
        }
      }
      /* The site's own cell: a cell fact is held with the shape facts under a value no
         receiver has, and dies with them at a safepoint. */
      if (fs_has_shape(s, E_CELLV(ref[r].site), g)) f->cellskip[insn] |= (uint8_t)(1u << r);
      if (fs_add_shape(s, E_CELLV(ref[r].site), g) < 0) return -1;
    }
  }

  /* 3. A load makes its result current for the location. */
  if (have_ld) {
    if (fs_set_avail(s, &ld.key, ld.val) < 0) return -1;
  } else if (kind != E_SK_SAFE) {
    /* A chained read leaves its first link's value current for that link's location. */
    SiteRef ref[2];
    int nr = site_refs(in, ref);
    if (nr == 2 && in->ndef >= 2 && !ref[0].is_store && ref[0].site >= 0 &&
        (unsigned)ref[0].site != REG_IC_NONE && ref[0].recv >= 0 && ref[0].atom != 0) {
      EKey k;
      memset(&k, 0, sizeof(k));
      k.kind = E_K_FIELD;
      k.a = ref[0].recv;
      k.b = ref[0].atom;
      if (fs_set_avail(s, &k, in->def[0]) < 0) return -1;
    }
  }

  /* 4. A store kills what it may have changed, then defines its own
     location. */
  if (insn_store(in, &st)) {
    if (st.kind == E_K_FIELD) {
      Q2ValueId ov = fs_get_avail(s, &st.key);
      if (ov != Q2_NO_VALUE && ov >= 0 && ov < fn->nvalues) {
        int z;
        f->oldval[insn] = (int32_t)ov + 1;
        for (z = 0; z < s->nshape; z++)
          if (s->shape_val[z] == ov && s->shape_grp[z] >= 0) {
            f->oldobj[insn] = 1;
            break;
          }
      }
    }
    /* The load and store helpers are disjoint by opcode, so a store is never
       also the load handled above. */
    apply_store_kills(s, &st);
    /* A store into a typed array converts the value (wraps, clamps, rounds to a float): the element
       does not hold the stored value, so the location is not made current by it. */
    if (!(st.kind == E_K_ELEM && (e_ta_class(fn, in) || e_ta_mix(fn, in))) && fs_set_avail(s, &st.key, st.val) < 0) return -1;
  }

  /* 5. A safepoint loses every shape and every location, except
     `this`. It applies after the instruction's own load or store, so an
     ungrouped read does not leave a fact behind either: its miss may have run
     a getter. */
  if (kind == E_SK_SAFE) {
    if (getenv("QJS_AOT_DEBUG_SAFEPOINTS")) {
      char nm[64];
      e_rop_name(in->rop, nm, sizeof(nm));
      fprintf(stderr, "safepoint %s %s@%d\n", fn->g->name, nm, in->pc);
    }
    f->thislay[insn] = 0;
    if (in->rop == ROP_call_method && in->narg > 2) {
      int i;
      for (i = 0; i < s->nshape; i++) {
        int lay;
        if (s->shape_val[i] != in->argval[2] || s->shape_val[i] >= E_ARRV(0) || s->shape_grp[i] >= E_CLAIMG) continue;
        lay = group_layout(fn, f, s->shape_grp[i]);
        if (lay != 0) { f->thislay[insn] = (uint8_t)lay; break; }
      }
    }
    fs_kill(s, kp_safepoint, NULL);
    f->laymask[insn] = 0;
    if (in->rop == ROP_call || in->rop == ROP_call_method) {
      int i, n = 0;
      for (i = 0; i < s->nshape; i++) {
        int lay = s->shape_val[i] < E_ARRV(0) ? group_layout(fn, f, s->shape_grp[i]) : 0;
        if (lay == 0) continue;
        s->shape_val[n] = s->shape_val[i];
        s->shape_grp[n++] = s->shape_grp[i];
        f->laymask[insn] |= 1ULL << (lay - 1);
      }
      s->nshape = n;
    } else {
      s->nshape = 0;
    }
  }
  return 0;
}

/* ---- loop hoisting of shape checks ------------------------------
   A natural loop with one back edge target (its header), a unique outside
   predecessor P that has no other successor, and no safepoint in its body can have
   the shape checks of its grouped accesses done once, at the end of P: nothing in
   the body can change a shape, so the fact holds throughout. A hoisted check that
   fails exits at the header's pc with the header's live-in set (the loop has not
   run, so nothing needs undoing). The accesses in the loop then skip their receiver
   test. Only receivers defined outside the loop qualify. Loads are not
   hoisted: a hoisted load needs a new value in the IR (deferred). */
static int in_loop(const uint8_t *loop, int b) { return b >= 0 && loop[b]; }

static const char *e_dbg_hex(const Q2Func *fn) {
  static char b[40][9];
  static int n;
  char *o = b[n++ % 40];
  snprintf(o, 9, "%02x%02x%02x%02x", fn->g->digest[0], fn->g->digest[1], fn->g->digest[2], fn->g->digest[3]);
  return o;
}
static int plan_hoists(const Q2Func *fn, EFacts *out, int grouped_exit) {
  int b, bi, k, q, p;
  uint8_t *loop = calloc((size_t)(fn->nblocks > 0 ? fn->nblocks : 1), 1);
  int *stack = malloc(sizeof(int) * (size_t)(fn->nblocks > 0 ? fn->nblocks : 1));
  if (loop == NULL || stack == NULL) {
    free(loop);
    free(stack);
    return -1;
  }
  if (getenv("QJS_AOT_NOHOIST") != NULL) goto done;
  for (b = 0; b < fn->nblocks; b++) {
    const Q2Block *lt = &fn->blocks[b];
    int si;
    for (si = 0; si < lt->nsucc && si < 2; si++) {
      int h = lt->succ_block[si], sp = 0, pre = -1, npre = 0, safe = 1, callsonly = 0;
      if (h < 0 || h >= fn->nblocks || !q2_is_back_edge(fn, b, h)) continue;
      /* a loop whose back edge starts in a resumed part has no preheader on the path that enters it */
      if (lt->resume) continue;
      /* the natural loop of the back edge b -> h */
      memset(loop, 0, (size_t)fn->nblocks);
      loop[h] = 1;
      /* every back edge to this header belongs to the one loop */
      for (p = 0; p < fn->blocks[h].npreds; p++) {
        int pb = fn->blocks[h].preds[p];
        if (pb < 0 || fn->rpo_pos[pb] < 0 || loop[pb] || !q2_is_back_edge(fn, pb, h)) continue;
        loop[pb] = 1;
        stack[sp++] = pb;
      }
      if (!loop[b]) {
        loop[b] = 1;
        stack[sp++] = b;
      }
      while (sp > 0) {
        int x = stack[--sp];
        for (p = 0; p < fn->blocks[x].npreds; p++) {
          int pb = fn->blocks[x].preds[p];
          if (pb < 0 || loop[pb] || fn->rpo_pos[pb] < 0) continue;
          loop[pb] = 1;
          stack[sp++] = pb;
        }
      }
      {
        int z, seen = 0;
        for (z = 0; z < out->nloops; z++)
          if (out->loop_hdr[z] == h) seen = 1;
        if (seen) continue;
      }
      /* the unique outside predecessor */
      for (p = 0; p < fn->blocks[h].npreds; p++) {
        int pb = fn->blocks[h].preds[p];
        if (pb < 0 || fn->rpo_pos[pb] < 0 || loop[pb]) continue;
        pre = pb;
        npre++;
      }
      /* The check is emitted on the edge into the header, so the preheader may
         have another successor (a rotated loop is entered by a branch). */
      if (npre != 1) {
        if (getenv("QJS_AOT_DEBUG_LOOPS")) {
          int z;
          fprintf(stderr, "loop %s hdr %d npre %d preds:", fn->g->name, h, npre);
          for (z = 0; z < fn->blocks[h].npreds; z++)
            fprintf(stderr, " %d%s", fn->blocks[h].preds[z], loop[fn->blocks[h].preds[z]] ? "(in)" : "");
          fprintf(stderr, " nblocks=%d resume=%d\n", fn->nblocks, fn->blocks[h].resume);
        }
        continue;
      }
      /* no safepoint in the body, or only calls: the shape facts of a contracted layout survive
         those (see `laymask`) and nothing else does */
      for (bi = 0; bi < fn->nblocks && safe; bi++) {
        if (!loop[bi]) continue;
        for (k = 0; k < fn->blocks[bi].ninsns; k++) {
          const Q2Insn *si = &fn->insns[fn->blocks[bi].first_insn + k];
          /* Negative control: "unsafe" hoists past a safepoint. */
          if (is_safepoint(fn, out, si, grouped_exit) && getenv("QJS_AOT_HOIST_CONTROL_SAFE") == NULL) {
            if (si->rop == ROP_call || si->rop == ROP_call_method) {
              if (getenv("QJS_AOT_DEBUG_LOOPS")) fprintf(stderr, "loop %s hdr %d has a call at pc %d (own %d, inlg %d, xpc %d)\n", e_dbg_hex(fn), h, si->pc, si->own, si->inlg, si->xpc);
              callsonly = 1;
              continue;
            }
            if (getenv("QJS_AOT_DEBUG_LOOPS")) {
              char nm[64];
              e_rop_name(si->rop, nm, sizeof(nm));
              fprintf(stderr, "loop %s hdr %d blocked by %s@%d\n", e_dbg_hex(fn), h, nm, si->pc);
            }
            safe = 0;
            break;
          }
        }
      }
      if (!safe) continue;
      /* a header with several back edges keeps one record, the strictest */
      {
        int z, dup_hdr = 0;
        for (z = 0; z < out->nloops; z++)
          if (out->loop_hdr[z] == h) dup_hdr = 1;
        if (dup_hdr && callsonly) continue;
        if (!dup_hdr && callsonly && getenv("QJS_AOT_NOCONTRACT") != NULL) continue;
      }
      /* record the loop for the facts that survive it */
      if (out->nloops == out->loop_cap) {
        int nc = out->loop_cap ? out->loop_cap * 2 : 8;
        int *a1 = realloc(out->loop_hdr, sizeof(int) * (size_t)nc);
        int *a2 = realloc(out->loop_pre, sizeof(int) * (size_t)nc);
        uint8_t **a3 = realloc(out->loop_mem, sizeof(*a3) * (size_t)nc);
        uint8_t *a4 = realloc(out->loop_calls, (size_t)nc);
        if (!a1 || !a2 || !a3 || !a4) {
          free(loop);
          free(stack);
          return -1;
        }
        out->loop_hdr = a1;
        out->loop_pre = a2;
        out->loop_mem = a3;
        out->loop_calls = a4;
        out->loop_cap = nc;
      }
      out->loop_calls[out->nloops] = (uint8_t)callsonly;
      if (getenv("QJS_AOT_DEBUG_LOOPS")) fprintf(stderr, "loop %s hdr %d accepted calls=%d\n", e_dbg_hex(fn), h, callsonly);
      out->loop_hdr[out->nloops] = h;
      out->loop_pre[out->nloops] = pre;
      out->loop_mem[out->nloops] = malloc((size_t)fn->nblocks);
      if (out->loop_mem[out->nloops] == NULL) {
        free(loop);
        free(stack);
        return -1;
      }
      memcpy(out->loop_mem[out->nloops], loop, (size_t)fn->nblocks);
      out->nloops++;
      /* the cache cells of the grouped sites in the loop: checked once on the edge into the
         loop (and at an OSR entry), so no access in it tests its cell (group code
         -1000 - group, value = site) */
      for (bi = 0; bi < fn->nblocks && !callsonly; bi++) {
        if (!loop[bi]) continue;
        for (k = 0; k < fn->blocks[bi].ninsns; k++) {
          const Q2Insn *in = &fn->insns[fn->blocks[bi].first_insn + k];
          SiteRef ref[2];
          int nr = site_refs(in, ref), r;
          for (r = 0; r < nr; r++) {
            int g, dup = 0, z, hot = 0;
            if (ref[r].site < 0 || ref[r].recv < 0) continue;
            g = e_facts_site_group(out, ref[r].site);
            if (g < 0 || e_facts_site_proto(out, ref[r].site)) continue;
            for (z = 0; z < out->nsites; z++)
              if (out->sites[z].site == ref[r].site) hot = out->sites[z].hot;
            if (!hot) continue;
            for (q = 0; q < out->nhoist; q++)
              if (out->hoist_hdr[q] == h && out->hoist_val[q] == ref[r].site &&
                  out->hoist_grp[q] == -1000 - g)
                dup = 1;
            if (dup) continue;
            if (out->nhoist == out->hoist_cap) {
              int nc = out->hoist_cap ? out->hoist_cap * 2 : 8;
              int *a1 = realloc(out->hoist_hdr, sizeof(int) * (size_t)nc);
              int *a2 = realloc(out->hoist_pre, sizeof(int) * (size_t)nc);
              int *a3 = realloc(out->hoist_val, sizeof(int) * (size_t)nc);
              int *a4 = realloc(out->hoist_grp, sizeof(int) * (size_t)nc);
              if (!a1 || !a2 || !a3 || !a4) {
                free(loop);
                free(stack);
                return -1;
              }
              out->hoist_hdr = a1;
              out->hoist_pre = a2;
              out->hoist_val = a3;
              out->hoist_grp = a4;
              out->hoist_cap = nc;
            }
            out->hoist_hdr[out->nhoist] = h;
            out->hoist_pre[out->nhoist] = pre;
            out->hoist_val[out->nhoist] = ref[r].site;
            out->hoist_grp[out->nhoist] = -1000 - g;
            out->nhoist++;
          }
        }
      }
      /* the receivers of numeric element accesses that are defined outside the loop: the array
         check and the loads of its base pointer and count are hoisted (group -2) */
      for (bi = 0; bi < fn->nblocks && !callsonly; bi++) {
        if (!loop[bi]) continue;
        for (k = 0; k < fn->blocks[bi].ninsns; k++) {
          const Q2Insn *in = &fn->insns[fn->blocks[bi].first_insn + k];
          Q2ValueId v;
          int db, dup = 0;
          int agrp;
          if (!grouped_exit || !elem_region_ok(fn, in)) continue;
          v = in->use[0];
          if (v >= (Q2ValueId)fn->nvalues) continue;
          db = fn->values[v].block;
          if (db < 0 || in_loop(loop, db)) continue;
          /* -2: a dense array; -100 - c: a typed array of class c (1..12); -121/-122: a packed
             array of int32/float64 elements. A site whose profile saw packed storage never gets -2:
             the dense entry check refuses any array with a non-zero kind byte, so the loop would
             leave on its first iteration. elem_region_ok already refused a site that saw both
             kinds, so reaching here with a packed site means exactly one kind. */
          agrp = e_ta_class(fn, in) ? -100 - e_ta_class(fn, in) : -2;
          if (e_pk_grp(fn, in, NULL) != 0) agrp = e_pk_grp(fn, in, NULL);
          else if (e_ta_mix(fn, in)) agrp = E_GRP_MIX32;
          for (q = 0; q < out->nhoist; q++)
            if (out->hoist_hdr[q] == h && out->hoist_val[q] == (int)v && out->hoist_grp[q] == agrp) dup = 1;
          if (dup) continue;
          if (out->nhoist == out->hoist_cap) {
            int nc = out->hoist_cap ? out->hoist_cap * 2 : 8;
            int *a1 = realloc(out->hoist_hdr, sizeof(int) * (size_t)nc);
            int *a2 = realloc(out->hoist_pre, sizeof(int) * (size_t)nc);
            int *a3 = realloc(out->hoist_val, sizeof(int) * (size_t)nc);
            int *a4 = realloc(out->hoist_grp, sizeof(int) * (size_t)nc);
            if (!a1 || !a2 || !a3 || !a4) {
              free(loop);
              free(stack);
              return -1;
            }
            out->hoist_hdr = a1;
            out->hoist_pre = a2;
            out->hoist_val = a3;
            out->hoist_grp = a4;
            out->hoist_cap = nc;
          }
          out->hoist_hdr[out->nhoist] = h;
          out->hoist_pre[out->nhoist] = pre;
          out->hoist_val[out->nhoist] = (int)v;
          out->hoist_grp[out->nhoist] = agrp;
          out->nhoist++;
          out->arr_used[v] = 1;
        }
      }
      /* the receivers of grouped accesses that are defined outside the loop */
      for (bi = 0; bi < fn->nblocks; bi++) {
        if (!loop[bi]) continue;
        for (k = 0; k < fn->blocks[bi].ninsns; k++) {
          const Q2Insn *in = &fn->insns[fn->blocks[bi].first_insn + k];
          SiteRef ref[2];
          int nr = site_refs(in, ref), r;
          if (insn_kind(in) != E_SK_FIELD) continue;
          for (r = 0; r < nr; r++) {
            int g, dup = 0, db;
            Q2ValueId v;
            if (ref[r].site < 0 || !recv_groupable(ref[r].recv)) continue;
            g = e_facts_site_group(out, ref[r].site);
            if (g < 0) continue;
            if (callsonly && group_layout(fn, out, g) == 0) {
              if (getenv("QJS_AOT_DEBUG_LOOPS")) fprintf(stderr, "  hoist skip: group %d not contracted\n", g);
              continue;
            }
            if (ref[r].recv == E_RECV_THIS) {
              v = E_THISV; /* `this` is fixed for the activation, so always outside the loop */
            } else {
              v = (Q2ValueId)ref[r].recv;
              if (v >= (Q2ValueId)fn->nvalues) continue;
              db = fn->values[v].block;
              if (db < 0 || in_loop(loop, db)) {
                if (getenv("QJS_AOT_DEBUG_LOOPS") && callsonly) fprintf(stderr, "  hoist skip: v%d defined in loop block %d\n", (int)v, db);
                continue;
              }
            }
            if (getenv("QJS_AOT_DEBUG_LOOPS") && callsonly) fprintf(stderr, "  hoist v%d group %d\n", (int)v, g);
            for (q = 0; q < out->nhoist; q++)
              if (out->hoist_hdr[q] == h && out->hoist_val[q] == v && out->hoist_grp[q] == g) dup = 1;
            if (dup) continue;
            if (out->nhoist == out->hoist_cap) {
              int nc = out->hoist_cap ? out->hoist_cap * 2 : 8;
              int *a1 = realloc(out->hoist_hdr, sizeof(int) * (size_t)nc);
              int *a2 = realloc(out->hoist_pre, sizeof(int) * (size_t)nc);
              int *a3 = realloc(out->hoist_val, sizeof(int) * (size_t)nc);
              int *a4 = realloc(out->hoist_grp, sizeof(int) * (size_t)nc);
              if (!a1 || !a2 || !a3 || !a4) {
                free(loop);
                free(stack);
                return -1;
              }
              out->hoist_hdr = a1;
              out->hoist_pre = a2;
              out->hoist_val = a3;
              out->hoist_grp = a4;
              out->hoist_cap = nc;
            }
            out->hoist_hdr[out->nhoist] = h;
            out->hoist_pre[out->nhoist] = pre;
            out->hoist_val[out->nhoist] = (int)v;
            out->hoist_grp[out->nhoist] = g;
            out->nhoist++;
          }
        }
      }
    }
  }
done:
  free(loop);
  free(stack);
  return 0;
}

static int e_facts_pm_exit_scan(const Q2Func *fn) {
  int i;
  if (getenv("QJS_AOT_NOPMEXIT") != NULL) return 0;
  for (i = 0; i < fn->ninsns; i++)
    if (q2_is_sel(&fn->insns[i])) return 1;
  return 0;
}
/* ---- loop-invariant runs -------------------------------------------------
   A loop that holds no safepoint and stores no atom a load of it reads cannot change what that load returns. A field or
   method read, a copy's callee guard and the moves between them whose operands are defined outside the loop (or are
   themselves such instructions) therefore give the same result at every iteration. The emitter wraps each maximal run of
   them in a test of a flag that is cleared on the edge into the loop and set at the end of the run: the run executes once
   per entry to the loop, in the place and with the exits it has, and the iterations after skip it. A run reached for the
   first time at a later iteration still sees the state of the loop's entry, because nothing in the loop writes it.
   The loop's interrupt poll is assumed not to change them; a poll that fires clears the flags (see e_emit_arm), so a
   handler that ran JS costs a recomputation, not a stale value. */
static int hv_run_new(EFacts *out, int first, int last, int loop) {
  if (out->nhv == out->hv_cap) {
    int nc = out->hv_cap ? out->hv_cap * 2 : 8;
    int *a1 = realloc(out->hv_first, sizeof(int) * (size_t)nc);
    int *a2 = realloc(out->hv_last, sizeof(int) * (size_t)nc);
    int *a3 = realloc(out->hv_loop, sizeof(int) * (size_t)nc);
    if (a1) out->hv_first = a1;
    if (a2) out->hv_last = a2;
    if (a3) out->hv_loop = a3;
    if (!a1 || !a2 || !a3) return -1;
    out->hv_cap = nc;
  }
  out->hv_first[out->nhv] = first;
  out->hv_last[out->nhv] = last;
  out->hv_loop[out->nhv] = loop;
  return out->nhv++;
}

static int plan_invariants(const Q2Func *fn, EFacts *out) {
  int li, nl = out->nloops, b, k, i, rc = -1, dbg = getenv("QJS_AOT_DEBUG_HV") != NULL;
  uint8_t *ivg = NULL, *mark = NULL;
  int *order = NULL, *size = NULL;
  if (getenv("QJS_AOT_NOHV") != NULL || nl == 0 || fn->ninsns <= 0) return 0;
  out->hvrun = calloc((size_t)fn->ninsns, sizeof(int32_t));
  out->hvarm = calloc((size_t)fn->ninsns, sizeof(int32_t));
  ivg = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 1);
  mark = calloc((size_t)fn->ninsns, 1);
  order = malloc(sizeof(int) * (size_t)nl);
  size = calloc((size_t)nl, sizeof(int));
  if (out->hvrun == NULL || out->hvarm == NULL || ivg == NULL || mark == NULL || order == NULL || size == NULL) goto done;
  for (li = 0; li < nl; li++) {
    order[li] = li;
    for (b = 0; b < fn->nblocks; b++)
      if (out->loop_mem[li][b]) size[li]++;
  }
  for (i = 1; i < nl; i++) { /* the larger loops first */
    int x = order[i], j = i - 1;
    while (j >= 0 && size[order[j]] < size[x]) {
      order[j + 1] = order[j];
      j--;
    }
    order[j + 1] = x;
  }
  for (k = 0; k < nl; k++) {
    const uint8_t *mem;
    int64_t katom[64];
    int nk = 0, killall = 0, bi, q, gstore = 0;
    uint8_t *inl_;
    li = order[k];
    if (out->loop_calls[li]) continue;
    mem = out->loop_mem[li];
    for (b = 0; b < fn->nblocks && !killall; b++) {
      if (!mem[b]) continue;
      for (q = 0; q < fn->blocks[b].ninsns && !killall; q++) {
        const Q2Insn *in = &fn->insns[fn->blocks[b].first_insn + q];
        const ERole *role = e_roles[in->rop];
        if (role == NULL) {
          killall = 1;
        } else if (role->mem == E_MEM_GLOBAL && (in->rop == ROP_put_global || in->narg < 1)) {
          gstore = 1;
        } else if (role->mem == E_MEM_FIELD) {
          SiteRef ref[2];
          int nr = site_refs(in, ref), r;
          for (r = 0; r < nr; r++) {
            if (!ref[r].is_store) continue;
            if (ref[r].atom == 0 || nk >= 64) killall = 1;
            else katom[nk++] = ref[r].atom;
          }
        }
      }
    }
    if (killall) continue;
    inl_ = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 1); /* values defined by an instruction marked in this loop */
    if (inl_ == NULL) goto done;
    for (bi = 0; bi < fn->nrpo; bi++) {
      b = fn->rpo[bi];
      if (!mem[b]) continue;
      for (q = 0; q < fn->blocks[b].ninsns; q++) {
        int ix = fn->blocks[b].first_insn + q, cls = 0, ok = 1, d;
        const Q2Insn *in = &fn->insns[ix];
#define HV_INV(v_) ((v_) < (Q2ValueId)fn->nvalues && ((fn->values[v_].block >= 0 && !mem[fn->values[v_].block]) || ivg[v_] || inl_[v_] || fn->values[v_].is_const))
        if (out->hvrun[ix] != 0 || in->vk != 0 || (in->ndef < 1 && !in->inlg)) continue;
        if (in->op == Q2_OP_MOVE && in->rop == ROP_move && in->nuse == 1 && in->ndef == 1) {
          cls = 1;
          ok = HV_INV(in->use[0]);
        } else if (in->inlg && !q2_is_sel(in) && (in->rop == ROP_call || in->rop == ROP_call_method)) {
          cls = 2;
          ok = in->argval[1] != Q2_NO_VALUE && HV_INV(in->argval[1]);
          if (ok && in->rop == ROP_call_method) ok = in->argval[2] != Q2_NO_VALUE && HV_INV(in->argval[2]);
        } else if (in->rop == ROP_get_length && in->nuse == 1 && in->ndef == 1) {
          cls = 2;
          ok = HV_INV(in->use[0]);
          { int j; for (j = 0; ok && j < nk; j++) if (fc_len_atom(katom[j])) ok = 0; }
        } else if (in->rop == ROP_get_global && in->ndef == 1 && !gstore) {
          cls = 2;
        } else if (e_roles[in->rop] != NULL && e_roles[in->rop]->mem == E_MEM_FIELD && insn_kind(in) == E_SK_FIELD &&
                   !is_safepoint(fn, out, in, 1)) {
          SiteRef ref[2];
          int nr = site_refs(in, ref), r, j;
          cls = 2;
          if (nr < 1) ok = 0;
          for (r = 0; ok && r < nr; r++) {
            if (ref[r].is_store || ref[r].atom == 0) ok = 0;
            for (j = 0; ok && j < nk; j++)
              if (katom[j] == ref[r].atom) ok = 0;
            if (!ok) break;
            if (r == 0 || nr == 1) {
              /* the first link's receiver; a second link reads the first link's result */
              if (ref[r].recv == E_RECV_THIS) continue;
              if (ref[r].recv < 0 || ref[r].recv >= fn->nvalues || !HV_INV((Q2ValueId)ref[r].recv)) ok = 0;
            }
          }
        }
        if (dbg && in->inlg) {
          char nm[64];
          e_rop_name(in->rop, nm, sizeof(nm));
          fprintf(stderr, "hv %s: guard %s@%d cls %d ok %d sel %d argval %d %d\n", e_dbg_hex(fn), nm, in->pc, cls, ok, q2_is_sel(in), (int)in->argval[1], (int)in->argval[2]);
        }
        if (dbg && (!cls || !ok) && in->op != Q2_OP_BRANCH && in->op != Q2_OP_CONST) {
          char nm[64];
          e_rop_name(in->rop, nm, sizeof(nm));
          fprintf(stderr, "hv %s: keep %s@%d own %d cls %d ok %d kind %d use %d,%d ndef %d xpc %d gs %d rop %d\n", e_dbg_hex(fn), nm, in->pc, in->own, cls, ok, insn_kind(in), in->nuse > 0 ? (int)in->use[0] : -1, in->nuse > 1 ? (int)in->use[1] : -1, in->ndef, in->xpc, gstore, (int)in->rop);
        }
        if (!cls || !ok) continue;
        mark[ix] = 1;
        for (d = 0; d < in->ndef; d++)
          if (in->def[d] < (Q2ValueId)fn->nvalues) inl_[in->def[d]] = 1;
      }
    }
    /* the runs: adjacent marked instructions of one block, with at least one read or guard in them */
    for (b = 0; b < fn->nblocks; b++) {
      int q2, s = -1, has = 0;
      if (!mem[b]) continue;
      for (q2 = 0; q2 <= fn->blocks[b].ninsns; q2++) {
        int ix = fn->blocks[b].first_insn + q2;
        int m = q2 < fn->blocks[b].ninsns && mark[ix];
        if (m) {
          if (s < 0) {
            s = ix;
            has = 0;
          }
          if (fn->insns[ix].op != Q2_OP_MOVE) has = 1;
        } else if (s >= 0) {
          if (has) {
            int r = hv_run_new(out, s, ix - 1, li), z;
            if (r < 0) {
              free(inl_);
              goto done;
            }
            for (z = s; z < ix; z++) out->hvrun[z] = r + 1;
            for (z = s; z < ix; z++) {
              int d;
              for (d = 0; d < fn->insns[z].ndef; d++)
                if (fn->insns[z].def[d] < (Q2ValueId)fn->nvalues) ivg[fn->insns[z].def[d]] = 1;
            }
            if (dbg) fprintf(stderr, "hv %s: loop hdr %d run %d: insns %d..%d (pc %d..%d)\n", e_dbg_hex(fn), out->loop_hdr[li], r, s, ix - 1, fn->insns[s].pc, fn->insns[ix - 1].pc);
          }
          for (int z = s; z < ix; z++) mark[z] = 0;
          s = -1;
        }
      }
    }
    /* the shape-cache validation of a switch arm's guard (epoch and shape-free epoch against the arm's record) cannot change in this loop */
    for (b = 0; b < fn->nblocks; b++) {
      int q2;
      if (!mem[b] || getenv("QJS_AOT_NOHVARM") != NULL) continue;
      for (q2 = 0; q2 < fn->blocks[b].ninsns; q2++) {
        int ix = fn->blocks[b].first_insn + q2;
        const Q2Insn *in = &fn->insns[ix];
        int r;
        if (!in->inlg || out->hvrun[ix] != 0 || out->hvarm[ix] != 0 || !(q2_is_sel(in) || in->xpc >= 0)) continue;
        r = hv_run_new(out, ix, ix, li);
        if (r < 0) {
          free(inl_);
          goto done;
        }
        out->hvarm[ix] = r + 1;
        if (dbg) fprintf(stderr, "hv %s: loop hdr %d arm-validation flag %d at insn %d (pc %d)\n", e_dbg_hex(fn), out->loop_hdr[li], r, ix, in->pc);
      }
    }
    free(inl_);
  }
  rc = 0;
done:
  free(ivg);
  free(mark);
  free(order);
  free(size);
  return rc;
}

int e_facts_run(const Q2Func *fn, EFacts *out, int grouped_exit) {
  e_facts_pm_exit_on = e_facts_pm_exit_scan(fn);
  FactSet cur;
  g_facts_fn = fn;
  g_fc_fn = fn;
  FactSet *outs = NULL;
  int b, bi, i, k, rc = -1;

  memset(out, 0, sizeof(*out));
  memset(&cur, 0, sizeof(cur));
  out->ninsns = fn->ninsns;
  out->nblocks = fn->nblocks;
  out->fwd =
      malloc(sizeof(*out->fwd) * (size_t)(fn->ninsns > 0 ? fn->ninsns : 1));
  out->access = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->skip = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->cellskip = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->claimskip = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->vclaim = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 1);
  out->claimdeps = 0;
  out->oldval = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), sizeof(int32_t));
  out->oldobj = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->elemreg = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->arrskip = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->bndskip = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->oldelem = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), sizeof(int32_t));
  out->purecall = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->laymask = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), sizeof(uint64_t));
  out->thislay = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->noproto = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->cfwd = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), sizeof(int32_t));
  out->narr_vals = fn->nvalues;
  out->arr_used = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 1);
  out->arr_pk = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 1);
  out->miss_exits = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->pmexit = calloc((size_t)(fn->ninsns > 0 ? fn->ninsns : 1), 1);
  out->blocks = calloc((size_t)(fn->nblocks > 0 ? fn->nblocks : 1),
                       sizeof(*out->blocks));
  outs = calloc((size_t)(fn->nblocks > 0 ? fn->nblocks : 1), sizeof(*outs));
  if (out->fwd == NULL || out->access == NULL || out->skip == NULL || out->cellskip == NULL || out->claimskip == NULL || out->vclaim == NULL || out->oldval == NULL || out->oldobj == NULL || out->elemreg == NULL ||
      out->arrskip == NULL || out->bndskip == NULL || out->oldelem == NULL || out->arr_used == NULL || out->arr_pk == NULL || out->purecall == NULL || out->laymask == NULL || out->thislay == NULL || out->noproto == NULL || out->cfwd == NULL ||
      out->miss_exits == NULL || out->pmexit == NULL || out->blocks == NULL || outs == NULL)
    goto done;
  for (i = 0; i < fn->ninsns; i++) out->fwd[i] = Q2_NO_VALUE;
  if (build_groups(fn, out) < 0) goto done;
  if (plan_hoists(fn, out, grouped_exit) < 0) goto done;
  if (out->nhoist > 0) {
    out->hoist_have = calloc((size_t)out->nhoist, 1);
    if (out->hoist_have == NULL) goto done;
  }

  /* The blocks are visited in DFS reverse postorder, so every forward
     predecessor has been visited first and only a back edge can reach an
     unvisited block. The pass is a SINGLE SWEEP, not a fixpoint: a block with a
     back-edge predecessor starts from "nothing known" rather than waiting for
     the back edge's out-set, which is exactly the in-set the emitter can
     establish on entry (the back edge carries nothing the first time round).
     Loop-invariant facts are hoisting's job, not this pass's. */
  for (bi = 0; bi < fn->nrpo; bi++) {
    int b = fn->rpo[bi];
    const Q2Block *blk = &fn->blocks[b];
    int p, first = 1, back_edge = 0, callsloop = 0;

    if (b == 0 || blk->npreds <= 0) {
      fs_clear(&cur);
      /* The prelude validated every group site's cell (strictly) before the first
         instruction, and before every resume entry. */
      for (k = 0; k < out->nsites; k++)
        if (out->sites[k].group >= 0 && out->sites[k].hot &&
            fs_add_shape(&cur, E_CELLV(out->sites[k].site), out->sites[k].group) < 0)
          goto done;
    } else {
      for (p = 0; p < blk->npreds; p++) {
        if (blk->preds[p] < 0) continue;
        if (fn->rpo_pos[blk->preds[p]] < 0) continue; /* dead: not an edge */
        if (q2_is_back_edge(fn, blk->preds[p], b)) {
          back_edge = 1;
          break;
        }
      }
      if (back_edge) {
        /* A loop header starts empty: the back edge carries no fact the first
           time round, so none may be assumed -- except the shape facts of a loop
           that has hoisted checks: its body has no safepoint, so what held at the
           end of the preheader (and the hoisted checks) holds throughout. */
        fs_clear(&cur);
        callsloop = 0;
        /* An eligible loop (no safepoint) keeps what held at the end of its
           preheader, except what a store in the loop may kill. */
        for (k = 0; k < out->nloops; k++) {
          int pre = out->loop_pre[k], j, bb, ii;
          if (out->loop_hdr[k] != b) continue;
          callsloop = out->loop_calls[k];
          if (callsloop) break; /* a call kills every loaded value */
          /* The loop can also be entered at its header with the registers taken from the
             frame (a re-entry after an exit), which skips the preheader: a global read is known on
             that path only if its value is live in a register there. */
          for (j = 0; j < outs[pre].navail; j++) {
            int li, live = 0;
            for (li = 0; li < blk->nlive_in; li++)
              if (blk->in_val[li] == outs[pre].avail[j].val) live = 1;
            if (outs[pre].avail[j].key.kind != E_K_GLOBAL) live = 1;
            if (live && fs_set_avail(&cur, &outs[pre].avail[j].key, outs[pre].avail[j].val) < 0)
              goto done;
          }
          for (bb = 0; bb < fn->nblocks; bb++) {
            if (!out->loop_mem[k][bb]) continue;
            for (ii = 0; ii < fn->blocks[bb].ninsns; ii++) {
              Access st2;
              /* Negative control: "nokill" carries facts past a store that kills them. */
              if (insn_store(&fn->insns[fn->blocks[bb].first_insn + ii], &st2) &&
                  getenv("QJS_AOT_HOIST_CONTROL") == NULL)
                apply_store_kills(&cur, &st2);
              if (getenv("QJS_AOT_HOIST_CONTROL") == NULL) apply_local_write_kills(&cur, &fn->insns[fn->blocks[bb].first_insn + ii]);
            }
          }
          break;
        }
        for (k = 0; k < out->nhoist; k++) {
          int pre = out->hoist_pre[k], j;
          if (out->hoist_hdr[k] != b) continue;
          /* a receiver whose shape (or a cell) the preheader already established needs no check on the edge */
          if (out->hoist_grp[k] <= -1000) {
            if (fs_has_shape(&outs[pre], E_CELLV(out->hoist_val[k]), -1000 - out->hoist_grp[k])) out->hoist_have[k] = 1;
          } else if (out->hoist_grp[k] >= 0 && out->hoist_grp[k] < E_CLAIMG &&
                     (out->hoist_val[k] == E_THISV || out->hoist_val[k] < E_THISV)) {
            int hv = out->hoist_val[k];
            while (hv >= 0 && hv < E_THISV && hv < fn->nvalues && fn->values[hv].insn >= 0 &&
                   out->fwd[fn->values[hv].insn] != Q2_NO_VALUE)
              hv = (int)out->fwd[fn->values[hv].insn];
            if (hv >= 0 && hv < E_THISV && hv < fn->nvalues && fn->values[hv].insn >= 0) {
              const Q2Insn *di = &fn->insns[fn->values[hv].insn];
              if ((di->rop == ROP_get_this_field || di->rop == ROP_get_this_field2) && di->ndef == 2 &&
                  di->def[1] == (Q2ValueId)hv)
                hv = E_THISV;
            }
            if (fs_has_shape(&outs[pre], out->hoist_val[k], out->hoist_grp[k]) ||
                fs_has_shape(&outs[pre], hv, out->hoist_grp[k]))
              out->hoist_have[k] = 1;
          }
          for (j = 0; j < outs[pre].nshape; j++) {
            int lay_ok = !callsloop;
            if (callsloop && outs[pre].shape_val[j] < E_ARRV(0) && group_layout(fn, out, outs[pre].shape_grp[j]) != 0)
              lay_ok = 1;
            if (lay_ok && fs_add_shape(&cur, outs[pre].shape_val[j], outs[pre].shape_grp[j]) < 0)
              goto done;
          }
          if (out->hoist_grp[k] <= -1000) {
            if (fs_add_shape(&cur, E_CELLV(out->hoist_val[k]), -1000 - out->hoist_grp[k]) < 0)
              goto done;
          } else if (out->hoist_grp[k] == -2) {
            if (fs_add_shape(&cur, E_ARRV(out->hoist_val[k]), 0) < 0) goto done;
          } else if (out->hoist_grp[k] <= -101 && out->hoist_grp[k] >= -112) {
            if (fs_add_shape(&cur, E_ARRV(out->hoist_val[k]), -100 - out->hoist_grp[k]) < 0) goto done;
          } else if (out->hoist_grp[k] == E_GRP_MIX32) {
            if (fs_add_shape(&cur, E_ARRV(out->hoist_val[k]), -E_GRP_MIX32) < 0) goto done;
          } else if (out->hoist_grp[k] == E_GRP_PK_I32 || out->hoist_grp[k] == E_GRP_PK_F64) {
            /* a packed region: the same fact the dense entry seeds, with the kind's class code
               (100 + kind), so a later access in the loop finds the region and skips its entry */
            if (fs_add_shape(&cur, E_ARRV(out->hoist_val[k]),
                             100 + (out->hoist_grp[k] == E_GRP_PK_I32 ? 1 : 2)) < 0) goto done;
          } else if (fs_add_shape(&cur, out->hoist_val[k], out->hoist_grp[k]) < 0) {
            goto done;
          }
        }
      } else {
        /* `cur` still holds the previous block's out-set; the merge below
           starts from the first predecessor's, not from that. Without this a
           block inherited the facts of its neighbour in reverse postorder --
           invisible while only the types read the facts, a wrong forwarded load
           once the emitter did. */
        fs_clear(&cur);
        for (p = 0; p < blk->npreds; p++) {
          const FactSet *o;
          /* A dead predecessor never executes, so it must not constrain the
             merge: its out-set was never computed and intersecting an empty set
             would wipe every fact in this live block. A negative pred is not
             produced today; skipped for the same reason as in the back-edge
             scan above, so neither loop can index outs[-1]. */
          if (blk->preds[p] < 0) continue;
          if (fn->rpo_pos[blk->preds[p]] < 0) continue;
          o = &outs[blk->preds[p]];
          if (first) {
            for (k = 0; k < o->nshape; k++)
              if (fs_add_shape(&cur, o->shape_val[k], o->shape_grp[k]) < 0)
                goto done;
            for (k = 0; k < o->navail; k++)
              if (fs_set_avail(&cur, &o->avail[k].key, o->avail[k].val) < 0)
                goto done;
            first = 0;
          } else {
            FactSet tmp;
            memset(&tmp, 0, sizeof(tmp));
            if (fs_intersect(&tmp, &cur, o) < 0) {
              fs_free(&tmp);
              goto done;
            }
            fs_free(&cur);
            cur = tmp;
          }
        }
      }
    }

    if (getenv("QJS_AOT_DEBUG_LOOPS") && out->nloops > 0) {
      int z;
      fprintf(stderr, "  inset b%d:", b);
      for (z = 0; z < cur.nshape; z++) fprintf(stderr, " (%d,%d)", cur.shape_val[z], cur.shape_grp[z]);
      fprintf(stderr, "\n");
    }
    /* Keep the in-set: `--types` prints it per block. */
    if (cur.nshape > 0) {
      out->blocks[b].nshape = cur.nshape;
      out->blocks[b].shape_val = malloc(sizeof(int) * (size_t)cur.nshape);
      out->blocks[b].shape_grp = malloc(sizeof(int) * (size_t)cur.nshape);
      if (out->blocks[b].shape_val == NULL ||
          out->blocks[b].shape_grp == NULL)
        goto done;
      memcpy(
          out->blocks[b].shape_val, cur.shape_val,
          sizeof(int) * (size_t)cur.nshape);
      memcpy(
          out->blocks[b].shape_grp, cur.shape_grp,
          sizeof(int) * (size_t)cur.nshape);
    }
    if (cur.navail > 0) {
      out->blocks[b].navail = cur.navail;
      out->blocks[b].avail = malloc(sizeof(EAvail) * (size_t)cur.navail);
      if (out->blocks[b].avail == NULL) goto done;
      memcpy(
          out->blocks[b].avail, cur.avail,
          sizeof(EAvail) * (size_t)cur.navail);
    }

    for (k = 0; k < blk->ninsns; k++) {
      if (transfer(fn, out, blk->first_insn + k, &cur, grouped_exit) < 0)
        goto done;
    }

    for (k = 0; k < cur.nshape; k++)
      if (fs_add_shape(&outs[b], cur.shape_val[k], cur.shape_grp[k]) < 0)
        goto done;
    for (k = 0; k < cur.navail; k++)
      if (fs_set_avail(&outs[b], &cur.avail[k].key, cur.avail[k].val) < 0)
        goto done;
  }
  if (plan_invariants(fn, out) < 0) goto done;
  rc = 0;
  /* A load that drops the shape test on a never-null promise is correct only while the loaded object's
     layout is intact: that layout's bit must be among those the body tests. */
  for (k = 0; k < fn->nvalues; k++)
    if ((out->vclaim[k] & 0xC0) == 0x40 && !((out->claimdeps >> ((out->vclaim[k] & 0x3f) - 1)) & 1)) {
      fprintf(stderr, "qjsaot: a never-null promise on layout %d is used without that layout's bit in the body's dependencies\n",
              out->vclaim[k] & 0x3f);
      e_fatal("internal inconsistency (see the message above)", NULL);
    }
done:
  if (outs != NULL) {
    for (b = 0; b < fn->nblocks; b++) fs_free(&outs[b]);
    free(outs);
  }
  fs_free(&cur);
  if (rc < 0) e_facts_free(out);
  return rc;
}

void e_facts_free(EFacts *f) {
  int i;
  if (f == NULL) return;
  for (i = 0; i < f->nloops; i++) free(f->loop_mem[i]);
  free(f->loop_mem);
  free(f->loop_hdr);
  free(f->loop_calls);
  free(f->loop_pre);
  free(f->hoist_hdr);
  free(f->hoist_pre);
  free(f->hoist_val);
  free(f->hoist_grp);
  free(f->hoist_have);
  free(f->fwd);
  free(f->access);
  free(f->skip);
  free(f->cellskip);
  free(f->claimskip);
  free(f->vclaim);
  free(f->oldval);
  free(f->oldobj);
  free(f->elemreg);
  free(f->arrskip);
  free(f->bndskip);
  free(f->oldelem);
  free(f->purecall);
  free(f->laymask);
  free(f->thislay);
  free(f->noproto);
  free(f->cfwd);
  free(f->arr_used);
  free(f->arr_pk);
  free(f->miss_exits);
  free(f->pmexit);
  free(f->hvrun);
  free(f->hvarm);
  free(f->hv_first);
  free(f->hv_last);
  free(f->hv_loop);
  if (f->groups != NULL) {
    for (i = 0; i < f->ngroups; i++) free(f->groups[i].sites);
    free(f->groups);
  }
  free(f->sites);
  if (f->blocks != NULL) {
    for (i = 0; i < f->nblocks; i++) {
      free(f->blocks[i].shape_val);
      free(f->blocks[i].shape_grp);
      free(f->blocks[i].avail);
    }
    free(f->blocks);
  }
  memset(f, 0, sizeof(*f));
}

int e_facts_poly_on;
int e_facts_pm_exit_on;

int e_facts_site_poly(const EFacts *f, int site) {
  int i;
  if (f == NULL || f->sites == NULL) return 0;
  for (i = 0; i < f->nsites; i++)
    if (f->sites[i].site == site) return f->sites[i].poly;
  return 0;
}

int e_facts_poly_op(const Q2Insn *in) {
  return in->rop == ROP_get_field || in->rop == ROP_get_field_own ||
         in->rop == ROP_get_field2 || in->rop == ROP_get_field2_own ||
         in->rop == ROP_put_field;
}

int e_facts_site_group(const EFacts *f, int site) {
  int i;
  if (f == NULL || f->sites == NULL) return E_GROUP_NONE;
  for (i = 0; i < f->nsites; i++) {
    if (f->sites[i].site == site) return f->sites[i].group;
  }
  return E_GROUP_NONE;
}

int e_facts_safepoint_free(const Q2Func *fn) {
  EFacts f;
  int i, free_ = 1, saved = e_facts_pure_ok;
  e_facts_pure_ok = 0; /* a call inside the body is a safepoint */
  if (e_facts_run(fn, &f, 1) < 0) {
    e_facts_pure_ok = saved;
    return 0;
  }
  for (i = 0; i < fn->ninsns && free_; i++)
    if (fn->insns[i].rop != ROP_return && fn->insns[i].rop != ROP_return_undefined &&
        is_safepoint(fn, &f, &fn->insns[i], 1)) {
      if (getenv("QJS_AOT_DEBUG_PURE")) {
        char nm[64];
        e_rop_name(fn->insns[i].rop, nm, sizeof(nm));
        fprintf(stderr, "pure: safepoint %s@%d\n", nm, fn->insns[i].pc);
      }
      free_ = 0;
    }
  e_facts_free(&f);
  e_facts_pure_ok = saved;
  return free_;
}

int e_facts_site_proto(const EFacts *f, int site) {
  int i;
  if (f == NULL || f->sites == NULL) return 0;
  for (i = 0; i < f->nsites; i++)
    if (f->sites[i].site == site) return f->sites[i].proto;
  return 0;
}

/* ---- loop-invariant global reads ----------------------------------------
   A loop with no safepoint cannot change a global binding, so a read of it inside the loop
   returns what a read before the loop does. The read is copied to the block that enters the
   outermost such loop and the original becomes a copy of it; the copy's misses leave before
   the loop starts. The facts then see a receiver defined outside the loop, and the array and
   shape checks of its accesses can be done once. Returns the number of reads to hoist, filling
   `*out` (malloc'd). */
int e_plan_licm(const Q2Func *fn, Q2Extra **out) {
  EFacts facts;
  int nl = 0, capl = 0, nex = 0, i, b, p, k;
  struct Lp {
    uint8_t *mem;
    int pre, hdr, size;
  } *loops = NULL;
  uint8_t *loop = NULL;
  int *stack = NULL;
  int saved_pure = e_facts_pure_ok;
  *out = NULL;
  if (getenv("QJS_AOT_NOLICM") != NULL || fn->nblocks <= 0) return 0;
  e_facts_pure_ok = 0;
  memset(&facts, 0, sizeof(facts));
  if (e_facts_run(fn, &facts, 1) < 0) {
    e_facts_pure_ok = saved_pure;
    return 0;
  }
  e_facts_pure_ok = saved_pure;
  loop = calloc((size_t)fn->nblocks, 1);
  stack = malloc(sizeof(int) * (size_t)fn->nblocks);
  if (loop == NULL || stack == NULL) goto done;
  for (b = 0; b < fn->nblocks; b++) {
    const Q2Block *lt = &fn->blocks[b];
    int si;
    for (si = 0; si < lt->nsucc && si < 2; si++) {
      int h = lt->succ_block[si], sp = 0, pre = -1, npre = 0, safe = 1, bi, sz = 0;
      if (h < 0 || h >= fn->nblocks || !q2_is_back_edge(fn, b, h) || lt->resume) continue;
      memset(loop, 0, (size_t)fn->nblocks);
      loop[h] = 1;
      if (!loop[b]) {
        loop[b] = 1;
        stack[sp++] = b;
      }
      while (sp > 0) {
        int x = stack[--sp];
        for (p = 0; p < fn->blocks[x].npreds; p++) {
          int pb = fn->blocks[x].preds[p];
          if (pb < 0 || loop[pb] || fn->rpo_pos[pb] < 0) continue;
          loop[pb] = 1;
          stack[sp++] = pb;
        }
      }
      for (p = 0; p < fn->blocks[h].npreds; p++) {
        int pb = fn->blocks[h].preds[p];
        if (pb < 0 || fn->rpo_pos[pb] < 0 || loop[pb]) continue;
        pre = pb;
        npre++;
      }
      if (npre != 1 || fn->blocks[pre].resume) continue;
      for (bi = 0; bi < fn->nblocks && safe; bi++) {
        if (!loop[bi]) continue;
        sz++;
        for (k = 0; k < fn->blocks[bi].ninsns; k++)
          if (is_safepoint(fn, &facts, &fn->insns[fn->blocks[bi].first_insn + k], 1)) {
            safe = 0;
            if (getenv("QJS_AOT_DEBUG_LICM") != NULL) {
              char nm[64];
              e_rop_name(fn->insns[fn->blocks[bi].first_insn + k].rop, nm, sizeof(nm));
              fprintf(stderr, "licm %s: loop at block %d has a safepoint %s@%d\n", fn->g->name, h, nm,
                      fn->insns[fn->blocks[bi].first_insn + k].pc);
            }
            break;
          }
      }
      if (!safe) continue;
      if (nl == capl) {
        int nc = capl ? capl * 2 : 8;
        struct Lp *q = realloc(loops, sizeof(*q) * (size_t)nc);
        if (q == NULL) goto done;
        loops = q;
        capl = nc;
      }
      loops[nl].mem = malloc((size_t)fn->nblocks);
      if (loops[nl].mem == NULL) goto done;
      memcpy(loops[nl].mem, loop, (size_t)fn->nblocks);
      loops[nl].pre = pre;
      loops[nl].hdr = h;
      loops[nl].size = sz;
      nl++;
    }
  }
  for (i = 0; i < fn->ninsns && nex < 8; i++) {
    const Q2Insn *in = &fn->insns[i];
    int best = -1, blk = -1, j;
    if (in->rop != ROP_get_global || in->xpc >= 0 || in->ndef != 1) continue;
    for (b = 0; b < fn->nblocks; b++)
      if (i >= fn->blocks[b].first_insn && i < fn->blocks[b].first_insn + fn->blocks[b].ninsns) blk = b;
    if (blk < 0) continue;
    for (j = 0; j < nl; j++)
      if (loops[j].mem[blk] && (best < 0 || loops[j].size > loops[best].size)) best = j;
    if (best < 0) continue;
    {
      const Q2Block *pb = &fn->blocks[loops[best].pre];
      const Q2Block *hb = &fn->blocks[loops[best].hdr];
      const Q2Insn *t;
      Q2Extra *q;
      if (pb->ninsns <= 0) continue;
      t = &fn->insns[pb->first_insn + pb->ninsns - 1];
      q = realloc(*out, sizeof(**out) * (size_t)(nex + 1));
      if (q == NULL) goto done;
      *out = q;
      q[nex].src_pc = in->pc;
      q[nex].newreg = fn->nregs + nex;
      if (t->op == Q2_OP_BRANCH || t->op == Q2_OP_BRANCH_CMP) {
        q[nex].anchor_pc = t->pc;
        q[nex].fallthrough = 0;
      } else if (pb->nsucc == 1 && pb->succ_block[0] == loops[best].hdr && hb->start_pc == pb->end_pc &&
                 t->next == pb->end_pc && t->op != Q2_OP_RETURN && t->op != Q2_OP_RETURN_UNDEF) {
        q[nex].anchor_pc = hb->start_pc;
        q[nex].fallthrough = 1;
      } else {
        continue;
      }
      nex++;
    }
  }
done:
  if (loops != NULL)
    for (i = 0; i < nl; i++) free(loops[i].mem);
  free(loops);
  free(loop);
  free(stack);
  e_facts_free(&facts);
  return nex;
}

/* ---- copied callees ------------------------------------------------------
   A call the profile saw reach one compiled function, at a pc that ran, whose callee is a small
   function of plain arithmetic (no field, no call, no allocation): its instructions are copied
   into the caller after a guard on the callee value (see q2_build_inl). */
const JSAotGenFunc *qjs_aot_unit_func(const char hex[33]);
int qjs_aot_unit_has(const char hex[33]);
int qjs_aot_prof_has_twin_hex(const char hex[33]);
#define UNIT_HAS_NT(h_) (qjs_aot_unit_has(h_) && !qjs_aot_prof_has_twin_hex(h_))
int qjs_aot_unit_argc(const char hex[33]);
int qjs_aot_native_capable(const char hex[33]);
int qjs_aot_light_need(const char hex[33]);

int e_inline_allow_construct = 1;
int e_inline_allow_ext = 1;
/* What a constructor stores into `this`, field by field, in order (see Q2VWeb for the kinds of value). */
typedef struct CtorSum {
  int nfields, atom[Q2_VMAXF], aoff[Q2_VMAXF], argidx[Q2_VMAXF], site[Q2_VMAXF], nparams;
  int fkind[Q2_VMAXF], crop[Q2_VMAXF], goff[Q2_VMAXF];
  int64_t con[Q2_VMAXF];
  int lit, ti, own; /* an object literal: template `ti` of copy `own` (0: the function) */
} CtorSum;
static int ctor_candidate(const Q2Func *fn, const Q2Insn *ci, const JSAotGenFunc **cg_out, CtorSum *sum);

static const char *e_inl_why;
/* the operations the copies lower beyond what q2_lowered lists: the bitwise group, value comparisons, a chained read and a constant-pool operand */
int qjs_aot_scan_mode(void);
static int inl_extra_rop(uint16_t rop) {
  switch (rop) {
    case ROP_bitand:
    case ROP_bitor:
    case ROP_bitxor:
    case ROP_shl:
    case ROP_sar:
    case ROP_shr:
    case ROP_lt:
    case ROP_lte:
    case ROP_gt:
    case ROP_gte:
    case ROP_binary_cpool:
    case ROP_add_imm_self_s:
    case ROP_sub_imm_self_s:
    case ROP_div:
    case ROP_mod:
    case ROP_not:
    case ROP_to_numeric:
    case ROP_post_inc:
    case ROP_post_dec:
    case ROP_eq:
    case ROP_neq:
    case ROP_strict_eq:
    case ROP_strict_neq:
    case ROP_unary:
    case ROP_get_length:
    case ROP_put_element:
    case ROP_put_element_xfer:
      return 1;
    default:
      return 0;
  }
}
/* The calls of the callee last examined that a copy may hold as nested copies. */
typedef struct InlCall {
  int pc, rop, win_n;
} InlCall;
static InlCall inl_calls[32];
#define INL_MAXCALLS 32
/* Inlining knobs (the hotness model, see e_plan_inline): the cumulative bytes of non-tiny callees copied into one root, the size under which a
   callee is copied whatever the budget, the biggest single callee, the least path frequency (calls of the site per entry of the root) and the
   least number of calls of a site per run (the profile counts are estimates). */
static long inl_knob(const char *name, long dflt) {
  const char *e = getenv(name);
  return e != NULL && *e ? strtol(e, NULL, 10) : dflt;
}
static long inl_budget(void) { return inl_knob("QJS_AOT_INL_BUDGET", 3000); }
static long inl_tiny(void) { return inl_knob("QJS_AOT_INL_TINY", 0); }
static long inl_callee_cap(void) { return inl_knob("QJS_AOT_INL_CALLEE", 800); }
static double inl_freq_min(void) { return (double)inl_knob("QJS_AOT_INL_FREQ_PCT", 0) / 100.0; }
static long inl_count_floor(void) { return inl_knob("QJS_AOT_INL_FLOOR", 0); }
/* the hotness model is the default; QJS_AOT_INL_OFF=1 restores the count limits (A/B) */
static int inl_hot_on(void) { return getenv("QJS_AOT_INL_OFF") == NULL; }
/* the entries of a function and the calls of a site as estimates from the profile (1024 per sample) */
static double inl_site_freq(const uint8_t dg[16], int site_next_pc, int unused) {
  unsigned long long c = qjs_aot_prof_site_calls(dg, site_next_pc), e = qjs_aot_prof_entries(dg);
  (void)unused;
  if (c == 0) return 0;
  if (e == 0) return 1.0;
  return (double)c / (double)e;
}
static int inl_ncalls;

int e_vargs_copy_ok(const JSAotGenFunc *g);
int qjs_aot_bundle_getter_atom(uint32_t atom);
int qjs_aot_prof_site_absent(const uint8_t dg[16], int site, int pc);
static int inl_callee_ok(const JSAotGenFunc *cg, int has_recv, int allow_calls) {
  Q2Func cf;
  int i, ok = 1, has_back_edge = 0;
  e_inl_why = "ok";
  inl_ncalls = 0;
  /* the cap counts the bytes a copy holds: with cold copies, the callee's instructions the profile ran (a rare branch is one way out) */
  int hot_len = inl_hot_on() && !qjs_aot_coldcopy_off() && getenv("QJS_AOT_NOHOTLEN") == NULL;
  if (cg->func_kind != 0 || cg->ctl_count != 0 || (cg->light_var_count != 0 && !e_vargs_copy_ok(cg)) || cg->arg_count > 6 ||
      (!hot_len && cg->len > (inl_hot_on() ? inl_callee_cap() : 400)) || cg->len > 4 * inl_callee_cap()) {
    e_inl_why = "kind/ctl/vars/args/len";
    return 0;
  }
  if (q2_build(cg, &cf) < 0) {
    q2_free(&cf);
    return 0;
  }
  if (hot_len) {
    long hl = 0;
    for (i = 0; i < cf.ninsns; i++)
      if (cf.insns[i].pc >= 0 && !qjs_aot_prof_copy_cold(cg->digest, cf.insns[i].pc)) hl += cf.insns[i].next - cf.insns[i].pc;
    if (hl > inl_callee_cap()) {
      e_inl_why = "kind/ctl/vars/args/len";
      q2_free(&cf);
      return 0;
    }
  }
  if (cf.ninsns > (inl_hot_on() ? 1000 : 70)) { ok = 0; e_inl_why = "more than 70 instructions"; }
  /* the loops of the callee, as the pc ranges [back-edge target, back-edge source] */
  int32_t lp_lo[16], lp_hi[16];
  int nlp = 0;
  for (i = 0; ok && i < cf.ninsns; i++) {
    const Q2Insn *bi = &cf.insns[i];
    int bt;
    for (bt = 0; bt < bi->narg; bt++)
      if (bi->arg[bt].kind == 't' && bi->next + (int32_t)bi->arg[bt].val <= bi->pc) {
        has_back_edge = 1;
        if (nlp < 16) { lp_lo[nlp] = bi->next + (int32_t)bi->arg[bt].val; lp_hi[nlp] = bi->pc; }
        nlp++;
      }
  }
  for (i = 0; ok && i < cf.ninsns; i++) {
    const Q2Insn *in = &cf.insns[i];
    /* an instruction the profile never ran, or ran rarely, is not copied (the copy leaves there): it cannot refuse the callee */
    if (inl_hot_on() && !qjs_aot_coldcopy_off() && qjs_aot_prof_copy_cold(cg->digest, in->pc)) continue;
    /* A copy may build an object of a plain constructor: the copy is kept only if that object is
       never made (see e_plan_virtual), so its constructor must be one that can be. */
    if (in->rop == ROP_get_global) {
      int saved = e_facts_virtual_planning, gok;
      e_facts_virtual_planning = 1;
      gok = global_exit_ok(&cf, in);
      e_facts_virtual_planning = saved;
      if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  callee get_global pc %d: allow=%d exit_ok=%d\n", in->pc, e_inline_allow_construct, gok);
      if (!e_inline_allow_construct || !gok) ok = 0;
      continue;
    }
    if (in->rop == ROP_construct) {
      const JSAotGenFunc *cg2;
      CtorSum sm;
      if (!e_inline_allow_construct || !ctor_candidate(&cf, in, &cg2, &sm)) ok = 0;
      continue;
    }
    /* An object literal: like a construct, the copy is kept only if the object is never made (see e_plan_virtual). */
    if (in->rop == ROP_object_template || in->rop == ROP_object_fill) {
      if (!e_inline_allow_construct || getenv("QJS_AOT_NOVIRTLIT") != NULL) ok = 0;
      continue;
    }
    /* A constant of the callee's pool or code: the copy reads it through the callee's bytecode (see emit_alloc_op). */
    if (in->rop == ROP_load_const) continue;
    /* the elided arguments slot of a callee e_vargs_copy_ok accepted: the copy rewrites these (build.c) */
    if (cg->light_var_count > 0 && (in->rop == ROP_local_uninit || in->rop == ROP_get_arg_el ||
                                    (in->rop == ROP_special_object && in->narg >= 2 && in->arg[1].val == 8)))
      continue;
    /* A plain global store: through the global cell, or the copy leaves before it (see e_copy_put_global_ok). */
    if (in->rop == ROP_put_global && inl_hot_on() && e_copy_put_global_ok(cg, in)) continue;
    switch (in->op) {
      case Q2_OP_CONST:
      case Q2_OP_MOVE:
      case Q2_OP_BINARY:
      case Q2_OP_COMPARE:
      case Q2_OP_UNARY:
      case Q2_OP_BRANCH:
      case Q2_OP_BRANCH_CMP:
      case Q2_OP_RETURN:
      case Q2_OP_RETURN_UNDEF:
      case Q2_OP_GET_ARG:
      case Q2_OP_GET_ARG2:
      case Q2_OP_PUT_ARG:
      /* a closure-cell read: the copy's own activation holds the same cell */
      case Q2_OP_GET_VAR_REF:
      /* a closure-cell write: a local effect like a field store, undone on the way out */
      case Q2_OP_PUT_VAR_REF:
        break;
      case Q2_OP_LOAD_THIS:
        if (!has_recv) ok = 0;
        break;
      case Q2_OP_GET_FIELD:
        /* A read that runs a getter: a site the profile ran that never filled a cache cell, of a name some function defines as a getter. A
           copy has no call there and leaves at every such read, so the callee is called, and its own body calls the getter.
           QJS_AOT_COPYGETTER=1 copies it anyway. */
        {
          SiteRef gr[2];
          int ng = site_refs(in, gr), q;
          for (q = 0; q < ng && ok; q++)
            if (gr[q].site >= 0 && !gr[q].is_store && qjs_aot_bundle_getter_atom((uint32_t)gr[q].atom) &&
                qjs_aot_prof_site_absent(cg->digest, gr[q].site, in->pc) && getenv("QJS_AOT_COPYGETTER") == NULL) {
              ok = 0;
              e_inl_why = "a read that runs a getter";
            }
          if (!ok) break;
        }
        /* a read of a field of a register, or of `this` when the call has a receiver */
        if (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2) {
          if (!has_recv) ok = 0;
        } else if (in->rop != ROP_get_field && in->rop != ROP_get_field2 &&
                   in->rop != ROP_get_field_own && in->rop != ROP_get_field2_own &&
                   in->rop != ROP_get_field_chain && in->rop != ROP_get_field_chain_own) {
          ok = 0;
        }
        break;
      case Q2_OP_PUT_FIELD:
        /* A store into a field a copy may make: undone if the copy has to leave after it, so the
           callee must not loop (a store would then be undone twice over). */
        if (in->rop != ROP_put_field) ok = 0;
        else if (has_back_edge) {
          /* a store outside every loop runs at most once per copy, so one undo entry covers it */
          int lq;
          if (nlp > 16 || getenv("QJS_AOT_NOLOOPSTORE") != NULL) ok = 0;
          for (lq = 0; ok && lq < nlp && lq < 16; lq++)
            if (in->pc >= lp_lo[lq] && in->pc <= lp_hi[lq]) ok = 0;
        }
        break;
      case Q2_OP_GET_ELEMENT:
        /* `length` off the receiver: the same shape of access as an element read,
           and emit_typed_length gives a copy its own miss exit. */
        if (in->rop != ROP_get_element && in->rop != ROP_get_length) ok = 0;
        break;
      case Q2_OP_CALL:
        /* a call a nested copy stands for (checked by the planner) */
        if (!(allow_calls || inl_hot_on()) || inl_ncalls >= (inl_hot_on() ? INL_MAXCALLS : 8) || (in->rop != ROP_call && in->rop != ROP_call_method)) {
          ok = 0;
          break;
        }
        inl_calls[inl_ncalls].pc = in->pc;
        inl_calls[inl_ncalls].rop = in->rop;
        inl_calls[inl_ncalls].win_n = in->win_n;
        inl_ncalls++;
        break;
      case Q2_OP_FALLBACK:
        /* the loose and strict comparisons, which a copy lowers when both operands are typed
           (checked once the types are known, see e_inline_typed_ok) */
        if (in->rop == ROP_call || in->rop == ROP_call_method) {
          /* a call a nested copy stands for (checked by the planner) */
          if (!(allow_calls || inl_hot_on()) || inl_ncalls >= (inl_hot_on() ? INL_MAXCALLS : 8)) {
            ok = 0;
            break;
          }
          inl_calls[inl_ncalls].pc = in->pc;
          inl_calls[inl_ncalls].rop = in->rop;
          inl_calls[inl_ncalls].win_n = in->win_n;
          inl_ncalls++;
          break;
        }
        /* A numeric constant-pool load is emitted from the pool: no frame, no
           handler, and nothing that can run JS (see emit_typed_load_const). */
        if (in->rop == ROP_load_const) break;
        /* An array literal: built by its helper, with the copy's live values rooted in the body's frame (emit_alloc_op). */
        if (in->rop == ROP_array_from && e_inline_allow_construct && !qjs_aot_scan_mode() && getenv("QJS_AOT_NOCOPYLIT") == NULL) break;
        if (in->rop != ROP_eq && in->rop != ROP_neq && in->rop != ROP_strict_eq && in->rop != ROP_strict_neq && in->rop != ROP_div &&
            in->rop != ROP_put_element && in->rop != ROP_put_element_xfer)
          ok = 0;
        break;
      default:
        ok = 0;
    }
    if (!q2_lowered(in->rop) && !inl_extra_rop(in->rop) &&
        !(in->rop == ROP_array_from && e_inline_allow_construct && !qjs_aot_scan_mode() && getenv("QJS_AOT_NOCOPYLIT") == NULL) &&
        !((allow_calls || inl_hot_on()) && (in->rop == ROP_call || in->rop == ROP_call_method))) ok = 0;
    if (!ok && strcmp(e_inl_why, "ok") == 0) {
      static char why[80];
      char nm[48];
      e_rop_name(in->rop, nm, sizeof(nm));
      snprintf(why, sizeof(why), "instruction %s@%d op %d", nm, in->pc, in->op);
      e_inl_why = why;
    }
  }
  q2_free(&cf);
  return ok;
}

/* Whether a construct in a function could be lowered in a non-inlined body too: the
   same test the virtual-object plan uses (`ctor_candidate`: a profiled constructor that
   is compiled into this unit, with a summary the plan understands), and only when the
   copy is allowed to build an object at all. A copied body then emits the construct
   itself, so accepting it here does not widen what qualifies -- it is the same
   condition, consulted earlier. */
int e_inl_construct_allowed(const Q2Func *fn, const Q2Insn *ci) {
  char hex[4][33];
  int kind[4], cnt = 0, k, nb = 0;
  unsigned long long hits[4];

  if (!e_inline_allow_construct) return 0;
  if (ci->rop != ROP_construct || ci->ndef < 1 || ci->narg < 5) return 0;
  /* The test the non-inlined construct path itself applies: a profiled callee that
     is compiled into this unit, has a native entry, and is given every argument it
     declares. A copy that lowers a construct therefore lowers exactly what that path
     would have lowered -- the condition is the same one, consulted earlier. */
  if (!qjs_aot_prof_callees(e_dg(fn, ci), ci->onext, &cnt, hex, kind, hits)) return 0;
  for (k = 0; k < cnt && k < 4; k++) {
    if (kind[k] != 1 || !UNIT_HAS_NT(hex[k])) continue;
    if (qjs_aot_light_need(hex[k]) <= 0) continue;
    if (ci->win_n < qjs_aot_unit_argc(hex[k])) continue;
    nb++;
  }
  return nb > 0;
}

/* The most program bytes (about five per instruction) of callees copied into one function: 3000
   is about 600 instructions. A call over the budget stays a call. */
#define E_INLINE_COPY_BYTES 3000
/* set while a function with a polymorphic call (several arms) is planned: its copies get the larger budgets */
static int g_plan_poly;

/* Plan callee `cg` as a copy, and the copies of the calls inside it (a call the profile saw with one
   compiled callee that is itself a copy), in the order a parent precedes its children. Returns 0
   and leaves the plan as it was if any of them cannot be. */
static int g_plan_thru; /* the call being planned is `X.call(...)` */
static double g_plan_child_freq;
static unsigned long long g_plan_root_entries;
/* A call_method site whose profile is the builtin `Function.prototype.call` (a C callee) and X (kind 4): keep X alone, as a bytecode callee. */
static int thru_filter(const Q2Insn *ci, char hex[4][33], int kind[4], unsigned long long hits[4], int *cnt) {
  int k, k4 = 0, other = 0, w2 = 0;
  if (ci->rop != ROP_call_method || ci->win_n < 1 || getenv("QJS_AOT_THRUCOPY") == NULL) return 0;
  for (k = 0; k < *cnt; k++) {
    if (kind[k] == 4) k4++;
    else if (!(kind[k] == 2 && strncmp(hex[k], "js_function_call", 16) == 0)) other++;
  }
  if (k4 == 0 || other != 0) return 0;
  for (k = 0; k < *cnt; k++)
    if (kind[k] == 4) {
      memcpy(hex[w2], hex[k], 33);
      kind[w2] = 1;
      hits[w2] = hits[k];
      w2++;
    }
  *cnt = w2;
  return 1;
}
static int plan_copy(
    const JSAotGenFunc *cg, int has_recv, int call_pc, int parent, int depth, Q2InlReq **out, int *n,
    int *copied, const JSAotGenFunc **chain, int nchain, double pfreq) {
  InlCall calls[INL_MAXCALLS];
  int ncalls, idx, k, c, saved_n = *n, saved_copied = *copied, next = 0;
  Q2InlReq *q;
  Q2Func cf;
  if (inl_hot_on()) {
    /* hotness model: a cap on the requests the IR can number, the cumulative bytes of non-tiny callees, and the path frequency */
    if (*n >= 120) return 0;
    if (cg->len > inl_tiny() && *copied + cg->len > inl_budget() * (g_plan_poly ? 4 : 1)) return 0;
  } else if (*n >= (g_plan_poly ? 12 : 6) || *copied + cg->len > E_INLINE_COPY_BYTES * (g_plan_poly ? 4 : 1)) return 0;
  {
    /* a function already on the chain may be copied again up to QJS_AOT_INL_REC times (bounded unrolling of self and mutual recursion);
       the copy at the bound keeps the call, which is the ordinary entry */
    int seen = 0;
    for (k = 0; k < nchain; k++)
      if (chain[k] == cg || memcmp(chain[k]->digest, cg->digest, 16) == 0) seen++;
    if (seen > (int)inl_knob("QJS_AOT_INL_REC", 1)) return 0;
  }
  if (!inl_callee_ok(cg, has_recv, depth < 2 || inl_hot_on())) {
    if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  callee %s not ok: %s\n", cg->name, e_inl_why);
    return 0;
  }
  ncalls = inl_ncalls;
  memcpy(calls, inl_calls, sizeof(calls));
  q = realloc(*out, sizeof(**out) * (size_t)(*n + 1));
  if (q == NULL) return 0;
  *out = q;
  idx = *n;
  q[idx].g = cg;
  q[idx].call_pc = call_pc;
  q[idx].parent = parent;
  q[idx].lifted = 0;
  q[idx].fallback = 0;
  q[idx].thru = g_plan_thru;
  (*n)++;
  if (!inl_hot_on() || cg->len > inl_tiny()) *copied += cg->len;
  chain[nchain] = cg;
  (void)pfreq;
  if (ncalls > 0 && q2_build(cg, &cf) != 0) {
    q2_free(&cf);
    *n = saved_n;
    *copied = saved_copied;
    return 0;
  }
  /* the hottest call first (the hotness model spends the budget on the hottest sites first) */
  int corder[INL_MAXCALLS];
  for (c = 0; c < ncalls; c++) corder[c] = c;
  if (inl_hot_on())
    for (c = 1; c < ncalls; c++) {
      int x = corder[c], y = c - 1;
      while (y >= 0 && qjs_aot_prof_pc_count(cg->digest, calls[corder[y]].pc) < qjs_aot_prof_pc_count(cg->digest, calls[x].pc)) {
        corder[y + 1] = corder[y];
        y--;
      }
      corder[y + 1] = x;
    }
  for (int co_ = 0; co_ < ncalls; co_++) {
    c = corder[co_];
    char hex[4][33];
    int kind[4], cnt = 0, j, ci_ix = -1, ext = 0, nested_ok = 0, nested_thru = 0;
    unsigned long long hits[4];
    const JSAotGenFunc *cg2 = NULL;
    const Q2Insn *ci = NULL;
    for (j = 0; j < cf.ninsns; j++)
      if (cf.insns[j].pc == calls[c].pc) {
        ci = &cf.insns[j];
        ci_ix = j;
      }
    if (inl_hot_on() && ci != NULL &&
        (qjs_aot_prof_site_calls(cg->digest, ci->next) == 0 || (!qjs_aot_coldcopy_off() && qjs_aot_prof_copy_cold(cg->digest, ci->pc)))) {
      /* a call that never ran in the profile, or ran rarely: cold, so it is not copied and nothing below it is considered; it stays a call, which the
         copy leaves at (the generic body makes it) */
      if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  nested call at pc %d of %s never ran: left as a call\n", calls[c].pc, cg->name);
      continue;
    }
    if (ci != NULL && getenv("QJS_AOT_NOCOPYARR") == NULL && ci->rop == ROP_call_method && (ci->win_n == 1 || ci->win_n == 0) &&
        qjs_aot_prof_callees(cg->digest, ci->next, &cnt, hex, kind, hits) && cnt == 1 && kind[0] == 2 &&
        ((ci->win_n == 1 && strcmp(hex[0], "js_array_push:0") == 0) || (ci->win_n == 0 && strcmp(hex[0], "js_array_pop:0") == 0))) {
      /* Array.prototype.push: the copy does it in place (see e_arrayop_site) */
      continue;
    }
    if (ci != NULL && ci->win_n == 2 && getenv("QJS_AOT_NOOBJIS") == NULL && (ci->rop == ROP_call || ci->rop == ROP_call_method) &&
        qjs_aot_prof_callees(cg->digest, ci->next, &cnt, hex, kind, hits) && cnt == 1 && kind[0] == 2 && strcmp(hex[0], "js_object_is:0") == 0) {
      /* Object.is: the copy decides SameValue in place (see e_copy_objis_site) */
      continue;
    }
    if (ci != NULL && inl_hot_on() && getenv("QJS_AOT_NESTARMS") != NULL && ci->win_n <= 6 && ci->nredef == 0 && ci->ndef == 1 &&
        qjs_aot_prof_callees(cg->digest, ci->next, &cnt, hex, kind, hits) && cnt >= 2 && cnt <= 4) {
      /* a nested call with several compiled callees: one arm per callee inside the copy (a guard chain, the last guard leaves) */
      int all = 1, k2, ord[4], a2, b2, n0 = *n, c0 = *copied, ok = 1, lift2 = 0, jj;
      for (k2 = 0; k2 < cnt; k2++) {
        ord[k2] = k2;
        if (kind[k2] != 1 || !UNIT_HAS_NT(hex[k2])) all = 0;
      }
      for (a2 = 0; a2 < cnt; a2++)
        for (b2 = a2 + 1; b2 < cnt; b2++)
          if (hits[ord[b2]] > hits[ord[a2]]) { int tm = ord[a2]; ord[a2] = ord[b2]; ord[b2] = tm; }
      if (all) {
        for (jj = ci_ix + 1; jj < cf.ninsns; jj++)
          if (cf.insns[jj].rop == ROP_put_field) lift2 = 1;
        if (lift2 && getenv("QJS_AOT_NOMIDEXIT") != NULL) ok = 0;
        unsigned long long hit_all = 0, hit_armed = 0;
        int partial = getenv("QJS_AOT_PARTARMS") != NULL;
        for (k2 = 0; k2 < cnt; k2++) hit_all += hits[k2];
        for (k2 = 0; ok && k2 < cnt; k2++) {
          const JSAotGenFunc *ca = qjs_aot_unit_func(hex[ord[k2]]);
          int save_thru = g_plan_thru;
          g_plan_thru = 0;
          g_plan_poly = 1;
          if (ca != NULL && plan_copy(ca, calls[c].rop == ROP_call_method, calls[c].pc, idx, depth + 1, out, n, copied, chain, nchain + 1, pfreq))
            hit_armed += hits[ord[k2]];
          else if (!partial)
            ok = 0;
          g_plan_thru = save_thru;
        }
        /* A callee that gets no arm is called: the call stays, after the last guard (see q2_apply_inlines). */
        int realfb = partial && hit_armed < hit_all;
        if (ok && partial && *n == n0) ok = 0;
        if (ok && realfb) {
          int rq;
          for (rq = n0; rq < *n; rq++)
            if ((*out)[rq].parent == idx && (*out)[rq].call_pc == calls[c].pc) (*out)[rq].fallback = 1;
          lift2 = 1;
        }
        if (ok) {
          if (lift2) (*out)[idx].lifted = 1;
          if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  nested call at pc %d of %s: %d arms\n", calls[c].pc, cg->name, cnt);
          continue;
        }
        *n = n0;
        *copied = c0;
      }
      cnt = 0;
    }
    if (ci != NULL && ci->win_n <= 6 && ci->nredef == 0 && ci->ndef == 1 &&
        (inl_hot_on() || qjs_aot_prof_pc_count(cg->digest, ci->ppc) > 0 || qjs_aot_prof_pc_count(cg->digest, ci->onext) > 0) &&
        qjs_aot_prof_callees(cg->digest, ci->next, &cnt, hex, kind, hits) && ((nested_thru = thru_filter(ci, hex, kind, hits, &cnt)), 1) &&
        cnt == 1 && kind[0] == 1 && UNIT_HAS_NT(hex[0]))
      cg2 = qjs_aot_unit_func(hex[0]);
    if (cg2 != NULL && inl_hot_on()) {
      double sf = inl_site_freq(cg->digest, ci->next, 0), cf_ = pfreq * sf;
      if (cf_ < inl_freq_min() || (double)inl_count_floor() > cf_ * (double)(g_plan_root_entries > 0 ? g_plan_root_entries : 1)) cg2 = NULL;
      else g_plan_child_freq = cf_;
    }
    if (cg2 != NULL) {
      /* a copy of the callee, with no store of this callee after the call */
      int stores = 0;
      for (j = ci_ix + 1; j < cf.ninsns; j++)
        if (cf.insns[j].rop == ROP_put_field) {
          /* the store of a call's result, made by that call, is not one the nest has to put back */
          const Q2Insn *pc_ = j > 0 ? &cf.insns[j - 1] : NULL;
          int own_fused = pc_ != NULL && (pc_->rop == ROP_call_method) && pc_->narg >= 1 &&
                          cf.insns[j].narg >= 4 && cf.insns[j].arg[3].kind == 'r' &&
                          (cf.insns[j].arg[3].val / Q2_RS) == (pc_->arg[0].val / Q2_RS);
          if (!own_fused) stores = 1;
        }
      /* ... unless the call is not copied, below. With resumable copies a store after the call is no obstacle: a way out of the
         nest resumes the callee instead of replaying the call (the checker drops the copies if the nest cannot resume). */
      int lift = 0;
      if (stores && getenv("QJS_AOT_NOMIDEXIT") == NULL) {
        lift = 1;
        stores = 0;
      }
      if (!stores) {
        int save_thru = g_plan_thru;
        g_plan_thru = nested_thru;
        nested_ok = plan_copy(cg2, calls[c].rop == ROP_call_method, calls[c].pc, idx, depth + 1, out, n, copied,
                              chain, nchain + 1, g_plan_child_freq);
        g_plan_thru = save_thru;
      }
      if (nested_ok && lift) (*out)[idx].lifted = 1;
      if (!nested_ok && e_inline_allow_ext && getenv("QJS_AOT_NOEXTCALL") == NULL && next == 0 && ci->rop == ROP_call_method &&
          qjs_aot_native_capable(hex[0]) && ci->win_n >= qjs_aot_unit_argc(hex[0])) {
        /* A call that stays a call. Nothing after it may leave the copy: only the store of its result
           into a field, then moves and the return. */
        const Q2Insn *pf = ci_ix + 1 < cf.ninsns ? &cf.insns[ci_ix + 1] : NULL;
        int fused = pf != NULL && pf->rop == ROP_put_field && pf->narg >= 4 && pf->arg[3].kind == 'r' &&
                    ci->narg >= 1 && ci->arg[0].kind == 'r' && (pf->arg[3].val / Q2_RS) == (ci->arg[0].val / Q2_RS) &&
                    (pf->arg[0].val / Q2_RS) != (ci->arg[0].val / Q2_RS);
        for (j = ci_ix + 2; fused && j < cf.ninsns; j++) {
          if (cf.insns[j].pc <= ci->pc) continue;
          if (!e_never_exits(&cf.insns[j])) fused = 0;
          /* the result is not read again */
          if (fused) {
            int u;
            for (u = 0; u < cf.insns[j].nuse; u++)
              if (cf.values[cf.insns[j].use[u]].reg == (int)(ci->arg[0].val / Q2_RS)) fused = 0;
          }
        }
        for (j = 0; fused && j < cf.ninsns; j++)
          if (cf.insns[j].pc > ci->pc && j != ci_ix + 1 && !e_never_exits(&cf.insns[j])) fused = 0;
        if (fused) {
          ext = 1;
          next++;
        }
      }
      if (!nested_ok && !ext && inl_hot_on() && ci != NULL && e_copy_real_call_ok(cg->digest, ci->next) && ci->win_n <= 6 && ci->ndef == 1 && ci->nredef == 0) {
        /* the call stays a real call inside the copy; stores after it need the nest to resume */
        int jj, stores2 = 0;
        for (jj = ci_ix + 1; jj < cf.ninsns; jj++)
          if (cf.insns[jj].rop == ROP_put_field) stores2 = 1;
        if (stores2) (*out)[idx].lifted = 1;
        ext = 1;
      }
      if (!nested_ok && !ext) {
        if (getenv("QJS_AOT_DEBUG_INL"))
          fprintf(stderr, "  nested call at pc %d of %s: callee refused\n", calls[c].pc, cg->name);
        q2_free(&cf);
        *n = saved_n;
        *copied = saved_copied;
        return 0;
      }
    } else {
      if (getenv("QJS_AOT_DEBUG_INL"))
        {
          char hx2[4][33];
          int kd2[4], c2 = 0;
          unsigned long long ht2[4];
          fprintf(stderr, "  nested call at pc %d of %s: no single compiled callee", calls[c].pc, cg->name);
          if (ci != NULL && qjs_aot_prof_callees(cg->digest, ci->next, &c2, hx2, kd2, ht2)) {
            int z;
            for (z = 0; z < c2 && z < 4; z++) fprintf(stderr, " [kind %d %s hits %llu unit %d]", kd2[z], kd2[z] == 1 ? hx2[z] : (kd2[z] == 4 ? "thru" : hx2[z]), ht2[z], kd2[z] == 1 ? qjs_aot_unit_has(hx2[z]) : -1);
          } else {
            fprintf(stderr, " [no callee record%s]", ci == NULL ? ", no insn" : "");
          }
          fprintf(stderr, "\n");
        }
      if (inl_hot_on() && ci != NULL && e_copy_real_call_ok(cg->digest, ci->next) && ci->win_n <= 6 && ci->ndef == 1 && ci->nredef == 0) {
        /* the call cannot be copied: it stays a real call inside the copy (emit_copy_real_call); stores after it need the nest to resume */
        int jj;
        for (jj = ci_ix + 1; jj < cf.ninsns; jj++)
          if (cf.insns[jj].rop == ROP_put_field) (*out)[idx].lifted = 1;
        continue;
      }
      q2_free(&cf);
      *n = saved_n;
      *copied = saved_copied;
      return 0;
    }
  }
  if (ncalls > 0) q2_free(&cf);
  if (getenv("QJS_AOT_DEBUG_INL"))
    fprintf(stderr, "  copy %s at %d (parent %d, depth %d, %d calls)\n", cg->name, call_pc, parent, depth, ncalls);
  return 1;
}

int e_plan_nopoly, e_plan_used_poly;
/* Set while a function is emitted again after its first emission was refused: callees stay calls. */
int e_plan_off;
int e_plan_inline(const Q2Func *fn, Q2InlReq **out) {
  int i, n = 0, copied = 0;
  *out = NULL;
  e_plan_used_poly = 0;
  if (e_plan_off || getenv("QJS_AOT_NOIRINLINE") != NULL) return 0;
  g_plan_poly = 0;
  int *ord = malloc(sizeof(int) * (size_t)(fn->ninsns > 0 ? fn->ninsns : 1)), oi;
  if (ord == NULL) return 0;
  for (oi = 0; oi < fn->ninsns; oi++) ord[oi] = oi;
  if (inl_hot_on())
    for (oi = 1; oi < fn->ninsns; oi++) { /* the hottest sites first */
      int x = ord[oi], y = oi - 1;
      unsigned long long cx = qjs_aot_prof_pc_count(fn->g->digest, fn->insns[x].ppc);
      while (y >= 0 && qjs_aot_prof_pc_count(fn->g->digest, fn->insns[ord[y]].ppc) < cx) {
        ord[y + 1] = ord[y];
        y--;
      }
      ord[y + 1] = x;
    }
  for (oi = 0; oi < fn->ninsns && n < (inl_hot_on() ? 120 : 12); oi++) {
    const Q2Insn *in;
    i = ord[oi];
    in = &fn->insns[i];
    char hex[4][33];
    int kind[4], cnt = 0, k;
    unsigned long long hits[4];
    const JSAotGenFunc *cg;
    const JSAotGenFunc *chain[64];
    Q2InlReq *q = NULL;
    if ((in->rop != ROP_call && in->rop != ROP_call_method) || in->xpc >= 0 || in->own || in->inlg) continue;
    if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "inl %s@%d: win_n=%d nredef=%d ndef=%d count=%llu\n", fn->g->name, in->pc, in->win_n, in->nredef, in->ndef, qjs_aot_prof_pc_count(fn->g->digest, in->ppc));
    if (in->win_n > 6 || in->nredef != 0 || in->ndef != 1) continue;
    if (qjs_aot_prof_pc_count(fn->g->digest, in->ppc) == 0) continue;
    if (!qjs_aot_prof_callees(fn->g->digest, in->next, &cnt, hex, kind, hits) || cnt < 1 || cnt > 4) {
      if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  callees cnt=%d\n", cnt);
      continue;
    }
    g_plan_thru = thru_filter(in, hex, kind, hits, &cnt);
    /* A call the profile saw with several compiled callees gets one copy per callee, tried in turn (see q2_apply_inlines);
       a callee that is not compiled in this unit, or a builtin, leaves the call as the fall-back of the last guard. */
    {
      int arm_max = getenv("QJS_AOT_NOSWITCH") != NULL || e_plan_nopoly ? 1 : 4, narm = 0, order[4], ai, aj;
      int n0 = n, c0 = copied;
      if (cnt > 1) g_plan_poly = 1;
      for (ai = 0; ai < cnt; ai++) order[ai] = ai;
      for (ai = 0; ai < cnt; ai++)
        for (aj = ai + 1; aj < cnt; aj++)
          if (hits[order[aj]] > hits[order[ai]]) { int tmp = order[ai]; order[ai] = order[aj]; order[aj] = tmp; }
      if (cnt > 1 && (getenv("QJS_AOT_NOSWITCH") != NULL || e_plan_nopoly)) continue;
      for (ai = 0; ai < cnt && narm < arm_max; ai++) {
        int c1 = order[ai], n_before = n;
        if (kind[c1] != 1) { if (cnt > 1) continue; else break; }
        if (!UNIT_HAS_NT(hex[c1])) { if (getenv("QJS_AOT_DEBUG_INL")) fprintf(stderr, "  not in unit\n"); continue; }
        cg = qjs_aot_unit_func(hex[c1]);
        if (cg == NULL || cg == fn->g || memcmp(cg->digest, fn->g->digest, 16) == 0) continue;
        if (getenv("QJS_AOT_INLDEDUP") != NULL) {
          for (k = 0; k < n; k++)
            if ((*out)[k].g == cg) break;
          if (k < n) continue;
        }
        if (copied + cg->len > E_INLINE_COPY_BYTES * (g_plan_poly ? 4 : 1)) {
          char fh[33];
          int di;
          for (di = 0; di < 16; di++) snprintf(fh + 2 * di, 3, "%02x", fn->g->digest[di]);
          e_report_copycap(fh, hex[c1], copied, cg->len, E_INLINE_COPY_BYTES);
          continue;
        }
        chain[0] = fn->g;
        (void)q;
        {
          double pf = 1.0;
          if (inl_hot_on()) {
            pf = inl_site_freq(fn->g->digest, in->next, 0);
            g_plan_root_entries = qjs_aot_prof_entries(fn->g->digest);
            if (pf < inl_freq_min() || (double)inl_count_floor() > pf * (double)(g_plan_root_entries > 0 ? g_plan_root_entries : 1)) continue;
          }
          plan_copy(cg, in->rop == ROP_call_method, in->pc, -1, 0, out, &n, &copied, chain, 1, pf);
        }
        if (n > n_before) narm++;
      }
      /* The last arm's guard leaves when the callee is none of the arms'. That is only cheap if the arms cover the callees the
         call really has: a call with a callee that gets no arm stays a call (the guarded native-call chain). */
      if (cnt > 1 && narm > 0) e_plan_used_poly = 1;
      if (cnt > 1 && getenv("QJS_AOT_DEBUG_INL"))
        fprintf(stderr, "  polymorphic call %s@%d: %d callees, %d arms%s\n", fn->g->name, in->pc, cnt, narm, narm < cnt ? " (dropped)" : "");
      /* The last guard leaves for the call when the callee is none of the arms'. That is only cheap if the arms cover every callee the
         profile saw; a call with a callee that gets no arm stays a call (the guarded chain of native calls). Keeping the call as the
         fall-back of the guards instead (QJS_AOT_POLYFALLBACK=1) makes every join after it a join with a call, and costs more than it saves. */
      if (cnt > 1) {
        if (narm < cnt && getenv("QJS_AOT_POLYFALLBACK") == NULL) {
          n = n0;
          copied = c0;
        } else if (narm > 0 && narm < cnt || (narm == cnt && getenv("QJS_AOT_POLYFALLBACK") != NULL)) {
          int rq;
          for (rq = n0; rq < n; rq++)
            if ((*out)[rq].parent < 0) (*out)[rq].fallback = 1;
        }
      }
    }
  }
  free(ord);
  return n;
}

/* ---- objects that never escape ---------------------------------------------
   `new C(a, b)` where C only stores its parameters into fields of `this` makes an object that is its
   arguments: when every use of it is a read of one of those fields, a copy, or a join with another such
   object, the object is never made. See q2_apply_rewrites. */
int e_gfold_value(const Q2Func *fn, const Q2Insn *in, int32_t *val);
static int ctor_summary(const JSAotGenFunc *cg, CtorSum *out) {
  Q2Func cf;
  /* per register: 1 `this`, 2 + k parameter k, -1 - c constant c of the tables below, 0 anything else */
  int i, ok = 1, kind[512], nreg, nk = 0, dbg = getenv("QJS_AOT_DEBUG_VIRT") != NULL;
  int kfk[64], krop[64], kgoff[64];
  int64_t kcon[64];
  memset(out, 0, sizeof(*out));
  if (cg->func_kind != 0 || cg->ctl_count != 0 || cg->light_var_count != 0 || cg->reg_count > 500) return 0;
  if (q2_build(cg, &cf) < 0) {
    q2_free(&cf);
    return 0;
  }
  nreg = cg->reg_count;
  for (i = 0; i < 512; i++) kind[i] = 0;
  out->nparams = cg->arg_count;
  if (cf.nblocks != 1) ok = 0;
  for (i = 0; ok && i < cf.ninsns; i++) {
    const Q2Insn *in = &cf.insns[i];
    int d, s;
    switch (in->rop) {
      case ROP_get_arg:
        d = (int)(in->arg[0].val / Q2_RS);
        if (d < nreg) kind[d] = 2 + (int)in->arg[1].val; else ok = 0;
        break;
      case ROP_get_arg2:
        d = (int)(in->arg[0].val / Q2_RS);
        if (d < nreg) kind[d] = 2 + (int)in->arg[1].val; else ok = 0;
        d = (int)(in->arg[2].val / Q2_RS);
        if (d < nreg) kind[d] = 2 + (int)in->arg[3].val; else ok = 0;
        break;
      case ROP_load_this:
        d = (int)(in->arg[0].val / Q2_RS);
        if (d < nreg) kind[d] = 1; else ok = 0;
        break;
      case ROP_move:
      case ROP_move_s:
      case ROP_move_xfer:
        d = (int)(in->arg[0].val / Q2_RS);
        s = (int)(in->arg[1].val / Q2_RS);
        if (d < nreg && s < nreg) kind[d] = kind[s]; else ok = 0;
        break;
      case ROP_load_undefined:
      case ROP_load_null:
      case ROP_load_true:
      case ROP_load_false:
      case ROP_load_i8:
      case ROP_load_i8_s:
      case ROP_load_i32:
        d = (int)(in->arg[0].val / Q2_RS);
        if (d >= nreg || nk >= 64) {
          ok = 0;
          break;
        }
        kfk[nk] = Q2_VF_CONST;
        krop[nk] = in->rop;
        kcon[nk] = in->narg >= 2 ? in->arg[1].val : 0;
        kgoff[nk] = -1;
        kind[d] = -1 - nk++;
        break;
      case ROP_get_global: {
        int32_t gv;
        d = (int)(in->arg[0].val / Q2_RS);
        if (d >= nreg || nk >= 64 || in->narg < 2 || in->arg[1].kind != 'a' || in->arg[1].off < 0 || !e_gfold_value(&cf, in, &gv)) {
          ok = 0;
          break;
        }
        kfk[nk] = Q2_VF_GFOLD;
        krop[nk] = ROP_load_i32;
        kcon[nk] = gv;
        kgoff[nk] = in->arg[1].off;
        kind[d] = -1 - nk++;
        break;
      }
      case ROP_put_field: {
        int recv = (int)(in->arg[0].val / Q2_RS), val = (int)(in->arg[3].val / Q2_RS), j;
        if (recv >= nreg || val >= nreg || kind[recv] != 1 || (kind[val] < 2 && kind[val] >= 0) || out->nfields >= Q2_VMAXF) {
          ok = 0;
          break;
        }
        for (j = 0; j < out->nfields; j++)
          if (out->atom[j] == (int)in->arg[1].val) ok = 0;
        {
          int sa, st = -1;
          for (sa = 0; sa < in->narg; sa++)
            if (in->arg[sa].kind == 's') st = (int)in->arg[sa].val;
          if (st < 0 || st > 65535) {
            ok = 0;
            break;
          }
          out->site[out->nfields] = st;
        }
        if (in->arg[1].kind != 'a' || in->arg[1].off < 0) {
          ok = 0;
          break;
        }
        out->atom[out->nfields] = (int)in->arg[1].val;
        out->aoff[out->nfields] = in->arg[1].off;
        if (kind[val] >= 2) {
          out->fkind[out->nfields] = Q2_VF_ARG;
          out->argidx[out->nfields] = kind[val] - 2;
          out->goff[out->nfields] = -1;
        } else {
          int c = -1 - kind[val];
          out->fkind[out->nfields] = kfk[c];
          out->argidx[out->nfields] = -1;
          out->crop[out->nfields] = krop[c];
          out->con[out->nfields] = kcon[c];
          out->goff[out->nfields] = kgoff[c];
        }
        out->nfields++;
        break;
      }
      case ROP_return_undefined:
        break;
      default:
        if (dbg) {
          char nm[64];
          e_rop_name(in->rop, nm, sizeof(nm));
          fprintf(stderr, "virt: constructor body: %s at pc %d is not a field store\n", nm, (int)in->pc);
        }
        ok = 0;
    }
  }
  q2_free(&cf);
  return ok && out->nfields > 0;
}

/* The field map of the constructor with this digest when its body only stores parameters into fields of `this`:
   the count, and per field the code offset of its atom and the parameter it stores. */
int e_ctor_fields(const char hex[33], int *nf, int aoff[8], int argidx[8]) {
  const JSAotGenFunc *cg = qjs_aot_unit_func(hex);
  CtorSum sm;
  int i;
  if (cg == NULL || !ctor_summary(cg, &sm) || sm.nfields <= 0 || sm.nfields > 8) return 0;
  for (i = 0; i < sm.nfields; i++) {
    if (sm.aoff[i] < 0 || sm.fkind[i] != Q2_VF_ARG) return 0;
    aoff[i] = sm.aoff[i];
    argidx[i] = sm.argidx[i];
  }
  *nf = sm.nfields;
  return 1;
}

int e_copy_real_call_ok(const uint8_t digest[16], int next_pc) {
  char hex[4][33];
  int kind[4], n = 0, k;
  unsigned long long hits[4];
  if (getenv("QJS_AOT_REALCALL") != NULL) return 1;
  if (getenv("QJS_AOT_NOBUILTINCALL") != NULL) return 0;
  if (!qjs_aot_prof_callees(digest, next_pc, &n, hex, kind, hits) || n < 1 || n > 3) return 0;
  for (k = 0; k < n; k++)
    if (kind[k] != 2) return 0;
  return 1;
}

/* A construct of a plain constructor the profile saw with one target: the target and what it does. */
static int ctor_candidate(const Q2Func *fn, const Q2Insn *ci, const JSAotGenFunc **cg_out, CtorSum *sum) {
  char hex[4][33];
  int kind[4], cnt = 0;
  unsigned long long hits[4];
  const JSAotGenFunc *cg;
  if (ci->rop != ROP_construct || ci->ndef != 1 || ci->nuse < 2 || ci->win_n > 8) return 0;
  if (ci->use[0] != ci->use[1]) return 0; /* new.target is the constructor */
  if (!qjs_aot_prof_callees(e_dg(fn, ci), ci->onext, &cnt, hex, kind, hits) || cnt != 1 || kind[0] != 1) return 0;
  if (!UNIT_HAS_NT(hex[0])) return 0;
  cg = qjs_aot_unit_func(hex[0]);
  if (cg == NULL || !ctor_summary(cg, sum) || sum->nparams > 8) return 0;
  *cg_out = cg;
  return 1;
}

typedef struct UseRef {
  int insn;  /* the instruction, or -1 for a block-edge use */
  int slot;  /* operand slot / edge index */
  int param; /* for an edge use, the receiving parameter's value */
} UseRef;

static int uf_find(int *p, int x) {
  while (p[x] != x) {
    p[x] = p[p[x]];
    x = p[x];
  }
  return x;
}

static int rw_push(Q2Rewrite **rw, int *nrw, int *caprw, int kind, int pc, int web, int arg) {
  if (*nrw == *caprw) {
    int nc = *caprw ? *caprw * 2 : 16;
    Q2Rewrite *q = realloc(*rw, sizeof(**rw) * (size_t)nc);
    if (q == NULL) return -1;
    *rw = q;
    *caprw = nc;
  }
  (*rw)[*nrw].kind = kind;
  (*rw)[*nrw].pc = pc;
  (*rw)[*nrw].web = web;
  (*rw)[*nrw].arg = arg;
  (*nrw)++;
  return 0;
}

/* An object literal that could be virtual: `object_template` of a template whose every property the
   literal's own `object_fill` (the only fill of that value) writes, all in the program the template is in. Its fields are
   the template's properties, in order. */
static int lit_candidate(const Q2Func *fn, int ti_insn, const JSAotGenFunc **cg_out, CtorSum *sum) {
  const Q2Insn *ti = &fn->insns[ti_insn];
  const JSAotGenFunc *g = q2_insn_g(fn, ti);
  int t, j, nfill = 0, n = -1;
  if (getenv("QJS_AOT_NOVIRTLIT") != NULL) return 0;
  if (ti->rop != ROP_object_template || ti->ndef != 1 || ti->narg < 2) return 0;
  t = (int)ti->arg[1].val;
  if (g == NULL || t < 0 || t >= g->objlit_count || g->objlit_atoms == NULL || g->objlit_atoms[t] == NULL) return 0;
  for (j = 0; j < fn->ninsns; j++) {
    const Q2Insn *fi = &fn->insns[j];
    if (fi->rop != ROP_object_fill || fi->nuse < 1 || fi->use[0] != ti->def[0]) continue;
    if (fi->own != ti->own || fi->narg < 4 || (int)fi->arg[3].val != t || fi->win_val == NULL) return 0;
    n = (int)fi->arg[2].val;
    nfill++;
  }
  if (nfill != 1 || n < 1 || n != (int)g->objlit_nprops[t] || n > Q2_VMAXF) return 0;
  memset(sum, 0, sizeof(*sum));
  sum->nfields = n;
  for (j = 0; j < n; j++) {
    sum->atom[j] = (int)g->objlit_atoms[t][j];
    sum->aoff[j] = -1;
    sum->site[j] = -1;
    sum->fkind[j] = Q2_VF_CONST;
    sum->crop[j] = ROP_load_undefined;
  }
  sum->lit = 1;
  sum->ti = t;
  sum->own = ti->own;
  *cg_out = g;
  return 1;
}

/* An array literal that could be virtual: `array_from` of a window of at most Q2_VMAXF elements. Its fields are its elements, in
   order; any array literal of as many elements may share its web (they are all made the same way). */
static int arr_candidate(const Q2Func *fn, int ai, CtorSum *sum) {
  const Q2Insn *in = &fn->insns[ai];
  int j, n;
  if (getenv("QJS_AOT_NOVIRTARR") != NULL) return 0;
  if (in->rop != ROP_array_from || in->ndef != 1 || in->narg < 3 || in->arg[2].kind != 'b' || in->win_val == NULL) return 0;
  n = (int)in->arg[2].val;
  if (n < 1 || n > Q2_VMAXF || n != in->win_n) return 0;
  memset(sum, 0, sizeof(*sum));
  sum->nfields = n;
  for (j = 0; j < n; j++) {
    sum->atom[j] = -1;
    sum->aoff[j] = -1;
    sum->site[j] = -1;
    sum->fkind[j] = Q2_VF_CONST;
    sum->crop[j] = ROP_load_undefined;
  }
  sum->lit = 2;
  sum->ti = -1;
  sum->own = in->own;
  return 1;
}

/* The constant index `key` an element read takes, when it has one. */
static int elem_const_key(const Q2Func *fn, Q2ValueId key, int *idx) {
  const Q2Value *kv;
  if (key >= (Q2ValueId)fn->nvalues) return 0;
  kv = &fn->values[key];
  if (kv->is_const && kv->con_kind == Q2_CON_INT) {
    *idx = (int)kv->con;
    return 1;
  }
  if (kv->insn >= 0) {
    const Q2Insn *d = &fn->insns[kv->insn];
    if ((d->rop == ROP_load_i8 || d->rop == ROP_load_i8_s || d->rop == ROP_load_i32) && d->narg >= 2) {
      *idx = (int)d->arg[1].val;
      return 1;
    }
  }
  return 0;
}

int e_plan_virtual(const Q2Func *fn, Q2VWeb **webs_out, int *nwebs_out, Q2Rewrite **rw_out, int *nrw_out) {
  EFacts facts;
  int nv = fn->nvalues, i, k, c, j, nweb = 0, nrw = 0, caprw = 0, ret = 0, dbg, pass, changed;
  uint8_t *isreal = NULL;
  UseRef **uses = NULL;
  int *nuses = NULL, *capuses = NULL, *uf = NULL, *candof = NULL, *memlist = NULL, *claimed_root = NULL;
  Q2VWeb *webs = NULL;
  Q2Rewrite *rw = NULL;
  CtorSum *sums = NULL;
  const JSAotGenFunc **cgs = NULL;
  int ncand = 0;
  *webs_out = NULL;
  *nwebs_out = 0;
  *rw_out = NULL;
  *nrw_out = 0;
  if (getenv("QJS_AOT_NOVIRT") != NULL || nv <= 0) return 0;
  dbg = getenv("QJS_AOT_DEBUG_VIRT") != NULL;
  if (dbg) fprintf(stderr, "virt-fn %s\n", fn->g->name);
  memset(&facts, 0, sizeof(facts));
  {
    int saved = e_facts_pure_ok;
    e_facts_pure_ok = 0;
    e_facts_virtual_planning = 1;
    if (e_facts_run(fn, &facts, 1) < 0) {
      e_facts_pure_ok = saved;
      e_facts_virtual_planning = 0;
      return 0;
    }
    e_facts_pure_ok = saved;
  }
  uses = calloc((size_t)nv, sizeof(*uses));
  nuses = calloc((size_t)nv, sizeof(int));
  capuses = calloc((size_t)nv, sizeof(int));
  uf = malloc(sizeof(int) * (size_t)nv);
  candof = malloc(sizeof(int) * (size_t)nv);
  memlist = malloc(sizeof(int) * (size_t)nv);
  claimed_root = calloc((size_t)nv, sizeof(int));
  sums = calloc((size_t)fn->ninsns + 1, sizeof(*sums));
  cgs = calloc((size_t)fn->ninsns + 1, sizeof(*cgs));
  isreal = calloc((size_t)fn->ninsns + 1, 1);
  if (!uses || !nuses || !capuses || !uf || !candof || !memlist || !claimed_root || !sums || !cgs || !isreal) goto done;
  for (i = 0; i < nv; i++) {
    uf[i] = i;
    candof[i] = -1;
  }
#define ADD_USE(val_, ins_, slot_, par_)                                                       \
  do {                                                                                          \
    Q2ValueId vv_ = (val_);                                                                     \
    if (vv_ < (Q2ValueId)nv) {                                                                  \
      if (nuses[vv_] == capuses[vv_]) {                                                         \
        int nc_ = capuses[vv_] ? capuses[vv_] * 2 : 4;                                          \
        UseRef *q_ = realloc(uses[vv_], sizeof(UseRef) * (size_t)nc_);                          \
        if (q_ == NULL) goto done;                                                              \
        uses[vv_] = q_;                                                                         \
        capuses[vv_] = nc_;                                                                     \
      }                                                                                         \
      uses[vv_][nuses[vv_]].insn = (ins_);                                                      \
      uses[vv_][nuses[vv_]].slot = (slot_);                                                     \
      uses[vv_][nuses[vv_]].param = (par_);                                                     \
      nuses[vv_]++;                                                                             \
    }                                                                                           \
  } while (0)
  for (i = 0; i < fn->ninsns; i++) {
    const Q2Insn *in = &fn->insns[i];
    for (k = 0; k < in->nuse; k++) ADD_USE(in->use[k], i, k, -1);
    for (k = 0; k < in->win_n; k++) ADD_USE(in->win_val[k], i, 100 + k, -1);
    for (k = 0; k < in->nredef; k++) ADD_USE(in->redef_val[k], i, 200 + k, -1);
    if ((in->rop == ROP_move || in->rop == ROP_move_s || in->rop == ROP_move_xfer) && in->ndef == 1 && in->nuse >= 1 &&
        in->vk == 0) {
      int a = uf_find(uf, (int)in->use[0]), b = uf_find(uf, (int)in->def[0]);
      if (a != b) uf[a] = b;
    }
  }
  for (i = 0; i < fn->nblocks; i++) {
    const Q2Block *b = &fn->blocks[i];
    int n;
    for (n = 0; n < b->nsucc; n++) {
      Q2Block *sb = b->succ_block[n] >= 0 && b->succ_block[n] < fn->nblocks ? &fn->blocks[b->succ_block[n]] : NULL;
      for (k = 0; k < b->nedge_args[n]; k++) {
        Q2ValueId av = b->edge_arg[n][k];
        if (av == Q2_NO_VALUE) continue;
        ADD_USE(av, -1, n, sb != NULL && k < sb->nparams ? (int)sb->param_val[k] : -1);
        if (sb != NULL && k < sb->nparams) {
          int a = uf_find(uf, (int)av), bb = uf_find(uf, (int)sb->param_val[k]);
          if (a != bb) uf[a] = bb;
        }
      }
    }
  }
  /* the constructs that could be virtual */
  for (c = 0; c < fn->ninsns; c++) {
    const Q2Insn *ci = &fn->insns[c];
    const JSAotGenFunc *cg;
    if (ci->rop == ROP_object_template && ci->ndef == 1) {
      if (!lit_candidate(fn, c, &cg, &sums[ncand])) {
        if (dbg) fprintf(stderr, "virt: literal at pc %d own %d is not a candidate\n", (int)ci->pc, (int)ci->own);
        continue;
      }
      if (dbg) fprintf(stderr, "virt: candidate literal at pc %d own %d (%d fields)\n", (int)ci->pc, (int)ci->own, sums[ncand].nfields);
      cgs[ncand] = cg;
      candof[ci->def[0]] = ncand;
      ncand++;
      continue;
    }
    if (ci->rop == ROP_array_from && ci->ndef == 1) {
      if (!arr_candidate(fn, c, &sums[ncand])) continue;
      if (dbg) fprintf(stderr, "virt: candidate array at pc %d own %d (%d elements)\n", (int)ci->pc, (int)ci->own, sums[ncand].nfields);
      cgs[ncand] = NULL;
      candof[ci->def[0]] = ncand;
      ncand++;
      continue;
    }
    if (ci->rop != ROP_construct || ci->ndef != 1) continue;
    if (!ctor_candidate(fn, ci, &cg, &sums[ncand])) {
      if (dbg) fprintf(stderr, "virt: construct at pc %d own %d is not a candidate\n", (int)ci->pc, (int)ci->own);
      continue;
    }
    if (dbg) fprintf(stderr, "virt: candidate construct at pc %d own %d\n", (int)ci->pc, (int)ci->own);
    cgs[ncand] = cg;
    candof[ci->def[0]] = ncand;
    ncand++;
  }
  /* A web is judged with the constructs of the other candidate webs taken as not allocating; a
     candidate whose web fails is real from then on, and the webs are judged again until none changes. */
  for (pass = 0; pass < 8; pass++) {
  changed = 0;
  nweb = 0;
  nrw = 0;
  free(webs);
  webs = NULL;
  memset(claimed_root, 0, sizeof(int) * (size_t)nv);
  for (c = 0; c < fn->ninsns; c++) {
    const Q2Insn *ci = &fn->insns[c];
    int root, nmem = 0, ok = 1, first_rw = nrw, nc2 = 0, cands[16], cc0 = -1, m;
    if ((ci->rop != ROP_construct && ci->rop != ROP_object_template && ci->rop != ROP_array_from) || ci->ndef != 1 ||
        candof[ci->def[0]] < 0)
      continue;
    root = uf_find(uf, (int)ci->def[0]);
    if (claimed_root[root]) continue;
    claimed_root[root] = 1;
    if (isreal[candof[ci->def[0]]]) continue;
    for (m = 0; m < nv; m++)
      if (uf_find(uf, m) == root) memlist[nmem++] = m;
    /* what makes each member: a candidate construct of the one constructor, a copy, or a join */
    for (j = 0; ok && j < nmem; j++) {
      const Q2Value *mv = &fn->values[memlist[j]];
      if (mv->insn < 0) continue; /* a block parameter */
      {
        const Q2Insn *di = &fn->insns[mv->insn];
        if ((di->rop == ROP_move || di->rop == ROP_move_s || di->rop == ROP_move_xfer) && di->vk == 0) continue;
        if ((di->rop == ROP_construct || di->rop == ROP_object_template || di->rop == ROP_array_from) && candof[memlist[j]] >= 0) {
          const CtorSum *s0, *s1;
          if (cc0 < 0) cc0 = candof[memlist[j]];
          s0 = &sums[cc0];
          s1 = &sums[candof[memlist[j]]];
          if (nc2 >= 16 || s0->lit != s1->lit) ok = 0;
          else if (s0->lit == 2 ? s0->nfields != s1->nfields
                                : (cgs[candof[memlist[j]]] != cgs[cc0] || s0->ti != s1->ti || s0->own != s1->own)) ok = 0;
          else cands[nc2++] = mv->insn;
        } else {
          ok = 0;
          if (dbg) {
            char nm[64];
            e_rop_name(di->rop, nm, sizeof(nm));
            fprintf(stderr, "virt:   member %d defined by %s at pc %d\n", memlist[j], nm, (int)di->pc);
          }
        }
      }
    }
    if (dbg) fprintf(stderr, "virt: web at pc %d: members=%d constructs=%d ok=%d\n", (int)ci->pc, nmem, nc2, ok);
    /* what each member is used for */
    for (j = 0; ok && j < nmem; j++) {
      int x = memlist[j];
      for (k = 0; k < nuses[x] && ok; k++) {
        const UseRef *u = &uses[x][k];
        const Q2Insn *ui;
        if (u->insn < 0) continue; /* an edge into a member join: in the web */
        ui = &fn->insns[u->insn];
        if (ui->rop == ROP_move_xfer) continue; /* (a copy that empties its source) */
        if (ui->vk != 0) {
          ok = 0;
        } else if ((ui->rop == ROP_move || ui->rop == ROP_move_s) && ui->ndef == 1 && u->slot == 0) {
          continue;
        } else if (ui->inlg) {
          continue; /* the guard of a copied callee: the copy reads the object as the receiver or an argument */
        } else if (ui->cold && sums[cc0].lit && getenv("QJS_AOT_NOVIRTCOLD") == NULL) {
          continue; /* a copy's cold stub: the way out there makes the literal from its fields' registers (e_virt_expr) */
        } else if ((ui->rop == ROP_get_field || ui->rop == ROP_get_field_own || ui->rop == ROP_get_field2 ||
                    ui->rop == ROP_get_field2_own) &&
                   ui->nuse >= 1 && u->slot == 0 && ui->ndef == 1 && ui->narg >= 3) {
          int found = -1, site = -1, sa;
          const CtorSum *sm = &sums[cc0];
          for (sa = 0; sa < sm->nfields; sa++)
            if (sm->atom[sa] == (int)ui->arg[2].val) found = sa;
          for (sa = 0; sa < ui->narg; sa++)
            if (ui->arg[sa].kind == 's') site = (int)ui->arg[sa].val;
          if (found >= 0) {
            if (rw_push(&rw, &nrw, &caprw, Q2_RW_GET, ui->pc, nweb, found) < 0) goto done;
          } else if (!sm->lit && site >= 0 && e_facts_site_group(&facts, site) >= 0 && e_facts_site_proto(&facts, site) == 1) {
            if (rw_push(&rw, &nrw, &caprw, Q2_RW_PROTO, ui->pc, nweb, 0) < 0) goto done;
          } else if (sm->lit == 1 && e_copy_absent_read(fn, ui) && getenv("QJS_AOT_NOVIRTABSENT") == NULL) {
            /* a property the literal does not make (`config.key`): undefined while no link of its chain has it */
            if (rw_push(&rw, &nrw, &caprw, Q2_RW_ABSENT, ui->pc, nweb, 0) < 0) goto done;
          } else {
            ok = 0;
          }
        } else if (ui->rop == ROP_get_element && sums[cc0].lit == 2 && u->slot == 0 && ui->nuse >= 2 && ui->ndef == 1) {
          /* an element read at a constant index of an array literal: the element's register (an index past its end reads the
             array's prototype chain, so it keeps the array real) */
          int ix = -1;
          if (!elem_const_key(fn, ui->use[1], &ix) || ix < 0 || ix >= sums[cc0].nfields) ok = 0;
          else if (rw_push(&rw, &nrw, &caprw, Q2_RW_GET, ui->pc, nweb, ix) < 0) goto done;
        } else if ((ui->rop == ROP_get_field_chain || ui->rop == ROP_get_field_chain_own) && u->slot == 0 && ui->narg >= 8 &&
                   ui->arg[0].kind == 'r' && ui->arg[2].kind == 'a' && ui->arg[4].kind == 'r' && ui->arg[6].kind == 'a' &&
                   ui->arg[7].kind == 's') {
          /* a chained read whose first link is a field: the field's register, then a read of the second link */
          int found = -1, sa;
          const CtorSum *sm = &sums[cc0];
          for (sa = 0; sa < sm->nfields; sa++)
            if (sm->atom[sa] == (int)ui->arg[2].val) found = sa;
          /* a miss of the second link runs the chain again from its receiver, which the first link must not have replaced */
          if (found < 0 || ui->arg[0].val == ui->arg[1].val) ok = 0;
          else if (rw_push(&rw, &nrw, &caprw, Q2_RW_CHAIN, ui->pc, nweb, found) < 0) goto done;
        } else if (ui->rop == ROP_object_fill && u->slot == 0 && sums[cc0].lit == 1 && ui->narg >= 4 &&
                   (int)ui->arg[3].val == sums[cc0].ti && ui->own == sums[cc0].own && (int)ui->arg[2].val == sums[cc0].nfields) {
          /* the literal's fill: each field's register takes its value from the window. A value of the web itself would be the
             object escaping into itself. */
          int wk;
          for (wk = 0; wk < ui->win_n; wk++)
            if (ui->win_val[wk] < (Q2ValueId)nv && uf_find(uf, (int)ui->win_val[wk]) == root) ok = 0;
          if (ok && rw_push(&rw, &nrw, &caprw, Q2_RW_FILL, ui->pc, nweb, 0) < 0) goto done;
        } else if (ui->rop == ROP_put_field && ui->narg >= 4 && ui->argval[0] == (Q2ValueId)x && ui->arg[1].kind == 'a' &&
                   (ui->argval[3] >= (Q2ValueId)nv || uf_find(uf, (int)ui->argval[3]) != root)) {
          /* a store to one of the fields the constructor made: the field's register takes the value. The value must not be an
             object of the web (that would be the object escaping into itself). */
          int found = -1, sa;
          const CtorSum *sm = &sums[cc0];
          for (sa = 0; sa < sm->nfields; sa++)
            if (sm->atom[sa] == (int)ui->arg[1].val) found = sa;
          if (found < 0) ok = 0;
          else if (rw_push(&rw, &nrw, &caprw, Q2_RW_PUT, ui->pc, nweb, found) < 0) goto done;
        } else {
          ok = 0;
        }
        if (!ok && dbg) {
          char nm[64];
          e_rop_name(ui->rop, nm, sizeof(nm));
          fprintf(stderr, "virt:   use of value %d (reg %d) by %s at pc %d own %d slot %d\n", x, fn->values[x].reg, nm, (int)ui->pc, (int)ui->own, u->slot);
        }
      }
    }
    if (dbg) fprintf(stderr, "virt: web at pc %d: uses ok=%d\n", (int)ci->pc, ok);
    /* A safepoint while a member is live is allowed: the member's register is a
       live TAG value, so `e_emit_presync` writes it into the frame before the
       safepoint and the collector scans the frame over the generator's full
       register count (the unit publishes that count, and the engine sizes and
       scans the frame for it). The register would otherwise hold the only
       reference to the object the member was read from, and a collection between
       the construct and the last read would recycle it -- which is exactly the
       case the sync and the wider scan exist for.
       Not allowed in a copied callee: its registers live in the caller's frame
       at a different base (`iv->rbase`), and the caller's pre-safepoint sync
       walks the caller's own map, so it would not publish them. */
    for (j = 0; ok && j < nmem; j++) {
      int r = fn->values[memlist[j]].reg;
      if (r < 0 || r >= fn->nregs) continue;
      for (i = 0; ok && i < fn->ninsns; i++) {
        const uint64_t *lo = q2_live_out(fn, i);
        const Q2Insn *si = &fn->insns[i];
        if (!((lo[r >> 6] >> (r & 63)) & 1) || si->inlg || si->rop == ROP_return || si->rop == ROP_return_undefined)
          continue;
        if (si->rop == ROP_construct && candof[si->def[0]] >= 0 && !isreal[candof[si->def[0]]]) continue;
        /* An op whose roles the IR does not know reloads every register it may rewrite from the frame, and the frame holds no
           object for a member: the register would come back without the object. */
        {
          int k;
          for (k = 0; ok && k < si->nredef; k++)
            if (si->redef_reg[k] == r) {
              if (dbg) { char nm5[48]; e_rop_name(si->rop, nm5, sizeof(nm5)); fprintf(stderr, "virt: web at pc %d: reg %d is rewritten by %s at pc %d own %d\n", (int)ci->pc, r, nm5, (int)si->pc, (int)si->own); }
              ok = 0;
            }
        }
        if (!ok) break;
        if (is_safepoint(fn, &facts, si, 1)) {
          if (dbg) {
            char nm[64];
            e_rop_name(si->rop, nm, sizeof(nm));
            fprintf(stderr, "virt: web at pc %d: ok: safepoint %s at pc %d own %d with reg %d live (synced)\n", (int)ci->pc, nm, (int)si->pc, (int)si->own, r);
          }
        }
      }
    }
    /* the objects of the web share its argument registers: at a construct no other object of the
       web may still be needed */
    for (j = 0; ok && j < 2 * nc2; j++) {
      /* a literal's fields are written at its template (undefined) and at its fill: no other object may be needed at either */
      int at = cands[j >> 1];
      const Q2Insn *cj = &fn->insns[at];
      int defreg = fn->values[cj->def[0]].reg;
      int endi, q4;
      const uint64_t *lo;
      uint8_t over[512];
      if (j & 1) {
        if (sums[cc0].lit != 1) continue;
        for (q4 = at + 1; q4 < fn->ninsns; q4++)
          if (fn->insns[q4].rop == ROP_object_fill && fn->insns[q4].nuse >= 1 && fn->insns[q4].use[0] == cj->def[0]) break;
        if (q4 >= fn->ninsns) {
          ok = 0;
          break;
        }
        at = q4;
      }
      endi = at;
      memset(over, 0, sizeof(over));
      if (cj->own && (sums[cc0].lit != 1 || (j & 1))) {
        /* In a copied callee the registers the call reads stay live to the end of the copy (an exit
           inside it leaves for the call), so the object is judged where the copy ends; nothing after
           the construct in the copy may then leave. */
        int q3;
        for (q3 = at + 1; q3 < fn->ninsns && fn->insns[q3].own == cj->own; q3++) {
          const Q2Insn *ti = &fn->insns[q3];
          /* (a never-run instruction resumes the callee there, with the object made from its fields) */
          if (ti->rop != ROP_move && ti->rop != ROP_move_s && ti->rop != ROP_load_undefined && ti->rop != ROP_branch &&
              !(sums[cc0].lit && ti->cold)) {
            if (dbg) {
              char nm3[48];
              e_rop_name(ti->rop, nm3, sizeof(nm3));
              fprintf(stderr, "virt: web at pc %d: the copy leaves after the construct at pc %d (%s at pc %d)\n", (int)ci->pc, (int)cj->pc, nm3, (int)ti->pc);
            }
            ok = 0;
          }
          for (m = 0; m < ti->ndef; m++) {
            int dr = fn->values[ti->def[m]].reg;
            if (dr >= 0 && dr < 512) over[dr] = 1;
          }
          endi = q3;
        }
      }
      lo = q2_live_out(fn, endi);
      for (m = 0; ok && m < nmem; m++) {
        int r = fn->values[memlist[m]].reg;
        if (memlist[m] == (int)cj->def[0] || r < 0 || r >= fn->nregs || r == defreg) continue;
        if (r < 512 && over[r]) continue;
        if ((lo[r >> 6] >> (r & 63)) & 1) {
          if (dbg) fprintf(stderr, "virt: web at pc %d: another object (value %d reg %d, defreg %d) is live after the construct at pc %d (end insn pc %d)\n", (int)ci->pc, memlist[m], r, defreg, (int)cj->pc, (int)fn->insns[endi].pc);
          ok = 0;
        }
      }
    }
    if (ok) {
      int regs = 0, w;
      for (w = 0; w < nweb; w++) regs += webs[w].nfields + 1;
      if (nweb >= 8 || regs + sums[cc0].nfields + 1 > 48) ok = 0;
    }
    if (!ok) {
      nrw = first_rw;
      for (m = 0; m < nv; m++)
        if (candof[m] >= 0 && uf_find(uf, m) == root && !isreal[candof[m]]) {
          isreal[candof[m]] = 1;
          changed = 1;
        }
      continue;
    }
    {
      Q2VWeb *q = realloc(webs, sizeof(*q) * (size_t)(nweb + 1));
      const CtorSum *sm = &sums[cc0];
      if (q == NULL) goto done;
      webs = q;
      memset(&webs[nweb], 0, sizeof(webs[nweb]));
      webs[nweb].ctor = cgs[cc0];
      webs[nweb].nargs = sm->nparams;
      for (j = 0; j < sm->nfields; j++) {
        webs[nweb].atom[j] = sm->atom[j];
        webs[nweb].aoff[j] = sm->aoff[j];
        webs[nweb].argidx[j] = sm->argidx[j];
        webs[nweb].site[j] = sm->site[j];
        webs[nweb].fkind[j] = sm->fkind[j];
        webs[nweb].crop[j] = sm->crop[j];
        webs[nweb].con[j] = sm->con[j];
        webs[nweb].goff[j] = sm->goff[j];
      }
      webs[nweb].nfields = sm->nfields;
      webs[nweb].lit = sm->lit;
      webs[nweb].ti = sm->ti;
      webs[nweb].own = sm->own;
      for (j = 0; j < nc2; j++)
        if (rw_push(&rw, &nrw, &caprw, sm->lit == 2 ? Q2_RW_ALIT : sm->lit ? Q2_RW_LIT : Q2_RW_CONSTRUCT, fn->insns[cands[j]].pc, nweb, 0) < 0) goto done;
      nweb++;
    }
  }
  if (!changed) break;
  }
  *webs_out = webs;
  *nwebs_out = nweb;
  *rw_out = rw;
  *nrw_out = nrw;
  ret = nweb;
  webs = NULL;
  rw = NULL;
done:
  free(webs);
  free(rw);
  if (uses != NULL)
    for (i = 0; i < nv; i++) free(uses[i]);
  free(uses);
  free(nuses);
  free(capuses);
  free(uf);
  free(candof);
  free(memlist);
  free(claimed_root);
  free(sums);
  free(cgs);
  free(isreal);
  e_facts_virtual_planning = 0;
  e_facts_free(&facts);
  return ret;
}
