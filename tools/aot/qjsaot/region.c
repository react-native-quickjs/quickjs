#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/mman.h>

#include "emit.h"
#include "analysis.h"
#include "fast.h"
#include "ir.h"
#include "quickjs-aot-gen.h"
#include "quickjs-regvm.h"
#include "quickjs.h"
#include "select.h"

/* ---- the region compiler, R3 (AOT-REDESIGN.md sections 1, 5, 8; reviewer MSG 73) ---------------------
   A REGION is a root function and everything it inlines: every call in it that the bundle analysis resolves is expanded in place from the callee's own IR, so
   nothing depends on a callee's cache cells. The region body replaces the root's speculative body (`aot_f_HEX`); the generic body is the exit target.

   What it proves and how it is checked at run time:
   - A call `r.m(...)` is a dispatch on the receiver's shape. The first time a shape is seen the learner looks the method up (qjs_aot_shape_method), maps the
     function it finds to one of the targets the bundle resolved (by its bound entry), and verifies, in the shape, the property position of every field the target (and
     everything inlined into it) reads or writes through the receiver. The shape is held (a counted reference) and remembered; later calls with that shape are a pointer
     compare and a jump. The tables are valid for one prototype epoch (aot_pic_epoch), checked at entry and after a poll that ran a handler.
   - A loaded object that is used as a receiver of fields is guarded the same way (its own learned shapes).
   - Globals of the form `G.F` are read once at entry.
   Exits (AOT-REDESIGN.md section 5): any test that can fail leaves the region with the frame state of its pc. The root's registers are written to the real frame; for
   an exit inside inlined code every inlined frame on the path is materialised as well (rg_xit builds the table, rg_chain_HEX runs it): outermost first, each with its
   function object, receiver, arguments and registers, linked through the frames' caller field and published through regvm_cur. The innermost callee continues in its
   generic body (it has an entry at every pc) at the exit pc; when it returns its value goes into the destination register of the call in the frame below and that
   frame's generic body goes on after the call, out to the root, whose generic body continues after the call (E_RET_G). Nothing is undone and nothing is replayed, so
   the fast path keeps no bookkeeping, and stores, pushes, pops and constructs may come before an exit. */

#define RG_MAXG 1024
#define RG_MAXQ 32
#define RG_MAXT 8
#define RG_MAXK 8
#define RG_MAXX 8192
#define RG_MAXD 16   /* the deepest inlining (14, rg_call) plus room: the frames an exit chain or a call's records name */

typedef struct RReq { char name[40]; int slot; int write; } RReq;

typedef struct RGuard {
  int inst, val, pc;
  int dispatch;
  int thru;               /* `X.call(thisArg, ...)`: the dispatch is on the function value X itself (a held pointer per target), the callee's receiver is the first window register */
  int fwd;                /* the call is a wrapper's `this.m.apply(this, arguments)`: the dispatch is on the class of `this`, the arguments are the wrapper's own, `apply` is the builtin (a fact per arm) */
  int intr;               /* an intrinsic call site (Array.prototype.push on a proven array): no targets, a method fact instead */
  char method[40];
  int ntg;
  const JSAotGenFunc *tg[RG_MAXT];
  int cls_mode, cls_site[RG_MAXT];   /* the dispatch is by receiver CLASS (allocation site, found by its constructor's prototype) */
  char cls_ctor[RG_MAXT][48];
  RReq common[RG_MAXQ];
  int ncommon;
  RReq req[RG_MAXT][RG_MAXQ];
  int nreq[RG_MAXT];
  int kcls[RG_MAXT];      /* TRUST: the class (index in the region's class table) of each arm */
  int known;              /* TRUST: the receiver is `this` of an arm whose class is known: one arm, no compare */
  int tcp;                /* TRUST, thru: the constant path (G.f...) whose value X is; crecv: the receiver's */
  int sup;                /* 1 + the super link (RCtx.sup) the target is: the dispatch is on the function the init found through the home object */
  int crecv;              /* TRUST: the receiver is a constant path (a static method `G.m()`): one arm, the method bound at init */
  int getter;             /* the arms are the getters of an accessor read (`o.x`), found as accessor properties */
  int cid;                /* TRUST: the dispatch is on the callee value (the method the receiver's read produced) against the function each arm's global holds (cidq: its constant path) */
  int cidq[RG_MAXT];
  int pmeth;              /* TRUST: the arms are the compiled callees the profile saw (no bundle target): a receiver shape is bound to an arm on first sight (rk_pmb_), from the
                             dispatch shapes the profile names for the method read (npq, pq: hashed by construction), with the method chain held by facts of the word */
  int npq, pq[4];
} RGuard;
static int g_rg_getter;   /* rg_call is expanding an accessor read */
static int g_rg_qpc;      /* the key of the bundle's records for the next rg_call, when it is not the instruction's pc (a read of a chain) */

unsigned long long qjs_aot_prof_site_calls(const uint8_t dg[16], int next_pc);
unsigned long long qjs_aot_prof_entries(const uint8_t dg[16]);
int qjs_aot_regs_of_gen(const JSAotGenFunc *g);
int qjs_aot_rat_mode(void);
void qjs_aot_rat_region_line(FILE *f, const char *rhex, int n, const JSAotGenFunc *const *gs, const int *pcs, int rootpc);
/* The control stack of a function with try/finally at one point: the entries the interpreter's `catch_enter` / `finally_enter` push (kind, exception register or 0, pc), outermost first. */
typedef struct RCtlSt { int n; uint32_t e[4][3]; } RCtlSt;
int qjs_aot_prof_unexecuted(const uint8_t dg[16], int pc);
typedef struct RInst {
  Q2Func q;
  const JSAotGenFunc *g;
  char pfx[8];
  int id, depth;
  char self[40];
  char arg[8][40];
  int nargs;
  int par_dv;             /* the value of the parent's call (or construct) result that this instance's result becomes */
  int cls1;               /* 1 + the allocation site of the receiver class this instance was made for, 0 when the instance serves several classes */
  int owner_g, owner_t;   /* the guard whose receiver is this instance's `this`, and the target it dispatched to */
  int bsnap[128], bpe[128];   /* per block: the stretch's stub and whether its last op ended it, when the block was left */
  int snap, prev_eff;     /* the exit stub of the current stretch (the state at its start), and whether the previous op ended it */
  int eff, ieff;          /* census: the current effect point of this instance, and whether an effect op has run in it since its start */
  int par;                /* the instance whose call (or construct) expanded this one, -1 for the root */
  int par_call_pc, par_pc_after, par_read_pc, par_dst, par_kind, par_cons;  /* in the parent: the pc of the call, the pc after it, the register that receives its result, 1 for a construct (of region object rn_<par_cons>) */
  char co[112];           /* the C expression of this instance's function object (an exit builds its frame from it) */
  char (*cur)[40];        /* the current value (as C text) of each register of this function, the frame state an exit writes; NULL in the first walk */
  int fresh;              /* `this` is an object made by a construct of this region that nothing else can see yet: stores to it are not effects */
  int cons;               /* 1 + the construct (RCons) whose object is this instance's `this` (fresh instances), 0 otherwise */
  int hver;               /* the receiver's shape was checked at the region's entry (a hoisted check): reads of its fixed slots may be hoisted too */
  struct { int on, hdr, end, p, nk, k[8]; char n[48]; } fit;   /* a counted loop being emitted: its header and last block, the counter, its bound, and the counts the counter was tested against */
  int ploop, curloop;     /* the instance was expanded in a loop of its parent; the block being walked is in a loop of this function */
  int pend_end, pend_pc;  /* a method read whose call is the instruction pend_end-1: what is evaluated in between (the arguments) resumes at the read (pend_pc) */
  /* the method-read pairs whose call is still ahead (nested: `a.f(b.g(x))` has two): an exit inside the arguments writes the callee (and the receiver register, when the read
     left it out) of every one it does not resume at the read of */
  struct RPend { int end, ridx, pc, creg, treg; char name[40], recv[40], this_t[40]; } pend[6];
  int npend, curidx, lastcall, nextcall;
  char (*mname)[40];      /* per value: the method name when the value is a method read that a call uses (the dispatch is made at the call) */
  int *mpc;               /* ... and the pc of that read */
  int kcls;               /* TRUST: 1 + the class (region class table) of `this`, known from the arm that expanded this instance */
  int ctp;                /* TRUST: 1 + the constant path that `this` is (an arm of a static method `G.m()`) */
  uint64_t key;           /* identifies the instance across the walks of one region (its parent's key, the call pc, the arm): the line cap names the instances it cuts by it */
  int ool;                /* TRUST: the arm is called out of line (a callee with a loop of its own runs its own compiled body), not expanded */
  int wrap;               /* a forwarding constructor `function () { this.m.apply(this, arguments); }`: its variable area is the two slots the pattern uses (see rg_wrapper) */
  int wr_uninit_pc, wr_put_pc, wr_read_pc;
  int dctor;              /* a derived constructor (see rg_vslot_prep): its `super(...)` builds the object being constructed, its `this` is that object from the construct on */
  int vr;                 /* the instance is a function with try/catch seen through registers for its variable slots (q2_build_vr): register vbase+k is slot k, abase+k argument k */
  int nvar_;              /* the instance's frame has a variable area (a wrapper's two slots, a method's copy of `this`, a derived constructor's `this`): an exit builds it */
  int vt_slot_, vu_slot_; /* 1 + the slot that holds `this` once the put at wr_put_pc has run, and the slot that holds the uninitialised marker once the local_uninit at wr_uninit_pc has (0: none) */
  char wr_method[40];
  char wr_g[40];        /* a wrapper of the second form (wrap 2, `return G.apply(this, arguments)`): the global G */   /* the pcs of its local_uninit, put_local_s0 and the read of `this.m` */
  uint8_t rty;            /* F64: the type of this instance's result (RT_*; RT_ANY or 0 when it is a JSValue `res`) */
  int *idom, curb;        /* F21: the immediate dominators of the blocks (computed on first use), and the block being walked */
  struct RCtlSt *ctlb;    /* a function with try/finally: the control stack (catch and gosub records) before each instruction, from rg_ctl_build; NULL for a function without control records */
  int gsel;               /* the finally_enter whose return point the next finally_leave takes (an index among the function's finally_enter instructions) */
  /* the bound functions this instance's `f.bind(this, a...)` calls make that are only ever called: no object is made, the call expands the target with the bound arguments first. The
     value holds JS_UNINITIALIZED until something needs the object (an exit's frame, a call that is not expanded), which makes it then (rg_vb_mat). reg: the register of the value, bidx / last: the
     instruction indices of the bind and of its last call, tv / av: the values of the bound `this` and arguments, bnd: the index in RCtx.bnd of the function bound */
  struct RVB { int dv, reg, bidx, last, nb, bnd, cp, tv, av[8]; } vb[4];
  int nvb;
  int cbk;                /* 1 + the array-builtin site (RCtx.cb) whose callback this instance is: the builtin's loop calls it, no function object exists, its captured variables are the root's variable slots */
  int cbeff;              /* a callback instance that has stored to a variable slot: an exit after that point would run the iteration twice */
  uint8_t *ty, *rw;       /* F64 (region_fn_var.inc): the type of each value (RT_*), and whether a double was made by + - * neg inc dec (stored as the engine stores it, not normalised) */
} RInst;

typedef struct RGlob { char g[40], f[40]; int obj; } RGlob;   /* obj: the value is a function (a thru-call's X), held by the unit; else an int */

/* A construct (`new F(args)` of a global F) in the region: the object is owned by the region (`rn_K`) until it returns or leaves. */
#define RG_MAXC 256
typedef struct RCons { int inst, pc, kind; char gname[48]; char path[4][40]; int npath; const JSAotGenFunc *tg; int nn; char names[32][40]; int site, direct, fwd; unsigned seen; int esc; int stack, sk_pair, knock, ss, late, nmat, mat[4][5]; unsigned pre; int nrbs; char rbs[8][40]; int chi, par, nkvis, kvis[48][2]; char cfield[40]; int nst, stover; short st[64][4]; unsigned fref; int vok, vstore, nvthis, virt; unsigned vcov; short vthis[32][2]; unsigned char vcls[32], vty[32]; int nls, ls[4][4]; int accum, acn, acv[16], accroom, matacc[4], rslot, varcell, somepath; unsigned fiset, fibad, fidbl, firef; int alen, lone, lead, nolead, nlead; } RCons;   /* lead: the leading fields stored on every path (nolead: the fields initializer defines some); nlead: how many of them an object that is not direct is made with */    /* alen: the constant length of a `new Array(n)`, 0 when it is not one; lone: a stack array of its own, not in the field of a stack object */   /* fiset: the fields the fields initializer defines; fibad: those it sets to a value that is not a number; fidbl: to a double; firef: to a counted value */   /* stack: lives in the region's C frame (kind 0 object, kind 1 array); sk_pair: the cons index of its array / its object, else -1; chi: the cons index + 1 of the stack object its field `cfield` holds (a container), par: the cons index + 1 of the container (a child);
   kvis: the container's aliases (instance, value) the analysis followed, for the reads of `cfield` that would hand out the child */

/* TRUST: a class of the region (AOT-REDESIGN.md, the class table): the allocation site, its constructor's global, and its fields in add order. At the region's first
   entry the init binds it once: the constructor (a fact on the global binding), its prototype (a fact on F.prototype), the class shape built from the prototype and
   the field list (qjs_aot_class_shape, held), and the shape's layout (a dependency of the word: an instance leaving the shape breaks it). Dispatch is a compare of
   the receiver's shape with these, field reads and writes are at the slots of the list; nothing is learned at run time. */
#define RG_MAXCL 24
#define RG_MAXSTK 40
#define RG_LONE_MAX 16   /* the longest `new Array(n)` made in the frame */
static const Q2Func *g_matdef_fn[16];   /* the results of the moves that make a heap object of a stack object (an origin the region made, for the owned list's compaction) */
static int g_matdef_v[16], g_nmatdef;
/* nsh > 1: a class whose instances gain fields late (QJS_AOT_REGION_MSHAPE=1, opt-in): `ms` is its table of up to QJS_AOT_MAXSHAPES profile-observed shapes (fast.h QjsAotClassShapes); shape 0
   is the construction walk's final shape (`nn`/`names` above, rk_s_), the others extend it. nsh is 0 for every other class, whose emission is unchanged. */
int region_class_ambiguous(char (*names)[40], int nn);
int region_layout_for(char (*names)[40], int nn);
typedef struct RCls { int site; char ctor[48]; int nn; char names[32][40]; int need_layout, nolay; int nsh; QjsAotClassShapes ms; } RCls;
/* The inline slots a constructed object is given: its construction-walk fields and the fields its class gains after (the profile's late adds), 0 when there are none. A size hint for the allocation. */
static unsigned rg_cons_cap(const RCons *K) {
  extern int qjs_aot_prof_ctor_max_props(const uint8_t dg[16]);
  char late[24][40];
  int nl, pm;
  if (getenv("QJS_AOT_REGION_NOCAP") != NULL) return 0;
  pm = (K->tg != NULL && getenv("QJS_AOT_NOSLACK") == NULL) ? qjs_aot_prof_ctor_max_props(K->tg->digest) : 0;
  if (pm > K->nn) {
    int cap_lim = getenv("QJS_AOT_SLACKMAX") ? atoi(getenv("QJS_AOT_SLACKMAX")) : 31;
    if (pm > cap_lim) pm = cap_lim;
    if (pm > K->nn) return (unsigned)pm;
  }
  nl = K->site > 0 ? qjs_aot_bundle_class_late_names(K->site, late, 24) : qjs_aot_bundle_late_count_by_fields((char (*)[40])K->names, K->nn);
  return nl > 0 ? (unsigned)(K->nn + nl) : 0u;
}
#define RG_MAXGV 32
#define RG_MAXCP 64
/* The inline slots a stack object's block is given: the property-array size the engine's shape reaches for the construction walk's fields and for the fields the class gains later (it doubles from 2, so the room is
   the power of two that holds them; 0 when the engine's inline capacity cannot name it). */
static unsigned rg_stack_room(const RCons *K) {
  unsigned cap = K->late ? rg_cons_cap(K) : 0u, room = 2;
  while (room < (unsigned)K->nn) room *= 2;
  while (room < cap) room *= 2;
  if (K->accroom > (int)room) room = (unsigned)K->accroom;   /* the accumulator holds any of the objects that are assigned into it */
  return room <= 16 ? room : 0;
}

/* Whether the stack object of construct K is made by copying an image of the block (an object of one class shape with a known room) rather than by the engine's init call. */
static int rg_img_ok(const RCons *K) {
  static int v = -1;
  if (v < 0) v = getenv("QJS_AOT_REGION_NOIMG") == NULL;
  return v && K->stack && K->kind == 0 && K->direct && !K->rslot && rg_stack_room(K) > 0;
}

/* An exit stub: the root's frame state (`root`, AOT_SET_B lines), and for an exit inside inlined code the chain of inlined frames to materialise (`rest`). */
typedef struct RXit { int pc, d, rpc, cep, cii; unsigned long long h; char *root, *rest; char *t3, *t3pre; int nofpc; char *raw; int poison; } RXit;   /* raw: a stub that is its own code (an array builtin's loop continues in the engine); poison: an exit no code may take; t3: the stub's frame-state code as one call to the region's shared builder with a per-site descriptor (tier 3) */
typedef struct RStr { char *p; size_t n, cap; } RStr;

typedef struct RCtx {
  FILE *o;
  const char *hex;
  int fi;
  RInst **in;             /* the instances, allocated one by one (the table grows) */
  int nin, nincap, nin_total;
  RGuard gd[RG_MAXG];
  int ngd;
  int nnative;   /* out-of-line native calls in the region (pass 1) */
  RGlob gl[RG_MAXK];
  int ngl;
  RXit *xit;
  struct { int xi, ep, d, outerok; } *cen; int ncen, cencap, effn; int *effcnt, effcap;   /* census of exits against effect points */
  int nxit, xitcap, bad;
  int xelig;              /* the walk is at an op whose guards may resume at the stretch start instead of the op */
  char pmn[64][40]; int npmn;   /* the method names the exit stubs re-read (RG_PM): a table, so the text in a cur[] slot is short whatever the name */
  char bna[64][40]; int nbna;   /* property names checked directly in an object's shape by slot-by-name reads */
  int emit;
  int nsite;
  struct { int xi; char what[64]; } site[4096];
  int gseq;               /* the guard being used in this walk (the same order in both passes) */
  RCons cons[RG_MAXC];
  int ncons;
  int npop;               /* pops met in this walk */
  int ncmk;               /* loops whose back edge frees the values parked in the loop and not carried (the owned-list mark each keeps in rgmk_[]) */
  int cmk_ii[48], cmk_t[48];
  uint8_t park[256];       /* the instance (or one below it) has a site that parks a value in the owned list: only then does a back edge need to compact */
  char why[200];
  char ownres[256][24];   /* TRUST: the names of call results every path of whose call put in the owned list (held to the region's end) */
  int nownres;
  int t3used, t3maxv, t3maxc, max_ifr;   /* some stub calls the tier-3 builder: emit it and shared exit arrays */
  struct { int inst, insn; char nm[24]; } *hseen; int nhseen, hseencap;   /* the values an out-of-line call that always runs has put in the owned list, with the call (rg_hold_stands) */
  RStr ools;              /* TRUST: the frame states the out-of-line calls hold (their values must be set where their instances begin) */
  int nsc; int sc_site[96]; char sc_text[96][48]; char sc_dg[96][33];   /* TRUST: the constructor path (`NS.P`) of an allocation site whose constructor is not a global, from the construct that makes it */
  RCls cls[RG_MAXCL];     /* TRUST: the class table */
  int ncls;
  char gv[RG_MAXGV][40];  /* TRUST: globals read as values (their atoms are bound at init) */
  int ngv;
  char cp[RG_MAXCP][6][40];  /* TRUST: constant paths G.f1.f2.f3 (a global and own data properties), bound at init with a fact on every link */
  int cpn[RG_MAXCP], ncp;
  int cpk[RG_MAXCP]; int32_t cpv[RG_MAXCP];
  int cpa[RG_MAXCP];   /* a path whose function's `apply` must be the builtin (a forwarder `G.apply(this, arguments)` is expanded as a call of G): facts on the function, its prototype and Function.prototype.apply */
  uint8_t cpdg[RG_MAXCP][16]; int cphd[RG_MAXCP];   /* a path whose function the region expands at a plain call: the init checks the function it finds is that one, by digest */
  int cpi[RG_MAXCP], cpm[RG_MAXCP];   /* a path that must be the engine's intrinsic (id + 1, magic): Math.sqrt and the like (inlined) */
  /* TRUST, loop-invariant reads: the field names some store of the region writes, whether it changes an array's elements or length, whether it runs
     code out of line (any of which ends invariance); the values found invariant (C names) and the memo slots of the second pass */
  char mutn[96][40]; int nmut, arr_mut, arr_grow, opaque, ool, mut_over;
  int amq[16], namq, amunk;   /* F64: the constant paths whose arrays the region changes (push, pop, element store), and whether some change is of an array that is not one */
  /* TRUST, hoisted memos: an invariant value whose origin is the root's `this` or a hoisted memo (name -> "f_this" / "rgm_K") is read once at the region's entry (a
     failing check there leaves for the generic body before anything ran), so the loop body has no flag test; one memo per (origin, kind, slot) */
  struct { char nm[24]; char ex[24]; } *orig; int norig, origcap;
  RStr hoist;
  struct { int inst, v, cls, store, k; } tab[32]; int ntab;   /* typed arrays set once in an instance and used in a loop of it: their storage and count are read where the value is set, into memo k */
  struct { int inst, v; } skal[64]; int nskal;   /* the values that are a stack array (instance, value id) */
  int nstack;                                   /* stack objects (pairs) in this region */
  int nss, skstride;                            /* the stack slots (objects and their Arrays), and the bytes of one slot's block */
  int loopinl;            /* TRUST: a callee with a loop of its own is expanded in place when it is small and the call has one target (else it is called out of line); the retry without it is region_emit's */
  char hk[256][120]; int hkm[256], nhk;
  char (*invn)[24]; int ninv, invcap; int nmemo;   /* TRUST: a path whose value the bundle shows is one int constant (the code uses it, the init checks it) */
  /* T13, the per-site profile-set dispatch: the shapes (class table index, ordered field list) the dispatches test against, built at init (rk_dx_); the shape-test CSE: the variable (rgd_N) that
     holds the matched shape of a value, valid while dsx_ep is the epoch it was made in (an op that may add or delete a field, and every block start, moves the epoch on) */
  struct RDsh { int k, nn; char names[QJS_AOT_SITE_MAXF][40]; char dg[33]; uint8_t acc[QJS_AOT_SITE_MAXF]; /* the fields some access reads or writes by name */ } dsh[48]; int ndsh;
  unsigned dsx_ep; struct { int inst, base; unsigned ep; int var, blk; } dsx[96]; int ndsx; int ndx; int npbl;
  unsigned strintr;   /* the string builtins read in place (a bit for each of rg_str_intrs): bound at init */
  /* the run-time memo of region-stable receivers: rggen_ moves at every op that may change a shape or run code the region cannot see; a receiver's matched
     dispatch shape (rgdt_, by class), a field of the root's `this` the region never stores (rgmf_) and a method arm (rgpg_) are reused while it has not moved
     and the object is the one they were made for */
  struct { char nm[40]; int cls; } ral[256]; int nral; int nrcls;
  struct { char name[40]; } rfm[64]; int nrfm;
  struct { int inst, pc; } nef[256]; int nnef;
  int npmm;
  unsigned lent;   /* the parameters of the root that it only reads, so a caller may lend its stack objects to them (rg_lent_mask) */
  /* F21: the root arguments whose value a trusted fixed-slot access depends on, tested once at the entry (an object of one of the classes the accesses assume), and the accesses
     refused trust because their receiver is neither made by the region nor tied to such an argument (the dominance check, QJS_AOT_REGION_DOMCHECK) */
  unsigned ra_mask, ra_cls[9]; int ra_any[9]; int ra_flag, ra_site;
  struct { int inst, blk, epoch; unsigned km; char val[40]; } ck2[64]; int nck2, ck_epoch, ck_pend, ck_conf;
  struct { int inst, blk; char val[40]; } ck[96]; int nck;   /* receivers already tested, and the block of the test: an access dominated by it tests nothing */
  /* the closure cells of the region's fixed callee function objects (an inlined method or constructor held in `rg_fv_`) that the body reads or TDZ-checks: once a cell is
     initialised it stays so, and a const one (a class's own name) holds its value for good, so the init checks each one where it holds the function object (initialised,
     and the constant path's value for a class-name read) and the body reads nothing (q: the constant path index, -1 for a TDZ check only) */
  struct { char co[96]; int slot, q, ok; } fc[256]; int nfc;
  /* the functions the region binds without making the bound function (`f.bind(...)` of a constant path f, only called): the path, and the target's digest the expanded calls assume */
  struct { int cp, hasdg; uint8_t dg[16]; } bnd[8]; int nbnd;
  /* the targets of `super.m(...)` and `super(...)`: the function the instance runs in (a held method or constructor), the key, the digest of what it finds -- bound at init from the function's home object
     (a method: the home's prototype chain) or its prototype (a constructor), behind facts */
  struct { char fn[96], key[40]; int ctor; uint8_t dg[16]; } sup[8]; int nsup;
  /* classes whose instances a read finds nothing on: no object of the class's prototype chain has the name (a fact per object, checked at init) */
  struct { int k; char name[40]; } ab[8]; int nab;
  /* the array builtins (every/some/forEach/reduce) whose loop the region runs with the callback expanded in it: the instance of the callback, the call, the builtin's magic, the callback's pool index, the receiver and
     result values, and the stub that continues the builtin in the engine from the element being run (the loop's state is in function-scope locals, cbk_/cbl_/cbr_) */
  int cbany; struct RCb { int inst, ci, pc, special, reduce, cpool, recv, dst, stub, poison, hasinit; int meth; uint64_t hoist, hput; } cb[8]; int ncb;
  uint32_t cbmeth;   /* the builtin methods the init must find as the engine's (bit per RCbMeth) */
  int swpi, swpa;   /* the instance and the instruction (index + 1) of the second store of the exchange being emitted */
  int cellm[8][3], ncellm;   /* instance, slot, value: rg_cellm_find */
} RCtx;
static void rg_vb_mat(RStr *out, const RInst *I, const struct RVB *vb, const char *hex);
int qjs_aot_bundle_global_func(const char *name, char hex[33]);
int qjs_aot_bundle_func_global(const JSAotGenFunc *g, char *name, size_t cap);
const JSAotGenFunc *qjs_aot_unit_func(const char hex[33]);

static RCtx *g_rgc;       /* the region being compiled (the field-position query registers the classes it relies on) */
static int rg_trust_on(void);

static int rg_cls_find(RCtx *c, const char *ctor) {
  int k;
  for (k = 0; k < c->ncls; k++) if (strcmp(c->cls[k].ctor, ctor) == 0) return k;
  return -1;
}
/* The class of allocation site `site` (constructor global `ctor`), added in the first walk; -1 when it cannot be bound once (no global constructor, a field
   list the analysis does not give in full, or a second walk that meets a class the first did not). */
/* Every class the region compiler has put in a class table, with its ordered fields: the driver names a layout row after the class (its constant path) so the unit builds the row against that class's closure. */
static struct { char ctor[48]; char names[32][40]; int nn; } g_rg_clreg[256];
static int g_rg_nclreg;
static void rg_clreg_add(const char *ctor, char (*names)[40], int nn) {
  int i, k;
  for (i = 0; i < g_rg_nclreg; i++) {
    if (g_rg_clreg[i].nn != nn || strcmp(g_rg_clreg[i].ctor, ctor) != 0) continue;
    for (k = 0; k < nn && strcmp(g_rg_clreg[i].names[k], names[k]) == 0; k++) {}
    if (k == nn) return;
  }
  if (g_rg_nclreg >= 256) return;
  snprintf(g_rg_clreg[g_rg_nclreg].ctor, 48, "%s", ctor);
  for (k = 0; k < nn; k++) snprintf(g_rg_clreg[g_rg_nclreg].names[k], 40, "%s", names[k]);
  g_rg_clreg[g_rg_nclreg].nn = nn;
  g_rg_nclreg++;
}
/* The constructor text of the one class registered with exactly these ordered fields; 0 when there is none or the list belongs to several. */
int region_class_path(char (*names)[40], int nn, char *out, size_t cap) {
  int i, k, found = -1;
  for (i = 0; i < g_rg_nclreg; i++) {
    if (g_rg_clreg[i].nn != nn) continue;
    for (k = 0; k < nn && strcmp(g_rg_clreg[i].names[k], names[k]) == 0; k++) {}
    if (k != nn) continue;
    if (found >= 0 && strcmp(g_rg_clreg[found].ctor, g_rg_clreg[i].ctor) != 0) return 0;
    found = i;
  }
  if (found < 0) return 0;
  snprintf(out, cap, "%s", g_rg_clreg[found].ctor);
  return 1;
}
static int rg_cls_multi(RCls *K) {
  /* a class that gains fields late: the profile's observed shapes (E1/E2); the base alone, or an ambiguous or over-full table, is not a multi-shape class */
  char hex[33], late[16][40];
  int nl, t;
  if (!qjs_aot_mshape_on() || !qjs_aot_bundle_site_ctor_digest(K->site, hex) || (nl = qjs_aot_bundle_class_late_names(K->site, late, 16)) <= 0) return -1;
  qjs_aot_prof_class_shapes(hex, K->names, K->nn, late, nl, &K->ms);
  if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: class %s: profile shapes %d status %d\n", K->ctor, K->ms.n, K->ms.status);
  if (K->ms.status != QJS_AOT_MS_OK || K->ms.n < 2) return -1;
  K->nsh = K->ms.n;
  for (t = 1; t < K->nsh; t++) rg_clreg_add(K->ctor, K->ms.names[t], K->ms.nn[t]);
  return 0;
}
static int rg_cls_add(RCtx *c, int site, const char *ctor, int nfields, int multi) {
  int k = rg_cls_find(c, ctor), j;
  RCls *K;
  if (k >= 0) {
    /* a class first bound for the per-site dispatch only (multi 2) that a later use needs the shape table of (multi 1) */
    if (multi == 1 && !c->emit && c->cls[k].nsh == 0 && c->cls[k].ms.n == 0 && c->cls[k].site > 0) { if (rg_cls_multi(&c->cls[k]) == 0) rg_clreg_add(c->cls[k].ctor, c->cls[k].names, c->cls[k].nn); }
    return k;
  }
  if (c->emit || ctor == NULL || !ctor[0] || strlen(ctor) >= sizeof(c->cls[0].ctor) || c->ncls >= RG_MAXCL || nfields < 0 || nfields > 32) return -1;
  K = &c->cls[c->ncls];
  memset(K, 0, sizeof(*K));
  K->site = site;
  snprintf(K->ctor, sizeof(K->ctor), "%s", ctor);
  for (j = 0; j < nfields; j++) if (!qjs_aot_bundle_site_field_name(site, j, K->names[j], sizeof(K->names[0]))) return -1;
  K->nn = nfields;
  if (multi == 1 && rg_cls_multi(K) < 0) return -1;
  if (multi != 2) rg_clreg_add(K->ctor, K->names, K->nn);   /* multi 2: a class bound for the per-site shape dispatch only; no layout row is asked for */
  return c->ncls++;
}
/* A receiver class qualifies for the table: one shape, a global constructor, all fields known. */
int qjs_aot_bundle_site_alloc(int site, const JSAotGenFunc **g, int *pc);
int qjs_aot_bundle_targets(const JSAotGenFunc *g, int pc, const JSAotGenFunc **out, int max);
static int rg_cpath(const Q2Func *fn, int v, char (*out)[40], int *n);
/* The C expression of the function object whose closure cells an instance reads: the root's is the one its frame names, an inlined callee's is the
   function object the instance was expanded for (bound when the region learns, or the class a construct allocates for). */
static void rg_cellfn(FILE *o, const RInst *I, int is_root) {
  if (is_root) fprintf(o, "*(JSObject **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_FUNC)");
  else fprintf(o, "(JSObject *)(%s)", I->co);
}
/* The fixed-function cells (RCtx.fc): whether I's function object is one the init holds for good (an `rg_fv_` method slot or an `rgc_f_` learned constructor), the
   entry for (co, slot, q) (added in the analysis pass only, so the init that the emit pass writes first checks every one the body relies on), and whether the init
   checked it. */
static int rg_fc_fixed(const RInst *I, int is_root) {
  return !is_root && getenv("QJS_AOT_REGION_NOFIXCELL") == NULL &&
         (strncmp(I->co, "rg_fv_", 6) == 0 || strncmp(I->co, "(JSObject *)JS_VALUE_GET_PTR(rgc_f_", 35) == 0 || strncmp(I->co, "rg_su_", 6) == 0);
}
static void rg_fc_add(RCtx *c, const RInst *I, int slot, int q) {
  int k;
  if (c->emit) return;
  for (k = 0; k < c->nfc; k++) if (c->fc[k].slot == slot && c->fc[k].q == q && strcmp(c->fc[k].co, I->co) == 0) return;
  if (c->nfc >= 256 || strlen(I->co) >= sizeof(c->fc[0].co)) return;
  snprintf(c->fc[c->nfc].co, sizeof(c->fc[0].co), "%s", I->co);
  c->fc[c->nfc].slot = slot; c->fc[c->nfc].q = q; c->fc[c->nfc].ok = 0;
  c->nfc++;
}
static int rg_fc_ok(const RCtx *c, const RInst *I, int slot, int q) {
  int k;
  for (k = 0; k < c->nfc; k++) if (c->fc[k].ok && c->fc[k].slot == slot && c->fc[k].q == q && strcmp(c->fc[k].co, I->co) == 0) return 1;
  return 0;
}
static int rg_base(const Q2Func *fn, Q2ValueId v);
static int rg_cold(const RInst *I, const Q2Insn *in);
/* Whether the cell `slot` read into value v of I is a const binding the profile only saw empty: v is called (a class constructor's field initialiser) and every such
   call is one the profile never executed. The init then checks the cell holds undefined (the profile's contract), and the body uses the constant. */
static int rg_fc_undef(const RInst *I, int slot, int v) {
  const JSAotGenFunc *g = I->g;
  int k, ncall = 0;
  if (g == NULL || slot < 0 || slot >= g->closure_count || g->closure_const == NULL || !g->closure_const[slot] || getenv("QJS_AOT_REGION_NOFCUNDEF") != NULL) return 0;
  for (k = 0; k < I->q.ninsns; k++) {
    const Q2Insn *in = &I->q.insns[k];
    if ((in->rop == ROP_call || in->rop == ROP_call_method) && in->nuse >= 1 && rg_base(&I->q, in->use[0]) == v) {
      if (!rg_cold(I, in)) return 0;
      ncall++;
    }
  }
  return ncall > 0;
}
/* The init's check of every fixed cell of function object `co` (its C text as the body names it), read from `fobj` (a JSObject * expression): the cell is initialised,
   and a class-name one holds the constant path's value. A failing check takes the init's failure path (`fail`, a statement). */
static void rg_fc_emit_checks(RCtx *c, FILE *o, const char *co, const char *fobj, const char *fail) {
  int k;
  for (k = 0; k < c->nfc; k++) {
    if (strcmp(c->fc[k].co, co) != 0) continue;
    fprintf(o, "    { JSValue t_ = q2_vref_get(%s, %d);   /* a fixed cell: checked here, never read by the body */\n", fobj, c->fc[k].slot);
    if (c->fc[k].q >= 0)
      fprintf(o, "      if (JS_VALUE_GET_TAG(t_) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(t_) != JS_VALUE_GET_PTR(rgp_%s[%d])) %s }\n", c->hex, c->fc[k].q, fail);
    else if (c->fc[k].q == -2)
      fprintf(o, "      if (JS_VALUE_GET_TAG(t_) != JS_TAG_UNDEFINED) %s }\n", fail);
    else
      fprintf(o, "      if (JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED) %s }\n", fail);
    c->fc[k].ok = 1;
  }
}
/* Whether closure variable `slot` of g is a const binding with a name (a class's own name inside its body): its name in `out`. Such a cell is taken
   as the global of the same name wherever a constant path starts, and each read of it is checked against that global's bound value (region_ops_var.inc). */
static int rg_cell_global(const JSAotGenFunc *g, int slot, char *out) {
  if (g == NULL || getenv("QJS_AOT_REGION_NOCELLPATH") != NULL || slot < 0 || slot >= g->closure_count || g->closure_name == NULL || g->closure_const == NULL) return 0;
  if (!g->closure_const[slot] || g->closure_name[slot][0] == 0 || g->closure_name[slot][0] == '<') return 0;   /* <class_fields_init> and the like are no global's name */
  snprintf(out, 40, "%s", g->closure_name[slot]);
  return 1;
}
static int rg_base(const Q2Func *fn, Q2ValueId v);
static int rg_atom(const Q2Insn *in, char *out, size_t cap);
/* The class's constructor as the table names it: its global name, or (TRUST) the constant path `NS.P` of the construct that allocates the site. Cached per site. */
static const char *rg_clctor(const RCtx *c0, const QjsAotRecvClass *cl) {
  RCtx *c = (RCtx *)c0;
  const JSAotGenFunc *g;
  int j, pc, ii;
  Q2Func q;
  if (cl->ctor_global[0]) return cl->ctor_global;
  for (j = 0; j < c->nsc; j++) if (c->sc_site[j] == cl->site) return c->sc_text[j];
  if (!rg_trust_on() || getenv("QJS_AOT_REGION_NOCTORPATH") != NULL || c->nsc >= 96 || !qjs_aot_bundle_site_alloc(cl->site, &g, &pc)) return "";
  memset(&q, 0, sizeof(q));
  if (q2_build(g, &q) < 0 || !q.ok) { q2_free(&q); return ""; }
  for (ii = 0; ii < q.ninsns; ii++) {
    const Q2Insn *in = &q.insns[ii];
    char pth[4][40]; int pn = 0, k, o = 0, fits = 1;
    if (in->pc != pc) continue;
    if (in->rop != ROP_construct || in->nuse < 1 || !rg_cpath(&q, (int)rg_base(&q, in->use[0]), pth, &pn) || pn < 2) { if (getenv("QJS_AOT_REGION_WHY")) { int bb_ = (int)rg_base(&q, in->use[0]), di_ = bb_ >= 0 && bb_ < q.nvalues ? q.values[bb_].insn : -1; char rn_[40] = "?", an_[40] = ""; if (di_ >= 0) { e_rop_name((uint16_t)q.insns[di_].rop, rn_, sizeof(rn_)); rg_atom(&q.insns[di_], an_, sizeof(an_)); } fprintf(stderr, "why: class site %d allocated at %s pc %d: constructor is %s .%s (not a constant path of >=2 links)\n", cl->site, g->name[0] ? g->name : "<anon>", pc, rn_, an_); } break; }
    c->sc_site[c->nsc] = cl->site;
    c->sc_dg[c->nsc][0] = 0;
    { const JSAotGenFunc *tg_[2]; if (qjs_aot_bundle_targets(g, pc, tg_, 2) == 1) { int h_; for (h_ = 0; h_ < 16; h_++) snprintf(c->sc_dg[c->nsc] + 2 * h_, 3, "%02x", tg_[0]->digest[h_]); } }
    for (k = 0; k < pn && fits; k++) { int n_ = snprintf(c->sc_text[c->nsc] + o, 48 - o, "%s%s", k ? "." : "", pth[k]); if (n_ < 0 || o + n_ >= 48) fits = 0; else o += n_; }
    q2_free(&q);
    if (!fits) return "";
    return c->sc_text[c->nsc++];
  }
  q2_free(&q);
  return "";
}
static int rg_cls_ok(const RCtx *c, const QjsAotRecvClass *cl) {
  return cl->one_shape && rg_clctor(c, cl)[0] && cl->nfields >= 0 && cl->nfields <= 32;
}
static int rg_gv_add(RCtx *c, const char *name) {
  int q;
  for (q = 0; q < c->ngv; q++) if (strcmp(c->gv[q], name) == 0) return q;
  if (c->emit || c->ngv >= RG_MAXGV || strlen(name) >= sizeof(c->gv[0])) return -1;
  snprintf(c->gv[c->ngv], sizeof(c->gv[0]), "%s", name);
  return c->ngv++;
}
static int rg_cp_add(RCtx *c, char (*names)[40], int n) {
  int q, j;
  for (q = 0; q < c->ncp; q++) {
    if (c->cpn[q] != n) continue;
    for (j = 0; j < n && strcmp(c->cp[q][j], names[j]) == 0; j++) {}
    if (j == n) return q;
  }
  if (c->emit || c->ncp >= RG_MAXCP) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: constant path %s%s%s not added (emit %d, %d held)\n", names[0], n > 1 ? "." : "", n > 1 ? names[1] : "", c->emit, c->ncp); return -1; }
  for (j = 0; j < n; j++) snprintf(c->cp[c->ncp][j], 40, "%s", names[j]);
  c->cpn[c->ncp] = n;
  return c->ncp++;
}

static int rg_mut(RCtx *c, const char *nm) {
  int i;
  if (c->mut_over) return 1;
  for (i = 0; i < c->nmut; i++) if (strcmp(c->mutn[i], nm) == 0) return 1;
  return 0;
}
static void rg_mut_add(RCtx *c, const char *nm) {
  if (c->emit || rg_mut(c, nm)) return;
  if (c->nmut >= 96) { c->mut_over = 1; return; }
  snprintf(c->mutn[c->nmut++], 40, "%s", nm);
}
static int rg_inv_on(RCtx *c) { static int off = -1; if (off < 0) off = getenv("QJS_AOT_REGION_NOINV") != NULL; return !off && rg_trust_on() && c->emit && !c->opaque; }
static int rg_inv_has(RCtx *c, const char *nm) {
  int i;
  if (strcmp(nm, "f_this") == 0) return 1;   /* the root's `this` is the same object on every pass */
  for (i = 0; i < c->ninv; i++) if (strcmp(c->invn[i], nm) == 0) return 1;
  return 0;
}
static void rg_inv_add(RCtx *c, const char *nm) {
  if (!rg_inv_on(c) || rg_inv_has(c, nm) || strlen(nm) >= 24) return;
  if (c->ninv >= c->invcap) { c->invcap = c->invcap ? c->invcap * 2 : 64; c->invn = realloc(c->invn, (size_t)c->invcap * sizeof(*c->invn)); if (c->invn == NULL) abort(); }
  snprintf(c->invn[c->ninv++], 24, "%s", nm);
}

static void rs_add(RStr *s, const char *fmt, ...);
static void rg_lent_assume(const char *callee, const char *caller, unsigned m);
/* a vkit knock-out: the hoisted reads skip the region-wide check that nothing in the region writes the field / the array */
static int rg_ty_num(const RInst *I, int v);
/* The test for a hole after an element read: none when the value is read as a number (the typed conversion that follows leaves on a hole), else a jump to the exit. */
static const char *rg_hole_test(RCtx *c, const RInst *I, int dv, const char *xl, char *buf, size_t n) {
  (void)c;
  if (rg_ty_num(I, dv)) buf[0] = 0;
  else snprintf(buf, n, "if (__builtin_expect(JS_VALUE_GET_TAG(e_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n          ", xl);
  return buf;
}
/* What a read of an element does when the array has none there: undefined where the analysis counts undefined among the values read (nothing after the read assumes otherwise), else the exit. */
int qjs_aot_bundle_may_undef(const JSAotGenFunc *g, int v);
static int rg_elem_undef(const RInst *I, int dv) {
  static int off = -1;
  if (off < 0) off = getenv("QJS_AOT_REGION_NOABSENT") != NULL;
  return !off && qjs_aot_bundle_may_undef(I->g, dv);
}
static int rg_hoist_nomut(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_HOISTNOMUT") != NULL; return v; }
static int rg_hoist_on(RCtx *c) { static int off = -1; if (off < 0) off = getenv("QJS_AOT_REGION_NOHOIST") != NULL; return !off && rg_inv_on(c); }
static const char *rg_orig(RCtx *c, const char *nm) {
  int i;
  if (strcmp(nm, "f_this") == 0) return "f_this";
  for (i = 0; i < c->norig; i++) if (strcmp(c->orig[i].nm, nm) == 0) return c->orig[i].ex;
  return NULL;
}
static void rg_orig_set(RCtx *c, const char *nm, const char *ex) {
  int i;
  if (!rg_hoist_on(c) || ex == NULL || strlen(nm) >= 24 || strlen(ex) >= 24) return;
  for (i = 0; i < c->norig; i++) if (strcmp(c->orig[i].nm, nm) == 0) { snprintf(c->orig[i].ex, 24, "%s", ex); return; }
  if (c->norig >= c->origcap) { c->origcap = c->origcap ? c->origcap * 2 : 64; c->orig = realloc(c->orig, (size_t)c->origcap * sizeof(*c->orig)); if (c->orig == NULL) abort(); }
  snprintf(c->orig[c->norig].nm, 24, "%s", nm); snprintf(c->orig[c->norig].ex, 24, "%s", ex); c->norig++;
}
/* The memo of a hoisted read: 1 when the key was met before (*k is its memo), else 0 with a new memo in *k whose entry code the caller adds to c->hoist. -1: no room. */
static int rg_hk(RCtx *c, const char *key, int *k) {
  int i;
  for (i = 0; i < c->nhk; i++) if (strcmp(c->hk[i], key) == 0) { *k = c->hkm[i]; return 1; }
  if (c->nhk >= 256 || strlen(key) >= sizeof(c->hk[0])) return -1;
  snprintf(c->hk[c->nhk], sizeof(c->hk[0]), "%s", key);
  *k = c->hkm[c->nhk++] = c->nmemo++;
  return 0;
}
/* rg_hk for a hoist the region-wide check refuses (only the vkit knock-out build, QJS_AOT_REGION_HOISTNOMUT, makes one): its entry code leaves for the generic body unless
   the run sets QJS_AOT_REGION_HOISTKNOCK, so the case's ordinary run is right and the knocked run shows what the check protects. */
static int rg_hk_unsafe(RCtx *c, const char *key, int *k, int unsafe) {
  int nw = rg_hk(c, key, k);
  if (nw == 0 && unsafe) rs_add(&c->hoist, "    if (!getenv(\"QJS_AOT_REGION_HOISTKNOCK\")) return aot_g_%s(ctx, f, fr, entry_pc);\n", c->hex);
  return nw;
}
/* The slot of global `q` held for the whole run of a region with no out-of-line call and a loop: the entry finds it once (the generic body runs when the binding is not a plain data property, or a
   writable one for a store), and the loop reads and writes it directly. Returns the variable's name in nm, or 0 when the access keeps the per-site cache. */
static int rg_gslot(RCtx *c, RInst *I, int q, int wr, char *nm, size_t nmn) {
  char key[40];
  int k, nw;
  if (!c->emit || !rg_trust_on() || c->ool || !(I->curloop || I->ploop) || getenv("QJS_AOT_REGION_NOGSLOT") != NULL) return 0;
  snprintf(key, sizeof(key), "G|%d|%d", q, wr);
  nw = rg_hk(c, key, &k);
  if (nw < 0) return 0;
  if (nw == 0)
    rs_add(&c->hoist, "    JSValue *rggs_%d = q2_gslot(ctx, rgga_%s[%d], %d);\n    if (__builtin_expect(rggs_%d == NULL, 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n", k, c->hex, q, wr, k, c->hex);
  snprintf(nm, nmn, "rggs_%d", k);
  return 1;
}
/* Whether reads of the fixed slots of instance I's receiver may be made at the region's entry: its shape is checked there (the root's `this` of a known class, or a
   receiver whose dispatch check was hoisted). */
static int rg_hver(RCtx *c, RInst *I) {
  const char *os;
  if (I->id == 0 || I->hver) return I->id == 0 ? c->in[0]->kcls > 0 : 1;
  os = rg_orig(c, I->self);
  return os != NULL && strcmp(os, "f_this") == 0 && c->in[0]->kcls > 0;   /* the root's `this`, checked at the entry */
}

/* A fixed-slot read `dst = base.f` (TRUST): when base is the same object on every pass of the region (an invariant value) and no store of the region
   writes a field named f, the value is read once and kept in a local (the C compiler cannot tell the region's other stores from this slot, so it
   would reload it after each); the value is invariant too. */
static void rg_inv_read(RCtx *c, RInst *I, FILE *o, int dv, const char *base, const char *off, const char *nm) {
  char d_[24];
  snprintf(d_, sizeof(d_), "%sv%d", I->pfx, dv);
  if (getenv("QJS_AOT_INV_DBG")) fprintf(stderr, "inv %s read %s.%s on=%d has=%d mut=%d opaque=%d ninv=%d\n", c->hex, base, nm, rg_inv_on(c), rg_inv_has(c, base), rg_mut(c, nm), c->opaque, c->ninv);
  if (rg_hoist_on(c) && (I->curloop || I->ploop) && rg_inv_has(c, base) && (rg_hoist_nomut() || !rg_mut(c, nm)) && strstr(off, "gix_") == NULL && rg_hver(c, I)) {
    const char *ob = rg_orig(c, base), *os = rg_orig(c, I->self);
    char key[120];
    int k, nw;
    if (ob != NULL && os != NULL && strcmp(ob, os) == 0) {
      snprintf(key, sizeof(key), "F|%s|%s", ob, off);
      nw = rg_hk(c, key, &k);
      if (nw >= 0) {
        if (nw == 0) {
          if (rg_mut(c, nm)) rs_add(&c->hoist, "    if (!getenv(\"QJS_AOT_REGION_HOISTKNOCK\")) return aot_g_%s(ctx, f, fr, entry_pc);   /* the knock-out build: a hoist the region-wide check refuses */\n", c->hex);
          rs_add(&c->hoist, "    rgm_%d = *q2_slotp(%s, %s); rgmv_%d = 1;\n", k, ob, off, k);
        }
        fprintf(o, "        %s = rgm_%d;\n", d_, k);
        rg_inv_add(c, d_);
        snprintf(key, sizeof(key), "rgm_%d", k);
        rg_orig_set(c, d_, key);
        return;
      }
    }
  }
  if (rg_inv_on(c) && (I->curloop || I->ploop) && rg_inv_has(c, base) && !rg_mut(c, nm)) {
    int k = c->nmemo++;
    fprintf(o, "        if (__builtin_expect(!rgmv_%d, 0)) { rgm_%d = *q2_slotp(%s, %s); rgmv_%d = 1; }\n        %s = rgm_%d;\n", k, k, base, off, k, d_, k);
    rg_inv_add(c, d_);
  } else {
    fprintf(o, "        %s = *q2_slotp(%s, %s);\n", d_, base, off);
    if (rg_inv_on(c) && rg_inv_has(c, base) && !rg_mut(c, nm)) rg_inv_add(c, d_);   /* the same value on every pass, read where it is not worth keeping */
  }
}

static int rg_any_construct(RCtx *c) {
  int k;
  for (k = 0; k < c->ncons; k++) if (c->cons[k].kind != 2) return 1;   /* kind 2 is an element store's slot, not an object made */
  return 0;
}
/* Whether some instance stores a value the profile saw as a non-integer number into a field or element: the region keeps a stored number boxed in its slot, while the
   ordinary body keeps a double in a register. */
static int rg_stores_double(RCtx *c) {
  int k, i;
  for (k = 0; k < c->nin; k++) {
    const Q2Func *q;
    if (c->in[k] == NULL) continue;
    q = &c->in[k]->q;
    for (i = 0; i < q->ninsns; i++) {
      const Q2Insn *in = &q->insns[i];
      int vi = -1;
      if (in->rop == ROP_put_field || in->rop == ROP_put_field_xfer) vi = in->nuse >= 2 ? (int)in->use[1] : -1;
      else if (in->rop == ROP_put_element || in->rop == ROP_put_element_xfer) vi = in->nuse >= 3 ? (int)in->use[2] : -1;
      if (vi >= 0 && vi < q->nvalues && (q->values[vi].ptypes & Q2_T_NUM)) return 1;
    }
  }
  return 0;
}
static int rg_any_ool(RCtx *c) {
  int k;
  for (k = 0; k < c->nin; k++) if (c->in[k] != NULL && c->in[k]->ool) return 1;
  return 0;
}
static int rg_any_dispatch(RCtx *c) {
  int g;
  for (g = 0; g < c->ngd; g++) if (c->gd[g].dispatch) return 1;
  return 0;
}

/* The C text of constant path q's value: the int the bundle stores there (checked at init), or the value bound at init. */
static int rg_f64_on(void);
static const char *rg_cp_text(RCtx *c, int q, char *buf, size_t cap) {
  if (q >= 0 && q < c->ncp && c->cpk[q]) snprintf(buf, cap, "JS_MKVAL(JS_TAG_INT, %d)", (int)c->cpv[q]);
  else if (c->emit && q >= 0 && q < c->ncp && rg_f64_on() && getenv("QJS_AOT_REGION_NOCPLOCAL") == NULL) snprintf(buf, cap, "rgq_%d", q);   /* a local copy made at the entry (the table is memory a call in the loop may change) */
  else snprintf(buf, cap, "rgp_%s[%d]", c->hex, q);
  return buf;
}

/* Whether an element access of the function saw packed storage (an int32 or float64 array) in the profiled run. A region reads and stores elements as JSValues and
   leaves at a packed array on every entry; the speculative body has the typed access for each packed kind, so such a function is not given a region. */
static int rg_root_packed_elems(const Q2Func *root) {
  int i, k;
  if (root->prof == NULL || getenv("QJS_AOT_REGION_PACKED") != NULL) return 0;
  for (i = 0; i < root->ninsns; i++) {
    const Q2Insn *in = &root->insns[i];
    if (in->rop != ROP_get_element && in->rop != ROP_put_element && in->rop != ROP_put_element_xfer) continue;
    for (k = 0; k < root->nprof; k++)
      if (root->prof[k].pc == in->pc && (root->prof[k].pk & (Q2_PK_I32 | Q2_PK_F64)) != 0) return 1;
  }
  return 0;
}
static int rg_fail(RCtx *c, const char *fmt, ...) {
  va_list ap;
  if (c->why[0] == 0) {
    va_start(ap, fmt);
    vsnprintf(c->why, sizeof(c->why), fmt, ap);
    va_end(ap);
  }
  return 0;
}

static void rg_cstr(FILE *o, const char *s) {
  fputc('"', o);
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') fputc('\\', o);
    fputc(*s, o);
  }
  fputc('"', o);
}

static const JSAotGenFunc *g_rg_curg;   /* the function whose instruction rg_atom is asked about */
static int rg_atom(const Q2Insn *in, char *out, size_t cap) {
  int a;
  if ((in->rop == ROP_get_private || in->rop == ROP_put_private) && g_rg_curg != NULL) return qjs_aot_bundle_private_name(g_rg_curg, in->pc, out, cap);
  for (a = 0; a < in->narg && in->arg[a].kind != 'a'; a++) {}
  if (a >= in->narg) return 0;
  return qjs_aot_bundle_atom_name((uint32_t)in->arg[a].val, out, cap);
}

static void rg_hexof(const JSAotGenFunc *g, char hex[33]) {
  int i;
  for (i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", g->digest[i]);
}

/* the guard of a value (created on first use), in a stable order across the two passes */
static int rg_guard(RCtx *c, int inst, int val, int pc, int dispatch, const char *method) {
  int i;
  for (i = 0; i < c->ngd; i++)
    if (c->gd[i].inst == inst && c->gd[i].val == val && c->gd[i].pc == pc) return i;
  if (c->ngd >= RG_MAXG) return -1;
  memset(&c->gd[c->ngd], 0, sizeof(RGuard));
  c->gd[c->ngd].inst = inst;
  c->gd[c->ngd].val = val;
  c->gd[c->ngd].pc = pc;
  if (dispatch) { c->gd[c->ngd].dispatch = 1; snprintf(c->gd[c->ngd].method, sizeof(c->gd[c->ngd].method), "%s", method); }
  return c->ngd++;
}

static int rg_addreq(RReq *l, int *n, const char *name, int slot, int write) {
  int i;
  for (i = 0; i < *n; i++)
    if (strcmp(l[i].name, name) == 0) {
      if (l[i].slot != slot) return 0;
      l[i].write |= write;
      return 1;
    }
  if (*n >= RG_MAXQ || strlen(name) >= sizeof(l[0].name)) return 0;
  snprintf(l[*n].name, sizeof(l[0].name), "%s", name);
  l[*n].slot = slot;
  l[*n].write = write;
  (*n)++;
  return 1;
}

/* A value is `this` of an instance created by a dispatch: its field requirements belong to that guard and target. */
/* E0 (QJS_AOT_REGION_MEASURE=1): the walk does not refuse an unproven field position; it classifies the access (S: the receiver is an object this region is building, its shape is known by construction;
   D: any other receiver, its shape would be dispatched) and counts the distinct (instance, value) pairs of the dispatched ones, which is what a one-test-per-object CSE would leave. Nothing is emitted. */
static int g_meas_on = -1, g_meas_s, g_meas_d, g_meas_pairs, g_meas_np;
static struct { int inst, val; } g_meas_pr[512];
static char g_meas_nm[64][48];
static int g_meas_nms[64], g_meas_nmd[64], g_meas_nn;
/* E0 source tracing: the objects a receiver value can be, followed through moves, block parameters (phis), inlined calls' returns and inlined arguments. The sources are constructs of this
   region (a shape known by construction: 1 source = S, several = J, an arm id would pick the shape); anything else (the root's arguments/this, a field read, an opaque call) is D. */
typedef struct { int ns, unk, nv, why, ln; int src[16][2]; int vis[64][2]; } RgSrc;
static void rg_ms_trace(RCtx *c, int n, int v, int depth, RgSrc *r) {
  const RInst *A;
  const Q2Func *fn;
  const Q2Value *V;
  const Q2Insn *d;
  int k, j;
  if (r->unk) return;
  if (n < 0 || n >= c->nin || c->in[n] == NULL || v < 0 || depth > 24) { { r->unk = 1; r->ln = __LINE__; } return; }
  A = c->in[n]; fn = &A->q;
  if (v >= fn->nvalues) { { r->unk = 1; r->ln = __LINE__; } return; }
  for (k = 0; k < r->nv; k++) if (r->vis[k][0] == n && r->vis[k][1] == v) return;
  if (r->nv < 64) { r->vis[r->nv][0] = n; r->vis[r->nv][1] = v; r->nv++; } else { { r->unk = 1; r->ln = __LINE__; } return; }
  V = &fn->values[v];
  if (V->insn < 0) {
    int b, s, found = 0;
    if (V->param_of < 0) { { r->unk = 1; r->ln = __LINE__; } return; }
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (s = 0; s < B->nsucc; s++) {
        if (B->succ_block[s] != V->block || V->param_of >= B->nedge_args[s]) continue;
        found = 1;
        rg_ms_trace(c, n, (int)B->edge_arg[s][V->param_of], depth + 1, r);
      }
    }
    if (!found) { r->unk = 1; r->ln = __LINE__; }
    return;
  }
  d = &fn->insns[V->insn];
  if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1) { rg_ms_trace(c, n, (int)d->use[0], depth + 1, r); return; }
  if (d->rop == ROP_construct) {
    for (k = 0; k < r->ns; k++) if (r->src[k][0] == n && r->src[k][1] == v) return;
    if (r->ns < 16) { r->src[r->ns][0] = n; r->src[r->ns][1] = v; r->ns++; } else { r->unk = 1; r->ln = __LINE__; }
    return;
  }
  if (d->rop == ROP_call_method || d->rop == ROP_call) {
    int cnt = 0, kk;
    for (kk = 1; kk < c->nin; kk++) {
      int ret;
      if (c->in[kk] == NULL || c->in[kk]->par != n || c->in[kk]->par_call_pc != d->pc) continue;
      cnt++;
      if (c->in[kk]->ool || c->in[kk]->g == NULL) { { r->unk = 1; r->ln = __LINE__; } return; }
      for (ret = 0; ret < c->in[kk]->q.ninsns; ret++)
        if (c->in[kk]->q.insns[ret].rop == ROP_return && c->in[kk]->q.insns[ret].nuse >= 1) rg_ms_trace(c, kk, (int)c->in[kk]->q.insns[ret].use[0], depth + 1, r);
    }
    if (cnt == 0) { { r->unk = 1; r->ln = __LINE__; } r->why = 100000 + d->rop; }
    return;
  }
  if (d->rop == ROP_get_arg || d->rop == ROP_get_arg2) {
    int ak, pn, pm;
    if (n == 0) { { r->unk = 1; r->ln = __LINE__; } r->why = 200000 + d->rop; return; }
    ak = d->rop == ROP_get_arg2 && d->ndef >= 2 && d->def[1] == (Q2ValueId)v ? (d->narg >= 4 ? (int)d->arg[3].val : -1) : (d->narg >= 2 ? (int)d->arg[1].val : -1);
    if (ak < 0 || ak >= A->nargs || sscanf(A->arg[ak], "r%d_v%d", &pn, &pm) != 2) { { r->unk = 1; r->ln = __LINE__; } return; }
    rg_ms_trace(c, pn, pm, depth + 1, r);
    return;
  }
  if (d->rop == ROP_load_this && n > 0) {
    int pn, pm;
    if (sscanf(A->self, "r%d_v%d", &pn, &pm) != 2) { { r->unk = 1; r->ln = __LINE__; } return; }
    rg_ms_trace(c, pn, pm, depth + 1, r);
    return;
  }
  (void)j;
  { r->unk = 1; r->ln = __LINE__; } r->why = d->rop;
}
static int g_meas_kind[3];   /* S, J, D accesses over all fields */
static void rg_measure_note(RCtx *c, RInst *I, int val, const char *name) {
  int k, kind;
  RgSrc r;
  memset(&r, 0, sizeof(r));
  rg_ms_trace(c, I->id, val, 0, &r);
  kind = (r.unk || r.ns == 0) ? 2 : r.ns == 1 ? 0 : 1;
  if (kind == 2 && getenv("QJS_AOT_REGION_WHY")) { char rn_[48] = "-"; if (r.why % 100000 > 0) e_rop_name((uint16_t)(r.why % 100000), rn_, sizeof(rn_)); fprintf(stderr, "measure: D .%s in inst %d v%d: unk=%d line=%d ns=%d why=%d(%s)\n", name, I->id, val, r.unk, r.ln, r.ns, r.why / 100000, rn_); }
  g_meas_kind[kind]++;
  for (k = 0; k < g_meas_nn && strcmp(g_meas_nm[k], name) != 0; k++) {}
  if (k == g_meas_nn && g_meas_nn < 64) { snprintf(g_meas_nm[g_meas_nn], 48, "%s", name); g_meas_nms[g_meas_nn] = g_meas_nmd[g_meas_nn] = 0; g_meas_nn++; }
  if (kind != 2) { g_meas_s++; if (k < g_meas_nn) g_meas_nms[k]++; return; }
  g_meas_d++; if (k < g_meas_nn) g_meas_nmd[k]++;
  for (k = 0; k < g_meas_np; k++) if (g_meas_pr[k].inst == I->id && g_meas_pr[k].val == val) return;
  if (g_meas_np < 512) { g_meas_pr[g_meas_np].inst = I->id; g_meas_pr[g_meas_np].val = val; g_meas_np++; }
}
static void rg_measure_report(const char *hex, const JSAotGenFunc *g) {
  int k;
  if (g_meas_s + g_meas_d == 0) return;
  fprintf(stderr, "measure: root %.8s [%s@%d]: %d accesses with an unproven position: %d on objects built here (static shape), %d dispatched; distinct (instance,object) pairs = %d dispatch tests without CSE across blocks\n",
          hex, g->name[0] ? g->name : "<anon>", g->line, g_meas_s + g_meas_d, g_meas_s, g_meas_d, g_meas_np);
  { extern void qjs_aot_prof_site_dump(const uint8_t dg[16], const char *tag); qjs_aot_prof_site_dump(g->digest, hex); }
  fprintf(stderr, "measure: kinds S(one source) %d J(several constructs) %d D(dispatched) %d\n", g_meas_kind[0], g_meas_kind[1], g_meas_kind[2]);
  for (k = 0; k < g_meas_nn; k++) fprintf(stderr, "measure:   .%s static %d dispatched %d\n", g_meas_nm[k], g_meas_nms[k], g_meas_nmd[k]);
}
static int rg_note_field(RCtx *c, RInst *I, int val, const char *name, int slot, int write, int is_this) {
  int gi, t = 0;
  if (g_meas_on < 0) g_meas_on = getenv("QJS_AOT_REGION_MEASURE") != NULL;
  if (g_meas_on && !c->emit && rg_trust_on()) { rg_measure_note(c, I, val, name); return 1; }
  /* TRUST: a position the analysis does not prove would be learned from a shape at run time; the region is refused instead */
  if (rg_trust_on()) {
    if (getenv("QJS_AOT_REGION_WHY")) { int a_ = I->id, d_ = 0; fprintf(stderr, "why: note .%s in", name); while (a_ >= 0 && d_++ < 16) { char hx_[33]; rg_hexof(c->in[a_]->g, hx_); fprintf(stderr, " <- %.6s(%s@%d)%s", hx_, c->in[a_]->g->name, c->in[a_]->g->line, c->in[a_]->fresh ? "[fresh]" : ""); a_ = c->in[a_]->par; } fprintf(stderr, "\n"); }
    return rg_fail(c, ".%s: a field position the analysis does not prove (it would be learned at run time)", name);
  }
  if (is_this && I->owner_g >= 0) {
    gi = I->owner_g;
    t = I->owner_t;
    return rg_addreq(c->gd[gi].req[t], &c->gd[gi].nreq[t], name, slot, write);
  }
  gi = rg_guard(c, I->id, val, -1, 0, NULL);
  if (gi < 0) return 0;
  return rg_addreq(c->gd[gi].common, &c->gd[gi].ncommon, name, slot, write);
}

/* Whether a value is the instance's `this` (a load_this, or the copy get_this_field leaves). */
static int rg_is_this(const Q2Func *fn, Q2ValueId v) {
  int di;
  const Q2Insn *d;
  if ((int32_t)v < 0 || (int32_t)v >= fn->nvalues) return 0;
  di = fn->values[v].insn;
  if (di < 0 || di >= fn->ninsns) return 0;
  d = &fn->insns[di];
  if (d->rop == ROP_load_this) return 1;
  if ((d->rop == ROP_get_this_field || d->rop == ROP_get_this_field2) && d->ndef >= 2 && d->def[1] == v) return 1;
  if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1) return rg_is_this(fn, d->use[0]);
  return 0;
}

static void rs_add(RStr *s, const char *fmt, ...) {
  va_list ap;
  int k;
  for (;;) {
    size_t room = s->p != NULL ? s->cap - s->n : 0;
    va_start(ap, fmt);
    k = vsnprintf(s->p != NULL ? s->p + s->n : NULL, room, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    if (s->p != NULL && (size_t)k < room) { s->n += (size_t)k; return; }
    s->cap = (s->n + (size_t)k + 1) * 2;
    s->p = realloc(s->p, s->cap);
    if (s->p == NULL) abort();
    s->p[s->n] = 0;
  }
}

/* The instance table grows: an instance is allocated when it is first asked for and never moves. */
/* The emitted-line cap per compiled function (QJS_AOT_FN_LINE_CAP=N, 5000 when unset, 0 turns it off): a region whose inlined instances are estimated to emit more than N C
   lines has the coldest (then the largest) instances cut: a cut instance is called out of line, as the callee's own compiled body (or the interpreter when it
   has none). The estimate is QJS_AOT_FN_LINES_PER_VALUE (default 12) lines per value of an instance. The cut set is found after the first walk, and the region
   is walked again with it (region_emit retries). */
/* A leaf instance of this many values or fewer (an accessor, a one-operation method) is never cut by the line cap: calling it emits more code than its body. */
#define RG_CUT_MIN_VALUES 8
#define RG_CUT_NOENTRY_VALUES 200
/* A callee of this many values or fewer (its own callees counted) that runs at least once per entry of the region is cut last: called, it allocates the object it returns, which its caller could keep in registers. The region gives this up
   when it would pass RG_HOT_MAXV values. */
#define RG_CUT_HOT_VALUES 1000
#define RG_CUT_LOOP_CALLS 1000   /* calls per entry of the region from which a callee counts as the body of the region's loop */
#define RG_HOT_MAXV (getenv("QJS_AOT_REGION_HOTV") != NULL ? atoi(getenv("QJS_AOT_REGION_HOTV")) : 4200)
static uint64_t g_cut[1024];
static int g_ncut, g_cut_retry, g_fcut_mark;
/* A walk that fails inside an inlined instance cuts that instance (the innermost, once per walk): the next walk calls it out of line, so one callee the region cannot
   expand costs an out-of-line call instead of the whole region (QJS_AOT_REGION_NOFAILCUT turns it off) */
static int rg_failcut_on(void) { static int off = -1; if (off < 0) off = getenv("QJS_AOT_REGION_NOFAILCUT") != NULL; return !off; }
/* the cut key of a callee function: every instance of it goes out of line */
static uint64_t rg_fncut_key(const void *g) { return (uint64_t)(uintptr_t)g | (1ull << 63); }
static int rg_cut_has(uint64_t k) { int i; for (i = 0; i < g_ncut; i++) if (g_cut[i] == k) return 1; return 0; }
static int rg_line_cap(void) { const char *e = getenv("QJS_AOT_FN_LINE_CAP"); return e != NULL ? atoi(e) : 5000; }
static int rg_lines_per_value(void) { const char *e = getenv("QJS_AOT_FN_LINES_PER_VALUE"); return e != NULL && atoi(e) > 0 ? atoi(e) : 12; }

static RInst *rg_newinst(RCtx *c, int i) {
  if (i >= c->nincap) {
    int ncap = c->nincap ? c->nincap * 2 : 32, k;
    c->in = realloc(c->in, (size_t)ncap * sizeof(RInst *));
    if (c->in == NULL) abort();
    for (k = c->nincap; k < ncap; k++) c->in[k] = NULL;
    c->nincap = ncap;
  }
  if (c->in[i] == NULL) {
    c->in[i] = calloc(1, sizeof(RInst));
    if (c->in[i] == NULL) abort();
    c->in[i]->par = -1;
  }
  return c->in[i];
}

static void rg_hexof(const JSAotGenFunc *g, char hex[33]);

/* The exit stub for a leave at `pc` of instance `ii` (made on first use; returns its number). The frame state is every instance on the path from the root to ii:
   the root's registers are written to the real frame; each inlined frame is built (outermost first) with its function, receiver, arguments and registers, and the
   innermost continues in its generic body at `pc`, each outer one after the call it was in. This is what V8 does at a deopt, for every depth. */
/* The pending-pair stack with exit-time materialisation is the default (QJS_AOT_REGION_NOMATERIALISE=1 turns it off: the vkit knock). It cost +47% on deltablue while the RG_PM text overflowed the 40-char cur[] slot and refused regions silently (c->bad); the names now live in a per-region table (c->pmn) and an overflow aborts the generator. */
static int rg_pstack(void) { return getenv("QJS_AOT_REGION_NOMATERIALISE") == NULL; }

/* A method read whose call is the instruction call_idx joins the pending pairs. */
static int rg_pend_push(RInst *I, const Q2Func *fn, int ridx, int callee, int call_idx, const char *name, int pc, int this_val, const char *recv) {
  struct RPend *e;
  int reg = callee >= 0 ? fn->values[callee].reg : -1;
  if (I->npend >= 6) return 0;
  e = &I->pend[I->npend++];
  e->end = call_idx + 1; e->ridx = ridx; e->pc = pc; e->creg = reg >= 0 && reg < 256 ? reg : -1;
  e->treg = this_val >= 0 && fn->values[this_val].reg >= 0 && fn->values[this_val].reg < 256 ? fn->values[this_val].reg : -1;
  snprintf(e->name, 40, "%s", name);
  snprintf(e->recv, 40, "%s", recv);
  if (this_val >= 0) snprintf(e->this_t, 40, "%s", recv); else e->this_t[0] = 0;
  return 1;
}

static int rg_insn_at(const Q2Func *fn, int pc);
/* Whether value v of fn is used by instruction k or after it (the instruction a generic body resumes at runs first). */
static int rg_blk_uses(const Q2Func *fn, const Q2Block *B, int from, Q2ValueId v) {
  int j, u, si;
  for (j = from; j < B->first_insn + B->ninsns; j++) {
    const Q2Insn *in = &fn->insns[j];
    for (u = 0; u < in->nuse; u++) if (in->use[u] == v) return 1;
    for (u = 0; u < in->win_n && in->win_val != NULL; u++) if (in->win_val[u] == v) return 1;
  }
  for (si = 0; si < B->nsucc; si++)
    for (j = 0; j < B->nedge_args[si]; j++) if (B->edge_arg[si][j] == v) return 1;
  return 0;
}
/* Whether value v (held in register `reg`) is still needed when the code resumes at instruction index `from` of its block: it is read in the rest of the block, or on an edge out of
   it, or in ANY block reachable from the block's successors (a value is defined once, so a read down any path is a read of this value; a block only lists the values it reads itself, so
   a value passed through blocks that do not read it, a loop bound read by the loop header, is found by walking on). A block that defines v ends the walk on its path: v is made again
   there before any read. A register live into a reached block (its in_reg) counts too, since the later blocks name a flowing value by their own parameter. A target that leaves the
   function keeps everything. */
static int g_lw_param_kill;   /* set: a block parameter is defined afresh at the entry of its block (the walk does not follow it round a loop to its own block) */
static int rg_live_walk(const Q2Func *fn, int from, Q2ValueId v, int reg) {
  int b, j, u, si, nst = 0, defblk = -1, found = 0;
  const Q2Block *B = NULL;
  int *stack;
  unsigned char *seen;
  /* the block the instruction is in; an index one past a block's end (the resume after its last instruction) belongs to that block only when no block starts there */
  for (b = 0; b < fn->nblocks; b++) if (from >= fn->blocks[b].first_insn && from < fn->blocks[b].first_insn + fn->blocks[b].ninsns) { B = &fn->blocks[b]; break; }
  for (b = 0; B == NULL && b < fn->nblocks; b++) if (from == fn->blocks[b].first_insn + fn->blocks[b].ninsns) { B = &fn->blocks[b]; break; }
  if (B == NULL) return 1;
  for (j = from; j < B->first_insn + B->ninsns; j++) {
    const Q2Insn *in = &fn->insns[j];
    for (u = 0; u < in->nuse; u++) if (in->use[u] == v) return 1;
    for (u = 0; u < in->win_n && in->win_val != NULL; u++) if (in->win_val[u] == v) return 1;
  }
  if ((int32_t)v >= 0 && (int32_t)v < fn->nvalues && fn->values[v].insn >= 0) {
    int di = fn->values[v].insn;
    for (b = 0; b < fn->nblocks; b++) if (di >= fn->blocks[b].first_insn && di < fn->blocks[b].first_insn + fn->blocks[b].ninsns) { defblk = b; break; }
  } else if (g_lw_param_kill && (int32_t)v >= 0 && (int32_t)v < fn->nvalues && fn->values[v].insn < 0 && fn->values[v].param_of >= 0) defblk = fn->values[v].block;
  stack = malloc((size_t)(fn->nblocks + 1) * sizeof(int) * 2);
  seen = calloc((size_t)fn->nblocks + 1, 1);
  if (stack == NULL || seen == NULL) abort();
  for (si = 0; si < B->nsucc; si++) {
    for (j = 0; j < B->nedge_args[si]; j++) if (B->edge_arg[si][j] == v) { found = 1; goto done; }
    if (B->succ_block[si] < 0 || B->succ_block[si] >= fn->nblocks) { found = 1; goto done; }
    stack[nst++] = B->succ_block[si];
  }
  while (nst > 0) {
    const Q2Block *T = &fn->blocks[stack[--nst]];
    int tb = (int)(T - fn->blocks);
    if (seen[tb]) continue;
    seen[tb] = 1;
    if (g_lw_param_kill && tb == defblk) continue;
    for (j = 0; j < T->nlive_in; j++) if (T->in_val[j] == v || T->in_reg[j] == reg) { found = 1; goto done; }
    if (tb == defblk) continue;
    for (j = T->first_insn; j < T->first_insn + T->ninsns; j++) {
      const Q2Insn *in = &fn->insns[j];
      for (u = 0; u < in->nuse; u++) if (in->use[u] == v) { found = 1; goto done; }
      for (u = 0; u < in->win_n && in->win_val != NULL; u++) if (in->win_val[u] == v) { found = 1; goto done; }
    }
    for (si = 0; si < T->nsucc; si++) {
      for (j = 0; j < T->nedge_args[si]; j++) if (T->edge_arg[si][j] == v) { found = 1; goto done; }
      if (T->succ_block[si] < 0 || T->succ_block[si] >= fn->nblocks) { found = 1; goto done; }
      if (nst < fn->nblocks * 2) stack[nst++] = T->succ_block[si];
    }
  }
done:
  free(stack);
  free(seen);
  return found;
}
static int rg_live_from(const Q2Func *fn, int k, Q2ValueId v, int reg) { return rg_live_walk(fn, k, v, reg); }
/* The control stack before every instruction of a function whose control records are catch and gosub entries only (a try/catch/finally with
   statically known nesting): walked over the blocks, each block entered with the stack its predecessors leave. A `catch_enter` pushes a catch entry on its
   fall-through edge, and the handler is entered with the stack as it was before the push; `nip_catch` pops the catch entry; `finally_enter` pushes the return
   point (the pc after it); `finally_leave` pops it. Returns the per-instruction array, or NULL when the function has anything else (a for-of record, a
   nesting deeper than 4, two paths that reach a block with different stacks). */
static RCtlSt *rg_ctl_build(const Q2Func *q) {
  RCtlSt *st = calloc((size_t)(q->ninsns > 0 ? q->ninsns : 1), sizeof(RCtlSt));
  RCtlSt *be = calloc((size_t)(q->nblocks > 0 ? q->nblocks : 1), sizeof(RCtlSt));
  uint8_t *seen = calloc((size_t)(q->nblocks > 0 ? q->nblocks : 1), 1);
  int *work = malloc((size_t)(q->nblocks * 4 + 4) * sizeof(int)), nw = 0, b, k, bad = 0;
  if (st == NULL || be == NULL || seen == NULL || work == NULL || q->nblocks <= 0) { free(st); free(be); free(seen); free(work); return NULL; }
  seen[0] = 1;
  work[nw++] = 0;
  while (nw > 0 && !bad) {
    const Q2Block *B;
    RCtlSt cur, out[2];
    int s, nout = 0;
    b = work[--nw];
    B = &q->blocks[b];
    cur = be[b];
    memset(out, 0, sizeof out);
    for (k = 0; k < B->ninsns; k++) {
      const Q2Insn *in = &q->insns[B->first_insn + k];
      st[B->first_insn + k] = cur;
      switch (in->rop) {
        case ROP_catch_enter: {
          RCtlSt pushed = cur;
          int hpc = -1;
          for (s = 0; s < B->nsucc; s++) if (B->succ_pc[s] != in->next) hpc = B->succ_pc[s];
          if (hpc < 0 || pushed.n >= 4 || k != B->ninsns - 1 || B->nsucc != 2 || in->narg < 1 || in->arg[0].kind != 'r') { bad = 1; break; }
          pushed.e[pushed.n][0] = 0; pushed.e[pushed.n][1] = (uint32_t)((int)in->arg[0].val / Q2_RS); pushed.e[pushed.n][2] = (uint32_t)hpc; pushed.n++;
          for (s = 0; s < B->nsucc; s++) out[s] = B->succ_pc[s] == in->next ? pushed : cur;
          nout = 2;
          break;
        }
        case ROP_nip_catch: case ROP_sentinel_drop:
          if (cur.n < 1 || cur.e[cur.n - 1][0] != 0) { bad = 2; break; }
          cur.n--;
          break;
        case ROP_finally_enter:
          if (cur.n >= 4 || k != B->ninsns - 1) { bad = 3; break; }
          cur.e[cur.n][0] = 1; cur.e[cur.n][1] = 0xffffffffu; cur.e[cur.n][2] = (uint32_t)in->next; cur.n++;
          break;
        case ROP_finally_leave:
          if (cur.n < 1 || cur.e[cur.n - 1][0] != 1 || k != B->ninsns - 1) { bad = 4; break; }
          cur.n--;
          break;
        case ROP_iter_start: case ROP_iter_next: bad = 5; break;
        default: break;
      }
      if (bad) break;
    }
    if (bad) break;
    {
      const Q2Insn *lastin = B->ninsns > 0 ? &q->insns[B->first_insn + B->ninsns - 1] : NULL;
      /* a gosub the profile never made leads to code that is never run: its return point is not propagated (a finally block shared with a hot gosub keeps the hot entry) */
      if (lastin != NULL && lastin->rop == ROP_finally_enter && q->g != NULL && qjs_aot_prof_unexecuted(q->g->digest, lastin->pc)) continue;
    }
    for (s = 0; s < B->nsucc; s++) {
      int t = B->succ_block[s];
      const RCtlSt *o = nout ? &out[s] : &cur;
      /* a gosub continues at its target; the return point (the pc after it) is reached only through the finally block's leave */
      if (B->ninsns > 0 && q->insns[B->first_insn + B->ninsns - 1].rop == ROP_finally_enter && B->nsucc > 1 && B->succ_pc[s] == q->insns[B->first_insn + B->ninsns - 1].next) continue;
      if (t < 0 || t >= q->nblocks) { bad = 6; break; }
      if (!seen[t]) { seen[t] = 1; be[t] = *o; if (nw < q->nblocks * 4) work[nw++] = t; }
      else if (memcmp(&be[t], o, sizeof(*o)) != 0) {
        /* a finally block is entered from several gosub sites with different return points: the stack's depth and kinds agree, the return pc differs (the entry that is active is chosen at run time) */
        int j, same = be[t].n == o->n;
        for (j = 0; same && j < o->n; j++) if (be[t].e[j][0] != o->e[j][0]) same = 0;
        if (!same) { bad = 7; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: ctl merge block %d -> %d: have n=%d kind0=%u, got n=%d kind0=%u\n", b, t, be[t].n, be[t].e[0][0], o->n, o->e[0][0]); }
      }
    }
  }
  free(be); free(seen); free(work);
  if (bad) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: ctl_build refused at site %d (function %s)\n", bad, q->g != NULL ? q->g->name : "?"); free(st); return NULL; }
  return st;
}

/* The registers of instance X an exit that resumes X's generic body at `pc` must write: those whose current value is still used from that instruction on. A register whose current value is
   not a plain SSA name of X (a pending-pair text, a constant) is always written. QJS_AOT_REGION_NOLIVEEXIT=1 writes every register as before. */
static void rg_exit_keep(const RInst *X, int pc, uint8_t keep[257]) {
  int r, idx = -1;
  size_t pl = strlen(X->pfx);
  memset(keep, 1, 257);
  keep[256] = X->cur != NULL && X->cur[256][0] != 0;   /* the variable slot 0 of a function with try/finally (entry 256 of the table) */
  if (getenv("QJS_AOT_REGION_NOLIVEEXIT") != NULL || X->g == NULL) return;
  idx = rg_insn_at(&X->q, pc);
  if (idx < 0) return;
  for (r = 0; r < 256; r++) {
    const char *t = X->cur[r];
    char *e;
    long v;
    if (!t[0]) { keep[r] = 0; continue; }
    if (strncmp(t, X->pfx, pl) != 0 || t[pl] != 'v') continue;
    v = strtol(t + pl + 1, &e, 10);
    if (*e != 0 || e == t + pl + 1 || v < 0 || v >= X->q.nvalues) continue;
    keep[r] = (uint8_t)rg_live_from(&X->q, idx, (Q2ValueId)v, r);
  }
}

static void rg_cen_rec(RCtx *c, int xi, int ep, int d, int ok) {
  if (getenv("QJS_AOT_REGION_EPCENSUS") == NULL) return;
  if (c->ncen >= c->cencap) { c->cencap = c->cencap ? c->cencap * 2 : 4096; c->cen = realloc(c->cen, (size_t)c->cencap * sizeof(c->cen[0])); if (c->cen == NULL) abort(); }
  c->cen[c->ncen].xi = xi; c->cen[c->ncen].ep = ep; c->cen[c->ncen].d = d; c->cen[c->ncen].outerok = ok; c->ncen++;
}

/* census: a new effect point of instance I at pc, with the number of distinct values an exit resuming there would name */
static void rg_cen_point(RCtx *c, RInst *I, int pc) {
  uint8_t keep[256];
  int r, q, n = 0;
  if (getenv("QJS_AOT_REGION_EPCENSUS") == NULL || I->cur == NULL) return;
  rg_exit_keep(I, pc, keep);
  for (r = 0; r < 256; r++) {
    if (!I->cur[r][0] || !keep[r]) continue;
    for (q = 0; q < r; q++) if (keep[q] && strcmp(I->cur[q], I->cur[r]) == 0) break;
    if (q == r) n++;
  }
  c->effn++;
  if (c->effn >= c->effcap) { c->effcap = c->effcap ? c->effcap * 2 : 4096; c->effcnt = realloc(c->effcnt, (size_t)c->effcap * sizeof(int)); if (c->effcnt == NULL) abort(); }
  c->effcnt[c->effn] = n;
  I->eff = c->effn;
}

/* The accumulator the root returns, when the root may fill a shell its caller gives (QJS_AOT_REGION_RETSLOT=1): its construct, else -1. */
static int rg_retslot_on(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_NORETSLOT") == NULL; return v; }
static int rg_acc_cons(const RCtx *c) {
  int k;
  for (k = 0; k < c->ncons; k++) if (c->cons[k].stack && c->cons[k].accum) return k;
  return -1;
}
static int rg_has_retslot(const RCtx *c) { return rg_retslot_on() && rg_acc_cons(c) >= 0; }
static int rg_skf(const RCtx *c) { return c->nstack > 0 || c->lent != 0; }
/* Tier 3 (the default; QJS_AOT_REGION_NOT3=1 turns it off): an exit stub's frame state (the stores of the root frame, then the chain of inlined frames) is not code at the stub. The stub names the live values in
   an array and describes the rest in static data (offsets, the frame table), and one shared builder per region (rg_t3b_HEX) stores, builds the chain and runs it. It returns 0 (go
   on: free the owned list, return to the generic body), 1 (the no-frames knob: return at the call's read pc) or 2 (an exception). */
typedef struct RT3 { RStr vals, cos, offs, fcs, ctl; int nv, nc, nroot, noffs, on, bad, nst; } RT3;
static int rg_t3_on(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_NOT3") == NULL; return v; }
static int rg_t3_min(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_T3_MIN") ? atoi(getenv("QJS_AOT_REGION_T3_MIN")) : 6; return v; }
static void t3_free(RT3 *t) { free(t->vals.p); free(t->cos.p); free(t->offs.p); free(t->fcs.p); free(t->ctl.p); }
/* Emit `arr[0] = e0; arr[1] = e1; ...` from a comma-separated expression list, ignoring commas inside parentheses. */
static int rg_emit_arr_stores(RStr *o, const char *arr, const char *csv) {
  int idx = 0, depth = 0;
  const char *p = csv, *s = csv;
  if (csv == NULL || *csv == '\0') return 0;
  for (;; p++) {
    if (*p == '(' || *p == '{') depth++;
    else if ((*p == ')' || *p == '}') && depth > 0) depth--;
    else if ((*p == ',' && depth == 0) || *p == '\0') {
      while (s < p && (*s == ' ' || *s == '\t')) s++;
      if (p > s) rs_add(o, "      %s[%d] = %.*s;\n", arr, idx++, (int)(p - s), s);
      if (*p == '\0') break;
      s = p + 1;
    }
  }
  return idx;
}
static int rg_cbk_xit(RCtx *c, int ii);
static int rg_xit_x(RCtx *c, int ii, int pc) {
  if (c->in[ii]->cbk) return rg_cbk_xit(c, ii);
  int chain[16], d = 0, k, i, j, r, rpc, total = 0, off, nlv;
  RInst *I0 = c->in[0], *C1 = NULL;
  RStr rt = {0}, rs = {0};
  RT3 t3;
  int foffs_[16];
  unsigned long long h = 1469598103934665603ull;
  const char *cp;
  RXit *x;
  for (k = ii; k > 0; k = c->in[k]->par) {
    if (d >= 15) { c->bad = 1; return 0; }
    chain[d++] = k;
  }
  for (i = 0; i < d / 2; i++) { k = chain[i]; chain[i] = chain[d - 1 - i]; chain[d - 1 - i] = k; }
  if (d > 0) C1 = c->in[chain[0]];
  rpc = d ? C1->par_pc_after : pc;
  memset(&t3, 0, sizeof t3);
  t3.on = rg_t3_on() && e_nogeneric() && getenv("QJS_AOT_REGION_NOWRAPSKFIX") == NULL && getenv("QJS_AOT_REGION_NOSKFIXCTOR") == NULL && getenv("QJS_AOT_FASTSTATS") == NULL;
  if (c->lent != 0) rs_add(&rt, "    (void)RG_BORP();\n");   /* a block lent to this function moves to the heap before any name below is read */
  {
    /* a bound function the region did not make (rg_vb_mat) that a frame of this exit holds in a register, or that a call still ahead needs, is made now */
    int cx;
    for (cx = -1; cx < d; cx++) {
      RInst *X = cx < 0 ? I0 : c->in[chain[cx]];
      int innermost = (cx < 0 && d == 0) || (cx == d - 1 && d > 0), jb;
      for (jb = 0; jb < X->nvb; jb++) {
        const struct RVB *vb = &X->vb[jb];
        if (X->curidx < vb->bidx || (innermost ? X->curidx > vb->last : X->curidx >= vb->last)) continue;
        rg_vb_mat(&rt, X, vb, c->hex);
      }
    }
  }
  if (c->nstack > 0) {
    /* a stack object alive at this exit moves to the heap first (its references move: qjs_aot_stack_migrate); sk_ho / sk_ha are the heap object and Array, and every
       name below is read through SKFIX, which maps a stack block to them. The region then owns the heap objects in rnh_ (freed with the rest at the stub's end);
       AOT_SET_B takes the frame's own reference to each name, as for any other object. */
    int k0;
    /* a virtual object's fields are written into its block before anything reads the block */
    if (getenv("QJS_AOT_REGION_VIRTKNOCK") == NULL)
      for (k0 = 0; k0 < c->ncons; k0++) if (c->cons[k0].virt) {
        int j0;
        if (getenv("QJS_AOT_REGION_VFCHECK") != NULL) rs_add(&rt, "    if (sk_%d) rg_vmat_%s_%d(ctx, skb_%d, vs_%d", k0, c->hex, k0, k0, k0);
        else rs_add(&rt, "    if (vk_%d) { sk_%d = 1; vk_%d = 0; rg_vmat_%s_%d(ctx, skb_%d, vs_%d", k0, k0, k0, c->hex, k0, k0, k0);
        for (j0 = 0; j0 < c->cons[k0].nn; j0++) rs_add(&rt, ", vf_%d_%d", k0, j0);
        rs_add(&rt, getenv("QJS_AOT_REGION_VFCHECK") != NULL ? ");\n" : "); }\n");
      }
    /* the vkit knock-out build (QJS_AOT_REGION_NOMIGRATE at generation): the stub migrates unless the run sets QJS_AOT_REGION_MIGKNOCK, which leaves the stack object un-migrated */
    if (getenv("QJS_AOT_REGION_NOMIGRATE") != NULL) rs_add(&rt, "    if (!getenv(\"QJS_AOT_REGION_MIGKNOCK\")) {\n");
    rs_add(&rt, "    if (!rg_skm_%s(ctx, &sks_b[0][0], sks_on, sks_h)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n", c->hex);
    if (getenv("QJS_AOT_REGION_NOMIGRATE") != NULL) rs_add(&rt, "    }\n");
  }
  /* the pairs still pending in the arguments (`a.f(b.g(x))`): each one's callee and receiver registers get their values for this exit (the callee read again from the receiver, the
     method being a fact of the word), except the pair the exit resumes at the read of */
  struct { RInst *I; int reg; char old[40]; } pmsave[24];
  int npm = 0;
  if (rg_pstack()) {
    int ci;
    for (ci = -1; ci < d; ci++) {
      RInst *X = ci < 0 ? I0 : c->in[chain[ci]];
      int pj;
      if (ci < 0 && d == 0) {}
      for (pj = 0; pj < X->npend; pj++) {
        struct RPend *e = &X->pend[pj];
        int innermost = (ci < 0 && d == 0) || (ci == d - 1 && d > 0);
        if (e->end <= X->curidx + (getenv("QJS_AOT_REGION_NOCALLPAIR") != NULL ? 1 : 0)) continue;   /* an exit at the call itself resumes there: its callee and receiver are still needed */
        if (innermost && e->pc == pc) continue;
        if (npm + 2 > 24) { c->bad = 1; break; }
        if (e->creg >= 0) {
          pmsave[npm].I = X; pmsave[npm].reg = e->creg; memcpy(pmsave[npm].old, X->cur[e->creg], 40); npm++;
          { int pi_; for (pi_ = 0; pi_ < c->npmn && strcmp(c->pmn[pi_], e->name) != 0; pi_++) {}
            if (pi_ == c->npmn) { if (pi_ >= 64) { e_fatal("more than 64 distinct pending-pair method names in one region", NULL); pi_ = 0; } snprintf(c->pmn[pi_], 40, "%s", e->name); c->npmn++; }
            if (snprintf(X->cur[e->creg], 40, "RG_PM(%s,%d)", e->recv, pi_) >= 40) { fprintf(stderr, "qjsaot: FATAL pending-pair callee text overflows the 40-char slot: RG_PM(%s,%d)\n", e->recv, pi_); e_fatal("pending-pair callee text overflows its slot", NULL); } }
        }
        if (e->treg >= 0 && e->this_t[0]) {
          pmsave[npm].I = X; pmsave[npm].reg = e->treg; memcpy(pmsave[npm].old, X->cur[e->treg], 40); npm++;
          snprintf(X->cur[e->treg], 40, "%s", e->this_t);
        }
      }
    }
  }
  size_t t3pre = rt.n;   /* the stub's prelude (lent block, stack migration, virtual objects) stays at the stub; the stores and the chain become the descriptor */
  uint8_t keep0[257], keepj[16][257];
  char ctld[16][240], ctls[16][48];
  int cen_ok, cen_ep;
  rg_exit_keep(I0, rpc, keep0);
  for (j = 0; j < d; j++) {
    RInst *Jc = c->in[chain[j]];
    int rj0 = j + 1 < d ? c->in[chain[j + 1]]->par_pc_after : pc;
    rg_exit_keep(Jc, rj0, keepj[j]);
    ctld[j][0] = 0; ctls[j][0] = 0;
    if (Jc->ctlb != NULL) {
      /* a frame with try/finally resumes with its control stack at that point; an exception thrown by the call it waits on is caught by the same entries, so the registers the handlers read are written too */
      int ix = rg_insn_at(&Jc->q, rj0), e, o2 = 0;
      if (ix < 0) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: exit state: frame %s has no instruction at pc %d\n", Jc->g->name, rj0); c->bad = 1; return 0; }
      for (e = 0; e < Jc->ctlb[ix].n; e++) {
        uint8_t kp2[257];
        int q2;
        if (Jc->ctlb[ix].e[e][0] != 0) continue;
        rg_exit_keep(Jc, (int)Jc->ctlb[ix].e[e][2], kp2);
        for (q2 = 0; q2 < 257; q2++) if (kp2[q2]) keepj[j][q2] = 1;
      }
      o2 += snprintf(ctld[j], sizeof ctld[j], "      static const uint32_t ctl_%d[] = {", j);
      for (e = 0; e < Jc->ctlb[ix].n; e++) o2 += snprintf(ctld[j] + o2, sizeof ctld[j] - (size_t)o2, "%s%uu, %uu, %uu", e ? ", " : " ", Jc->ctlb[ix].e[e][0], Jc->ctlb[ix].e[e][1], Jc->ctlb[ix].e[e][2]);
      if (Jc->ctlb[ix].n == 0) o2 += snprintf(ctld[j] + o2, sizeof ctld[j] - (size_t)o2, " 0");
      snprintf(ctld[j] + o2, sizeof ctld[j] - (size_t)o2, " };\n");
      snprintf(ctls[j], sizeof ctls[j], ", ctl_%d, %d", j, Jc->ctlb[ix].n);
    }
    if (Jc->vr && Jc->g != NULL) {
      /* an argument slot is not a frame register: the argument the call passed is what the generic body reads */
      int q3;
      for (q3 = Jc->g->reg_count + Jc->g->var_count; q3 < Jc->g->reg_count + Jc->g->var_count + Jc->g->arg_count && q3 < 257; q3++) keepj[j][q3] = 0;
    }
  }
  for (r = 0; r < 256; r++) if (I0->cur[r][0] && keep0[r]) {
    rs_add(&rt, rg_skf(c) ? "    AOT_SET_B(ctx, fr, %d, SKFIX(%s));\n" : "    AOT_SET_B(ctx, fr, %d, %s);\n", r * Q2_RS, I0->cur[r]);
    if (t3.on) { rs_add(&t3.vals, rg_skf(c) ? "%sSKFIX(%s)" : "%s%s", t3.nv ? ", " : "", I0->cur[r]); rs_add(&t3.offs, "%s%d", t3.noffs ? ", " : "", r * Q2_RS); t3.nv++; t3.noffs++; t3.nroot++; t3.nst++; }
  }
  if (d > 0) {
    for (j = 0; j < d; j++) {
      RInst *J = c->in[chain[j]];
      nlv = 0;
      for (r = 0; r < 257; r++) if (J->cur[r][0] && keepj[j][r]) nlv++;
      total += 1 + J->nargs + nlv;
    }
    /* a vkit knob: leave at the root's call as the replaying design did (no frames), so the effects the callee had made are made twice */
    rs_add(&rs, "    if (__builtin_expect(rg_nof_%s(), 0)) { RG_FREE_OWNED(); E_RET_G(%s, %d); }\n", c->hex, c->hex, C1->par_read_pc);
    rs_add(&rs, "    {\n      JSValue rr_, dv_[%d]; JSObject *cos_[%d];\n", total, d);
    if (C1->par_kind == 1) rs_add(&rs, rg_skf(c) ? "      AOT_SET_B(ctx, fr, %d, SKFIX(rn_%d));\n" : "      AOT_SET_B(ctx, fr, %d, rn_%d);\n", C1->par_dst * Q2_RS, C1->par_cons);
    rs_add(&rs, "      *(const uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_CAP_IP) = *(const uint8_t *const *)(*(uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_B) + QJS_AOT_OFF_FNBC_REGVM_CODE) + %d;\n", C1->par_call_pc);
    off = 0;
    if (t3.on && C1->par_kind == 1) { char rn_[24]; snprintf(rn_, sizeof rn_, "rn_%d", C1->par_cons); rs_add(&t3.vals, rg_skf(c) ? "%sSKFIX(%s)" : "%s%s", t3.nv ? ", " : "", rn_); t3.nv++; }
    for (j = 0; j < d; j++) {
      RInst *J = c->in[chain[j]];
      int n = 0;
      foffs_[j] = t3.noffs;
      rs_add(&rs, rg_skf(c) && !(J->wrap && getenv("QJS_AOT_REGION_NOWRAPSKFIX") != NULL) ? "      cos_[%d] = %s;\n      dv_[%d] = SKFIX(%s);\n" : "      cos_[%d] = %s;\n      dv_[%d] = %s;\n", j, J->co, off, J->self);   /* NOWRAPSKFIX: a vkit knock-out (a wrapper's slot 0 would hold the stale stack pointer) */
      if (t3.on) { rs_add(&t3.cos, "%s%s", t3.nc ? ", " : "", J->co); t3.nc++; rs_add(&t3.vals, rg_skf(c) ? "%sSKFIX(%s)" : "%s%s", t3.nv ? ", " : "", J->self); t3.nv++; }
      for (i = 0; i < J->nargs; i++) { rs_add(&rs, rg_skf(c) ? "      dv_[%d] = SKFIX(%s);\n" : "      dv_[%d] = %s;\n", off + 1 + i, J->arg[i]); if (t3.on) { rs_add(&t3.vals, rg_skf(c) ? ", SKFIX(%s)" : ", %s", J->arg[i]); t3.nv++; } }
      nlv = 0;
      for (r = 0; r < 257; r++) if (J->cur[r][0] && keepj[j][r]) { rs_add(&rs, rg_skf(c) ? "      dv_[%d] = SKFIX(%s);\n" : "      dv_[%d] = %s;\n", off + 1 + J->nargs + nlv, J->cur[r]); if (t3.on) { rs_add(&t3.vals, rg_skf(c) ? ", SKFIX(%s)" : ", %s", J->cur[r]); t3.nv++; } nlv++; }
      rs_add(&rs, "      static const uint16_t of_%d[] = {", j);
      for (r = 0; r < 257; r++) if (J->cur[r][0] && keepj[j][r]) { int of_ = r == 256 ? 0x8000 : (J->vr && r >= J->g->reg_count) ? 0x8000 + (r - J->g->reg_count) * Q2_RS : r * Q2_RS; rs_add(&rs, "%s%d", n++ ? ", " : " ", of_); if (t3.on) { rs_add(&t3.offs, "%s%d", t3.noffs ? ", " : "", of_); t3.noffs++; } }
      if (n == 0) { rs_add(&rs, " 0"); if (t3.on) { rs_add(&t3.offs, "%s0", t3.noffs ? ", " : ""); t3.noffs++; } }
      rs_add(&rs, " };\n");
      if (ctld[j][0]) { rs_add(&rs, "%s", ctld[j]); if (t3.on) rs_add(&t3.ctl, "%s", ctld[j]); }
      off += 1 + J->nargs + nlv;
    }
    rs_add(&rs, "      static const RgFC fc_[%d] = {\n", d);
    for (j = 0; j < d; j++) {
      RInst *J = c->in[chain[j]], *N = j + 1 < d ? c->in[chain[j + 1]] : NULL;
      char hx[33];
      rg_hexof(J->g, hx);
      nlv = 0;
      for (r = 0; r < 257; r++) if (J->cur[r][0] && keepj[j][r]) nlv++;
      {
        /* a forwarding constructor's frame has its two-slot variable area: slot 0 holds `this` once the put_local_s0 has run, slot 1 is uninitialised once the local_uninit has: by the pc the generic body
           resumes at (static, not a run-time flag). QJS_AOT_REGION_NOWRAPVARS (a vkit knock-out build): the area is not built. */
        int rj_ = N ? N->par_pc_after : pc, nv_ = (J->nvar_ || J->vr) && getenv("QJS_AOT_REGION_NOWRAPVARS") == NULL ? J->g->var_count : 0;
        /* the slot (1-based, 0 none) the frame holds `this` in, and the slot it holds the uninitialised marker in, at the pc the generic body resumes at */
        int vt_ = nv_ && J->vt_slot_ && rj_ > J->wr_put_pc ? J->vt_slot_ : 0;
        int vu_ = nv_ && J->vu_slot_ && rj_ > J->wr_uninit_pc && !(vt_ && vt_ == J->vu_slot_) ? J->vu_slot_ : 0;
        if (e_nogeneric()) {
          /* the interpreter continues the level: a callee need not be in the unit */
          rs_add(&rs, "        { rg_cont_%s, %du, %du, %d, QJS_AOT_LIGHT_PREFIX_SLOTS + %d + Q2_FR_%s, %d, %d, %d, %d, %d, %d, %d, of_%d%s },\n", c->hex,
                 rj_, N ? N->par_call_pc : 0, N ? N->par_dst * Q2_RS : 0xffff, nv_, hx, nlv, J->nargs, J->par_kind == 1, J->g->pic_count > 0,
                 nv_, vt_, vu_, j, ctls[j]);
          if (t3.on) rs_add(&t3.fcs, "        { rg_cont_%s, %du, %du, %d, QJS_AOT_LIGHT_PREFIX_SLOTS + %d + Q2_FR_%s, %d, %d, %d, %d, %d, %d, %d, of_ + %d%s },\n", c->hex,
                 rj_, N ? N->par_call_pc : 0, N ? N->par_dst * Q2_RS : 0xffff, nv_, hx, nlv, J->nargs, J->par_kind == 1, J->g->pic_count > 0,
                 nv_, vt_, vu_, foffs_[j], ctls[j]);
        } else
        rs_add(&rs, "        { aot_g_%s, %du, %du, %d, QJS_AOT_LIGHT_PREFIX_SLOTS + %d + Q2_FR_%s, %d, %d, %d, %d, %d, %d, %d, of_%d%s },\n", hx,
               rj_, N ? N->par_call_pc : 0, N ? N->par_dst * Q2_RS : 0xffff, nv_, hx, nlv, J->nargs, J->par_kind == 1, J->g->pic_count > 0,
               nv_, vt_, vu_, j, ctls[j]);
      }
    }
    rs_add(&rs, "      };\n      rr_ = rg_chain_%s(ctx, f, fc_, cos_, dv_, %d);\n", c->hex, d);
    rs_add(&rs, "      if (__builtin_expect(JS_IsException(rr_), 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n");
    if (C1->par_kind == 1) rs_add(&rs, rg_skf(c) && getenv("QJS_AOT_REGION_NOSKFIXCTOR") == NULL ? "      JS_FreeValue(ctx, rr_); AOT_SET_B(ctx, fr, %d, SKFIX(rn_%d));\n" : "      JS_FreeValue(ctx, rr_); AOT_SET_B(ctx, fr, %d, rn_%d);\n", C1->par_dst * Q2_RS, C1->par_cons);   /* a stack object was migrated above: the frame gets the heap object, not the stale stack pointer */
    else rs_add(&rs, "      if (JS_VALUE_HAS_REF_COUNT(rr_)) qjs_aot_set_reg_p(ctx, fr, %d, rr_); else AOT_SET_B(ctx, fr, %d, rr_);\n", C1->par_dst * Q2_RS, C1->par_dst * Q2_RS);
    rs_add(&rs, "    }\n");
  }
  while (npm > 0) { npm--; memcpy(pmsave[npm].I->cur[pmsave[npm].reg], pmsave[npm].old, 40); }
  /* the stub of a pc is shared by the exits whose frame state is the same (several IR instructions can come from one bytecode op) */
  for (cp = rt.p ? rt.p : ""; *cp; cp++) h = (h ^ (unsigned char)*cp) * 1099511628211ull;
  for (cp = rs.p ? rs.p : ""; *cp; cp++) h = (h ^ (unsigned char)*cp) * 1099511628211ull;
  cen_ok = 1;
  if (d > 0) for (j = 0; j < d; j++) if (c->in[chain[j]]->ieff) cen_ok = 0;
  cen_ep = d > 0 && cen_ok ? I0->eff : c->in[ii]->eff;
  h = (h ^ (unsigned)rpc) * 1099511628211ull;
  for (i = 0; i < c->nxit; i++) {
    x = &c->xit[i];
    if (getenv("QJS_AOT_REGION_STRETCHBOUND") != NULL && x->cep == cen_ep && x->cii == ii && x->d == d && cen_ep != 0) {
      /* a measurement of the generated unit's size only: the exits of a stretch share the first one's stub (not a runnable region) */
      free(rt.p);
      free(rs.p);
      return i;
    }
    if (x->h != h || x->rpc != rpc || x->d != d) continue;
    if (strcmp(x->root, rt.p ? rt.p : "") != 0 || strcmp(x->rest, rs.p ? rs.p : "") != 0) continue;
    free(rt.p);
    free(rs.p);
    t3_free(&t3);
    rg_cen_rec(c, i, cen_ep, d, cen_ok);
    return i;
  }
  if (c->nxit >= RG_MAXX) { c->bad = 1; free(rt.p); free(rs.p); return 0; }
  if (c->nxit >= c->xitcap) {
    c->xitcap = c->xitcap ? c->xitcap * 2 : 256;
    c->xit = realloc(c->xit, (size_t)c->xitcap * sizeof(RXit));
    if (c->xit == NULL) abort();
  }
  x = &c->xit[c->nxit];
  x->pc = pc;
  x->d = d;
  x->rpc = rpc;
  x->cep = cen_ep;
  x->cii = ii;
  x->h = h;
  x->root = rt.p ? rt.p : strdup("");
  x->rest = rs.p ? rs.p : strdup("");
  x->t3 = NULL; x->t3pre = NULL; x->nofpc = d ? C1->par_read_pc : 0;
  x->raw = NULL; x->poison = 0;
  if (t3.on && !t3.bad && (d > 0 || t3.nst >= rg_t3_min())) {
    RStr o = {0};
    x->t3pre = rt.p != NULL && t3pre > 0 ? strndup(rt.p, t3pre) : NULL;
    rs_add(&o, "    { static const uint16_t of_[] = { %s };\n", t3.offs.p ? t3.offs.p : "0");
    if (d > 0 && t3.ctl.p) rs_add(&o, "%s", t3.ctl.p);
    if (d > 0) rs_add(&o, "      static const RgFC fc_[%d] = {\n%s      };\n", d, t3.fcs.p ? t3.fcs.p : "");
    rs_add(&o, "      static const RgX3 x_ = { %d, %d, %d, %d, %du, %d, %s, of_ };\n", t3.nroot, d, d && C1->par_kind == 1, d ? C1->par_dst * Q2_RS : 0, d ? C1->par_call_pc : 0, total, d ? "fc_" : "NULL");
    {
      int nv_ = rg_emit_arr_stores(&o, "rg_xv_", t3.vals.p ? t3.vals.p : "JS_UNDEFINED");
      if (nv_ > c->t3maxv) c->t3maxv = nv_;
      if (d > 0) {
        int nc_ = rg_emit_arr_stores(&o, "rg_xc_", t3.cos.p ? t3.cos.p : "NULL");
        if (nc_ > c->t3maxc) c->t3maxc = nc_;
      }
    }
    rs_add(&o, "      int s_ = rg_t3b_%s(ctx, f, fr, &x_, rg_xv_, %s);\n", c->hex, d > 0 ? "rg_xc_" : "NULL");
    rs_add(&o, "      if (__builtin_expect(s_ != 0, 0)) { RG_FREE_OWNED(); if (s_ == 1) E_RET_G(%s, %d); return JS_EXCEPTION; } }\n", c->hex, x->nofpc);
    x->t3 = o.p;
    c->t3used = 1;
  }
  t3_free(&t3);
  rg_cen_rec(c, c->nxit, cen_ep, d, cen_ok);
  return c->nxit++;
}

/* The stretch rule: a guard that fails before the op it belongs to has taken any effect resumes at the start of its stretch, the state taken there, so the stretch's guards share one stub
   and no value defined inside the stretch is named by an exit; the generic body re-executes the pure ops in between. A stretch starts at a block and after every op that is not
   shape-neutral (a store, an allocation, a throw, a call made out of line, an inlined call whose body had one of these). QJS_AOT_REGION_NOSTRETCH=1 turns it off; a guard after an effect op
   (the facts test after a call) names its own pc through rg_xit_x. QJS_AOT_REGION_STRETCHKNOCK=1 (a knock-out build for the test) takes calls made out of line for pure. */
static int rg_stretch_on(void) {
  static int off = -1;
  if (off < 0) off = getenv("QJS_AOT_REGION_NOSTRETCH") != NULL;
  return !off;
}
static int rg_stretch_knock(void) {
  static int k = -1;
  if (k < 0) k = getenv("QJS_AOT_REGION_STRETCHKNOCK") != NULL;
  return k;
}
static void rg_mark_eff(RCtx *c, int ii) {
  if (rg_stretch_knock()) return;
  c->in[ii]->prev_eff = 1;
  c->in[ii]->ieff = 1;
}
static int rg_xit(RCtx *c, int ii, int pc) {
  if (c->in[ii]->cbk) return rg_cbk_xit(c, ii);
  if (c->xelig && rg_stretch_on() && c->in[ii]->snap >= 0) return c->in[ii]->snap;
  return rg_xit_x(c, ii, pc);
}

/* An exit inside the callback of an array builtin's loop continues the builtin in the engine from the element being run (the code at cbs_N, in the loop's block). An exit after the callback has stored to a captured variable cannot be taken: it is poisoned, and a region that jumps to it is not built. */
static int rg_cbk_xit(RCtx *c, int ii) {
  RInst *I = c->in[ii];
  int bi = I->cbk - 1, poison = I->cbeff, *slot = poison ? &c->cb[bi].poison : &c->cb[bi].stub;
  RXit *x;
  char b[48];
  if (*slot > 0) return *slot - 1;
  if (c->nxit >= RG_MAXX) { c->bad = 1; return 0; }
  if (c->nxit >= c->xitcap) {
    c->xitcap = c->xitcap ? c->xitcap * 2 : 256;
    c->xit = realloc(c->xit, (size_t)c->xitcap * sizeof(RXit));
    if (c->xit == NULL) abort();
  }
  x = &c->xit[c->nxit];
  memset(x, 0, sizeof(*x));
  x->pc = c->cb[bi].pc; x->rpc = c->cb[bi].pc; x->cii = ii;
  x->h = 0x9e3779b97f4a7c15ull * (unsigned long long)(c->nxit + 1);
  x->root = strdup(""); x->rest = strdup("");
  snprintf(b, sizeof(b), "    goto cbs_%d;\n", bi);
  x->raw = strdup(b);
  x->poison = poison;
  *slot = c->nxit + 1;
  return c->nxit++;
}

/* In a stats build every exit source gets its own label, counted at the stub, so an exit can be traced to the instruction that took it. */
static const char *rg_xlabel(RCtx *c, int xi, int pc, const char *what, char *buf, size_t cap) {
  if (getenv("QJS_AOT_FASTSTATS") == NULL || c->nsite >= 4096) { snprintf(buf, cap, "rx_%d", xi); return buf; }
  c->site[c->nsite].xi = xi;
  snprintf(c->site[c->nsite].what, sizeof(c->site[0].what), "pc %d %s", pc, what);
  snprintf(buf, cap, "rgs_%d", c->nsite);
  c->nsite++;
  return buf;
}

/* The C test "the shape SH is arm t's": the class's base shape, or (a class that gains fields late) any shape of its table. NULL arm shapes (unbound arms) match nothing. */
static void rg_arm_eq(RCtx *c, int gi, int t, const char *sh, char *buf, size_t cap) {
  const RGuard *G = &c->gd[gi];
  int kk = G->kcls[t];
  if (G->pmeth) { snprintf(buf, cap, "rg_pmq_%s_%d(ctx, %s) == %d", c->hex, gi, sh, t); return; }
  if (!G->crecv && kk >= 0 && kk < c->ncls && c->cls[kk].nsh > 1)
    snprintf(buf, cap, "(%s == rk_sa_%s_%d[%d] || (rk_sa_%s_%d[%d] != NULL && rg_inx_%s(rk_sx_%s[%d], %d, %s)))", sh, c->hex, gi, t, c->hex, gi, t, c->hex, c->hex, kk, c->cls[kk].nsh, sh);
  else
    snprintf(buf, cap, "%s == rk_sa_%s_%d[%d]", sh, c->hex, gi, t);
}
typedef struct RWalk {
  char (*cur)[40];        /* the root's current value per register (as C text), NULL inside an inlined instance */
  int root_pc;            /* the root pc exits resume at (the call pair being expanded), -1 at root level */
} RWalk;

static int rg_getter_site(const RInst *I, const Q2Insn *in, const char *name);
static int rg_chain_getter(const RInst *I, const Q2Insn *in, const char *name, int link);
static int rg_getter_pure(const RInst *I, const Q2Insn *in);
static int rg_getter_read(RCtx *c, int ii, const Q2Insn *in, const char *name, Q2ValueId recv, Q2ValueId def, char (*rootcur)[40], const Q2Func *root);
static int rg_has_brand(const RCtx *c);
static int rg_walk_inst_(RCtx *c, int ii, char (*rootcur)[40], const Q2Func *root);
/* Walk an instance; the effects its body took end the caller's stretch (unless the body took none), and the caller's guard rule is back as it was. */
static int rg_walk_inst(RCtx *c, int ii, char (*rootcur)[40], const Q2Func *root) {
  int saved = c->xelig, ok = rg_walk_inst_(c, ii, rootcur, root);
  c->xelig = saved;
  if (!ok && ii > 0 && !g_fcut_mark && !g_cut_retry && rg_trust_on() && rg_failcut_on() && c->in[ii]->g != NULL && !c->in[ii]->ool && g_ncut < 1000 && !rg_cut_has(rg_fncut_key(c->in[ii]->g))) {
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "failcut: root %.8s inst %d (%s) out of line: %s\n", c->hex, ii, c->in[ii]->g->name[0] ? c->in[ii]->g->name : "<anon>", c->why);
    g_cut[g_ncut++] = rg_fncut_key(c->in[ii]->g);
    g_cut_retry = 1;
    g_fcut_mark = 1;
  }
  if (ii > 0 && c->in[ii]->ieff && c->in[ii]->par >= 0 && c->emit && !rg_stretch_knock()) { c->in[c->in[ii]->par]->prev_eff = 1; c->in[c->in[ii]->par]->ieff = 1; }
  return ok;
}
void qjs_aot_region_dep(const char root_hex[33], const char callee_hex[33]);
int qjs_aot_pool_num(const JSAotGenFunc *g, uint32_t idx, double *out);
int qjs_aot_pool_tag(const JSAotGenFunc *g, uint32_t idx);

/* Whether the instruction lies where the profile never executed it: what the region cannot do there becomes an exit to the generic body at that pc, taken before any effect
   of the instruction (QJS_AOT_REGION_NOCOLD turns it off). */
unsigned long long qjs_aot_prof_entries(const uint8_t dg[16]);
static int rg_cold(const RInst *I, const Q2Insn *in) {
  static int off = -1;
  if (off < 0) off = getenv("QJS_AOT_REGION_NOCOLD") != NULL;
  /* a function the profiled run never entered (a base method every receiver overrides) is cold everywhere */
  return !off && I->g != NULL && (qjs_aot_prof_unexecuted(I->g->digest, in->pc) || qjs_aot_prof_entries(I->g->digest) == 0);
}

/* The index of a requirement in the combined list a guard verifies for target t: the common ones, then the target's own. */
static int rg_qidx(const RGuard *G, int t, const char *name) {
  int i;
  for (i = 0; i < G->ncommon; i++) if (strcmp(G->common[i].name, name) == 0) return i;
  for (i = 0; i < G->nreq[t]; i++) if (strcmp(G->req[t][i].name, name) == 0) return G->ncommon + i;
  return -1;
}

/* Find (or learn) the entry of `val`'s shape in guard gi: leaves `gix_<gi>`, the entry index, in scope; leaves the region through `xl` when the value is not an
   object the guard can verify. */
static void rg_lookup(RCtx *c, int gi, const char *val, const char *xl, const char *ind) {
  FILE *o = c->o;
  const char *h = c->hex;
  fprintf(o, "%sint gix_%d;\n", ind, gi);
  fprintf(o, "%sif (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", ind, val, xl);
  fprintf(o, "%s{ const void *sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n", ind, val);
  fprintf(o, "%s  if (rg_sh_%s_%d[0] == sh_) gix_%d = 0;\n", ind, h, gi, gi);
  fprintf(o, "%s  else if (rg_sh_%s_%d[1] == sh_) gix_%d = 1;\n", ind, h, gi, gi);
  fprintf(o, "%s  else if (rg_sh_%s_%d[2] == sh_) gix_%d = 2;\n", ind, h, gi, gi);
  fprintf(o, "%s  else if (rg_sh_%s_%d[3] == sh_) gix_%d = 3;\n", ind, h, gi, gi);
  fprintf(o, "%s  else { gix_%d = rg_learn_%s_%d(ctx, %s); if (gix_%d < 0) goto %s; } }\n", ind, gi, h, gi, val, gi, xl);
}


/* TRUST mode (the default; QJS_AOT_REGION_TRUST=0 turns it off): a field the bundle places at one position in every receiver it knows is read at that constant offset,
   with no shape load and no table; a call with one resolved target is expanded with no dispatch. Soundness is the facts' (R1), not a per-access check. */
static int g_rg_plain; /* the last trusted field holds only values that are not reference counted */
static unsigned g_rg_cls; /* ... and the whole-program kinds of the last trusted field (bundle.c K_*): F64 stores narrow into a field that may be claimed an int */
static int rg_atom_n(const Q2Insn *in, int which, char *out, size_t cap);

/* F21: where a receiver of a trusted fixed-slot access comes from. A trusted access reads a header and a slot with no tag or shape test, so the receiver must be an object of the
   class the access assumes. 1: it is (made by this region, a field the claims cover, the dispatch's `this`, or a root `this`, which the entry takes as an object). 2: it is the root
   argument *arg, which the entry tests once. 0: nothing proves it (a call result, an element, a merge of values, an argument of a caller that does not prove it). */
static char g_ro_why[40];
/* the receiver tests are off for the vkit knock-outs: QJS_AOT_REGION_NOF21GUARD=1, and QJS_AOT_FACTS_OFF=layout (the tests guard the same assumption as the layout fact, an instance of the class shape) */
static int rg_f21_off(void) { const char *fo = getenv("QJS_AOT_FACTS_OFF"); return getenv("QJS_AOT_REGION_NOF21GUARD") != NULL || getenv("QJS_AOT_REGION_NOLAYOUTDEP") != NULL || (fo != NULL && strstr(fo, "layout") != NULL); }
static int g_rg_chk;          /* the access just trusted has a receiver nothing proves: the emitter tests it first (rg_recv_guard) */
static int g_rg_chk_nc;       /* ... and the test is made at every access (the class has no layout that keeps the shape) */
static int g_rg_priv, g_rg_priv_slot, g_rg_priv_wr;
static char g_rg_priv_sym[200];  /* the receiver test also checks the private symbol's atom at a fixed shape slot */
static unsigned g_rg_chk_km;  /* ... against the shapes of these classes (a bit per class-table index), any object when 0 */
static int rg_recv_origin(RCtx *c, const RInst *I, Q2ValueId v, unsigned *amask, int depth) {
  int guard, di, s0;
  const Q2Insn *d = NULL;
  if (depth > 16) { snprintf(g_ro_why, sizeof(g_ro_why), "too deep"); return 0; }
  for (guard = 0; guard < 64; guard++) {
    if ((int32_t)v < 0 || (int32_t)v >= I->q.nvalues) return 0;
    di = I->q.values[v].insn;
    if (di < 0 || di >= I->q.ninsns) break;
    d = &I->q.insns[di];
    if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1) { v = d->use[0]; continue; }
    break;
  }
  if (di < 0 || di >= I->q.ninsns) { snprintf(g_ro_why, sizeof(g_ro_why), "block parameter"); return 0; }
  switch (d->rop) {
    case ROP_load_this: return 1;
    case ROP_get_this_field: case ROP_get_this_field2:
      if (d->ndef >= 2 && d->def[1] == v) return 1;   /* the copy of `this` */
      snprintf(g_ro_why, sizeof(g_ro_why), "field value");
      return 0;
    case ROP_construct: case ROP_new_object: case ROP_object_template: case ROP_array_from: case ROP_array_const: return 1;
    case ROP_get_field2: case ROP_get_field2_own:
      if (d->ndef >= 2 && d->def[1] == v && d->nuse >= 1) return rg_recv_origin(c, I, d->use[0], amask, depth + 1);
      snprintf(g_ro_why, sizeof(g_ro_why), "field value");
      return 0;
    case ROP_get_field: case ROP_get_field_own: case ROP_get_field_chain: case ROP_get_field_chain_own:
      snprintf(g_ro_why, sizeof(g_ro_why), "field value");
      return 0;
    case ROP_get_element: snprintf(g_ro_why, sizeof(g_ro_why), "array element"); return 0;
    case ROP_get_global: snprintf(g_ro_why, sizeof(g_ro_why), "global value"); return 0;
    case ROP_call: case ROP_call_method: snprintf(g_ro_why, sizeof(g_ro_why), "call result"); return 0;
    case ROP_get_arg: case ROP_get_arg2: {
      char *e;
      long ci, vid;
      s0 = d->narg > 1 ? (int)d->arg[1].val : 0;
      if (d->rop == ROP_get_arg2 && d->ndef >= 2 && d->def[1] == v && d->narg > 3) s0 = (int)d->arg[3].val;
      if (s0 < 0 || s0 > 7) return 0;
      if (I->id == 0) {
        int k;
        for (k = 0; k < I->q.ninsns; k++) {
          int rp = I->q.insns[k].rop;
          if (rp == ROP_put_arg || rp == ROP_put_arg_xfer || rp == ROP_apply_arguments) { snprintf(g_ro_why, sizeof(g_ro_why), "assigned argument"); return 0; }   /* the entry value is not the value at the access */
        }
        *amask |= 1u << s0;
        return 2;
      }
      if (s0 >= I->nargs || I->arg[s0][0] != 'r') { snprintf(g_ro_why, sizeof(g_ro_why), "missing argument"); return 0; }
      ci = strtol(I->arg[s0] + 1, &e, 10);
      if (e == I->arg[s0] + 1 || e[0] != '_' || e[1] != 'v') return 0;
      vid = strtol(e + 2, &e, 10);
      if (*e != 0 || ci < 0 || ci >= c->nin || c->in[ci] == I) return 0;
      return rg_recv_origin(c, c->in[ci], (Q2ValueId)vid, amask, depth + 1);
    }
    default: e_rop_name(d->rop, g_ro_why, sizeof(g_ro_why)); return 0;
  }
}
/* Whether the unit has a layout for class K, so that reads at fixed slots can depend on it; marks K when it has none. The engine keys a private field by the class's symbol, which no unit layout carries. */
static int rg_cls_layout(RCls *K) {
  int j, priv = 0;
  if (K->nolay) return 0;
  if (K->nn <= 0) return 1;
  for (j = 0; j < K->nn; j++) if (K->names[j][0] == '#') priv = 1;
  if (priv || !region_layout_for(K->names, K->nn)) {
    K->nolay = 1;
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: class %s (%d fields: %s ...) has no layout: private %d\n", K->ctor, K->nn, K->names[0], priv);
    return 0;
  }
  return 1;
}
static int rg_trust_field_n0(const RInst *I, const Q2Insn *in, int write, const char *name, char *buf, size_t cap) {
  int slot, add = 0;
  unsigned cls = 0;
  int org = 1;
  unsigned oam = 0, km = 0;
  g_rg_chk = 0; g_rg_chk_nc = 0; g_rg_priv = 0;
  if (qjsaot_region_mode() != 2) return 0;
  if (I->cls1 > 0) {
    char nm_[48];
    int is_this = in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2 || in->rop == ROP_get_local_field_0 || (in->nuse >= 1 && rg_is_this(&I->q, in->use[0]));
    char n2_[48];
    /* a chain's second read is on the first read's result, not on `this` */
    if (is_this && name != NULL && (in->rop == ROP_get_field_chain || in->rop == ROP_get_field_chain_own) && rg_atom_n(in, 1, n2_, sizeof(n2_)) && strcmp(n2_, name) == 0) {
      char n1_[48];
      if (!rg_atom_n(in, 0, n1_, sizeof(n1_)) || strcmp(n1_, name) != 0) is_this = 0;
    }
    if (is_this && name == NULL) { if (!rg_atom(in, nm_, sizeof(nm_))) return 0; name = nm_; }
    if (is_this && !(I->id == 0 && I->kcls == 0 && g_rgc != NULL && !rg_f21_off())) {
      if (!qjs_aot_bundle_site_field(I->cls1 - 1, name, &slot, &cls)) { if (getenv("QJS_AOT_REGION_WHY")) { char hx_[33]; rg_hexof(I->g, hx_); fprintf(stderr, "why: %s %s pc %d rop %d this.%s: not a field of class site %d\n", hx_, I->g->name, in->pc, in->rop, name, I->cls1 - 1); } return 0; }
      snprintf(buf, cap, "%du * QJS_AOT_SIZEOF_JSPROPERTY", slot);
      g_rg_plain = qjs_aot_bundle_cls_plain(cls);
      g_rg_cls = cls;
      return 1;
    }
  }
  if (!qjs_aot_bundle_field_named(I->g, in->pc, write, name, &slot, &cls, &add) || add) {
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: %s pc %d .%s: no single position (add=%d)\n", I->g->name, in->pc, name ? name : "?", add);
    return 0;
  }
  if (g_rgc != NULL && !rg_f21_off() && in->nuse >= 1) {
    /* the access reads a header and a slot with no test: the receiver has to be proven an object of the assumed class (see rg_recv_origin) */
    Q2ValueId rv = in->use[0];
    int chain2 = 0;
    char n2_[48], n1_[48];
    if ((in->rop == ROP_get_field_chain || in->rop == ROP_get_field_chain_own) && name != NULL && rg_atom_n(in, 1, n2_, sizeof(n2_)) && strcmp(n2_, name) == 0 && rg_atom_n(in, 0, n1_, sizeof(n1_)) && strcmp(n1_, name) != 0) chain2 = 1;
    if (chain2) org = 0;   /* the receiver of the second read is the first read's value */
    else { g_ro_why[0] = 0; org = rg_recv_origin(g_rgc, I, rv, &oam, 0); }
    /* the root's `this` is whatever the caller passed: its shape is tested once at the entry (argument slot 8) unless the entry already compares it (kcls) */
    if (org == 1 && I->id == 0 && I->kcls == 0 && rg_is_this(&I->q, rv)) { org = 2; oam |= 1u << 8; }
    if (org == 0) {
      /* nothing proves the receiver: the access stays trusted (a fixed slot) behind a test of the receiver made where the access is emitted */
      if (!g_rgc->emit) {
        g_rgc->ra_flag++;
        if (getenv("QJS_AOT_REGION_DOMCHECK") != NULL) fprintf(stderr, "domcheck: %s pc %d .%s: the receiver (%s) is not proven an object of the assumed class; it is tested at the access\n", I->g->name ? I->g->name : "?", in->pc, name ? name : "?", g_ro_why[0] ? g_ro_why : "field of unproven kind");
      }
      g_rg_chk = 1;
    }
  }
  if (g_rgc != NULL && !rg_f21_off() && org == 1 && I->id == 0 && I->kcls == 0 && (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2)) { org = 2; oam |= 1u << 8; }
  if (g_rgc != NULL) {
    /* the read is at a fixed slot with no check: every class that can reach it is in the class table, whose layouts the word depends on (an instance that
       leaves its class shape breaks the word before the next entry) */
    QjsAotRecvClass cl[32];
    int nr = qjs_aot_bundle_receivers(I->g, in->pc, write ? 1 : 0, cl, 32), u, nolay_ = 0;
    if (nr <= 0) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: %s pc %d .%s: receivers unproven (%d)\n", I->g->name, in->pc, name ? name : "?", nr); return 0; }
    for (u = 0; u < nr; u++) {
      int k = rg_cls_ok(g_rgc, &cl[u]) ? rg_cls_add(g_rgc, cl[u].site, rg_clctor(g_rgc, &cl[u]), cl[u].nfields, 0)
            : (!cl[u].one_shape && rg_clctor(g_rgc, &cl[u])[0] && cl[u].nfields >= 0 && cl[u].nfields <= 32 && qjs_aot_mshape_on()) ? rg_cls_add(g_rgc, cl[u].site, rg_clctor(g_rgc, &cl[u]), cl[u].nfields, 1) : -1;
      if (k < 0) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: %s pc %d .%s: class %s not bindable (one_shape %d ctor '%s' nf %d)\n", I->g->name, in->pc, name ? name : "?", cl[u].label, cl[u].one_shape, rg_clctor(g_rgc, &cl[u]), cl[u].nfields); return 0; }
      if (!rg_cls_ok(g_rgc, &cl[u]) && g_rgc->cls[k].nsh <= 1) return 0;   /* bound for the per-site dispatch only (T13): its fields have no fixed slot */
      if (g_rgc->cls[k].nsh > 1) {
        /* a fixed-slot access to an object of a class with several shapes needs a shape test (the class has no layout the word could depend on): the shape join is the integrator's (E3) */
        if (getenv("QJS_AOT_REGION_MSHAPE_INITONLY") == NULL) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: %s pc %d .%s: class %s has %d shapes; a fixed-slot access needs the shape join\n", I->g->name, in->pc, name ? name : "?", cl[u].label, g_rgc->cls[k].nsh); return 0; }
        continue;   /* test knob: bind the tables, access the base fields unguarded (UNSOUND for a base field that is deleted or reordered) */
      }
      /* a class with no contracted layout in the unit (its field list is a prefix of another class's, or no layout was profiled): nothing keeps its instances in the class shape, so the
         access tests the receiver's shape itself, every time, and the word depends on no layout */
      rg_cls_layout(&g_rgc->cls[k]);
      if (g_rgc->cls[k].nolay) nolay_ = 1; else g_rgc->cls[k].need_layout = 1;
      km |= k < 32 ? 1u << k : 0;
    }
    if (nolay_) { org = 0; oam = 0; g_rg_chk = 1; g_rg_chk_nc = 1; }
  }
  if (g_rg_chk) g_rg_chk_km = km;
  if (org == 2 && oam != 0) {
    /* the receiver comes from root arguments (directly, or through merges, expanded calls and inlined parameters): the entry tests each one (an object, of one of the classes assumed here) */
    int oa_;
    for (oa_ = 0; oa_ < 9; oa_++) if ((oam >> oa_) & 1u) {
      g_rgc->ra_mask |= 1u << oa_;
      if (km != 0) g_rgc->ra_cls[oa_] |= km; else g_rgc->ra_any[oa_] = 1;
    }
  }
  snprintf(buf, cap, "%du * QJS_AOT_SIZEOF_JSPROPERTY", slot);
  g_rg_plain = qjs_aot_bundle_cls_plain(cls);
  g_rg_cls = cls;
  return 1;
}
/* A private-name access whose receivers the bundle does not prove: the field's position in the objects that have it (the construction walk's add index) is a
   fixed slot, and the access tests the receiver's own shape at that slot for the private symbol's atom (rg_recv_guard), so the position is only a guess that
   the test confirms. The field's kinds are unknown (a store through an unproven receiver is not in the bundle's claim), so a read is counted and a store
   is checked. */
static int rg_trust_field_n(const RInst *I, const Q2Insn *in, int write, const char *name, char *buf, size_t cap) {
  int ps_;
  if (rg_trust_field_n0(I, in, write, name, buf, cap)) return 1;
  if ((in->rop != ROP_get_private && in->rop != ROP_put_private) || in->nuse < 3 || qjsaot_region_mode() != 2 || getenv("QJS_AOT_REGION_PRIVSLOT") != NULL) return 0;
  if (!qjs_aot_bundle_private_slot(I->g, in->pc, &ps_)) return 0;
  {
    /* the private symbol is read from its closure cell, as the keyed access's name operand is not materialised in the region */
    const Q2Func *q_ = &I->q;
    int kv_ = rg_base(q_, in->use[2]), di_ = kv_ >= 0 && kv_ < q_->nvalues ? q_->values[kv_].insn : -1;
    const Q2Insn *kd_ = di_ >= 0 && di_ < q_->ninsns ? &q_->insns[di_] : NULL;
    int root_ = I->id == 0;
    if (kd_ == NULL || kd_->rop != ROP_get_var_ref || kd_->narg < 2 || I->cbk || (!root_ && I->co[0] == 0)) return 0;
    if (root_) snprintf(g_rg_priv_sym, sizeof(g_rg_priv_sym), "q2_vref_get(*(JSObject **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_FUNC), %d)", (int)kd_->arg[1].val);
    else snprintf(g_rg_priv_sym, sizeof(g_rg_priv_sym), "q2_vref_get((JSObject *)(%s), %d)", I->co, (int)kd_->arg[1].val);
  }
  snprintf(buf, cap, "%du * QJS_AOT_SIZEOF_JSPROPERTY", ps_);
  g_rg_plain = 0;
  g_rg_cls = QJS_AOT_KCLS_UNK;
  g_rg_chk = 1; g_rg_chk_nc = 1; g_rg_chk_km = 0;
  g_rg_priv = 1; g_rg_priv_slot = ps_; g_rg_priv_wr = write;
  return 1;
}
static int rg_trust_field(const RInst *I, const Q2Insn *in, int write, char *buf, size_t cap) { return rg_trust_field_n(I, in, write, NULL, buf, cap); }
/* F21: the test of a receiver nothing proves, emitted before the first trusted access on it in a stretch: an object, and of one of the classes the access assumes. */
static int rg_dominates(RInst *I, int a, int b) {
  Q2Func *fn = &I->q;
  int i, ch;
  if (a == b) return 1;
  if (a < 0 || b < 0 || a >= fn->nblocks || b >= fn->nblocks || fn->rpo == NULL || fn->rpo_pos == NULL) return 0;
  if (I->idom == NULL) {
    I->idom = malloc((size_t)fn->nblocks * sizeof(int));
    if (I->idom == NULL) abort();
    for (i = 0; i < fn->nblocks; i++) I->idom[i] = -1;
    if (fn->nrpo > 0) I->idom[fn->rpo[0]] = fn->rpo[0];
    do {
      ch = 0;
      for (i = 1; i < fn->nrpo; i++) {
        int bb = fn->rpo[i], nd = -1, k;
        if (fn->blocks[bb].resume) continue;
        for (k = 0; k < fn->blocks[bb].npreds; k++) {
          int pr = fn->blocks[bb].preds[k], x, y;
          if (pr < 0 || pr >= fn->nblocks || fn->rpo_pos[pr] < 0 || I->idom[pr] < 0) continue;
          if (nd < 0) { nd = pr; continue; }
          x = pr; y = nd;
          while (x != y) {
            while (fn->rpo_pos[x] > fn->rpo_pos[y]) { x = I->idom[x]; if (x < 0) break; }
            if (x < 0) break;
            while (fn->rpo_pos[y] > fn->rpo_pos[x]) { y = I->idom[y]; if (y < 0) break; }
            if (y < 0) { x = -1; break; }
          }
          nd = x;
          if (nd < 0) break;
        }
        if (nd >= 0 && I->idom[bb] != nd) { I->idom[bb] = nd; ch = 1; }
      }
    } while (ch);
  }
  for (i = 0; b != a && i < fn->nblocks; i++) { b = I->idom[b]; if (b < 0 || I->idom[b] == b) return b == a; }
  return b == a;
}
int qjs_aot_prof_callees(const uint8_t dg[16], int pc, int *n, char hex[4][33], int kind[4], unsigned long long hits[4]);
int qjs_aot_prof_callees(const uint8_t dg[16], int pc, int *n, char hex[4][33], int kind[4], unsigned long long hits[4]);
int qjs_aot_unit_has(const char hex[33]);
/* The one function the profile saw called at `in` of `I`, for a call the analysis does not resolve and whose callee is a value read at run time (a closure variable, a local):
   the emitted call or copy tests that the value is that function. 0 when the profile saw another callee, or the unit lacks it. */
static int rg_prof_target(RInst *I, const Q2Insn *in, const JSAotGenFunc **out) {
  char hx[4][33], pth[4][40];
  int kd[4], n = 0, pn = 0;
  unsigned long long hits[4];
  if (getenv("QJS_AOT_REGION_NOPROFCALL") != NULL || in->nuse < 1 || rg_cpath(&I->q, (int)rg_base(&I->q, in->use[0]), pth, &pn)) return 0;
  return qjs_aot_prof_callees(I->g->digest, in->next, &n, hx, kd, hits) && n == 1 && kd[0] == 1 && qjs_aot_unit_has(hx[0]) && (out[0] = qjs_aot_unit_func(hx[0])) != NULL;
}
/* Whether every path through the constructor of `K` that reaches a return passes the block being walked in `I` (the constructor's own instance, or one it calls on the
   object): such stores, met in this order, are made in this order on every path. */
static int rg_every_path(RCtx *c, const RCons *K, RInst *I) {
  int d, i;
  for (d = 0; d < 16; d++) {
    const Q2Func *fn = &I->q;
    for (i = 0; i < fn->nrpo; i++) {
      const Q2Block *B = &fn->blocks[fn->rpo[i]];
      if (B->ninsns < 1) return 0;
      if (fn->insns[B->first_insn + B->ninsns - 1].rop != ROP_return && fn->insns[B->first_insn + B->ninsns - 1].rop != ROP_return_undefined) continue;
      if (!rg_dominates(I, I->curb, fn->rpo[i])) return 0;
    }
    if (I->par < 0 || I->par == K->inst) return I->par == K->inst;
    I = c->in[I->par];
  }
  return 0;
}
/* Whether an instruction leaves every object's shape as it was: it only computes on values, reads a local or a plain stored slot, or stores into a slot that already exists. A field access is judged by
   its emitter (it confirms through rg_verify); everything else (a call, an add or delete of a property, a generic read that may run a getter) is not. */
static int rg_shape_stable(int rop) {
  switch (rop) {
    case ROP_load_undefined: case ROP_load_null: case ROP_load_true: case ROP_load_false: case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32: case ROP_load_this:
    case ROP_move: case ROP_move_s: case ROP_move_xfer: case ROP_get_arg: case ROP_get_arg2:
    case ROP_get_local_s0: case ROP_get_local_s1: case ROP_get_local_s2: case ROP_get_local_s3:
    case ROP_put_local_s0: case ROP_put_local_s1: case ROP_put_local_s2: case ROP_put_local_s3:
    case ROP_put_local_xfer_s0: case ROP_put_local_xfer_s1: case ROP_put_local_xfer_s2: case ROP_put_local_xfer_s3:
    case ROP_add: case ROP_sub: case ROP_mul: case ROP_div: case ROP_mod: case ROP_pow: case ROP_lt: case ROP_lte: case ROP_gt: case ROP_gte: case ROP_eq: case ROP_neq:
    case ROP_strict_eq: case ROP_strict_neq: case ROP_not: case ROP_inc: case ROP_dec: case ROP_neg: case ROP_unary: case ROP_binary_cpool: case ROP_shl: case ROP_shr: case ROP_sar:
    case ROP_to_numeric: case ROP_load_const: case ROP_to_propkey: case ROP_to_propkey2:
      return 1;
    default: return 0;
  }
}
static int rg_field_rop(int rop) {
  switch (rop) {
    case ROP_get_field: case ROP_get_field2: case ROP_get_field2_own: case ROP_get_field_chain: case ROP_get_field_chain_own: case ROP_get_field_own: case ROP_get_this_field:
    case ROP_get_this_field2: case ROP_get_local_field_0: case ROP_put_field: case ROP_put_field_xfer:
      return 1;
    default: return 0;
  }
}
/* A test already made on `val` in this block with no shape-changing instruction since (km is the test's kind: a class mask, or RG_CK_PROTO): 1 if it need not be made again, else 0 and it is recorded. */
#define RG_CK_PROTO 0xffffffffu
static int rg_ck2_seen(RCtx *c, const RInst *I, const char *val, unsigned km) {
  int i;
  if (getenv("QJS_AOT_REGION_NONCDEDUP") != NULL) return 0;
  for (i = 0; i < c->nck2; i++)
    if (c->ck2[i].inst == I->id && c->ck2[i].blk == I->curb && c->ck2[i].epoch == c->ck_epoch && c->ck2[i].km == km && strcmp(c->ck2[i].val, val) == 0) return 1;
  if (c->nck2 < 64) {
    i = c->nck2++;
    c->ck2[i].inst = I->id; c->ck2[i].blk = I->curb; c->ck2[i].epoch = c->ck_epoch; c->ck2[i].km = km; snprintf(c->ck2[i].val, sizeof(c->ck2[i].val), "%s", val);
  }
  return 0;
}
static void rg_recv_guard(RCtx *c, RInst *I, const char *val, const char *xl) {
  int i, k, first = 1;
  if (!g_rg_chk || !c->emit) return;
  if (!g_rg_chk_nc) for (i = 0; i < c->nck; i++) if (c->ck[i].inst == I->id && strcmp(c->ck[i].val, val) == 0 && rg_dominates(I, c->ck[i].blk, I->curb)) return;
  /* A class with no contracted layout keeps its shape test at every access, except that a second access to the same value in the same block, with nothing between that can add,
     delete or redefine a property (rg_shape_stable), sees the shape the first one tested. */
  if (g_rg_chk_nc && g_rg_chk_km != 0 && getenv("QJS_AOT_REGION_NONCDEDUP") == NULL)
    for (i = 0; i < c->nck2; i++)
      if (c->ck2[i].inst == I->id && c->ck2[i].blk == I->curb && c->ck2[i].epoch == c->ck_epoch && c->ck2[i].km == g_rg_chk_km && strcmp(c->ck2[i].val, val) == 0) return;
  fprintf(c->o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT", val);
  if (g_rg_chk_km != 0) {
    fprintf(c->o, " || (");
    for (k = 0; k < 32; k++) if ((g_rg_chk_km >> k) & 1u) { fprintf(c->o, "%s*(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE) != rk_s_%s[%d]", first ? "" : " && ", val, c->hex, k); first = 0; }
    fprintf(c->o, ")");
  }
  if (g_rg_priv) fprintf(c->o, " || !q2_priv_static(ctx, %s, %s, %d, %d)", val, g_rg_priv_sym, g_rg_priv_slot, g_rg_priv_wr);
  fprintf(c->o, ", 0)) goto %s;\n", xl);
  if (g_rg_chk_nc) {
    if (g_rg_chk_km != 0 && c->nck2 < 64) {
      i = c->nck2++;
      c->ck2[i].inst = I->id; c->ck2[i].blk = I->curb; c->ck2[i].epoch = c->ck_epoch; c->ck2[i].km = g_rg_chk_km; snprintf(c->ck2[i].val, sizeof(c->ck2[i].val), "%s", val);
    }
    goto done_;
  }
  i = c->nck < 96 ? c->nck++ : 0;
  c->ck[i].inst = I->id; c->ck[i].blk = I->curb; snprintf(c->ck[i].val, sizeof(c->ck[i].val), "%s", val);
 done_: ;
}
static void rg_verify(RCtx *c, RInst *I, const Q2Insn *in, int write, const char *val, const char *nm, const char *off, const char *xl) {
  rg_recv_guard(c, I, val, xl);
  c->ck_conf = 1;
  if (getenv("QJS_AOT_REGION_VERIFY") == NULL) return;
  fprintf(c->o, "        rg_vf_%s(ctx, %s, \"%s\", %s, %d, %d, \"%s\");\n", c->hex, val, nm, off, write, in->pc, I->g->name ? I->g->name : "?");
}
int qjsaot_region_mode(void) {
  static int mode = -1;
  if (mode < 0) {
    const char *r = getenv("QJS_AOT_REGION"), *t = getenv("QJS_AOT_REGION_TRUST");
    mode = (r != NULL && strcmp(r, "0") == 0) ? 0 : (t != NULL && strcmp(t, "0") == 0) ? 1 : 2;
  }
  return mode;
}

static int rg_trust_on(void) {
  return qjsaot_region_mode() == 2;
}

/* The value a chain of moves starts from. */
static int rg_base(const Q2Func *fn, Q2ValueId v) {
  int hop;
  for (hop = 0; hop < 8; hop++) {
    int di;
    const Q2Insn *d;
    if ((int32_t)v < 0 || (int32_t)v >= fn->nvalues) break;
    di = fn->values[v].insn;
    if (di < 0 || di >= fn->ninsns) break;
    d = &fn->insns[di];
    if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1) { v = d->use[0]; continue; }
    break;
  }
  return (int)v;
}

static int rg_val_prop_d(const Q2Func *fn, int v, int nonref, int depth) {
  int bv = rg_base(fn, (Q2ValueId)v), di;
  const Q2Insn *d;
  if (bv < 0 || bv >= fn->nvalues) return 0;
  di = fn->values[bv].insn;
  if (di >= 0 && di < fn->ninsns) {
    d = &fn->insns[di];
    switch (d->rop) {
      case ROP_load_true: case ROP_load_false:
      case ROP_not: case ROP_lt: case ROP_lte: case ROP_gt: case ROP_gte:
      case ROP_eq: case ROP_neq: case ROP_strict_eq: case ROP_strict_neq:
        return 1;
      case ROP_load_undefined: case ROP_load_null:
      case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32:
        return nonref;
      case ROP_unary:
        return d->sub == REG_UN_LNOT || d->sub == REG_UN_IS_UNDEFINED ||
               d->sub == REG_UN_IS_NULL || d->sub == REG_UN_IS_UNDEFINED_OR_NULL;
      case ROP_binary_imm_s: case ROP_binary_imm:
        if (d->narg >= 4 && d->arg[1].kind == 'b') {
          int sub_ = (int)d->arg[1].val;
          return sub_ == REG_BIN_LT || sub_ == REG_BIN_LTE || sub_ == REG_BIN_GT || sub_ == REG_BIN_GTE ||
                 sub_ == REG_BIN_EQ || sub_ == REG_BIN_NEQ || sub_ == REG_BIN_STRICT_EQ || sub_ == REG_BIN_STRICT_NEQ;
        }
        return 0;
      default:
        return 0;
    }
  }
  /* Follow a block parameter back through its incoming edge arguments. */
  if (depth < 3 && fn->values[bv].block >= 0 && fn->values[bv].block < fn->nblocks) {
    const Q2Block *B = &fn->blocks[fn->values[bv].block];
    int p, pi = -1, k, seen = 0;
    for (p = 0; p < B->nparams; p++) if ((int)B->param_val[p] == bv) { pi = p; break; }
    if (pi < 0 || B->npreds <= 0) return 0;
    for (k = 0; k < B->npreds; k++) {
      const Q2Block *P = &fn->blocks[B->preds[k]];
      int e;
      for (e = 0; e < P->nsucc; e++) {
        if (P->succ_block[e] != fn->values[bv].block) continue;
        if (P->edge_arg == NULL || P->edge_arg[e] == NULL || pi >= P->nedge_args[e]) return 0;
        if (!rg_val_prop_d(fn, (int)P->edge_arg[e][pi], nonref, depth + 1)) return 0;
        seen = 1;
      }
    }
    return seen;
  }
  return 0;
}

static int rg_val_is_bool(const Q2Func *fn, int v) { return rg_val_prop_d(fn, v, 0, 0); }
static int rg_val_is_nonref(const Q2Func *fn, int v) { return rg_val_prop_d(fn, v, 1, 0); }

/* TRUST: a read of `.name` whose receiver classes hold it at different slots (u.strength over the constraint classes): the receiver's shape is compared with
   the class shapes bound at init and the slot is that class's; a receiver of no listed class leaves. Returns 0 when the receivers are not all classes of the
   table that add the field unconditionally. */
static int rg_poly_field(RCtx *c, RInst *I, const Q2Insn *in, const char *name, const char *val, const char *dst, const char *xl) {
  QjsAotRecvClass cl[32];
  int nr = qjs_aot_bundle_receivers(I->g, in->pc, 0, cl, 32), u, slot[32], kk[32];
  unsigned cls;
  if (nr <= 0) return 0;
  for (u = 0; u < nr; u++) {
    if (!rg_cls_ok(c, &cl[u]) || !qjs_aot_bundle_site_field(cl[u].site, name, &slot[u], &cls)) return 0;
    kk[u] = rg_cls_add(c, cl[u].site, rg_clctor(c, &cl[u]), cl[u].nfields, 0);
    if (kk[u] < 0) return 0;
  }
  if (c->emit) {
    fprintf(c->o, "        { uint32_t off_; const void *sh_;\n          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", val, xl);
    fprintf(c->o, "          sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n          ", val);
    for (u = 0; u < nr; u++) fprintf(c->o, "if (sh_ == rk_s_%s[%d]) off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; else ", c->hex, kk[u], slot[u]);
    fprintf(c->o, "goto %s;\n          %s = *q2_slotp(%s, off_); }\n", xl, dst, val);
  }
  return 1;
}

/* ---- T13: the per-site profile-set dispatch -----------------------------------------------------------------------------------------------------------
   A field access whose receivers are objects of one class that gains fields late (several shapes, so no fixed slot) is a compare of the receiver's shape with the shapes the PROFILE SAW
   AT THAT SITE, hottest first, each arm reading at that shape's own slot; any other shape leaves (before any effect). The shapes are rebuilt at init from the class's prototype and the
   ordered field lists (qjs_aot_class_shape, held), so soundness is the shape's: an object whose shape IS the held shape has exactly those plain data properties in that order. A site the
   profile saturated (it keeps four shapes per site and counted more fills) or whose shapes do not all hold the field is refused (this access only). One test per object per straight-line
   stretch: the matched shape index is kept in rgd_N, reused until an op that may add or delete a field (or a block start) ends the stretch.
   QJS_AOT_REGION_NODISP=1 turns it off. */
typedef struct RDisp { int n, sh[4], slot[4]; unsigned cls; int dcp; int byname, bn_idx, bn_write; } RDisp;
static int rg_bna_add(RCtx *c, const char *name) {
  int i;
  if (name == NULL || strlen(name) >= 40) return -1;
  for (i = 0; i < c->nbna; i++) if (strcmp(c->bna[i], name) == 0) return i;
  if (c->nbna >= 64) return -1;
  snprintf(c->bna[c->nbna], 40, "%s", name);
  return c->nbna++;
}
static int rg_try_byname(RCtx *c, const char *name, int write, const QjsAotSiteShapes *S, RDisp *d) {
  int j, k0, ai;
  if (S->n < 1) return 0;
  k0 = S->slot[0];
  if (k0 < 0) return 0;
  for (j = 0; j < S->n; j++) {
    if (S->slot[j] != k0 || (S->proto[j] != 1 && S->proto[j] != 2)) return 0;
  }
  ai = rg_bna_add(c, name);
  if (ai < 0) return 0;
  memset(d, 0, sizeof(*d));
  d->byname = 1;
  d->bn_idx = ai;
  d->bn_write = write ? 1 : 0;
  d->n = 1;
  d->slot[0] = k0;
  d->dcp = -1;
  d->cls = ~0u;
  return 1;
}
static int g_disp_quiet;
static int rg_disp_on(void) { static int off = -1; if (off < 0) off = getenv("QJS_AOT_REGION_NODISP") != NULL; return !off; }
/* A dispatch shape of a class no constant path reaches (k == RG_KPROF): the profile names its constructor's digest and its ordered fields, and the shape is bound from the
   first receiver that has it (rk_pb_), as the hashed shape the prototype of that receiver reaches by adding those fields; init builds none. */
#define RG_KPROF (-2)
#define RG_BASE_THIS (-7)   /* the shape-test CSE key of an instance's `this` (no value id) */
static int rg_prof_on(void) { static int off = -1; if (off < 0) off = getenv("QJS_AOT_REGION_NOPROF") != NULL; return !off; }
static int rg_dsh_idx(RCtx *c, int k, const QjsAotSiteShapes *S, int j) {
  int q, f;
  for (q = 0; q < c->ndsh; q++) {
    if (c->dsh[q].k != k || c->dsh[q].nn != S->nf[j]) continue;
    if (k == RG_KPROF && strcmp(c->dsh[q].dg, S->digest[j]) != 0) continue;
    for (f = 0; f < S->nf[j] && strcmp(c->dsh[q].names[f], S->f[j][f]) == 0; f++) {}
    if (f == S->nf[j]) return q;
  }
  if (c->emit || c->ndsh >= 48) return -1;
  c->dsh[c->ndsh].k = k;
  c->dsh[c->ndsh].nn = S->nf[j];
  snprintf(c->dsh[c->ndsh].dg, sizeof(c->dsh[0].dg), "%s", k == RG_KPROF ? S->digest[j] : "");
  for (f = 0; f < S->nf[j]; f++) snprintf(c->dsh[c->ndsh].names[f], 40, "%s", S->f[j][f]);
  return c->ndsh++;
}
/* The constant path `Ctor.prototype.name` (the constructor's own path, then "prototype", then the field): bound and watched at init, so a class prototype's default value or
   its plain data property is a fact of the region. -1: the path does not fit. */
static int rg_proto_cp(RCtx *c, const char *ctor, const char *name) {
  char pn[6][40];
  const char *p = ctor;
  int pnn = 0;
  while (*p && pnn < 4) {
    const char *e = strchr(p, '.');
    size_t l = e ? (size_t)(e - p) : strlen(p);
    if (l == 0 || l >= 40) return -1;
    memcpy(pn[pnn], p, l); pn[pnn][l] = 0; pnn++;
    p = e ? e + 1 : p + l;
  }
  if (*p || pnn > 3 || strlen(name) >= 40) return -1;
  snprintf(pn[pnn++], 40, "prototype");
  snprintf(pn[pnn++], 40, "%s", name);
  return rg_cp_add(c, pn, pnn);
}
/* A store to a field the receiver's class gains late (QJS_AOT_REGION_MSHAPE): per shape of the class table, the slot of an existing field (kind 1) or the add of the field,
   the constant transition to the table's child shape (kind 2). Any other shape leaves. */
typedef struct RAdd { int k, n, cp, kind[16], sh[16], slot[16], to[16]; } RAdd;
static int rg_add_plan(RCtx *c, RInst *I, const Q2Insn *in, const char *name, RAdd *a) {
  QjsAotRecvClass cl[32];
  int nr, r, k = -1, t, s, nadd = 0, why = getenv("QJS_AOT_REGION_WHY") != NULL && !g_disp_quiet;
  const RCls *K;
  if (!rg_trust_on() || !qjs_aot_mshape_on() || I->g == NULL || name == NULL || qjsaot_region_mode() != 2) return 0;
  nr = qjs_aot_bundle_receivers_named(I->g, in->pc, 1, name, cl, 32);
  if (nr < 1) return 0;
  for (r = 0; r < nr; r++) {
    const char *ctor = rg_clctor(c, &cl[r]);
    int kk;
    if (!ctor[0] || cl[r].nfields < 0 || cl[r].nfields > 32) return 0;
    kk = rg_cls_add(c, cl[r].site, ctor, cl[r].nfields, 1);
    if (kk < 0 || (k >= 0 && kk != k)) return 0;
    k = kk;
  }
  K = &c->cls[k];
  if (K->nsh < 2) return 0;
  memset(a, 0, sizeof(*a));
  a->k = k;
  for (t = 0; t < K->nsh && a->n < 16; t++) {
    int idx = -1, f;
    for (f = 0; f < K->ms.nn[t]; f++) if (strcmp(K->ms.names[t][f], name) == 0) { idx = f; break; }
    if (idx >= 0) { a->kind[a->n] = 1; a->sh[a->n] = t; a->slot[a->n] = idx; a->to[a->n] = -1; a->n++; continue; }
    for (s = 1; s < K->nsh; s++) if (K->ms.parent[s] == t && strcmp(K->ms.add[s], name) == 0) break;
    if (s == K->nsh) continue;
    a->kind[a->n] = 2; a->sh[a->n] = t; a->slot[a->n] = K->ms.nn[t]; a->to[a->n] = s; a->n++; nadd++;
  }
  if (a->n == 0) return 0;
  a->cp = -1;
  if (nadd > 0) {
    a->cp = rg_proto_cp(c, K->ctor, name);   /* the prototype holds the field as a plain data property: the add shadows it, no setter runs */
    if (a->cp < 0) return 0;
  }
  if (why) fprintf(stderr, "why: %s pc %d .%s: store into class %s: %d shape arms, %d adds\n", I->g->name, in->pc, name, K->ctor, a->n, nadd);
  return 1;
}
/* A store dispatched on its profile's shapes whose receiver can also be an object of the class that has not gained the field yet (the profile names the shapes that hold it):
   the adds of the plan, tried when no profiled shape matches. */
static int rg_disp_adds(RCtx *c, RInst *I, const Q2Insn *in, const char *name, RAdd *a) {
  int j, n = 0;
  if (getenv("QJS_AOT_REGION_NODISPADD") != NULL || !rg_add_plan(c, I, in, name, a)) return 0;
  for (j = 0; j < a->n; j++)
    if (a->kind[j] == 2) { a->kind[n] = 2; a->sh[n] = a->sh[j]; a->slot[n] = a->slot[j]; a->to[n] = a->to[j]; n++; }
  a->n = n;
  return n > 0;
}
/* Whether every shape the profile saw at the read is an object holding `name` as an own data slot: the read is of a field (not an accessor the analysis resolves), and the
   profile dispatch serves it */
static int rg_prof_data_read(const RInst *I, const Q2Insn *in, const char *name) {
  QjsAotSiteShapes S;
  int j;
  if (!rg_trust_on() || !rg_prof_on() || I->g == NULL || !qjs_aot_prof_access_shapes(I->g->digest, in->pc, 0, name, 0, &S) || S.saturated || S.n < 1 || S.n > 4) return 0;
  for (j = 0; j < S.n; j++) if (S.slot[j] < 0 || (S.proto[j] != 1 && S.proto[j] != 2)) return 0;
  return 1;
}
static int rg_disp_plan(RCtx *c, RInst *I, const Q2Insn *in, const char *name, int which, int write, RDisp *d) {
  QjsAotRecvClass cl[32];
  QjsAotSiteShapes S;
  struct { int k; char hex[33]; } grp[8];
  int ngrp = 0, abk[4] = {-1, -1, -1, -1};
  int nr, j, f, r, why = getenv("QJS_AOT_REGION_WHY") != NULL && !g_disp_quiet;
  int any_multi = 0, has_lit = 0;
  memset(d, 0, sizeof(*d));
  if (!rg_trust_on() || !rg_disp_on() || I->g == NULL || name == NULL || qjsaot_region_mode() != 2) return 0;
  nr = qjs_aot_bundle_receivers_named(I->g, in->pc, write ? 1 : 0, name, cl, 32);
  if (nr >= 1 && rg_prof_on() && getenv("QJS_AOT_REGION_NOCELLPROF") == NULL)
    /* a receiver whose class no global path leads to (its constructor lives in a closure variable) cannot be bound at init: the access is served as one with no named receiver */
    for (r = 0; r < nr; r++) if (cl[r].label[0] != '{' && !rg_clctor(c, &cl[r])[0]) { nr = 0; break; }
  if (nr < 1 && rg_prof_on()) {
    /* no receiver the analysis names: the shapes the profile saw at the site, each bound from a receiver that has it (a constructor-made shape: its prototype's
       constructor has the profiled digest) or, for an object literal, built on Object.prototype at init. A read is of an own data slot of a held shape, so the shape
       test alone proves it; an absent field or a saturated site is not served */
    if (!qjs_aot_prof_access_shapes(I->g->digest, in->pc, which, name, write, &S) && !qjs_aot_prof_name_shapes(I->g->digest, name, &S)) { if (why) fprintf(stderr, "why: %s pc %d .%s: profile dispatch: the profile has no shapes for the access or the name\n", I->g->name, in->pc, name); return 0; }
    if (S.saturated) {
      if (rg_try_byname(c, name, write, &S, d)) { if (why) fprintf(stderr, "why: %s pc %d .%s: slot-by-name check at slot %d (saturated)\n", I->g->name, in->pc, name, d->slot[0]); return 1; }
      if (why) fprintf(stderr, "why: %s pc %d .%s: profile dispatch: %d shapes, saturated 1\n", I->g->name, in->pc, name, S.n);
      return 0;
    }
    if (S.n < 1 || S.n > 4) { if (why) fprintf(stderr, "why: %s pc %d .%s: profile dispatch: %d shapes, saturated %d\n", I->g->name, in->pc, name, S.n, S.saturated); return 0; }
    for (j = 0; j < S.n; j++) {
      if (S.slot[j] < 0 || (S.proto[j] != 1 && S.proto[j] != 2) || (S.proto[j] == 1 && strlen(S.digest[j]) != 32)) { if (why) fprintf(stderr, "why: %s pc %d .%s: profile dispatch: shape %d slot %d proto %d\n", I->g->name, in->pc, name, j, S.slot[j], S.proto[j]); return 0; }
      d->sh[j] = rg_dsh_idx(c, S.proto[j] == 2 ? -1 : RG_KPROF, &S, j);
      if (d->sh[j] < 0) return 0;
      d->slot[j] = S.slot[j];
      if (S.slot[j] < QJS_AOT_SITE_MAXF) c->dsh[d->sh[j]].acc[S.slot[j]] = 1;
    }
    d->n = S.n;
    d->dcp = -1;
    d->cls = ~0u;   /* the field may hold any kind: no store narrows */
    if (why) fprintf(stderr, "why: %s pc %d .%s: profile dispatch on %d shape(s)\n", I->g->name, in->pc, name, d->n);
    return 1;
  }
  if (nr < 1) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: no receivers named (%d)\n", I->g->name, in->pc, name, nr); return 0; }
  /* the receiver classes, one per constructor (several allocation sites of one constructor and one construction field list are one class) */
  for (r = 0; r < nr; r++) {
    const char *ctor = rg_clctor(c, &cl[r]);
    int g, same = 0;
    if (!cl[r].one_shape) any_multi = 1;
    if (!ctor[0] && cl[r].label[0] == '{') { has_lit = 1; continue; }   /* an object literal: its shapes have Object.prototype (bound at init) */
    if (!ctor[0] || cl[r].nfields < 0 || cl[r].nfields > 32) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: class %s has no bindable constructor\n", I->g->name, in->pc, name, cl[r].label); return 0; }
    for (g = 0; g < ngrp; g++) {
      if (strcmp(c->cls[grp[g].k].ctor, ctor) != 0) continue;
      same = 1;
      if (cl[r].nfields != c->cls[grp[g].k].nn) return 0;
      for (f = 0; f < cl[r].nfields; f++) {
        char a_[40];
        if (!qjs_aot_bundle_site_field_name(cl[r].site, f, a_, sizeof(a_)) || strcmp(a_, c->cls[grp[g].k].names[f]) != 0) return 0;
      }
    }
    if (same) continue;
    if (ngrp >= 8) return 0;
    if (!qjs_aot_bundle_site_ctor_digest(cl[r].site, grp[ngrp].hex)) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: class %s has no constructor digest\n", I->g->name, in->pc, name, ctor); return 0; }
    grp[ngrp].k = rg_cls_add(c, cl[r].site, ctor, cl[r].nfields, cl[r].one_shape ? 0 : 2);
    if (grp[ngrp].k < 0) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: class %s not bindable\n", I->g->name, in->pc, name, ctor); return 0; }
    ngrp++;
  }
  /* a site whose receivers are single-shape classes only is the class table's (rg_poly_field) unless its profile saw more shapes: dispatch serves it too, with no layout to depend on */
  (void)any_multi;
  if (!qjs_aot_bundle_access_cls(I->g, in->pc, write ? 1 : 0, name, &d->cls)) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: no value class for the access (lost flow)\n", I->g->name, in->pc, name); return 0; }
  if (!qjs_aot_prof_access_shapes(I->g->digest, in->pc, which, name, write, &S)) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: the profile has no shapes for the access\n", I->g->name, in->pc, name); return 0; }
  if (S.saturated) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: the site's profile is saturated (%d shapes kept, more seen); this access is generic\n", I->g->name, in->pc, name, S.n); return 0; }
  for (j = 0; j < S.n; j++) {
    int g, k = -1;
    if (S.proto[j] == 2) {
      if (!has_lit) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: profile shape %d has Object.prototype but no receiver of the analysis is an object literal\n", I->g->name, in->pc, name, j); return 0; }
      d->sh[j] = rg_dsh_idx(c, -1, &S, j);
      if (d->sh[j] < 0) return 0;
      d->slot[j] = S.slot[j];
      continue;
    }
    for (g = 0; g < ngrp && k < 0; g++) {
      const RCls *K = &c->cls[grp[g].k];
      if (strcmp(S.digest[j], grp[g].hex) != 0 || S.nf[j] < K->nn) continue;
      for (f = 0; f < K->nn && strcmp(S.f[j][f], K->names[f]) == 0; f++) {}
      if (f == K->nn) k = grp[g].k;
    }
    if (k < 0) { if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch: profile shape %d is of no receiver class of the analysis\n", I->g->name, in->pc, name, j); return 0; }
    d->sh[j] = rg_dsh_idx(c, k, &S, j);
    if (d->sh[j] < 0) return 0;
    d->slot[j] = S.slot[j];
    abk[j] = k;
  }
  d->n = S.n;
  d->dcp = -1;
  for (j = 0; j < S.n; j++) {
    if (d->slot[j] >= 0) continue;
    if (S.absent[j]) {
      /* a class the field is not in and no object of whose prototype chain has it: the read is undefined (the init proves the chain, and the shape test proves the receiver is the class's) */
      if (write || d->dcp >= 0 || has_lit || c->nab >= 8) return 0;
      d->dcp = -2;
      c->ab[c->nab].k = abk[j];
      snprintf(c->ab[c->nab].name, sizeof(c->ab[0].name), "%s", name);
      { int q_; for (q_ = 0; q_ < c->nab && !(c->ab[q_].k == abk[j] && strcmp(c->ab[q_].name, name) == 0); q_++) {} if (q_ == c->nab) c->nab++; }
      continue;
    }
    /* a shape the field is absent from: the read finds the class prototype's value, a constant path Ctor.prototype.name bound and watched at init */
    if (write || ngrp != 1 || has_lit || d->dcp == -2) return 0;
    if (d->dcp < 0) { d->dcp = rg_proto_cp(c, c->cls[grp[0].k].ctor, name); if (d->dcp < 0) return 0; }
  }
  if (why) fprintf(stderr, "why: %s pc %d .%s: dispatch on %d profile shape(s)\n", I->g->name, in->pc, name, d->n);
  return 1;
}
static int rg_shape_neutral_(int rop);
/* ... and a store to the root's variable area is an effect (a re-run of the pure ops before it would see the value) */
static int rg_neutral_in(int is_root, int rop) {
  if (is_root && (rop == ROP_put_local_s0 || rop == ROP_put_local_s1 || rop == ROP_put_local_s2 || rop == ROP_put_local_s3)) return 0;
  return rg_shape_neutral_(rop);
}
/* Whether an op leaves every object's property set as it was (so a matched shape stays matched). */
static int rg_shape_neutral_(int rop) {
  switch (rop) {
    case ROP_load_const: case ROP_load_i8: case ROP_load_i32: case ROP_load_undefined: case ROP_load_null: case ROP_load_true: case ROP_load_false: case ROP_load_this:
    case ROP_move: case ROP_move_xfer: case ROP_get_local: case ROP_put_local: case ROP_get_arg: case ROP_put_arg: case ROP_get_global:
    case ROP_unary: case ROP_binary: case ROP_binary_imm: case ROP_to_number: case ROP_compare:
    case ROP_get_field: case ROP_get_field2: case ROP_get_element: case ROP_get_length:
    case ROP_branch: case ROP_branch_if: case ROP_branch_if_not: case ROP_return: case ROP_return_undefined:
    case ROP_get_local_field: case ROP_get_arg_field: case ROP_get_local_s0: case ROP_get_local_s1: case ROP_get_local_s2: case ROP_get_local_s3:
    case ROP_put_local_s0: case ROP_put_local_s1: case ROP_put_local_s2: case ROP_put_local_s3: case ROP_put_local_xfer: case ROP_put_arg_xfer:
    case ROP_binary_loc_reg: case ROP_binary_reg_loc: case ROP_binary_loc_loc: case ROP_local_rmw_imm:
    case ROP_branch_cmp_loc_loc: case ROP_branch_cmp_loc_reg: case ROP_branch_cmp_reg_loc: case ROP_branch_cmp_reg_reg: case ROP_branch_cmp_reg_reg_s: case ROP_binary_imm_s: case ROP_branch_s:
    case ROP_add_imm_s: case ROP_sub_imm_s: case ROP_add_imm_self_s: case ROP_sub_imm_self_s: case ROP_binary_cpool:
      return 1;
    default:
      break;
  }
  return rop == ROP_get_field_chain || rop == ROP_get_field_chain_own || rop == ROP_get_field_own || rop == ROP_get_field2_own || rop == ROP_get_this_field || rop == ROP_get_this_field2;
}
/* Whether an op the region emits runs no JavaScript and changes no object's property set, whatever its frame state rules: the region's arithmetic works on numbers
   (or concatenates strings) and leaves on any other operand, a var-ref read leaves on an uninitialised binding. The memo of region-stable receivers stays valid */
static int rg_gen_neutral(int rop) {
  if (rg_shape_neutral_(rop)) return 1;
  switch (rop) {
    case ROP_move_s: case ROP_load_i8_s: case ROP_get_var_ref: case ROP_to_propkey: case ROP_to_propkey2:
    case ROP_add: case ROP_sub: case ROP_mul: case ROP_div: case ROP_pow: case ROP_neg: case ROP_inc: case ROP_dec: case ROP_not:
    case ROP_lt: case ROP_lte: case ROP_gt: case ROP_gte: case ROP_strict_eq: case ROP_strict_neq:
    case ROP_bitand: case ROP_bitor: case ROP_bitxor: case ROP_shl: case ROP_sar: case ROP_shr:
      return 1;
    default:
      return 0;
  }
}
static int rg_rmemo_on(void) {
  static int off = -1;
  if (off < 0) off = getenv("QJS_AOT_REGION_NORMEMO") != NULL;
  return !off && rg_trust_on() && rg_prof_on();
}
/* the memo class of a receiver's C text: 0 for the root's `this` and its copies, 1 + k for the value of field memo k; -1 for any other value */
static int rg_ral_cls(const RCtx *c, const char *val) {
  int i;
  if (strcmp(val, "f_this") == 0) return 0;
  for (i = 0; i < c->nral; i++) if (strcmp(c->ral[i].nm, val) == 0) return c->ral[i].cls;
  return -1;
}
static void rg_ral_add(RCtx *c, const char *val, int cls) {
  if (cls < 0 || rg_ral_cls(c, val) >= 0 || c->nral >= 256 || strlen(val) >= 40) return;
  snprintf(c->ral[c->nral].nm, 40, "%s", val);
  c->ral[c->nral++].cls = cls;
  if (cls + 1 > c->nrcls) c->nrcls = cls + 1;
}
/* a call that runs no code the region cannot see (expanded in place, or a builtin read in place): not an effect itself */
static void rg_noeff_add(RCtx *c, int inst, int pc) {
  int i;
  for (i = 0; i < c->nnef; i++) if (c->nef[i].inst == inst && c->nef[i].pc == pc) return;
  if (c->nnef < 256) { c->nef[c->nnef].inst = inst; c->nef[c->nnef].pc = pc; c->nnef++; }
}
static int rg_noeff_has(const RCtx *c, int inst, int pc) {
  int i;
  for (i = 0; i < c->nnef; i++) if (c->nef[i].inst == inst && c->nef[i].pc == pc) return 1;
  return 0;
}
/* a copy of `self` is the same receiver as `self` */
static void rg_self_alias(RCtx *c, RInst *I, int dv) {
  char al_[40];
  if (!c->emit || dv < 0) return;
  snprintf(al_, sizeof(al_), "%sv%d", I->pfx, dv);
  rg_ral_add(c, al_, rg_ral_cls(c, I->self));
}
static int rg_dominates(RInst *I, int a, int b);
static int rg_blkcse_on(const RInst *I) {
  static int off = -1;
  if (off < 0) off = getenv("QJS_AOT_REGION_NOBLKCSE") != NULL;
  return !off && I->g != NULL && I->g->ctl_count == 0;
}
/* Whether a shape test made in block a of I still names the object's shape in block b, when no effect was emitted between the two: a dominates b, and every path
   from a to b that does not pass a again goes forward in block order. The blocks of such paths are emitted between a and b (blocks are emitted in index order),
   so an effect on any of them moved the stretch epoch. */
static int rg_cse_ok(RInst *I, int a, int b) {
  const Q2Func *fn = &I->q;
  uint8_t in_s[128];
  int st[128], ns = 0, u, k, v;
  if (a == b) return 1;
  if (a < 0 || b < 0 || a >= 128 || b >= 128 || a >= fn->nblocks || b >= fn->nblocks || !rg_dominates(I, a, b)) return 0;
  memset(in_s, 0, sizeof(in_s));
  /* the blocks that reach b without passing a */
  in_s[b] = 1; st[ns++] = b;
  while (ns > 0) {
    u = st[--ns];
    for (k = 0; k < fn->blocks[u].npreds; k++) {
      v = fn->blocks[u].preds[k];
      if (v < 0 || v >= 128 || v >= fn->nblocks || v == a || in_s[v]) continue;
      in_s[v] = 1; st[ns++] = v;
    }
  }
  /* no edge among them (or out of a into them) goes back */
  for (u = 0; u < fn->nblocks && u < 128; u++) {
    if (!in_s[u] && u != a) continue;
    for (k = 0; k < fn->blocks[u].nsucc && k < 2; k++) {
      v = fn->blocks[u].succ_block[k];
      if (v < 0 || v >= 128 || !in_s[v]) continue;
      if (v <= u) return 0;
    }
  }
  return 1;
}
/* Emit statements (in a block of the caller's) that leave the slot offset of the accessed field in `off_` for the object `val`: from the matched shape of an earlier test of the same object
   when the stretch is the same, else by comparing the shape with the site's shapes. Any other object leaves through `xl`. */
static void rg_disp_off(RCtx *c, RInst *I, const char *val, int base, const RDisp *d, const char *xl) {
  FILE *o = c->o;
  int j, e = -1, var, rc_;
  if (d->byname) {
    uint32_t k_ = (uint32_t)d->slot[0];
    fprintf(o, "        uint32_t off_; const unsigned char *sh_, *pw_;\n"
               "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n"
               "        sh_ = *(const unsigned char *const *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n"
               "        if (__builtin_expect((uint32_t)*(const int *)(sh_ + QJS_AOT_OFF_JSSHAPE_PROP_COUNT) <= %uu, 0)) goto %s;\n"
               "        pw_ = sh_ + QJS_AOT_OFF_JSSHAPE_HASH_TABLE + ((size_t)*(const uint32_t *)(sh_ + QJS_AOT_OFF_SHAPE_HASH_MASK) + 1) * 4 + %uu * QJS_AOT_SIZEOF_SHAPE_PROP;\n"
               "        if (__builtin_expect(*(const uint32_t *)(pw_ + QJS_AOT_OFF_SHAPE_PROP_ATOM) != rg_bna_%s[%d] || %s, 0)) goto %s;\n"
               "        off_ = %uu * QJS_AOT_SIZEOF_JSPROPERTY;\n",
            val, xl, val, k_, xl, k_, c->hex, d->bn_idx,
            d->bn_write ? "(*(const uint32_t *)pw_ & (QJS_AOT_SHAPE_PROP_TMASK | (QJS_AOT_SHAPE_PROP_ENUM_MASK >> 1))) != (QJS_AOT_SHAPE_PROP_ENUM_MASK >> 1)"
                        : "(*(const uint32_t *)pw_ & QJS_AOT_SHAPE_PROP_TMASK) != 0",
            xl, k_);
    return;
  }
  rc_ = rg_rmemo_on() ? rg_ral_cls(c, val) : -1;
  if (rc_ >= 0) {
    /* a region-stable receiver: its shape is tested once per generation (and object), the match kept in rgdt_ */
    int pb_ = 0, lb_ = c->npbl++;
    if (rc_ + 1 > c->nrcls) c->nrcls = rc_ + 1;
    for (j = 0; j < d->n; j++) if (c->dsh[d->sh[j]].k == RG_KPROF) pb_ = 1;
    fprintf(o, "        uint32_t off_;\n        if (__builtin_expect(rgdtg_%d != rggen_ || rgdto_%d != JS_VALUE_GET_PTR(%s) || JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) {\n", rc_, rc_, val, val);
    fprintf(o, "          const void *sh_;\n          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", val, xl);
    fprintf(o, "          sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n", val);
    if (pb_) fprintf(o, "          rgpb_%d:;\n", lb_);
    fprintf(o, "          ");
    for (j = 0; j < d->n; j++) fprintf(o, "if (sh_ == rk_dx_%s[%d]) rgdt_%d = %d; else ", c->hex, d->sh[j], rc_, d->sh[j]);
    if (pb_) {
      fprintf(o, "{ if (__builtin_expect(rk_pb_%s(ctx, sh_, (const int8_t[4]){", c->hex);
      for (j = 0; j < 4; j++) fprintf(o, "%s%d", j ? ", " : "", j < d->n && c->dsh[d->sh[j]].k == RG_KPROF ? d->sh[j] : -1);
      fprintf(o, "}), 0)) goto rgpb_%d; goto %s; }\n", lb_, xl);
    } else fprintf(o, "goto %s;\n", xl);
    fprintf(o, "          rgdtg_%d = rggen_; rgdto_%d = JS_VALUE_GET_PTR(%s);\n        }\n        ", rc_, rc_, val);
    for (j = 0; j < d->n; j++) fprintf(o, d->slot[j] < 0 ? "if (rgdt_%d == %d) off_ = 0xffffffffu; else " : "if (rgdt_%d == %d) off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; else ", rc_, d->sh[j], d->slot[j] < 0 ? 0 : d->slot[j]);
    fprintf(o, "goto %s;\n", xl);
    return;
  }
  for (j = 0; j < c->ndsx; j++) if (c->dsx[j].inst == I->id && c->dsx[j].base == base) { e = j; break; }
  fprintf(o, "        uint32_t off_;\n");
  if (e >= 0 && c->dsx[e].ep == c->dsx_ep && (c->dsx[e].blk == I->curb || (rg_blkcse_on(I) && rg_cse_ok(I, c->dsx[e].blk, I->curb)))) {
    var = c->dsx[e].var;
    fprintf(o, "        ");
    for (j = 0; j < d->n; j++) fprintf(o, d->slot[j] < 0 ? "if (rgd_%d == %d) off_ = 0xffffffffu; else " : "if (rgd_%d == %d) off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; else ", var, d->sh[j], d->slot[j] < 0 ? 0 : d->slot[j]);
    fprintf(o, "goto %s;\n", xl);
    return;
  }
  if (e >= 0) var = c->dsx[e].var;
  else {
    var = c->ndx++;
    if (c->ndsx < 96) { e = c->ndsx++; c->dsx[e].inst = I->id; c->dsx[e].base = base; c->dsx[e].var = var; }
  }
  if (e >= 0) { c->dsx[e].ep = c->dsx_ep; c->dsx[e].blk = I->curb; }
  fprintf(o, "        const void *sh_;\n        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", val, xl);
  fprintf(o, "        sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n", val);
  {
    /* a shape bound from a receiver (RG_KPROF) is unbound until a receiver that has it reaches a test: the miss binds what it can and tests again */
    int pb_ = 0, lb_ = c->npbl++;
    for (j = 0; j < d->n; j++) if (c->dsh[d->sh[j]].k == RG_KPROF) pb_ = 1;
    if (pb_) fprintf(o, "        rgpb_%d:;\n", lb_);
    fprintf(o, "        ");
    for (j = 0; j < d->n; j++) {
      if (d->slot[j] < 0) fprintf(o, "if (sh_ == rk_dx_%s[%d]) { off_ = 0xffffffffu; rgd_%d = %d; } else ", c->hex, d->sh[j], var, d->sh[j]);
      else fprintf(o, "if (sh_ == rk_dx_%s[%d]) { off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; rgd_%d = %d; } else ", c->hex, d->sh[j], d->slot[j], var, d->sh[j]);
    }
    if (pb_) {
      fprintf(o, "{ if (__builtin_expect(rk_pb_%s(ctx, sh_, (const int8_t[4]){", c->hex);
      for (j = 0; j < 4; j++) fprintf(o, "%s%d", j ? ", " : "", j < d->n && c->dsh[d->sh[j]].k == RG_KPROF ? d->sh[j] : -1);
      fprintf(o, "}), 0)) goto rgpb_%d; goto %s; }\n", lb_, xl);
    } else fprintf(o, "goto %s;\n", xl);
  }
}
/* a read of the field at the dispatched slot */
static void rg_disp_read(RCtx *c, RInst *I, const Q2Insn *in, int ii, int xpc, const char *val, int base, const char *dst, const RDisp *d, const char *name) {
  char xd[32];
  int xi;
  if (!c->emit) return;
  xi = rg_xit(c, ii, xpc);
  rg_xlabel(c, xi, in->pc, "disp-miss", xd, sizeof(xd));
  if (!d->byname && rg_rmemo_on() && name != NULL && d->dcp == -1 && rg_ral_cls(c, val) == 0 && !rg_mut(c, name) && strlen(name) < 40) {
    /* a field of the root's `this` the region never stores: read once per generation */
    int k_;
    for (k_ = 0; k_ < c->nrfm && strcmp(c->rfm[k_].name, name) != 0; k_++) {}
    if (k_ == c->nrfm && c->nrfm < 64) snprintf(c->rfm[c->nrfm++].name, 40, "%s", name);
    if (k_ < c->nrfm) {
      fprintf(c->o, "        if (__builtin_expect(rgmfg_%d != rggen_ || rgmfo_%d != JS_VALUE_GET_PTR(%s), 0)) {\n", k_, k_, val);
      rg_disp_off(c, I, val, base, d, xd);
      fprintf(c->o, "        rgmf_%d = *q2_slotp(%s, off_); rgmfg_%d = rggen_; rgmfo_%d = JS_VALUE_GET_PTR(%s);\n        }\n        %s = rgmf_%d;\n", k_, val, k_, k_, val, dst, k_);
      rg_ral_add(c, dst, 1 + k_);
      return;
    }
  }
  fprintf(c->o, "        {\n");
  rg_disp_off(c, I, val, base, d, xd);
  if (d->dcp == -2) { fprintf(c->o, "        %s = E_SEL(off_ == 0xffffffffu, JS_UNDEFINED, *q2_slotp(%s, off_));\n        }\n", dst, val); return; }
  if (d->dcp >= 0) { char cpt[64]; fprintf(c->o, "        %s = E_SEL(off_ == 0xffffffffu, %s, *q2_slotp(%s, off_));\n        }\n", dst, rg_cp_text(c, d->dcp, cpt, sizeof(cpt)), val); return; }
  fprintf(c->o, "        %s = *q2_slotp(%s, off_);\n        }\n", dst, val);
}

/* Emit statements that leave `off_` (the property's slot offset) and `nsh_` (the held shape an add turns the object into, else NULL) for a store into the object `val`. */
static void rg_add_off(RCtx *c, const char *val, const RAdd *a, const char *xl) {
  FILE *o = c->o;
  int j;
  fprintf(o, "        uint32_t off_; const void *nsh_ = NULL, *sh_;\n        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", val, xl);
  fprintf(o, "        sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n        ", val);
  for (j = 0; j < a->n; j++) {
    if (a->kind[j] == 1) fprintf(o, "if (sh_ == rk_sx_%s[%d][%d]) off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; else ", c->hex, a->k, a->sh[j], a->slot[j]);
    else fprintf(o, "if (sh_ == rk_sx_%s[%d][%d]) { off_ = %du * QJS_AOT_SIZEOF_JSPROPERTY; nsh_ = rk_sx_%s[%d][%d]; } else ", c->hex, a->k, a->sh[j], a->slot[j], c->hex, a->k, a->to[j]);
  }
  fprintf(o, "goto %s;\n", xl);
}
/* The shape change of an add, before the slot is written: the object takes the new shape (a reference to it, the old one dropped) when it may be extended in place. */
static void rg_add_swap(RCtx *c, const char *val, const char *xl) {
  FILE *o = c->o;
  fprintf(o, "        if (nsh_ != NULL) {\n");
  fprintf(o, "          unsigned char *ob_ = (unsigned char *)JS_VALUE_GET_PTR(%s); uint16_t fl_ = *(const uint16_t *)(ob_ + QJS_AOT_OFF_JSOBJECT_FLAGS16); int np_ = *(const int *)((const unsigned char *)nsh_ + QJS_AOT_OFF_JSSHAPE_PROP_SIZE);\n", val);
  fprintf(o, "          if (__builtin_expect((fl_ & (QJS_AOT_JSOBJECT_EXTENSIBLE_MASK | QJS_AOT_JSOBJECT_NOADD_MASK)) != QJS_AOT_JSOBJECT_EXTENSIBLE_MASK, 0)) goto %s;\n", xl);
  fprintf(o, "          if (__builtin_expect(np_ != *(const int *)((const unsigned char *)sh_ + QJS_AOT_OFF_JSSHAPE_PROP_SIZE) && (unsigned)np_ > ((fl_ & QJS_AOT_JSOBJECT_INLINE_CAP_MASK) >> QJS_AOT_JSOBJECT_INLINE_CAP_SHIFT), 0)) goto %s;\n", xl);
  /* an object whose inline room is below its shape's property-array size (made without room for the fields it gains) has no slot for the add even when the size does not change */
  fprintf(o, "          { unsigned ic_ = (fl_ & QJS_AOT_JSOBJECT_INLINE_CAP_MASK) >> QJS_AOT_JSOBJECT_INLINE_CAP_SHIFT; if (__builtin_expect(ic_ != 0 && off_ >= ic_ * QJS_AOT_SIZEOF_JSPROPERTY, 0)) goto %s; }\n", xl);
  /* a nursery cell holds no count on its shape (promotion takes it), so the swap moves none */
  fprintf(o, "          { int ny_ = Q2_SHAPE_UNCOUNTED(ob_); if (!ny_) ++*(int *)((unsigned char *)nsh_ - QJS_AOT_RC_BACK); *(const void **)(ob_ + QJS_AOT_OFF_JSOBJECT_SHAPE) = nsh_; if (!ny_) --*(int *)((unsigned char *)sh_ - QJS_AOT_RC_BACK); }\n        }\n");
}
/* The n-th atom operand of an instruction (a chain read has two). */
static int rg_atom_n(const Q2Insn *in, int which, char *out, size_t cap) {
  int a, seen = 0;
  for (a = 0; a < in->narg; a++)
    if (in->arg[a].kind == 'a' && seen++ == which) return qjs_aot_bundle_atom_name((uint32_t)in->arg[a].val, out, cap);
  return 0;
}

/* TRUST: whether value v is a constant path `G.f1...fk` (a global read, then field reads of plain properties, k <= 3): the names in out[0..*n). */
int qjs_aot_bundle_global_objonly(const char *name);
int qjs_aot_bundle_site_proto_field(int site, const char *name);
int qjs_aot_bundle_global_defined(const char *name);
int qjs_aot_bundle_global_toplevel_only(const char *name);
static int rg_cpath(const Q2Func *fn, int v, char (*out)[40], int *n) {
  int b = rg_base(fn, (Q2ValueId)v), di;
  const Q2Insn *d;
  if (b < 0 || b >= fn->nvalues) return 0;
  di = fn->values[b].insn;
  if (di < 0 || di >= fn->ninsns) return 0;
  d = &fn->insns[di];
  if (d->rop == ROP_get_global || (d->rop == ROP_get_var_ref && d->narg >= 2 && rg_cell_global(fn->g, (int)d->arg[1].val, out[0]))) {
    int w_;
    *n = 1;
    if (d->rop == ROP_get_global && !rg_atom(d, out[0], 40)) return 0;
    w_ = qjs_aot_bundle_global_writes(out[0]);
    if (d->rop == ROP_get_var_ref && w_ != 1) return 0;   /* a class's own name stands for its global only when the declaration is that global's one store */
    if (w_ > 1 && getenv("QJS_AOT_REGION_NOINITIDIOM") == NULL && qjs_aot_bundle_global_objonly(out[0]) && qjs_aot_bundle_global_toplevel_only(out[0])) {
      /* A global the program stores several times, all of them OBJECTS (a namespace declared per file: `if (typeof NS == 'undefined') var NS = {}`, `var NS = NS || {}`), every store in top-level code (never inside a function): bound at the
         region's init like any other path. PERFORMANCE ASSUMPTION, not a proof: that the binding is not replaced in hot code. Soundness does not rest on it: every link of the path is
         watched (0445 reports global stores; a store of the SAME object does not break a fact, a different value does and the region leaves), so a wrong assumption costs a region that
         stays off, never a wrong answer. Numbers, strings and unknown values never take this way (a mutable counter is not a constant). */
      return 1;
    }
    if (w_ != 1 && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: global %s written %d times: not a constant path\n", out[0], w_);
    if (getenv("QJS_AOT_REGION_DIAG_ANYWRITES") != NULL) return 1;   /* DIAGNOSTIC (RT1): treat a global written several times as constant, to see the next blocker */
    return w_ == 1 || w_ == 0;   /* a global written once (a declaration), or one the bundle never writes (the engine's own binding, Math): its facts watch it */
  }
  if (d->rop == ROP_get_field || d->rop == ROP_get_field_own || d->rop == ROP_get_field2 || d->rop == ROP_get_field2_own) {
    if (d->nuse < 1 || !rg_cpath(fn, (int)d->use[0], out, n) || *n >= 4) return 0;
    return rg_atom(d, out[(*n)++], 40);
  }
  if (d->rop == ROP_get_private && d->nuse >= 3) {
    /* a static private field (uses: d, obj, key) the bundle sees no store to: a link like a public one, named by its `#name` */
    char pn_[40];
    if (!qjs_aot_bundle_private_name(fn->g, d->pc, pn_, sizeof(pn_)) || qjs_aot_bundle_private_written(pn_) || !rg_cpath(fn, (int)d->use[1], out, n) || *n >= 4) return 0;
    snprintf(out[(*n)++], 40, "%s", pn_);
    return 1;
  }
  if ((d->rop == ROP_get_field_chain || d->rop == ROP_get_field_chain_own) && d->nuse >= 1 && d->ndef >= 2) {
    if (!rg_cpath(fn, (int)d->use[0], out, n) || *n >= 4) return 0;
    if (!rg_atom_n(d, 0, out[(*n)++], 40)) return 0;
    if ((int)d->def[1] == b) { if (*n >= 4) return 0; return rg_atom_n(d, 1, out[(*n)++], 40); }
    return (int)d->def[0] == b;
  }
  return 0;
}

/* The call_method (as an instruction index) whose callee is v, looking after instruction k of block B and on through blocks that follow on one path.
   32 blocks: `Color.add(Color.multiplyScalar(a, x), Color.multiplyScalar(b, y))` reads .add in one block and calls it after both arguments'
   calls, four block boundaries later. */
static int rg_find_call(const Q2Func *fn, const Q2Block *B, int k, int v) {
  const Q2Block *T = B;
  int start = k + 1, hop, j;
  for (hop = 0; hop < 32; hop++) {
    for (j = start; j < T->ninsns; j++) {
      const Q2Insn *cj = &fn->insns[T->first_insn + j];
      if (cj->rop == ROP_call_method && cj->nuse >= 2 && rg_base(fn, cj->use[0]) == v) return T->first_insn + j;
    }
    if (T->nsucc != 1 || T->succ_block[0] < 0 || T->succ_block[0] >= fn->nblocks) return -1;
    T = &fn->blocks[T->succ_block[0]];
    start = 0;
  }
  return -1;
}

/* Whether value v of fn is used after instruction k (an index): later in its block, on an edge out of it, or in any block reachable from it (rg_live_walk). */
static int rg_live_after(const Q2Func *fn, int k, Q2ValueId v, int reg) { return rg_live_walk(fn, k + 1, v, reg); }
static int rg_insn_at(const Q2Func *fn, int pc) {
  int i;
  for (i = 0; i < fn->ninsns; i++) if (fn->insns[i].pc == pc) return i;
  return -1;
}

static int rg_has_loop(const Q2Func *fn) {
  int b, s;
  for (b = 0; b < fn->nblocks; b++) {
    if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
    for (s = 0; s < fn->blocks[b].nsucc; s++)
      if (fn->rpo_pos != NULL && fn->rpo_pos[fn->blocks[b].succ_block[s]] <= fn->rpo_pos[b]) return 1;
  }
  return 0;
}

static int rg_in_loop(const Q2Func *fn, int b) {
  int stack[128], sp = 0, i;
  uint8_t seen[128];
  if (fn->nblocks > 128 || b < 0 || b >= fn->nblocks) return 1;
  memset(seen, 0, sizeof(seen));
  for (i = 0; i < fn->blocks[b].nsucc; i++) {
    int s = fn->blocks[b].succ_block[i];
    if (s >= 0 && s < 128 && !seen[s]) { seen[s] = 1; stack[sp++] = s; }
  }
  while (sp > 0) {
    int x = stack[--sp];
    if (x == b) return 1;
    for (i = 0; i < fn->blocks[x].nsucc; i++) {
      int s = fn->blocks[x].succ_block[i];
      if (s >= 0 && s < 128 && !seen[s]) { seen[s] = 1; stack[sp++] = s; }
    }
  }
  return 0;
}

/* Whether value v (as a base through moves) is the receiver X of a call `X.call(...)`: the call_method's receiver, whose callee is a read of the atom `call`. */
static int rg_is_thru_recv(const Q2Func *fn, int v) {
  int i;
  for (i = 0; i < fn->ninsns; i++) {
    const Q2Insn *cm = &fn->insns[i];
    int cb, di;
    char an[16];
    if (cm->rop != ROP_call_method || cm->nuse < 2 || cm->win_n < 1 || rg_base(fn, cm->use[1]) != v) continue;
    cb = rg_base(fn, cm->use[0]);
    di = (int32_t)cb >= 0 && cb < fn->nvalues ? fn->values[cb].insn : -1;
    if (di < 0 || di >= fn->ninsns) continue;
    {
      const Q2Insn *cd = &fn->insns[di];
      int ai, seen = 0, want = (cd->rop == ROP_get_field_chain || cd->rop == ROP_get_field_chain_own) ? 1 : 0;   /* a chain's callee is its second read */
      an[0] = 0;
      for (ai = 0; ai < cd->narg; ai++)
        if (cd->arg[ai].kind == 'a' && seen++ == want) qjs_aot_bundle_atom_name((uint32_t)cd->arg[ai].val, an, sizeof(an));
      if (strcmp(an, "call") == 0) return 1;
    }
  }
  return 0;
}

/* Whether a constructor body keeps `this` to itself: the only uses of it (or of a copy) are as the object of a field read or store, a move, and the
   plain return. A call, an argument, a stored `this`, a branch on it, a `return this` all let it be seen, so a store to it afterwards is an effect. */
static int rg_this_contained(const Q2Func *fn) {
  int i, k, j;
  for (i = 0; i < fn->ninsns; i++) {
    const Q2Insn *in = &fn->insns[i];
    if (in->rop == ROP_return) return 0;
    for (j = 0; j < in->win_n && in->win_val != NULL; j++) if (rg_is_this(fn, in->win_val[j])) return 0;
    for (k = 0; k < in->nuse; k++) {
      if (!rg_is_this(fn, in->use[k])) continue;
      switch (in->rop) {
        case ROP_put_field: case ROP_put_field_xfer:
        case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own:
        case ROP_get_field_chain: case ROP_get_field_chain_own:
          if (k == 0) continue;
          return 0;
        case ROP_move: case ROP_move_s: case ROP_move_xfer: continue;
        default: return 0;
      }
    }
  }
  return 1;
}

/* Whether a constructor stores more distinct fields than an object the region constructs holds (16): the stores of the names it puts, counted from its IR. */
static int rg_ctor_many_fields(const JSAotGenFunc *g) {
  Q2Func q = {0};
  char names[40][40];
  int nn = 0, i, j, many = 0;
  if (q2_build(g, &q) < 0 || !q.ok) { q2_free(&q); return 0; }
  for (i = 0; i < q.ninsns && !many; i++) {
    const Q2Insn *in = &q.insns[i];
    char nm[40];
    if (in->rop != ROP_put_field && in->rop != ROP_put_field_xfer && in->rop != ROP_define_field) continue;
    if (!rg_atom(in, nm, sizeof(nm))) continue;
    for (j = 0; j < nn && strcmp(names[j], nm) != 0; j++) {}
    if (j == nn && nn < 40) { snprintf(names[nn], 40, "%s", nm); nn++; }
    if (nn >= 32) many = 1;
  }
  q2_free(&q);
  return many;
}

/* TRUST: a constructor body that returns no value (`return x` replaces the object, which the construct does not model). */
static int rg_ctor_noreturn(const Q2Func *fn) {
  int i;
  for (i = 0; i < fn->ninsns; i++) if (fn->insns[i].rop == ROP_return) return 0;
  return 1;
}

/* The layout claim check of an object the region made in its class's final shape, once its fields are stored: each slot against the unit's claim
   table inline; only an object a slot contradicts goes to the engine (whose check breaks the layout). */
static int rg_num_field(RCtx *c, int ki, int ni, const char *name);
static void rg_emit_filled(RCtx *c, FILE *o, int ki) {
  RCons *K = &c->cons[ki];
  int j, nnum = 0, nn = K->direct ? K->nn : K->nlead;
  unsigned long long left = 0;
  fprintf(o, "        if (*(const uint16_t *)((const unsigned char *)rgc_s_%s_%d + QJS_AOT_OFF_SHAPE_LAYOUT_ID) != 0", c->hex, ki);
  /* an object that gained another field was checked by the engine as it took that shape */
  if (!K->direct) fprintf(o, " && *(const void *const *)((const char *)JS_VALUE_GET_PTR(rn_%d) + QJS_AOT_OFF_JSOBJECT_SHAPE) == rgc_s_%s_%d", ki, c->hex, ki);
  /* a field that holds only numbers meets the claim "no reference" whatever the number is: when that is all the claims of the layout's first eight slots ask of such
     fields, and nothing is asked of the others, no slot has to be read */
  for (j = 0; j < nn && nn <= 8; j++) {
    int num = rg_num_field(c, ki, j, K->names[j]);
    nnum += num;
    left |= (num ? 0xffull & ~(unsigned long long)QJS_AOT_CLAIM_NOREF : 0xffull) << (8 * j);
  }
  if (nnum > 0) fprintf(o, " && q2_claims_ask(rgc_s_%s_%d, 0x%llxull)", c->hex, ki, left);
  fprintf(o, " && (0");
  for (j = 0; j < nn; j++) fprintf(o, " || Q2_CLAIM_BAD(rn_%d, %du * QJS_AOT_SIZEOF_JSPROPERTY, *q2_slotp(rn_%d, %du * QJS_AOT_SIZEOF_JSPROPERTY))", ki, j, ki, j);
  fprintf(o, ")) qjs_aot_object_filled(ctx, rn_%d);\n", ki);
}

/* TRUST: the object a construct of this region makes is seen (an argument, a receiver, a stored value, an out-of-line callee's `this`). Before that point no one
   but the constructor's stores touches it; from it on, the object must be complete: made in its class's final shape (direct), every field of the site's list
   stored, and no store of the constructor's own after it (those are unchecked). The layout's claim check of the object runs here, once. */
/* `this.#f = undefined` of a class's fields initializer: what a constructor's call of the initializer does to the object it builds, when the class has private fields and no initial values */
/* Whether the value v is used only as the key of private-name accesses (the last operand of get_private / put_private / define_private, the symbol the access names the field by). */
static int rg_only_private_key(const Q2Func *fn, Q2ValueId v) {
  int k, j, seen = 0;
  if (getenv("QJS_AOT_REGION_NOKEYELIDE") != NULL) return 0;
  for (k = 0; k < fn->ninsns; k++) {
    const Q2Insn *x = &fn->insns[k];
    for (j = 0; j < x->win_n && x->win_val != NULL; j++) if (x->win_val[j] == v) return 0;
    for (j = 0; j < x->nuse; j++) {
      if (x->use[j] != v) continue;
      if (!(x->rop == ROP_get_private || x->rop == ROP_put_private || x->rop == ROP_define_private) || j != x->nuse - 1) return 0;
      seen = 1;
    }
  }
  return seen;
}
/* The fields a class's fields initializer defines, in order, when the call `in` of instance I is the constructor's call of it: the callee is read with
   get_var_ref, called with the object being built as `this`, and its body only defines fields of `this` (public or private) to a constant (a number, undefined,
   null or a boolean) or a constant path, which the region stores into the object it builds. */
/* Whether v of an initializer body is its `this`: a field definition leaves the object it defines on in its register, so the next definition's object is that one. */
static int rg_fi_this(const Q2Func *q, Q2ValueId v, int depth) {
  int di;
  if (rg_is_this(q, v)) return 1;
  if ((int32_t)v < 0 || (int32_t)v >= q->nvalues || depth > 64) return 0;
  di = q->values[v].insn;
  if (di < 0 || di >= q->ninsns) return 0;
  if ((q->insns[di].rop == ROP_define_field || q->insns[di].rop == ROP_define_private || q->insns[di].rop == ROP_add_brand) && q->insns[di].nuse >= 1) return rg_fi_this(q, q->insns[di].use[0], depth + 1);
  if ((q->insns[di].rop == ROP_move || q->insns[di].rop == ROP_move_s || q->insns[di].rop == ROP_move_xfer) && q->insns[di].nuse >= 1) return rg_fi_this(q, q->insns[di].use[0], depth + 1);
  return 0;
}
typedef struct {
  int n;                  /* the public fields, in the order the initializer defines them */
  char nm[32][40];
  char val[32][64];       /* each one's value, as a C expression */
  int kind[32];           /* 0: an int32 iv, 1: a double dv, 2: another constant, 3: the constant path path[..npath] */
  int32_t iv[32];
  double dv[32];
  char path[32][4][40];
  int npath[32];
  int cslot[32];          /* kind 3: the initializer's cell its path starts at (a class's own name), else -1 (a global) */
} RFInit;
static int rg_field_init_vals(const RInst *I, const Q2Insn *in, RFInit *fi) {
  const JSAotGenFunc *tg[2];
  Q2Func q;
  int ok = 0, j, nd = 0;
  const Q2Func *fn = &I->q;
  const Q2Insn *cd;
  if (fi != NULL) fi->n = 0;
  if (in->rop != ROP_call_method || in->nuse < 2 || in->win_n != 0 || !rg_is_this(fn, in->use[1])) return 0;
  cd = (int32_t)in->use[0] >= 0 && (int32_t)in->use[0] < fn->nvalues && fn->values[rg_base(fn, in->use[0])].insn >= 0 ? &fn->insns[fn->values[rg_base(fn, in->use[0])].insn] : NULL;
  if (cd == NULL || cd->rop != ROP_get_var_ref) return 0;
  if (qjs_aot_bundle_targets(I->g, in->pc, tg, 2) != 1) return 0;
  memset(&q, 0, sizeof(q));
  if (q2_build(tg[0], &q) < 0 || !q.ok) { q2_free(&q); return 0; }
  ok = 1;
  for (j = 0; j < q.ninsns && ok; j++) {
    const Q2Insn *x = &q.insns[j];
    switch (x->rop) {
      case ROP_define_field: case ROP_define_private: {
        /* define_field obj, value; define_private dst, obj, key, value (a private field is named by its name's description, as the bundle resolved the key) */
        int priv = x->rop == ROP_define_private, oi = priv ? 1 : 0, vi = priv ? 3 : 1;
        int vb = x->nuse > vi ? rg_base(&q, x->use[vi]) : -1, di = vb >= 0 && vb < q.nvalues ? q.values[vb].insn : -1, k;
        const Q2Insn *d;
        char nm[40];
        double pn = 0;
        if ((!priv && getenv("QJS_AOT_REGION_NOFIELDINIT") != NULL) || fi == NULL || di < 0 || !rg_fi_this(&q, x->use[oi], 0) ||
            !(priv ? qjs_aot_bundle_private_name(tg[0], x->pc, nm, sizeof(nm)) : rg_atom(x, nm, sizeof(nm))) || fi->n >= 32 ||
            (priv && getenv("QJS_AOT_REGION_NOPRIVINIT") != NULL && q.insns[di].rop != ROP_load_undefined)) {
          if (getenv("QJS_AOT_REGION_WHY")) { int ov_ = x->nuse > oi ? (int)x->use[oi] : -1, oi_ = ov_ >= 0 && ov_ < q.nvalues ? q.values[ov_].insn : -9; fprintf(stderr, "why: fields initializer %s: define_field at pc %d: value def %d, this %d (object v%d insn %d rop %d block %d param %d)\n", tg[0]->name[0] ? tg[0]->name : "<anon>", x->pc, di, x->nuse > 0 && rg_is_this(&q, x->use[0]), ov_, oi_, oi_ >= 0 ? (int)q.insns[oi_].rop : -1, ov_ >= 0 ? q.values[ov_].block : -1, ov_ >= 0 ? q.values[ov_].param_of : -1); }
          ok = 0; break;
        }
        for (k = 0; k < fi->n; k++) if (strcmp(fi->nm[k], nm) == 0) ok = 0;   /* a name defined twice: the first definition decides the slot */
        d = &q.insns[di];
        k = fi->n;
        fi->kind[k] = 2;
        switch (d->rop) {
          case ROP_load_undefined: snprintf(fi->val[k], sizeof(fi->val[k]), "JS_UNDEFINED"); break;
          case ROP_load_null: snprintf(fi->val[k], sizeof(fi->val[k]), "JS_NULL"); break;
          case ROP_load_true: snprintf(fi->val[k], sizeof(fi->val[k]), "JS_TRUE"); break;
          case ROP_load_false: snprintf(fi->val[k], sizeof(fi->val[k]), "JS_FALSE"); break;
          case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32:
            if (d->narg < 2) { ok = 0; break; }
            fi->kind[k] = 0; fi->iv[k] = (int32_t)d->arg[1].val;
            snprintf(fi->val[k], sizeof(fi->val[k]), "JS_MKVAL(JS_TAG_INT, %d)", (int)fi->iv[k]);
            break;
          case ROP_load_const:
            /* a number of the pool (kept exactly as the engine would load it: an int entry stays an int, a double a double) */
            if (d->narg < 3 || d->arg[2].kind != 'c' || d->arg[1].val != REG_CONST_CPOOL || !qjs_aot_pool_num(tg[0], (uint32_t)d->arg[2].val, &pn)) { ok = 0; break; }
            if (qjs_aot_pool_tag(tg[0], (uint32_t)d->arg[2].val) == 1) {
              fi->kind[k] = 0; fi->iv[k] = (int32_t)pn;
              snprintf(fi->val[k], sizeof(fi->val[k]), "JS_MKVAL(JS_TAG_INT, %d)", (int)fi->iv[k]);
            } else if (pn == pn && pn != __builtin_inf() && pn != -__builtin_inf()) {
              fi->kind[k] = 1; fi->dv[k] = pn;
              snprintf(fi->val[k], sizeof(fi->val[k]), "__JS_NewFloat64(%a)", pn);
            } else ok = 0;
            break;
          default: {
            /* a constant path `G.f..` (a global, or the class's own name, then plain fields): the value the region holds for it, behind its facts */
            int pn_ = 0;
            if (!rg_trust_on() || getenv("QJS_AOT_REGION_NOFIELDPATH") != NULL || !rg_cpath(&q, vb, fi->path[k], &pn_) || pn_ < 1) { ok = 0; break; }
            {
              int b0_ = vb, d0_;
              /* the path's first link: walk the field reads down to the global read or the cell read */
              for (;;) {
                d0_ = b0_ >= 0 && b0_ < q.nvalues ? q.values[b0_].insn : -1;
                if (d0_ < 0) { ok = 0; break; }
                if (q.insns[d0_].rop == ROP_get_global) { fi->cslot[k] = -1; break; }
                if (q.insns[d0_].rop == ROP_get_var_ref) { fi->cslot[k] = q.insns[d0_].narg >= 2 ? (int)q.insns[d0_].arg[1].val : -1; if (fi->cslot[k] < 0) ok = 0; break; }
                {
                  int ou_ = q.insns[d0_].rop == ROP_get_private ? 1 : 0;   /* the object operand of the link */
                  if (q.insns[d0_].nuse <= ou_) { ok = 0; break; }
                  b0_ = rg_base(&q, q.insns[d0_].use[ou_]);
                }
              }
            }
            fi->npath[k] = pn_;
            fi->kind[k] = 3;
            break;
          }
        }
        if (!ok && getenv("QJS_AOT_REGION_WHY")) { char rn_[48]; e_rop_name((uint16_t)d->rop, rn_, sizeof(rn_)); fprintf(stderr, "why: fields initializer %s: .%s is set to a %s, not a constant\n", tg[0]->name[0] ? tg[0]->name : "<anon>", nm, rn_); }
        if (ok) { snprintf(fi->nm[k], sizeof(fi->nm[k]), "%s", nm); fi->n++; }
        nd++;
        break;
      }
      case ROP_add_brand: {
        /* the brand property: a field named by the instruction, undefined, defined on the object being built */
        char nm[40];
        int k;
        if (fi == NULL || x->nuse < 1 || !rg_fi_this(&q, x->use[0], 0) || !qjs_aot_bundle_private_name(tg[0], x->pc, nm, sizeof(nm)) || strncmp(nm, "#<brand:", 8) != 0 || fi->n >= 32) { ok = 0; break; }
        for (k = 0; k < fi->n; k++) if (strcmp(fi->nm[k], nm) == 0) ok = 0;
        if (!ok) break;
        k = fi->n;
        fi->kind[k] = 2;
        snprintf(fi->val[k], sizeof(fi->val[k]), "JS_UNDEFINED");
        snprintf(fi->nm[k], sizeof(fi->nm[k]), "%s", nm);
        fi->n++;
        nd++;
        break;
      }
      case ROP_load_undefined: case ROP_load_null: case ROP_load_true: case ROP_load_false: case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32: case ROP_load_const:
      case ROP_get_global: case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own: case ROP_get_private:
        /* a constant, or a link of a constant path, is only a defined field's value (checked at the define and below) */
        break;
      case ROP_get_var_ref: case ROP_load_this: case ROP_return_undefined: case ROP_move: case ROP_move_s: case ROP_local_uninit: case ROP_special_object: case ROP_branch_s: case ROP_var_ref_check: break;
      default:
        if (getenv("QJS_AOT_REGION_WHY")) { char rn_[48]; e_rop_name((uint16_t)x->rop, rn_, sizeof(rn_)); fprintf(stderr, "why: fields initializer %s: %s at pc %d is not a field definition\n", tg[0]->name[0] ? tg[0]->name : "<anon>", rn_, x->pc); }
        ok = 0;
    }
  }
  /* a constant that is used by anything but a field definition is not this pattern */
  for (j = 0; j < q.ninsns && ok; j++) {
    const Q2Insn *x = &q.insns[j];
    int u;
    for (u = 0; u < x->nuse && ok; u++) {
      int vb = rg_base(&q, x->use[u]), di = vb >= 0 && vb < q.nvalues ? q.values[vb].insn : -1;
      if (di < 0) continue;
      switch (q.insns[di].rop) {
        case ROP_load_null: case ROP_load_true: case ROP_load_false: case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32: case ROP_load_const:
          if (!((x->rop == ROP_define_field && u == 1) || (x->rop == ROP_define_private && u == 3)) && x->rop != ROP_move && x->rop != ROP_move_s) ok = 0;
          break;
        case ROP_get_global: case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own: case ROP_get_private:
          /* a link feeds the next link or the definition (a field read's value is never a call's callee or an operand of anything else here) */
          if (!((x->rop == ROP_define_field && u == 1) || (x->rop == ROP_define_private && u == 3)) && !((x->rop == ROP_get_field || x->rop == ROP_get_field_own || x->rop == ROP_get_field2 || x->rop == ROP_get_field2_own) && u == 0) &&
              x->rop != ROP_move && x->rop != ROP_move_s) ok = 0;
          break;
        default: break;
      }
    }
  }
  q2_free(&q);
  return ok && nd > 0;
}
static int rg_field_init_call(const RInst *I, const Q2Insn *in) {
  RFInit fi;
  return rg_field_init_vals(I, in, &fi);
}
static int rg_cons_seen(RCtx *c, const RInst *I, int pc, FILE *o) {
  RCons *K = &c->cons[I->cons - 1];
  char fn_[40];
  int n = 0, j;
  if (K->esc) return 1;
  if (K->site <= 0) return rg_fail(c, "pc %d: the constructed object is seen before it is complete (no single allocation site)", pc);
  while (n < 32 && qjs_aot_bundle_site_field_name(K->site, n, fn_, sizeof(fn_))) n++;
  for (j = 0; j < n; j++) {
    int ni;
    if (!qjs_aot_bundle_site_field_name(K->site, j, fn_, sizeof(fn_))) break;
    for (ni = 0; ni < K->nn && strcmp(K->names[ni], fn_) != 0; ni++) {}
    if (ni == K->nn || !(K->seen & (1u << ni))) return rg_fail(c, "pc %d: the constructed object is seen before .%s is stored", pc, fn_);
  }
  K->esc = 1;
  if (c->emit && K->direct) rg_emit_filled(c, o, I->cons - 1);
  return 1;
}

static int rg_carried(const Q2Func *fn, Q2ValueId v0);
/* Whether the value v of instance ii (or the result it becomes in the instances above) can be carried over a back edge: the object a construct or pop leaves in the
   region's slot is replaced when the site runs again, which is safe only if nothing borrowed from it is still live then. */
/* Whether value v of fn (a copy of it, or a block parameter it is passed to) is what fn returns. */
static int rg_returned(const Q2Func *fn, Q2ValueId v0) {
  uint8_t *in;
  int changed = 1, i, b, s, j, ret = 0;
  if ((int32_t)v0 < 0 || (int32_t)v0 >= fn->nvalues) return 1;
  in = calloc((size_t)fn->nvalues, 1);
  if (in == NULL) return 1;
  in[v0] = 1;
  while (changed) {
    changed = 0;
    for (i = 0; i < fn->ninsns; i++) {
      const Q2Insn *d = &fn->insns[i];
      if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1 && d->ndef >= 1 && in[d->use[0]] && !in[d->def[0]]) { in[d->def[0]] = 1; changed = 1; }
    }
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      for (s = 0; s < B->nsucc; s++) {
        const Q2Block *T = &fn->blocks[B->succ_block[s]];
        for (j = 0; j < B->nedge_args[s] && j < T->nparams; j++)
          if (in[B->edge_arg[s][j]] && !in[T->param_val[j]]) { in[T->param_val[j]] = 1; changed = 1; }
      }
    }
  }
  for (i = 0; i < fn->ninsns && !ret; i++) if (fn->insns[i].rop == ROP_return && fn->insns[i].nuse >= 1 && in[fn->insns[i].use[0]]) ret = 1;
  free(in);
  return ret;
}

/* Whether the object a site of instance ii makes (value v) can still be live when the site runs again: within one run of ii only when the site is in a
   loop of ii and the value is carried over a back edge; in a later run (ii expanded in a loop above) only when ii returns it and the caller keeps it so. */
/* Whether the block that defines value v of fn lies in a loop of fn. The instance flag `curloop` is set while a block is being emitted, which is after the stack-object decision
   asks: for a construct directly in a loop of the root function it was still 0 there, and an object carried over the back edge was taken for one that is not. */
static int rg_val_in_loop(const Q2Func *fn, int v) {
  if (v < 0 || v >= fn->nvalues) return 1;
  return rg_in_loop(fn, fn->values[v].block);
}
static int rg_carried_up(RCtx *c, int ii, int v) {
  for (;;) {
    RInst *I = c->in[ii];
    if (rg_trust_on()) {
      if ((I->curloop || (getenv("QJS_AOT_KO_CURLOOP") == NULL && rg_val_in_loop(&I->q, v))) && rg_carried(&I->q, (Q2ValueId)v)) return 1;
      if (ii == 0 || I->par < 0 || !rg_returned(&I->q, (Q2ValueId)v)) return 0;
    } else {
      if (rg_carried(&I->q, (Q2ValueId)v)) return 1;
      if (ii == 0 || I->par < 0) return 0;
    }
    v = I->par_dv;
    ii = I->par;
    if (rg_trust_on() && rg_carried(&c->in[ii]->q, (Q2ValueId)v)) return 1;
  }
}

/* Retention: a value parked in the owned list stays there to the end of the region. In a loop that grows without bound (a construct per iteration, carried one iteration
   and dropped the next). A loop whose carried object values are all made by the region itself (a construct, a literal, null/numbers, or the loop's own parameters)
   frees, at its back edge, the entries parked since the loop was entered that none of the loop's parameters still holds. Any carried value of another origin (a field read,
   a call result, an argument) may point into one of the parked objects, so such a loop keeps the old rule. */
static int rg_srcok(const Q2Func *fn, int T, Q2ValueId a, uint8_t *seen, int depth) {
  const Q2Value *v;
  int b, s;
  if ((int32_t)a < 0 || (int32_t)a >= fn->nvalues || depth > 16) return 0;
  v = &fn->values[a];
  if (!(v->type & (Q2_T_STR | Q2_T_OBJ | Q2_T_FUNC | Q2_T_SYMBOL | Q2_T_BIGINT)) || v->is_const) return 1;
  /* made before the loop was entered: it cannot point at an object parked in the loop */
  if (v->block >= 0 && v->block < fn->nblocks && v->block != T && fn->rpo_pos[v->block] >= 0 && fn->rpo_pos[v->block] < fn->rpo_pos[T]) return 1;
  if (seen[a]) return 1;
  seen[a] = 1;
  if (v->param_of >= 0) {
    int found = 0;
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (s = 0; s < B->nsucc; s++) {
        if (B->succ_block[s] != v->block || v->param_of >= B->nedge_args[s]) continue;
        if (fn->rpo_pos[b] < fn->rpo_pos[T]) continue;   /* from outside the loop */
        found = 1;
        if (!rg_srcok(fn, T, B->edge_arg[s][v->param_of], seen, depth + 1)) return 0;
      }
    }
    return 1;   /* every incoming edge is from outside the loop (or the parameter has none in the loop) */
  }
  if (v->insn < 0 || v->insn >= fn->ninsns) return 0;
  {
    const Q2Insn *d = &fn->insns[v->insn];
    { int q_; for (q_ = 0; q_ < g_nmatdef; q_++) if (g_matdef_fn[q_] == fn && g_matdef_v[q_] == (int)a) return 1; }   /* a heap object made of a stack object of the region */
    if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1) return rg_srcok(fn, T, d->use[0], seen, depth + 1);
    /* arithmetic and bit operations (the fused increments and branches included) give primitives (a number, a string, a bigint), never an object */
    {
      char nm_[48];
      e_rop_name((uint16_t)d->rop, nm_, sizeof(nm_));
      if (!strncmp(nm_, "add", 3) || !strncmp(nm_, "sub", 3) || !strncmp(nm_, "mul", 3) || !strncmp(nm_, "div", 3) || !strncmp(nm_, "mod", 3) || !strncmp(nm_, "inc", 3) ||
          !strncmp(nm_, "dec", 3) || !strncmp(nm_, "bit", 3) || !strncmp(nm_, "shl", 3) || !strncmp(nm_, "sar", 3) || !strncmp(nm_, "shr", 3) || !strncmp(nm_, "neg", 3) ||
          !strncmp(nm_, "not", 3) || !strncmp(nm_, "binary", 6) || !strncmp(nm_, "to_numeric", 10) || !strncmp(nm_, "plus", 4))
        return 1;
    }
    return d->rop == ROP_construct || d->rop == ROP_new_object || d->rop == ROP_object_template || d->rop == ROP_array_from || d->rop == ROP_array_const;
  }
}
/* Whether the back edges of loop header T of fn may free what was parked since the loop was entered: T is entered by a forward edge (so the mark can be taken there) and
   every value that reaches one of its parameters is made by the region. */
static int rg_compact_ok(const Q2Func *fn, int T) {
  int b, s, j, fwd = 0, any = 0;
  uint8_t *seen;
  const Q2Block *H;
  if (T <= 0 || T >= fn->nblocks || fn->rpo_pos == NULL || getenv("QJS_AOT_REGION_NOCOMPACT") != NULL) return 0;
  H = &fn->blocks[T];
  seen = calloc((size_t)fn->nvalues + 1, 1);
  if (seen == NULL) return 0;
  for (b = 0; b < fn->nblocks; b++) {
    const Q2Block *B = &fn->blocks[b];
    if (fn->rpo_pos[b] < 0) continue;
    for (s = 0; s < B->nsucc; s++) {
      if (B->succ_block[s] != T) continue;
      if (fn->rpo_pos[T] > fn->rpo_pos[b]) { fwd = 1; continue; }   /* an edge from outside the loop: its values were made before it */
      for (j = 0; j < B->nedge_args[s] && j < H->nparams; j++) {
        any = 1;
        if (!rg_srcok(fn, T, B->edge_arg[s][j], seen, 0)) { if (getenv("QJS_AOT_REGION_WHY")) { const Q2Value *v_ = &fn->values[B->edge_arg[s][j]]; fprintf(stderr, "compact: block %d param %d from block %d: value %d type 0x%x param_of %d insn %d rop %d refused\n", T, j, b, (int)B->edge_arg[s][j], (unsigned)v_->type, v_->param_of, v_->insn, v_->insn >= 0 && v_->insn < fn->ninsns ? (int)fn->insns[v_->insn].rop : -1); if (v_->insn >= 0 && v_->insn < fn->ninsns) { char rn_[48]; e_rop_name(fn->insns[v_->insn].rop, rn_, sizeof(rn_)); fprintf(stderr, "compact:   defined by %s\n", rn_); } } free(seen); return 0; }
      }
    }
  }
  free(seen);
  return fwd && any;
}
static void rg_note_park(RCtx *c, int ii) {
  int guard = 0;
  while (ii >= 0 && ii < 256 && guard++ < 64) { c->park[ii] = 1; if (ii == 0 || c->in[ii] == NULL) break; ii = c->in[ii]->par; }
}
static int rg_cmk_id(RCtx *c, int ii, int T) {
  int i;
  for (i = 0; i < c->ncmk; i++) if (c->cmk_ii[i] == ii && c->cmk_t[i] == T) return i;
  if (c->ncmk >= 48) return -1;
  c->cmk_ii[c->ncmk] = ii;
  c->cmk_t[c->ncmk] = T;
  return c->ncmk++;
}

/* The construct record of (instance, pc), made on first use. */
static int rg_cons(RCtx *c, int inst, int pc) {
  int i;
  for (i = 0; i < c->ncons; i++) if (c->cons[i].inst == inst && c->cons[i].pc == pc) return i;
  if (c->ncons >= RG_MAXC) return -1;
  memset(&c->cons[c->ncons], 0, sizeof(RCons));
  c->cons[c->ncons].inst = inst;
  c->cons[c->ncons].pc = pc;
  return c->ncons++;
}

/* The elements an empty array made at `mk` (value `dv`) receives from the pushes of its function, on average over the profiled run and at most RG_PUSH_ROOM: the pushes
   the profile counted, over the function's entries. 0 when the array is made in a loop (its count is not the entries') or nothing is pushed to it. */
#define RG_PUSH_ROOM 16
int qjs_aot_prof_callees(const uint8_t dg[16], int pc, int *n, char hex[4][33], int kind[4], unsigned long long hits[4]);
static unsigned rg_push_room(const RInst *I, const Q2Insn *mk, int dv) {
  extern unsigned long long qjs_aot_prof_site_calls(const uint8_t dg[16], int next_pc);
  extern unsigned long long qjs_aot_prof_entries(const uint8_t dg[16]);
  unsigned long long pushed = 0, ent;
  int k;
  if (I->g == NULL || I->curloop || mk->own != 0 || getenv("QJS_AOT_REGION_NOPUSHROOM") != NULL) return 0;
  ent = qjs_aot_prof_entries(I->g->digest);
  if (ent == 0) return 0;
  for (k = 0; k < I->q.ninsns; k++) {
    const Q2Insn *x = &I->q.insns[k];
    char callee[4][33];
    unsigned long long hits[4];
    int kind[4], n = 0;
    if (x->rop != ROP_call_method || x->nuse < 2 || (int)x->use[1] != dv || x->win_n != 1) continue;
    if (!qjs_aot_prof_callees(I->g->digest, x->next, &n, callee, kind, hits) || n != 1 || kind[0] != 2 || strcmp(callee[0], "js_array_push:0") != 0) continue;
    pushed += qjs_aot_prof_site_calls(I->g->digest, x->next);
  }
  pushed = (pushed + ent - 1) / ent;
  return pushed > RG_PUSH_ROOM ? RG_PUSH_ROOM : (unsigned)pushed;
}

/* `arr.push(x)` with no resolved target: the builtin, on an array in the engine's plain form (the helper tests it: initial array shape, length == count,
   standard array prototype), where Array.prototype.push is the builtin by a fact of the region's word. The helper writes nothing unless it succeeds, and
   its growth path runs no JavaScript, so a miss leaves before any effect. */
static void rg_amut_note(RCtx *c, const RInst *I, int base);
static int rg_push(RCtx *c, int ii, const Q2Insn *call, char (*rootcur)[40], const Q2Func *root, int exit_pc) {
  if (c->emit) rg_mark_eff(c, ii);
  if (!c->emit) { c->arr_mut = 1; c->arr_grow = 1; rg_amut_note(c, c->in[ii], (int)call->use[1]); }
  RInst *I = c->in[ii];
  int gi = rg_guard(c, I->id, (int)call->use[1], call->pc, 1, "push");
  FILE *o = c->o;
  if (gi < 0) return rg_fail(c, "too many guards");
  c->gd[gi].intr = 1;
  if (c->emit) {
    char xl2[32];
    rg_xlabel(c, rg_xit_x(c, ii, exit_pc), call->pc, "push", xl2, sizeof(xl2));
    fprintf(o, "    { /* %s.push() at pc %d */\n", I->pfx, call->pc);
    /* (TRUST: the builtin and the facts that it stays the one found were bound at the region's init) */
    if (!rg_trust_on()) fprintf(o, "      if (__builtin_expect(!rg_sk_%s_%d, 0)) { if (rg_learn_%s_%d(ctx, %sv%u) < 0) goto %s; rg_sk_%s_%d = 1; }\n", c->hex, gi, c->hex, gi, I->pfx, (unsigned)call->use[1], xl2, c->hex, gi);
    /* An Array that lives in the region's frame (a stack object) is pushed to by this same helper: a push past its inline room goes to the engine's growth, expand_fast_array,
       which for an inline-valued Array allocates a NEW heap element block, copies, and clears values_inline; it never reallocs or frees the inline room or the object itself.
       qjs_aot_stack_release / _migrate free that heap block. So no exit is needed for growth. */
    fprintf(o, "      { JSValue o_; if (__builtin_expect(!q2_array_push1(ctx, rg_pf_%s, %sv%u, %sv%u, &o_), 0)) goto %s; %sv%u = o_; }\n    }\n",
            c->hex, I->pfx, (unsigned)call->use[1], I->pfx, (unsigned)call->win_val[0], xl2, I->pfx, (unsigned)call->def[0]);
  }
  return 1;
}

/* Whether the value v of fn, a copy of it or a block parameter it is passed to can be carried over a back edge (so it may be live when the code that made it runs again). */
static const Q2Func *g_mskip_fn[4];   /* where an object is moved to the heap, left out of a carried test: (kind, a, b, value) = (0, block, successor, argument) of an edge or (1, insn, -, result) of a move */
static int g_mskip[4][4], g_nmskip;
static int rg_carried(const Q2Func *fn, Q2ValueId v0) {
  uint8_t *in;
  int changed = 1, i, b, s, j, carried = 0;
  if ((int32_t)v0 < 0 || (int32_t)v0 >= fn->nvalues) return 1;
  in = calloc((size_t)fn->nvalues, 1);
  if (in == NULL) return 1;
  in[v0] = 1;
  while (changed) {
    changed = 0;
    for (i = 0; i < fn->ninsns; i++) {
      const Q2Insn *d = &fn->insns[i];
      if ((d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) && d->nuse >= 1 && d->ndef >= 1 && in[d->use[0]] && !in[d->def[0]]) {
        int q_;
        for (q_ = 0; q_ < g_nmskip && !(g_mskip_fn[q_] == fn && g_mskip[q_][0] == 1 && g_mskip[q_][1] == i); q_++) {}
        if (q_ < g_nmskip) continue;
        in[d->def[0]] = 1; changed = 1;
      }
    }
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (s = 0; s < B->nsucc; s++) {
        const Q2Block *T = &fn->blocks[B->succ_block[s]];
        for (j = 0; j < B->nedge_args[s] && j < T->nparams; j++) {
          if (!in[B->edge_arg[s][j]]) continue;
          {
            int q_;
            for (q_ = 0; q_ < g_nmskip && !(g_mskip_fn[q_] == fn && g_mskip[q_][0] == 0 && g_mskip[q_][1] == b && g_mskip[q_][2] == s && g_mskip[q_][3] == (int)B->edge_arg[s][j]); q_++) {}
            if (q_ < g_nmskip) continue;
          }
          if (fn->rpo_pos != NULL && fn->rpo_pos[B->succ_block[s]] <= fn->rpo_pos[b]) carried = 1;
          if (!in[T->param_val[j]]) { in[T->param_val[j]] = 1; changed = 1; }
        }
      }
    }
  }
  free(in);
  return carried;
}

/* `arr.pop()`: the element moves out of the array and the region owns it (`rn_K`) until the site runs again or the region ends. That is safe only when the value
   cannot be live when the site runs again: the caller checks, at the root, that it is not carried over a back edge. */
static int rg_pop(RCtx *c, int ii, const Q2Insn *call, char (*rootcur)[40], const Q2Func *root, int exit_pc) {
  if (c->emit) rg_mark_eff(c, ii);
  if (!c->emit) { c->arr_mut = 1; c->arr_grow = 1; rg_amut_note(c, c->in[ii], (int)call->use[1]); }
  RInst *I = c->in[ii];
  /* an element still live when the site runs again (carried over a loop edge) is parked in the owned list, as a construct's object is, instead of released */
  int held_ = (I->ploop || I->curloop) && (getenv("QJS_AOT_REGION_PARKALL") != NULL || rg_carried_up(c, ii, (int)call->def[0]));
  if (held_) rg_note_park(c, ii);
  int gi = rg_guard(c, I->id, (int)call->use[1], call->pc, 1, "pop"), ki;
  FILE *o = c->o;
  if (gi < 0) return rg_fail(c, "too many guards");
  c->gd[gi].intr = 1;
  ki = rg_cons(c, I->id, call->pc);
  if (ki < 0) return rg_fail(c, "too many constructs");
  c->cons[ki].kind = 2;
  c->npop++;
  if (c->emit) {
    char xl2[32], rel_[96];
    snprintf(rel_, sizeof(rel_), held_ ? "rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, rn_%d)" : "JS_FreeValue(ctx, rn_%d)", ki);
    rg_xlabel(c, rg_xit_x(c, ii, exit_pc), call->pc, "pop", xl2, sizeof(xl2));
    fprintf(o, "    { /* %s.pop() at pc %d */\n", I->pfx, call->pc);
    if (held_) fprintf(o, "      if (__builtin_expect(rgon_ >= RG_OWNCAP, 0)) goto %s;\n", xl2);
    if (!rg_trust_on()) fprintf(o, "      if (__builtin_expect(!rg_sk_%s_%d, 0)) { if (rg_learn_%s_%d(ctx, %sv%u) < 0) goto %s; rg_sk_%s_%d = 1; }\n", c->hex, gi, c->hex, gi, I->pfx, (unsigned)call->use[1], xl2, c->hex, gi);
    fprintf(o, "      { JSValue o_; if (__builtin_expect(!q2_array_pop0(ctx, rg_pp_%s, %sv%u, &o_), 0)) goto %s; %s; rn_%d = o_; %sv%u = o_; }\n    }\n",
            c->hex, I->pfx, (unsigned)call->use[1], xl2, rel_, ki, I->pfx, (unsigned)call->def[0]);
  }
  return 1;
}

/* The value of an instruction that loads a constant int from 1 to max, else 0. */
static int rg_small_const(const Q2Func *fn, int v, int max) {
  const Q2Insn *d;
  v = rg_base(fn, v);
  if (v < 0 || v >= fn->nvalues || fn->values[v].insn < 0) return 0;
  d = &fn->insns[fn->values[v].insn];
  if ((d->rop != ROP_load_i8 && d->rop != ROP_load_i8_s && d->rop != ROP_load_i32) || d->narg < 2 || d->arg[1].val < 1 || d->arg[1].val > max) return 0;
  return (int)d->arg[1].val;
}
/* The C statement that moves the stack object of construct kq to the heap (its heap object lands in sks_m[ss]) and parks the heap objects in the owned list: with the stack child its
   field holds when that is alive (qjs_aot_stack_migrate_child), else alone. A failure leaves with the exception. */
static void rg_mig_stmt(const RCtx *c, int kq, char *buf, size_t cap) {
  const RCons *Kq = &c->cons[kq];
  if (Kq->chi > 0) {
    int cq = Kq->chi - 1;
    snprintf(buf, cap, "{ JSValue ha_; if (sk_%d) { JSValue hc_; if (!qjs_aot_stack_migrate_child(ctx, SKV_%d, SKV_%d, &sks_m[%d], &hc_)) { RG_FREE_OWNED(); return JS_EXCEPTION; } sk_%d = 0; rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, hc_); } "
                   "else if (!qjs_aot_stack_migrate(ctx, SKV_%d, JS_UNDEFINED, &sks_m[%d], &ha_)) { RG_FREE_OWNED(); return JS_EXCEPTION; } sk_%d = 0; rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, sks_m[%d]);",
            cq, kq, cq, Kq->ss, cq, kq, Kq->ss, kq, Kq->ss);
  } else
    snprintf(buf, cap, "{ JSValue ha_; if (!qjs_aot_stack_migrate(ctx, SKV_%d, JS_UNDEFINED, &sks_m[%d], &ha_)) { RG_FREE_OWNED(); return JS_EXCEPTION; } sk_%d = 0; rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, sks_m[%d]);", kq, Kq->ss, kq, Kq->ss);
}
/* The text that releases the stack object of construct k0 and its Array (a no-op when neither is alive). */
static void rg_sk_release_text(RCtx *c, int k0, RStr *out) {
  int k1 = c->cons[k0].sk_pair;
  if (c->cons[k0].lone) { rs_add(out, "if (sk_%d) { qjs_aot_stack_release(ctx, JS_UNDEFINED, SKV_%d); sk_%d = 0; } ", k0, k0, k0); return; }
  if (k1 >= 0) rs_add(out, "if (sk_%d || sk_%d) { qjs_aot_stack_release(ctx, sk_%d ? SKV_%d : JS_UNDEFINED, sk_%d ? SKV_%d : JS_UNDEFINED); sk_%d = 0; sk_%d = 0; } ", k0, k1, k0, k0, k1, k1, k0, k1);
  else if (c->cons[k0].fref == 0 && getenv("QJS_AOT_REGION_MASKCHECK") == NULL && getenv("QJS_AOT_REGION_NOINLREL") == NULL) rs_add(out, "if (sk_%d) { rg_skrel0(ctx, SKV_%d); sk_%d = 0; } ", k0, k0, k0);
  else if (c->cons[k0].fref != ~0u && (c->cons[k0].fref >> 8) == 0 && getenv("QJS_AOT_REGION_MASKCHECK") == NULL && getenv("QJS_AOT_REGION_NOINLREL") == NULL) rs_add(out, "if (sk_%d) { rg_skrelm(ctx, SKV_%d, %uu); sk_%d = 0; } ", k0, k0, c->cons[k0].fref, k0);
  else if (c->cons[k0].fref != ~0u) rs_add(out, "if (sk_%d) { qjs_aot_stack_release_m(ctx, SKV_%d, %uu); sk_%d = 0; } ", k0, k0, c->cons[k0].fref, k0);
  else rs_add(out, "if (sk_%d) { qjs_aot_stack_release(ctx, SKV_%d, JS_UNDEFINED); sk_%d = 0; } ", k0, k0, k0);
}
/* The objects the region's constructs made (`rn_K`) belong to the region until it returns or leaves: whoever kept one took a reference of its own. */
static void rg_free_owned(RCtx *c, FILE *o, const char *ind) {
  int k;
  for (k = 0; k < c->ncons; k++) {
    if (!c->cons[k].stack) fprintf(o, "%sJS_FreeValue(ctx, rn_%d);\n", ind, k);
  }
  /* the stack blocks are released as pairs (they are the region's frame); once migrated, the heap objects are the region's */
  if (c->nss > 0) fprintf(o, "%srg_skr_%s(ctx, &sks_b[0][0], sks_on, sks_h);\n", ind, c->hex);
  if (rg_trust_on()) fprintf(o, "%sif (rgon_) rg_own_free(ctx, rgo_, rgon_, rgoc_ > 0);\n", ind);
}

/* Emit the dispatch of a call pair and the expansion of its targets. */
/* Whether the root's value named `cv` is its `this` or an argument as the frame holds it: a reference the caller's frame keeps for the whole run (the root
   never writes an argument and makes no `arguments` object, so the slot is not replaced while the region runs). */
static int rg_frame_owned(const Q2Func *fn, const char *cv) {
  unsigned vn;
  int i, di;
  if (sscanf(cv, "r0_v%u", &vn) != 1 || (int)vn >= fn->nvalues) return 0;
  di = fn->values[vn].insn;
  if (di < 0 || di >= fn->ninsns) return 0;
  if (fn->insns[di].rop == ROP_load_this) return 1;
  if (fn->insns[di].rop != ROP_get_arg && fn->insns[di].rop != ROP_get_arg2) return 0;
  for (i = 0; i < fn->ninsns; i++) {
    uint16_t r = fn->insns[i].rop;
    if (r == ROP_put_arg || r == ROP_put_arg_xfer || r == ROP_special_object) return 0;
  }
  return 1;
}
/* An argument the root never replaces is the same value on every pass: it is invariant, and its origin is a local read once at the region's entry, so the checks on it are made there. */
static void rg_arg_inv(RCtx *c, const Q2Func *fn, const char *nm, int slot) {
  char ex[24];
  if (!rg_frame_owned(fn, nm)) return;
  rg_inv_add(c, nm);
  snprintf(ex, sizeof(ex), "rgarg_%d", slot);
  if (!rg_hoist_on(c)) return;
  if (strstr(c->hoist.p ? c->hoist.p : "", ex) == NULL) rs_add(&c->hoist, "    JSValue rgarg_%d = E_SEL(%d < f_argc, f_argv[%d], JS_UNDEFINED);\n", slot, slot, slot);
  rg_orig_set(c, nm, ex);
}

/* Whether the value named `cv` (C text of a region value) is kept alive for the region's whole run by something the callee cannot release: the
   root's `this` and arguments (the caller's frame holds them), the object of a construct of the region (its slot rn_K), or, in an inlined frame,
   its `this` or an argument that is one of those in the frame that expanded it. */
static int rg_held_name(RCtx *c, const char *cv, int depth) {
  int n, k;
  unsigned m;
  RInst *A;
  const Q2Insn *d;
  if (depth > 16) return 0;
  if (strcmp(cv, "f_this") == 0) return 1;
  for (k = 0; k < c->nownres; k++) if (strcmp(c->ownres[k], cv) == 0) return 1;   /* the result of an out-of-line call: in the owned list since the call */
  if (sscanf(cv, "rn_%d", &n) == 1) return 1;
  if (sscanf(cv, "r%d_v%u", &n, &m) != 2 || n < 0 || n >= c->nin_total || c->in[n] == NULL) return 0;
  A = c->in[n];
  {
    char px[16];
    snprintf(px, sizeof(px), "r%d_", n);
    if (strcmp(px, A->pfx) != 0) return 0;
  }
  if ((int)m >= A->q.nvalues || A->q.values[m].insn < 0 || A->q.values[m].insn >= A->q.ninsns) return 0;
  d = &A->q.insns[A->q.values[m].insn];
  if (d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) {
    char nx[24];
    if (d->nuse < 1) return 0;
    snprintf(nx, sizeof(nx), "%sv%u", A->pfx, (unsigned)d->use[0]);
    return rg_held_name(c, nx, depth + 1);
  }
  /* the object of a construct is held by the site's slot (rn_K) or, carried round a loop, parked in the owned list; nothing but the region's end releases either */
  if (d->rop == ROP_construct) return 1;
  /* an inlined call's result is the value its callee returns: held when every arm's returned value is */
  if (d->rop == ROP_call_method || d->rop == ROP_call) {
    int kk, cnt = 0;
    for (kk = 1; kk < c->nin_total; kk++) {
      int jj, ret = -1, nret = 0;
      char rn[24];
      if (c->in[kk] == NULL || c->in[kk]->par != n || c->in[kk]->par_call_pc != d->pc) continue;
      cnt++;
      if (c->in[kk]->ool || c->in[kk]->g == NULL) return 0;
      for (jj = 0; jj < c->in[kk]->q.ninsns; jj++) if (c->in[kk]->q.insns[jj].rop == ROP_return) { ret = jj; nret++; }
      if (nret != 1 || c->in[kk]->q.insns[ret].nuse < 1) return 0;
      snprintf(rn, sizeof(rn), "%sv%u", c->in[kk]->pfx, (unsigned)c->in[kk]->q.insns[ret].use[0]);
      if (!rg_held_name(c, rn, depth + 1)) return 0;
    }
    return cnt > 0;
  }
  /* the receiver half of a method read is the holder itself */
  if ((d->rop == ROP_get_this_field2 || d->rop == ROP_get_field2 || d->rop == ROP_get_field2_own) && d->ndef >= 2 && d->def[1] == (Q2ValueId)m) {
    char hn[24];
    if (d->rop == ROP_get_this_field2) snprintf(hn, sizeof(hn), "%s", A->self);
    else if (d->nuse >= 1) snprintf(hn, sizeof(hn), "%sv%u", A->pfx, (unsigned)d->use[0]);
    else return 0;
    return rg_held_name(c, hn, depth + 1);
  }
  if (d->rop == ROP_load_this) return n == 0 ? 1 : rg_held_name(c, A->self, depth + 1);
  if (d->rop != ROP_get_arg && d->rop != ROP_get_arg2) return 0;
  for (k = 0; k < A->q.ninsns; k++) {
    uint16_t r = A->q.insns[k].rop;
    if (r == ROP_put_arg || r == ROP_put_arg_xfer || r == ROP_special_object) return 0;
  }
  if (n == 0) return 1;
  k = d->rop == ROP_get_arg2 && d->ndef >= 2 && d->def[1] == (Q2ValueId)m ? (d->narg >= 4 ? (int)d->arg[3].val : -1) : (d->narg >= 2 ? (int)d->arg[1].val : -1);
  if (k < 0) return 0;
  if (k >= A->nargs) return 1;   /* an argument the call did not pass: undefined */
  return rg_held_name(c, A->arg[k], depth + 1);
}

/* The root's pc a call in instance ii stands at for a backtrace: the call's own pc in the root, else the root call the inlined chain hangs from. */
/* Whether instruction `pc` of instance `ii`, or a call that reaches it from an enclosing instance, runs inside a try body or a finally block (a control entry is on the stack). A call made out of line there
   can throw, and the exception belongs to that frame's handlers, which the region does not model: the region is refused. */
static int rg_in_try(RCtx *c, int ii, int pc) {
  int k = ii, p = pc, guard = 0;
  while (k >= 0 && guard++ < 32) {
    const RInst *J = c->in[k];
    if (J->ctlb != NULL) {
      int ix = rg_insn_at(&J->q, p);
      if (ix < 0 || J->ctlb[ix].n > 0) return 1;
    }
    if (k == 0) break;
    p = J->par_call_pc;
    k = J->par;
  }
  return 0;
}
static void rg_emit_cap(RCtx *c, int ii, int pc, FILE *o) {
  int k = ii, rpc = pc;
  if (rg_in_try(c, ii, pc)) { rg_fail(c, "pc %d: a call made out of line inside a try body (its exception is not modelled)", pc); c->bad = 1; }
  while (k > 0 && c->in[k]->par > 0) k = c->in[k]->par;
  if (k > 0) rpc = c->in[k]->par_call_pc;
  fprintf(o, "        *(const uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_CAP_IP) = *(const uint8_t *const *)(*(uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_B) + QJS_AOT_OFF_FNBC_REGVM_CODE) + %d;\n", rpc);
  /* A call out of inlined code: the inlined frames between the root and the caller have no frame of their own, so for the length of the call each is
     published as a frame record (its function and the pc of the call it is in), outermost first, as an exit's chain would build them. Without them a
     backtrace taken in the callee went from the callee straight to the root. rg_emit_uncap takes them off after the call. */
  {
    int pth[RG_MAXD], np = 0, j;
    for (k = ii; k > 0 && np < RG_MAXD; k = c->in[k]->par) pth[np++] = k;
    if (np > 0) {
      if (np > c->max_ifr) c->max_ifr = np;
      for (j = np - 1; j >= 0; j--)
        fprintf(o, "        rg_ifr_[%d] = (JSAotFlRec){ E_FL_PREV(ctx), (JSObject *)(%s), %d, 0, NULL, NULL, 0, 0, f }; E_FL_PUSH(ctx, rg_ifr_[%d]);\n",
                np - 1 - j, c->in[pth[j]]->co, j == 0 ? pc : c->in[pth[j - 1]]->par_call_pc, np - 1 - j);
    }
  }
}
/* After the call rg_emit_cap set up: the inlined frames' records come off, innermost first. */
static void rg_emit_uncap(RCtx *c, int ii, FILE *o) {
  int k, np = 0;
  for (k = ii; k > 0 && np < RG_MAXD; k = c->in[k]->par) np++;
  while (np-- > 0) fprintf(o, "          E_FL_POP(ctx, rg_ifr_[%d]);\n", np);
}

/* Before an out-of-line call (TRUST): every value a frame on the path still uses after the call (the call itself in instance ii, the call that
   expanded each frame above) is a borrow the callee could free, so each gets a reference held to the region's end. */
/* The text that makes a virtual stack object's block real (its fields are written from the registers that hold them), as an exit does before it moves anything. */
static void rg_vmat_text(RCtx *c, int k0, RStr *out) {
  int j0;
  if (getenv("QJS_AOT_REGION_VFCHECK") != NULL) rs_add(out, "    if (sk_%d) rg_vmat_%s_%d(ctx, skb_%d, vs_%d", k0, c->hex, k0, k0, k0);
  else rs_add(out, "    if (vk_%d) { sk_%d = 1; vk_%d = 0; rg_vmat_%s_%d(ctx, skb_%d, vs_%d", k0, k0, k0, c->hex, k0, k0, k0);
  for (j0 = 0; j0 < c->cons[k0].nn; j0++) rs_add(out, ", vf_%d_%d", k0, j0);
  rs_add(out, getenv("QJS_AOT_REGION_VFCHECK") != NULL ? ");\n" : "); }\n");
}
/* The stack objects lent at the call (instruction `at` of instance ii): their container constructs, and for each the stack child it holds. Before the call a virtual one is made real, the callee
   reads the blocks; after it a block whose shape is NULL was moved to the heap by the callee (the forward word holds the heap object): the region takes the reference into its owned list and
   forgets the block. Returns how many were lent; `pre` and `post` get the text, `need` the lent parameters of the callee the call assumes. */
static int rg_lend_text(RCtx *c, int ii, int at, RStr *pre, RStr *post, unsigned *need) {
  int ki, m, n = 0;
  *need = 0;
  for (ki = 0; ki < c->ncons; ki++) {
    const RCons *K = &c->cons[ki];
    if (!K->stack || K->kind != 0) continue;
    for (m = 0; m < K->nls; m++) {
      int ch = K->chi > 0 ? K->chi - 1 : -1;
      if (K->ls[m][0] != ii || K->ls[m][1] != at) continue;
      if (K->virt || K->sk_pair >= 0) return -1;
      *need |= 1u << K->ls[m][3];
      if (ch >= 0 && c->cons[ch].virt) rg_vmat_text(c, ch, pre);
      if (getenv("QJS_AOT_REGION_BORROWRT") != NULL) {
        /* the run-time BORROWCHECK: a lent block that is still a block after the call (the callee did not move it) holds exactly the owner's reference: nothing kept it, and the child's either */
        rs_add(post, "        if (sk_%d && *(const void *const *)((const char *)JS_VALUE_GET_PTR(SKV_%d) + QJS_AOT_OFF_JSOBJECT_SHAPE) != NULL && *(const int *)((const char *)JS_VALUE_GET_PTR(SKV_%d) - 4) != (1 << 30)) { fprintf(stderr, \"BORROWCHECK: a lent block was kept (refcount %%d)\\n\", *(const int *)((const char *)JS_VALUE_GET_PTR(SKV_%d) - 4) - (1 << 30)); abort(); }\n", ki, ki, ki, ki);
        if (ch >= 0) rs_add(post, "        if (sk_%d && sk_%d && *(const void *const *)((const char *)JS_VALUE_GET_PTR(SKV_%d) + QJS_AOT_OFF_JSOBJECT_SHAPE) != NULL && *(const int *)((const char *)JS_VALUE_GET_PTR(SKV_%d) - 4) != (1 << 30)) { fprintf(stderr, \"BORROWCHECK: a lent child was kept (refcount %%d)\\n\", *(const int *)((const char *)JS_VALUE_GET_PTR(SKV_%d) - 4) - (1 << 30)); abort(); }\n", ki, ch, ch, ch, ch);
      }
      rs_add(post, "        if (__builtin_expect(sk_%d && *(const void *const *)((const char *)JS_VALUE_GET_PTR(SKV_%d) + QJS_AOT_OFF_JSOBJECT_SHAPE) == NULL, 0)) { JSValue lw_ = qjs_aot_stack_forward(SKV_%d);%s rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, lw_); sk_%d = 0;", ki, ki, ki, getenv("QJS_AOT_REGION_BORROWDBG") != NULL ? " fprintf(stderr, \"adopt rc=%d\\n\", *(const int *)((const char *)JS_VALUE_GET_PTR(lw_) - 4));" : "", ki);
      if (ch >= 0) rs_add(post, " if (sk_%d && *(const void *const *)((const char *)JS_VALUE_GET_PTR(SKV_%d) + QJS_AOT_OFF_JSOBJECT_SHAPE) == NULL) { rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, qjs_aot_stack_forward(SKV_%d)); sk_%d = 0; }", ch, ch, ch, ch);   /* (a child block the callee did not move, such as one the container no longer holds, stays a block: the owner releases it) */
      /* what names the block after the call (a copy made later, another call it is lent to, an exit's frame state) names the heap object now */
      { int w_; for (w_ = 0; w_ < K->nkvis; w_++) rs_add(post, " %sv%d = lw_;", c->in[K->kvis[w_][0]]->pfx, K->kvis[w_][1]); }
      rs_add(post, " }\n");
      n++;
    }
  }
  return n;
}
/* Whether the value named `cv` is, on every path that reaches it, the root's `this` or one of its arguments, which the root's caller holds for the region's whole run:
   no callee can free it. Followed through block parameters, moves, brand tests (which redefine a register with its own value) and an inlined frame's `this`
   and arguments. `seen` holds the values being tested: one met again round a loop adds no source of its own. */
static int rg_root_value(RCtx *c, const char *cv, int *seen, int *nseen);
int qjs_aot_bundle_keeps(const JSAotGenFunc *g, int kind, const char *name);
int qjs_aot_bundle_not_string(const JSAotGenFunc *g, int v);
int qjs_aot_bundle_primitive(const JSAotGenFunc *g, int v);
int qjs_aot_bundle_getter_atom(uint32_t atom);
static int g_rvwhy;   /* diagnostic: print where a value's trace ends */
static int rg_root_value_of(RCtx *c, int n, int m, int *seen, int *nseen);
/* The same for the result of the call (or getter read) at `pc` of instance n: every callee is expanded in the region, and each value one returns is such a value. */
static int rg_root_result(RCtx *c, int n, int pc, int *seen, int *nseen) {
  int kk, jj, cnt = 0;
  for (kk = 1; kk < c->nin_total; kk++) {
    const RInst *K = c->in[kk];
    if (K == NULL || K->par != n || K->par_call_pc != pc) continue;
    cnt++;
    if (K->ool || K->g == NULL) return 0;
    for (jj = 0; jj < K->q.ninsns; jj++) {
      uint16_t r = K->q.insns[jj].rop;
      if (r == ROP_return_undefined) continue;
      if (r == ROP_return_async || r == ROP_tail_call || r == ROP_tail_call_method) return 0;
      if (r == ROP_return && (K->q.insns[jj].nuse < 1 || !rg_root_value_of(c, kk, (int)K->q.insns[jj].use[0], seen, nseen))) return 0;
    }
  }
  return cnt > 0;
}
static int rg_root_value_of1(RCtx *c, int n, int m, int *seen, int *nseen);
static int rg_root_value_of(RCtx *c, int n, int m, int *seen, int *nseen) {
  int r = rg_root_value_of1(c, n, m, seen, nseen);
  if (!r && g_rvwhy) {
    const Q2Func *q = &c->in[n]->q;
    char rn[40] = "entry";
    if (m >= 0 && m < q->nvalues && q->values[m].insn >= 0) e_rop_name((uint16_t)q->insns[q->values[m].insn].rop, rn, sizeof(rn));
    fprintf(stderr, " <- r%d_v%d %s@%d", n, m, rn, m >= 0 && m < q->nvalues && q->values[m].insn >= 0 ? q->insns[q->values[m].insn].pc : -q->values[m].block);
  }
  return r;
}
/* Whether a field `name` read on the way to a value keeps it for the region's run: no code of the run stores that name into an object it did not make. An object made during the run may still be
   stored over by the code that made it: a way that starts at one (g_rv_made) holds only when no name on it is stored over at all (g_rv_over). */
static int g_rv_made, g_rv_over;
static int rg_keeps_name(RCtx *c, const char *name) {
  if (!qjs_aot_bundle_keeps(c->in[0]->g, 0, name)) return 0;
  if (!qjs_aot_bundle_keeps(c->in[0]->g, 4, name)) g_rv_over = 1;
  return 1;
}
static int rg_root_value_of1(RCtx *c, int n, int m, int *seen, int *nseen) {
  RInst *A = c->in[n];
  const Q2Func *q = &A->q;
  const Q2Insn *d;
  int k, id = n * 65536 + m;
  if (m < 0 || m >= q->nvalues) return 0;
  for (k = 0; k < *nseen; k++) if (seen[k] == id) return 1;
  if (*nseen >= 1024) return 0;
  seen[(*nseen)++] = id;
  if (getenv("QJS_AOT_REGION_NOPATHVALUE") == NULL && A->g != NULL && qjs_aot_bundle_primitive(A->g, m)) return 1;
  if (q->values[m].insn < 0) {
    int b = q->values[m].block, p = q->values[m].param_of, P, s, got = 0;
    if (b == 0 && q->entry_block == 0 && getenv("QJS_AOT_REGION_NOPATHVALUE") == NULL) {
      /* the entry block: before its first write a register holds undefined, and the register view's argument slot the argument the call passed */
      int r = q->values[m].reg, ab = A->g != NULL ? A->g->reg_count + A->g->var_count : 0;
      if (A->g == NULL || r < 0) return 0;
      if (r >= ab) {
        if (r - ab >= A->g->arg_count) return 0;
        if (n > 0 && r - ab < A->nargs && !rg_root_value(c, A->arg[r - ab], seen, nseen)) return 0;
      }
      if (p < 0) return 1;
      got = 1;   /* a loop back to the entry adds its own sources */
    } else if (b <= 0 || b >= q->nblocks || p < 0) return 0;
    for (P = 0; P < q->nblocks; P++)
      for (s = 0; s < q->blocks[P].nsucc; s++) {
        if (q->blocks[P].succ_block[s] != b) continue;
        if (p >= q->blocks[P].nedge_args[s] || !rg_root_value_of(c, n, (int)q->blocks[P].edge_arg[s][p], seen, nseen)) return 0;
        got = 1;
      }
    return got;
  }
  if (q->values[m].insn >= q->ninsns) return 0;
  d = &q->insns[q->values[m].insn];
  if (d->rop == ROP_move || d->rop == ROP_move_s || d->rop == ROP_move_xfer) return d->nuse >= 1 && rg_root_value_of(c, n, (int)d->use[0], seen, nseen);
  if (d->rop == ROP_check_brand) {
    /* the step writes no register: the value is the one its register held before, from an earlier instruction of the block or the block's entry */
    int reg = q->values[m].reg, b = q->values[m].block, i, j;
    const Q2Block *B;
    if (b < 0 || b >= q->nblocks) return 0;
    B = &q->blocks[b];
    for (i = q->values[m].insn - 1; i >= B->first_insn; i--) {
      const Q2Insn *p = &q->insns[i];
      for (j = 0; j < p->ndef; j++) if (q->values[p->def[j]].reg == reg) return rg_root_value_of(c, n, (int)p->def[j], seen, nseen);
      for (j = 0; j < p->nredef; j++) if (p->redef_reg[j] == reg) return rg_root_value_of(c, n, (int)p->redef_val[j], seen, nseen);
    }
    for (j = 0; j < B->nlive_in; j++) if (B->in_reg[j] == reg) return rg_root_value_of(c, n, (int)B->in_val[j], seen, nseen);
    return 0;
  }
  if (d->rop == ROP_load_this) return n == 0 ? 1 : rg_root_value(c, A->self, seen, nseen);
  if (getenv("QJS_AOT_REGION_NOPATHVALUE") == NULL) {
    /* a reference the region itself owns (an out-of-line call's result, a construct's object) is not the callee's to drop: it stays in its slot or in the owned list while a register names it */
    char on_[24];
    snprintf(on_, sizeof(on_), "%sv%d", A->pfx, m);
    for (k = 0; k < c->nownres; k++) if (strcmp(c->ownres[k], on_) == 0) { g_rv_made = 1; return 1; }
    if (d->rop == ROP_construct) { g_rv_made = 1; return 1; }
  }
  if (getenv("QJS_AOT_REGION_NOPATHVALUE") == NULL) switch (d->rop) {
    /* What an object the root's caller holds keeps for the region's whole run, by the rule of qjs_aot_bundle_keeps, is held too: a field no code of the run overwrites in an object it did not
       make, an element when none is stored, a closure variable when none is written. A constant is held by the function's bytecode, and a primitive needs nothing. */
    case ROP_load_undefined: case ROP_load_null: case ROP_load_true: case ROP_load_false: case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32: case ROP_load_const: return 1;
    case ROP_get_var_ref: return qjs_aot_bundle_keeps(c->in[0]->g, 2, NULL);
    case ROP_get_private: {
      char nm[64];
      return d->nuse >= 2 && A->g != NULL && qjs_aot_bundle_private_name(A->g, d->pc, nm, sizeof(nm)) && rg_keeps_name(c, nm) && rg_root_value_of(c, n, (int)d->use[1], seen, nseen);
    }
    case ROP_get_element:
      return d->nuse >= 1 && A->g != NULL && qjs_aot_bundle_not_string(A->g, (int)d->use[0]) && qjs_aot_bundle_keeps(c->in[0]->g, 1, NULL) && rg_root_value_of(c, n, (int)d->use[0], seen, nseen);
    case ROP_get_field2: case ROP_get_field2_own: case ROP_get_this_field2:
      /* the receiver half of a method read is the object itself */
      if (d->ndef >= 2 && d->def[1] == (Q2ValueId)m) {
        if (d->rop == ROP_get_this_field2) return n == 0 ? 1 : rg_root_value(c, A->self, seen, nseen);
        return d->nuse >= 1 && rg_root_value_of(c, n, (int)d->use[0], seen, nseen);
      }
      /* fall through */
    case ROP_get_field: case ROP_get_field_own: case ROP_get_this_field: {
      char nm[64];
      for (k = 0; k < d->narg && d->arg[k].kind != 'a'; k++) {}
      if (k >= d->narg) return 0;
      if (qjs_aot_bundle_getter_atom((uint32_t)d->arg[k].val)) return rg_root_result(c, n, d->pc, seen, nseen);
      if (!qjs_aot_bundle_atom_name((uint32_t)d->arg[k].val, nm, sizeof(nm)) || !rg_keeps_name(c, nm)) return 0;
      if (d->rop == ROP_get_this_field || d->rop == ROP_get_this_field2) return n == 0 ? 1 : rg_root_value(c, A->self, seen, nseen);
      return d->nuse >= 1 && A->g != NULL && qjs_aot_bundle_not_string(A->g, (int)d->use[0]) && rg_root_value_of(c, n, (int)d->use[0], seen, nseen);
    }
    case ROP_get_global: return qjs_aot_bundle_keeps(c->in[0]->g, 3, NULL);
    case ROP_get_field_chain: case ROP_get_field_chain_own: {
      /* two plain reads in one: the first value from the object, the second (def 1) from the first */
      char n1[64], n2[64];
      int a1 = -1, a2 = -1;
      for (k = 0; k < d->narg; k++) if (d->arg[k].kind == 'a') { if (a1 < 0) a1 = k; else if (a2 < 0) a2 = k; }
      if (a2 < 0 || d->nuse < 1 || A->g == NULL || qjs_aot_bundle_getter_atom((uint32_t)d->arg[a1].val) || qjs_aot_bundle_getter_atom((uint32_t)d->arg[a2].val)) return 0;
      if (!qjs_aot_bundle_atom_name((uint32_t)d->arg[a1].val, n1, sizeof(n1)) || !qjs_aot_bundle_atom_name((uint32_t)d->arg[a2].val, n2, sizeof(n2))) return 0;
      if (!rg_keeps_name(c, n1) || (d->ndef >= 2 && d->def[1] == (Q2ValueId)m && !rg_keeps_name(c, n2))) return 0;
      return qjs_aot_bundle_not_string(A->g, (int)d->use[0]) && (d->ndef < 1 || d->def[0] == (Q2ValueId)m || qjs_aot_bundle_not_string(A->g, (int)d->def[0])) &&
             rg_root_value_of(c, n, (int)d->use[0], seen, nseen);
    }
    case ROP_call: case ROP_call_method: return rg_root_result(c, n, d->pc, seen, nseen);
    default: break;
  }
  if (d->rop != ROP_get_arg && d->rop != ROP_get_arg2) return 0;
  for (k = 0; k < q->ninsns; k++) {
    uint16_t r = q->insns[k].rop;
    if (r == ROP_put_arg || r == ROP_put_arg_xfer || r == ROP_special_object) return 0;
  }
  if (n == 0) return 1;
  k = d->rop == ROP_get_arg2 && d->ndef >= 2 && d->def[1] == (Q2ValueId)m ? (d->narg >= 4 ? (int)d->arg[3].val : -1) : (d->narg >= 2 ? (int)d->arg[1].val : -1);
  if (k < 0 || k >= A->nargs) return 0;
  return rg_root_value(c, A->arg[k], seen, nseen);
}
static int rg_root_value(RCtx *c, const char *cv, int *seen, int *nseen) {
  int n;
  unsigned m;
  char px[16];
  if (strcmp(cv, "f_this") == 0) return 1;
  if (sscanf(cv, "r%d_v%u", &n, &m) != 2 || n < 0 || n >= c->nin_total || c->in[n] == NULL) return 0;
  snprintf(px, sizeof(px), "r%d_", n);
  return strcmp(px, c->in[n]->pfx) == 0 && rg_root_value_of(c, n, (int)m, seen, nseen);
}
static int rg_root_held(RCtx *c, const char *cv) {
  int seen[1024], nseen = 0;
  g_rv_made = g_rv_over = 0;
  return rg_root_value(c, cv, seen, &nseen) && (!(g_rv_made && g_rv_over) || getenv("QJS_AOT_REGION_NOOVER") != NULL);
}
/* Whether the natural loop of header h holds block b; -1 when a back edge to h leaves a block h does not dominate. */
static int rg_loop_has(RInst *I, int h, int b) {
  const Q2Func *fn = &I->q;
  uint8_t *in = calloc((size_t)fn->nblocks, 1);
  int *st = malloc(sizeof(int) * (size_t)(fn->nblocks + 1)), n = 0, k, r;
  if (in == NULL || st == NULL) abort();
  in[h] = 1;
  for (k = 0; k < fn->blocks[h].npreds; k++) {
    int p = fn->blocks[h].preds[k];
    if (p < 0 || p >= fn->nblocks || fn->rpo_pos[p] < 0 || fn->rpo_pos[p] < fn->rpo_pos[h]) continue;
    if (!rg_dominates(I, h, p)) { free(in); free(st); return -1; }
    if (!in[p]) { in[p] = 1; st[n++] = p; }
  }
  while (n > 0) {
    int x = st[--n];
    for (k = 0; k < fn->blocks[x].npreds; k++) {
      int p = fn->blocks[x].preds[k];
      if (p >= 0 && p < fn->nblocks && fn->rpo_pos[p] >= 0 && !in[p]) { in[p] = 1; st[n++] = p; }
    }
  }
  r = in[b];
  free(in); free(st);
  return r;
}
static int rg_insn_block(const Q2Func *fn, int insn) {
  int b;
  for (b = 0; b < fn->nblocks; b++) if (insn >= fn->blocks[b].first_insn && insn < fn->blocks[b].first_insn + fn->blocks[b].ninsns) return b;
  return -1;
}
/* Whether no back edge reaches h: rg_loop_has then answers for h alone. */
static int rg_loop_only(const RInst *I, int h) {
  int k;
  for (k = 0; k < I->q.blocks[h].npreds; k++) { int p = I->q.blocks[h].preds[k]; if (p >= 0 && p < I->q.nblocks && I->q.rpo_pos[p] >= I->q.rpo_pos[h]) return 0; }
  return 1;
}
/* The name a register move copied `nm` from, through every move: the same object, whose definition dominates the move. */
static void rg_hold_name(RCtx *c, const char *nm, char *out, size_t cap) {
  int n, k;
  unsigned v;
  snprintf(out, cap, "%s", nm);
  if (sscanf(nm, "r%d_v%u", &n, &v) != 2 || n < 0 || n >= c->nin_total || c->in[n] == NULL) return;
  for (k = 0; k < 16; k++) {
    const Q2Func *q = &c->in[n]->q;
    const Q2Insn *d;
    if ((int)v >= q->nvalues || q->values[v].insn < 0 || q->values[v].insn >= q->ninsns) break;
    d = &q->insns[q->values[v].insn];
    if ((d->rop != ROP_move && d->rop != ROP_move_s && d->rop != ROP_move_xfer) || d->nuse < 1 || (int32_t)d->use[0] < 0) break;
    v = (unsigned)d->use[0];
  }
  snprintf(out, cap, "%sv%u", c->in[n]->pfx, v);
}
/* Whether the owned list still holds `nm` at the call at instruction `at` of instance ii, from an earlier call whose hold always runs before this one. The earlier call's block
   dominates this one (seen in the instance the earlier call is in), so the name has not been set again since: its definition dominates both. The list shrinks at a back edge only,
   by what the loop added, so no loop may hold the earlier call and not this one. */
static int rg_hold_stands(RCtx *c, int ii, int at, const char *nm0) {
  int e;
  char nm[40];
  rg_hold_name(c, nm0, nm, sizeof(nm));
  if (getenv("QJS_AOT_REGION_NOHOLDONCE") != NULL) return 0;
  for (e = 0; e < c->nhseen; e++) {
    RInst *A;
    int a = ii, prev = -1, here, b1, b2, h;
    if (strcmp(c->hseen[e].nm, nm) != 0) continue;
    while (a >= 0 && a != c->hseen[e].inst) { prev = a; a = c->in[a]->par; }
    if (a < 0) continue;
    A = c->in[a];
    here = prev < 0 ? at : rg_insn_at(&A->q, c->in[prev]->par_call_pc);
    if (here < 0 || A->q.rpo_pos == NULL) continue;
    b1 = rg_insn_block(&A->q, c->hseen[e].insn); b2 = rg_insn_block(&A->q, here);
    if (b1 < 0 || b2 < 0 || (b1 == b2 ? c->hseen[e].insn > here || (c->hseen[e].insn == here && prev >= 0) : !rg_dominates(A, b1, b2))) continue;
    for (h = 0; h < A->q.nblocks; h++) {
      if (A->q.blocks[h].resume) break;
      if (A->q.rpo_pos[h] < 0) continue;
      if (rg_loop_has(A, h, b1) != 0 && !rg_loop_only(A, h) && rg_loop_has(A, h, b2) != 1) break;
    }
    if (h == A->q.nblocks) return 1;
  }
  return 0;
}
static void rg_hold_note(RCtx *c, int ii, int at, const char *nm0) {
  int n;
  unsigned v;
  char nm[40];
  rg_hold_name(c, nm0, nm, sizeof(nm));
  if (sscanf(nm, "r%d_v%u", &n, &v) != 2 || strlen(nm) >= sizeof(c->hseen[0].nm)) return;
  if (c->nhseen == c->hseencap) {
    c->hseencap = c->hseencap ? c->hseencap * 2 : 32;
    c->hseen = realloc(c->hseen, sizeof(*c->hseen) * (size_t)c->hseencap);
    if (c->hseen == NULL) abort();
  }
  c->hseen[c->nhseen].inst = ii; c->hseen[c->nhseen].insn = at;
  snprintf(c->hseen[c->nhseen++].nm, sizeof(c->hseen[0].nm), "%s", nm);
}
/* `always`: the code written here runs whenever the call's instruction does. */
static void rg_ool_live(RCtx *c, int ii, const Q2Insn *call, int always, FILE *o) {
  RStr live = {0};
  RInst *I = c->in[ii];
  int at = (int)(call - I->q.insns), prev = -1, a2, reg;
  for (a2 = ii; a2 >= 0; prev = a2, a2 = c->in[a2]->par) {
    RInst *A = c->in[a2];
    int kidx = a2 == ii ? at : rg_insn_at(&A->q, c->in[prev]->par_call_pc);
    if (A->cur == NULL) break;
    for (reg = 0; reg < 256; reg++) {
      char px_[12];
      unsigned vn_;
      if (!A->cur[reg][0]) continue;
      if (sscanf(A->cur[reg], "%11[^v]v%u", px_, &vn_) == 2 && strcmp(px_, A->pfx) == 0 && ((kidx >= 0 && !rg_live_after(&A->q, kidx, (Q2ValueId)vn_, reg)) || rg_val_is_nonref(&A->q, (int)vn_))) continue;
      if (rg_held_name(c, A->cur[reg], 0)) continue;   /* a reference the call cannot drop: the root's frame, the region's own construct or owned call result, an inlined result of those */
      if (getenv("QJS_AOT_REGION_NOROOTVALUE") == NULL && rg_root_held(c, A->cur[reg])) continue;
      if (c->emit && rg_hold_stands(c, ii, at, A->cur[reg])) continue;
      if (c->emit && always) rg_hold_note(c, ii, at, A->cur[reg]);
      if (getenv("QJS_AOT_REGION_OWNSTAT") != NULL && c->emit) {
        { int seen_[1024], nseen_ = 0; g_rvwhy = 1; fprintf(stderr, "HOLDWHY %s %d %s:", c->hex, call->pc, A->cur[reg]); (void)rg_root_value(c, A->cur[reg], seen_, &nseen_); fprintf(stderr, "\n"); g_rvwhy = 0; }
        /* a temporary per-site counter: the generator names the site, the unit counts its executions and prints them at exit */
        static int osn_;
        char rn_[40] = "-";
        unsigned dv_ = 0;
        if (sscanf(A->cur[reg], "%*[^v]v%u", &dv_) == 1 && (int)dv_ < A->q.nvalues && A->q.values[dv_].insn >= 0 && A->q.values[dv_].insn < A->q.ninsns) e_rop_name(A->q.insns[A->q.values[dv_].insn].rop, rn_, sizeof(rn_));
        fprintf(stderr, "OWNSTAT site %d: root %s call pc %d in inst %d (fn pc of def in its frame): value %s defined by %s\n", osn_, c->hex, call->pc, a2, A->cur[reg], rn_);
        fprintf(o, "        q2_os_[%d]++;\n", osn_++);
      }
      rs_add(&live, "        rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, %s);\n", A->cur[reg]);
    }
    if (a2 == 0) break;
  }
  /* The call's own receiver, function and arguments are held for its whole run, dead after it or not: the callee reads them without a reference of its own, and one
     borrowed from a field would go when the callee drops that field. */
  if (getenv("QJS_AOT_REGION_NOARGHOLD") == NULL) {
    int k, n = call->nuse + (call->win_val != NULL ? call->win_n : 0);
    for (k = 0; k < n; k++) {
      int v = (int)(k < call->nuse ? call->use[k] : call->win_val[k - call->nuse]);
      char nm[32], line[96];
      if (v < 0 || v >= I->q.nvalues || rg_val_is_nonref(&I->q, v)) continue;
      snprintf(nm, sizeof(nm), "%sv%d", I->pfx, v);
      snprintf(line, sizeof(line), "        rg_own_dup(ctx, &rgo_, &rgon_, &rgoc_, %s);\n", nm);
      if (rg_held_name(c, nm, 0) || rg_root_held(c, nm) || (live.p != NULL && strstr(live.p, line) != NULL)) continue;
      if (c->emit && rg_hold_stands(c, ii, at, nm)) continue;
      if (c->emit && always) rg_hold_note(c, ii, at, nm);
      rs_add(&live, "%s", line);
    }
  }
  if (live.p) { fputs(live.p, o); rs_add(&c->ools, "%s", live.p); free(live.p); }
}


/* Whether a value the region borrows (a field, element or method read without a dup, an inlined result of one, an argument borrowed from a parent) is
   still used after instruction `in` of instance ii, in that frame or in any frame above it: freeing a reference here could then free what it points into
   (a free cascades through the freed object's fields). Conservative: every live value that rg_held_name cannot vouch for counts. */
static int rg_ty_num(const RInst *I, int v);
static int rg_borrow_live(RCtx *c, int ii, const Q2Insn *in) {
  RInst *I = c->in[ii];
  int at = (int)(in - I->q.insns), prev = -1, a2, reg;
  if (getenv("QJS_AOT_REGION_NOBORROWPARK") != NULL) return 0;
  for (a2 = ii; a2 >= 0; prev = a2, a2 = c->in[a2]->par) {
    RInst *A = c->in[a2];
    int kidx = a2 == ii ? at : rg_insn_at(&A->q, c->in[prev]->par_call_pc);
    if (A->cur == NULL) return 1;
    for (reg = 0; reg < 256; reg++) {
      char px_[12];
      unsigned vn_;
      if (!A->cur[reg][0]) continue;
      if (sscanf(A->cur[reg], "%11[^v]v%u", px_, &vn_) == 2 && strcmp(px_, A->pfx) == 0 && ((kidx >= 0 && !rg_live_after(&A->q, kidx, (Q2ValueId)vn_, reg)) || rg_val_is_nonref(&A->q, (int)vn_))) continue;
      /* a value held unboxed (an int32 or a double local) is no reference: no release can free what it names. Counted as borrowed, the
         counter of every loop made each store in it park its old value. */
      if (sscanf(A->cur[reg], "%11[^v]v%u", px_, &vn_) == 2 && strcmp(px_, A->pfx) == 0 && (int)vn_ < A->q.nvalues && rg_ty_num(A, (int)vn_)) continue;
      if (rg_held_name(c, A->cur[reg], 0)) continue;
      return 1;
    }
    if (a2 == 0) break;
  }
  return 0;
}
/* The release of the value a store replaced: at once when nothing borrowed is live after the store, else parked in the owned list (to a compaction, the cap or the region's end). */
static void rg_store_release(RCtx *c, int ii, const Q2Insn *in) {
  FILE *o = c->o;
  if (!rg_borrow_live(c, ii, in)) { if (c->emit) fprintf(o, "          if (JS_VALUE_HAS_REF_COUNT(old_)) JS_FreeValue(ctx, old_);\n"); return; }
  rg_note_park(c, ii);
  if (c->emit) {
    char xo[32];
    rg_xlabel(c, rg_xit_x(c, ii, in->next), in->pc, "store-cap", xo, sizeof(xo));
    fprintf(o, "          if (JS_VALUE_HAS_REF_COUNT(old_)) { rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, old_); if (__builtin_expect(rgon_ >= RG_OWNCAP, 0)) goto %s; }\n", xo);
  }
}
/* The forwarding constructor Prototype.js's Class.create returns: `function () { this.initialize.apply(this, arguments); }`. In the register program it is exactly
       local_uninit slot1; load_this; put_local_s0 (this); get_local_field_0 .m; get_field2 .apply; (moves); apply_arguments(window [m, apply, this], slot 1); return_undefined
   and the interpreter forwards the frame's own arguments to m when `apply` is the builtin, never building an arguments object (slot 1 stays uninitialised). Strict: no formals, those
   instructions and nothing else (so nothing else reads or writes either slot, no closure can see them), the three window values are the three loads. Anything else is refused. */
typedef struct RWrap { int uninit_pc, put_pc, read_pc, apply_pc; char method[40]; } RWrap;
static int rg_wrapper(const Q2Func *q, const JSAotGenFunc *g, RWrap *w) {
  int k, step = 0, lt = -1, gf = -1, ga = -1;
  if (getenv("QJS_AOT_REGION_NOWRAPPER") != NULL) return 0;
  if (!q->ok || g->func_kind != 0 || g->ctl_count != 0 || g->arg_count != 0 || g->defined_arg_count != 0 || g->var_count != 2 || g->light_var_count != 2) return 0;
  for (k = 0; k < q->ninsns; k++) {
    const Q2Insn *in = &q->insns[k];
    if (in->rop == ROP_move || in->rop == ROP_move_s || in->rop == ROP_move_xfer) continue;
    switch (step) {
      case 0: if (in->rop != ROP_local_uninit || in->narg < 1 || in->arg[0].val != 1) return 0; w->uninit_pc = in->pc; break;
      case 1: if (in->rop != ROP_load_this || in->ndef < 1) return 0; lt = (int)in->def[0]; break;
      case 2: if (in->rop != ROP_put_local_s0 || in->nuse < 1 || rg_base(q, in->use[0]) != lt) return 0; w->put_pc = in->pc; break;
      case 3: if (in->rop != ROP_get_local_field_0 || in->ndef < 1 || !rg_atom(in, w->method, sizeof(w->method))) return 0; gf = (int)in->def[0]; w->read_pc = in->pc; break;
      case 4: { char nm[16]; if (in->rop != ROP_get_field2 || in->ndef < 1 || in->nuse < 1 || rg_base(q, in->use[0]) != gf || !rg_atom(in, nm, sizeof(nm)) || strcmp(nm, "apply") != 0) return 0; ga = (int)in->def[0]; break; }
      case 5: if (in->rop != ROP_apply_arguments || in->win_n != 3 || in->win_val == NULL || in->narg < 3 || in->arg[2].val != 1 || in->ndef < 1) return 0;
              if (rg_base(q, in->win_val[0]) != gf || rg_base(q, in->win_val[1]) != ga || rg_base(q, in->win_val[2]) != lt) return 0;
              w->apply_pc = in->pc; break;
      case 6: if (in->rop != ROP_return_undefined) return 0; break;
      default: return 0;
    }
    step++;
  }
  return step == 7;
}
/* The forwarder `function () { return G.apply(this, arguments); }` (G a global): in the register program
       local_uninit slot1; load_this; get_global G; get_field2 .apply; (moves); apply_arguments(window [G, apply, this], slot 1); return the result
   and the interpreter forwards the frame's own arguments to G when `apply` is the builtin, never building an arguments object (slot 1 stays uninitialised). Strict, as rg_wrapper: no formals, those
   instructions and nothing else, the window values are the three loads. Fills w->method with G. */
static int rg_wrapper2(const Q2Func *q, const JSAotGenFunc *g, RWrap *w) {
  int k, step = 0, lt = -1, gg = -1, ga = -1, ap = -1;
  if (getenv("QJS_AOT_REGION_NOWRAPPER") != NULL || getenv("QJS_AOT_REGION_NOWRAPPER2") != NULL) return 0;
  if (!q->ok || g->func_kind != 0 || g->ctl_count != 0 || g->arg_count != 0 || g->defined_arg_count != 0 || g->var_count != 2 || g->light_var_count != 2) return 0;
  for (k = 0; k < q->ninsns; k++) {
    const Q2Insn *in = &q->insns[k];
    if (in->rop == ROP_move || in->rop == ROP_move_s || in->rop == ROP_move_xfer) continue;
    switch (step) {
      case 0: if (in->rop != ROP_local_uninit || in->narg < 1 || in->arg[0].val != 1) return 0; w->uninit_pc = in->pc; break;
      case 1: if (in->rop != ROP_load_this || in->ndef < 1) return 0; lt = (int)in->def[0]; break;
      case 2: if (in->rop != ROP_get_global || in->ndef < 1 || !rg_atom(in, w->method, sizeof(w->method))) return 0; gg = (int)in->def[0]; w->read_pc = in->pc; break;
      case 3: { char nm[16]; if ((in->rop != ROP_get_field2 && in->rop != ROP_get_field) || in->ndef < 1 || in->nuse < 1 || rg_base(q, in->use[0]) != gg || !rg_atom(in, nm, sizeof(nm)) || strcmp(nm, "apply") != 0) return 0; ga = (int)in->def[0]; break; }
      case 4: if (in->rop != ROP_apply_arguments || in->win_n != 3 || in->win_val == NULL || in->narg < 3 || in->arg[2].val != 1 || in->ndef < 1) return 0;
              if (rg_base(q, in->win_val[0]) != gg || rg_base(q, in->win_val[1]) != ga || rg_base(q, in->win_val[2]) != lt) return 0;
              w->apply_pc = in->pc; ap = (int)in->def[0]; break;
      case 5: if (in->rop != ROP_return || in->nuse < 1 || rg_base(q, in->use[0]) != rg_base(q, (Q2ValueId)ap)) return 0; break;
      default: return 0;
    }
    step++;
  }
  return step == 6;
}
/* A method or derived constructor whose variable area holds only a copy of `this` (a method that calls `super.m()` keeps its receiver in a slot; a derived constructor's `this` is its slot, uninitialised until
   `super(...)` returns). The frame of such an instance is the object being called on, so the area is not made: an exit writes it from the pc the frame resumes at, and a read of the slot is `this`.
   The method form: one store of `this` before any branch, every read after it. The constructor form: local_uninit, one `super(...)` construct, local_check_init and the store of its result, in that order
   and before any branch (so the call happens once, always, and nothing reads the slot before). Returns 1 with the instance prepared (the slot reads become `this`, the return of the slot's value a
   return of nothing -- the construct's result is the object), 0 when the area holds anything else. */
#define VS_NO_ do { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "vslot: line %d (ctor %d) no\n", __LINE__, ctor); return 0; } while (0)
static int rg_vslot_prep(RInst *J, int ctor) {
  Q2Func *q = &J->q;
  int k, slot = -1, put_i = -1, un_i = -1, ci_i = -1, cons_i = -1, nget = 0;
  if (getenv("QJS_AOT_REGION_NOVSLOT") != NULL || !q->ok || J->g->func_kind != 0 || J->g->ctl_count != 0 || J->g->light_var_count <= 0 || !rg_trust_on()) VS_NO_;
  for (k = 0; k < q->ninsns; k++) {
    Q2Insn *in = &q->insns[k];
    int r = in->rop, s;
    char nm[48];
    e_rop_name((uint16_t)r, nm, sizeof nm);
    if (r >= ROP_put_local_s0 && r <= ROP_put_local_s3) { s = r - ROP_put_local_s0; if ((slot >= 0 && s != slot) || put_i >= 0) VS_NO_; slot = s; put_i = k; }
    else if (r >= ROP_get_local_s0 && r <= ROP_get_local_s3) { s = r - ROP_get_local_s0; if (slot >= 0 && s != slot) VS_NO_; slot = s; nget++; }
    else if (r == ROP_local_uninit || r == ROP_local_check_init) {
      if (!ctor || in->narg < 1 || in->arg[0].kind != 'u') VS_NO_;
      s = (int)in->arg[0].val;
      if (slot >= 0 && s != slot) VS_NO_;
      slot = s;
      if (r == ROP_local_uninit) { if (un_i >= 0) VS_NO_; un_i = k; } else { if (ci_i >= 0) VS_NO_; ci_i = k; }
    }
    else if (r == ROP_construct) { if (cons_i >= 0) VS_NO_; cons_i = k; }
    else if (r == ROP_get_local_field_0 && !ctor) { if (slot >= 0 && slot != 0) VS_NO_; slot = 0; nget++; }
    else if (strstr(nm, "loc") != NULL && strstr(nm, "alloc") == NULL) VS_NO_;
  }
  if (slot < 0 || put_i < 0 || slot >= J->g->var_count) VS_NO_;
  for (k = 0; k < put_i; k++) if (q->insns[k].op == Q2_OP_BRANCH || q->insns[k].op == Q2_OP_BRANCH_CMP || q->insns[k].op == Q2_OP_RETURN || q->insns[k].op == Q2_OP_RETURN_UNDEF) VS_NO_;
  if (ctor) {
    const Q2Insn *cn, *pt = &q->insns[put_i];
    const Q2Insn *cd;
    int bv;
    if (un_i < 0 || ci_i < 0 || cons_i < 0 || !(un_i < cons_i && cons_i < ci_i && ci_i < put_i)) VS_NO_;
    cn = &q->insns[cons_i];
    if (cn->ndef < 1 || pt->nuse < 1 || rg_base(q, pt->use[0]) != rg_base(q, cn->def[0])) VS_NO_;
    bv = cn->nuse >= 1 ? rg_base(q, cn->use[0]) : -1;
    if (bv < 0 || bv >= q->nvalues || q->values[bv].insn < 0) VS_NO_;
    cd = &q->insns[q->values[bv].insn];
    if (cd->rop != ROP_get_super) VS_NO_;
    {
      /* new.target of the construct is the special object the constructor loaded (one of each kind) */
      int nso2 = 0, nso3 = 0, ntreg = -1;
      for (k = 0; k < q->ninsns; k++) {
        const Q2Insn *x = &q->insns[k];
        if (x->rop != ROP_special_object || x->narg < 2 || x->arg[0].kind != 'r') continue;
        if (x->arg[1].val == 2) nso2++;
        else if (x->arg[1].val == 3) { nso3++; ntreg = (int)(x->arg[0].val / Q2_RS); }
        else VS_NO_;
      }
      if (nso2 != 1 || nso3 != 1 || cn->nuse < 2 || q->values[cn->use[1]].reg != ntreg) VS_NO_;
    }
  } else {
    const Q2Insn *pt = &q->insns[put_i];
    if (un_i >= 0 || ci_i >= 0 || cons_i >= 0 || pt->nuse < 1 || !rg_is_this(q, pt->use[0])) VS_NO_;
  }
  for (k = 0; k < q->ninsns; k++) {
    Q2Insn *in = &q->insns[k];
    if (in->rop >= ROP_get_local_s0 && in->rop <= ROP_get_local_s3) { if (k < put_i) VS_NO_; }
  }
  /* the checks passed: the slot reads are `this`, and a return of the slot's value returns nothing (the construct's result is the object) */
  for (k = 0; k < q->ninsns; k++) {
    Q2Insn *in = &q->insns[k];
    if (in->rop >= ROP_get_local_s0 && in->rop <= ROP_get_local_s3) { in->rop = ROP_load_this; in->op = Q2_OP_LOAD_THIS; in->nuse = 0; in->narg = 0; }
  }
  if (ctor)
    for (k = 0; k < q->ninsns; k++) {
      Q2Insn *in = &q->insns[k];
      if (in->rop == ROP_return && in->nuse >= 1 && rg_is_this(q, in->use[0])) { in->rop = ROP_return_undefined; in->op = Q2_OP_RETURN_UNDEF; in->nuse = 0; }
    }
  J->nvar_ = 1;
  J->vt_slot_ = slot + 1;
  J->vu_slot_ = ctor ? slot + 1 : 0;
  J->wr_put_pc = q->insns[put_i].pc;
  J->wr_uninit_pc = ctor ? q->insns[un_i].pc : 0x7fffffff;
  J->dctor = ctor;
  (void)nget;
  return 1;
}
/* The value a fallback instruction without a definition writes: the redefined register its first operand names (a frame byte offset, 16 per register), -1 for none. */
static int rg_defless_dst(const Q2Insn *in) {
  int k;
  if (in->ndef >= 1) return (int)in->def[0];
  for (k = 0; k < in->nredef; k++)
    if (in->narg > 0 && in->arg[0].kind == 'r' && in->redef_reg[k] == (int)(in->arg[0].val / Q2_RS)) return (int)in->redef_val[k];
  return -1;
}
/* The key a super_get reads: the name constant its last operand loads. */
static int rg_super_key_of(const Q2Func *q, const Q2Insn *sg, char *out, size_t cap) {
  const Q2Insn *kd;
  int kv;
  if (sg == NULL || sg->rop != ROP_super_get || sg->nuse < 4) return 0;
  kv = rg_base(q, sg->use[3]);
  if (kv < 0 || kv >= q->nvalues || q->values[kv].insn < 0) return 0;
  kd = &q->insns[q->values[kv].insn];
  if (kd->rop != ROP_load_const || kd->narg < 3 || kd->arg[1].val != REG_CONST_ATOM) return 0;
  return qjs_aot_bundle_atom_name((uint32_t)kd->arg[2].val, out, cap) > 0;
}
/* The key of the call whose callee value (`call->use[1]` of a super call's synthetic form) is a super_get. */
static int rg_super_key(const RInst *I, const Q2Insn *call, char *out, size_t cap) {
  int cv = rg_base(&I->q, call->use[1]);
  if (cv < 0 || cv >= I->q.nvalues || I->q.values[cv].insn < 0) return 0;
  return rg_super_key_of(&I->q, &I->q.insns[I->q.values[cv].insn], out, cap);
}
/* The super link for `super.key(...)` / `super(...)` in the instance whose function object is `co`, running `dg`: its index, -1 when the function object is not one the init holds for good. */
static int rg_sup_add(RCtx *c, const RInst *I, const char *key, int ctor, const uint8_t dg[16]) {
  int k;
  if (!(strncmp(I->co, "rg_fv_", 6) == 0 || strncmp(I->co, "(JSObject *)JS_VALUE_GET_PTR(rgc_f_", 35) == 0 || strncmp(I->co, "rg_su_", 6) == 0)) return -1;
  for (k = 0; k < c->nsup; k++)
    if (c->sup[k].ctor == ctor && strcmp(c->sup[k].fn, I->co) == 0 && strcmp(c->sup[k].key, key) == 0 && memcmp(c->sup[k].dg, dg, 16) == 0) return k;
  if (c->nsup >= 8 || strlen(I->co) >= sizeof(c->sup[0].fn) || strlen(key) >= sizeof(c->sup[0].key)) return -1;
  snprintf(c->sup[c->nsup].fn, sizeof(c->sup[0].fn), "%s", I->co);
  snprintf(c->sup[c->nsup].key, sizeof(c->sup[0].key), "%s", key);
  c->sup[c->nsup].ctor = ctor;
  memcpy(c->sup[c->nsup].dg, dg, 16);
  return c->nsup++;
}
static int g_rg_fwd;   /* rg_call is expanding a wrapper's apply_arguments as a call of `this.m` (set around the call) */
static int rg_native_call(RCtx *c, int ii, const char *method, const Q2Insn *call, const char *resvar, int exit_pc);
static int rg_rty_typed(const RInst *I);
static int rg_virt_at(RCtx *c, const RInst *I, int u0, int thisop, const char *nm, int *fio);
static int rg_virt_brand(const RCons *K, int j);
static void rg_virt_put(RCtx *c, FILE *o, const RInst *I, int ki, int j, int u1, const char *recv);
static void rg_virt_get(RCtx *c, FILE *o, int ki, int j, const char *dst, const char *recv, int dty);
int g_vty_dv = -1;   /* the value whose typed local a virtual read just wrote: its load wrapper has nothing left to convert */
static void rg_virt_dst(const RInst *I, int dv, char *buf, size_t cap);   /* region_fn_var.inc: an instance whose result is a typed local */
static void rg_res_decl(FILE *o, const RInst *I);
static void rg_res_set(FILE *o, const RInst *I, int u0);
static void rg_res_get(FILE *o, const RInst *P, int dv, const char *resvar, const RInst *J);
static int rg_math_site(RCtx *c, RInst *I, const Q2Insn *call, const char *method, int *id, int *magic);   /* region_fn_native.inc */
enum { RT_BOT = 0, RT_I32 = 1, RT_F64 = 2, RT_ANY = 3 };   /* a region value's type (region_fn_var.inc) */
static int rg_tyof(const RInst *I, int v);   /* region_fn_var.inc */
static int rg_math_call(RCtx *c, int ii, const char *method, const Q2Insn *call, const char *resvar, int exit_pc, int id, int magic);   /* region_fn_native.inc */
static int rg_math_early(RCtx *c, RInst *I, int at, int rd, const char *method);
static int rg_elem_typed(RCtx *c, RInst *I, const Q2Insn *in, int u0, int u1, int dv, const char *xl);   /* region_fn_var.inc */
static int rg_put_typed(RCtx *c, RInst *I, const Q2Insn *in, int u0, int u1, int u2);
static void rg_ta_note(RCtx *c, const RInst *I, const Q2Insn *in, int u0, int store);
static void rg_ta_def(RCtx *c, RInst *I, const Q2Insn *in);
static int rg_arr_once(RCtx *c, const RInst *I, int v, char *ok, size_t n);
static void rg_fit_begin(RCtx *c, RInst *I, int b);
static void rg_fit_end(RCtx *c, RInst *I);
static void rg_two_loops(char **buf, size_t *len);
static int rg_put_arr(RCtx *c, RInst *I, int u0, int u1, int u2, const char *val);
/* QJS_AOT_REGION_NOINL=a-b,c-d (generator, a measurement knob): a callee whose source line lies in a listed range is not expanded; its call is made out of line like any call
   the bundle resolves to nothing. */
static int rg_noinl(const JSAotGenFunc *g) {
  extern double qjs_aot_prof_weight(const uint8_t dg[16]);
  const char *e = getenv("QJS_AOT_REGION_NOINL");
  const char *mw = getenv("QJS_AOT_REGION_NOINL_MINWT");
  const char *ml = getenv("QJS_AOT_REGION_NOINL_MINLEN");
  double minwt = mw ? atof(mw) : 0.2;
  int minlen = ml ? atoi(ml) : 512;
  if (g == NULL) return 0;
  /* Keep large, cold callees out of line so they do not inflate hot callers' frames and fetch stalls. */
  if (minwt > 0.0 && g->len >= minlen && qjs_aot_prof_weight(g->digest) < minwt) return 1;
  if (e == NULL) return 0;
  while (*e) {
    char *end;
    long a = strtol(e, &end, 10), b = a;
    if (end == e) break;
    if (*end == '-') { e = end + 1; b = strtol(e, &end, 10); }
    if ((long)g->line >= a && (long)g->line <= b) return 1;
    e = *end == ',' ? end + 1 : end;
    if (*end != ',') break;
  }
  return 0;
}
uint32_t e_builtin_atom_id(const char *str);   /* ops.c: a predefined atom's id by its text, 0 when there is none */
int qjs_aot_prof_callees(const uint8_t dg[16], int pc, int *n, char hex[4][33], int kind[4], unsigned long long hits[4]);
int qjs_aot_unit_has(const char hex[33]);
/* `f.bind(thisArg, a0, ...)` whose result `dv` is only ever called (a plain call with it as the callee, through moves): the indices of the uses, the last call in *last.
   0 when the value is used any other way, or a register it lives in is rewritten between the bind and the last call (an exit would copy a value that is not there). */
static int rg_vb_scan(const Q2Func *q, int dv, int bidx, int *last) {
  int k, j, reg = q->values[dv].reg, ncall = 0;
  *last = -1;
  for (k = 0; k < q->ninsns; k++) {
    const Q2Insn *x = &q->insns[k];
    int u = 0;
    for (j = 0; j < x->nuse; j++) if ((int32_t)x->use[j] >= 0 && x->use[j] < (unsigned)q->nvalues && rg_base(q, x->use[j]) == dv) u |= j == 0 ? 1 : 2;
    for (j = 0; j < x->win_n && x->win_val != NULL; j++) if ((int32_t)x->win_val[j] >= 0 && x->win_val[j] < (unsigned)q->nvalues && rg_base(q, x->win_val[j]) == dv) u |= 4;
    if (!u) continue;
    if (x->rop == ROP_move || x->rop == ROP_move_s || x->rop == ROP_move_xfer) continue;
    if (x->rop != ROP_call || u != 1 || k < bidx) return 0;
    *last = k;
    ncall++;
  }
  if (ncall == 0) return 0;
  for (k = bidx + 1; k <= *last && k < q->ninsns; k++) {
    const Q2Insn *x = &q->insns[k];
    for (j = 0; j < x->nredef; j++) if (x->redef_reg[j] == reg) return 0;
  }
  return 1;
}
static struct RVB *rg_vb_of(RInst *I, int v) {
  int j, b = rg_base(&I->q, (Q2ValueId)v);
  for (j = 0; j < I->nvb; j++) if (I->vb[j].dv == b) return &I->vb[j];
  return NULL;
}
/* The text that makes the bound function of a virtual bind (when its value still holds JS_UNINITIALIZED), put in the register's value: a frame an exit builds, or a call that is not expanded. */
static void rg_vb_mat(RStr *out, const RInst *I, const struct RVB *vb, const char *hex) {
  int j;
  rs_add(out, "    if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_UNINITIALIZED) { JSValue b_, a_[%d];\n", I->pfx, vb->dv, vb->nb + 1);
  rs_add(out, "      a_[0] = %sv%d;", I->pfx, vb->tv);
  for (j = 0; j < vb->nb; j++) rs_add(out, " a_[%d] = %sv%d;", j + 1, I->pfx, vb->av[j]);
  rs_add(out, "\n      b_ = qjs_aot_function_bind(ctx, rgp_%s[%d], %d, a_); if (JS_IsException(b_)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n", hex, vb->cp, vb->nb + 1);
  rs_add(out, "      rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, b_); %sv%d = b_;", I->pfx, vb->dv);
  for (j = 0; j < I->q.nvalues; j++) if (j != vb->dv && rg_base(&I->q, (Q2ValueId)j) == vb->dv) rs_add(out, " %sv%d = b_;", I->pfx, j);   /* the copies the moves made */
  rs_add(out, " }\n");
}
static int rg_nat_effect(const Q2Insn *x);
#include "region_fn_arrcb.inc"
/* A method call that is dispatched on the callee itself: the receiver's class cannot name the target (receivers that are plain objects of one shape, say the two objects of functions a hooks
   dispatcher swaps between: no constructor binds them), but every target the profile saw is a function the program stores once in a global, so the method read's value is compared with the
   function each global holds (the global is a constant path the facts watch). The read is then an ordinary field read (not deferred to the call), and a callee that is none of the arms leaves at the call. */
static int rg_noinl(const JSAotGenFunc *g);
static int rg_is_wrapper2(const JSAotGenFunc *g) {
  Q2Func q;
  RWrap w;
  int r;
  if (g->light_var_count != 2 || q2_build(g, &q) < 0) return 0;
  r = rg_wrapper2(&q, g, &w);
  q2_free(&q);
  return r;
}
static int rg_cid_site(RCtx *c, RInst *I, int call_idx, const char *method) {
  const Q2Func *fn = &I->q;
  const Q2Insn *call;
  const JSAotGenFunc *tg[RG_MAXT];
  QjsAotRecvClass cl[32];
  char gn[64], pn[4][40];
  int nt, t, nr, u, pnn = 0, recv_val;
  if (!rg_trust_on() || g_rg_fwd || I->wrap || I->g == NULL || getenv("QJS_AOT_REGION_NOCID") != NULL) return 0;
  if (call_idx < 0 || call_idx >= fn->ninsns) return 0;
  call = &fn->insns[call_idx];
  if (call->rop != ROP_call_method || call->nuse < 2 || call->ndef < 1 || call->win_n < 0 || call->win_n > 8 || (call->win_n > 0 && call->win_val == NULL)) return 0;
  if (!strcmp(method, "call") || !strcmp(method, "apply") || !strcmp(method, "push") || !strcmp(method, "pop") || rg_cold(I, call)) return 0;
  nt = qjs_aot_bundle_targets(I->g, call->pc, tg, RG_MAXT);
  if (nt < 1) return 0;
  for (t = 0; t < nt; t++)
    if (rg_noinl(tg[t]) || tg[t]->func_kind != 0 || tg[t]->ctl_count != 0 || (tg[t]->light_var_count > 0 && !rg_is_wrapper2(tg[t])) ||
        !qjs_aot_bundle_func_global(tg[t], gn, sizeof(gn)) || qjs_aot_bundle_global_writes(gn) != 1) return 0;
  recv_val = (int)call->use[1];
  nr = qjs_aot_bundle_receivers(I->g, call->pc, 2, cl, 32);
  if (nr <= 0) return !(nt == 1 && rg_cpath(fn, recv_val, pn, &pnn));
  if (nr == 1 && nt == 1 && !rg_cls_ok(c, &cl[0]) && rg_cpath(fn, recv_val, pn, &pnn)) return 0;   /* the static-method form */
  for (u = 0; u < nr; u++)
    if (!rg_cls_ok(c, &cl[u]) && !(!cl[u].one_shape && rg_clctor(c, &cl[u])[0] && cl[u].nfields >= 0 && cl[u].nfields <= 32 && qjs_aot_mshape_on())) return 1;
  return 0;
}

static int rg_call(RCtx *c, int ii, const char *method_in, const Q2Insn *call, char (*rootcur)[40], const Q2Func *root, int exit_pc, const char *resvar) {
  RInst *I = c->in[ii];
  const JSAotGenFunc *tg[RG_MAXT];
  int nt, t, gi, recv_val, k, clsmode = 0, clsite[RG_MAXT], thru = 0, kc[RG_MAXT], known = 0, tcp = -1, crecv = 0, sup = 0, supid = -1, cid = 0, cidq[RG_MAXT], pmeth = 0, pmq[4] = {-1, -1, -1, -1}, pmq_n = 0;
  char clctor[RG_MAXT][48];
  char method[40];
  FILE *o = c->o;
  Q2Insn supcall;
  Q2ValueId supwin[10];
  const int qpc = g_rg_qpc ? g_rg_qpc : call->pc;
  g_rg_qpc = 0;
  if (call->nuse < 2) return rg_fail(c, "pc %d: a call without a receiver", call->pc);
  if (strcmp(method_in, "<super>") == 0) {
    /* `super.m(args)`: a call of the function the super lookup found, on `this`. It is dispatched like `F.call(this, args)` (F a held function, the receiver the first window value), with F the value
       the lookup produced */
    int a_;
    if (call->win_n < 0 || call->win_n > 8 || (call->win_n > 0 && call->win_val == NULL)) return rg_fail(c, "pc %d: super call with %d arguments", call->pc, call->win_n);
    supcall = *call;
    supwin[0] = call->use[1];
    for (a_ = 0; a_ < call->win_n; a_++) supwin[a_ + 1] = call->win_val[a_];
    supcall.use[1] = call->use[0];
    supcall.win_n = call->win_n + 1;
    supcall.win_val = supwin;
    call = &supcall;
    sup = 1;
  }
  recv_val = (int)call->use[1];
  snprintf(method, sizeof(method), "%s", method_in);
  if (rg_trust_on() && rg_cold(I, call)) {
    /* a call the profile never executed: its whole subtree is pruned, the call leaves at its method read (AOT inlining principles: cold subtrees are exits) */
    if (c->emit) {
      char xl3[32];
      rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "cold-call", xl3, sizeof(xl3));
      fprintf(o, "    goto %s; /* .%s() at pc %d: never executed in the profile */\n", xl3, method, call->pc);
    }
    return 1;
  }
  nt = g_rg_fwd && I->cls1 > 0 ? qjs_aot_bundle_class_targets(I->g, qpc, I->cls1 - 1, tg, RG_MAXT) : qjs_aot_bundle_targets(I->g, qpc, tg, RG_MAXT);   /* a forwarding constructor is shared by every class Class.create made: the targets are the building object's class's */
  { int n_no = 0; for (t = 0; t < nt; t++) if (rg_noinl(tg[t])) n_no++; if (nt > 0 && n_no == nt) nt = 0; }
  if (sup) {
    if (nt != 1 || !rg_trust_on() || getenv("QJS_AOT_REGION_NOSUPER") != NULL) return rg_fail(c, "pc %d: super call with %d targets", call->pc, nt);
    if (rg_cold(I, call)) { if (c->emit) { char xl3[32]; rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "cold-call", xl3, sizeof(xl3)); fprintf(o, "    goto %s; /* super call at pc %d: never executed in the profile */\n", xl3, call->pc); } return 1; }
    thru = 1;
  }
  if (nt <= 0 && strcmp(method, "push") == 0 && rg_trust_on() && call->win_n == 1 && call->nuse >= 2 && call->ndef >= 1 && call->win_val != NULL)
    return rg_push(c, ii, call, rootcur, root, exit_pc);
  if (nt <= 0 && strcmp(method, "pop") == 0 && rg_trust_on() && call->win_n == 0 && call->nuse >= 2 && call->ndef >= 1) {
    if (!rg_pop(c, ii, call, rootcur, root, exit_pc)) return 0;
    return 1;   /* an element carried over a loop edge is parked in the owned list at the pop (rg_pop) */
  }
  if (nt <= 0 && strcmp(method, "call") == 0 && rg_trust_on() && call->win_n >= 1 && call->win_val != NULL && call->ndef >= 1) {
    nt = qjs_aot_bundle_thru_targets(I->g, qpc, tg, RG_MAXT);
    thru = nt > 0;
  }
  if (nt <= 0 && rg_cold(I, call)) {
    /* a call nothing is known about, where the profile never went: leave at the method read (the generic body does the read and the call) */
    if (c->emit) {
      char xl3[32];
      rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "cold-call", xl3, sizeof(xl3));
      fprintf(o, "    goto %s; /* .%s() at pc %d: never executed in the profile */\n", xl3, method, call->pc);
    }
    return 1;
  }
  if (nt <= 0) {
    int mid_, mmg_;
    if (rg_math_site(c, I, call, method, &mid_, &mmg_)) return rg_math_call(c, ii, method, call, resvar, exit_pc, mid_, mmg_);
  }
  if (nt <= 0 && ii == 0 && rg_trust_on() && !rg_cb_off() && call->win_n >= 1 && call->win_n <= 2 && call->win_val != NULL && call->nuse >= 2 && call->ndef >= 1) {
    RCbPlan cp_;
    if (rg_cb_plan(c, I, ii, (int)call->win_val[0], &cp_) && cp_.callidx == (int)(call - I->q.insns)) return rg_arrcb(c, ii, call, exit_pc, rootcur, root);
  }
  if (nt <= 0 && rg_trust_on() && rg_prof_on() && !thru && !sup && call->rop == ROP_call_method && call->nuse >= 2) {
    /* A site the bundle cannot resolve whose profile saw only compiled functions of the unit called there: one arm per callee, a receiver bound to its arm at its
       first sight among the shapes the profile saw at the method read */
    char pcal[4][33];
    int pkind[4], pn = 0, pk, ok_ = 1;
    unsigned long long phits[4];
    QjsAotSiteShapes S;
    if (qjs_aot_prof_callees(I->g->digest, call->next, &pn, pcal, pkind, phits) && pn >= 1 && pn <= 4) {
      int n_no_ = 0;
      for (pk = 0; pk < pn && ok_; pk++) {
        const JSAotGenFunc *g_ = pkind[pk] == 1 && qjs_aot_unit_has(pcal[pk]) ? qjs_aot_unit_func(pcal[pk]) : NULL;
        if (g_ == NULL) ok_ = 0;
        else { if (rg_noinl(g_)) n_no_++; tg[pk] = g_; }
      }
      if (ok_ && n_no_ == pn) ok_ = 0;
      if (ok_ && pn == 1 && getenv("QJS_AOT_REGION_NOPROFSTATIC") == NULL) {
        /* one function, on a receiver that a constant path names (a function put on a builtin object, `Math.random = ...`): the static-method form below, which finds it from the path at init */
        char pn1_[4][40];
        int pnn1_ = 0;
        if (rg_cpath(&I->q, recv_val, pn1_, &pnn1_)) { nt = 1; ok_ = 0; pn = 0; }
      }
      if (ok_ && !qjs_aot_prof_access_shapes(I->g->digest, exit_pc, 0, method, 0, &S) && !qjs_aot_prof_access_shapes(I->g->digest, exit_pc, 1, method, 0, &S)) {
        /* a method read the caches answer from the prototype has no record of its own: the receiver is one of the region's profile-bound dispatch shapes */
        S.n = 0;
        pmq_n = -1;
      }
      if (ok_ && (S.saturated || S.n > 4)) ok_ = 0;
      if (ok_ && pmq_n >= 0) {
        int j_;
        pmq_n = S.n;
        for (j_ = 0; j_ < S.n && ok_; j_++) {
          if (S.proto[j_] != 1 || strlen(S.digest[j_]) != 32) { ok_ = 0; break; }
          pmq[j_] = rg_dsh_idx(c, RG_KPROF, &S, j_);
          if (pmq[j_] < 0) ok_ = 0;
        }
      }
      if (ok_) { nt = pn; pmeth = 1; }
      else if (nt <= 0 && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: %s pc %d .%s: profile arms refused (callees %d, receiver shapes)\n", I->g->name, call->pc, method, pn);
    }
  }
  if (nt <= 0 && getenv("QJS_AOT_REGION_KEEPNATIVE") == NULL) {
    /* A site the bundle cannot resolve whose profile saw compiled functions called there: out of line it costs a property lookup and a generic
       call each time, which the ordinary body's per-site cache and direct entries avoid. The region is not built. */
    char pcal[4][33];
    int pkind[4], pn = 0, pk;
    unsigned long long phits[4];
    if (qjs_aot_prof_callees(I->g->digest, call->next, &pn, pcal, pkind, phits))
      for (pk = 0; pk < pn && pk < 4; pk++)
        if (pkind[pk] == 1 && qjs_aot_unit_has(pcal[pk]))
          { int nt2_ = 0, unk2_ = 0, bi2_ = 0, th2_ = 0; char cl2_[40] = "";
            int h2_ = qjs_aot_bundle_call_record(I->g, qpc, &nt2_, &unk2_, &bi2_, &th2_, cl2_, sizeof(cl2_));
            return rg_fail(c, "pc %d: .%s: the callee is not resolved and the profile saw compiled functions called here (record %d nt=%d unknown=%d builtin=%d)", call->pc, method, h2_, nt2_, unk2_, bi2_); }
  }
  for (t = 0; t < nt; t++) if (tg[t]->class_ctor) return rg_fail(c, "pc %d: .%s: a class constructor called without new", call->pc, method);
  if (nt <= 0) return rg_native_call(c, ii, method, call, resvar, exit_pc);   /* M5: a generic call out of line (region_fn_native.inc) */
  cid = !thru && !sup && nt >= 1 && rg_cid_site(c, I, (int)(call - I->q.insns), method);
  if (cid) {
    /* the callee is dispatched on: one constant path per arm (the global that holds the target function) */
    for (t = 0; t < nt; t++) {
      char pg_[4][40];
      if (!qjs_aot_bundle_func_global(tg[t], pg_[0], sizeof(pg_[0]))) return rg_fail(c, "pc %d: .%s: the callee arm has no global", call->pc, method);
      cidq[t] = rg_cp_add(c, pg_, 1);
      if (cidq[t] < 0) return rg_fail(c, "pc %d: too many constant paths", call->pc);
      kc[t] = -1;
    }
    known = 0; clsmode = 0; crecv = 0;
  } else
  if (rg_trust_on() && !thru) {
    /* TRUST: the receiver's classes are the analysis's (each one shape, a global constructor, one target); the dispatch compares the receiver's shape with the
       class shapes the region's init built, and `this` of an arm whose class is known needs no compare at all */
    QjsAotRecvClass cl[32];
    int nr = g_rg_fwd && I->cls1 > 0 ? qjs_aot_bundle_receivers_for(I->g, qpc, 2, I->cls1 - 1, cl, 32) : qjs_aot_bundle_receivers(I->g, qpc, 2, cl, 32), u, n = 0;
    /* a receiver that is one object a constant path names (`Color.prototype.multiplyScalar(...)`, a namespace of functions) and is no class with a global constructor: the static-method form below */
    if (nr == 1 && nt == 1 && !rg_cls_ok(c, &cl[0]) && !(getenv("QJS_AOT_REGION_CRECV") != NULL && getenv("QJS_AOT_REGION_CRECV")[0] == '0')) {
      char pn0[4][40];
      int pnn0 = 0;
      if (rg_cpath(&I->q, recv_val, pn0, &pnn0)) nr = 0;
    }
    if (pmeth) {
      int u_;
      for (u_ = 0; u_ < nt; u_++) { kc[u_] = -1; clsite[u_] = -1; clctor[u_][0] = 0; }
      known = 0; clsmode = 0; crecv = 0;
      goto recv_done;
    }
    if (nr <= 0) {
      char pn[4][40];
      int pnn = 0;
      int this_cp = I->ctp > 0 && rg_is_this(&I->q, (Q2ValueId)recv_val);
      if (nt == 1 && (this_cp || rg_cpath(&I->q, recv_val, pn, &pnn))) {
        /* a static method `G.f.m()` (or `this.m()` inside one): the receiver is the value of a constant path, the method one function found from it */
        tcp = this_cp ? I->ctp - 1 : rg_cp_add(c, pn, pnn);
        if (tcp < 0) return rg_fail(c, "pc %d: too many constant paths", call->pc);
        kc[0] = -1;
        crecv = 1;
        known = 1;
        clsmode = 0;
        goto recv_done;
      }
      if (getenv("QJS_AOT_REGION_WHY")) { char pn2[4][40]; int pn2n = 0, cp_ = rg_cpath(&I->q, recv_val, pn2, &pn2n); fprintf(stderr, "why: .%s pc %d: nr %d nt %d cpath %d (%s)\n", method, call->pc, nr, nt, cp_, pn2n ? pn2[0] : ""); }
      return rg_fail(c, "pc %d: .%s: the receiver classes are not proven (the dispatch would be learned at run time)", call->pc, method);
    }
    for (u = 0; u < nr; u++) {
      const JSAotGenFunc *cand[RG_MAXT];
      int k, w, nc, ci_;
      if (g_rg_fwd && I->cls1 > 0 && cl[u].site != I->cls1 - 1) continue;   /* the object being built is of one class */
      if (!rg_cls_ok(c, &cl[u]) && !(!cl[u].one_shape && rg_clctor(c, &cl[u])[0] && cl[u].nfields >= 0 && cl[u].nfields <= 32 && qjs_aot_mshape_on()))
        return rg_fail(c, "pc %d: .%s: receiver class %s is not bound once (%s)", call->pc, method, cl[u].label,
                       !cl[u].one_shape ? "more than one shape" : "no global constructor");
      /* the method's candidates for this class: one, or an override and what it overrides when the analysis cannot order them; the init binds the one the
         class's prototype chain finds (an arm per candidate, the others never taken) */
      if (cl[u].ntargets == 1 && cl[u].target != NULL) { cand[0] = cl[u].target; nc = 1; }
      else nc = qjs_aot_bundle_class_targets(I->g, qpc, cl[u].site, cand, RG_MAXT);
      if (nc <= 0) return rg_fail(c, "pc %d: .%s: receiver class %s has no resolved method", call->pc, method, cl[u].label);
      k = rg_cls_add(c, cl[u].site, rg_clctor(c, &cl[u]), cl[u].nfields, !cl[u].one_shape);
      if (k < 0) return rg_fail(c, "pc %d: .%s: class %s is not in the class table", call->pc, method, rg_clctor(c, &cl[u]));
      for (ci_ = 0; ci_ < nc; ci_++) {
        for (w = 0; w < n && !(kc[w] == k && tg[w] == cand[ci_]); w++) {}
        if (w < n) continue;
        if (n >= RG_MAXT) return rg_fail(c, "pc %d: .%s: more than %d dispatch arms", call->pc, method, RG_MAXT);
        kc[n] = k; tg[n] = cand[ci_]; clsite[n] = cl[u].site; snprintf(clctor[n], sizeof(clctor[0]), "%s", rg_clctor(c, &cl[u])); n++;
      }
    }
    if (g_rg_fwd && I->cls1 > 0) { if (n == 0) return rg_fail(c, "pc %d: .%s: the object being built is not among the forward's receiver classes", call->pc, method); known = 1; }
    if (ii == 0 && I->kcls == 0 && !c->emit && n > 0 && rg_is_this(&I->q, (Q2ValueId)recv_val) && getenv("QJS_AOT_REGION_NOROOTK") == NULL) {
      /* the root's `this`, when every arm of its first dispatch is one class: its shape is compared once at entry, and its own dispatches need no
         compare. The class's layout is a dependency of the word (an object leaving the shape breaks it, tested after every out-of-line call) */
      for (u = 1; u < n && kc[u] == kc[0]; u++) {}
      if (u == n && c->cls[kc[0]].nsh <= 1 && rg_cls_layout(&c->cls[kc[0]])) { I->kcls = kc[0] + 1; c->cls[kc[0]].need_layout = 1; }
    }
    if (I->kcls > 0 && rg_is_this(&I->q, (Q2ValueId)recv_val)) {
      int m = 0;
      for (u = 0; u < n; u++)
        if (kc[u] == I->kcls - 1) { kc[m] = kc[u]; tg[m] = tg[u]; clsite[m] = clsite[u]; snprintf(clctor[m], sizeof(clctor[0]), "%s", clctor[u]); m++; }
      if (m == 0) return rg_fail(c, "pc %d: .%s on `this` of class %s, which is not among the call's receivers", call->pc, method, c->cls[I->kcls - 1].ctor);
      n = m; known = 1;
    }
    if (n > 1 && getenv("QJS_AOT_REGION_NOARMSORT") == NULL) {
      /* the arms most often taken come first: the dispatch compares the receiver's shape with the class shapes in this order (a stable sort by how many times the profile
         entered each target) */
      unsigned long long hot[RG_MAXT];
      int a, b;
      for (a = 0; a < n; a++) hot[a] = qjs_aot_prof_entries(tg[a]->digest);
      for (a = 1; a < n; a++) {
        const JSAotGenFunc *tg_ = tg[a];
        int kc_ = kc[a], cs_ = clsite[a];
        char cc_[sizeof(clctor[0])];
        unsigned long long h_ = hot[a];
        memcpy(cc_, clctor[a], sizeof(cc_));
        for (b = a; b > 0 && hot[b - 1] < h_; b--) {
          tg[b] = tg[b - 1]; kc[b] = kc[b - 1]; clsite[b] = clsite[b - 1]; hot[b] = hot[b - 1];
          memcpy(clctor[b], clctor[b - 1], sizeof(clctor[0]));
        }
        tg[b] = tg_; kc[b] = kc_; clsite[b] = cs_; hot[b] = h_;
        memcpy(clctor[b], cc_, sizeof(cc_));
      }
    }
    nt = n;
    clsmode = 1;
  recv_done:;
  } else if (rg_trust_on() && thru) {
    char pn[4][40];
    int pnn = 0;
    if (nt != 1) return rg_fail(c, "pc %d: .call with %d targets", call->pc, nt);
    if (sup) {
      char key_[40];
      if (!rg_super_key(I, call, key_, sizeof(key_))) return rg_fail(c, "pc %d: super call whose key is not a name", call->pc);
      supid = rg_sup_add(c, I, key_, 0, tg[0]->digest);
      if (supid < 0) return rg_fail(c, "pc %d: super call in a function the init does not hold (%s)", call->pc, I->co);
    } else {
    if (!rg_cpath(&I->q, recv_val, pn, &pnn)) return rg_fail(c, "pc %d: .call on a function that is not a constant path G.f...", call->pc);
    tcp = rg_cp_add(c, pn, pnn);
    if (tcp < 0) return rg_fail(c, "pc %d: too many constant paths", call->pc);
    }
  } else {
    QjsAotRecvClass cl[32];
    int nr = rg_trust_on() && !thru ? qjs_aot_bundle_receivers(I->g, qpc, 2, cl, 8) : -1, ok = nr > 0 && nr <= RG_MAXT, u;
    for (u = 0; ok && u < nr; u++) {
      int w;
      if (cl[u].ntargets != 1 || cl[u].target == NULL || cl[u].escapes || !cl[u].one_shape || !rg_clctor(c, &cl[u])[0]) ok = 0;
      for (w = 0; ok && w < u; w++) if (strcmp(rg_clctor(c, &cl[w]), rg_clctor(c, &cl[u])) == 0) ok = 0;
    }
    if (ok) {
      nt = nr;
      for (u = 0; u < nr; u++) { tg[u] = cl[u].target; clsite[u] = cl[u].site; snprintf(clctor[u], sizeof(clctor[0]), "%s", rg_clctor(c, &cl[u])); }
      clsmode = 1;
    }
  }
  if (nt > 0 && getenv("QJS_AOT_REGION_FALLBACK") != NULL) {
    /* an arm whose method has a variable area (a `super` in it) cannot be inlined: the whole call runs out of line */
    int t2_;
    for (t2_ = 0; t2_ < nt; t2_++)
      if (tg[t2_]->light_var_count > 0 || tg[t2_]->ctl_count != 0 || tg[t2_]->func_kind != 0) return rg_native_call(c, ii, method, call, resvar, exit_pc);
  }
  gi = rg_guard(c, I->id, recv_val, call->pc, 1, method);
  if (gi < 0) return rg_fail(c, "too many guards");
  if (!c->emit) {
    RGuard *G = &c->gd[gi];
    G->thru = thru;
    G->cid = cid;
    for (t = 0; cid && t < nt; t++) G->cidq[t] = cidq[t];
    G->fwd = g_rg_fwd;
    G->pmeth = pmeth;
    if (pmeth) { int q_; G->npq = pmq_n; for (q_ = 0; q_ < pmq_n; q_++) G->pq[q_] = pmq[q_]; }   /* npq -1: any profile-bound dispatch shape of the region */
    if (G->ntg == 0) { G->ntg = nt; for (t = 0; t < nt; t++) G->tg[t] = tg[t]; G->cls_mode = clsmode; for (t = 0; clsmode && t < nt; t++) { G->cls_site[t] = clsite[t]; snprintf(G->cls_ctor[t], sizeof(G->cls_ctor[0]), "%s", clctor[t]); G->kcls[t] = kc[t]; } G->known = known; G->tcp = tcp; G->sup = supid + 1; G->crecv = crecv; G->getter = g_rg_getter; if (crecv) G->kcls[0] = -1; }
    else if (G->ntg != nt) return rg_fail(c, "pc %d: .%s dispatches differently at two sites", call->pc, method);
    else for (t = 0; t < nt; t++) if (G->tg[t] != tg[t]) return rg_fail(c, "pc %d: .%s dispatches differently at two sites", call->pc, method);
  }
  /* the arms */
  for (t = 0; t < nt; t++) {
    int ci;
    RInst *J;
    ci = c->nin++;
    J = rg_newinst(c, ci);
    if (!c->emit || J->g == NULL) {
      memset(J, 0, sizeof(*J));
      if (q2_build(tg[t], &J->q) < 0 || !J->q.ok) { q2_free(&J->q); J->g = NULL; return rg_fail(c, "pc %d: the callee's IR does not build", call->pc); }
      if (rg_root_packed_elems(&J->q)) { q2_free(&J->q); J->g = NULL; return rg_fail(c, "pc %d: the callee has an element site on packed storage", call->pc); }
      J->g = tg[t];
      if (tg[t]->light_var_count > 0) rg_vslot_prep(J, 0);
      if (tg[t]->light_var_count > 0 && !J->nvar_) {
        RWrap w2_;
        if (rg_trust_on() && !thru && rg_wrapper2(&J->q, J->g, &w2_)) {
          J->wrap = 2; J->nvar_ = 1; J->vt_slot_ = 0; J->vu_slot_ = 2; J->wr_uninit_pc = w2_.uninit_pc; J->wr_put_pc = 0x7fffffff; J->wr_read_pc = w2_.read_pc;
          snprintf(J->wr_g, sizeof(J->wr_g), "%s", w2_.method);
        }
      }
    }
    if (call->win_n > 8) return rg_fail(c, "pc %d: a call with more than 8 arguments", call->pc);
    {
      /* a receiver that is a global's value is never loaded by the region (it is undefined here): a callee that reads `this` would see the wrong object */
      int rb_ = rg_base(&I->q, (Q2ValueId)recv_val), di_ = (int32_t)rb_ >= 0 && rb_ < I->q.nvalues ? I->q.values[rb_].insn : -1, ji_;
      if (!rg_trust_on() && di_ >= 0 && di_ < I->q.ninsns && I->q.insns[di_].rop == ROP_get_global)
        for (ji_ = 0; ji_ < J->q.ninsns; ji_++) {
          int rp_ = J->q.insns[ji_].rop;
          if (rp_ == ROP_load_this || rp_ == ROP_get_this_field || rp_ == ROP_get_this_field2) return rg_fail(c, "pc %d: .%s is called on a global the region does not load, and it reads `this`", call->pc, method);
        }
    }
    if ((J->g->light_var_count > 0 && !J->nvar_) || J->g->ctl_count != 0 || J->g->func_kind != 0) {
      return rg_fail(c, "pc %d: the callee has a variable area or control records", call->pc);
    }
    if ((int32_t)call->def[0] < 0 || (int32_t)call->def[0] >= I->q.nvalues || I->q.values[call->def[0]].reg < 0) return rg_fail(c, "pc %d: the call's result has no register", call->pc);
    J->id = ci;
    J->cls1 = clsmode ? clsite[t] + 1 : 0;
    J->depth = I->depth + 1;
    snprintf(J->pfx, sizeof(J->pfx), "r%d_", ci);
    snprintf(J->self, sizeof(J->self), "%sv%u", I->pfx, (unsigned)(thru ? call->win_val[0] : (Q2ValueId)recv_val));
    if (g_rg_fwd) {
      /* the wrapper's own arguments, exactly as its caller passed them (argc included) */
      J->nargs = I->nargs;
      for (k = 0; k < J->nargs; k++) snprintf(J->arg[k], sizeof(J->arg[0]), "%s", I->arg[k]);
    } else {
    J->nargs = (thru ? call->win_n - 1 : call->win_n) > 8 ? 8 : (thru ? call->win_n - 1 : call->win_n);
    for (k = 0; k < J->nargs; k++) snprintf(J->arg[k], sizeof(J->arg[0]), "%sv%u", I->pfx, (unsigned)call->win_val[k + (thru ? 1 : 0)]);
    }
    J->owner_g = thru || cid ? -1 : gi;
    J->owner_t = thru || cid ? 0 : t;
    J->key = I->key * 1000003ull + (uint64_t)call->pc * 131u + (uint64_t)t + 1u;
    J->par = ii;
    J->par_call_pc = call->pc;
    J->par_read_pc = exit_pc;
    J->par_pc_after = call->next;
    J->par_dst = I->q.values[call->def[0]].reg;
    J->par_dv = (int)call->def[0];
    J->par_kind = 0;
    J->par_cons = 0;
    if (sup) snprintf(J->co, sizeof(J->co), "rg_su_%s_%d", c->hex, supid);
    else if (thru || cid) snprintf(J->co, sizeof(J->co), "rg_tf_%s_%d[%d]", c->hex, gi, t);
    else if (rg_trust_on() && pmeth) snprintf(J->co, sizeof(J->co), "(rg_fv_%s_%d[%d])", c->hex, gi, t);   /* bound and held by the arm's binder, not at init (no fixed cells) */
    else if (rg_trust_on()) snprintf(J->co, sizeof(J->co), "rg_fv_%s_%d[%d]", c->hex, gi, t);   /* bound and held at init */
    else snprintf(J->co, sizeof(J->co), "rg_fo_%s_%d(ctx, %s, %d)", c->hex, gi, J->self, t);
    J->kcls = rg_trust_on() && !thru && !crecv && !cid ? kc[t] + 1 : 0;
    J->ctp = rg_trust_on() && crecv ? tcp + 1 : 0;
    J->ool = rg_trust_on() && getenv("QJS_AOT_REGION_NOOOL") == NULL && rg_has_loop(&J->q);
    if (sup && J->ool) return rg_fail(c, "pc %d: a super call whose target has a loop", call->pc);
    if (J->ool && c->loopinl && nt == 1 && J->q.nvalues <= (getenv("QJS_AOT_REGION_LOOPINL_FN") != NULL && strcmp(J->g->name, getenv("QJS_AOT_REGION_LOOPINL_FN")) == 0 ? 800 : getenv("QJS_AOT_REGION_LOOPINL_MAX") ? atoi(getenv("QJS_AOT_REGION_LOOPINL_MAX")) : 400)) {
      /* a small loop callee with one target, not on the call chain already (a recursion): expanded in place, its loop a loop of the region */
      int a_, rec_ = 0;
      for (a_ = ii; a_ >= 0 && !rec_; a_ = c->in[a_]->par) { if (c->in[a_]->g == J->g) rec_ = 1; if (a_ == 0) break; }
      if (!rec_) J->ool = 0;
      if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "loopinl: %s (%d values) at pc %d: %s\n", J->g->name[0] ? J->g->name : "<anon>", J->q.nvalues, call->pc, rec_ ? "recursive, out of line" : "inlined");
    } else if (J->ool && c->loopinl && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "loopinl: %s (%d values) at pc %d: out of line (%s)\n", J->g->name[0] ? J->g->name : "<anon>", J->q.nvalues, call->pc, nt != 1 ? "several targets" : "too large");
    if (!c->emit && getenv("QJS_AOT_REGION_WHY")) {
      /* one line per inlined instance: the callee's digest prefix, its source line, and the values it adds to the region */
      char dh_[9];
      int q_;
      for (q_ = 0; q_ < 4; q_++) snprintf(dh_ + q_ * 2, 3, "%02x", J->g->digest[q_]);
      fprintf(stderr, "why: inline root %.8s inst %d callee %s line %d values %d pc %d%s\n",
              c->hex, ci, dh_, J->g->line, J->q.nvalues, call->pc, J->ool ? " out-of-line" : "");
    }
    if (rg_trust_on() && g_ncut > 0 && (rg_cut_has(J->key) || rg_cut_has(rg_fncut_key(J->g)))) J->ool = 1;   /* cut by the line cap, or a function the region could not expand */
    if (J->ool && !c->emit) { c->opaque = 1; c->ool = 1; }
    if (rg_trust_on() && thru && I->kcls > 0 && call->win_n >= 1 && rg_is_this(&I->q, call->win_val[0])) { J->kcls = I->kcls; J->cls1 = I->cls1; }
    /* a super-constructor call on the object this region is constructing: the callee builds the same object */
    J->fresh = (thru && I->fresh && I->cons > 0 && rg_is_this(&I->q, call->win_val[0])) || (g_rg_fwd && I->fresh && I->cons > 0 && rg_is_this(&I->q, (Q2ValueId)recv_val));
    if (J->fresh && J->ool) {
      /* an out-of-line super-constructor would see the object: only once it is complete, and then it is an ordinary object to it */
      if (!c->cons[I->cons - 1].esc) return rg_fail(c, "pc %d: an out-of-line super-constructor call on an object still being built", call->pc);
      J->fresh = 0;
    }
    J->cons = J->fresh ? I->cons : 0;
    J->ploop = I->ploop || I->curloop;
    if (!J->ool && J->depth > 14) return rg_fail(c, "inlining deeper than 14 (the exit chain holds 16 frames)");
  }
  if (!c->emit) {
    /* every arm expanded in place: the call op is no effect of its own (the arms' ops are judged one by one) */
    int ab_ = c->nin - nt, all_ = 1;
    for (t = 0; t < nt; t++) if (c->in[ab_ + t]->ool) all_ = 0;
    if (all_ && nt > 0) rg_noeff_add(c, I->id, call->pc);
  }
  /* In the second pass the instances created above are the ones the first pass made, in the same order, so index them from the first of this call. */
  if (c->emit) {
    int base = c->nin - nt;
    RGuard *G = &c->gd[gi];
    /* The unguarded form (one resolved target, nothing to verify) takes any receiver for the one the bundle knows. A receiver the bundle cannot see (an object a host
       inserted, whose own method of that name shadows) would run the target's code on it. So the receiver's shape is still checked against the learned shapes
       (rg_lookup: a load and a compare), and only the table switch is dropped; QJS_AOT_REGION_UNGUARDED restores the bare form (a vkit knob: t-trust-delete aborts or
       computes a wrong value with it). */
    int skipl_ = nt == 1 && rg_trust_on() && G->ncommon == 0 && G->nreq[0] == 0 && getenv("QJS_AOT_REGION_UNGUARDED") != NULL;
    int sw0_ = nt == 1 && rg_trust_on() && G->ncommon == 0 && G->nreq[0] == 0;
    fprintf(o, "    { /* %s.%s() at pc %d */\n", I->pfx, method, call->pc);
    if (rg_trust_on()) {
      /* TRUST: no learner. The receiver's shape against the class shapes bound at init (a held shape is its class: the prototype is part of it, and the
         methods found through it are facts of the word); X of `X.call` against the function the constant path named; `this` of a known class: one arm */
      char val[40], xl2[32];
      int tt;
      snprintf(val, sizeof(val), "%sv%u", I->pfx, (unsigned)(cid ? call->use[0] : (Q2ValueId)recv_val));
      rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "dispatch-class", xl2, sizeof(xl2));
      if (g_rg_fwd && getenv("QJS_AOT_REGION_WRAPEXIT_BUILD") != NULL) fprintf(o, "      if (__builtin_expect(rg_wrapexit_%s(), 0)) goto %s;   /* vkit: a forced exit at the forward's method read */\n", c->hex, xl2);
      if (cid) {
        /* the callee value against the function of each arm's global */
        int tt;
        fprintf(o, "      int gix_%d = -1;\n      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n      { const void *xp_ = JS_VALUE_GET_PTR(%s);\n", gi, val, xl2, val);
        for (tt = 0; tt < nt; tt++) fprintf(o, "        %sif ((const void *)rg_tf_%s_%d[%d] == xp_) gix_%d = %d;\n", tt ? "else " : "", c->hex, gi, tt, gi, tt);
        fprintf(o, "      }\n      switch (gix_%d) {\n", gi);
      } else
      if (nt == 1 && !G->known && !thru && c->nhk < 250 && rg_hoist_on(c) && (I->curloop || I->ploop) && rg_inv_has(c, val) && rg_orig(c, val) != NULL) {
        /* the same, the check made once at the region's entry (a receiver of another shape sends the whole run to the generic body) */
        const char *ov = rg_orig(c, val);
        char key[120];
        int k_;
        snprintf(key, sizeof(key), "S|%s|%d", ov, gi);
        if (rg_hk(c, key, &k_) == 0)
          {
            char eq_[900], sx_[160];
            snprintf(sx_, sizeof(sx_), "*(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE)", ov);
            rg_arm_eq(c, gi, 0, sx_, eq_, sizeof(eq_));
            rs_add(&c->hoist, "    if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || !(%s), 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n    rgmv_%d = 1;\n", ov, eq_, c->hex, k_);
          }
        c->in[base]->hver = 1;
        fprintf(o, "      switch (0) {\n");
      } else
      if (nt == 1 && !G->known && !thru && rg_inv_on(c) && (I->curloop || I->ploop) && rg_inv_has(c, val)) {
        /* one arm on a receiver that is the same object on every pass (its shape cannot change: the region adds no field to an object it did not make) */
        int k_ = c->nmemo++;
        {
          char eq_[900], sx_[160];
          snprintf(sx_, sizeof(sx_), "*(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE)", val);
          rg_arm_eq(c, gi, 0, sx_, eq_, sizeof(eq_));
          fprintf(o, "      if (__builtin_expect(!rgmv_%d, 0)) { if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || !(%s), 0)) goto %s; rgmv_%d = 1; }\n", k_, val, eq_, xl2, k_);
        }
        fprintf(o, "      switch (0) {\n");
      } else if (nt == 1 && !G->known) {
        /* one arm: a compare and an exit (no arm index to select) */
        if (thru) fprintf(o, "      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(%s) != (const void *)rg_tf_%s_%d[0], 0)) goto %s;\n", val, val, c->hex, gi, xl2);
        else {
          char eq_[900], sx_[160];
          snprintf(sx_, sizeof(sx_), "*(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE)", val);
          rg_arm_eq(c, gi, 0, sx_, eq_, sizeof(eq_));
          if (G->pmeth && rg_rmemo_on() && rg_ral_cls(c, val) >= 0) {
            /* a region-stable receiver: the arm is found once per generation (and object) */
            int m_ = c->npmm++;
            fprintf(o, "      if (__builtin_expect(rgpg_%d != rggen_ || rgpo_%d != JS_VALUE_GET_PTR(%s) || JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) { if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || !(%s), 0)) goto %s; rgpg_%d = rggen_; rgpo_%d = JS_VALUE_GET_PTR(%s); }\n",
                    m_, m_, val, val, val, eq_, xl2, m_, m_, val);
          } else
          fprintf(o, "      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || !(%s), 0)) goto %s;\n", val, eq_, xl2);
        }
        fprintf(o, "      switch (0) {\n");
      } else if (thru) {
        fprintf(o, "      int gix_%d = -1;\n      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n      { const void *xp_ = JS_VALUE_GET_PTR(%s);\n", gi, val, xl2, val);
        for (tt = 0; tt < nt; tt++) fprintf(o, "        %sif ((const void *)rg_tf_%s_%d[%d] == xp_) gix_%d = %d;\n", tt ? "else " : "", c->hex, gi, tt, gi, tt);
        fprintf(o, "      }\n      switch (gix_%d) {\n", gi);
      } else if (G->known) {
        /* `this` of a known class: the arm is the candidate the init bound */
        if (nt == 1) fprintf(o, "      switch (0) {\n");
        else fprintf(o, "      switch (rg_kt_%s_%d) {\n", c->hex, gi);
      } else {
        fprintf(o, "      int gix_%d = -1;\n      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n", gi, val, xl2);
        fprintf(o, "      { const void *sh_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n", val);
        /* an arm's shape is its class's, or NULL when the init found another candidate's method on that class */
        for (tt = 0; tt < nt; tt++) { char eq_[900]; rg_arm_eq(c, gi, tt, "sh_", eq_, sizeof(eq_)); fprintf(o, "        %sif (%s) gix_%d = %d;\n", tt ? "else " : "", eq_, gi, tt); }
        fprintf(o, "      }\n      switch (gix_%d) {\n", gi);
      }
    } else {
    {
      char val[40];
      char xl2[32];
      snprintf(val, sizeof(val), "%sv%u", I->pfx, (unsigned)recv_val);
      rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "dispatch-lookup", xl2, sizeof(xl2));
      if (thru) {
        int tt;
        fprintf(o, "      int gix_%d;\n      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT, 0)) goto %s;\n      { const void *xp_ = JS_VALUE_GET_PTR(%s);\n", gi, val, xl2, val);
        for (tt = 0; tt < nt; tt++) fprintf(o, "        %sif ((const void *)rg_tf_%s_%d[%d] == xp_) gix_%d = %d;\n", tt ? "else " : "", c->hex, gi, tt, gi, tt);
        fprintf(o, "        else { gix_%d = rg_learn_%s_%d(ctx, %s); if (gix_%d < 0) goto %s; } }\n", gi, c->hex, gi, val, gi, xl2);
      } else if (!(skipl_)) rg_lookup(c, gi, val, xl2, "      ");
      else {
        /* no shape lookup, but the word must hold this dispatch's facts (the layout of the receiver's shape, the method chain): learn once, from the first receiver */
        fprintf(o, "      int gix_%d = 0;\n      if (__builtin_expect(!rg_sk_%s_%d, 0)) { if (rg_learn_%s_%d(ctx, %s) < 0) goto %s; rg_sk_%s_%d = 1; }\n", gi, c->hex, gi, c->hex, gi, val, xl2, c->hex, gi);
      }
    }
    if (thru) fprintf(o, "      switch (gix_%d) {\n", gi);
    else if (skipl_ || sw0_) fprintf(o, "      switch (0) {\n");
    else fprintf(o, "      switch (rg_tg_%s_%d[gix_%d]) {\n", c->hex, gi, gi);
    }
    for (t = 0; t < nt; t++) {
      RInst *J = c->in[base + t];
      fprintf(o, "      case %d: {\n", t);
      if (J->ool) {
        if (c->emit) rg_mark_eff(c, ii);
        /* an out-of-line call (TRUST): the callee runs its own compiled body. Every value the region's frames hold is a borrow the callee could free, so
           each is kept alive (a reference held to the region's end); the result is owned and held the same way; after the call the word is tested
           (the callee may have broken a fact) and a broken word leaves after the call with the result in place */
        int ka, reg, rk_ = -1;
        char xo[32];
        rg_note_park(c, ii);   /* the result is owned to the region's end (or until a back edge frees it) */
        {
          /* the callee's own native entry when the unit has one (what JS_Call reaches after its dispatch), its argument buffer padded to the
             callee's parameter count as the engine's call would */
          int nb_ = J->nargs > J->g->arg_count ? J->nargs : J->g->arg_count;
          char hx_[33];
          rg_hexof(J->g, hx_);
          fprintf(o, "        JSValue av_[%d];\n", nb_ > 0 ? nb_ : 1);
          for (ka = 0; ka < J->nargs; ka++) fprintf(o, "        av_[%d] = %s;\n", ka, J->arg[ka]);
          for (; ka < nb_; ka++) fprintf(o, "        av_[%d] = JS_UNDEFINED;\n", ka);
          {
            /* stack objects lent to the callee: made real before the call, adopted back after it (the callee may have moved them to the heap) */
            RStr lpre = {0}, lpost = {0};
            unsigned lneed = 0;
            int nl = c->emit ? rg_lend_text(c, ii, (int)(call - I->q.insns), &lpre, &lpost, &lneed) : 0;
            if (nl < 0) { free(lpre.p); free(lpost.p); return rg_fail(c, "pc %d: a lent object is virtual or paired with an Array", call->pc); }
            if (nl > 0) {
              if (getenv("QJS_AOT_REGION_NODIRECTCALL") != NULL) return rg_fail(c, "pc %d: a lent object needs the direct call", call->pc);
              rg_lent_assume(hx_, c->hex, lneed);
              fprintf(o, "#if !defined(Q2_NATIVE_%s) || !defined(RG_LENT_%s) || (RG_LENT_%s & %uu) != %uu\n#error \"a stack object is lent to a function that does not take it\"\n#endif\n", hx_, hx_, hx_, lneed, lneed);
              if (lpre.p) fputs(lpre.p, o);
            }
            rg_ool_live(c, ii, call, nt == 1, o);
            rg_emit_cap(c, ii, call->pc, o);
            {
              int q_;
              rk_ = -1;
              for (q_ = 0; q_ < c->ncons; q_++) if (c->cons[q_].rslot && c->cons[q_].stack && c->cons[q_].inst == ii && c->cons[q_].pc == call->pc) rk_ = q_;
            }
            if (rk_ >= 0 && getenv("QJS_AOT_REGION_NODIRECTCALL") == NULL) {
              /* the result may come back in a block of this frame: an empty shell goes to the callee's aot_nr_ entry (when it has one); the previous incarnation of the block is released first */
              RStr rt_ = {0};
              char csln_[48] = "";
              int cs_ = qjs_aot_cs_site(c->hex, call->pc, hx_);
              if (cs_ >= 0) snprintf(csln_, sizeof(csln_), "          E_CS_NOTE(%d);\n", cs_);
              rg_sk_release_text(c, rk_, &rt_);
              fprintf(o, "#ifdef Q2_CALLED_%s\n#ifdef RG_RETSLOT_%s\n        { %s JSValue rsv_ = qjs_aot_stack_shell(skb_%d, sizeof skb_%d, 8u);\n%s          JSValue r_ = %s ? aot_nr_%s(ctx, f, (JSObject *)(%s), %s, av_, %d, &rsv_) : JS_Call(ctx, JS_MKPTR(JS_TAG_OBJECT, %s), %s, %d, av_);\n#else\n",
                      hx_, hx_, rt_.p ? rt_.p : "", rk_, rk_, csln_,
                      "1", hx_, J->co, J->self, J->nargs, J->co, J->self, J->nargs);
              fprintf(o, "        { JSValue r_ = aot_n_%s(ctx, f, (JSObject *)(%s), %s, av_, %d);\n#endif\n#else\n", hx_, J->co, J->self, J->nargs);
              free(rt_.p);
            } else {
              char csln_[48] = "";
              int cs_ = qjs_aot_cs_site(c->hex, call->pc, hx_);
              if (cs_ >= 0) snprintf(csln_, sizeof(csln_), "        E_CS_NOTE(%d);\n", cs_);
              fprintf(o, "#ifdef Q2_CALLED_%s\n        { %sJSValue r_ = E_SEL(%s, aot_n_%s(ctx, f, (JSObject *)(%s), %s, av_, %d), JS_Call(ctx, JS_MKPTR(JS_TAG_OBJECT, %s), %s, %d, av_));\n#else\n",
                      hx_, csln_, getenv("QJS_AOT_REGION_NODIRECTCALL") ? "0" : "1", hx_, J->co, J->self, J->nargs, J->co, J->self, J->nargs);
            }
            fprintf(o, "        { JSValue r_ = JS_Call(ctx, JS_MKPTR(JS_TAG_OBJECT, %s), %s, %d, av_);\n#endif\n", J->co, J->self, J->nargs);
            if (nl > 0 && lpost.p) fputs(lpost.p, o);
            free(lpre.p); free(lpost.p);
          }
        }
        rg_emit_uncap(c, ii, o);
        fprintf(o, "          if (__builtin_expect(JS_IsException(r_), 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n");
        if (rk_ >= 0) { char hy_[33]; rg_hexof(J->g, hy_); fprintf(o, "#ifdef RG_RETSLOT_%s\n          if (JS_VALUE_GET_TAG(r_) == JS_TAG_OBJECT && JS_VALUE_GET_PTR(r_) == JS_VALUE_GET_PTR(SKV_%d)) sk_%d = 1; else\n#endif\n", hy_, rk_, rk_); }
        fprintf(o, "          rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, r_); %s = r_; }\n", resvar);
        reg = (int32_t)call->def[0] >= 0 && (int32_t)call->def[0] < I->q.nvalues ? I->q.values[call->def[0]].reg : -1;
        if (I->cur != NULL && reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%s", resvar);
        rg_xlabel(c, rg_xit_x(c, ii, call->next), call->pc, "ool-facts", xo, sizeof(xo));
        fprintf(o, "        if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1) || rgon_ >= RG_OWNCAP, 0)) goto %s;\n        break; }\n", c->hex, xo);
        continue;
      }
      if (!rg_walk_inst(c, base + t, rootcur, root)) return 0;
      rg_res_get(o, I, (int)call->def[0], resvar, J);
      fprintf(o, "        break; }\n");
    }
    {
      /* every arm called out of line: whichever ran put its result in the owned list, so the result needs no reference of its own across a later call */
      int all_ = 1, t2, k2;
      for (t2 = 0; t2 < nt; t2++) if (!c->in[base + t2]->ool) all_ = 0;
      for (k2 = 0; all_ && k2 < c->nownres; k2++) if (strcmp(c->ownres[k2], resvar) == 0) all_ = 0;
      if (all_ && c->nownres < 256 && strlen(resvar) < sizeof(c->ownres[0])) snprintf(c->ownres[c->nownres++], sizeof(c->ownres[0]), "%s", resvar);
    }
    {
      char xd[32];
      rg_xlabel(c, rg_xit(c, ii, exit_pc), call->pc, "dispatch-default", xd, sizeof(xd));
      fprintf(o, "      default: goto %s;\n      }\n    }\n", xd);
    }
    (void)G;
  } else {
    int base = c->nin - nt;
    for (t = 0; t < nt; t++)
      if (!c->in[base + t]->ool && !rg_walk_inst(c, base + t, rootcur, root)) return 0;
    if (nt == 1 && c->in[base]->ool && rg_retslot_on() && (int32_t)call->def[0] >= 0 && (int32_t)call->def[0] < I->q.nvalues) {
      /* the result of an out-of-line call: a block of this frame the callee may return its object in (decided like any stack object; the call passes a shell for it) */
      int kr = rg_cons(c, ii, call->pc);
      if (kr >= 0) {
        RCons *R = &c->cons[kr];
        R->kind = 0; R->direct = 1; R->esc = 0; R->rslot = 1; R->nn = 0; R->accroom = 8; R->site = -1;
        snprintf(R->gname, sizeof(R->gname), "<result>");
      }
    }
  }
  return 1;
}

static const char *rg_cmpop(int rop) {
  switch (rop) {
    case ROP_lt: return "<";
    case ROP_lte: return "<=";
    case ROP_gt: return ">";
    case ROP_gte: return ">=";
    case ROP_eq: case ROP_strict_eq: return "==";
    case ROP_neq: case ROP_strict_neq: return "!=";
  }
  return NULL;
}

static const char *rg_subop(int sub) {
  switch (sub & 0x3f) {
    case REG_BIN_LT: return "<";
    case REG_BIN_LTE: return "<=";
    case REG_BIN_GT: return ">";
    case REG_BIN_GTE: return ">=";
    case REG_BIN_EQ: case REG_BIN_STRICT_EQ: return "==";
    case REG_BIN_NEQ: case REG_BIN_STRICT_NEQ: return "!=";
  }
  return NULL;
}

/* `a <sub> b` on two values of C text (the arithmetic of the add/sub/mul/div cases above, and the number comparisons): an int pair gives an int when the result is one,
   anything else that is a number gives a double, any other operand leaves through `xl`. */
static void rg_arith(FILE *o, int sub, const char *dst, const char *a, const char *b, const char *xl) {
  if (sub == REG_BIN_POW) {
    /* numbers only, as the engine's: two ints give an int when the result is one, anything else a double that is not normalised */
    fprintf(o, "          double x_, y_, d_; int ia_ = JS_VALUE_GET_TAG(%s) == JS_TAG_INT, ib_ = JS_VALUE_GET_TAG(%s) == JS_TAG_INT;\n", a, b);
    fprintf(o, "          if (ia_) x_ = JS_VALUE_GET_INT(%s); else if (Q2_ISF64(%s)) x_ = JS_VALUE_GET_FLOAT64(%s); else goto %s;\n", a, a, a, xl);
    fprintf(o, "          if (ib_) y_ = JS_VALUE_GET_INT(%s); else if (Q2_ISF64(%s)) y_ = JS_VALUE_GET_FLOAT64(%s); else goto %s;\n", b, b, b, xl);
    fprintf(o, "          d_ = q2_pow(x_, y_);\n");
    fprintf(o, "          if (ia_ && ib_ && d_ >= -2147483648.0 && d_ <= 2147483647.0 && d_ == (double)(int32_t)d_ && !(d_ == 0 && __builtin_signbit(d_))) %s = JS_MKVAL(JS_TAG_INT, (int32_t)d_);\n", dst);
    fprintf(o, "          else %s = __JS_NewFloat64(d_);\n", dst);
    return;
  }
  const char *opc = sub == REG_BIN_ADD ? "+" : sub == REG_BIN_SUB ? "-" : sub == REG_BIN_MUL ? "*" : sub == REG_BIN_DIV ? "/" : NULL;
  const char *cmp = rg_subop(sub);
  fprintf(o, "        { double x_, y_; int ia_ = JS_VALUE_GET_TAG(%s) == JS_TAG_INT, ib_ = JS_VALUE_GET_TAG(%s) == JS_TAG_INT;\n", a, b);
  if (opc != NULL) {
    fprintf(o, "          if (ia_ && ib_) {\n");
    if (sub == REG_BIN_DIV) {
      fprintf(o, "            double d_ = (double)JS_VALUE_GET_INT(%s) / (double)JS_VALUE_GET_INT(%s); int32_t t_ = d_ >= -2147483648.0 && d_ <= 2147483647.0 ? (int32_t)d_ : 0;\n", a, b);
      fprintf(o, "            %s = E_SEL(d_ == (double)t_ && !(t_ == 0 && __builtin_signbit(d_)) && d_ >= -2147483648.0 && d_ <= 2147483647.0, JS_MKVAL(JS_TAG_INT, t_), __JS_NewFloat64(d_));\n", dst);
    } else {
      fprintf(o, "            int64_t r_ = (int64_t)JS_VALUE_GET_INT(%s) %s (int64_t)JS_VALUE_GET_INT(%s);\n", a, opc, b);
      if (sub == REG_BIN_MUL)
        fprintf(o, "            if (r_ == 0 && (JS_VALUE_GET_INT(%s) < 0 || JS_VALUE_GET_INT(%s) < 0)) %s = __JS_NewFloat64(-0.0); else\n", a, b, dst);
      fprintf(o, "            %s = E_SEL(r_ >= INT32_MIN && r_ <= INT32_MAX, JS_MKVAL(JS_TAG_INT, (int32_t)r_), __JS_NewFloat64((double)r_));\n", dst);
    }
    fprintf(o, "          } else {\n");
  } else {
    fprintf(o, "          if (__builtin_expect(ia_ && ib_, 1)) %s = (JS_VALUE_GET_INT(%s) %s JS_VALUE_GET_INT(%s)) ? JS_TRUE : JS_FALSE;\n", dst, a, cmp, b);
    fprintf(o, "          else {\n");
  }
  fprintf(o, "          if (ia_) x_ = JS_VALUE_GET_INT(%s); else if (Q2_ISF64(%s)) x_ = JS_VALUE_GET_FLOAT64(%s); else goto %s;\n", a, a, a, xl);
  fprintf(o, "          if (ib_) y_ = JS_VALUE_GET_INT(%s); else if (Q2_ISF64(%s)) y_ = JS_VALUE_GET_FLOAT64(%s); else goto %s;\n", b, b, b, xl);
  if (opc != NULL) fprintf(o, "          %s = __JS_NewFloat64(x_ %s y_); } }\n", dst, opc);
  else fprintf(o, "          %s = x_ %s y_ ? JS_TRUE : JS_FALSE; } }\n", dst, cmp);
}

/* int32 payload of a value, or exit */
#define RG_INT(var, expr, xl) fprintf(o, "        int32_t %s; if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s; %s = JS_VALUE_GET_INT(%s);\n", var, expr, xl, var, expr)

/* Translate one instance. `rootcur` is the root's register-to-value table (NULL in the first walk); every instance keeps its own (I->cur), and an exit anywhere
   materialises the whole chain of frames (rg_xit). */
/* file-scope helpers of the mechanisms added in the R3 batch; one fragment per mechanism (each owned by one author) */
#include "region_fn_bit.inc"
#include "region_fn_native.inc"
#include "region_fn_var.inc"
/* Whether field `ni` (.name) of construct ki holds only undefined, a constant or typed numbers while the region constructs the object: every store to a field of that name in the
   constructor instances of the construct is of a typed number, and the fields initializer puts no reference there. */
static int rg_num_field(RCtx *c, int ki, int ni, const char *name) {
  const RCons *K = &c->cons[ki];
  int i, k, seen = 0;
  if (getenv("QJS_AOT_REGION_NONUMSTORE") != NULL || ((K->firef | K->pre) & (1u << ni)) || name[0] == '#') return 0;
  for (i = 0; i < c->nin_total; i++) {
    const RInst *J = c->in[i];
    if (J == NULL || J->cons != ki + 1) continue;
    if (J->ool) return 0;
    seen = 1;
    for (k = 0; k < J->q.ninsns; k++) {
      const Q2Insn *in = &J->q.insns[k];
      char nm[40];
      if (in->rop == ROP_put_field || in->rop == ROP_put_field_xfer) {
        if (!rg_atom(in, nm, sizeof(nm))) return 0;
        if (strcmp(nm, name) == 0 && (in->nuse < 2 || !rg_ty_num(J, (int)in->use[1]))) return 0;
      } else if (in->rop == ROP_put_element || in->rop == ROP_put_element_xfer) return 0;   /* the element can be this field */
    }
  }
  return seen;
}
/* Two element stores in a row that may exchange two elements, `t = a[i]; a[i] = a[j]; a[j] = t`: the index of the store after `at` when both go to one array (one value, or the same field of
   one object read again), nothing between them has an effect, and the second one's operands exist at the first; else -1. */
static int rg_swap_pair(const RInst *I, int at) {
  const Q2Func *fn = &I->q;
  const Q2Insn *p1 = &fn->insns[at], *p2 = NULL;
  const Q2Block *T = NULL;
  int b, k, hop, d, at2 = -1, bt[64], nbt = 0;
  if (p1->nuse < 3 || getenv("QJS_AOT_REGION_NOSWAP") != NULL) return -1;
  for (b = 0; b < fn->nblocks && T == NULL; b++) if (at >= fn->blocks[b].first_insn && at < fn->blocks[b].first_insn + fn->blocks[b].ninsns) T = &fn->blocks[b];
  if (T == NULL) return -1;
  k = at + 1;
  for (hop = 0; hop < 4 && p2 == NULL; hop++) {
    for (; k < T->first_insn + T->ninsns; k++) {
      const Q2Insn *x = &fn->insns[k];
      if (x->rop == ROP_put_element || x->rop == ROP_put_element_xfer) { p2 = x; at2 = k; break; }
      if (rg_nat_effect(x) || nbt == 64) return -1;
      bt[nbt++] = k;
    }
    if (p2 != NULL) break;
    if (T->nsucc != 1 || T->succ_block[0] < 0 || T->succ_block[0] >= fn->nblocks) return -1;
    T = &fn->blocks[T->succ_block[0]];
    if (T->npreds != 1 || T->nparams != 0) return -1;
    k = T->first_insn;
  }
  if (p2 == NULL || p2->nuse < 3) return -1;
  for (d = 0; d < 3; d++) if ((int32_t)p1->use[d] < 0 || (int32_t)p2->use[d] < 0) return -1;
  if (rg_tyof(I, (int)p1->use[2]) != RT_ANY || rg_tyof(I, (int)p2->use[2]) != RT_ANY) return -1;   /* numbers hold no reference */
  for (k = 0; k < nbt; k++) {
    const Q2Insn *x = &fn->insns[bt[k]];
    for (d = 0; d < x->ndef; d++) if (x->def[d] == p2->use[1] || x->def[d] == p2->use[2]) return -1;
    for (d = 0; d < x->nredef; d++) if (x->redef_val[d] == p2->use[1] || x->redef_val[d] == p2->use[2]) return -1;
  }
  if (rg_base(fn, p1->use[0]) == rg_base(fn, p2->use[0])) return at2;
  {
    /* `this.a[i] = ...; this.a[j] = ...`: a field read twice around a store into an array element is one value */
    const Q2Insn *r1 = NULL, *r2 = NULL;
    char n1[64], n2[64];
    int b1 = rg_base(fn, p1->use[0]), b2 = rg_base(fn, p2->use[0]), at1 = -1;
    for (k = at - 1; k >= 0 && k > at - 40; k--) if (fn->insns[k].ndef >= 1 && (int)fn->insns[k].def[0] == b1) { r1 = &fn->insns[k]; at1 = k; break; }
    for (k = 0; k < nbt; k++) if (fn->insns[bt[k]].ndef >= 1 && (int)fn->insns[bt[k]].def[0] == b2) r2 = &fn->insns[bt[k]];
    if (r1 == NULL || r2 == NULL || r1->rop != r2->rop || !(r1->rop == ROP_get_field || r1->rop == ROP_get_field_own || r1->rop == ROP_get_this_field)) return -1;
    for (k = at1 + 1; k < at; k++) if (rg_nat_effect(&fn->insns[k])) return -1;
    if (!rg_atom(r1, n1, sizeof(n1)) || !rg_atom(r2, n2, sizeof(n2)) || strcmp(n1, n2) != 0) return -1;
    if (r1->rop != ROP_get_this_field && (r1->nuse < 1 || r2->nuse < 1 || rg_base(fn, r1->use[0]) != rg_base(fn, r2->use[0]))) return -1;
  }
  return at2;
}
/* Whether the read of `name` at `in` is an accessor read: the bundle resolves it to functions, and the profile did not see a data slot there. */
static int rg_getter_site(const RInst *I, const Q2Insn *in, const char *name) {
  const JSAotGenFunc *tg[2];
  return rg_trust_on() && getenv("QJS_AOT_REGION_NOGETTER") == NULL && I->g != NULL && qjs_aot_bundle_targets(I->g, in->pc, tg, 2) >= 1 && !rg_prof_data_read(I, in, name);
}
/* Whether read `link` (QJS_AOT_PC_LINK1/2) of the chained read `in` is an accessor read. */
static int rg_chain_getter(const RInst *I, const Q2Insn *in, const char *name, int link) {
  const JSAotGenFunc *tg[2];
  return rg_trust_on() && getenv("QJS_AOT_REGION_NOGETTER") == NULL && I->g != NULL && qjs_aot_bundle_targets(I->g, in->pc | link, tg, 2) >= 1 && !rg_prof_data_read(I, in, name);
}
/* Whether every getter the chain's first read may run only reads variables and private fields and returns: an exit at the second read resumes at the instruction and runs the getter again. */
static int rg_getter_pure(const RInst *I, const Q2Insn *in) {
  const JSAotGenFunc *tg[8];
  int n = qjs_aot_bundle_targets(I->g, in->pc | QJS_AOT_PC_LINK1, tg, 8), t, k, ok = n >= 1;
  for (t = 0; t < n && ok; t++) {
    Q2Func q;
    memset(&q, 0, sizeof(q));
    if (q2_build(tg[t], &q) < 0 || !q.ok) { q2_free(&q); return 0; }
    for (k = 0; k < q.ninsns && ok; k++)
      switch (q.insns[k].rop) {
        case ROP_load_this: case ROP_get_var_ref: case ROP_var_ref_check: case ROP_get_private: case ROP_move: case ROP_move_s: case ROP_move_xfer: case ROP_return: break;
        default: ok = 0; if (getenv("QJS_AOT_REGION_WHY")) { char rn[48]; e_rop_name((uint16_t)q.insns[k].rop, rn, sizeof(rn)); fprintf(stderr, "why: getter %s has %s: not run again by an exit\n", tg[t]->name, rn); }
      }
    q2_free(&q);
  }
  return ok;
}
/* The accessor read `def = recv.name` of instruction `in`: a method call with no arguments (the same dispatch, expansion and exits; an exit resumes at this read). */
static int rg_getter_read(RCtx *c, int ii, const Q2Insn *in, const char *name, Q2ValueId recv, Q2ValueId def, char (*rootcur)[40], const Q2Func *root) {
  Q2Insn gs = *in;
  char rv[48];
  int r;
  gs.rop = ROP_call_method; gs.nuse = 2; gs.use[0] = recv; gs.use[1] = recv;
  gs.win_n = 0; gs.win_val = NULL; gs.ndef = 1; gs.def[0] = def;
  snprintf(rv, sizeof(rv), "%sv%d", c->in[ii]->pfx, (int)def);
  g_rg_getter = 1;
  r = rg_call(c, ii, name, &gs, rootcur, root, in->pc, rv);
  g_rg_getter = 0;
  return r;
}
static int rg_walk_inst_(RCtx *c, int ii, char (*rootcur)[40], const Q2Func *root) {
  RInst *I = c->in[ii];
  const Q2Func *fn = &I->q;
  FILE *o = c->o;
  int is_root = ii == 0, b, k, i;
  char xl[32];
  if (I->g != NULL && I->g->ctl_count > 0 && I->ctlb == NULL) {
    I->ctlb = rg_ctl_build(&I->q);
    if (I->ctlb == NULL) return rg_fail(c, "the control records of this function are not a plain try/catch/finally");
  }
  I->gsel = 0;
  I->fit.on = 0;
  I->pend_end = 0;
  I->npend = 0; I->lastcall = I->nextcall = -1;
  I->eff = 0; I->ieff = 0; I->snap = -1; I->prev_eff = 0;
  { int q_; for (q_ = 0; q_ < 128; q_++) { I->bsnap[q_] = -1; I->bpe[q_] = 0; } }
  if (c->emit) {
    /* the frame state of this walk: the value each register holds now (the root's table is the caller's) */
    if (is_root) I->cur = rootcur;
    else if (I->cur == NULL) I->cur = calloc(257, 40);
    else memset(I->cur, 0, 257 * 40);
    if (I->cur == NULL) abort();
  }
  if (I->mname == NULL) { I->mname = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), 40); I->mpc = calloc((size_t)(fn->nvalues > 0 ? fn->nvalues : 1), sizeof(int)); }
  if (c->emit) {
    fprintf(o, "        /* inlined: %s%s */\n", I->g->name[0] ? I->g->name : "<anon>", "");
    if (!is_root) fprintf(o, "/*@RGI %d@*/\n", I->id);   /* the values of this instance an exit can read are set here (filled in at the end) */
    if (rg_rty_typed(I)) rg_res_decl(o, I);
    else fprintf(o, "        JSValue %sres = JS_UNDEFINED; (void)%sres;\n", I->pfx, I->pfx);
  }
  for (b = 0; b < fn->nblocks; b++) {
    const Q2Block *B = &fn->blocks[b];
    int skip_call = -1;
    if (c->emit && I->fit.on && b > I->fit.end) rg_fit_end(c, I);
    if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
    if (c->emit && !I->fit.on) rg_fit_begin(c, I, b);
    /* a loop inside an inlined function is a loop of the region like the root's: the blocks are labelled per instance, the values are locals of the function, and
       its back edges poll (below) with the instance's frame state, the chain of frames materialised at the poll exit */
    if (c->emit) fprintf(o, "        %sB%d: (void)0;\n", I->pfx, b);
    if (!rg_blkcse_on(I)) c->dsx_ep++;   /* a block start ends the stretch of a shape test (T13), unless the test's block dominates (rg_cse_ok) */
    I->curb = b;
    if (b >= 128) return rg_fail(c, "too many blocks");
    I->curloop = rg_in_loop(fn, b);
    if (I->cur != NULL) {
      int j;
      /* every register live on entry holds the value the block says (a trivial parameter was dropped for the dominating value, which this table may have lost to another path) */
      for (j = 0; j < B->nlive_in; j++)
        if (B->in_reg[j] >= 0 && B->in_reg[j] < 256 && (int32_t)B->in_val[j] >= 0 && (int32_t)B->in_val[j] < fn->nvalues) snprintf(I->cur[B->in_reg[j]], 40, "%sv%u", I->pfx, (unsigned)B->in_val[j]);
      for (j = 0; j < B->nparams; j++)
        if (B->param_reg[j] >= 0 && B->param_reg[j] < 256) snprintf(I->cur[B->param_reg[j]], 40, "%sv%u", I->pfx, (unsigned)B->param_val[j]);
      if (b == 0 && I->vr && I->g != NULL && c->emit) {
        /* the register view of a function's slots: an argument slot starts as the argument the call passes, a variable slot as undefined */
        int vb_ = I->g->reg_count, ab_ = vb_ + I->g->var_count;
        for (j = 0; j < B->nparams; j++) {
          int r_ = B->param_reg[j];
          if (r_ >= ab_ && r_ < ab_ + I->g->arg_count && rg_tyof(I, (int)B->param_val[j]) == RT_I32) fprintf(o, "        %si%u = JS_VALUE_GET_INT(%s);\n", I->pfx, (unsigned)B->param_val[j], I->arg[r_ - ab_]);
          else if (r_ >= ab_ && r_ < ab_ + I->g->arg_count) fprintf(o, "        %sv%u = %s;\n", I->pfx, (unsigned)B->param_val[j], r_ - ab_ < I->nargs ? I->arg[r_ - ab_] : "JS_UNDEFINED");
          else if (r_ >= vb_ && r_ < ab_) fprintf(o, "        %sv%u = JS_UNDEFINED;\n", I->pfx, (unsigned)B->param_val[j]);
        }
      }
    }
    if (c->emit) rg_cen_point(c, I, B->start_pc);
    for (k = 0; k < B->ninsns; k++) {
      int idx = B->first_insn + k;
      const Q2Insn *in = &fn->insns[idx];
      g_rg_curg = I->g;
      int dv = in->ndef >= 1 ? (int)in->def[0] : -1, dv2 = in->ndef >= 2 ? (int)in->def[1] : -1;
      int u0 = in->nuse >= 1 ? (int)in->use[0] : -1, u1 = in->nuse >= 2 ? (int)in->use[1] : -1;
      const char *mthis_ = NULL;   /* a method call whose callee is no method read, made as a plain call with this receiver */
      char mthisb_[40];
      int xpc, np_ = 0, pj_;
      /* a private field is keyed by the class's private symbol, which the class shape the init builds carries (the symbol is read from the constructor's closure); QJS_AOT_REGION_PRIVATE=0 leaves private accesses to the generic body */
      if ((in->rop == ROP_get_private || in->rop == ROP_put_private) && getenv("QJS_AOT_REGION_PRIVATE") != NULL && getenv("QJS_AOT_REGION_PRIVATE")[0] == '0' && !rg_cold(I, in))
        return rg_fail(c, "pc %d: a private field access is not in the region subset (the object would be keyed by a string name, not the private symbol)", in->pc);
      if ((in->rop == ROP_nip_catch || in->rop == ROP_get_local_s0 || in->rop == ROP_put_local_xfer_s0) && in->ndef == 0 && in->nredef == 1) {
        /* a fallback op that writes its one register: the redefined value is the result (the fallback lists the old value of the destination first) */
        dv = (int)in->redef_val[0];
        u0 = in->rop == ROP_nip_catch && in->nuse >= 2 ? (int)in->use[1] : -1;
      }
      if ((in->rop == ROP_get_private || in->rop == ROP_put_private) && in->nuse >= 3) {
        /* a private-name access is a field access of the name's description: the fallback lists the destination register first (get), its result is the redefined register */
        int d_, dreg_ = in->rop == ROP_get_private && in->narg > 0 ? (int)(in->arg[0].val / Q2_RS) : -1;
        if (in->rop == ROP_get_private) { u0 = (int)in->use[1]; u1 = -1; dv = -1; }
        for (d_ = 0; d_ < in->nredef; d_++) {
          int reg_ = in->redef_reg[d_];
          if (reg_ == dreg_) { dv = (int)in->redef_val[d_]; continue; }
          if (c->emit) {
            if (I->cur == NULL || reg_ < 0 || reg_ >= 256 || !I->cur[reg_][0]) return rg_fail(c, "pc %d: a private access redefines a register the region has no value for", in->pc);
            rg_redef_copy(o, I, in, d_, I->cur[reg_]);
          }
          if (I->cur != NULL && reg_ >= 0 && reg_ < 256) snprintf(I->cur[reg_], 40, "%sv%u", I->pfx, (unsigned)in->redef_val[d_]);
        }
      }
      if ((in->rop == ROP_special_object || in->rop == ROP_get_super || in->rop == ROP_super_get) && in->ndef == 0 && in->narg > 0 && in->arg[0].kind == 'r') {
        /* an op that has no definition lists every live register as redefined: the destination holds the result (the op's own case writes it), each other register keeps its value in its new name */
        int d_, dreg_ = (int)(in->arg[0].val / Q2_RS);
        for (d_ = 0; d_ < in->nredef; d_++) {
          int reg_ = in->redef_reg[d_];
          if (reg_ != dreg_ && c->emit) {
            if (I->cur == NULL || reg_ < 0 || reg_ >= 256 || !I->cur[reg_][0]) return rg_fail(c, "pc %d: a fallback op redefines a register the region has no value for", in->pc);
            rg_redef_copy(o, I, in, d_, I->cur[reg_]);
          }
          if (I->cur != NULL && reg_ >= 0 && reg_ < 256) snprintf(I->cur[reg_], 40, "%sv%u", I->pfx, (unsigned)in->redef_val[d_]);
        }
      }
      char fsmv_[64]; char migs_[1400];
      I->curidx = idx;
      /* T13: an op that may add or delete a field ends the stretch of the shape tests; a store of a field the profile shapes of its site all hold is a slot store and keeps it */
      if (in->rop == ROP_put_field || in->rop == ROP_put_field_xfer) {
        RDisp wd_; RAdd wa_; char wn_[40]; int keep_ = 0;
        if (!I->fresh && rg_atom(in, wn_, sizeof(wn_))) { g_disp_quiet = 1; keep_ = rg_disp_plan(c, I, in, wn_, 0, 1, &wd_) && !rg_disp_adds(c, I, in, wn_, &wa_); g_disp_quiet = 0; }
        if (!keep_) { c->dsx_ep++; if (c->emit && rg_rmemo_on()) fprintf(o, "        rggen_++;   /* put_field */\n"); }
      } else if (!rg_neutral_in(is_root, in->rop)) {
        c->dsx_ep++;
        if (c->emit && rg_rmemo_on() && !rg_gen_neutral(in->rop) && !((in->rop == ROP_call_method || in->rop == ROP_call) && rg_noeff_has(c, I->id, in->pc))) { char rn_[48]; e_rop_name((uint16_t)in->rop, rn_, sizeof(rn_)); fprintf(o, "        rggen_++;   /* %s */\n", rn_); }
      }
      if (c->emit && !rg_neutral_in(is_root, in->rop)) {
        const char *ce_ = getenv("QJS_AOT_REGION_EPCENSUS");
        int eff_ = 1;
        if (ce_ != NULL && ce_[0] == '2') {
          /* refined: an inlined call is not itself an effect (its callee's ops are), a store to the object under construction is not */
          if (in->rop == ROP_call || in->rop == ROP_call_method || in->rop == ROP_construct || in->rop == ROP_apply_arguments) eff_ = 0;
          if ((in->rop == ROP_put_field || in->rop == ROP_put_field_xfer) && I->fresh && in->nuse >= 1 && rg_is_this(fn, in->use[0])) eff_ = 0;
        }
        if (eff_) { rg_cen_point(c, I, in->pc); I->ieff = 1; }
      }
      if (k == 0 || !(rg_gen_neutral(in->rop) || in->rop == ROP_put_var_ref)) c->ncellm = 0;
      I->lastcall = I->nextcall;
      if (in->rop == ROP_call_method || in->rop == ROP_call || in->rop == ROP_construct || in->rop == ROP_apply_arguments) I->nextcall = idx;
      for (pj_ = 0; pj_ < I->npend; ) { if (I->pend[pj_].end <= idx) { memmove(&I->pend[pj_], &I->pend[pj_ + 1], (size_t)(I->npend - pj_ - 1) * sizeof(I->pend[0])); I->npend--; } else pj_++; }
      for (pj_ = 0; pj_ < I->npend; pj_++) if (I->pend[pj_].end > idx + 1) np_++;
      xpc = in->pc;
      if (!rg_pstack()) xpc = idx + 1 < I->pend_end ? I->pend_pc : in->pc;
      else if (np_ == 1) {
        /* one pair pending and the arguments so far made no call: the exit resumes at its read (the interpreter makes the callee again) */
        for (pj_ = 0; pj_ < I->npend; pj_++) if (I->pend[pj_].end > idx + 1 && I->lastcall < I->pend[pj_].ridx) xpc = I->pend[pj_].pc;
      }
      if (c->emit && rg_stretch_on() && I->cur != NULL) {
        /* the stretch rule (rg_xit): a snapshot at a block's start and after every op that took an effect; this op's pre-effect guards resume there */
        int eff_ = !rg_neutral_in(is_root, in->rop);
        if (in->rop == ROP_call || in->rop == ROP_call_method) eff_ = 0;   /* an inlined call has the effects of its body (marked when the body is walked); one made out of line marks itself */
        if ((in->rop == ROP_put_field || in->rop == ROP_put_field_xfer) && I->fresh && in->nuse >= 1 && rg_is_this(fn, in->use[0])) eff_ = 0;   /* a store to the object being constructed */
        int newsnap_ = 0;
        if (k == 0) {
          /* a block entered from one earlier block only continues that block's stretch (its guards may resume where the stretch began); a join or a loop head starts one */
          int p_ = B->npreds == 1 && B->preds != NULL ? B->preds[0] : -1;
          if (p_ >= 0 && p_ < 128 && p_ != b && fn->rpo_pos != NULL && fn->rpo_pos[p_] >= 0 && fn->rpo_pos[p_] < fn->rpo_pos[b] && I->bsnap[p_] >= 0) { I->snap = I->bsnap[p_]; I->prev_eff = I->bpe[p_]; }
          else newsnap_ = 1;
        }
        if (I->prev_eff) newsnap_ = 1;
        if (newsnap_) { I->snap = rg_xit_x(c, ii, xpc); }
        I->prev_eff = 0;
        if (eff_) { I->prev_eff = 1; I->ieff = 1; }
        c->xelig = !eff_;
      }
      int pair_read = 0, ov_active = 0;
      char (*ovsave)[40] = NULL;
      char tmp_[256];
      int ldmask_ = 0;
      if (idx == skip_call) continue;
      if (rg_trust_on() && I->fresh && I->cons > 0 && !rg_cold(I, in)) {
        /* the object being constructed is seen by anything but the constructor's own field reads and stores (and a super-constructor `X.call(this, ...)`,
           which builds the same object) */
        int seen_ = 0, kk_;
        int finit_ = rg_field_init_call(I, in);
        for (kk_ = 0; kk_ < in->nuse && !seen_ && !finit_; kk_++) {
          if (!rg_is_this(fn, in->use[kk_])) continue;
          switch (in->rop) {
            case ROP_put_private: if (kk_ != 0) seen_ = 1; break;
            case ROP_get_private: if (kk_ != 1) seen_ = 1; break;
            case ROP_put_field: case ROP_put_field_xfer:
            case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own:
            case ROP_get_field_chain: case ROP_get_field_chain_own:
              if (kk_ != 0) seen_ = 1;
              break;
            case ROP_move: case ROP_move_s: case ROP_move_xfer: break;
            case ROP_put_local_s0: case ROP_apply_arguments: if (!I->wrap) seen_ = 1; break;   /* a forwarding constructor: the copy of `this` and the forward are its pattern */
            default: seen_ = 1;
          }
        }
        for (kk_ = 0; kk_ < in->win_n && in->win_val != NULL && !seen_ && !finit_; kk_++) {
          if (!rg_is_this(fn, in->win_val[kk_])) continue;
          if (kk_ == 0 && in->rop == ROP_call_method && in->nuse >= 2 && rg_is_thru_recv(fn, rg_base(fn, in->use[1]))) continue;
          if (I->wrap && in->rop == ROP_apply_arguments) continue;   /* the forward is a call of this.m on the object being built: handled by rg_call */
          seen_ = 1;
        }
        if (seen_ && !rg_cons_seen(c, I, in->pc, o)) return 0;
        /* a read of the object's own field name before the constructor's store (walk order): without an own property the read sees the prototype's default. A direct object is made with
           the defaults already in its slots (below), so it reads right; any other object has no slot yet, and the construct is refused at the end of its walk. */
        if (!seen_ && !c->emit && (in->rop == ROP_get_field || in->rop == ROP_get_field_own || in->rop == ROP_get_field2 || in->rop == ROP_get_field2_own || in->rop == ROP_get_field_chain || in->rop == ROP_get_field_chain_own) && in->nuse >= 1 && rg_is_this(fn, in->use[0])) {
          RCons *K_ = &c->cons[I->cons - 1];
          char rn_[40];
          if (rg_atom(in, rn_, sizeof(rn_))) {
            int ni_;
            for (ni_ = 0; ni_ < K_->nn && strcmp(K_->names[ni_], rn_) != 0; ni_++) {}
            if (ni_ == K_->nn || !(K_->seen & (1u << ni_))) {
              int q_;
              for (q_ = 0; q_ < K_->nrbs && strcmp(K_->rbs[q_], rn_) != 0; q_++) {}
              if (q_ == K_->nrbs && K_->nrbs < 8) snprintf(K_->rbs[K_->nrbs++], 40, "%s", rn_);
              else if (q_ == K_->nrbs) return rg_fail(c, "pc %d: too many reads of the constructed object before their stores", in->pc);
            }
          }
        }
      }
      /* the exit label of this instruction */
      if (c->emit) {
        char rn[40];
        int xi;
        if (I->cur != NULL && in->rop == ROP_construct && in->narg >= 3 && in->nuse >= 2 && in->win_val != NULL) {
          /* an exit AT a root construct resumes at the construct in the generic body: the registers it reads (the constructor twice, the arguments in the window)
             are written too, for this instruction and for the constructor's body expanded under it; the table is put back after the instruction */
          int kw, bv_ = rg_base(fn, in->use[0]);
          ovsave = malloc(256 * 40);
          if (ovsave == NULL) abort();
          memcpy(ovsave, I->cur, 256 * 40);
          ov_active = 1;
          if (in->arg[1].val / Q2_RS >= 0 && in->arg[1].val / Q2_RS < 256) snprintf(I->cur[in->arg[1].val / Q2_RS], 40, "%sv%d", I->pfx, bv_);
          if (in->arg[2].val / Q2_RS >= 0 && in->arg[2].val / Q2_RS < 256) snprintf(I->cur[in->arg[2].val / Q2_RS], 40, "%sv%d", I->pfx, bv_);
          for (kw = 0; kw < in->win_n; kw++)
            if (in->win_reg + kw >= 0 && in->win_reg + kw < 256) snprintf(I->cur[in->win_reg + kw], 40, "%sv%u", I->pfx, (unsigned)in->win_val[kw]);
        }
        xi = rg_xit(c, ii, xpc);
        e_rop_name((uint16_t)in->rop, rn, sizeof(rn));
        rg_xlabel(c, xi, in->pc, rn, xl, sizeof(xl));
        {
          const JSAotGenFunc *rg_[24]; int rp_[24], rn_ = 0, rpc_ = in->pc;
          const RInst *J_ = I;
          while (J_->par >= 0 && rn_ < 24) { rg_[rn_] = J_->g; rp_[rn_] = rpc_; rn_++; rpc_ = J_->par_call_pc; J_ = c->in[J_->par]; }
          qjs_aot_rat_region_line(o, c->hex, rn_, rg_, rp_, rpc_);
        }
      } else {
        snprintf(xl, sizeof(xl), "rx_x");
      }
      /* F64: a typed producer, or a numeric consumer of typed operands, is emitted by region_fn_var.inc; a typed load goes through the old case into a scratch JSValue */
      c->ck_pend = 0; c->ck_conf = 0;
      if (rg_field_rop(in->rop)) c->ck_pend = 1; else if (!rg_shape_stable(in->rop)) c->ck_epoch++;
      if (rg_trust_on() && rg_prof_on() && rg_field_rop(in->rop) && in->rop != ROP_put_field && in->rop != ROP_put_field_xfer && rg_cold(I, in)) {
        /* a field read the profile never executed: an exit (the profile has no shape for it, and the fast body is built for the profiled paths only) */
        if (c->emit) fprintf(o, "        goto %s; /* field read: never executed in the profile */\n", xl);
        goto rg_op_done;
      }
      if (rg_ty_op(c, I, in, dv, dv2, u0, u1, xl)) goto rg_op_done;
      ldmask_ = c->emit ? rg_ty_wrap_begin(c, I, in, o) : 0;
      if (c->emit) aot_emit_js_line(o, I->g, in->pc);
      switch (in->rop) {
        case ROP_load_undefined: if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;\n", I->pfx, dv); break;
        case ROP_load_null: if (c->emit) fprintf(o, "        %sv%d = JS_NULL;\n", I->pfx, dv); break;
        case ROP_load_true: if (c->emit) fprintf(o, "        %sv%d = JS_TRUE;\n", I->pfx, dv); break;
        case ROP_load_false: if (c->emit) fprintf(o, "        %sv%d = JS_FALSE;\n", I->pfx, dv); break;
        case ROP_load_i8: case ROP_load_i8_s: case ROP_load_i32:
          if (in->narg < 2 || dv < 0) return rg_fail(c, "pc %d: a constant", in->pc);
          if (c->emit) fprintf(o, "        %sv%d = JS_MKVAL(JS_TAG_INT, %d);\n", I->pfx, dv, (int)in->arg[1].val);
          break;
#include "region_ops_const.inc"
        case ROP_catch_enter: case ROP_finally_enter:
          if (I->ctlb == NULL) return rg_fail(c, "pc %d: a try instruction in a function the region has no control stack for", in->pc);
          if (rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* try: never executed in the profile */\n", xl); break; }
          /* the control entry is static (rg_ctl_build): an exit writes it into the frame it builds; the gosub remembers which return point its finally block leaves to */
          if (c->emit && in->rop == ROP_finally_enter) fprintf(o, "        %sgs = %d;\n", I->pfx, in->next);
          if (c->emit && dv >= 0) fprintf(o, "        %sv%d = JS_UNDEFINED;\n", I->pfx, dv);
          break;
        case ROP_nip_catch:
          if (I->ctlb == NULL || dv < 0 || u0 < 0) return rg_fail(c, "pc %d: nip_catch (ctlb %d ndef %d nuse %d nredef %d)", in->pc, I->ctlb != NULL, in->ndef, in->nuse, in->nredef);
          if (c->emit) fprintf(o, "        %sv%d = %sv%d;\n", I->pfx, dv, I->pfx, u0);
          break;
        case ROP_sentinel_drop:
          /* the catch entry leaves the control stack: it is static (rg_ctl_build), so nothing runs */
          if (I->ctlb == NULL) return rg_fail(c, "pc %d: sentinel_drop in a function the region has no control stack for", in->pc);
          break;
        case ROP_finally_leave:
          if (I->ctlb == NULL) return rg_fail(c, "pc %d: finally_leave in a function the region has no control stack for", in->pc);
          break;
        case ROP_make_closure: {
          RCbPlan mp_;
          /* the closure of an array builtin's callback that the region expands is never made */
          if (dv < 0 || !rg_cb_plan(c, I, ii, dv, &mp_)) return rg_fail(c, "pc %d: make_closure is not in the region subset", in->pc);
          if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* the callback is expanded at its call */\n", I->pfx, dv);
          break;
        }
        case ROP_get_local_s1: case ROP_get_local_s2: case ROP_get_local_s3:
        rg_root_get:
          if (!is_root || I->ctlb != NULL || dv < 0 || !c->cbany) return rg_fail(c, "pc %d: get_local_s%d is not in the region subset", in->pc, (int)(in->rop - ROP_get_local_s0));
          /* a variable captured by an array builtin's callback: read from the frame's variable area (no reference; a store replaces only a value that owns nothing) */
          if (c->emit) fprintf(o, "        { JSValue t_ = q2_var_buf(f)[%d]; if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s; %sv%d = t_; }\n", (int)(in->rop - ROP_get_local_s0), xl, I->pfx, dv);
          break;
        case ROP_get_local_s0:
          if (is_root && I->ctlb == NULL && c->cbany) goto rg_root_get;
          if (I->ctlb == NULL || dv < 0) return rg_fail(c, "pc %d: get_local_s0 is not in the region subset", in->pc);
          if (c->emit) fprintf(o, "        %sv%d = %svar0;\n", I->pfx, dv, I->pfx);
          break;
        case ROP_put_local_xfer_s0: {
          if (is_root && I->ctlb == NULL && c->cbany) goto rg_root_put;
          /* the variable slot is a local of the function (the exit writes it into the frame's slot): the value is an int, which owns nothing the frame's release would free twice */
          int reg_ = in->narg > 0 ? (int)(in->arg[0].val / Q2_RS) : -1;
          if (I->ctlb == NULL || reg_ < 0 || reg_ >= 256) return rg_fail(c, "pc %d: put_local_xfer_s0 is not in the region subset", in->pc);
          if (c->emit) {
            const char *src_ = I->cur[reg_];
            size_t pl_ = strlen(I->pfx);
            char *e_;
            long v_;
            if (!src_[0] || strncmp(src_, I->pfx, pl_) != 0 || src_[pl_] != 'v') return rg_fail(c, "pc %d: a variable slot is stored from a value that is not a plain one", in->pc);
            v_ = strtol(src_ + pl_ + 1, &e_, 10);
            if (*e_ != 0 || v_ < 0 || v_ >= fn->nvalues || fn->values[v_].ptypes != Q2_T_INT32) return rg_fail(c, "pc %d: a variable slot is stored from a value that is not an int (ptypes %u)", in->pc, (unsigned)fn->values[u0].ptypes);
            fprintf(o, "        %svar0 = %s;\n", I->pfx, src_);
            snprintf(I->cur[256], 40, "%svar0", I->pfx);
            if (dv >= 0) fprintf(o, "        %sv%d = JS_UNDEFINED;\n", I->pfx, dv);
          }
          break;
        }
        case ROP_put_local_xfer_s1: case ROP_put_local_xfer_s2: case ROP_put_local_xfer_s3:
        case ROP_put_local_s0: case ROP_put_local_s1: case ROP_put_local_s2: case ROP_put_local_s3:
        rg_root_put:
          if (is_root && I->ctlb == NULL && !I->wrap && c->cbany) {
            int slot_ = in->rop >= ROP_put_local_xfer_s0 && in->rop <= ROP_put_local_xfer_s3 ? (int)(in->rop - ROP_put_local_xfer_s0) : (int)(in->rop - ROP_put_local_s0);
            char src_[40];
            if (u0 < 0) return rg_fail(c, "pc %d: a variable slot store with no value", in->pc);
            snprintf(src_, sizeof(src_), "%sv%d", I->pfx, u0);
            if (c->emit) {
              if (u0 >= fn->nvalues) return rg_fail(c, "pc %d: a variable slot is stored from no value", in->pc);
              fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s;\n", src_, xl);
              /* an int over an old value that owns nothing: the frame's release at the exit or return frees what the slot holds, and no reference is dropped here */
              fprintf(o, "        { JSValue *vp_ = q2_var_buf(f) + %d; if (__builtin_expect(JS_VALUE_HAS_REF_COUNT(*vp_), 0)) goto %s; *vp_ = %s; }\n", slot_, xl, src_);
              if (in->rop >= ROP_put_local_xfer_s0 && in->rop <= ROP_put_local_xfer_s3 && dv >= 0) fprintf(o, "        %sv%d = JS_UNDEFINED;\n", I->pfx, dv);
            }
            break;
          }
          if (!I->wrap && !(I->nvar_ && (int)(in->rop - ROP_put_local_s0) == I->vt_slot_ - 1)) return rg_fail(c, "pc %d: put_local_s%d is not in the region subset (and the profile executed it)", in->pc, (int)(in->rop - ROP_put_local_s0));
          break;   /* a wrapper's two slots, a method's copy of `this`, a derived constructor's `this`: nothing is made here, an exit writes them from its resume pc */
        case ROP_apply_arguments: {
          Q2Insn syn;
          char rv_[48];
          int r_;
          if (!I->wrap || in->win_n != 3 || in->win_val == NULL) return rg_fail(c, "pc %d: apply_arguments is not in the region subset", in->pc);
          if (I->wrap == 2) {
            /* `return G.apply(this, arguments)`: G's body expanded here with the forwarder's receiver and its own arguments; `apply` is checked to be the builtin at init (a fact) */
            const JSAotGenFunc *tg_ = NULL;
            char hx_[33], pg_[4][40];
            int qc_, ci_ = c->nin, a_, ji_;
            RInst *J_;
            if (dv < 0 || (int32_t)dv >= fn->nvalues || fn->values[dv].reg < 0) return rg_fail(c, "pc %d: the forward's result has no register", in->pc);
            snprintf(pg_[0], 40, "%s", I->wr_g);
            if (!qjs_aot_bundle_global_func(I->wr_g, hx_) || (tg_ = qjs_aot_unit_func(hx_)) == NULL || qjs_aot_bundle_global_writes(I->wr_g) != 1)
              return rg_fail(c, "pc %d: the forward's callee %s is not a function the unit has", in->pc, I->wr_g);
            if (tg_->func_kind != 0 || tg_->ctl_count != 0 || tg_->light_var_count != 0 || I->nargs > 8) return rg_fail(c, "pc %d: the forward's callee %s has a variable area or control records", in->pc, I->wr_g);
            for (a_ = ii; a_ >= 0; a_ = c->in[a_]->par) { if (c->in[a_]->g == tg_) return rg_fail(c, "pc %d: the forward's callee is already on the path", in->pc); if (a_ == 0) break; }
            qc_ = rg_cp_add(c, pg_, 1);
            if (qc_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
            c->cpa[qc_] = 1;
            c->nin++;
            J_ = rg_newinst(c, ci_);
            if (!c->emit || J_->g == NULL) {
              memset(J_, 0, sizeof(*J_));
              if (q2_build(tg_, &J_->q) < 0 || !J_->q.ok) { q2_free(&J_->q); J_->g = NULL; return rg_fail(c, "pc %d: the callee's IR does not build", in->pc); }
              J_->g = tg_;
            }
            if (rg_has_loop(&J_->q)) { J_->id = ci_; snprintf(J_->pfx, sizeof(J_->pfx), "r%d_", ci_); J_->ool = 1; J_->par = ii; return rg_fail(c, "pc %d: the forward's callee has a loop", in->pc); }
            for (ji_ = 0; ji_ < J_->q.ninsns; ji_++) if (J_->q.insns[ji_].rop == ROP_get_arg_field || J_->q.insns[ji_].rop == ROP_get_local_field) return rg_fail(c, "pc %d: the forward's callee reads a variable slot", in->pc);
            J_->id = ci_;
            J_->cls1 = 0;
            J_->depth = I->depth + 1;
            snprintf(J_->pfx, sizeof(J_->pfx), "r%d_", ci_);
            snprintf(J_->self, sizeof(J_->self), "%s", I->self);
            J_->nargs = I->nargs;
            for (a_ = 0; a_ < J_->nargs; a_++) snprintf(J_->arg[a_], sizeof(J_->arg[0]), "%s", I->arg[a_]);
            J_->owner_g = -1; J_->owner_t = 0; J_->par = ii; J_->par_call_pc = in->pc; J_->par_read_pc = xpc; J_->par_pc_after = in->next;
            J_->par_dst = fn->values[dv].reg; J_->par_dv = dv; J_->par_kind = 0; J_->par_cons = 0;
            snprintf(J_->co, sizeof(J_->co), "rgp_o_%s[%d]", c->hex, qc_);
            J_->kcls = 0; J_->ctp = 0; J_->ool = 0; J_->fresh = 0; J_->cons = 0;
            J_->ploop = I->ploop || I->curloop;
            if (c->emit) fprintf(o, "    { /* %s.apply(this, arguments) forwarded at pc %d */\n", I->wr_g, in->pc);
            if (!rg_walk_inst(c, ci_, rootcur, root)) return 0;
            if (c->emit) { rg_res_get(o, I, dv, NULL, J_); fprintf(o, "    }\n"); }
            break;
          }
          syn = *in;
          syn.rop = ROP_call_method; syn.nuse = 2; syn.use[0] = in->win_val[0]; syn.use[1] = in->win_val[2];
          syn.win_n = 0; syn.win_val = NULL;
          snprintf(rv_, sizeof(rv_), "%sv%d", I->pfx, (int)in->def[0]);
          g_rg_fwd = 1;
          r_ = rg_call(c, ii, I->wr_method, &syn, rootcur, root, I->wr_read_pc, rv_);
          g_rg_fwd = 0;
          if (!r_) return 0;
          break;
        }
        case ROP_load_this:
          if (dv < 0) return rg_fail(c, "pc %d: load_this", in->pc);
          if (c->emit) fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, I->self);
          rg_self_alias(c, I, dv);
          if (c->emit && (is_root || rg_inv_has(c, I->self))) { snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); rg_orig_set(c, tmp_, rg_orig(c, I->self)); }
          break;
        case ROP_get_arg: case ROP_get_arg2: {
          int s0 = in->narg > 1 ? (int)in->arg[1].val : 0;
          if (dv < 0) return rg_fail(c, "pc %d: get_arg", in->pc);
          if (c->emit) {
            if (is_root) {
              fprintf(o, "        %sv%d = E_SEL(%d < f_argc, f_argv[%d], JS_UNDEFINED);\n", I->pfx, dv, s0, s0);
              /* an argument the root never replaces: the same value on every pass */
              if (getenv("QJS_AOT_REGION_NOARGINV") == NULL) { snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_arg_inv(c, fn, tmp_, s0); }
            } else fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, s0 < I->nargs ? I->arg[s0] : "JS_UNDEFINED");
            if (in->rop == ROP_get_arg2 && dv2 >= 0 && in->narg > 3) {
              int s1 = (int)in->arg[3].val;
              if (is_root) {
                fprintf(o, "        %sv%d = E_SEL(%d < f_argc, f_argv[%d], JS_UNDEFINED);\n", I->pfx, dv2, s1, s1);
                if (getenv("QJS_AOT_REGION_NOARGINV") == NULL) { snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv2); rg_arg_inv(c, fn, tmp_, s1); }
              } else fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, s1 < I->nargs ? I->arg[s1] : "JS_UNDEFINED");
            }
          }
          break;
        }
        case ROP_move: case ROP_move_s: case ROP_move_xfer:
          if (dv < 0 || u0 < 0) return rg_fail(c, "pc %d: move", in->pc);
          if (c->emit) fprintf(o, "        %sv%d = %sv%d;\n", I->pfx, dv, I->pfx, u0);
          if (c->emit) { char s_[24]; snprintf(s_, sizeof(s_), "%sv%d", I->pfx, u0); if (rg_inv_has(c, s_)) { snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); rg_orig_set(c, tmp_, rg_orig(c, s_)); } }
          break;
        case ROP_get_this_field: case ROP_get_this_field2: case ROP_get_local_field_0: {
          char nm[40];
          int fs = -1; (void)fs;
          /* a method that keeps its receiver in a variable slot (the instance's slot reads are its `this`, see rg_vslot_prep) reads `this.name` through that slot: the same read, with no receiver register to define */
          int lf0_ = in->rop == ROP_get_local_field_0;
          if (lf0_ && I->wrap) {
            if (dv < 0) return rg_fail(c, "pc %d: get_local_field_0 is not in the region subset", in->pc);
            if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* the method is read at the apply (dispatch) */\n", I->pfx, dv);
            break;
          }
          if (lf0_ && !(I->nvar_ && I->vt_slot_ == 1 && !I->wrap && !I->dctor && !is_root)) return rg_fail(c, "pc %d: get_local_field_0 is not in the region subset", in->pc);
          if (dv < 0 || (dv2 < 0 && !lf0_) || !rg_atom(in, nm, sizeof(nm))) return rg_fail(c, "pc %d: get_this_field", in->pc);
          if (c->emit) {
            int vf_ = -1, vk_ = rg_virt_at(c, I, -1, 1, nm, &vf_);
            if (vk_ >= 0) { char dd_[40]; rg_virt_dst(I, dv, dd_, sizeof(dd_)); rg_virt_get(c, o, vk_, vf_, dd_, I->self, rg_tyof(I, dv)); if (dv2 >= 0) fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self); break; }
          }
          if (!lf0_ && dv2 >= 0 && rg_getter_site(I, in, nm)) {
            /* `this.name` is an accessor: the getter is called on `this`, as for any read the bundle resolves to getters */
            if (c->emit) fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self);
            rg_self_alias(c, I, dv2);
            if (!rg_getter_read(c, ii, in, nm, in->def[1], in->def[0], rootcur, root)) return 0;
            break;
          }
          /* after a store a read may not exit (the exit would redo the store); a read of `this` in an instance a dispatch made has its position from the shape the
             dispatch chose (no lookup, nothing that can fail), and a trusted read is a constant offset */
          {
            /* `this.m()`: the read is a method read and a call later in the block uses it: the dispatch is made at the call */
            int call_idx = lf0_ ? -1 : rg_find_call(fn, B, k, dv);
            if (call_idx >= 0) {
              snprintf(I->mname[dv], 40, "%s", nm);
              I->mpc[dv] = in->pc;
              I->pend_end = call_idx + 1; I->pend_pc = I->mpc[dv];
              if (!rg_pend_push(I, fn, idx, dv, call_idx, nm, in->pc, dv2, I->self)) return rg_fail(c, "pc %d: too many pending method reads", in->pc);
              if (c->emit) fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self); rg_self_alias(c, I, dv2);
              pair_read = 1;
              if (I->cur != NULL) {
                int tr = fn->values[dv2].reg;
                if (tr >= 0 && tr < 256) snprintf(I->cur[tr], 40, "%sv%d", I->pfx, dv2);
              }
              break;
            }
          }
          if (lf0_) {
            char to_[64];
            if (!rg_trust_field(I, in, 0, to_, sizeof(to_))) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, nm);
            if (c->emit) { rg_verify(c, I, in, 0, I->self, nm, to_, xl); rg_inv_read(c, I, o, dv, I->self, to_, nm); }
            break;
          }
          if (rg_trust_on() && rg_prof_on() && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) {
            /* `this.name` with no class position: a compare with the shapes the profile saw at this site */
            RDisp td_;
            if (rg_disp_plan(c, I, in, nm, 0, 0, &td_)) {
              if (c->emit) {
                char dst_[40];
                fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self); rg_self_alias(c, I, dv2);
                snprintf(dst_, sizeof(dst_), "%sv%d", I->pfx, dv);
                rg_disp_read(c, I, in, ii, xpc, I->self, RG_BASE_THIS, dst_, &td_, nm);
              }
              break;
            }
          }
          if (!c->emit) {
            if (!rg_trust_field(I, in, 0, tmp_, sizeof(tmp_)) && !rg_note_field(c, I, dv2, nm, 0, 0, 1)) return rg_fail(c, "pc %d: .%s requirements", in->pc, nm);
          } else {
            fs = 0;
            {
              int gq = I->owner_g, qq = gq >= 0 ? rg_qidx(&c->gd[gq], I->owner_t, nm) : -1;
              if (qq < 0) { gq = rg_guard(c, I->id, dv2, -1, 0, NULL); qq = gq >= 0 ? rg_qidx(&c->gd[gq], 0, nm) : -1; }
              if (qq < 0 && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, nm);
              char to_[64];
              int tr_ = rg_trust_field(I, in, 0, to_, sizeof(to_));
              if (I->owner_g < 0) { fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self); if (!tr_) rg_lookup(c, gq, I->self, xl, "        "); }
              else fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, I->self); rg_self_alias(c, I, dv2);
              if (tr_) { rg_verify(c, I, in, 0, I->self, nm, to_, xl); rg_inv_read(c, I, o, dv, I->self, to_, nm); }
              else fprintf(o, "        %sv%d = *q2_slotp(%s, rg_off_%s_%d[gix_%d][%d]);\n", I->pfx, dv, I->self, c->hex, gq, gq, qq);
              if (rg_inv_has(c, I->self)) { snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv2); rg_inv_add(c, tmp_); rg_orig_set(c, tmp_, rg_orig(c, I->self)); }
            }
          }
          break;
        }
        case ROP_get_field_chain: case ROP_get_field_chain_own: {
          /* d0 = recv.a1 (a field), d1 = d0.a2 (a method read that the call right after uses) */
          char n1[40], n2[40];
          int call_idx = -1, j, glob_ = 0, disp1_ = 0, g1_, g2_;
          RDisp d1_, d2_;
          if (dv < 0 || dv2 < 0 || u0 < 0 || !rg_atom(in, n1, sizeof(n1))) return rg_fail(c, "pc %d: get_field_chain", in->pc);
          {
            int a, seen = 0;
            n2[0] = 0;
            for (a = 0; a < in->narg; a++) if (in->arg[a].kind == 'a' && seen++ == 1) qjs_aot_bundle_atom_name((uint32_t)in->arg[a].val, n2, sizeof(n2));
            if (!n2[0]) return rg_fail(c, "pc %d: get_field_chain second name", in->pc);
          }
          /* either read may be an accessor read; the first one's getter is then run again by an exit at the second, so it has to have no effect */
          g1_ = rg_chain_getter(I, in, n1, QJS_AOT_PC_LINK1) && rg_getter_pure(I, in);
          g2_ = rg_chain_getter(I, in, n2, QJS_AOT_PC_LINK2);
          if (!g1_ && rg_trust_on()) {
            char pn_[4][40];
            int pnn_ = 0, q_;
            if (rg_cpath(fn, dv, pn_, &pnn_)) {
              q_ = rg_cp_add(c, pn_, pnn_);
              if (q_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
              if (c->emit) { char cpt_[64]; fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, rg_cp_text(c, q_, cpt_, sizeof(cpt_)));  snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); }
              glob_ = 1;
            }
          }
          if (!glob_ && !g1_) {
            /* `G.F.m(...)`: the first read is a global constant (a function the region reads from the facts' table), as in the plain get_field case */
            const Q2Insn *rd_ = (int32_t)u0 >= 0 && (int32_t)u0 < fn->nvalues && fn->values[u0].insn >= 0 ? &fn->insns[fn->values[u0].insn] : NULL;
            if (rd_ != NULL && rd_->rop == ROP_get_global && rg_trust_on() && !rg_is_thru_recv(fn, rg_base(fn, (Q2ValueId)dv))) {
              char gn_[40];
              int gl_, found_ = -1;
              if (!rg_atom(rd_, gn_, sizeof(gn_))) return rg_fail(c, "pc %d: global name", in->pc);
              for (gl_ = 0; gl_ < c->ngl; gl_++) if (strcmp(c->gl[gl_].g, gn_) == 0 && strcmp(c->gl[gl_].f, n1) == 0) found_ = gl_;
              if (found_ < 0) {
                if (c->emit) return rg_fail(c, "pc %d: a global the first pass did not see", in->pc);
                if (c->ngl >= RG_MAXK) return rg_fail(c, "too many global constants");
                snprintf(c->gl[c->ngl].g, 40, "%s", gn_);
                snprintf(c->gl[c->ngl].f, 40, "%s", n1);
                found_ = c->ngl++;
              }
              if (c->emit) fprintf(o, "        %sv%d = rgc_%d;\n", I->pfx, dv, found_);
              glob_ = 1;
            }
          }
          if (!glob_ && !g1_ && rg_trust_on() && !rg_trust_field_n(I, in, 0, n1, tmp_, sizeof(tmp_))) disp1_ = rg_disp_plan(c, I, in, n1, 0, 0, &d1_);   /* T13 */
          if (glob_) {
          } else if (g1_) {
            g_rg_qpc = in->pc | QJS_AOT_PC_LINK1;
            if (!rg_getter_read(c, ii, in, n1, in->use[0], in->def[0], rootcur, root)) return 0;
          } else if (disp1_) {
            char val_[40], dst_[40];
            snprintf(val_, sizeof(val_), "%sv%d", I->pfx, u0);
            snprintf(dst_, sizeof(dst_), "%sv%d", I->pfx, dv);
            rg_disp_read(c, I, in, ii, xpc, val_, rg_base(fn, (Q2ValueId)u0), dst_, &d1_, n1);
          } else if (rg_trust_on() && strcmp(n1, "length") == 0 && !rg_trust_field_n(I, in, 0, n1, tmp_, sizeof(tmp_))) {
            if (c->emit) {
              char val[40], dst[40];
              snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
              snprintf(dst, sizeof(dst), "%sv%d", I->pfx, dv);
              fprintf(o, "        if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING) %s = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)JS_VALUE_GET_PTR(%s) & QJS_AOT_STRING_LEN_MASK));\n"
                         "        else if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING_ROPE && *(const uint32_t *)JS_VALUE_GET_PTR(%s) <= 0x7fffffffu) %s = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)JS_VALUE_GET_PTR(%s));\n"
                         "        else { if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) goto %s;\n"
                         "          %s = *q2_slotp(%s, 0); if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s; }\n",
                      val, dst, val, val, val, dst, val, val, val, xl, dst, val, dst, xl);
            }
          } else if (!c->emit) {
            if (!rg_trust_field_n(I, in, 0, n1, tmp_, sizeof(tmp_)) && !rg_note_field(c, I, u0, n1, 0, 0, rg_is_this(fn, u0))) return rg_fail(c, "pc %d: .%s requirements", in->pc, n1);
          } else {
            int is_this = rg_is_this(fn, u0);
            int gq = is_this && I->owner_g >= 0 ? I->owner_g : rg_guard(c, I->id, u0, -1, 0, NULL);
            int qq = gq >= 0 ? rg_qidx(&c->gd[gq], is_this && I->owner_g >= 0 ? I->owner_t : 0, n1) : -1;
            char val[40];
            if (qq < 0 && !rg_trust_field_n(I, in, 0, n1, tmp_, sizeof(tmp_))) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, n1);
            snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
            {
              char to_[64];
              int tr_ = rg_trust_field_n(I, in, 0, n1, to_, sizeof(to_));
              if (!(is_this && I->owner_g >= 0)) fprintf(o, "        {\n"), (tr_ ? (void)0 : rg_lookup(c, gq, val, xl, "        "));
              if (tr_) { rg_verify(c, I, in, 0, val, n1, to_, xl); rg_inv_read(c, I, o, dv, val, to_, n1); }
              else fprintf(o, "        %sv%d = *q2_slotp(%s, rg_off_%s_%d[gix_%d][%d]);\n", I->pfx, dv, val, c->hex, gq, gq, qq);
            }
            if (!(is_this && I->owner_g >= 0)) fprintf(o, "        }\n");
          }
          call_idx = rg_find_call(fn, B, k, dv2);
          if (call_idx >= 0 && (rg_cid_site(c, I, call_idx, n2) || rg_math_early(c, I, call_idx, idx, n2))) { snprintf(I->mname[dv2], 40, "%s", n2); I->mpc[dv2] = in->pc; call_idx = -1; }   /* dispatched on the callee: the second read is made here */
          /* when a call follows, an exit before it resumes at this read, which needs its operand register as it was (the result may share the register) */
          if (I->cur != NULL && call_idx < 0 && !g2_) {
            int reg = fn->values[dv].reg;
            if (reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%u", I->pfx, (unsigned)dv);
          }
          (void)j;
          if (call_idx < 0) {
            /* a chain of two field reads: the second is an ordinary read on the first's result */
            char pc2_[4][40];
            int pcn2_ = 0;
            if (g2_) {
              g_rg_qpc = in->pc | QJS_AOT_PC_LINK2;
              if (!rg_getter_read(c, ii, in, n2, in->def[0], in->def[1], rootcur, root)) return 0;
            } else if (rg_trust_on() && rg_cpath(fn, dv2, pc2_, &pcn2_)) {
              int q2_ = rg_cp_add(c, pc2_, pcn2_);
              if (q2_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
              if (c->emit) { char cpt_[64]; fprintf(o, "        %sv%d = %s;\n", I->pfx, dv2, rg_cp_text(c, q2_, cpt_, sizeof(cpt_)));  snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv2); rg_inv_add(c, tmp_); }
            } else if (rg_trust_on() && !rg_trust_field_n(I, in, 0, n2, tmp_, sizeof(tmp_)) && rg_disp_plan(c, I, in, n2, 1, 0, &d2_)) {   /* T13 */
              char val_[40], dst_[40];
              snprintf(val_, sizeof(val_), "%sv%d", I->pfx, dv);
              snprintf(dst_, sizeof(dst_), "%sv%d", I->pfx, dv2);
              rg_disp_read(c, I, in, ii, xpc, val_, rg_base(fn, (Q2ValueId)dv), dst_, &d2_, n2);
            } else if (rg_trust_on() && strcmp(n2, "length") == 0 && !rg_trust_field_n(I, in, 0, n2, tmp_, sizeof(tmp_))) {
              if (c->emit) {
                char val[40], dst[40];
                snprintf(val, sizeof(val), "%sv%d", I->pfx, dv);
                snprintf(dst, sizeof(dst), "%sv%d", I->pfx, dv2);
                fprintf(o, "        if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING) %s = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)JS_VALUE_GET_PTR(%s) & QJS_AOT_STRING_LEN_MASK));\n"
                           "        else if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING_ROPE && *(const uint32_t *)JS_VALUE_GET_PTR(%s) <= 0x7fffffffu) %s = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)JS_VALUE_GET_PTR(%s));\n"
                           "        else { if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) goto %s;\n"
                           "          %s = *q2_slotp(%s, 0); if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s; }\n",
                        val, dst, val, val, val, dst, val, val, val, xl, dst, val, dst, xl);
              }
            } else if (!c->emit) {
              if (!rg_trust_field_n(I, in, 0, n2, tmp_, sizeof(tmp_)) && !rg_note_field(c, I, dv, n2, 0, 0, 0)) return rg_fail(c, "pc %d: .%s requirements", in->pc, n2);
            } else {
              int gq = rg_guard(c, I->id, dv, -1, 0, NULL);
              int qq = gq >= 0 ? rg_qidx(&c->gd[gq], 0, n2) : -1;
              char val[40];
              char t2_[64];
              int tr2_ = rg_trust_field_n(I, in, 0, n2, t2_, sizeof(t2_));
              if (qq < 0 && !tr2_) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, n2);
              snprintf(val, sizeof(val), "%sv%d", I->pfx, dv);
              fprintf(o, "        {\n");
              if (tr2_) { rg_verify(c, I, in, 0, val, n2, t2_, xl); rg_inv_read(c, I, o, dv2, val, t2_, n2); fprintf(o, "        }\n"); }
              else { rg_lookup(c, gq, val, xl, "        ");
              fprintf(o, "        %sv%d = *q2_slotp(%s, rg_off_%s_%d[gix_%d][%d]);\n        }\n", I->pfx, dv2, val, c->hex, gq, gq, qq); }
            }
            if (I->cur != NULL) {
              int reg = fn->values[dv2].reg;
              if (reg >= 0 && reg < 256) snprintf(I->cur[reg], 40, "%sv%u", I->pfx, (unsigned)dv2);
            }
            pair_read = 1;
            break;
          }
          snprintf(I->mname[dv2], 40, "%s", n2);
          I->mpc[dv2] = in->pc;
          I->pend_end = call_idx + 1; I->pend_pc = I->mpc[dv2];
          { char rt_[40]; snprintf(rt_, sizeof(rt_), "%sv%d", I->pfx, dv); if (!rg_pend_push(I, fn, idx, dv2, call_idx, n2, in->pc, dv, rt_)) return rg_fail(c, "pc %d: too many pending method reads", in->pc); }
          pair_read = 1;
          break;
        }
        case ROP_get_private:
        case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own: {
          char nm[40];
          int call_idx = -1, j;
          if (dv < 0 || u0 < 0 || !rg_atom(in, nm, sizeof(nm))) return rg_fail(c, "pc %d: get_field", in->pc);
          if ((in->rop == ROP_get_field || in->rop == ROP_get_field_own) && rg_getter_site(I, in, nm)) {
            /* an accessor read the bundle resolves to getter functions: the getter is called with the receiver as `this` */
            if (!rg_getter_read(c, ii, in, nm, in->use[0], in->def[0], rootcur, root)) return 0;
            break;
          }
          if (I->wrap && (in->rop == ROP_get_field2 || (I->wrap == 2 && in->rop == ROP_get_field))) { if (c->emit) fprintf(o, "        %sv%d = JS_UNDEFINED;   /* the wrapper's `.apply` read: the forward proves it is the builtin */\n", I->pfx, dv); break; }
          if (c->emit && (in->rop == ROP_get_field || in->rop == ROP_get_field_own || in->rop == ROP_get_private)) {
            int vf_ = -1, vk_ = rg_virt_at(c, I, u0, 0, nm, &vf_);
            if (vk_ >= 0) { char rv_[40], dd_[40]; snprintf(rv_, sizeof(rv_), "%sv%d", I->pfx, u0); rg_virt_dst(I, dv, dd_, sizeof(dd_)); rg_virt_get(c, o, vk_, vf_, dd_, rv_, rg_tyof(I, dv)); break; }
          }
          /* a method read followed, in this block, by the call that is its only use: the pair is a dispatch */
          call_idx = rg_find_call(fn, B, k, dv);
          if (call_idx >= 0 && (rg_cid_site(c, I, call_idx, nm) || rg_math_early(c, I, call_idx, idx, nm))) { snprintf(I->mname[dv], 40, "%s", nm); I->mpc[dv] = in->pc; call_idx = -1; }   /* dispatched on the callee, or a Math method whose argument runs code: the read is made here, as any read */
          (void)j;
          if (call_idx >= 0) {
            snprintf(I->mname[dv], 40, "%s", nm);
            I->mpc[dv] = in->pc;
            I->pend_end = call_idx + 1; I->pend_pc = I->mpc[dv];
            { char rt_[40]; snprintf(rt_, sizeof(rt_), "%sv%d", I->pfx, u0); if (!rg_pend_push(I, fn, idx, dv, call_idx, nm, in->pc, -1, rt_)) return rg_fail(c, "pc %d: too many pending method reads", in->pc); }
            pair_read = 1;
            break;
          }
          if (rg_trust_on()) {
            /* TRUST: `G.f...` of a global written once: a constant bound at init, with a fact on every link (G.F constants, X of `X.call`, static holders) */
            char pn_[4][40];
            int pnn_ = 0, q_;
            if (rg_cpath(fn, dv, pn_, &pnn_)) {
              q_ = rg_cp_add(c, pn_, pnn_);
              if (q_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
              if (c->emit) { char cpt_[64]; fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, rg_cp_text(c, q_, cpt_, sizeof(cpt_)));  snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); }
              break;
            }
          }
          /* a global constant: `G.F` where the receiver is a global read */
          {
            const Q2Insn *rd = (int32_t)u0 >= 0 && (int32_t)u0 < fn->nvalues && fn->values[u0].insn >= 0 ? &fn->insns[fn->values[u0].insn] : NULL;
            if (rd != NULL && rd->rop == ROP_get_global && !rg_is_thru_recv(fn, rg_base(fn, (Q2ValueId)dv))) {
              char gn[40];
              int gl, found = -1;
              if (!rg_atom(rd, gn, sizeof(gn))) return rg_fail(c, "pc %d: global name", in->pc);
              for (gl = 0; gl < c->ngl; gl++) if (strcmp(c->gl[gl].g, gn) == 0 && strcmp(c->gl[gl].f, nm) == 0) found = gl;
              if (found < 0) {
                if (c->emit) return rg_fail(c, "pc %d: a global the first pass did not see", in->pc);
                if (c->ngl >= RG_MAXK) return rg_fail(c, "too many global constants");
                snprintf(c->gl[c->ngl].g, 40, "%s", gn);
                snprintf(c->gl[c->ngl].f, 40, "%s", nm);
                found = c->ngl++;
              }
              if (c->emit) fprintf(o, "        %sv%d = rgc_%d;\n", I->pfx, dv, found);
              break;
            }
          }
          if (rg_trust_on() && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) {
            /* TRUST: not one slot for every receiver: a compare with the class shapes picks the class's slot */
            char val_[40], dst_[40];
            snprintf(val_, sizeof(val_), "%sv%d", I->pfx, u0);
            snprintf(dst_, sizeof(dst_), "%sv%d", I->pfx, dv);
            if (rg_poly_field(c, I, in, nm, val_, dst_, xl)) break;
          }
          if (rg_trust_on() && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) {
            /* T13: one class that gains fields late: a compare with the shapes the profile saw at this site */
            RDisp dd_;
            if (rg_disp_plan(c, I, in, nm, 0, 0, &dd_)) {
              char val_[40], dst_[40];
              snprintf(val_, sizeof(val_), "%sv%d", I->pfx, u0);
              snprintf(dst_, sizeof(dst_), "%sv%d", I->pfx, dv);
              rg_disp_read(c, I, in, ii, xpc, val_, rg_base(fn, (Q2ValueId)u0), dst_, &dd_, nm);
              break;
            }
          }
          if (rg_trust_on() && (in->rop == ROP_get_field || in->rop == ROP_get_field_own) && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_)) && !qjs_aot_bundle_field_named(I->g, in->pc, 0, nm, &(int){0}, &(unsigned){0}, &(int){0})) {
            /* no class position exists for the name (an accessor): the engine reads it */
            if (!rg_native_get(c, ii, in, nm, u0, dv)) return 0;
            break;
          }
          if (rg_trust_on() && strcmp(nm, "length") == 0 && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) {
            if (c->emit) {
              char val[40], dst[40];
              snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
              snprintf(dst, sizeof(dst), "%sv%d", I->pfx, dv);
              fprintf(o, "        if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING) %s = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)JS_VALUE_GET_PTR(%s) & QJS_AOT_STRING_LEN_MASK));\n"
                         "        else if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING_ROPE && *(const uint32_t *)JS_VALUE_GET_PTR(%s) <= 0x7fffffffu) %s = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)JS_VALUE_GET_PTR(%s));\n"
                         "        else { if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) goto %s;\n"
                         "          %s = *q2_slotp(%s, 0); if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_INT, 0)) goto %s; }\n",
                      val, dst, val, val, val, dst, val, val, val, xl, dst, val, dst, xl);
            }
            break;
          }
          if (!c->emit) {
            if (!rg_trust_field(I, in, 0, tmp_, sizeof(tmp_)) && !rg_note_field(c, I, u0, nm, 0, 0, rg_is_this(fn, u0))) return rg_fail(c, "pc %d: .%s requirements", in->pc, nm);
          } else {
            int is_this = rg_is_this(fn, u0);
            int gq = is_this && I->owner_g >= 0 ? I->owner_g : rg_guard(c, I->id, u0, -1, 0, NULL);
            int qq = gq >= 0 ? rg_qidx(&c->gd[gq], is_this && I->owner_g >= 0 ? I->owner_t : 0, nm) : -1;
            char val[40];
            if (qq < 0 && !rg_trust_field(I, in, 0, tmp_, sizeof(tmp_))) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, nm);
            snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
            {
              char to_[64];
              int tr_ = rg_trust_field(I, in, 0, to_, sizeof(to_));
              if (!(is_this && I->owner_g >= 0)) fprintf(o, "        {\n"), (tr_ ? (void)0 : rg_lookup(c, gq, val, xl, "        "));
              if (tr_) { rg_verify(c, I, in, 0, val, nm, to_, xl); rg_inv_read(c, I, o, dv, val, to_, nm); }
              else fprintf(o, "        %sv%d = *q2_slotp(%s, rg_off_%s_%d[gix_%d][%d]);\n", I->pfx, dv, val, c->hex, gq, gq, qq);
            }
            if (!(is_this && I->owner_g >= 0)) fprintf(o, "        }\n");
          }
          break;
        }
        case ROP_put_private:
        case ROP_put_field: case ROP_put_field_xfer: {
          char nm[40];
          RDisp wd_;
          RAdd ad_;
          int wdisp_ = 0, wadd_ = 0;
          if (u0 < 0 || u1 < 0 || !rg_atom(in, nm, sizeof(nm))) return rg_fail(c, "pc %d: put_field", in->pc);
          if (I->fresh && I->cons > 0 && rg_is_this(fn, u0)) {
            /* a field of the object this region is constructing: nothing else can see it, so the store is no effect (an exit discards the object), and it is made
               by the engine's own define on the fresh object (the prototype chain was stated to hold no such property) */
            RCons *K = &c->cons[I->cons - 1];
            int ni;
            for (ni = 0; ni < K->nn && strcmp(K->names[ni], nm) != 0; ni++) {}
            if (ni == K->nn && rg_trust_on() && rg_cold(I, in)) {
              /* a store to an unprofiled branch field (e.g. an optional config flag) leaves before adding it to the direct shape */
              if (c->emit) fprintf(o, "        goto %s;   /* cold constructor field .%s */\n", xl, nm);
              break;
            }
            if (c->emit && K->virt && ni < K->nn) {
              char rv_[40];
              snprintf(rv_, sizeof(rv_), "%sv%d", I->pfx, u0);
              rg_virt_put(c, o, I, I->cons - 1, ni, u1, rv_);
              break;
            }
            if (ni == K->nn) {
              if (c->emit) return rg_fail(c, "pc %d: .%s was not seen by the first pass", in->pc, nm);
              if (K->nn >= 32 || strlen(nm) >= sizeof(K->names[0])) return rg_fail(c, "pc %d: too many fields in a constructed object", in->pc);
              snprintf(K->names[K->nn++], sizeof(K->names[0]), "%s", nm);
              if (!rg_every_path(c, K, I)) K->somepath = 1;
              else if (!K->somepath) K->lead++;
            }
            if (K->esc) return rg_fail(c, "pc %d: .%s is stored by the constructor after the object was seen", in->pc, nm);
            K->seen |= 1u << ni;
            if (c->emit && (K->direct || ni < K->nlead) && rg_ty_num(I, u1) && rg_num_field(c, I->cons - 1, ni, nm))
              /* a number over undefined or a number: nothing to count or to release, whether the object is young or not */
              fprintf(o, "        *q2_slotp(%sv%d, %du * QJS_AOT_SIZEOF_JSPROPERTY) = %sv%d;   /* .%s: numbers only until the object is seen */\n", I->pfx, u0, ni, I->pfx, u1, nm);
            else if (c->emit && (K->direct || ni < K->nlead))
              /* the object was made in its final shape: the field's slot is its place in the list, and it held undefined */
              /* (a nursery cell's slot is uncounted: the store takes no count) */
              fprintf(o, "        { JSValue nv_ = %sv%d, *sp_ = q2_slotp(%sv%d, %du * QJS_AOT_SIZEOF_JSPROPERTY); if (Q2_YCR(%sv%d)) *sp_ = nv_; else { JSValue old_ = *sp_; q2_dup_p(nv_); *sp_ = nv_; if (JS_VALUE_HAS_REF_COUNT(old_)) JS_FreeValue(ctx, old_); } }\n", I->pfx, u1, I->pfx, u0, ni, I->pfx, u0);
            else if (c->emit && getenv("QJS_AOT_REGION_NODEFCACHE") == NULL)
              /* a field only some objects of the constructor get: the store's own cached transition, the engine's define when that has none */
              fprintf(o, "        { static uint64_t ac_[4]; if (__builtin_expect(!qjs_aot_define_add_c(ctx, %sv%d, rgc_at_%s_%d[%d], %sv%d, ac_), 0)) {\n          JSValue nv_ = %sv%d; q2_dup_p(nv_);\n"
                         "          if (__builtin_expect(JS_DefinePropertyValue(ctx, %sv%d, rgc_at_%s_%d[%d], nv_, JS_PROP_C_W_E) <= 0, 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; } } }\n",
                      I->pfx, u0, c->hex, I->cons - 1, ni, I->pfx, u1, I->pfx, u1, I->pfx, u0, c->hex, I->cons - 1, ni, xl);
            else if (c->emit)
              fprintf(o, "        { JSValue nv_ = %sv%d; q2_dup_p(nv_);\n          if (__builtin_expect(JS_DefinePropertyValue(ctx, %sv%d, rgc_at_%s_%d[%d], nv_, JS_PROP_C_W_E) <= 0, 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; } }\n",
                      I->pfx, u1, I->pfx, u0, c->hex, I->cons - 1, ni, xl);
            break;
          }
          if (!rg_cold(I, in)) rg_mut_add(c, nm);
          if (c->emit) {
            int vf_ = -1, vk_ = rg_virt_at(c, I, u0, 0, nm, &vf_);
            if (vk_ >= 0) { char rv_[40]; snprintf(rv_, sizeof(rv_), "%sv%d", I->pfx, u0); rg_virt_put(c, o, I, vk_, vf_, u1, rv_); break; }
          }
          if (rg_trust_on() && !rg_trust_field(I, in, 1, tmp_, sizeof(tmp_))) wdisp_ = rg_disp_plan(c, I, in, nm, 0, 1, &wd_);
          if (!wdisp_ && rg_trust_on() && !rg_trust_field(I, in, 1, tmp_, sizeof(tmp_)) && rg_add_plan(c, I, in, nm, &ad_)) wdisp_ = 2;
          if (wdisp_ == 1 && !wd_.byname && in->rop != ROP_put_private && rg_disp_adds(c, I, in, nm, &ad_)) wadd_ = 1;
          if (wdisp_) g_rg_cls = wdisp_ == 2 ? (512u | 32u | 64u) : wd_.cls;   /* the kinds the field may hold, for the narrowing of a double store */
          if (!wdisp_ && rg_trust_on() && strcmp(nm, "length") == 0 && !rg_trust_field(I, in, 1, tmp_, sizeof(tmp_))) {
            if (c->emit) {
              char val[40], nv[40];
              snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
              snprintf(nv, sizeof(nv), "%sv%d", I->pfx, u1);
              fprintf(o, "        { unsigned char *ap_; uint32_t ac_;\n"
                         "          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(%s) != JS_TAG_INT || JS_VALUE_GET_INT(%s) != 0, 0)) goto %s;\n"
                         "          ap_ = (unsigned char *)JS_VALUE_GET_PTR(%s);\n"
                         "          if (__builtin_expect(*(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(ap_), 0)) goto %s;\n"
                         "          ac_ = *(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT);\n"
                         "          if (ac_ != 0) { JSValue *av_ = *(JSValue *const *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES); uint32_t ai_;\n"
                         "            if (!q2_yis_(ap_)) { for (ai_ = 0; ai_ < ac_; ai_++) JS_FreeValue(ctx, av_[ai_]); }\n"
                         "            *(uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT) = 0; }\n"
                         "          *q2_slotp(%s, 0) = JS_MKVAL(JS_TAG_INT, 0); }\n",
                      val, nv, nv, xl, val, xl, val);
            }
            break;
          }
          if (!c->emit) {
            if (rg_borrow_live(c, ii, in)) rg_note_park(c, ii);
            if (!wdisp_ && !rg_trust_field(I, in, 1, tmp_, sizeof(tmp_)) && !rg_note_field(c, I, u0, nm, 0, 1, rg_is_this(fn, u0))) return rg_fail(c, "pc %d: .%s requirements", in->pc, nm);
          } else {
            int is_this = rg_is_this(fn, u0);
            int gq = wdisp_ ? -1 : is_this && I->owner_g >= 0 ? I->owner_g : rg_guard(c, I->id, u0, -1, 0, NULL);
            int qq = gq >= 0 ? rg_qidx(&c->gd[gq], is_this && I->owner_g >= 0 ? I->owner_t : 0, nm) : -1;
            char val[40], off[96];
            if (!wdisp_ && qq < 0 && !rg_trust_field(I, in, 1, tmp_, sizeof(tmp_))) return rg_fail(c, "pc %d: .%s has no verified position", in->pc, nm);
            snprintf(val, sizeof(val), "%sv%d", I->pfx, u0);
            if (wadd_) {
              /* the add of the field, reached from the dispatch below when no profiled shape matches: the whole store is made here */
              char xm_[32], xc2[32], xg2[32], xp2[32], vb_[48];
              int xi2_ = rg_xit(c, ii, xpc);
              wadd_ = 1 + c->npbl++;
              rg_xlabel(c, xi2_, in->pc, "disp-miss", xm_, sizeof(xm_));
              rg_xlabel(c, xi2_, in->pc, "store-oldlay", xc2, sizeof(xc2));
              rg_xlabel(c, xi2_, in->pc, "store-grow", xg2, sizeof(xg2));
              rg_xlabel(c, xi2_, in->pc, "store-proto", xp2, sizeof(xp2));
              snprintf(vb_, sizeof(vb_), "%sv%d", I->pfx, u1);
              fprintf(o, "        if (0) { rga_%d:;\n", wadd_ - 1);
              rg_add_off(c, val, &ad_, xm_);
              fprintf(o, "        if (__builtin_expect(q2_is_proto(%s), 0)) goto %s;\n        if (__builtin_expect(Q2_ENTERS_LAYOUT((const unsigned char *)sh_), 0)) goto %s;\n        Q2_YPRO(ctx, %s);\n", val, xp2, xc2, val);
              rg_add_swap(c, val, xg2);
              fprintf(o, "        { JSValue sa_ = %s, *sp_ = q2_slotp(%s, off_); q2_dup_p(sa_); *sp_ = sa_; Q2_ADD_FILLED(ctx, %s, nsh_); }\n        goto rgas_%d; }\n", vb_, val, val, wadd_ - 1);
            }
            /* an add (a shape change) promotes a nursery receiver first, so the swap counts its edges; a store into a nursery cell's existing slot is uncounted (below) */
            if (wdisp_ == 2 || getenv("QJS_AOT_REGION_NOYOUNG") != NULL) fprintf(o, "        {\n        /* a nursery receiver is promoted first: this store counts its edges */\n        Q2_YPRO(ctx, %s);\n", val);
            else fprintf(o, "        {\n");
            if (wdisp_) {
              char xd_[32];
              if (wadd_) snprintf(xd_, sizeof(xd_), "rga_%d", wadd_ - 1);
              else rg_xlabel(c, rg_xit(c, ii, xpc), in->pc, "disp-miss", xd_, sizeof(xd_));
              if (wdisp_ == 2) rg_add_off(c, val, &ad_, xd_);
              else rg_disp_off(c, I, val, rg_base(fn, (Q2ValueId)u0), &wd_, xd_);
              snprintf(off, sizeof(off), "off_");
            } else if (rg_trust_field(I, in, 1, off, sizeof(off))) rg_verify(c, I, in, 1, val, nm, off, xl);
            else {
              if (!(is_this && I->owner_g >= 0)) rg_lookup(c, gq, val, xl, "        ");
              snprintf(off, sizeof(off), "rg_off_%s_%d[gix_%d][%d]", c->hex, gq, gq, qq);
            }
            if (!wdisp_ && rg_trust_field(I, in, 1, tmp_, sizeof(tmp_)) && g_rg_plain && (rg_trust_on() || getenv("QJS_AOT_REGION_LEAN") != NULL) && (!rg_store_narrow(I, u1, g_rg_cls) || rg_f64_knob("QJS_AOT_REGION_F64NOCLAIM") || getenv("QJS_AOT_REGION_F64NARROWEXIT") != NULL)) {
              /* a slot that holds only numbers/booleans/undefined of an instance of a proven class: a plain store */
              if (c->emit && getenv("QJS_AOT_REGION_F64DBG")) { char an_[48] = "?"; rg_atom(in, an_, sizeof(an_)); fprintf(o, "        /* store pc %d in %s line %d .%s cls %x ty %d */\n", in->pc, I->g->name, I->g->line, an_, g_rg_cls, rg_tyof(I, u1)); }
              if (rg_store_narrow(I, u1, g_rg_cls)) {
                /* a double into a field the program only ever stores ints in (it may be claimed an int, which this store does not check): an int that fits, else the store leaves */
                if (rg_f64_knob("QJS_AOT_REGION_F64NOCLAIM"))
                  /* the vkit knock-out: when the run sets the twin the double is stored as it is, double-tagged (the layout claims an int there) */
                  fprintf(o, "        if (" RG_KN("NOCLAIM") ") *q2_slotp(%s, %s) = __JS_NewFloat64(%sd%d); else {\n          if (__builtin_expect(!qjs_aot_fitsi(%sd%d), 0)) goto %s;\n          *q2_slotp(%s, %s) = JS_MKVAL(JS_TAG_INT, (int32_t)%sd%d); }\n        }\n",
                          val, off, I->pfx, u1, I->pfx, u1, xl, val, off, I->pfx, u1);
                else
                  fprintf(o, "        if (__builtin_expect(!qjs_aot_fitsi(%sd%d), 0)) goto %s;\n        *q2_slotp(%s, %s) = JS_MKVAL(JS_TAG_INT, (int32_t)%sd%d);\n        }\n", I->pfx, u1, xl, val, off, I->pfx, u1);
              } else {
                char vs_[96];
                rg_store_val(I, u1, vs_, sizeof(vs_));
                fprintf(o, "        *q2_slotp(%s, %s) = %s;\n        }\n", val, off, vs_);
              }
            } else {
              char vs_[96];
              rg_store_val(I, u1, vs_, sizeof(vs_));
              /* a double into a field the program may claim an int: the normalised number (an int when it fits), and the claim check below sends a real double to the engine */
              if (rg_store_narrow(I, u1, g_rg_cls)) snprintf(vs_, sizeof(vs_), "%sv%d", I->pfx, u1);
              if (rg_tyof(I, u1) != RT_ANY) { fprintf(o, "        JSValue sv_ = %s;\n", vs_); snprintf(vs_, sizeof(vs_), "sv_"); }   /* the boxed form of a typed value, once */
            /* the checks first, then the store: the engine's own store takes a prototype object (the watchpoints) and a bad layout claim */
            {
              char xp[32], xc[32];
              int xi = rg_xit(c, ii, xpc);
              rg_xlabel(c, xi, in->pc, "store-proto", xp, sizeof(xp));
              rg_xlabel(c, xi, in->pc, "store-claim", xc, sizeof(xc));
              if (!rg_ck2_seen(c, I, val, RG_CK_PROTO)) fprintf(o, "        if (__builtin_expect(q2_is_proto(%s), 0)) goto %s;\n", val, xp);
              /* a claim the stored value would contradict sends the store to the engine, whose hook breaks the layout; once the layout IS broken nothing trusts the
                 claim any more and the store is made here */
              if (getenv("QJS_AOT_FASTSTATS") != NULL)
                fprintf(o, "        if (Q2_CLAIM_BAD(%s, %s, %sv%d)) { static int once_; if (!once_++) { const unsigned char *sh_ = *(const unsigned char *const *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE); unsigned id_ = *(const uint16_t *)(sh_ + QJS_AOT_OFF_SHAPE_LAYOUT_ID); fprintf(stderr, \"region claim: layout %%u slot %%u claim %%u tag %%d broken %%llx\\n\", id_, (unsigned)(%s / QJS_AOT_SIZEOF_JSPROPERTY), id_ && id_ <= (unsigned)Q2_LAYOUT_COUNT ? (unsigned)q2_layout_claim[id_ - 1u][(%s / QJS_AOT_SIZEOF_JSPROPERTY) & 31u] : 0u, (int)JS_VALUE_GET_TAG(%sv%d), (unsigned long long)Q2_LAYOUT_BROKEN(ctx)); } }\n", val, off, I->pfx, u1, val, off, off, I->pfx, u1);
              /* an object of a class with no contracted layout (its shape is tested at the access) is in no layout, so no claim covers its fields */
              if (!(g_rg_chk && g_rg_chk_nc) && !(rg_tyof(I, u1) == RT_I32 && !qjs_aot_layout_claims_obj_any()))
              fprintf(o, "        if (__builtin_expect(Q2_CLAIM_BAD(%s, %s, %s) && !(Q2_LAYOUT_BROKEN(ctx) & (1ull << (*(const uint16_t *)(*(const unsigned char *const *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE) + QJS_AOT_OFF_SHAPE_LAYOUT_ID) - 1u))), 0)) goto %s;\n", val, off, vs_, val, xc);
            }
            int same_ = 0;   /* the store's text opened the same-value test's block */
            if (wdisp_ == 2) {
              char xc2[32], xg2[32];
              rg_xlabel(c, rg_xit(c, ii, xpc), in->pc, "store-oldlay", xc2, sizeof(xc2));
              rg_xlabel(c, rg_xit(c, ii, xpc), in->pc, "store-grow", xg2, sizeof(xg2));
              fprintf(o, "        if (nsh_ != NULL && __builtin_expect(Q2_ENTERS_LAYOUT((const unsigned char *)sh_), 0)) goto %s;\n", xc2);
              rg_add_swap(c, val, xg2);
              fprintf(o, "        { JSValue *sp_ = q2_slotp(%s, %s); JSValue old_ = E_SEL(nsh_ != NULL, JS_UNDEFINED, *sp_); q2_dup_p(%s); *sp_ = %s;\n", val, off, vs_, vs_);
              fprintf(o, "        if (nsh_ != NULL) Q2_ADD_FILLED(ctx, %s, nsh_);\n", val);
            } else if (getenv("QJS_AOT_REGION_NOYOUNG") == NULL)
            /* a nursery cell's fields hold no counts (its promotion counts them): the store neither takes the new value's nor drops the old one's */
            { same_ = 1; fprintf(o, "        if (Q2_YCR(%s)) *q2_slotp(%s, %s) = %s;\n        else { JSValue *sp_ = q2_slotp(%s, %s); JSValue old_ = *sp_; if (!Q2_SAMEV(old_, %s)) { q2_dup_p(%s); *sp_ = %s;\n", val, val, off, vs_, val, off, vs_, vs_, vs_); }
            else
            { same_ = 1; fprintf(o, "        { JSValue *sp_ = q2_slotp(%s, %s); JSValue old_ = *sp_; if (!Q2_SAMEV(old_, %s)) { q2_dup_p(%s); *sp_ = %s;\n", val, off, vs_, vs_, vs_); }
            /* a store of the value the slot already holds (same tag and bits) changes nothing: no count is taken or dropped, the old value is not touched */
            rg_store_release(c, ii, in);
            fprintf(o, same_ ? "        } } }\n" : "        } }\n");
            }
            if (wadd_) { fprintf(o, "        rgas_%d:;\n", wadd_ - 1); c->dsx_ep++; }   /* the add's shape is in no test's record: the next access tests again */
          }
          break;
        }
        case ROP_put_element: case ROP_put_element_xfer: {
          if (!c->emit && !rg_cold(I, in)) { c->arr_mut = 1; rg_amut_note(c, I, u0); rg_ta_note(c, I, in, u0, 1); }
          /* `a[i] = v` on a fast array with an int index: an in-bounds store into an existing element, or an append at index == count (the engine's growth helper when
             there is no room); everything else (hole, not a plain fast array, index out of range, a non-int index) leaves before any effect. The value stored is duplicated;
             the replaced value is parked in the site's slot (rn_K) until the site runs again or the region ends, so a borrow of it stays good for the rest of the iteration. */
          int u2 = in->nuse >= 3 ? (int)in->use[2] : -1, ki;
          if (u0 < 0 || u1 < 0 || u2 < 0) return rg_fail(c, "pc %d: put_element", in->pc);
          ki = rg_cons(c, I->id, in->pc);
          if (ki < 0) return rg_fail(c, "pc %d: too many element stores in one region", in->pc);
          c->cons[ki].kind = 2;
          if (!c->emit && rg_borrow_live(c, ii, in)) rg_note_park(c, ii);
          if (c->emit) {
            char vs_[96];
            int sw_, at_ = (int)(in - fn->insns), sw2_ = c->swpa == at_ + 1 && c->swpi == ii, ty_ = sw2_ ? 0 : rg_put_typed(c, I, in, u0, u1, u2);
            rg_store_val(I, u2, vs_, sizeof(vs_));   /* a typed element is boxed as the interpreter would store it */
            if (!sw2_ && !ty_) ty_ = rg_put_arr(c, I, u0, u1, u2, vs_);
            c->swpa = 0;
            sw_ = sw2_ || ty_ ? -1 : rg_swap_pair(I, at_);
            if (sw_ >= 0) {
              const Q2Insn *n_ = &fn->insns[sw_];
              c->swpa = sw_ + 1; c->swpi = ii;
              fprintf(o, "        rgsw_ = rg_swap_elem(%sv%d, %sv%d, %s, %sv%d, %sv%d);   /* with the store at pc %d */\n", I->pfx, u0, I->pfx, u1, vs_, I->pfx, (int)n_->use[1], I->pfx, (int)n_->use[2], n_->pc);
            }
            if (sw_ >= 0 || sw2_) fprintf(o, "        if (!rgsw_)\n");
            fprintf(o, "        { JSValue old_ = JS_UNDEFINED; if (__builtin_expect(!rg_put_elem(ctx, %sv%d, %sv%d, %s, &old_, &rgag_), 0)) goto %s;\n",
                    I->pfx, u0, I->pfx, u1, vs_, xl);
            if (rg_borrow_live(c, ii, in)) rg_store_release(c, ii, in);
            else fprintf(o, "          if (JS_VALUE_HAS_REF_COUNT(old_)) { JS_FreeValue(ctx, rn_%d); rn_%d = old_; }\n", ki, ki);
            fprintf(o, ty_ == 2 ? "        }/*@GE@*/ }\n" : ty_ ? "        } }\n" : "        }\n");
          }
          break;
        }
        case ROP_get_length:
          if (dv < 0 || u0 < 0) return rg_fail(c, "pc %d: get_length", in->pc);
          /* a dense fast array: its element count is its length, read straight from the object */
          {
            char b_[24];
            snprintf(b_, sizeof(b_), "%sv%d", I->pfx, u0);
            if (rg_hoist_on(c) && (I->curloop || I->ploop) && (rg_hoist_nomut() || !c->arr_mut) && rg_inv_has(c, b_) && rg_orig(c, b_) != NULL && c->nhk < 250) {
              const char *ob = rg_orig(c, b_);
              char key[120];
              int k_;
              snprintf(key, sizeof(key), "L|%s", ob);
              if (rg_hk_unsafe(c, key, &k_, c->arr_mut) == 0)
                rs_add(&c->hoist, "    if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING) rgm_%d = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)JS_VALUE_GET_PTR(%s) & QJS_AOT_STRING_LEN_MASK));\n"
                                   "    else if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING_ROPE && *(const uint32_t *)JS_VALUE_GET_PTR(%s) <= 0x7fffffffu) rgm_%d = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)JS_VALUE_GET_PTR(%s));\n    else {\n"
                                   "    if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n"
                                   "    rgm_%d = *q2_slotp(%s, 0); if (__builtin_expect(JS_VALUE_GET_TAG(rgm_%d) != JS_TAG_INT, 0)) return aot_g_%s(ctx, f, fr, entry_pc); }\n    rgmv_%d = 1;\n",
                       ob, k_, ob, ob, ob, k_, ob, ob, ob, c->hex, k_, ob, k_, c->hex, k_);
              fprintf(o, "        %sv%d = rgm_%d;\n", I->pfx, dv, k_);
              snprintf(b_, sizeof(b_), "%sv%d", I->pfx, dv);
              rg_inv_add(c, b_);
              snprintf(key, sizeof(key), "rgm_%d", k_);
              rg_orig_set(c, b_, key);
              break;
            }
            if (rg_inv_on(c) && (I->curloop || I->ploop) && !c->arr_mut && rg_inv_has(c, b_)) {
              /* the length of an array the region never changes, of the same array on every pass: read once */
              int k_ = c->nmemo++;
              fprintf(o, "        if (__builtin_expect(!rgmv_%d, 0)) { const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%s);\n"
                         "          if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING) rgm_%d = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)ap_ & QJS_AOT_STRING_LEN_MASK));\n"
                         "          else if (JS_VALUE_GET_TAG(%s) == JS_TAG_STRING_ROPE && *(const uint32_t *)ap_ <= 0x7fffffffu) rgm_%d = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)ap_);\n          else {\n"
                         "          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) goto %s;\n"
                         "          rgm_%d = *q2_slotp(%s, 0); if (__builtin_expect(JS_VALUE_GET_TAG(rgm_%d) != JS_TAG_INT, 0)) goto %s; }\n          rgmv_%d = 1; }\n        %sv%d = rgm_%d;\n",
                      k_, b_, b_, k_, b_, k_, b_, xl, k_, b_, k_, xl, k_, I->pfx, dv, k_);
              snprintf(b_, sizeof(b_), "%sv%d", I->pfx, dv);
              rg_inv_add(c, b_);
              break;
            }
          }
          if (c->emit && getenv("QJS_AOT_REGION_LENCOUNT") == NULL) {   /* also without TRUST: the element count is not the length of `new Array(n)` */
            /* TRUST: an array's `length` is its first property, whatever its storage (a fast array's element count is not its length when it ends
               in holes): an int there, anything else leaves */
            /* a string's length is its header's (a rope's its first word): strings never change */
            fprintf(o, "        if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_STRING) %sv%d = JS_MKVAL(JS_TAG_INT, (int32_t)(*(const uint32_t *)JS_VALUE_GET_PTR(%sv%d) & QJS_AOT_STRING_LEN_MASK));\n"
                       "        else if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_STRING_ROPE && *(const uint32_t *)JS_VALUE_GET_PTR(%sv%d) <= 0x7fffffffu) %sv%d = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)JS_VALUE_GET_PTR(%sv%d));\n        else\n",
                    I->pfx, u0, I->pfx, dv, I->pfx, u0, I->pfx, u0, I->pfx, u0, I->pfx, dv, I->pfx, u0);
            fprintf(o, "        { if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_OBJECT || *(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(%sv%d) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY, 0)) {\n"
                       "            static uint32_t lsi_; int32_t ln_; if (!q2_plain_length(ctx, %sv%d, &lsi_, &ln_)) goto %s; %sv%d = JS_MKVAL(JS_TAG_INT, ln_); }\n"
                       "          else { %sv%d = *q2_slotp(%sv%d, 0); if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT, 0)) goto %s; } }\n",
                    I->pfx, u0, I->pfx, u0, I->pfx, u0, xl, I->pfx, dv, I->pfx, dv, I->pfx, u0, I->pfx, dv, xl);
            break;
          }
          {
            char ok_[48];
            int k_ = rg_arr_once(c, I, u0, ok_, sizeof(ok_));
            if (k_ >= 0) fprintf(o, "        if (__builtin_expect(rgmv_%d%s, 1)) %sv%d = JS_MKVAL(JS_TAG_INT, (int32_t)rgmc_%d); else\n", k_, ok_, I->pfx, dv, k_);
          }
          if (c->emit) fprintf(o, "        { const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%sv%d);\n"
                                  "          if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_OBJECT && *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) == QJS_AOT_CLASS_ARRAY && (ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) && !QJS_AOT_ARR_ODD(ap_), 1))\n"
                                  "            %sv%d = JS_MKVAL(JS_TAG_INT, (int32_t)*(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT));\n"
                                  "          else %s }\n",
                               I->pfx, u0, I->pfx, u0, I->pfx, dv,
                               /* TRUST: anything but a plain array leaves (a helper call that rejoined would stop the C compiler from reusing loads across it) */
                               rg_trust_on() ? (snprintf(tmp_, sizeof(tmp_), "goto %s;", xl), tmp_) : (snprintf(tmp_, sizeof(tmp_), "{ double len_; if (__builtin_expect(!q2_array_length(ctx, %sv%d, &len_, NULL, NULL), 0)) goto %s; %sv%d = JS_MKVAL(JS_TAG_INT, (int32_t)len_); }", I->pfx, u0, xl, I->pfx, dv), tmp_));
          break;
        case ROP_get_element: {
          char ab1_[160], ab2_[160], ab3_[48], once_[640];
          int ko_;
          if (dv < 0 || u0 < 0 || u1 < 0) return rg_fail(c, "pc %d: get_element", in->pc);
          {
            char dn_[32];
            snprintf(dn_, sizeof(dn_), "%sv%d", I->pfx, dv);
            if (rg_elem_cp(c, I, u0, u1, dv, dn_, xl)) break;   /* a constant-path array in a loop: checked once at the entry (region_fn_var.inc) */
            if (!c->emit) rg_ta_note(c, I, in, u0, 0);
            if (rg_elem_typed(c, I, in, u0, u1, dv, xl)) break;
          }
          {
            char b_[24], hb_[160];
            snprintf(b_, sizeof(b_), "%sv%d", I->pfx, u0);
            if (rg_inv_on(c) && (I->curloop || I->ploop) && c->arr_mut && !c->arr_grow && !rg_mut(c, "length") && rg_inv_has(c, b_)) {
              /* an element of an array that is the same on every pass, in a region whose array stores all land inside the count: the storage and the count are read when the
                 generation of the storage (rgag_, bumped by a store that appends) is not the one they were read at, so a loop of in-place stores reads them once */
              int k_ = c->nmemo++;
              fprintf(o, "        if (__builtin_expect(rgmg_%d != rgag_, 0)) { const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%s);\n"
                         "          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(ap_), 0)) goto %s;\n"
                         "          rgma_%d = *(JSValue *const *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES); rgmc_%d = *(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT); rgmg_%d = rgag_; }\n"
                         "        { JSValue e_; if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT || (uint32_t)JS_VALUE_GET_INT(%sv%d) >= rgmc_%d, 0)) goto %s;\n"
                         "          e_ = rgma_%d[(uint32_t)JS_VALUE_GET_INT(%sv%d)];\n"
                         "          %s%sv%d = e_; }\n",
                      k_, b_, b_, xl, k_, k_, k_, I->pfx, u1, I->pfx, u1, k_, xl, k_, I->pfx, u1, rg_hole_test(c, I, dv, xl, hb_, sizeof(hb_)), I->pfx, dv);
              break;
            }
            if (rg_hoist_on(c) && (I->curloop || I->ploop) && (rg_hoist_nomut() || !c->arr_mut) && rg_inv_has(c, b_) && rg_orig(c, b_) != NULL && c->nhk < 250) {
              const char *ob = rg_orig(c, b_);
              char key[120];
              int k_;
              snprintf(key, sizeof(key), "A|%s", ob);
              if (rg_hk_unsafe(c, key, &k_, c->arr_mut) == 0)
                rs_add(&c->hoist, "    { const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%s);\n"
                                  "      if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(ap_), 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n"
                                  "      rgma_%d = *(JSValue *const *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES); rgmc_%d = *(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT); rgmv_%d = 1; }\n", ob, ob, c->hex, k_, k_, k_);
              fprintf(o, "        { JSValue e_; if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT || (uint32_t)JS_VALUE_GET_INT(%sv%d) >= rgmc_%d, 0)) goto %s;\n"
                         "          e_ = rgma_%d[(uint32_t)JS_VALUE_GET_INT(%sv%d)];\n"
                         "          %s%sv%d = e_; }\n", I->pfx, u1, I->pfx, u1, k_, xl, k_, I->pfx, u1, rg_hole_test(c, I, dv, xl, hb_, sizeof(hb_)), I->pfx, dv);
              break;
            }
            if (rg_inv_on(c) && (I->curloop || I->ploop) && !c->arr_mut && rg_inv_has(c, b_)) {
              /* an element of an array the region never changes, the same array on every pass: its storage and count read once */
              int k_ = c->nmemo++;
              fprintf(o, "        if (__builtin_expect(!rgmv_%d, 0)) { const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%s);\n"
                         "          if (__builtin_expect(JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(ap_), 0)) goto %s;\n"
                         "          rgma_%d = *(JSValue *const *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES); rgmc_%d = *(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT); rgmv_%d = 1; }\n"
                         "        { JSValue e_; if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT || (uint32_t)JS_VALUE_GET_INT(%sv%d) >= rgmc_%d, 0)) goto %s;\n"
                         "          e_ = rgma_%d[(uint32_t)JS_VALUE_GET_INT(%sv%d)];\n"
                         "          %s%sv%d = e_; }\n",
                      k_, b_, b_, xl, k_, k_, k_, I->pfx, u1, I->pfx, u1, k_, xl, k_, I->pfx, u1, rg_hole_test(c, I, dv, xl, hb_, sizeof(hb_)), I->pfx, dv);
              break;
            }
          }
          /* a dense fast array: one bounds check against the object's count, then the element
             borrowed in place; a hole, a packed or typed array takes the helper */
          ab1_[0] = ab2_[0] = 0;
          if (c->emit) {
            if (rg_elem_undef(I, dv)) {
              snprintf(ab1_, sizeof(ab1_), "if (!q2_elem_absent(ctx, %sv%d, %sv%d)) goto %s; ", I->pfx, u0, I->pfx, u1, xl);
              snprintf(ab2_, sizeof(ab2_), "if (q2_elem_absent(ctx, %sv%d, %sv%d)) e_ = JS_UNDEFINED; else ", I->pfx, u0, I->pfx, u1);
            } else snprintf(ab1_, sizeof(ab1_), "goto %s; ", xl);
          }
          once_[0] = 0;
          if ((ko_ = rg_arr_once(c, I, u0, ab3_, sizeof(ab3_))) >= 0)
            snprintf(once_, sizeof(once_), "if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT && (uint32_t)JS_VALUE_GET_INT(%sv%d) < rgmc_%d%s, 1)) { e_ = rgma_%d[(uint32_t)JS_VALUE_GET_INT(%sv%d)]; if (__builtin_expect(JS_VALUE_GET_TAG(e_) == JS_TAG_UNINITIALIZED, 0)) { %se_ = JS_UNDEFINED; } }\n          else ",
                     I->pfx, u1, I->pfx, u1, ko_, ab3_, ko_, I->pfx, u1, ab1_);
          if (c->emit) fprintf(o, "        { JSValue e_; const unsigned char *ap_ = (const unsigned char *)JS_VALUE_GET_PTR(%sv%d);\n"
                                  "          %sif (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT && *(const uint16_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_CLASS_ID) == QJS_AOT_CLASS_ARRAY && (ap_[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) && !QJS_AOT_ARR_ODD(ap_) && (uint32_t)JS_VALUE_GET_INT(%sv%d) < *(const uint32_t *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT), 1)) {\n"
                                  "            e_ = (*(JSValue *const *)(ap_ + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES))[(uint32_t)JS_VALUE_GET_INT(%sv%d)];\n"
                                  "            if (__builtin_expect(JS_VALUE_GET_TAG(e_) == JS_TAG_UNINITIALIZED, 0)) { %se_ = JS_UNDEFINED; }\n"
                                  "          } else if (__builtin_expect(!q2_elem_hit_lz(%sv%d, %sv%d, &e_, 1), 0)) {\n"
                                  /* a string key names a property of a plain object through its shape (a per-site cache of the slot found), with no code run; a
                                     key or receiver the cache does not serve leaves */
                                  "            static Q2KC kc_[Q2_KC_N]; static int32_t sk_ = -1;\n"
                                  "            %sif (__builtin_expect(!q2_kc_read(ctx, %sv%d, %sv%d, kc_, &e_), 0) && !q2_priv_read(ctx, %sv%d, %sv%d, &sk_, &e_) && !q2_key_plain(ctx, %sv%d, %sv%d, &e_)) goto %s;\n"
                                  "          }\n"
                                  "          %sv%d = e_; }\n",
                               I->pfx, u0, once_, I->pfx, u0, I->pfx, u1, I->pfx, u1, I->pfx, u1, ab1_, I->pfx, u0, I->pfx, u1, ab2_, I->pfx, u0, I->pfx, u1, I->pfx, u0, I->pfx, u1, I->pfx, u0, I->pfx, u1, xl, I->pfx, dv);
          break;
        }
#include "region_ops_arith.inc"
#include "region_ops_call.inc"
        case ROP_get_global: {
          /* the receiver of a `.F` read, which the get_field case folds; or the callee of a construct, whose function the region learned at entry */
          int j2, need_val = 0, usepc = -1;
          char usern[48] = "";
          Q2ValueId tv_[9];
          int ntv_ = 0, ti_;
          /* the region never loads a global's value: it is read as the receiver of a `.F` field (folded), or it is the constructor of a construct. Any other use needs the value, which is
             only possible where the profile never went (an exit); elsewhere the region is refused */
          /* A store to a binding (or a fallback) gives the registers it keeps new versions, each the register's value before it: the global's value read into a register that
             such an instruction then keeps reaches its later users under the new version's name, so those versions stand for the value too */
          if (dv >= 0) {
            int more = 1, ij;
            tv_[ntv_++] = (Q2ValueId)dv;
            while (more) {
              more = 0;
              for (ij = 0; ij < fn->ninsns && ntv_ < 9; ij++) {
                const Q2Insn *ci = &fn->insns[ij];
                int d_, t_;
                for (d_ = 0; d_ < ci->nredef && ntv_ < 9; d_++) {
                  int have = 0, known = 0;
                  for (t_ = 0; t_ < ntv_; t_++) {
                    if (tv_[t_] == ci->redef_val[d_]) have = 1;
                    if (ci->redef_reg[d_] == fn->values[tv_[t_]].reg && fn->values[tv_[t_]].insn < ij) known = 1;
                  }
                  if (known && !have) { tv_[ntv_++] = ci->redef_val[d_]; more = 1; }
                }
              }
            }
          }
          for (j2 = 0; dv >= 0 && j2 < fn->ninsns; j2++) {
            const Q2Insn *cj = &fn->insns[j2];
            int uk;
            if (cj->rop == ROP_move || cj->rop == ROP_move_s || cj->rop == ROP_move_xfer) continue;
            for (uk = 0; uk < cj->nuse; uk++) {
              { int hit_ = 0; for (ti_ = 0; ti_ < ntv_; ti_++) if (rg_base(fn, cj->use[uk]) == (int)tv_[ti_]) hit_ = 1; if (!hit_) continue; }
              switch (cj->rop) {
                case ROP_construct: case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own:
                case ROP_get_field_chain: case ROP_get_field_chain_own: break;
                case ROP_call_method: if (!rg_trust_on() && uk == 1 && rg_base(fn, cj->use[0]) != dv) break; /* the receiver of a method call: the callee must not read `this` (checked where it is expanded); TRUST loads it */
                  need_val = 1; e_rop_name((uint16_t)cj->rop, usern, sizeof(usern)); usepc = cj->pc; break;
                default: need_val = 1; e_rop_name((uint16_t)cj->rop, usern, sizeof(usern)); usepc = cj->pc;
              }
            }
            for (uk = 0; uk < cj->win_n && cj->win_val != NULL; uk++) { int hit_ = 0; for (ti_ = 0; ti_ < ntv_; ti_++) if (rg_base(fn, cj->win_val[uk]) == (int)tv_[ti_]) hit_ = 1; if (hit_) { need_val = 1; snprintf(usern, sizeof(usern), "an argument of pc %d", cj->pc); usepc = cj->pc; } }
          }
          /* the value passed on a block edge (a loop-carried or joined variable: `var p = head`) is a use too: the parameter it becomes is read by whatever follows */
          for (j2 = 0; dv >= 0 && !need_val && getenv("QJS_AOT_REGION_NOEDGEUSE") == NULL && j2 < fn->nblocks; j2++) {   /* (the env var brings the old scan back, for the test of this case) */
            const Q2Block *B2 = &fn->blocks[j2];
            int s2, k2;
            if (fn->rpo_pos != NULL && fn->rpo_pos[j2] < 0) continue;
            for (s2 = 0; s2 < B2->nsucc; s2++)
              for (k2 = 0; k2 < B2->nedge_args[s2]; k2++)
                { int hit_ = 0; for (ti_ = 0; ti_ < ntv_; ti_++) if (rg_base(fn, B2->edge_arg[s2][k2]) == (int)tv_[ti_]) hit_ = 1; if (hit_) { need_val = 1; snprintf(usern, sizeof(usern), "a value passed on an edge of block %d", j2); usepc = in->pc; } }
          }
          if (need_val) {
            /* the value is read from the binding every time (also without TRUST) (a global such as `planner` changes between runs; nothing is assumed about it beyond what the
               dispatch on it checks): the binding's own data value, borrowed, or an exit when it is not one */
            char gn_[40];
            int q_;
            if (!rg_atom(in, gn_, sizeof(gn_))) return rg_fail(c, "pc %d: global name", in->pc);
            /* a load the profile never ran is an exit: as a constant of the init it would keep the region from starting in a host that does not have the global
               (`alert` on an error path) */
            if (rg_cold(I, in) && getenv("QJS_AOT_REGION_NOCOLDGCONST") == NULL) {
              if (c->emit) fprintf(o, "        goto %s; /* get_global: never executed in the profile */\n", xl);
              break;
            }
            {
              /* a global the bundle writes at most once (a declaration, or the engine's binding): its value is the constant the init bound, which a
                 fact on the binding keeps true while the word holds */
              char pg_[4][40];
              int pn_ = 0, qc_;
              if (getenv("QJS_AOT_REGION_NOGCONST") == NULL && rg_cpath(fn, dv, pg_, &pn_) && pn_ == 1 && (qc_ = rg_cp_add(c, pg_, 1)) >= 0) {
                char cpt_[64];
                if (c->emit) { fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, rg_cp_text(c, qc_, cpt_, sizeof(cpt_))); snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); }   /* a constant: the same on every pass */
                need_val = 0;
                break;
              }
            }
            q_ = rg_gv_add(c, gn_);
            if (q_ < 0) return rg_fail(c, "pc %d: too many globals read as values", in->pc);
            if (c->emit) {
              char gs_[24];
              if (rg_gslot(c, I, q_, 0, gs_, sizeof(gs_))) fprintf(o, "        %sv%d = *%s;\n        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n", I->pfx, dv, gs_, I->pfx, dv, xl);
              else fprintf(o, "        %sv%d = Q2_GSITE_GET(ctx, rgga_%s[%d]);\n        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n", I->pfx, dv, c->hex, q_, I->pfx, dv, xl);
            }
            need_val = 0;
          }
          if (need_val) {
            if (rg_cold(I, in)) {
              if (c->emit) fprintf(o, "        goto %s; /* get_global: never executed in the profile */\n", xl);
              break;
            }
            return rg_fail(c, "pc %d: a global's value is used as a value by %s at pc %d (the region reads globals only as `G.F` or as a constructor; the profile executed this load)", in->pc, usern, usepc);
          }
          /* a construct the profile never ran, reading this global, is an exit that spills the callee register: a value the region never made would be handed to the generic body as
             the callee. The load is then the cold point itself (the exit resumes at the load). */
          if (dv >= 0 && rg_cold(I, in) && getenv("QJS_AOT_REGION_NOCOLDGLOBAL") == NULL) {   /* (the env var brings the old behaviour back, for the knock-out of this case) */
            int ncold_ = 0, nhot_ = 0;
            for (j2 = 0; j2 < fn->ninsns; j2++) {
              const Q2Insn *cj = &fn->insns[j2];
              if (cj->rop == ROP_construct && cj->nuse >= 1 && rg_base(fn, cj->use[0]) == dv) { if (rg_cold(I, cj)) ncold_++; else nhot_++; }
            }
            if (ncold_ > 0 && nhot_ == 0) {
              if (c->emit) fprintf(o, "        goto %s; /* get_global: its construct was never executed in the profile */\n", xl);
              break;
            }
          }
          /* the callee of a construct made out of line: the call takes the value read here, and so does the frame of every exit before the call */
          if (c->emit && dv >= 0) {
            int ool_ = 0;
            for (j2 = 0; j2 < fn->ninsns && !ool_; j2++) {
              const Q2Insn *cj = &fn->insns[j2];
              int kj;
              if (cj->rop != ROP_construct || cj->nuse < 1 || rg_base(fn, cj->use[0]) != dv || rg_cold(I, cj)) continue;
              kj = rg_cons(c, I->id, cj->pc);
              if (kj >= 0 && c->cons[kj].kind == 2) ool_ = 1;
            }
            if (ool_) {
              char gn_[40], gs_[24];
              int q_ = rg_atom(in, gn_, sizeof(gn_)) ? rg_gv_add(c, gn_) : -1;
              if (q_ < 0) return rg_fail(c, "pc %d: the constructor of an out-of-line construct is not read as a value", in->pc);
              if (rg_gslot(c, I, q_, 0, gs_, sizeof(gs_))) fprintf(o, "        %sv%d = *%s;\n", I->pfx, dv, gs_);
              else fprintf(o, "        %sv%d = Q2_GSITE_GET(ctx, rgga_%s[%d]);\n", I->pfx, dv, c->hex, q_);
              fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n", I->pfx, dv, xl);
              break;
            }
          }
          for (j2 = 0; dv >= 0 && j2 < fn->ninsns; j2++) {
            const Q2Insn *cj = &fn->insns[j2];
            if (cj->rop == ROP_construct && cj->nuse >= 1 && rg_base(fn, cj->use[0]) == dv && !rg_cold(I, cj)) {
              int kj = rg_cons(c, I->id, cj->pc);
              if (kj < 0) return rg_fail(c, "pc %d: too many constructs", cj->pc);
              if (c->emit && c->cons[kj].kind != 2) fprintf(o, "        %sv%d = rgc_f_%s_%d;\n", I->pfx, dv, c->hex, kj);   /* kind 2: a native construct (region_fn_native.inc) reads the global itself */
              break;
            }
          }
          /* the receiver of a global constant `G.F`: the object G names, from the facts' table (an exit that resumes at the read, or after it, needs the register) */
          if (dv >= 0 && rg_trust_on()) {
            char gn_[40];
            int gl_, uses_ = 0, ui_;
            /* the global is the holder of a function a call reads as `G.F.call(...)` (or of constants G.F): its object comes from the facts' table, a field is then an ordinary read */
            for (ui_ = 0; ui_ < fn->ninsns && !uses_; ui_++) {
              const Q2Insn *cu = &fn->insns[ui_];
              if ((cu->rop == ROP_get_field || cu->rop == ROP_get_field_own || cu->rop == ROP_get_field_chain || cu->rop == ROP_get_field_chain_own) && cu->nuse >= 1 && cu->ndef >= 1 &&
                  rg_base(fn, cu->use[0]) == dv && rg_is_thru_recv(fn, rg_base(fn, cu->def[0]))) uses_ = 1;
            }
            if (uses_ && rg_atom(in, gn_, sizeof(gn_)) && qjs_aot_bundle_global_writes(gn_) == 1) {
              /* TRUST: a global written once is a constant path of one link */
              char pg_[4][40];
              int qg_;
              snprintf(pg_[0], 40, "%s", gn_);
              qg_ = rg_cp_add(c, pg_, 1);
              if (qg_ < 0) return rg_fail(c, "pc %d: too many constant paths", in->pc);
              if (c->emit) { char cpt_[64]; fprintf(o, "        %sv%d = %s;\n", I->pfx, dv, rg_cp_text(c, qg_, cpt_, sizeof(cpt_)));  snprintf(tmp_, sizeof(tmp_), "%sv%d", I->pfx, dv); rg_inv_add(c, tmp_); }
            } else if (uses_ && rg_atom(in, gn_, sizeof(gn_))) {
              for (gl_ = 0; gl_ < c->ngl; gl_++) if (strcmp(c->gl[gl_].g, gn_) == 0 && c->gl[gl_].f[0] == 0) break;
              if (gl_ == c->ngl) {
                if (c->emit) return rg_fail(c, "pc %d: a global the first pass did not see", in->pc);
                if (c->ngl >= RG_MAXK) return rg_fail(c, "too many global constants");
                snprintf(c->gl[c->ngl].g, 40, "%s", gn_);
                c->gl[c->ngl].f[0] = 0;
                c->ngl++;
              }
              if (c->emit) fprintf(o, "        %sv%d = E_SEL(rgk_ok_%s, rgkh_%s[%d], JS_UNDEFINED);\n", I->pfx, dv, c->hex, c->hex, gl_);
            }
          }
          break;
        }
        case ROP_construct: {
          /* `new F(args)` for a global F: the object is made by the engine's allocation (no code runs), owned by the region, and F's body is expanded in place on it */
          const Q2Insn *cd = NULL;
          const JSAotGenFunc *tg1[2];
          char gn[48], rel_[96];
          int ki, nt1, bv, held_;
          RCons *K;
          RInst *J;
          if (rg_cold(I, in)) {
            if (c->emit) fprintf(o, "        goto %s; /* construct: never executed in the profile */\n", xl);
            break;
          }
          if (dv < 0 || in->nuse < 2) return rg_fail(c, "pc %d: a construct of a shape the region does not know", in->pc);
          if (!rg_trust_on()) return rg_fail(c, "pc %d: construct needs the facts word (QJS_AOT_REGION_TRUST=0 turned TRUST off)", in->pc);
          {
            /* `super(args)` of a derived constructor expanded on the object being constructed: the parent constructor builds that same object (the allocation was made for new.target, whose
               prototype it has), and the construct's value is the object. The parent is the prototype of the constructor function, found at init behind a fact. */
            int cb_ = rg_base(fn, in->use[0]), nb_ = rg_base(fn, in->use[1]);
            const Q2Insn *cdf_ = cb_ >= 0 && cb_ < fn->nvalues && fn->values[cb_].insn >= 0 ? &fn->insns[fn->values[cb_].insn] : NULL;
            const Q2Insn *ndf_ = nb_ >= 0 && nb_ < fn->nvalues && fn->values[nb_].insn >= 0 ? &fn->insns[fn->values[nb_].insn] : NULL;
            if (cdf_ != NULL && cdf_->rop == ROP_get_super) {
              const JSAotGenFunc *ts_[2];
              int nts_, sid_, ci2_, kk2_;
              RInst *J2;
              if (!I->dctor || !I->fresh || I->cons <= 0)
                return rg_fail(c, "pc %d: super(...) outside a derived constructor expanded on the object it builds [dctor %d fresh %d cons %d ndf %d rop %d kind %d nuse %d cb %d nb %d reg0 %d reg1 %d pc %d]", in->pc, I->dctor, I->fresh, I->cons, ndf_ != NULL, ndf_ ? (int)ndf_->rop : -1, ndf_ && ndf_->narg >= 2 ? (int)ndf_->arg[1].val : -1, in->nuse, cb_, nb_, in->nuse > 0 ? fn->values[in->use[0]].reg : -1, in->nuse > 1 ? fn->values[in->use[1]].reg : -1, ndf_ ? ndf_->pc : -1);
              nts_ = qjs_aot_bundle_targets(I->g, in->pc, ts_, 2);
              if (nts_ != 1 || rg_noinl(ts_[0])) return rg_fail(c, "pc %d: super(...) with %d targets", in->pc, nts_);
              sid_ = rg_sup_add(c, I, "", 1, ts_[0]->digest);
              if (sid_ < 0) return rg_fail(c, "pc %d: super(...) in a constructor the init does not hold (%s)", in->pc, I->co);
              if (in->win_n > 8 || dv < 0 || fn->values[dv].reg < 0) return rg_fail(c, "pc %d: super(...) with %d arguments", in->pc, in->win_n);
              ci2_ = c->nin++;
              J2 = rg_newinst(c, ci2_);
              if (!c->emit || J2->g == NULL) {
                memset(J2, 0, sizeof(*J2));
                if (q2_build(ts_[0], &J2->q) < 0 || !J2->q.ok) { q2_free(&J2->q); J2->g = NULL; return rg_fail(c, "pc %d: the parent constructor's IR does not build", in->pc); }
                if (rg_root_packed_elems(&J2->q)) { q2_free(&J2->q); J2->g = NULL; return rg_fail(c, "pc %d: the parent constructor has an element site on packed storage", in->pc); }
                J2->g = ts_[0];
                if (ts_[0]->light_var_count > 0 && !rg_wrapper(&J2->q, ts_[0], &(RWrap){0})) rg_vslot_prep(J2, 1);
              }
              if ((J2->g->light_var_count > 0 && !J2->nvar_) || J2->g->ctl_count != 0 || J2->g->func_kind != 0) return rg_fail(c, "pc %d: the parent constructor has a variable area or control records", in->pc);
              if (!rg_ctor_noreturn(&J2->q)) return rg_fail(c, "pc %d: the parent constructor returns a value", in->pc);
              J2->id = ci2_;
              J2->cls1 = I->cls1;
              J2->depth = I->depth + 1;
              snprintf(J2->pfx, sizeof(J2->pfx), "r%d_", ci2_);
              snprintf(J2->self, sizeof(J2->self), "%s", I->self);
              J2->nargs = in->win_n;
              for (kk2_ = 0; kk2_ < J2->nargs; kk2_++) snprintf(J2->arg[kk2_], sizeof(J2->arg[0]), "%sv%u", I->pfx, (unsigned)in->win_val[kk2_]);
              J2->owner_g = -1;
              J2->owner_t = 0;
              J2->key = I->key * 1000003ull + (uint64_t)in->pc * 131u + 1u;
              J2->par = ii;
              J2->par_call_pc = in->pc;
              J2->par_read_pc = in->pc;
              J2->par_pc_after = in->next;
              J2->par_dst = fn->values[dv].reg;
              J2->par_dv = dv;
              J2->par_kind = 1;
              J2->par_cons = I->cons - 1;
              snprintf(J2->co, sizeof(J2->co), "rg_su_%s_%d", c->hex, sid_);
              J2->fresh = 1;
              J2->cons = I->cons;
              J2->ploop = I->ploop || I->curloop;
              if (J2->depth > 14) return rg_fail(c, "inlining deeper than 14 (the exit chain holds 16 frames)");
              if (rg_has_loop(&J2->q)) return rg_fail(c, "pc %d: the parent constructor has a loop", in->pc);
              if (!c->emit && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: inline root %.8s inst %d callee %s line %d values %d pc %d super construct\n", c->hex, ci2_, J2->g->name, J2->g->line, J2->q.nvalues, in->pc);
              if (c->emit) fprintf(o, "        %sv%d = %s;   /* super(...): the object being constructed */\n", I->pfx, dv, I->self);
              if (!rg_walk_inst(c, ci2_, rootcur, root)) return 0;
              break;
            }
          }
          /* in a loop the site's object is replaced (the previous one released) when it runs again: safe only if nothing borrowed from it can still be live then */
          /* in a loop the site's slot is overwritten when it runs again; an object that can still be live then (carried over a back edge) is parked in the
             region's owned list instead of released, so it stays alive to the region's end */
          held_ = (I->ploop || I->curloop) && (getenv("QJS_AOT_REGION_PARKALL") != NULL || rg_carried_up(c, ii, dv));
          if (held_) rg_note_park(c, ii);
          snprintf(rel_, sizeof(rel_), held_ ? "rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, rn_%d)" : "JS_FreeValue(ctx, rn_%d)", rg_cons(c, I->id, in->pc));
          bv = rg_base(fn, in->use[0]);
          if (bv != rg_base(fn, in->use[1])) return rg_fail(c, "pc %d: new.target is not the constructor", in->pc);
          if (bv >= 0 && bv < fn->nvalues && fn->values[bv].insn >= 0) cd = &fn->insns[fn->values[bv].insn];
          ki = rg_cons(c, I->id, in->pc);
          if (ki < 0) return rg_fail(c, "pc %d: too many constructs", in->pc);
          K = &c->cons[ki];
          K->npath = 0;
          if (cd != NULL && cd->rop == ROP_get_global && rg_atom(cd, gn, sizeof(gn))) {
            K->npath = 1;
            snprintf(K->path[0], 40, "%s", gn);
          } else if (cd != NULL && cd->rop == ROP_get_var_ref && cd->narg >= 2 && getenv("QJS_AOT_REGION_NOCELLCTOR") == NULL && rg_trust_on() &&
                     (int)cd->arg[1].val >= 0 && (int)cd->arg[1].val < I->g->closure_count && I->g->closure_name != NULL && I->g->closure_const != NULL &&
                     I->g->closure_name[(int)cd->arg[1].val][0] != 0 && I->g->closure_name[(int)cd->arg[1].val][0] != '<') {
            /* `new C(..)` where C is a closure cell: const cells bind against the global of the same name; non-const cells (module-local `var`) bind lazily
               from the cell value on first construct and are checked against that exact object on every construct */
            int is_const_ = I->g->closure_const[(int)cd->arg[1].val];
            /* a const of an enclosing function is no global: its cell's value is learned as a non-const cell's is */
            if (is_const_ && getenv("QJS_AOT_REGION_NOCONSTCELL") == NULL && (qjs_aot_bundle_targets(I->g, in->pc, tg1, 2) != 1 || !qjs_aot_bundle_global_defined(I->g->closure_name[(int)cd->arg[1].val]))) is_const_ = 0;
            int ki_ = rg_cons(c, I->id, in->pc);
            K->npath = 1;
            if (!is_const_) K->varcell = 1;
            snprintf(gn, sizeof(gn), "%s", I->g->closure_name[(int)cd->arg[1].val]);
            snprintf(K->path[0], 40, "%s", gn);
            if (c->emit && K->kind != 2 && !K->rslot) {
              if (!is_const_)
                fprintf(o, "        if (__builtin_expect(!rgc_ok_%s_%d, 0) && !rg_clearn_%s_%d(ctx, %sv%d)) goto %s;\n", c->hex, ki_, c->hex, ki_, I->pfx, bv, xl);
              fprintf(o, "        if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_OBJECT || JS_VALUE_GET_PTR(%sv%d) != JS_VALUE_GET_PTR(rgc_f_%s_%d), 0)) goto %s;   /* the cell holds another class than %s */\n",
                      I->pfx, bv, I->pfx, bv, c->hex, ki_, xl, gn);
            }
          } else if (cd != NULL && getenv("QJS_AOT_REGION_NOCTORPATH") == NULL && rg_trust_on() && rg_cpath(fn, bv, K->path, &K->npath) && K->npath >= 2) {
            /* TRUST: the constructor is a constant path (`new NS.Vec(..)`): the class is the function OBJECT the path holds when the region learns, every link watched */
            snprintf(gn, sizeof(gn), "%s", K->path[K->npath - 1]);
          } else {
            if (getenv("QJS_AOT_REGION_WHY") && cd != NULL) { int sl_ = cd->narg >= 2 ? (int)cd->arg[1].val : -1; fprintf(stderr, "why: ctor def rop=%d slot=%d closure_count=%d name=%s const=%d trust=%d\n", (int)cd->rop, sl_, I->g->closure_count, I->g->closure_name && sl_ >= 0 && sl_ < I->g->closure_count ? I->g->closure_name[sl_] : "-", I->g->closure_const && sl_ >= 0 && sl_ < I->g->closure_count ? I->g->closure_const[sl_] : -1, rg_trust_on()); }
            return rg_fail(c, "pc %d: the constructor is not a global or a constant path", in->pc);
          }
          snprintf(K->gname, sizeof(K->gname), "%s", gn);
          if (strcmp(gn, "Array") == 0 && K->npath == 1) {
            if (in->win_n > 1 || (in->win_n == 1 && getenv("QJS_AOT_REGION_NOARRLEN") != NULL)) return rg_fail(c, "pc %d: new Array(args)", in->pc);
            K->kind = 1;
            if (in->win_n == 1) {
              if (!c->emit) K->alen = rg_small_const(fn, (int)in->win_val[0], RG_LONE_MAX);
              if (c->emit && K->stack && K->lone) {
                /* the array never leaves the region and holds numbers only: it is made in the region's frame, with room for its length */
                RStr rl_ = {0};
                rg_sk_release_text(c, ki, &rl_);
                fprintf(o, "        %s{ JSValue t_ = qjs_aot_stack_array_init(ctx, skb_%d, sizeof skb_%d, %d);\n          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n"
                           "          *q2_slotp(t_, 0) = JS_MKVAL(JS_TAG_INT, %d); sk_%d = 1; rn_%d = t_; %sv%d = t_; }\n",
                        rl_.p ? rl_.p : "", ki, ki, K->alen, xl, K->alen, ki, ki, I->pfx, dv);
                free(rl_.p);
                break;
              }
              /* `new Array(n)`: an array of that length, or of that one element; a length the constructor refuses, or no memory, leaves and the generic body throws */
              if (c->emit) fprintf(o, "        { JSValue t_ = q2_new_array_n(ctx, %sv%d); if (__builtin_expect(JS_VALUE_GET_TAG(t_) != JS_TAG_OBJECT, 0)) goto %s; %s; rn_%d = t_; %sv%d = t_; }\n",
                                   I->pfx, (int)in->win_val[0], xl, rel_, ki, I->pfx, dv);
              break;
            }
            /* a collection's backing array: its first elements in the object itself (most hold a few) */
            if (c->emit && K->stack) {
              /* this Array lives in the region's frame, inside its object's pair (never reallocated: a push past its room is the region's exit) */
              fprintf(o, "        { JSValue t_ = qjs_aot_stack_array_init(ctx, skb_%d, sizeof skb_%d, %d);\n          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n          sk_%d = 1; rn_%d = t_; %sv%d = t_; }\n",
                      ki, ki, getenv("QJS_AOT_REGION_SKCAP") ? atoi(getenv("QJS_AOT_REGION_SKCAP")) : 16, xl, ki, ki, I->pfx, dv);
              break;
            }
            if (c->emit) fprintf(o, "        { JSValue t_ = %s; if (__builtin_expect(JS_IsException(t_), 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; } %s; rn_%d = t_; %sv%d = t_; }\n",
                                 (snprintf(tmp_, sizeof(tmp_), "qjs_aot_new_array_inline(ctx, %d)", getenv("QJS_AOT_REGION_ARRINL") ? atoi(getenv("QJS_AOT_REGION_ARRINL")) : 4), getenv("QJS_AOT_REGION_NOARRINL") ? "JS_NewArray(ctx)" : tmp_), xl, rel_, ki, I->pfx, dv);
            break;
          }
          nt1 = qjs_aot_bundle_targets(I->g, in->pc, tg1, 2);
          if (nt1 != 1 && K->varcell && getenv("QJS_AOT_REGION_NOPROFCTOR") == NULL) {
            /* the analysis does not resolve the cell: the one function the profile saw constructed here. The learner takes the cell's value only when it is a function of
               that digest, and every construct compares the cell with the function learned */
            char pc_[4][33];
            int pk_[4], pn_ = 0;
            unsigned long long ph_[4];
            if (qjs_aot_prof_callees(I->g->digest, in->next, &pn_, pc_, pk_, ph_) && pn_ == 1 && pk_[0] == 1 && qjs_aot_unit_has(pc_[0]) && (tg1[0] = qjs_aot_unit_func(pc_[0])) != NULL) nt1 = 1;
          }
          if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: construct pc %d path %d targets %d\n", in->pc, K->npath, nt1);
          if (nt1 == 1 && rg_noinl(tg1[0])) nt1 = 0;
          if (nt1 == 1 && rg_cut_has(rg_fncut_key(tg1[0])) && getenv("QJS_AOT_REGION_NOCTORCUT") == NULL) nt1 = 0;   /* a constructor whose expansion refused the region runs out of line */
          if (nt1 == 1 && rg_ctor_many_fields(tg1[0])) nt1 = 0;   /* more fields than a constructed object of the region holds: the constructor runs out of line */
          if (nt1 == 1 && getenv("QJS_AOT_REGION_FALLBACK") != NULL && (tg1[0]->light_var_count > 0 || tg1[0]->ctl_count != 0 || tg1[0]->func_kind != 0)) {
            /* a constructor with a variable area (a derived class's `this`) that is not the forwarding wrapper runs out of line */
            Q2Func wq_ = {0};
            RWrap ww_;
            int wok_ = rg_trust_on() && tg1[0]->light_var_count > 0 && q2_build(tg1[0], &wq_) >= 0 && wq_.ok && rg_wrapper(&wq_, tg1[0], &ww_);
            q2_free(&wq_);
            if (!wok_) nt1 = 0;
          }
          if (nt1 != 1) { if (!rg_native_construct(c, ii, in, gn, cd != NULL && (cd->rop == ROP_get_var_ref || cd->rop == ROP_get_global) ? bv : K->npath >= 2 ? -2 : -1, dv, xl)) return 0; break; }   /* M5: a generic construct out of line (region_fn_native.inc) */
          K->kind = 0;
          K->tg = tg1[0];
          {
            int ci, kk;
            ci = c->nin++;
            J = rg_newinst(c, ci);
            if (!c->emit || J->g == NULL) {
              memset(J, 0, sizeof(*J));
              if (q2_build(tg1[0], &J->q) < 0 || !J->q.ok) { q2_free(&J->q); J->g = NULL; return rg_fail(c, "pc %d: the constructor's IR does not build", in->pc); }
              if (rg_root_packed_elems(&J->q)) { q2_free(&J->q); J->g = NULL; return rg_fail(c, "pc %d: the constructor has an element site on packed storage", in->pc); }
              J->g = tg1[0];
              if (tg1[0]->light_var_count > 0 && !rg_wrapper(&J->q, tg1[0], &(RWrap){0})) rg_vslot_prep(J, 1);
            }
            if (in->win_n > 8) return rg_fail(c, "pc %d: a construct with more than 8 arguments", in->pc);
            { RWrap w_; J->wrap = 0;
              if (J->g->light_var_count > 0 && rg_trust_on() && rg_wrapper(&J->q, J->g, &w_)) { J->wrap = 1; J->nvar_ = 1; J->vt_slot_ = 1; J->vu_slot_ = 2; J->wr_uninit_pc = w_.uninit_pc; J->wr_put_pc = w_.put_pc; J->wr_read_pc = w_.read_pc; snprintf(J->wr_method, sizeof(J->wr_method), "%s", w_.method); }
              else if ((J->g->light_var_count > 0 && !J->nvar_) || J->g->ctl_count != 0 || J->g->func_kind != 0) { return rg_fail(c, "pc %d: the constructor has a variable area or control records", in->pc); } }
            if ((int32_t)dv < 0 || (int32_t)dv >= fn->nvalues || fn->values[dv].reg < 0) return rg_fail(c, "pc %d: the construct's result has no register", in->pc);
            if (!rg_ctor_noreturn(&J->q)) return rg_fail(c, "pc %d: the constructor of %s returns a value", in->pc, gn);
            K->seen = 0;
            K->esc = 0;
            K->nrbs = 0;
            J->id = ci;
            J->cls1 = 0;
            J->depth = I->depth + 1;
            snprintf(J->pfx, sizeof(J->pfx), "r%d_", ci);
            snprintf(J->self, sizeof(J->self), "rn_%d", ki);
            J->nargs = in->win_n > 8 ? 8 : in->win_n;
            for (kk = 0; kk < J->nargs; kk++) snprintf(J->arg[kk], sizeof(J->arg[0]), "%sv%u", I->pfx, (unsigned)in->win_val[kk]);
            J->owner_g = -1;
            J->owner_t = 0;
            J->par = ii;
            J->par_call_pc = in->pc;
            J->par_read_pc = xpc;
            J->par_pc_after = in->next;
            J->par_dst = fn->values[dv].reg;
            J->par_dv = dv;
            J->par_kind = 1;
            J->par_cons = ki;
            snprintf(J->co, sizeof(J->co), "(JSObject *)JS_VALUE_GET_PTR(rgc_f_%s_%d)", c->hex, ki);
            J->fresh = 1;
            J->cons = ki + 1;
            J->ploop = 0;
            if (J->depth > 14) return rg_fail(c, "inlining deeper than 14 (the exit chain holds 16 frames)");
            if (!c->emit && getenv("QJS_AOT_REGION_WHY")) {
              /* one line per expanded construct: the constructor's digest prefix, its source line, and the values it adds */
              char dh_[9];
              int q_;
              for (q_ = 0; q_ < 4; q_++) snprintf(dh_ + q_ * 2, 3, "%02x", J->g->digest[q_]);
              fprintf(stderr, "why: inline root %.8s inst %d callee %s line %d values %d pc %d construct\n",
                      c->hex, ci, dh_, J->g->line, J->q.nvalues, in->pc);
            }
            if (!c->emit) K->site = rg_trust_on() ? (qjs_aot_bundle_alloc_site(I->g, in->pc) > 0 || getenv("QJS_AOT_REGION_NOLATESITE") != NULL || getenv("QJS_AOT_REGION_NOCAP") != NULL ? qjs_aot_bundle_alloc_site(I->g, in->pc) : qjs_aot_bundle_alloc_site_late(I->g, in->pc)) : -1;
            if (J->wrap) {
              /* the forwarded call dispatches on the class of the object being built: the construct's own allocation site */
              int ws_ = K->site > 0 ? K->site : (rg_trust_on() ? qjs_aot_bundle_alloc_site_any(I->g, in->pc) : 0);   /* a class that gains fields later has no single shape but its construct site still has its class */
              if (ws_ <= 0) return rg_fail(c, "pc %d: the forwarding constructor's object has no allocation site", in->pc);
              J->cls1 = ws_ + 1;
              if (getenv("QJS_AOT_REGION_FWDONESITE") != NULL) {
                /* vkit knock: the old rule, one forwarded construct site per region (the constructor digest is shared by every class) */
                int k_;
                for (k_ = 0; k_ < c->ncons; k_++) if (k_ != ki && c->cons[k_].fwd) return rg_fail(c, "pc %d: the forwarding constructor already builds an object at another construct site (FWDONESITE)", in->pc);
              }
              K->fwd = 1;
            }
            if (c->emit && held_) fprintf(o, "        if (__builtin_expect(rgon_ >= RG_OWNCAP, 0)) goto %s;   /* the owned list is full: leave before the site, the generic body goes on */\n", xl);
            if (c->emit && getenv("QJS_AOT_FASTSTATS") != NULL) fprintf(o, "        rgn_%s[%d]++;\n", c->hex, ki);
            if (c->emit && K->stack && K->virt && getenv("QJS_AOT_REGION_VFCHECK") == NULL) {
              /* a virtual object has no block until something observes it: its shape word is the one thing the region reads (the guards of the methods it is the receiver of); the fields are locals,
                 and the exits make the block (rg_vmat_) before they migrate it */
              fprintf(o, "        *(void **)((uint8_t *)skb_%d + 8 + QJS_AOT_OFF_JSOBJECT_SHAPE) = rgc_s_%s_%d;\n        vk_%d = 1; vs_%d = 0; rn_%d = SKV_%d;\n", ki, c->hex, ki, ki, ki, ki, ki);
            } else
            if (c->emit && K->stack) {
              /* the object of a stack pair: the previous incarnation (dead: nothing carries it) is released, the block is made again in the class's final shape */
              RStr rt_ = {0};
              rg_sk_release_text(c, ki, &rt_);
              if (K->knock) fprintf(o, "        if (!getenv(\"QJS_AOT_REGION_SRKNOCK\")) goto %s;   /* the knock-out build: only the knocked run makes it a stack object */\n", xl);
              if (rg_img_ok(K)) {
                /* the block is a copy of the image of the class's block (rg_img_build): the shape gains the reference the engine's init would give it */
                fprintf(o, "        { JSValue t_; %s\n          if (__builtin_expect(rg_imgok_%s_%d, 1)) {\n            _Static_assert(RGIMGW_%s_%d * 8 <= sizeof(sks_b[0]), \"the image fits the slot\");\n"
                           "            rg_img_copy(skb_%d, rg_img_%s_%d, RGIMGW_%s_%d);\n            ++*(int *)((uint8_t *)rgc_s_%s_%d - QJS_AOT_RC_BACK);\n            t_ = SKV_%d;\n",
                        rt_.p ? rt_.p : "", c->hex, ki, c->hex, ki, ki, c->hex, ki, c->hex, ki, c->hex, ki, ki);
                if (getenv("QJS_AOT_REGION_IMGCHECK") != NULL)
                  fprintf(o, "            { _Alignas(64) uint64_t chk_[RGIMGW_%s_%d] = {0}; JSValue u_ = qjs_aot_stack_object_init_cap(chk_, sizeof chk_, rgc_s_%s_%d, %uu); unsigned w_;\n"
                             "              for (w_ = 0; w_ < RGIMGW_%s_%d; w_++) {\n                uint64_t a_ = skb_%d[w_], b_ = chk_[w_];\n"
                             "                if (w_ == 1 || w_ == 2) { a_ -= (uintptr_t)skb_%d; b_ -= (uintptr_t)chk_; } else if (w_ == RG_IMGPW) { a_ -= (uintptr_t)skb_%d; b_ -= (uintptr_t)chk_; }\n"
                             "                if (a_ != b_) { fprintf(stderr, \"IMGCHECK cons %d word %%u: image %%llx init %%llx\\n\", w_, (unsigned long long)a_, (unsigned long long)b_); abort(); }\n              }\n"
                             "              qjs_aot_stack_release(ctx, u_, JS_UNDEFINED); }\n",
                          c->hex, ki, c->hex, ki, K->late ? rg_cons_cap(K) : 0u, c->hex, ki, ki, ki, ki, ki);
                fprintf(o, "          } else {\n            t_ = qjs_aot_stack_object_init_cap(skb_%d, sizeof skb_%d, rgc_s_%s_%d, %uu);\n            if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n          }\n          sk_%d = 1; rn_%d = t_; }\n",
                        ki, ki, c->hex, ki, K->late ? rg_cons_cap(K) : 0u, xl, ki, ki);
              } else
              fprintf(o, "        { JSValue t_; %s\n          t_ = qjs_aot_stack_object_init_cap(skb_%d, sizeof skb_%d, rgc_s_%s_%d, %uu);\n          if (__builtin_expect(JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED, 0)) goto %s;\n          sk_%d = 1; rn_%d = t_; }\n",
                      rt_.p ? rt_.p : "", ki, ki, c->hex, ki, K->late ? rg_cons_cap(K) : 0u, xl, ki, ki);
              free(rt_.p);
              if (K->virt) fprintf(o, "        vs_%d = 0; vk_%d = 1;\n", ki, ki);
            } else
            if (c->emit && K->direct)
              /* TRUST, one class shape: the object is made in its final shape (every field undefined) and the constructor's stores fill the slots */
            {
              /* the fields the class's objects gain after the construction walk (stores in the code that fills them) get room in the object, so that their adds are made in place:
                 a property array that has to grow is the engine's to grow, and the add leaves the region */
              /* the room the engine's shape reaches (rg_stack_room) is passed as a constant: the allocation's fill is then unrolled (another room takes the general form) */
              char kr_[24] = "";
              unsigned ccap_ = rg_cons_cap(K), kroom_ = rg_stack_room(K);
              if (ccap_ > kroom_ && ccap_ <= 31u) {
                unsigned r_ = kroom_ ? kroom_ : 2u;
                while (r_ < ccap_) r_ *= 2u;
                if (r_ <= 31u) kroom_ = r_;
              }
              if (getenv("QJS_AOT_NOINLALLOC") == NULL && getenv("QJS_AOT_REGION_NOKROOM") == NULL) snprintf(kr_, sizeof kr_, ", %uu", kroom_);
              fprintf(o, "        { JSValue t_ = %s(ctx, rgc_s_%s_%d, %du%s);\n"
                         "          if (__builtin_expect(JS_IsException(t_), 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; }\n          %s; rn_%d = t_; }\n",
                      getenv("QJS_AOT_NOINLALLOC") != NULL ? "qjs_aot_new_from_shape_cap" : kr_[0] ? "q2_new_from_shape_k" : "q2_new_from_shape_cap", c->hex, ki, ccap_, kr_, xl, rel_, ki);
            }
            else if (c->emit && K->nlead > 0)
              /* made with the leading fields that every path stores (undefined until then), and with room for the others */
              fprintf(o, "        { JSValue t_ = q2_new_from_shape_cap(ctx, rgc_s_%s_%d, %du);\n"
                         "          if (__builtin_expect(JS_IsException(t_), 0)) { JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; }\n          %s; rn_%d = t_; }\n",
                      c->hex, ki, rg_cons_cap(K) > (unsigned)K->nn ? rg_cons_cap(K) : (unsigned)K->nn, xl, rel_, ki);
            else if (c->emit) {
              fprintf(o, "        { JSValue t_; int rc_ = qjs_aot_construct_this_cap(ctx, (JSObject *)JS_VALUE_GET_PTR(rgc_f_%s_%d), &t_, %du);\n"
                         "          if (__builtin_expect(rc_ <= 0, 0)) { if (rc_ < 0) JS_FreeValue(ctx, JS_GetException(ctx)); goto %s; }\n          %s; rn_%d = t_; }\n", c->hex, ki, rg_cons_cap(K), xl, rel_, ki);
            }
            if (c->emit && K->direct && K->pre && getenv("QJS_AOT_REGION_PDNOPREFILL") == NULL && !(K->stack && K->virt && getenv("QJS_AOT_REGION_VFCHECK") == NULL))   /* a virtual object has no block yet: its materialise writes the defaults */
              for (int jp_ = 0; jp_ < K->nn; jp_++)
                if (K->pre & (1u << jp_)) fprintf(o, "        *q2_slotp(rn_%d, %du * QJS_AOT_SIZEOF_JSPROPERTY) = rgc_dv_%s_%d[%d];   /* the prototype's default, until the constructor's store */\n", ki, jp_, c->hex, ki, jp_);
            if (!rg_walk_inst(c, ci, rootcur, root)) return 0;
            if (!c->emit) {
              /* the stores the walk met are the class's field list, in order, and nothing else: the object can be made in its final shape */
              char fn_[40];
              int jn;
              K->direct = K->site > 0 && getenv("QJS_AOT_REGION_NODIRECT") == NULL;
              for (jn = 0; K->direct && jn < K->nn; jn++) if (!qjs_aot_bundle_site_field_name(K->site, jn, fn_, sizeof(fn_)) || strcmp(fn_, K->names[jn]) != 0) K->direct = 0;
              if (K->direct && qjs_aot_bundle_site_field_name(K->site, K->nn, fn_, sizeof(fn_))) K->direct = 0;
              if (!K->direct && getenv("QJS_AOT_REGION_NODIRECT") == NULL && K->nn > 0 && K->site <= 0 && !K->somepath) K->direct = 1;   /* no field list to compare with: every field is stored on every path */
              /* some field is stored on some paths only: the object starts with the fields before it */
              K->nlead = !K->direct && K->site <= 0 && !K->nolead && getenv("QJS_AOT_REGION_NOLEAD") == NULL ? K->lead : 0;
              if (K->esc && !K->direct) return rg_fail(c, "pc %d: the object of new %s is seen while it is built and is not made in its final shape", in->pc, gn);
              /* a field the prototype chain holds a default for: a direct object is made with the default in its slot (the learn binds the value, a fact on the property keeps it), so a read before the
                 store gives the default and the store replaces it; the engine's define over a default is the same as over nothing */
              K->pre = 0;
              if (K->direct && K->site > 0)
                for (jn = 0; jn < K->nn; jn++)
                  if (qjs_aot_bundle_site_proto_field(K->site, K->names[jn])) K->pre |= 1u << jn;
              if (!K->direct)
                for (jn = 0; jn < K->nrbs; jn++) {
                  int ni2;
                  for (ni2 = 0; ni2 < K->nn && strcmp(K->names[ni2], K->rbs[jn]) != 0; ni2++) {}
                  if (ni2 < K->nn) return rg_fail(c, "pc %d: new %s: .%s is read before its store and the object is not made in its final shape", in->pc, gn, K->rbs[jn]);
                }
            }
            if (c->emit && (K->direct || K->nlead > 0) && !K->esc && !K->stack) rg_emit_filled(c, o, ki);   /* a stack object is checked against the claims when (if) it migrates */
            if (c->emit) fprintf(o, "        %sv%d = rn_%d;\n", I->pfx, dv, ki);
          }
          break;
        }
        case ROP_check_brand: {
          /* the brand of a private method on the receiver, by the engine's own test: a receiver without it exits before the check, which then raises the TypeError */
          int d_;
          if (u0 < 0 || u1 < 0) return rg_fail(c, "pc %d: check_brand operands", in->pc);
          if (c->emit && rg_trust_on() && rg_has_brand(c))
            fprintf(o, "        if (__builtin_expect(!rg_brand_%s(ctx, %sv%d, %sv%d), 0)) goto %s;\n", c->hex, I->pfx, u0, I->pfx, u1, xl);
          else if (c->emit) fprintf(o, "        if (__builtin_expect(!qjs_aot_check_brand_hit(ctx, %sv%d, %sv%d), 0)) goto %s;\n", I->pfx, u0, I->pfx, u1, xl);
          for (d_ = 0; d_ < in->nredef; d_++) {
            int reg_ = in->redef_reg[d_];
            if (!c->emit) continue;
            if (I->cur == NULL || reg_ < 0 || reg_ >= 256 || !I->cur[reg_][0]) return rg_fail(c, "pc %d: check_brand redefines a register the region has no value for", in->pc);
            rg_redef_copy(o, I, in, d_, I->cur[reg_]);
          }
          for (d_ = 0; d_ < in->nredef && I->cur != NULL; d_++)
            if (in->redef_reg[d_] >= 0 && in->redef_reg[d_] < 256) snprintf(I->cur[in->redef_reg[d_]], 40, "%sv%u", I->pfx, (unsigned)in->redef_val[d_]);
          break;
        }
        case ROP_put_global: {
          /* TRUST: a store to a global binding by the engine's own store, for a writable data property (anything else exits before it). The binding's old
             value is held to the region's end (the region may borrow from it), and the word is tested after: the binding may be one a fact watches */
          char gn_[40], xo[32];
          int q_;
          if (rg_cold(I, in)) {
            if (rg_cold(I, in)) { if (c->emit) fprintf(o, "        goto %s; /* put_global: never executed in the profile */\n", xl); break; }
            return rg_fail(c, "pc %d: put_global is not in the region subset (and the profile executed it)", in->pc);
          }
          if (u0 < 0 || !rg_atom(in, gn_, sizeof(gn_))) return rg_fail(c, "pc %d: put_global operands", in->pc);
          if (!c->emit) c->opaque = 1;
          q_ = rg_gv_add(c, gn_);
          if (q_ < 0) return rg_fail(c, "pc %d: too many globals", in->pc);
          rg_note_park(c, ii);
          if (c->emit) {
            rg_xlabel(c, rg_xit_x(c, ii, in->next), in->pc, "put-global-facts", xo, sizeof(xo));
            {
              char gs_[24];
              if ((in->narg < 3 || in->arg[2].val == 0) && rg_gslot(c, I, q_, 1, gs_, sizeof(gs_))) {
                fprintf(o, "        { JSValue o_ = *%s; int r_ = 1; q2_dupn(%sv%d); *%s = %sv%d;\n", gs_, I->pfx, u0, gs_, I->pfx, u0);
              } else {
                fprintf(o, "        { JSValue o_; int r_ = Q2_GSITE_PUT(ctx, rgga_%s[%d], %sv%d, %d, &o_);\n", c->hex, q_, I->pfx, u0, in->narg >= 3 ? (int)in->arg[2].val : 0);
                fprintf(o, "          if (__builtin_expect(r_ < 0, 0)) { RG_FREE_OWNED(); return JS_EXCEPTION; }\n");
                fprintf(o, "          if (__builtin_expect(r_ == 0, 0)) goto %s;\n", xl);
              }
            }
            fprintf(o, "          rg_own_put(ctx, &rgo_, &rgon_, &rgoc_, o_);\n");
            if (rg_trust_on()) fprintf(o, "          if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1) || rgon_ >= RG_OWNCAP, 0)) goto %s; }\n", c->hex, xo);
            else fprintf(o, "          if (__builtin_expect(rgon_ >= RG_OWNCAP, 0)) goto %s; }\n", xl);
          }
          {
            /* the IR gives the store new versions of the registers it keeps (a store to a binding changes none of them): each is the register's value before it */
            int d_;
            for (d_ = 0; d_ < in->nredef; d_++) {
              int reg_ = in->redef_reg[d_];
              if (!c->emit) continue;
              if (I->cur == NULL || reg_ < 0 || reg_ >= 256 || !I->cur[reg_][0]) return rg_fail(c, "pc %d: put_global redefines a register the region has no value for", in->pc);
              if (c->emit) rg_redef_copy(o, I, in, d_, I->cur[reg_]);
            }
            for (d_ = 0; d_ < in->nredef && I->cur != NULL; d_++)
              if (in->redef_reg[d_] >= 0 && in->redef_reg[d_] < 256) snprintf(I->cur[in->redef_reg[d_]], 40, "%sv%u", I->pfx, (unsigned)in->redef_val[d_]);
          }
          break;
        }
        case ROP_return:
          if (u0 < 0) return rg_fail(c, "pc %d: return", in->pc);
          if (c->emit) {
            if (is_root) {
              int ka;
              for (ka = 0; ka < c->ncons; ka++) if (c->cons[ka].stack && c->cons[ka].accum) {
                /* the accumulator the root returns moves to the heap here */
                char mg_[1400];
                rg_mig_stmt(c, ka, mg_, sizeof(mg_));
                if (rg_retslot_on()) {
                  /* a caller that gave a shell (aot_nr_) gets the object in it: the shell takes the fields, the stack child goes to the heap alone; any refusal moves the object to the heap */
                  const RCons *Ka = &c->cons[ka];
                  fprintf(o, "        if (sk_%d && JS_VALUE_GET_PTR(%sv%d) == JS_VALUE_GET_PTR(SKV_%d)) {\n          if (rs_ != NULL && qjs_aot_slot_fill(ctx, *rs_, SKV_%d, ", ka, I->pfx, u0, ka, ka);
                  if (Ka->chi > 0) fprintf(o, "SKV_%d) > 0) { sk_%d = 0; JSValue rv_ = *rs_;\n", Ka->chi - 1, Ka->chi - 1); else fprintf(o, "JS_UNDEFINED) > 0) { JSValue rv_ = *rs_;\n");
                  rg_free_owned(c, o, "            ");
                  fprintf(o, "            return rv_; }   /* the shell is the caller's block: its reference is not counted */\n          %s\n          %sv%d = sks_m[%d]; } }\n", mg_, I->pfx, u0, c->cons[ka].ss);
                } else
                  fprintf(o, "        if (sk_%d && JS_VALUE_GET_PTR(%sv%d) == JS_VALUE_GET_PTR(SKV_%d)) %s\n          %sv%d = sks_m[%d]; }\n", ka, I->pfx, u0, ka, mg_, I->pfx, u0, c->cons[ka].ss);
              }
            }
            if (is_root) { fprintf(o, "        { JSValue rv_ = %sv%d; q2_dup_p(rv_);\n", I->pfx, u0); rg_free_owned(c, o, "          "); fprintf(o, "          return rv_; } /* every value the region holds is borrowed: the caller gets its own reference */\n"); }
            else if (rg_rty_typed(I)) rg_res_set(o, I, u0);
            else fprintf(o, "        %sres = %sv%d; goto %sdone;\n", I->pfx, I->pfx, u0, I->pfx);
          }
          break;
        case ROP_return_undefined:
          if (c->emit) {
            if (is_root) { fprintf(o, "        {\n"); rg_free_owned(c, o, "          "); fprintf(o, "          return JS_UNDEFINED; }\n"); }
            else fprintf(o, "        %sres = JS_UNDEFINED; goto %sdone;\n", I->pfx, I->pfx);
          }
          break;
#include "region_ops_bit.inc"
#include "region_ops_var.inc"
#include "region_ops_rec.inc"
        default: {
          /* branches */
          if (in->op == Q2_OP_BRANCH || in->op == Q2_OP_BRANCH_CMP) {
            if (k != B->ninsns - 1) return rg_fail(c, "pc %d: a branch inside a block", in->pc);
            if (in->rop == ROP_add_imm_self_branch || in->rop == ROP_add_imm_self_branch_s) return rg_fail(c, "pc %d: add_imm_self_branch is not in the region subset", in->pc);
            if (in->rop == ROP_inc_branch_lt || in->rop == ROP_inc_branch_lt_s) pair_read = 1; /* its result is made by the terminator; an exit before it sees the old counter */
            break;
          }
          {
            char nm[48];
            e_rop_name((uint16_t)in->rop, nm, sizeof(nm));
            if (rg_cold(I, in)) {
              if (c->emit) fprintf(o, "        goto %s; /* %s: never executed in the profile */\n", xl, nm);
              break;
            }
            return rg_fail(c, "pc %d: %s is not in the region subset (and the profile executed it)", in->pc, nm);
          }
        }
      }
      if (ldmask_) rg_ty_wrap_end(c, I, in, o, ldmask_, xl);
    rg_op_done:
      if (c->emit && c->ntab > 0) rg_ta_def(c, I, in);
      if (c->ck_pend && !c->ck_conf) c->ck_epoch++;
      c->ck_pend = 0;
      if (ov_active) { memcpy(I->cur, ovsave, 256 * 40); free(ovsave); }
      /* the current values of this function's registers (the frame state an exit writes) */
      if (I->cur != NULL) {
        int d;
        for (d = 0; d < in->ndef && d < 2 && !pair_read; d++) {
          int reg = fn->values[in->def[d]].reg;
          if (reg >= 0 && reg < 256)
            snprintf(I->cur[reg], 40, "%sv%u", I->pfx, (unsigned)in->def[d]);
        }
      }
      if (c->emit) {
        /* a move that makes the heap object of a stack object: it is migrated here and parked in the owned list (which holds the region's reference), and the result is the heap object */
        int kq, mq;
        for (kq = 0; kq < c->ncons; kq++) {
          const RCons *Kq = &c->cons[kq];
          if (!Kq->stack) continue;
          for (mq = 0; mq < Kq->nmat; mq++) {
            if (Kq->mat[mq][0] != ii || Kq->mat[mq][1] != 1 || Kq->mat[mq][2] != idx) continue;
            /* the moved value is this object only when it is the block itself: several objects can reach one move (a value that is one of two constructs) */
            rg_mig_stmt(c, kq, migs_, sizeof(migs_));
            if (Kq->matacc[mq] > 0) {
              /* the accumulator takes the object's fields (its stack child with them): the result is the accumulator; when it can not (it was moved, or the object does not fit) the object goes to the heap as it would otherwise */
              const RCons *K0 = &c->cons[Kq->matacc[mq] - 1];
              char c0_[24], cq_[24];
              int knock_ = getenv("QJS_AOT_REGION_ACCUMKNOCK") != NULL;   /* a knock-out: a refused assignment is taken as done */
              if (K0->chi > 0) snprintf(c0_, sizeof(c0_), "SKV_%d", K0->chi - 1); else snprintf(c0_, sizeof(c0_), "JS_UNDEFINED");
              if (Kq->chi > 0) snprintf(cq_, sizeof(cq_), "SKV_%d", Kq->chi - 1); else snprintf(cq_, sizeof(cq_), "JS_UNDEFINED");
              fprintf(o, "        if (sk_%d && JS_VALUE_GET_PTR(%sv%d) == JS_VALUE_GET_PTR(SKV_%d)) { if (sk_%d && %sqjs_aot_slot_assign(ctx, SKV_%d, %s, SKV_%d, %s)%s) %sv%d = SKV_%d; else %s%s\n          %sv%d = sks_m[%d]; } }\n",
                      kq, I->pfx, u0, kq, (int)(K0 - c->cons), knock_ ? "(" : "", (int)(K0 - c->cons), c0_, kq, cq_, knock_ ? ", 1)" : "", I->pfx, dv, (int)(K0 - c->cons), migs_, getenv("QJS_AOT_FASTSTATS") != NULL ? (snprintf(fsmv_, sizeof(fsmv_), " rgm_%s[%d]++;", c->hex, kq), fsmv_) : "", I->pfx, dv, Kq->ss);
              continue;
            }
            rg_mig_stmt(c, kq, migs_, sizeof(migs_));
            fprintf(o, "        if (sk_%d && JS_VALUE_GET_PTR(%sv%d) == JS_VALUE_GET_PTR(SKV_%d)) %s%s\n          %sv%d = sks_m[%d]; }\n",
                    kq, I->pfx, u0, kq, migs_, getenv("QJS_AOT_FASTSTATS") != NULL ? (snprintf(fsmv_, sizeof(fsmv_), " rgm_%s[%d]++;", c->hex, kq), fsmv_) : "", I->pfx, dv, Kq->ss);
          }
        }
      }
    }
    if (c->emit && b < 128) { I->bsnap[b] = I->snap; I->bpe[b] = I->prev_eff; }
    /* the block's terminator */
    if (B->nsucc == 0) continue;
    {
      const Q2Insn *last = B->ninsns > 0 ? &fn->insns[B->first_insn + B->ninsns - 1] : NULL;
      int s, j;
      char edge[2][3072];
      for (s = 0; s < B->nsucc; s++) {
        size_t eo = 0;
        const Q2Block *T = &fn->blocks[B->succ_block[s]];
        edge[s][0] = 0;
        {
          /* an object that moves to the heap on this edge: migrated here (parked in the owned list, which holds the region's reference), and the parameter takes the heap object */
          char mpre[2600], fsm_[64], migs2_[1400];
          int kq, mq;
          mpre[0] = 0;
          g_edge_ovr_n = 0;
          for (kq = 0; kq < c->ncons && c->emit; kq++) {
            const RCons *Kq = &c->cons[kq];
            if (!Kq->stack) continue;
            for (mq = 0; mq < Kq->nmat; mq++) {
              if (Kq->mat[mq][0] != ii || Kq->mat[mq][1] != 0 || Kq->mat[mq][2] != b || Kq->mat[mq][3] != s || g_edge_ovr_n >= 4) continue;
              if (getenv("QJS_AOT_FASTSTATS") != NULL) snprintf(fsm_, sizeof(fsm_), " rgm_%s[%d]++;", c->hex, kq); else fsm_[0] = 0;
              rg_mig_stmt(c, kq, migs2_, sizeof(migs2_));
              snprintf(mpre + strlen(mpre), sizeof(mpre) - strlen(mpre),
                       "if (sk_%d && JS_VALUE_GET_PTR(%sv%d) == JS_VALUE_GET_PTR(SKV_%d)) %s%s } ",
                       kq, I->pfx, Kq->mat[mq][4], kq, migs2_, fsm_);
              g_edge_ovr_v[g_edge_ovr_n] = Kq->mat[mq][4];
              g_edge_ovr_k[g_edge_ovr_n] = kq;
              g_edge_ovr_s[g_edge_ovr_n] = Kq->ss;
              g_edge_ovr_n++;
            }
          }
          rg_edge_text(I, B, s, T, edge[s], sizeof(edge[s]));   /* the parameter takes the argument in its own type (region_fn_var.inc) */
          g_edge_ovr_n = 0;
          if (mpre[0]) {
            char t_[3072];
            snprintf(t_, sizeof(t_), "%s%s", mpre, edge[s]);
            snprintf(edge[s], sizeof(edge[s]), "%s", t_);
          }
        }
        eo = strlen(edge[s]);
        if (getenv("QJS_AOT_REGION_WHY") && rg_trust_on() && fn->rpo_pos != NULL) fprintf(stderr, "compact: root %.8s inst %d block %d -> %d %s ok=%d\n", c->hex, ii, b, B->succ_block[s], fn->rpo_pos[B->succ_block[s]] <= fn->rpo_pos[b] ? "BACK" : "fwd", rg_compact_ok(fn, B->succ_block[s]));
        if (rg_trust_on() && ii < 256 && rg_compact_ok(fn, B->succ_block[s])) {
          /* every entry of a loop sets its mark: a site in the loop can be the first one known to park a value, and it is seen after the entry was written */
          int id = rg_cmk_id(c, ii, B->succ_block[s]);
          if (id >= 0 && fn->rpo_pos != NULL && fn->rpo_pos[B->succ_block[s]] <= fn->rpo_pos[b]) {
            if (!c->park[ii]) continue;
            /* a back edge: free what the loop parked and its parameters no longer hold */
            eo += (size_t)snprintf(edge[s] + eo, sizeof(edge[s]) - eo, "if (__builtin_expect(rgon_ - rgmk_[%d] >= %d, 0)) { JSValue kp_[%d]; ", id, 64 + T->nparams, T->nparams > 0 ? T->nparams : 1);
            for (j = 0; j < T->nparams; j++) eo += (size_t)snprintf(edge[s] + eo, sizeof(edge[s]) - eo, "kp_[%d] = %sv%u; ", j, I->pfx, (unsigned)T->param_val[j]);
            eo += (size_t)snprintf(edge[s] + eo, sizeof(edge[s]) - eo, "%srg_own_compact(ctx, rgo_, &rgon_, rgmk_[%d], kp_, %d); } ", getenv("QJS_AOT_REGION_KNOCKCOMPACT") != NULL ? "if (!getenv(\"QJS_AOT_REGION_NOCOMPACT\")) " : "", id, T->nparams);
          } else if (id >= 0) {
            eo += (size_t)snprintf(edge[s] + eo, sizeof(edge[s]) - eo, "rgmk_[%d] = rgon_; ", id);
          }
        }
      }
      if (!c->emit) continue;
      /* a loop that jumps back from its test polls there: the text goes with the edge, between marks that let a loop known to end drop it (rg_two_loops) */
      if (B->nsucc == 2 && fn->rpo_pos != NULL)
        for (s = 0; s < 2; s++) {
          char pt_[400];
          size_t el_ = strlen(edge[s]);
          if (fn->rpo_pos[B->succ_block[s]] > fn->rpo_pos[b]) continue;
          rg_poll_text(c, ii, fn->blocks[B->succ_block[s]].start_pc, pt_, sizeof(pt_));
          if (el_ + strlen(pt_) + 20 >= sizeof(edge[s])) return rg_fail(c, "block %d: a long back edge", b);
          snprintf(edge[s] + el_, sizeof(edge[s]) - el_, " /*@PB@*/%s/*@PE@*/", pt_);
        }
      if (last != NULL && last->rop == ROP_catch_enter && B->nsucc == 2) {
        /* the body runs through the fall-through; the handler is entered by the unwinder, which the region never needs (an exception in the try body is not modelled) */
        int sf_ = B->succ_pc[0] == last->next ? 0 : 1;
        fprintf(o, "        %s\n        goto %sB%d;\n", edge[sf_], I->pfx, B->succ_block[sf_]);
      } else if (last != NULL && last->rop == ROP_finally_enter && B->nsucc == 2) {
        /* the gosub goes to its finally block; the return point is reached by the block's leave */
        int sg_ = B->succ_pc[0] == last->next ? 1 : 0;
        fprintf(o, "        %s\n        goto %sB%d;\n", edge[sg_], I->pfx, B->succ_block[sg_]);
      } else if (last != NULL && last->rop == ROP_finally_leave && B->nsucc == 2) {
        fprintf(o, "        if (%sgs == %d) { %s goto %sB%d; } else { %s goto %sB%d; }\n", I->pfx, B->succ_pc[0], edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
      } else if (last != NULL && last->op == Q2_OP_BRANCH_CMP && B->nsucc == 2) {
        const char *cmp = rg_subop(last->sub);
        int a = (int)last->use[0], bb = last->nuse >= 2 ? (int)last->use[1] : -1;
        char xl2[32];
        rg_xlabel(c, rg_xit_x(c, ii, last->pc), last->pc, I->pfx, xl2, sizeof(xl2));
        if (cmp == NULL && (last->sub & 0x3f) == REG_BIN_AND && last->nuse >= 2) {
          /* a fused test of `a & b`: two ints, taken when the bits meet (the inverted form when they do not); anything else leaves */
          fprintf(o, "        { if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT || JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT, 0)) goto %s;\n", I->pfx, a, I->pfx, bb, xl2);
          fprintf(o, "          if ((JS_VALUE_GET_INT(%sv%d) & JS_VALUE_GET_INT(%sv%d)) %s) { %s goto %sB%d; } else { %s goto %sB%d; } }\n", I->pfx, a, I->pfx, bb,
                  (last->sub & 0x40) ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        } else if (cmp == NULL && ((last->sub & 0x3f) == REG_BIN_IS_UNDEF || (last->sub & 0x3f) == REG_BIN_IS_NOT_UNDEF) && last->nuse >= 1) {
          /* a fused strict compare with undefined: the operand's tag is the whole test, and a value typed as a number never is undefined */
          int neg_ = ((last->sub & 0x3f) == REG_BIN_IS_NOT_UNDEF) != ((last->sub & 0x40) != 0);
          if (rg_ty_num(I, a)) fprintf(o, "        if (%d) { %s goto %sB%d; } else { %s goto %sB%d; }\n", neg_, edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
          else fprintf(o, "        if (JS_VALUE_GET_TAG(%sv%d) %s JS_TAG_UNDEFINED) { %s goto %sB%d; } else { %s goto %sB%d; }\n", I->pfx, a, neg_ ? "!=" : "==", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        } else {
        if (cmp == NULL || last->nuse < 2) return rg_fail(c, "pc %d: a compare-branch of kind %d", last->pc, last->sub);
        if (last->rop == ROP_inc_branch_lt || last->rop == ROP_inc_branch_lt_s) {
          /* `d = d + 1` in place, then compare d with the bound: the exits above leave with d as it was (the generic body does the increment), so the table still has the old d */
          if (last->ndef < 1) return rg_fail(c, "pc %d: inc_branch_lt without a result", last->pc);
          if (rg_ty_num(I, (int)last->def[0])) {
            ROpd ao_, do_;
            char dn_[48];
            rg_opnd(I, a, &ao_);
            snprintf(dn_, sizeof(dn_), rg_tyof(I, (int)last->def[0]) == RT_I32 ? "%si%d" : "%sd%d", I->pfx, (int)last->def[0]);
            rg_emit_un(o, 'i', rg_tyof(I, (int)last->def[0]), dn_, &ao_, xl2);
            (void)do_;
          } else
          fprintf(o, "        { int32_t r_; if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) != JS_TAG_INT || __builtin_add_overflow(JS_VALUE_GET_INT(%sv%d), 1, &r_), 0)) goto %s; %sv%d = JS_MKVAL(JS_TAG_INT, r_); }\n",
                  I->pfx, a, I->pfx, a, xl2, I->pfx, (int)last->def[0]);
          a = (int)last->def[0];
        }
        if (rg_ty_num(I, a) && rg_ty_num(I, bb)) {
          /* two numbers of known representation: ints as ints, else doubles (NaN compares false), no tag test */
          ROpd ao_, bo_;
          char cb_[160];
          rg_opnd(I, a, &ao_); rg_opnd(I, bb, &bo_);
          rg_cmp_expr(&ao_, &bo_, cmp, cb_, sizeof(cb_));
          fprintf(o, "        if (%s %s) { %s goto %sB%d; } else { %s goto %sB%d; }\n", cb_, (last->sub & 0x40) ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        } else
        if (cmp[1] == '=' && (cmp[0] == '=' || cmp[0] == '!')) {
          /* an equality: two ints compare as ints; two objects are equal when they are the same object (no code runs); a strict equality of an object with anything else is decided by the tags */
          int strict_ = ((last->sub & 0x3f) == REG_BIN_STRICT_EQ || (last->sub & 0x3f) == REG_BIN_STRICT_NEQ);
          char te_[80];
          if (rg_typeof_eq(I, a, bb, te_, sizeof(te_)))
            fprintf(o, "        if ((%s(%s)) %s) { %s goto %sB%d; } else { %s goto %sB%d; }\n", cmp[0] == '!' ? "!" : "", te_, (last->sub & 0x40) ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
          else {
          fprintf(o, "        { int t_; if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT && JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT) t_ = JS_VALUE_GET_INT(%sv%d) %s JS_VALUE_GET_INT(%sv%d);\n", I->pfx, a, I->pfx, bb, I->pfx, a, cmp, I->pfx, bb);
          fprintf(o, "          else if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(%sv%d) == JS_TAG_OBJECT) t_ = JS_VALUE_GET_PTR(%sv%d) %s JS_VALUE_GET_PTR(%sv%d);\n", I->pfx, a, I->pfx, bb, I->pfx, a, cmp, I->pfx, bb);
          /* the other mixes of int, boolean, null, undefined and object that no code decides (an object against a number would run valueOf: it leaves) */
          fprintf(o, "          else if (rg_eqv(%sv%d, %sv%d, %d, &t_)) t_ = %st_;\n", I->pfx, a, I->pfx, bb, strict_, cmp[0] == '!' ? "!" : "");
          fprintf(o, "          else goto %s;\n", xl2);
          fprintf(o, "          if (t_ %s) { %s goto %sB%d; } else { %s goto %sB%d; } }\n", (last->sub & 0x40) ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
          }
        } else {
        /* two ints compare as ints, any other two numbers as doubles (NaN compares false, as the engine's), anything else leaves */
        fprintf(o, "        { int c_; if (__builtin_expect(JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT && JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT, 1)) c_ = JS_VALUE_GET_INT(%sv%d) %s JS_VALUE_GET_INT(%sv%d);\n", I->pfx, a, I->pfx, bb, I->pfx, a, cmp, I->pfx, bb);
        fprintf(o, "          else { double x_, y_; if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT) x_ = JS_VALUE_GET_INT(%sv%d); else if (Q2_ISF64(%sv%d)) x_ = JS_VALUE_GET_FLOAT64(%sv%d); else goto %s;\n", I->pfx, a, I->pfx, a, I->pfx, a, I->pfx, a, xl2);
        fprintf(o, "            if (JS_VALUE_GET_TAG(%sv%d) == JS_TAG_INT) y_ = JS_VALUE_GET_INT(%sv%d); else if (Q2_ISF64(%sv%d)) y_ = JS_VALUE_GET_FLOAT64(%sv%d); else goto %s;\n", I->pfx, bb, I->pfx, bb, I->pfx, bb, I->pfx, bb, xl2);
        fprintf(o, "            c_ = x_ %s y_; }\n", cmp);
        fprintf(o, "          if (c_ %s) { %s goto %sB%d; } else { %s goto %sB%d; } }\n",
                (last->sub & 0x40) ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        }
        }
      } else if (last != NULL && last->op == Q2_OP_BRANCH && B->nsucc == 2 && (last->rop == ROP_branch_null || last->rop == ROP_branch_not_null ||
                                                                               last->rop == ROP_branch_nullish || last->rop == ROP_branch_not_nullish)) {
        /* a branch on null (the tag), or on null-or-undefined (an object is never nullish unless it is an HTMLDDA object, which leaves) */
        int a = (int)last->use[0], neg = last->rop == ROP_branch_not_null || last->rop == ROP_branch_not_nullish;
        char xl2[32];
        rg_xlabel(c, rg_xit_x(c, ii, last->pc), last->pc, I->pfx, xl2, sizeof(xl2));
        if (last->nuse < 1) return rg_fail(c, "pc %d: a null branch without an operand", last->pc);
        if (last->rop == ROP_branch_null || last->rop == ROP_branch_not_null)
          fprintf(o, "        { int nv_ = JS_VALUE_GET_TAG(%sv%d) == JS_TAG_NULL;\n", I->pfx, a);
        else
          fprintf(o, "        { int tg_ = Q2_TAG(%sv%d), nv_ = tg_ == JS_TAG_NULL || tg_ == JS_TAG_UNDEFINED;\n          if (__builtin_expect(tg_ == JS_TAG_OBJECT && Q2_HTMLDDA(ctx), 0)) goto %s;\n", I->pfx, a, xl2);
        fprintf(o, "          if (nv_ %s) { %s goto %sB%d; } else { %s goto %sB%d; } }\n", neg ? "== 0" : "!= 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
      } else if (last != NULL && last->op == Q2_OP_BRANCH && B->nsucc == 2 && last->rop != ROP_branch_if && last->rop != ROP_branch_if_not) {
        return rg_fail(c, "pc %d: a branch kind the region does not know (rop %d)", last->pc, (int)last->rop);
      } else if (last != NULL && last->op == Q2_OP_BRANCH && B->nsucc == 2) {
        int a = (int)last->use[0];
        char xl2[32];
        rg_xlabel(c, rg_xit_x(c, ii, last->pc), last->pc, I->pfx, xl2, sizeof(xl2));
        if (rg_ty_num(I, a)) {
          /* a number of known representation: its truthiness (a double is false for 0, -0 and NaN) */
          ROpd ao_;
          char xs_[64];
          rg_opnd(I, a, &ao_);
          if (ao_.ty == RT_I32) snprintf(xs_, sizeof(xs_), "(%s != 0)", ao_.s); else snprintf(xs_, sizeof(xs_), "(%s != 0 && %s == %s)", ao_.s, ao_.s, ao_.s);
          fprintf(o, "        if (%s %s) { %s goto %sB%d; } else { %s goto %sB%d; }\n", xs_, last->rop == ROP_branch_if ? "!= 0" : "== 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        } else if (rg_val_is_bool(&I->q, a)) {
          fprintf(o, "        if (JS_VALUE_GET_INT(%sv%d) %s) { %s goto %sB%d; } else { %s goto %sB%d; }\n", I->pfx, a, last->rop == ROP_branch_if ? "!= 0" : "== 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        } else {
        /* a branch on a value: JS truthiness for a boolean or an int (its payload), an object (true), null and undefined (false), a double (not 0
           and not NaN), a flat string (not empty); a rope or anything else leaves. Direct if/else chain avoids the 16-entry tag jump table. */
        fprintf(o, "        { int tv_, tg_ = JS_VALUE_GET_TAG(%sv%d);\n"
                   "          if (tg_ == JS_TAG_BOOL || tg_ == JS_TAG_INT) tv_ = JS_VALUE_GET_INT(%sv%d) != 0;\n"
                   "          else if (tg_ == JS_TAG_OBJECT) { if (__builtin_expect(Q2_HTMLDDA(ctx), 0)) goto %s; tv_ = 1; }\n"
                   "          else if (tg_ == JS_TAG_UNDEFINED || tg_ == JS_TAG_NULL) tv_ = 0;\n"
                   "          else if (tg_ == JS_TAG_STRING) tv_ = (*(const uint32_t *)((const unsigned char *)JS_VALUE_GET_PTR(%sv%d) + QJS_AOT_OFF_JSSTRING_LEN_BITS) & 0x7fffffffu) != 0;\n"
                   "          else if (Q2_TF64(tg_)) { double d_ = JS_VALUE_GET_FLOAT64(%sv%d); tv_ = d_ != 0 && d_ == d_; }\n"
                   "          else goto %s;\n",
                I->pfx, a, I->pfx, a, xl2, I->pfx, a, I->pfx, a, xl2);
        fprintf(o, "          if (tv_ %s) { %s goto %sB%d; } else { %s goto %sB%d; } }\n",
                last->rop == ROP_branch_if ? "!= 0" : "== 0", edge[0], I->pfx, B->succ_block[0], edge[1], I->pfx, B->succ_block[1]);
        }
      } else if (B->nsucc == 1) {
        if (fn->rpo_pos != NULL && fn->rpo_pos[B->succ_block[0]] <= fn->rpo_pos[b]) {
          char pt_[400];
          rg_poll_text(c, ii, fn->blocks[B->succ_block[0]].start_pc, pt_, sizeof(pt_));
          fprintf(o, "        %s\n        %s\n", edge[0], pt_);
        } else {
          fprintf(o, "        %s\n", edge[0]);
        }
        fprintf(o, "        goto %sB%d;\n", I->pfx, B->succ_block[0]);
      } else {
        return rg_fail(c, "block %d: a terminator the region does not know", b);
      }
    }
  }
  if (c->emit && I->fit.on) rg_fit_end(c, I);
  if (c->emit && !is_root) fprintf(o, "        %sdone: (void)0;\n", I->pfx);
  return 1;
}

/* The atom a class shape is keyed by for field `name`: the name itself, or for a private name (`#x`) the symbol the class's closure holds, which the constructor `fv` captures. A name the
   closure does not hold fails the init (the atoms made so far are freed). */
static void rg_emit_class_atom(FILE *o, const char *name, int j, const char *fv, int fs, const char *proto) {
  if (strncmp(name, "#<brand:", 8) == 0) {
    /* the brand of the class's private methods: the symbol its prototype holds */
    fprintf(o, "    at_[%d] = (uint32_t)qjs_aot_brand_atom(ctx, %s);\n", j, proto);
    fprintf(o, "    if (!at_[%d]) { { int z_; for (z_ = 0; z_ < %d; z_++) JS_FreeAtom(ctx, (JSAtom)at_[z_]); } %s goto out; }\n", j, j, fs ? "fprintf(stderr, \"region init brand\\n\");" : "");
    return;
  }
  if (name[0] != '#') { fprintf(o, "    at_[%d] = (uint32_t)JS_NewAtom(ctx, ", j); rg_cstr(o, name); fprintf(o, ");\n"); return; }
  if (fs) { fprintf(o, "    rg_dbg_nm = "); rg_cstr(o, name); fprintf(o, ";\n"); }
  fprintf(o, "    at_[%d] = (uint32_t)rg_pn(ctx, %s, ", j, fv); rg_cstr(o, name); fprintf(o, ");\n");
  fprintf(o, "    if (!at_[%d]) { { int z_; for (z_ = 0; z_ < %d; z_++) JS_FreeAtom(ctx, (JSAtom)at_[z_]); } %s goto out; }\n", j, j, fs ? "fprintf(stderr, \"region init private name %s of %s\\n\", rg_dbg_nm, rg_dbg_cls);" : "");
}
/* TRUST (AOT-REDESIGN.md, the class table; reviewer item 6): everything the region assumes is bound ONCE, by rg_init_HEX at the first entry, and stated as facts
   of the region's word; the fast path then tests the word only. Bound here, in order: the globals read as values (their atoms), the constant paths G.f... (a fact
   on every link), the classes (constructor, prototype, class shape, layout), the method of every dispatch arm (found from the class's prototype or the constant
   receiver, with a fact on every object of the walk), the function X of every `X.call` and the builtin `call` it reaches, the push/pop builtins, the
   constructors of the region's constructs (and their class shapes), and the G.F constants. Nothing is learned from a receiver at run time; a region whose init
   fails runs its generic body. */
/* The index of class K's one private brand among its fields, -1 when K has none or several (the brand a method requires is then not known from a receiver) */
static int rg_brand_slot(const RCls *K) {
  int j, at = -1;
  for (j = 0; j < K->nn; j++)
    if (strncmp(K->names[j], "#<brand:", 8) == 0) { if (at >= 0) return -1; at = j; }
  return at;
}
static int rg_has_brand(const RCtx *c) {
  int k;
  for (k = 0; k < c->ncls; k++) if (rg_brand_slot(&c->cls[k]) >= 0) return 1;
  return 0;
}
/* A private method's brand test without the engine's two property lookups. The class is bound at init: its prototype, and its shape, which names the prototype's brand
   at the class's slot. A method whose home object is that prototype requires that brand (a function's home and a home's brand never change), so a receiver with the
   brand atom at the slot has it. Anything else (another evaluation of the class, a static method, another layout) is the engine's test. Nothing is learned. The home
   object is the word after the closure variables in the engine's function record; were it elsewhere the comparison would only miss. */
static void rg_emit_brand(RCtx *c) {
  FILE *o = c->o;
  const char *h = c->hex;
  int k;
  fprintf(o, "#ifndef RG_BRAND_T\n#define RG_BRAND_T 1\n"
             "static inline __attribute__((always_inline)) uint32_t rg_atom_at(const void *sh, uint32_t i)\n{\n"
             "  const unsigned char *pw = (const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_HASH_TABLE + ((size_t)*(const uint32_t *)((const unsigned char *)sh + QJS_AOT_OFF_SHAPE_HASH_MASK) + 1) * 4;\n"
             "  return *(const uint32_t *)(pw + (size_t)i * QJS_AOT_SIZEOF_SHAPE_PROP + QJS_AOT_OFF_SHAPE_PROP_ATOM);\n}\n#endif\n");
  fprintf(o, "static inline __attribute__((always_inline)) int rg_brand_%s(JSContext *ctx, JSValue o, JSValue f)\n{\n"
             "  if (__builtin_expect(JS_VALUE_GET_TAG(o) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(f) == JS_TAG_OBJECT, 1)) {\n"
             "    const void *home = *(void *const *)((const unsigned char *)JS_VALUE_GET_PTR(f) + QJS_AOT_OFF_OBJECT_FUNC_VAR_REFS + sizeof(void *));\n"
             "    const void *sh = *(const void *const *)((const unsigned char *)JS_VALUE_GET_PTR(o) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n"
             "    uint32_t n = (uint32_t)*(const int *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROP_COUNT);\n", h);
  for (k = 0; k < c->ncls; k++) {
    int at = rg_brand_slot(&c->cls[k]);
    if (at < 0) continue;
    fprintf(o, "    if (rk_s_%s[%d] != NULL && home == (const void *)rk_p_%s[%d] && %du < n && rg_atom_at(sh, %du) == rg_atom_at(rk_s_%s[%d], %du)) return 1;\n", h, k, h, k, at, at, h, k, at);
  }
  fprintf(o, "  }\n  return qjs_aot_check_brand_hit(ctx, o, f);\n}\n");
}
/* The images of the objects the region builds in its frame: declared before the functions that learn a class, which fill them. */
static void rg_emit_images(RCtx *c) {
  FILE *o = c->o;
  const char *h = c->hex;
  int q;
  for (q = 0; q < c->ncons; q++) if (rg_img_ok(&c->cons[q])) { fprintf(o, "#ifndef RG_IMGW\n#define RG_IMGW(room) ((8 + QJS_AOT_OFF_OBJECT_U + (room) * QJS_AOT_SIZEOF_JSPROPERTY) / 8)\n#define RG_IMGPW ((8 + QJS_AOT_OFF_JSOBJECT_PROP) / 8)\n#define RG_IMGPU (8 + QJS_AOT_OFF_OBJECT_U)\nstatic int rg_img_build(JSContext *, void *, unsigned, uint64_t *, unsigned);\n#endif\n"); break; }
  for (q = 0; q < c->ncons; q++) if (rg_img_ok(&c->cons[q])) fprintf(o, "#define RGIMGW_%s_%d RG_IMGW(%u)\nstatic uint64_t rg_img_%s_%d[RGIMGW_%s_%d]; static uint8_t rg_imgok_%s_%d;\n", h, q, rg_stack_room(&c->cons[q]), h, q, h, q, h, q);
}
static void rg_emit_init(RCtx *c) {
  FILE *o = c->o;
  const char *h = c->hex;
  int fs = getenv("QJS_AOT_FASTSTATS") != NULL, k, q, gi, t, j, bi, any_intr = 0, any_pop = 0;
#define RG_FAIL_(msg) fprintf(o, "  { %s goto out; }\n", fs ? "fprintf(stderr, \"region init " msg "\\n\");" : "")
  for (gi = 0; gi < c->ngd; gi++) {
    RGuard *G = &c->gd[gi];
    if (G->intr == 2) continue;
    if (G->intr) { if (strcmp(G->method, "pop") == 0) any_pop = 1; else any_intr = 1; continue; }
    if (G->thru || G->cid) fprintf(o, "static JSObject *rg_tf_%s_%d[%d];\n", h, gi, RG_MAXT);
    else if (G->dispatch) fprintf(o, "static JSObject *rg_fv_%s_%d[%d]; static const void *rk_sa_%s_%d[%d]; static uint8_t rg_kt_%s_%d;\n", h, gi, RG_MAXT, h, gi, RG_MAXT, h, gi);
  }
  for (q = 0; q < c->nsup; q++) fprintf(o, "static JSObject *rg_su_%s_%d;\n", h, q);
  if (any_intr) fprintf(o, "static JSValue rg_pf_%s;\n", h);
  if (any_pop) fprintf(o, "static JSValue rg_pp_%s;\n", h);
  fprintf(o, "static void *rk_s_%s[%d]; static JSObject *rk_p_%s[%d];\n", h, c->ncls > 0 ? c->ncls : 1, h, c->ncls > 0 ? c->ncls : 1);
  if (c->ndsh > 0) fprintf(o, "static void *rk_dx_%s[%d];   /* the shapes the per-site dispatches test against (T13) */\n", h, c->ndsh);
  if (rg_has_brand(c)) rg_emit_brand(c);
  {
    int any_pb = 0;
    for (q = 0; q < c->ndsh; q++) if (c->dsh[q].k == RG_KPROF) any_pb = 1;
    if (any_pb) {
      /* the binder of the shapes the profile names by constructor digest and ordered fields: the receiver's shape `sh` is the dispatch shape q when its prototype's own
         `constructor` is a function of that digest and the hashed shape that prototype reaches by adding the fields in order is `sh` itself; it is then held (never
         freed or edited in place) and stored. Runs no JS; a dispatch shape is tried a bounded number of times, against shapes of its own field count only (the
         binder is also asked about receivers of the site's other shapes). The profile gives a symbol key by its description: where the object's shape has a symbol,
         that symbol is the key, unless an access of the region names the field */
      fprintf(o, "static uint8_t rk_pbt_%s[%d];\n", h, c->ndsh);
      fprintf(o, "static __attribute__((noinline, cold)) int rk_pb_%s(JSContext *ctx, const void *sh, const int8_t qs[4])\n{\n", h);
      fprintf(o, "  static const uint8_t dg_[%d][16] = {", c->ndsh);
      for (q = 0; q < c->ndsh; q++) {
        int b_;
        fprintf(o, "%s{", q ? ", " : "");
        for (b_ = 0; b_ < 16; b_++) { unsigned x_ = 0; if (c->dsh[q].k == RG_KPROF) sscanf(c->dsh[q].dg + 2 * b_, "%2x", &x_); fprintf(o, "%s%u", b_ ? "," : "", x_); }
        fprintf(o, "}");
      }
      fprintf(o, "};\n");
      fprintf(o, "  JSObject *P = *(JSObject *const *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROTO); JSValue pv, cv; uint32_t off; uint8_t dg[16]; int i, bound = 0;\n");
      fprintf(o, "  const int cnt_ = *(const int *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROP_COUNT);\n"
                 "  const unsigned char *pw_ = (const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_HASH_TABLE + ((size_t)*(const uint32_t *)((const unsigned char *)sh + QJS_AOT_OFF_SHAPE_HASH_MASK) + 1) * 4;\n"
                 "  static const uint8_t nn_[%d] = {", c->ndsh);
      for (q = 0; q < c->ndsh; q++) fprintf(o, "%s%d", q ? "," : "", c->dsh[q].nn);
      fprintf(o, "};\n  (void)pw_;\n");
      fprintf(o, "  if (P == NULL) return 0;\n  pv = JS_MKPTR(JS_TAG_OBJECT, P);\n");
      /* a prototype with its own `constructor` names its class by that function's digest; one without (`C.prototype = {...}`, named in the profile by the
         function whose prototype it is) is bound on the shape alone: the class shape built from it and the profile's field names equal to the object's
         shape proves every slot */
      fprintf(o, "  { JSAtom ca = JS_NewAtom(ctx, \"constructor\"); int ok = qjs_aot_shape_rslot(*(const void *const *)((const char *)P + QJS_AOT_OFF_JSOBJECT_SHAPE), (uint32_t)ca, &off); JS_FreeAtom(ctx, ca);\n");
      fprintf(o, "    if (ok) { cv = *q2_slotp(pv, off); if (!qjs_aot_function_digest(cv, dg)) return 0; } else bound = -1; }\n");
      fprintf(o, "  for (i = 0; i < 4; i++) {\n    int q = qs[i]; void *c_ = NULL;\n    if (q < 0 || rk_dx_%s[q] != NULL || nn_[q] != cnt_ || rk_pbt_%s[q] >= 8 || (bound == 0 && memcmp(dg, dg_[q], 16) != 0)) continue;\n    rk_pbt_%s[q]++;\n    switch (q) {\n", h, h, h);
      for (q = 0; q < c->ndsh; q++) {
        const struct RDsh *D = &c->dsh[q];
        if (D->k != RG_KPROF) continue;
        fprintf(o, "    case %d: { uint32_t at_[%d]; int j_;\n", q, D->nn > 0 ? D->nn : 1);
        for (j = 0; j < D->nn; j++) { fprintf(o, "      at_[%d] = (uint32_t)JS_NewAtom(ctx, ", j); rg_cstr(o, D->names[j]); fprintf(o, ");\n"); }
        { int any_ = 0;
          for (j = 0; j < D->nn; j++) any_ |= !D->acc[j];
          if (any_ && getenv("QJS_AOT_REGION_NOSYMKEY") == NULL) {
            fprintf(o, "      { static const uint8_t ac_[%d] = {", D->nn);
            for (j = 0; j < D->nn; j++) fprintf(o, "%s%d", j ? "," : "", D->acc[j]);
            fprintf(o, "};\n        for (j_ = 0; j_ < %d; j_++) { uint32_t a_ = *(const uint32_t *)(pw_ + (size_t)j_ * QJS_AOT_SIZEOF_SHAPE_PROP + QJS_AOT_OFF_SHAPE_PROP_ATOM);\n"
                       "          if (a_ != at_[j_] && a_ != 0 && !ac_[j_]) { JSValue sv_ = JS_AtomToValue(ctx, (JSAtom)a_); if (JS_VALUE_GET_TAG(sv_) == JS_TAG_SYMBOL) { JS_FreeAtom(ctx, (JSAtom)at_[j_]); at_[j_] = (uint32_t)JS_DupAtom(ctx, (JSAtom)a_); } JS_FreeValue(ctx, sv_); } } }\n", D->nn);
          } }
        fprintf(o, "      c_ = qjs_aot_class_shape(ctx, pv, at_, %d);\n      for (j_ = 0; j_ < %d; j_++) JS_FreeAtom(ctx, (JSAtom)at_[j_]);\n      break; }\n", D->nn, D->nn);
      }
      fprintf(o, "    default: break;\n    }\n");
      fprintf(o, "    if (c_ == NULL) continue;\n    if (c_ != sh || q2_phn >= Q2_PH_MAX) { qjs_aot_shape_release(JS_GetRuntime(ctx), c_); continue; }\n");
      fprintf(o, "    q2_ph[q2_phn++] = c_; rk_dx_%s[q] = c_; return 1;\n  }\n  return 0;\n}\n", h);
    }
  }
  for (gi = 0; gi < c->ngd; gi++) {
    const RGuard *G = &c->gd[gi];
    int t_, b_;
    if (!G->dispatch || !G->pmeth) continue;
    /* the arms of a profile dispatch: a receiver shape is bound to the arm whose callee its method chain finds, once. The shape must be one of the method read's
       profiled shapes (bound by rk_pb_: hashed and held, so it is never edited in place), the method a plain data property its prototype chain finds (no JS runs), and
       the chain (each object's absence of the name, each prototype link, the holder's property) facts of the word; the function is held, one per arm */
    fprintf(o, "static int rg_ml_%s(JSContext *ctx, JSValue start, const char *name, const uint8_t *dg, JSValue *out);\n", h);
    fprintf(o, "static const void *rk_pm_%s_%d[4]; static int8_t rk_pa_%s_%d[4]; static uint8_t rk_pmn_%s_%d, rk_pmt_%s_%d;\n", h, gi, h, gi, h, gi, h, gi);
    fprintf(o, "static __attribute__((noinline, cold)) int rk_pmb_%s_%d(JSContext *ctx, const void *sh)\n{\n", h, gi);
    fprintf(o, "  static const uint8_t dg_[%d][16] = {", G->ntg);
    for (t_ = 0; t_ < G->ntg; t_++) { fprintf(o, "%s{", t_ ? ", " : ""); for (b_ = 0; b_ < 16; b_++) fprintf(o, "%s%u", b_ ? "," : "", G->tg[t_]->digest[b_]); fprintf(o, "}"); }
    fprintf(o, "};\n  JSValue fv, fv2 = JS_UNDEFINED; uint8_t dg[16]; JSAtom a; int t, ok, i, mine = 0;\n");
    fprintf(o, "  if (rk_pmn_%s_%d >= 4 || rk_pmt_%s_%d >= 16) return -1;\n  rk_pmt_%s_%d++;\n", h, gi, h, gi, h, gi);
    {
      int qs_[48], nq_ = 0, q_;
      if (G->npq >= 0) for (q_ = 0; q_ < G->npq; q_++) qs_[nq_++] = G->pq[q_];
      else for (q_ = 0; q_ < c->ndsh; q_++) if (c->dsh[q_].k == RG_KPROF) qs_[nq_++] = q_;
      for (q_ = 0; q_ < nq_; q_ += 4) {
        fprintf(o, "  rk_pb_%s(ctx, sh, (const int8_t[4]){", h);
        for (t_ = 0; t_ < 4; t_++) fprintf(o, "%s%d", t_ ? ", " : "", q_ + t_ < nq_ ? qs_[q_ + t_] : -1);
        fprintf(o, "});\n");
      }
      for (q_ = 0; q_ < nq_; q_++) fprintf(o, "  if (sh == rk_dx_%s[%d]) mine = 1;\n", h, qs_[q_]);
#ifndef NDEBUG
      if (nq_ == 0) { fprintf(stderr, "qjsaot: rk_pmb_ emitted with zero RG_KPROF shapes (root %s)\n", h); abort(); }
#endif
    }
    fprintf(o, "  if (!mine) return -1;\n  a = JS_NewAtom(ctx, "); rg_cstr(o, G->method); fprintf(o, ");\n");
    fprintf(o, "  ok = qjs_aot_shape_method(sh, (uint32_t)a, &fv);\n  JS_FreeAtom(ctx, a);\n  if (!ok || !qjs_aot_function_digest(fv, dg)) return -1;\n");
    fprintf(o, "  for (t = 0; t < %d && memcmp(dg, dg_[t], 16) != 0; t++) {}\n  if (t == %d) return -1;\n", G->ntg, G->ntg);
    fprintf(o, "  if (rg_fv_%s_%d[t] != NULL && (const void *)rg_fv_%s_%d[t] != JS_VALUE_GET_PTR(fv)) return -1;\n", h, gi, h, gi);
    fprintf(o, "  { JSObject *P = *(JSObject *const *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROTO);\n");
    fprintf(o, "    if (P == NULL || !rg_ml_%s(ctx, JS_MKPTR(JS_TAG_OBJECT, P), ", h); rg_cstr(o, G->method); fprintf(o, ", dg_[t], &fv2)) return -1;\n");
    fprintf(o, "    i = JS_VALUE_GET_PTR(fv2) == JS_VALUE_GET_PTR(fv); JS_FreeValue(ctx, fv2);\n    if (!i) return -1; }\n");
    fprintf(o, "  if (rg_fv_%s_%d[t] == NULL && (rg_fv_%s_%d[t] = q2_fh_hold(ctx, fv, &rg_fv_%s_%d[t])) == NULL) return -1;\n", h, gi, h, gi, h, gi);
    fprintf(o, "  rk_pm_%s_%d[rk_pmn_%s_%d] = sh; rk_pa_%s_%d[rk_pmn_%s_%d] = (int8_t)t; rk_pmn_%s_%d++;\n  return t;\n}\n", h, gi, h, gi, h, gi, h, gi, h, gi);
    fprintf(o, "static inline __attribute__((always_inline)) int rg_pmq_%s_%d(JSContext *ctx, const void *sh)\n{\n", h, gi);
    fprintf(o, "  if (sh == rk_pm_%s_%d[0]) return rk_pa_%s_%d[0];\n  if (sh == rk_pm_%s_%d[1]) return rk_pa_%s_%d[1];\n", h, gi, h, gi, h, gi, h, gi);
    fprintf(o, "  if (sh == rk_pm_%s_%d[2]) return rk_pa_%s_%d[2];\n  if (sh == rk_pm_%s_%d[3]) return rk_pa_%s_%d[3];\n", h, gi, h, gi, h, gi, h, gi);
    fprintf(o, "  return rk_pmb_%s_%d(ctx, sh);\n}\n", h, gi);
  }
  {
    int any_ms = 0, kq, sq;
    for (kq = 0; kq < c->ncls; kq++) if (c->cls[kq].nsh > 1) any_ms = 1;
    if (any_ms) {
      /* the shape table of the multi-shape classes: rk_sx_[k][s] the held shape s of class k (0 = rk_s_[k]), rk_ns_[k] their count (0 = a single-shape class), rk_tp_[k][s] the shape one field
         shorter that an add of the atom rk_ta_[k][s] turns into s (-1: none observed), so a store that adds a field to an object of shape p is the constant transition to the s with rk_tp_[k][s] == p
         and that atom */
      fprintf(o, "static void *rk_sx_%s[%d][%d]; static uint32_t rk_ta_%s[%d][%d];\n", h, c->ncls, QJS_AOT_MAXSHAPES, h, c->ncls, QJS_AOT_MAXSHAPES);
      fprintf(o, "static inline __attribute__((always_inline)) int rg_inx_%s(void *const *tab, int n, const void *sh) { int i; for (i = 1; i < n; i++) if (tab[i] == sh) return 1; return 0; }\n", h);
      fprintf(o, "static const uint8_t rk_ns_%s[%d] = {", h, c->ncls);
      for (kq = 0; kq < c->ncls; kq++) fprintf(o, "%s%d", kq ? "," : "", c->cls[kq].nsh > 1 ? c->cls[kq].nsh : 0);
      fprintf(o, "};\nstatic const int8_t rk_tp_%s[%d][%d] = {", h, c->ncls, QJS_AOT_MAXSHAPES);
      for (kq = 0; kq < c->ncls; kq++) {
        fprintf(o, "%s{", kq ? "," : "");
        for (sq = 0; sq < QJS_AOT_MAXSHAPES; sq++) fprintf(o, "%s%d", sq ? "," : "", c->cls[kq].nsh > 1 && sq < c->cls[kq].nsh ? c->cls[kq].ms.parent[sq] : -1);
        fprintf(o, "}");
      }
      fprintf(o, "};\n");
    }
  }
  fprintf(o, "static uint32_t rgga_%s[%d]; static uint32_t rg_bna_%s[%d]; static JSValue rgp_%s[%d]; static JSObject *rgp_o_%s[%d];\n", h, c->ngv > 0 ? c->ngv : 1, h, c->nbna > 0 ? c->nbna : 1, h, c->ncp > 0 ? c->ncp : 1, h, c->ncp > 0 ? c->ncp : 1);
  for (q = 0; q < c->ncons; q++) if (c->cons[q].kind == 0 && (c->cons[q].direct || c->cons[q].nlead > 0) && !c->cons[q].rslot) fprintf(o, "static void *rgc_s_%s_%d;\n", h, q);
  fprintf(o, "static uint8_t rg_ini_%s, rg_itry_%s;\n", h, h);
  /* init failures and the entries the fallback (the speculative body, aot_fs_) served instead of the region; QJS_AOT_STATS=1 prints them at exit */
  fprintf(o, "static uint32_t rg_ifail_%s, rg_byp_%s;\nstatic JSValue aot_fs_%s(JSContext *, JSRegRun *, JSValue *, uint32_t);\n", h, h, h);
  fprintf(o, "static void __attribute__((destructor)) rg_ifail_print_%s(void) { if (getenv(\"QJS_AOT_STATS\") != NULL && (rg_ifail_%s || rg_byp_%s)) fprintf(stderr, \"aot region %s init-failures=%%u tries=%%u initialised=%%u bypassed-entries=%%u\\n\", rg_ifail_%s, (unsigned)rg_itry_%s, (unsigned)rg_ini_%s, rg_byp_%s); }\n", h, h, h, h, h, h, h, h);
  /* the atom of property `name` of obj (a new reference); a `#name` is the one private field of that name obj has, 0 when none or several */
  fprintf(o, "static JSAtom rg_pa_%s(JSContext *ctx, JSValue obj, const char *name)\n{\n  JSPropertyEnum *t; uint32_t n, i; JSAtom a = 0; int m = 0;\n", h);
  fprintf(o, "  if (name[0] != '#') return JS_NewAtom(ctx, name);\n  if (JS_IsProxy(obj)) return 0;\n  if (JS_GetOwnPropertyNames(ctx, &t, &n, obj, JS_GPN_PRIVATE_MASK) < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); return 0; }\n");
  fprintf(o, "  for (i = 0; i < n; i++) { const char *s = JS_AtomToCString(ctx, t[i].atom); if (s != NULL && strcmp(s, name) == 0) { if (++m == 1) a = JS_DupAtom(ctx, t[i].atom); } JS_FreeCString(ctx, s); }\n");
  fprintf(o, "  JS_FreePropertyEnum(ctx, t, n);\n  if (m != 1) { JS_FreeAtom(ctx, a); return 0; }\n  return a;\n}\n");
  /* the atom of the private name `name` of an instance of the class `fv` (a new reference). The constructor holds only the names it uses itself, so every constructor of the chain and the
     functions of each prototype are asked; 0 when none holds the name, or when two hold different names spelled alike */
  fprintf(o, "#ifndef RG_PN_T\n#define RG_PN_T 1\n"
             "static int rg_pn_try(JSContext *ctx, JSValue fn, const char *name, JSAtom *a) {\n"
             "  JSAtom b = qjs_aot_closure_private_atom(ctx, fn, name);\n"
             "  if (b == 0) return 1;\n"
             "  if (*a == 0) { *a = b; return 1; }\n"
             "  int same = *a == b; JS_FreeAtom(ctx, b); return same;\n}\n"
             "static JSAtom rg_pn(JSContext *ctx, JSValue fv, const char *name) {\n"
             "  JSValue cur = JS_DupValue(ctx, fv), nx; JSAtom a = 0; int depth, ok = 1;\n"
             "  for (depth = 0; ok && depth < 8 && JS_IsFunction(ctx, cur); depth++) {\n"
             "    JSPropertyEnum *t; uint32_t n, i; JSPropertyDescriptor d; JSValue p = JS_UNDEFINED; JSAtom pa = JS_NewAtom(ctx, \"prototype\");\n"
             "    if (JS_IsProxy(cur)) { ok = 0; JS_FreeAtom(ctx, pa); break; }\n"
             "    ok = rg_pn_try(ctx, cur, name, &a);\n"
             "    { int r = JS_GetOwnProperty(ctx, &d, cur, pa); if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); ok = 0; }\n"
             "      else if (r > 0) { p = d.value; JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter); } }\n"
             "    JS_FreeAtom(ctx, pa);\n"
             "    if (JS_IsProxy(p)) ok = 0;\n"
             "    else if (ok && JS_IsObject(p)) {\n"
             "      if (JS_GetOwnPropertyNames(ctx, &t, &n, p, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); ok = 0; }\n"
             "      else {\n"
             "      for (i = 0; ok && i < n; i++) { int r = JS_GetOwnProperty(ctx, &d, p, t[i].atom); if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); ok = 0; } else if (r > 0) {\n"
             "        ok = rg_pn_try(ctx, d.value, name, &a) && rg_pn_try(ctx, d.getter, name, &a) && rg_pn_try(ctx, d.setter, name, &a);\n"
             "        JS_FreeValue(ctx, d.value); JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter); } }\n"
             "      JS_FreePropertyEnum(ctx, t, n);\n"
             "      }\n"
             "    }\n"
             "    JS_FreeValue(ctx, p); nx = rg_gpt(ctx, cur); JS_FreeValue(ctx, cur); cur = nx;\n"
             "  }\n"
             "  JS_FreeValue(ctx, cur);\n"
             "  if (!ok) { JS_FreeAtom(ctx, a); a = 0; }\n"
             "  return a;\n}\n#endif\n");
  /* an own plain data property, no code run */
  fprintf(o, "static int rg_dat_%s(JSContext *ctx, JSValue obj, const char *name, JSValue *out)\n{\n  JSPropertyDescriptor d; JSAtom a; int r;\n", h);
  fprintf(o, "  if (!JS_IsObject(obj) || JS_IsProxy(obj)) return 0;\n  obj = qjs_aot_global_holder(ctx, obj, name);   /* a top-level let, const or class: the lexical object, which a global read consults first */\n  a = rg_pa_%s(ctx, obj, name); if (a == 0) return 0; r = JS_GetOwnProperty(ctx, &d, obj, a); JS_FreeAtom(ctx, a);\n  if (r <= 0) return 0;\n", h);
  fprintf(o, "  JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter);\n  if ((d.flags & JS_PROP_GETSET) || JS_VALUE_GET_TAG(d.value) == JS_TAG_UNINITIALIZED) { JS_FreeValue(ctx, d.value); return 0; }   /* a binding in its temporal dead zone: the init fails, the generic body raises the ReferenceError */\n  *out = d.value;\n  return 1;\n}\n");
  /* a fact that obj.name stays val */
  fprintf(o, "static int rg_kx_%s(JSContext *ctx, JSValue obj, const char *name, JSValue val)\n{\n  JSAtom a; JSAotFact *k_;\n  obj = qjs_aot_global_holder(ctx, obj, name);\n  a = rg_pa_%s(ctx, obj, name); if (a == 0) return 0; k_ = qjs_aot_fact_new(ctx, obj, JS_UNDEFINED, 0, &a, 0);\n", h, h);
  /* a fact that expects the value of a global binding must hear about direct writes of that binding (compiled and interpreted global stores): the atom goes on the watch list */
  fprintf(o, "  int ok = k_ != NULL && qjs_aot_fact_expect(ctx, k_, a, val) == 0 && qjs_aot_fact_validate(ctx, k_) == 1%s;\n  if (ok) qjs_aot_fact_depend64(k_, &rg_fw_%s, 1);\n  JS_FreeAtom(ctx, a);\n  return ok;\n}\n",
          getenv("QJS_AOT_REGION_NOGWATCH") != NULL ? "" :
          getenv("QJS_AOT_REGION_KNOCKGW") != NULL ? " && (getenv(\"QJS_AOT_REGION_NOGWATCH\") != NULL || qjs_aot_global_watch(ctx, obj, (int)a) || getenv(\"QJS_AOT_REGION_GWFULLOPEN\") != NULL)"   /* the knock-out build: the run skips the watch, or goes on unwatched when the list is full */
                                                    : " && qjs_aot_global_watch(ctx, obj, (int)a)", h);
  /* the method `name` found from `start` (start itself first, then its prototype chain): a plain data property whose function has the digest; every object of the
     walk without it gets an ABSENT fact and its prototype link a PROTO fact, the holder a METHOD fact. 1 with the function (owned) */
  fprintf(o, "static int rg_ml_%s(JSContext *ctx, JSValue start, const char *name, const uint8_t *dg, JSValue *out)\n{\n", h);
  fprintf(o, "  JSValue cur = JS_DupValue(ctx, start), nx; JSAtom a = JS_NewAtom(ctx, name); int i, ok = 0;\n");
  fprintf(o, "  for (i = 0; i < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); i++) {\n    JSPropertyDescriptor d; int r = JS_GetOwnProperty(ctx, &d, cur, a);\n");
  fprintf(o, "    if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); break; }\n");
  fprintf(o, "    if (r > 0) { uint8_t g_[16]; JSAotFact *m_; JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter);\n");
  fprintf(o, "      if ((d.flags & JS_PROP_GETSET) || !qjs_aot_function_digest(d.value, g_) || memcmp(g_, dg, 16) != 0) { JS_FreeValue(ctx, d.value); break; }\n");
  fprintf(o, "      m_ = qjs_aot_fact_method(ctx, cur, a, d.value, NULL); if (m_ == NULL) { JS_FreeValue(ctx, d.value); break; }\n");
  fprintf(o, "      qjs_aot_fact_depend64(m_, &rg_fw_%s, 1); *out = d.value; ok = 1; break; }\n", h);
  fprintf(o, "    nx = rg_gpt(ctx, cur);\n    { JSAotFact *g_ = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, NULL, 0), *p_;\n");
  fprintf(o, "      if (g_ == NULL || qjs_aot_fact_absent(ctx, g_, a) != 0 || qjs_aot_fact_validate(ctx, g_) != 1 || (p_ = qjs_aot_fact_proto_is(ctx, cur, nx)) == NULL) { JS_FreeValue(ctx, nx); break; }\n");
  fprintf(o, "      qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); }\n", h, h);
  fprintf(o, "    JS_FreeValue(ctx, cur); cur = nx;\n  }\n  JS_FreeValue(ctx, cur); JS_FreeAtom(ctx, a);\n  return ok;\n}\n");

  /* `name` is on no object of the chain from `start` (start itself first): every object of the walk gets an ABSENT fact and its prototype link a PROTO fact. 1 when the chain ends */
  fprintf(o, "static int rg_ab_%s(JSContext *ctx, JSValue start, const char *name)\n{\n", h);
  fprintf(o, "  JSValue cur = JS_DupValue(ctx, start), nx; JSAtom a = JS_NewAtom(ctx, name); int i, ok = 0;\n");
  fprintf(o, "  for (i = 0; i < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); i++) {\n    JSAotFact *g_ = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, NULL, 0), *p_;\n    nx = rg_gpt(ctx, cur);\n");
  fprintf(o, "    if (g_ == NULL || qjs_aot_fact_absent(ctx, g_, a) != 0 || qjs_aot_fact_validate(ctx, g_) != 1 || (p_ = qjs_aot_fact_proto_is(ctx, cur, nx)) == NULL) { JS_FreeValue(ctx, nx); break; }\n");
  fprintf(o, "    qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1);\n", h, h);
  fprintf(o, "    JS_FreeValue(ctx, cur); cur = nx;\n    if (!JS_IsObject(cur)) { ok = 1; break; }\n  }\n  JS_FreeValue(ctx, cur); JS_FreeAtom(ctx, a);\n  return ok;\n}\n");

  /* the getter of the accessor `name` found from `start`: as rg_ml_, with an accessor property whose getter has the digest (a GETTER fact on the holder) */
  fprintf(o, "static int rg_gl_%s(JSContext *ctx, JSValue start, const char *name, const uint8_t *dg, JSValue *out)\n{\n", h);
  fprintf(o, "  JSValue cur = JS_DupValue(ctx, start), nx; JSAtom a = JS_NewAtom(ctx, name); int i, ok = 0;\n");
  fprintf(o, "  for (i = 0; i < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); i++) {\n    JSPropertyDescriptor d; int r = JS_GetOwnProperty(ctx, &d, cur, a);\n");
  fprintf(o, "    if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); break; }\n");
  fprintf(o, "    if (r > 0) { JSAotFact *m_; JS_FreeValue(ctx, d.value); JS_FreeValue(ctx, d.setter);\n");
  fprintf(o, "      if (!(d.flags & JS_PROP_GETSET) || !JS_IsFunction(ctx, d.getter)) { JS_FreeValue(ctx, d.getter); break; }\n");
  fprintf(o, "      m_ = qjs_aot_fact_getter(ctx, cur, a, d.getter, dg); if (m_ == NULL) { JS_FreeValue(ctx, d.getter); break; }\n");
  fprintf(o, "      qjs_aot_fact_depend64(m_, &rg_fw_%s, 1); *out = d.getter; ok = 1; break; }\n", h);
  fprintf(o, "    nx = rg_gpt(ctx, cur);\n    { JSAotFact *g_ = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, NULL, 0), *p_;\n");
  fprintf(o, "      if (g_ == NULL || qjs_aot_fact_absent(ctx, g_, a) != 0 || qjs_aot_fact_validate(ctx, g_) != 1 || (p_ = qjs_aot_fact_proto_is(ctx, cur, nx)) == NULL) { JS_FreeValue(ctx, nx); break; }\n");
  fprintf(o, "      qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); }\n", h, h);
  fprintf(o, "    JS_FreeValue(ctx, cur); cur = nx;\n  }\n  JS_FreeValue(ctx, cur); JS_FreeAtom(ctx, a);\n  return ok;\n}\n");

  fprintf(o, "static int rg_init_%s(JSContext *ctx)\n{\n  JSValue gv = JS_GetGlobalObject(ctx), F = JS_UNDEFINED, P = JS_UNDEFINED, fv = JS_UNDEFINED, cur = JS_UNDEFINED, nx = JS_UNDEFINED;\n  int ok = 0;\n  const char *rg_dbg_nm = \"\", *rg_dbg_cls = \"\"; (void)rg_dbg_nm; (void)rg_dbg_cls;\n  (void)F; (void)P; (void)fv; (void)cur; (void)nx;\n"
             "  /* the unit's teardown releases what an init holds (class shapes, functions) for the runtime it has recorded: a region may be the first holder */\n"
             "  if (q2_cc_rt == NULL) q2_cc_rt = JS_GetRuntime(ctx);\n", h);
  /* globals read as values */
  for (q = 0; q < c->ngv; q++) {
    fprintf(o, "  rgga_%s[%d] = (uint32_t)JS_NewAtom(ctx, ", h, q); rg_cstr(o, c->gv[q]); fprintf(o, ");\n");
  }
  for (q = 0; q < c->nbna; q++) {
    fprintf(o, "  if (rg_bna_%s[%d] == 0) rg_bna_%s[%d] = (uint32_t)JS_NewAtom(ctx, ", h, q, h, q); rg_cstr(o, c->bna[q]); fprintf(o, ");\n");
  }
  /* constant paths */
  for (q = 0; q < c->ncp; q++) {
    fprintf(o, "  /* %s", c->cp[q][0]); for (j = 1; j < c->cpn[q]; j++) fprintf(o, ".%s", c->cp[q][j]); fprintf(o, " */\n");
    fprintf(o, "  if (!rg_dat_%s(ctx, gv, ", h); rg_cstr(o, c->cp[q][0]); fprintf(o, ", &cur) || !rg_kx_%s(ctx, gv, ", h); rg_cstr(o, c->cp[q][0]); fprintf(o, ", cur))"); RG_FAIL_("path head");
    for (j = 1; j < c->cpn[q]; j++) {
      fprintf(o, "  nx = JS_UNDEFINED; if (!rg_dat_%s(ctx, cur, ", h); rg_cstr(o, c->cp[q][j]); fprintf(o, ", &nx) || !rg_kx_%s(ctx, cur, ", h); rg_cstr(o, c->cp[q][j]); fprintf(o, ", nx))"); RG_FAIL_("path link");
      fprintf(o, "  JS_FreeValue(ctx, cur); cur = nx; nx = JS_UNDEFINED;\n");
    }
    fprintf(o, "  if (JS_IsObject(cur)) { if ((rgp_o_%s[%d] = q2_fh_hold(ctx, cur, &rgp_o_%s[%d])) == NULL)", h, q, h, q); RG_FAIL_("path hold");
    fprintf(o, "    rgp_%s[%d] = JS_MKPTR(JS_TAG_OBJECT, rgp_o_%s[%d]); } else rgp_%s[%d] = cur;\n  JS_FreeValue(ctx, cur); cur = JS_UNDEFINED;\n", h, q, h, q, h, q);
    if (c->cphd[q] && getenv("QJS_AOT_REGION_NOPLAINDG") == NULL) {
      fprintf(o, "  { static const uint8_t pd_[16] = {");
      for (j = 0; j < 16; j++) fprintf(o, "%s%d", j ? ", " : "", c->cpdg[q][j]);
      fprintf(o, "}; uint8_t dg_[16]; if (JS_VALUE_GET_TAG(rgp_%s[%d]) != JS_TAG_OBJECT || !qjs_aot_function_digest(rgp_%s[%d], dg_) || memcmp(dg_, pd_, 16) != 0)", h, q, h, q); RG_FAIL_("expanded function");
      fprintf(o, "  }\n");
    }
    if (c->cpi[q]) { fprintf(o, "  if (" RG_KN("MATHBUILTIN") " == NULL && !q2_is_intr(rgp_%s[%d], %d, %d))", h, q, c->cpi[q] - 1, c->cpm[q]); RG_FAIL_("path is not the builtin"); }
    if (c->cpa[q]) {
      /* `G.apply(this, arguments)` of a forwarder calls G directly only if the `apply` it reads from G is the builtin: G has no own `apply`, its prototype is Function.prototype, whose `apply` is the engine's;
         all three are facts of the region's word */
      fprintf(o, "  if (JS_VALUE_GET_TAG(rgp_%s[%d]) != JS_TAG_OBJECT)", h, q); RG_FAIL_("forward target");
      fprintf(o, "  { JSValue x_ = rgp_%s[%d], pr_; JSAtom ca_; JSAotFact *g_, *p_;\n", h, q);
      fprintf(o, "    pr_ = rg_gpt(ctx, x_); fv = JS_UNDEFINED;\n    if (!rg_dat_%s(ctx, pr_, \"apply\", &fv) || !q2_is_fn_apply(fv)) { JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; goto out; }\n", h);
      fprintf(o, "    ca_ = JS_NewAtom(ctx, \"apply\");\n");
      fprintf(o, "    g_ = qjs_aot_fact_new(ctx, x_, JS_UNDEFINED, 0, NULL, 0); p_ = qjs_aot_fact_proto_is(ctx, x_, pr_);\n");
      fprintf(o, "    { JSAotFact *m_ = qjs_aot_fact_method(ctx, pr_, ca_, fv, NULL); int ok_ = g_ != NULL && p_ != NULL && m_ != NULL && qjs_aot_fact_absent(ctx, g_, ca_) == 0 && qjs_aot_fact_validate(ctx, g_) == 1;\n");
      fprintf(o, "      if (ok_) { qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); qjs_aot_fact_depend64(m_, &rg_fw_%s, 1); }\n", h, h, h);
      fprintf(o, "      JS_FreeAtom(ctx, ca_); JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED;\n      if (!ok_)"); RG_FAIL_("apply facts");
      fprintf(o, "    }\n  }\n");
    }
    if (c->cpk[q]) { fprintf(o, "  if (JS_VALUE_GET_TAG(rgp_%s[%d]) != JS_TAG_INT || JS_VALUE_GET_INT(rgp_%s[%d]) != %d)", h, q, h, q, (int)c->cpv[q]); RG_FAIL_("path constant"); }
  }
  /* functions bound without making the bound function: `bind` of the function is the builtin, the function's prototype, `length` and `name` are as bind reads them, and the body the calls expand is the function's */
  for (q = 0; q < c->nbnd; q++) {
    fprintf(o, "  { JSValue bf_ = rgp_%s[%d]; int bok_ = JS_IsObject(bf_);\n    fv = bok_ ? rg_rd(ctx, bf_, \"bind\") : JS_UNDEFINED;\n", h, c->bnd[q].cp);
    fprintf(o, "    bok_ = bok_ && qjs_aot_is_function_bind(fv) && rg_fx_%s(ctx, bf_, \"bind\", fv) && qjs_aot_fact_bind_target(ctx, bf_, &rg_fw_%s, 1);\n", h, h);
    if (c->bnd[q].hasdg) {
      int b_;
      fprintf(o, "    { static const uint8_t bd_[16] = {");
      for (b_ = 0; b_ < 16; b_++) fprintf(o, "%s%d", b_ ? ", " : "", c->bnd[q].dg[b_]);
      fprintf(o, "}; uint8_t dg_[16]; bok_ = bok_ && qjs_aot_function_digest(bf_, dg_) && memcmp(dg_, bd_, 16) == 0; }\n");
    }
    fprintf(o, "    JS_FreeValue(ctx, fv); fv = JS_UNDEFINED;\n    if (!bok_)"); RG_FAIL_("bound function");
    fprintf(o, "  }\n");
  }
  /* classes */
  for (k = 0; k < c->ncls; k++) {
    const RCls *K = &c->cls[k];
    fprintf(o, "  /* class %s (%d fields) */\n", K->ctor, K->nn);
    if (fs) fprintf(o, "  rg_dbg_cls = \"%s\";\n", K->ctor);
    {
      /* the class constructor is a global (`Vec`) or a constant path (`NS.Vec`): every link a data property under a watched fact */
      char pt_[48], *seg_[4], *d_;
      int ns_ = 0, js_;
      snprintf(pt_, sizeof(pt_), "%s", K->ctor);
      seg_[ns_++] = pt_;
      while (ns_ < 4 && (d_ = strchr(seg_[ns_ - 1], '.')) != NULL) { *d_ = 0; seg_[ns_++] = d_ + 1; }
      for (js_ = 0; js_ < ns_; js_++) {
        const char *hold_ = js_ == 0 ? "gv" : "cur", *dst_ = js_ == ns_ - 1 ? "F" : "nx";
        fprintf(o, "  if (!rg_dat_%s(ctx, %s, ", h, hold_); rg_cstr(o, seg_[js_]); fprintf(o, ", &%s) || JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT || !rg_kx_%s(ctx, %s, ", dst_, dst_, h, hold_); rg_cstr(o, seg_[js_]); fprintf(o, ", %s))", dst_); RG_FAIL_("class constructor");
        if (js_ < ns_ - 1) fprintf(o, "  JS_FreeValue(ctx, cur); cur = nx; nx = JS_UNDEFINED;\n");
      }
      if (ns_ > 1) fprintf(o, "  JS_FreeValue(ctx, cur); cur = JS_UNDEFINED;\n");
    }
    fprintf(o, "  qjs_aot_ctor_prepare(ctx, F);\n");
    if (K->need_layout) {
      /* a class made last has no later constructor closure to build its row (the unit builds a row when a closure of the same digest is created or constructs): ask for it now,
         before the class shape is made, so the shape carries the layout id */
      fprintf(o, "  { uint8_t ldg_[16]; int qjs_aot_layout_ctor(const uint8_t digest[16]); void qjs_aot_layout_fn_created(JSContext *ctx, JSValue fn, const uint8_t digest[16]);\n");
      fprintf(o, "    if (qjs_aot_function_digest(F, ldg_) && qjs_aot_layout_ctor(ldg_)) qjs_aot_layout_fn_created(ctx, F, ldg_); }\n");
    }
    fprintf(o, "  if (!rg_dat_%s(ctx, F, \"prototype\", &P) || JS_VALUE_GET_TAG(P) != JS_TAG_OBJECT || !rg_kx_%s(ctx, F, \"prototype\", P))", h, h); RG_FAIL_("class prototype");
    fprintf(o, "  { uint32_t at_[%d]; int i_; void *sh_;\n", K->nn > 0 ? K->nn : 1);
    for (j = 0; j < K->nn; j++) rg_emit_class_atom(o, K->names[j], j, "F", fs, "P");
    fprintf(o, "    sh_ = qjs_aot_class_shape(ctx, P, at_, %d);\n    for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]);\n", K->nn, K->nn);
    fprintf(o, "    if (sh_ == NULL || q2_phn >= Q2_PH_MAX)"); RG_FAIL_("class shape");
    fprintf(o, "    q2_ph[q2_phn++] = sh_; rk_s_%s[%d] = sh_; }\n", h, k);
    if (getenv("QJS_AOT_REGION_SHAPECHECK") != NULL && K->nn == 0) {}
    if (getenv("QJS_AOT_REGION_SHAPECHECK") != NULL) {
      /* a debug probe (runs the constructor): an instance made by the engine must have the class shape */
      fprintf(o, "  { JSValue i_ = JS_CallConstructor(ctx, F, 0, NULL); if (JS_IsException(i_)) JS_FreeValue(ctx, JS_GetException(ctx)); else { const void *is_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(i_) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n");
      fprintf(o, "    fprintf(stderr, \"shapecheck %s %%s: instance %%p class %%p props %%d/%%d\\n\", is_ == rk_s_%s[%d] ? \"SAME\" : \"DIFFERENT\", is_, rk_s_%s[%d], *(const int *)((const unsigned char *)is_ + QJS_AOT_OFF_JSSHAPE_PROP_COUNT), *(const int *)((const unsigned char *)rk_s_%s[%d] + QJS_AOT_OFF_JSSHAPE_PROP_COUNT)); JS_FreeValue(ctx, i_); } }\n", K->ctor, h, k, h, k, h, k);
    }
    if (K->need_layout && getenv("QJS_AOT_REGION_NOLAYOUTDEP") == NULL) {   /* (the vkit knock-out drops the dependency and the receiver tests together) */
      /* fields of loaded instances are read at fixed slots with no check: an instance that leaves the class shape must break the word */
      fprintf(o, "  { unsigned id_ = *(const uint16_t *)((const unsigned char *)rk_s_%s[%d] + QJS_AOT_OFF_SHAPE_LAYOUT_ID);\n", h, k);
      fprintf(o, "    if (id_ == 0 || id_ > 63 || qjs_aot_layout_depend(ctx, id_, &rg_fw_%s, 1) != 1) {", h);
      if (fs) { fprintf(o, " fprintf(stderr, \"region init: class %%s has no layout for its fixed-slot reads (id %%u, layouts %%u)\\n\", "); rg_cstr(o, K->ctor); fprintf(o, ", id_, (unsigned)Q2_LAYOUT_COUNT);"); }
      fprintf(o, " goto out; } }\n");
      if (fs) fprintf(o, "  fprintf(stderr, \"region %s class %s layout %%u\\n\", (unsigned)*(const uint16_t *)((const unsigned char *)rk_s_%s[%d] + QJS_AOT_OFF_SHAPE_LAYOUT_ID));\n", h, K->ctor, h, k);
    }
    if (K->nsh > 1) {
      int sq;
      fprintf(o, "  /* the other shapes of class %s: each built from the prototype and its ordered fields, held; a transition (rk_tp_) is the shape one field shorter plus the atom rk_ta_ */\n", K->ctor);
      fprintf(o, "  rk_sx_%s[%d][0] = rk_s_%s[%d];\n", h, k, h, k);
      for (sq = 1; sq < K->nsh; sq++) {
        fprintf(o, "  { uint32_t at_[%d]; int i_; void *sh_;\n", K->ms.nn[sq] > 0 ? K->ms.nn[sq] : 1);
        for (j = 0; j < K->ms.nn[sq]; j++) { fprintf(o, "    at_[%d] = (uint32_t)JS_NewAtom(ctx, ", j); rg_cstr(o, K->ms.names[sq][j]); fprintf(o, ");\n"); }
        fprintf(o, "    sh_ = qjs_aot_class_shape(ctx, P, at_, %d);\n", K->ms.nn[sq]);
        if (K->ms.parent[sq] >= 0) fprintf(o, "    rk_ta_%s[%d][%d] = at_[%d];\n    for (i_ = 0; i_ < %d; i_++) if (i_ != %d) JS_FreeAtom(ctx, (JSAtom)at_[i_]);\n", h, k, sq, K->ms.nn[sq] - 1, K->ms.nn[sq], K->ms.nn[sq] - 1);
        else fprintf(o, "    for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]);\n", K->ms.nn[sq]);
        fprintf(o, "    if (sh_ == NULL || q2_phn >= Q2_PH_MAX)"); RG_FAIL_("class shape");
        fprintf(o, "    q2_ph[q2_phn++] = sh_; rk_sx_%s[%d][%d] = sh_; }\n", h, k, sq);
      }
    }
    for (q = 0; q < c->ndsh; q++) {
      const struct RDsh *D = &c->dsh[q];
      if (D->k != k) continue;
      fprintf(o, "  /* dispatch shape %d of class %s: its ordered fields, built from the prototype and held */\n  { uint32_t at_[%d]; int i_; void *sh_;\n", q, K->ctor, D->nn > 0 ? D->nn : 1);
      for (j = 0; j < D->nn; j++) { fprintf(o, "    at_[%d] = (uint32_t)JS_NewAtom(ctx, ", j); rg_cstr(o, D->names[j]); fprintf(o, ");\n"); }
      fprintf(o, "    sh_ = qjs_aot_class_shape(ctx, P, at_, %d);\n    for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]);\n", D->nn, D->nn);
      fprintf(o, "    if (sh_ == NULL || q2_phn >= Q2_PH_MAX)"); RG_FAIL_("dispatch shape");
      fprintf(o, "    q2_ph[q2_phn++] = sh_; rk_dx_%s[%d] = sh_; }\n", h, q);
    }
    fprintf(o, "  rk_p_%s[%d] = (JSObject *)JS_VALUE_GET_PTR(P);\n  JS_FreeValue(ctx, F); JS_FreeValue(ctx, P); F = P = JS_UNDEFINED;\n", h, k);
  }
  {
    /* the shapes of object literals (T13): built on Object.prototype, the prototype a fresh `{}` has */
    int any_ = 0;
    for (q = 0; q < c->ndsh; q++) if (c->dsh[q].k == -1) any_ = 1;
    if (any_) {
      fprintf(o, "  { JSValue t_ = JS_NewObject(ctx), op_ = JS_IsException(t_) ? JS_UNDEFINED : rg_gpt(ctx, t_); JS_FreeValue(ctx, t_);\n    if (JS_VALUE_GET_TAG(op_) != JS_TAG_OBJECT) { JS_FreeValue(ctx, op_); goto out; }\n");
      for (q = 0; q < c->ndsh; q++) {
        const struct RDsh *D = &c->dsh[q];
        if (D->k != -1) continue;
        fprintf(o, "    { uint32_t at_[%d]; int i_; void *sh_;\n", D->nn > 0 ? D->nn : 1);
        for (j = 0; j < D->nn; j++) { fprintf(o, "      at_[%d] = (uint32_t)JS_NewAtom(ctx, ", j); rg_cstr(o, D->names[j]); fprintf(o, ");\n"); }
        fprintf(o, "      sh_ = qjs_aot_class_shape(ctx, op_, at_, %d);\n      for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]);\n", D->nn, D->nn);
        fprintf(o, "      if (sh_ == NULL || q2_phn >= Q2_PH_MAX) { JS_FreeValue(ctx, op_); %s goto out; }\n", fs ? "fprintf(stderr, \"region init literal shape\\n\");" : "");
        fprintf(o, "      q2_ph[q2_phn++] = sh_; rk_dx_%s[%d] = sh_; }\n", h, q);
      }
      fprintf(o, "    JS_FreeValue(ctx, op_); }\n");
    }
  }
  /* dispatch arms */
  for (gi = 0; gi < c->ngd; gi++) {
    RGuard *G = &c->gd[gi];
    if (G->intr || !G->dispatch) continue;
    if (G->pmeth) continue;   /* bound from the receivers (rk_pmb_) */
    if (G->thru && G->sup > 0) continue;   /* a super target: bound after the constructs (rg_su_) */
    if (G->cid) {
      /* the function each arm's global holds, checked against the arm's body, held for the compare */
      for (t = 0; t < G->ntg; t++) {
        fprintf(o, "  { uint8_t dg_[16]; JSValue x_ = rgp_%s[%d];\n    if (!qjs_aot_function_digest(x_, dg_) || memcmp(dg_, (const uint8_t[16]){", h, G->cidq[t]);
        for (bi = 0; bi < 16; bi++) fprintf(o, "%s0x%02x", bi ? "," : "", G->tg[t]->digest[bi]);
        fprintf(o, "}, 16) != 0)"); RG_FAIL_("callee target");
        fprintf(o, "    if ((rg_tf_%s_%d[%d] = q2_fh_hold(ctx, x_, &rg_tf_%s_%d[%d])) == NULL)", h, gi, t, h, gi, t); RG_FAIL_("callee hold");
        fprintf(o, "  }\n");
      }
      continue;
    }
    if (G->thru) {
      /* X.call(...): X is the constant path's function, its `call` is the builtin through X's prototype chain, X has no own `call` */
      fprintf(o, "  { uint8_t dg_[16]; JSValue x_ = rgp_%s[%d], pr_; JSAtom ca_; JSAotFact *g_, *p_;\n", h, G->tcp);
      fprintf(o, "    if (!qjs_aot_function_digest(x_, dg_) || memcmp(dg_, (const uint8_t[16]){");
      for (bi = 0; bi < 16; bi++) fprintf(o, "%s0x%02x", bi ? "," : "", G->tg[0]->digest[bi]);
      fprintf(o, "}, 16) != 0)"); RG_FAIL_("call target");
      fprintf(o, "    pr_ = rg_gpt(ctx, x_); fv = JS_UNDEFINED;\n    if (!rg_dat_%s(ctx, pr_, \"call\", &fv) || !q2_is_fn_call(fv)) { JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; %s goto out; }\n", h,
              fs ? "fprintf(stderr, \"region init: call builtin\\n\");" : "");
      fprintf(o, "    ca_ = JS_NewAtom(ctx, \"call\");\n");
      fprintf(o, "    g_ = qjs_aot_fact_new(ctx, x_, JS_UNDEFINED, 0, NULL, 0); p_ = qjs_aot_fact_proto_is(ctx, x_, pr_);\n");
      fprintf(o, "    { JSAotFact *m_ = qjs_aot_fact_method(ctx, pr_, ca_, fv, NULL); int ok_ = g_ != NULL && p_ != NULL && m_ != NULL && qjs_aot_fact_absent(ctx, g_, ca_) == 0 && qjs_aot_fact_validate(ctx, g_) == 1;\n");
      fprintf(o, "      if (ok_) { qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); qjs_aot_fact_depend64(m_, &rg_fw_%s, 1); }\n", h, h, h);
      fprintf(o, "      JS_FreeAtom(ctx, ca_); JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED;\n      if (!ok_)"); RG_FAIL_("call facts");
      fprintf(o, "    }\n    if ((rg_tf_%s_%d[0] = q2_fh_hold(ctx, x_, &rg_tf_%s_%d[0])) == NULL)", h, gi, h, gi); RG_FAIL_("call hold");
      fprintf(o, "  }\n");
      continue;
    }
    for (t = 0; t < G->ntg; t++) {
      int kk = G->kcls[t];
      fprintf(o, "  /* .%s arm %d: %s */\n", G->method, t, G->crecv ? "a constant receiver" : c->cls[kk].ctor);
      if (!G->crecv) for (j = 0; j < c->cls[kk].nn; j++) if (strcmp(c->cls[kk].names[j], G->method) == 0) { fprintf(o, "  /* the method is shadowed by a field */\n"); RG_FAIL_("shadowed method"); }
      /* the arm is bound when the method found from the class's prototype is this arm's candidate (an arm of another candidate stays unbound) */
      fprintf(o, "  if (rg_%s_%s(ctx, %s", G->getter ? "gl" : "ml", h, G->crecv ? "rgp_" : "JS_MKPTR(JS_TAG_OBJECT, rk_p_");
      if (G->crecv) fprintf(o, "%s[%d]", h, G->tcp); else fprintf(o, "%s[%d])", h, kk);
      fprintf(o, ", "); rg_cstr(o, G->method); fprintf(o, ", (const uint8_t[16]){");
      for (bi = 0; bi < 16; bi++) fprintf(o, "%s0x%02x", bi ? "," : "", G->tg[t]->digest[bi]);
      fprintf(o, "}, &fv)) {\n");
      fprintf(o, "    rg_fv_%s_%d[%d] = q2_fh_hold(ctx, fv, &rg_fv_%s_%d[%d]); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED;\n    if (rg_fv_%s_%d[%d] == NULL)", h, gi, t, h, gi, t, h, gi, t); RG_FAIL_("method hold");
      {
        char co_[96], fail_[96];
        snprintf(co_, sizeof(co_), "rg_fv_%s_%d[%d]", h, gi, t);
        snprintf(fail_, sizeof(fail_), "{ %s goto out; }", fs ? "fprintf(stderr, \"region init fixed cell\\n\");" : "");
        rg_fc_emit_checks(c, o, co_, co_, fail_);
      }
      if (!G->crecv) fprintf(o, "    rk_sa_%s_%d[%d] = rk_s_%s[%d]; rg_kt_%s_%d = %d;\n", h, gi, t, h, kk, h, gi, t);
      fprintf(o, "  }\n");
      if (G->crecv) fprintf(o, "  if (rg_fv_%s_%d[%d] == NULL)", h, gi, t), RG_FAIL_("method");
      if (G->fwd && !G->crecv) {
        /* the forward `m.apply(this, arguments)` calls m directly only if the `apply` it reads from m is the builtin: m has no own `apply`, its prototype is Function.prototype, whose `apply`
           is the engine's. All three are facts of the region's word, so a change of any of them leaves the region (and invalidates it). Bound arms only. */
        fprintf(o, "  if (rg_fv_%s_%d[%d] != NULL) { JSValue x_ = JS_MKPTR(JS_TAG_OBJECT, rg_fv_%s_%d[%d]), pr_; JSAtom ca_; JSAotFact *g_, *p_;\n", h, gi, t, h, gi, t);
        fprintf(o, "    pr_ = rg_gpt(ctx, x_); fv = JS_UNDEFINED;\n    if (!rg_dat_%s(ctx, pr_, \"apply\", &fv) || !q2_is_fn_apply(fv)) { JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; %s goto out; }\n", h,
                fs ? "fprintf(stderr, \"region init: apply builtin\\n\");" : "");
        fprintf(o, "    ca_ = JS_NewAtom(ctx, \"apply\");\n");
        fprintf(o, "    g_ = qjs_aot_fact_new(ctx, x_, JS_UNDEFINED, 0, NULL, 0); p_ = qjs_aot_fact_proto_is(ctx, x_, pr_);\n");
        fprintf(o, "    { JSAotFact *m_ = qjs_aot_fact_method(ctx, pr_, ca_, fv, NULL); int ok_ = g_ != NULL && p_ != NULL && m_ != NULL && qjs_aot_fact_absent(ctx, g_, ca_) == 0 && qjs_aot_fact_validate(ctx, g_) == 1;\n");
        fprintf(o, "      if (ok_) { qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); qjs_aot_fact_depend64(m_, &rg_fw_%s, 1); }\n", h, h, h);
        fprintf(o, "      JS_FreeAtom(ctx, ca_); JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, fv); fv = JS_UNDEFINED;\n      if (!ok_)"); RG_FAIL_("apply facts");
        fprintf(o, "    }\n  }\n");
      }
    }
    /* every class of the call has its method bound by one of its arms */
    for (t = 0; t < G->ntg && !G->crecv; t++) {
      int t2, first = 1;
      for (t2 = 0; t2 < t; t2++) if (G->kcls[t2] == G->kcls[t]) break;
      if (t2 < t) continue;
      fprintf(o, "  if (");
      for (t2 = t; t2 < G->ntg; t2++) if (G->kcls[t2] == G->kcls[t]) { fprintf(o, "%srg_fv_%s_%d[%d] == NULL", first ? "" : " && ", h, gi, t2); first = 0; }
      fprintf(o, ")"); RG_FAIL_("method");
    }
  }
  /* the push/pop builtins: own data properties of the array prototype, the facts on the chain from a fresh array */
  if (any_intr || any_pop) {
    int w;
    for (w = 0; w < 2; w++) {
      if ((w == 0 && !any_intr) || (w == 1 && !any_pop)) continue;
      fprintf(o, "  { JSValue ar_ = JS_NewArray(ctx), pr_ = rg_gpt(ctx, ar_); fv = JS_UNDEFINED;\n");
      fprintf(o, "    int ok_ = JS_IsObject(pr_) && rg_dat_%s(ctx, pr_, \"%s\", &fv) && q2_builtin_is(fv, &%s, %d) && rg_fx_%s(ctx, ar_, \"%s\", fv);\n", h, w ? "pop" : "push", w ? "e_arrpop_fn" : "e_arrpush_fn", w, h, w ? "pop" : "push");
      fprintf(o, "    if (ok_) rg_p%c_%s = fv; JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, ar_);\n    if (!ok_)", w ? 'p' : 'f', h); RG_FAIL_("array builtin");
      fprintf(o, "  }\n");
    }
  }
  /* the string builtins read in place: own data properties of String.prototype, the engine's, with the facts on the chain from a string */
  for (q = 0; q < 3; q++) {
    const char *sn_ = rg_str_intrs[q][0], *si_ = rg_str_intrs[q][1];
    if (!(c->strintr & (1u << q))) continue;
    fprintf(o, "  { JSValue s_ = JS_NewString(ctx, \"a\"), pr_ = JS_IsException(s_) ? JS_UNDEFINED : rg_gpt(ctx, s_); fv = JS_UNDEFINED;\n");
    fprintf(o, "    int ok_ = JS_IsObject(pr_) && rg_dat_%s(ctx, pr_, \"%s\", &fv) && q2_is_intr(fv, %s, 0) && rg_fx_%s(ctx, s_, \"%s\", fv);\n", h, sn_, si_, h, sn_);
    fprintf(o, "    JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, s_);\n    if (!ok_)"); RG_FAIL_("string builtin");
    fprintf(o, "  }\n");
  }
  /* the array builtins whose loop the region runs: each is an own data property of the array prototype, the engine's, with the facts on the chain from a fresh array */
  for (q = 0; q < RG_NCBMETH; q++) {
    if (!(c->cbmeth & (1u << q))) continue;
    fprintf(o, "  { JSValue ar_ = JS_NewArray(ctx), pr_ = rg_gpt(ctx, ar_); fv = JS_UNDEFINED;\n");
    fprintf(o, "    int ok_ = JS_IsObject(pr_) && rg_dat_%s(ctx, pr_, \"%s\", &fv) && q2_builtin_is_m(fv, &%s, %d, %d) && rg_fx_%s(ctx, ar_, \"%s\", fv);\n", h, rg_cb_meths[q].name, rg_cb_meths[q].cache, rg_cb_meths[q].which, rg_cb_meths[q].special, h, rg_cb_meths[q].name);
    fprintf(o, "    JS_FreeValue(ctx, fv); fv = JS_UNDEFINED; JS_FreeValue(ctx, pr_); JS_FreeValue(ctx, ar_);\n    if (!ok_)"); RG_FAIL_("array builtin");
    fprintf(o, "  }\n");
  }
  /* constructs */
  for (q = 0; q < c->ncons; q++) {
    const RCons *K = &c->cons[q];
    if (K->kind == 2 || K->rslot || K->varcell) continue;
    fprintf(o, "  if (!rgc_ok_%s_%d && !rg_clearn_%s_%d(ctx))", h, q, h, q); RG_FAIL_("construct");
    {
      /* the learned constructor is the region's for good (the learner runs from here only): its fixed cells are checked here, after the constant paths */
      char co_[96], fo_[96], fail_[96];
      snprintf(co_, sizeof(co_), "(JSObject *)JS_VALUE_GET_PTR(rgc_f_%s_%d)", h, q);
      snprintf(fo_, sizeof(fo_), "(JSObject *)JS_VALUE_GET_PTR(rgc_f_%s_%d)", h, q);
      snprintf(fail_, sizeof(fail_), "{ %s goto out; }", fs ? "fprintf(stderr, \"region init fixed cell\\n\");" : "");
      rg_fc_emit_checks(c, o, co_, fo_, fail_);
    }
    if (K->kind == 0 && (K->direct || K->nlead > 0)) {
      const int np_ = K->direct ? K->nn : K->nlead;   /* the fields the object is made with */
      /* the region makes these objects itself: the engine's first-construct work (the unit's layout chain) is done here */
      fprintf(o, "  qjs_aot_ctor_prepare(ctx, rgc_f_%s_%d);\n", h, q);
      fprintf(o, "  P = JS_UNDEFINED; if (!rg_dat_%s(ctx, rgc_f_%s_%d, \"prototype\", &P) || JS_VALUE_GET_TAG(P) != JS_TAG_OBJECT)", h, h, q); RG_FAIL_("construct prototype");
      fprintf(o, "  { uint32_t at_[%d]; int i_;\n", np_ > 0 ? np_ : 1);
      for (j = 0; j < np_; j++) { char fx_[64]; snprintf(fx_, sizeof(fx_), "rgc_f_%s_%d", h, q); rg_emit_class_atom(o, K->names[j], j, fx_, fs, "P"); }
      fprintf(o, "    rgc_s_%s_%d = qjs_aot_class_shape(ctx, P, at_, %d);\n    for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]); }\n", h, q, np_, np_);
      fprintf(o, "  JS_FreeValue(ctx, P); P = JS_UNDEFINED;\n  if (rgc_s_%s_%d == NULL || q2_phn >= Q2_PH_MAX)", h, q); RG_FAIL_("construct shape");
      fprintf(o, "  q2_ph[q2_phn++] = rgc_s_%s_%d;\n", h, q);
      if (rg_img_ok(K)) fprintf(o, "  rg_imgok_%s_%d = (uint8_t)rg_img_build(ctx, rgc_s_%s_%d, %uu, rg_img_%s_%d, RGIMGW_%s_%d);\n", h, q, h, q, K->late ? rg_cons_cap(K) : 0u, h, q, h, q);
      if (getenv("QJS_AOT_REGION_SHAPECHECK") != NULL && K->direct) {
        fprintf(o, "  { JSValue i_ = JS_CallConstructor(ctx, rgc_f_%s_%d, 0, NULL); if (JS_IsException(i_)) JS_FreeValue(ctx, JS_GetException(ctx)); else { const void *is_ = *(const void *const *)((const char *)JS_VALUE_GET_PTR(i_) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n", h, q);
        fprintf(o, "    fprintf(stderr, \"shapecheck construct %s %%s: instance %%p class %%p\\n\", is_ == rgc_s_%s_%d ? \"SAME\" : \"DIFFERENT\", is_, rgc_s_%s_%d); JS_FreeValue(ctx, i_); } }\n", K->gname, h, q, h, q);
      }
    }
  }
  for (q = 0; q < c->nab; q++) {
    fprintf(o, "  if (rk_p_%s[%d] == NULL || !rg_ab_%s(ctx, JS_MKPTR(JS_TAG_OBJECT, rk_p_%s[%d]), ", h, c->ab[q].k, h, h, c->ab[q].k);
    rg_cstr(o, c->ab[q].name);
    fprintf(o, "))"); RG_FAIL_("absent field");
  }
  /* super targets: the method `super.key` of a held method is found from the prototype of the method's home object, the parent constructor of a derived constructor is the prototype of the
     constructor function; the link from the home object (or function) to that prototype is a fact of the word, as are the holder's property and the chain walked */
  for (q = 0; q < c->nsup; q++) {
    int bi2;
    char fail_[96];
    fprintf(o, "  /* super link %d: %s of %s */\n", q, c->sup[q].ctor ? "the parent constructor" : c->sup[q].key, c->sup[q].fn);
    fprintf(o, "  { JSValue home_ = %s, pr_ = JS_UNDEFINED, sf_ = JS_UNDEFINED; int sok_ = 0;\n", c->sup[q].ctor ? "JS_UNDEFINED" : "JS_UNDEFINED");
    fprintf(o, "    if (%s == NULL) goto sup_skip_%d;   /* an arm the init left unbound is never taken */\n", c->sup[q].fn, q);
    if (c->sup[q].ctor) {
      fprintf(o, "    home_ = JS_MKPTR(JS_TAG_OBJECT, %s); home_ = JS_DupValue(ctx, home_);\n", c->sup[q].fn);
      fprintf(o, "    pr_ = rg_gpt(ctx, home_);\n");
      fprintf(o, "    { uint8_t dg_[16]; if (JS_IsObject(pr_) && qjs_aot_function_digest(pr_, dg_) && memcmp(dg_, (const uint8_t[16]){");
      for (bi2 = 0; bi2 < 16; bi2++) fprintf(o, "%s0x%02x", bi2 ? "," : "", c->sup[q].dg[bi2]);
      fprintf(o, "}, 16) == 0) { sf_ = JS_DupValue(ctx, pr_); sok_ = 1; } }\n");
    } else {
      fprintf(o, "    home_ = qjs_aot_func_home(ctx, JS_MKPTR(JS_TAG_OBJECT, %s));\n", c->sup[q].fn);
      fprintf(o, "    if (JS_IsObject(home_)) { pr_ = rg_gpt(ctx, home_); if (JS_IsObject(pr_)) sok_ = rg_ml_%s(ctx, pr_, ", h);
      rg_cstr(o, c->sup[q].key);
      fprintf(o, ", (const uint8_t[16]){");
      for (bi2 = 0; bi2 < 16; bi2++) fprintf(o, "%s0x%02x", bi2 ? "," : "", c->sup[q].dg[bi2]);
      fprintf(o, "}, &sf_); }\n");
    }
    fprintf(o, "    if (sok_) { JSAotFact *p_ = qjs_aot_fact_proto_is(ctx, home_, pr_); if (p_ == NULL) sok_ = 0; else qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); }\n", h);
    fprintf(o, "    JS_FreeValue(ctx, home_); JS_FreeValue(ctx, pr_);\n");
    fprintf(o, "    if (!sok_) { JS_FreeValue(ctx, sf_); %s goto out; }\n", fs ? "fprintf(stderr, \"region init: super target\\n\");" : "");
    fprintf(o, "    rg_su_%s_%d = q2_fh_hold(ctx, sf_, &rg_su_%s_%d); JS_FreeValue(ctx, sf_);\n    if (rg_su_%s_%d == NULL) goto out; }\n  sup_skip_%d: ;\n", h, q, h, q, h, q, q);
    {
      char co_[96];
      snprintf(co_, sizeof(co_), "rg_su_%s_%d", h, q);
      snprintf(fail_, sizeof(fail_), "{ %s goto out; }", fs ? "fprintf(stderr, \"region init fixed cell\\n\");" : "");
      fprintf(o, "  if (%s != NULL) {\n", co_);
      rg_fc_emit_checks(c, o, co_, co_, fail_);
      fprintf(o, "  }\n");
    }
  }
  for (gi = 0; gi < c->ngd; gi++)
    if (c->gd[gi].sup > 0 && c->gd[gi].thru && c->gd[gi].dispatch) fprintf(o, "  rg_tf_%s_%d[0] = rg_su_%s_%d;\n", h, gi, h, c->gd[gi].sup - 1);
  if (c->ngl > 0) { fprintf(o, "  if (!rgk_ok_%s) rg_kfacts_%s(ctx);\n  if (!rgk_ok_%s)", h, h, h); RG_FAIL_("global constants"); }
  fprintf(o, "  if (!qjs_aot_facts_commit(ctx, &rg_fw_%s, 1))", h); RG_FAIL_("commit");
  fprintf(o, "  ok = 1;\n out:\n  JS_FreeValue(ctx, F); JS_FreeValue(ctx, P); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, cur); JS_FreeValue(ctx, nx); JS_FreeValue(ctx, gv);\n");
  fprintf(o, "  rg_ini_%s = (uint8_t)ok; rg_armed_%s = (uint8_t)ok;\n  return ok;\n}\n", h, h);
#undef RG_FAIL_
}

static void rg_emit_learners(RCtx *c) {
  FILE *out_ = c->o;
  /* the region's set-up reads objects it did not make: a Proxy among them is never read, its traps being code the program would not run here */
  fprintf(out_, "#ifndef RG_GPT_T\n#define RG_GPT_T 1\nstatic JSValue rg_gpt(JSContext *ctx, JSValue v) { return JS_IsProxy(v) ? JS_NULL : JS_GetPrototype(ctx, v); }\n#endif\n");
  /* obj.name as a read would give it, when a data property of the chain holds it (owned); undefined for an accessor, a Proxy on the way or a binding in its dead zone */
  fprintf(out_, "#ifndef RG_RD_T\n#define RG_RD_T 1\nstatic JSValue rg_rd(JSContext *ctx, JSValue obj, const char *name)\n{\n  JSValue cur = JS_DupValue(ctx, obj), nx, v = JS_UNDEFINED; JSAtom a = JS_NewAtom(ctx, name); int i;\n"
                "  for (i = 0; i < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); i++) {\n    JSPropertyDescriptor d; int r = JS_GetOwnProperty(ctx, &d, cur, a);\n"
                "    if (r < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); break; }\n"
                "    if (r > 0) { JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter); if ((d.flags & JS_PROP_GETSET) || JS_VALUE_GET_TAG(d.value) == JS_TAG_UNINITIALIZED) JS_FreeValue(ctx, d.value); else v = d.value; break; }\n"
                "    nx = rg_gpt(ctx, cur); JS_FreeValue(ctx, cur); cur = nx;\n  }\n  JS_FreeValue(ctx, cur); JS_FreeAtom(ctx, a);\n  return v;\n}\n#endif\n");
  if (getenv("QJS_AOT_REGION_VERIFY") != NULL) {
    fprintf(c->o, "static void rg_vf_%s(JSContext *ctx, JSValue v, const char *name, uint32_t off, int w, int pc, const char *fn)\n{\n", c->hex);
    fprintf(c->o, "  static int n_; const void *sh; uint32_t o2; JSAtom a; int ok;\n  if (JS_VALUE_GET_TAG(v) != JS_TAG_OBJECT) { if (n_++ < 20) fprintf(stderr, \"verify: %%s pc %%d .%%s: receiver tag %%d\\n\", fn, pc, name, (int)JS_VALUE_GET_TAG(v)); return; }\n");
    fprintf(c->o, "  sh = *(const void *const *)((const char *)JS_VALUE_GET_PTR(v) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n  a = JS_NewAtom(ctx, name);\n  ok = (w ? qjs_aot_shape_wslot : qjs_aot_shape_rslot)(sh, a, &o2); JS_FreeAtom(ctx, a);\n");
    fprintf(c->o, "  if ((!ok || o2 != off) && n_++ < 20) fprintf(stderr, \"verify: %%s pc %%d .%%s: expected off %%u, shape has %%s %%u\\n\", fn, pc, name, off, ok ? \"off\" : \"none\", o2);\n}\n");
  }

  if (rg_trust_on()) {
    /* the facts word of this region: bit 0 = every class layout and every method the dispatches resolved is as learned (patch 0432) */
    fprintf(c->o, "static uint64_t rg_fw_%s; static uint8_t rg_armed_%s;\n", c->hex, c->hex);
    /* one fact per (holder, name, kind): a re-learn of another shape of the same class chain adds none, so the word's dependents (and every commit's scan of them) stay few */
    fprintf(c->o, "static struct { void *o; uint32_t a; void *x; int k; } rg_fxc_%s[192]; static int rg_fxn_%s;\n", c->hex, c->hex);
    fprintf(c->o, "static int rg_fxh_%s(void *o, uint32_t a, void *x, int k) { int i; for (i = 0; i < rg_fxn_%s; i++) if (rg_fxc_%s[i].o == o && rg_fxc_%s[i].a == a && rg_fxc_%s[i].x == x && rg_fxc_%s[i].k == k) return 1; return 0; }\n", c->hex, c->hex, c->hex, c->hex, c->hex, c->hex);
    fprintf(c->o, "static void rg_fxa_%s(void *o, uint32_t a, void *x, int k) { if (rg_fxn_%s < 192) { rg_fxc_%s[rg_fxn_%s].o = o; rg_fxc_%s[rg_fxn_%s].a = a; rg_fxc_%s[rg_fxn_%s].x = x; rg_fxc_%s[rg_fxn_%s++].k = k; } }\n", c->hex, c->hex, c->hex, c->hex, c->hex, c->hex, c->hex, c->hex, c->hex, c->hex);
    fprintf(c->o, "static int rg_fx_%s(JSContext *ctx, JSValue recv, const char *mname, JSValue fv)\n{\n", c->hex);
    fprintf(c->o, "  JSValue cur = rg_gpt(ctx, recv);\n  JSAtom a = JS_NewAtom(ctx, mname);\n  int ok = 0, i;\n");
    fprintf(c->o, "  for (i = 0; i < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); i++) {\n    JSPropertyDescriptor d; int r = JS_GetOwnProperty(ctx, &d, cur, a);\n");
    fprintf(c->o, "    if (r > 0) { JSAotFact *g; JS_FreeValue(ctx, d.value); JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter);\n");
    fprintf(c->o, "      if (rg_fxh_%s(JS_VALUE_GET_PTR(cur), (uint32_t)a, JS_VALUE_GET_PTR(fv), 0)) { ok = 1; break; }\n", c->hex);
    fprintf(c->o, "      g = qjs_aot_fact_method(ctx, cur, a, fv, NULL); if (g != NULL) { qjs_aot_fact_depend64(g, &rg_fw_%s, 1); rg_fxa_%s(JS_VALUE_GET_PTR(cur), (uint32_t)a, JS_VALUE_GET_PTR(fv), 0); ok = 1; } else if (getenv(\"QJS_AOT_FASTSTATS\")) fprintf(stderr, \"fx: fact_method NULL %%s at depth %%d\\n\", mname, i); break; }\n", c->hex, c->hex);
    fprintf(c->o, "    if (r < 0) { if (getenv(\"QJS_AOT_FASTSTATS\")) fprintf(stderr, \"fx: getownprop error %%s depth %%d\\n\", mname, i); break; }\n");
    fprintf(c->o, "    if (rg_fxh_%s(JS_VALUE_GET_PTR(cur), (uint32_t)a, NULL, 1)) { JSValue nx = rg_gpt(ctx, cur); JS_FreeValue(ctx, cur); cur = nx; continue; }\n", c->hex);
    fprintf(c->o, "    { JSValue nx = rg_gpt(ctx, cur); JSAotFact *g = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, NULL, 0);\n");
    fprintf(c->o, "      if (g == NULL || qjs_aot_fact_absent(ctx, g, a) != 0 || qjs_aot_fact_validate(ctx, g) != 1) { if (getenv(\"QJS_AOT_FASTSTATS\")) fprintf(stderr, \"fx: absent fact failed %%s depth %%d g=%%d state=%%d\\n\", mname, i, g != NULL, g ? qjs_aot_fact_state(g) : -9); JS_FreeValue(ctx, nx); break; }\n");
    fprintf(c->o, "      qjs_aot_fact_depend64(g, &rg_fw_%s, 1);\n", c->hex);
    fprintf(c->o, "      { JSAotFact *p = qjs_aot_fact_proto_is(ctx, cur, nx); if (p == NULL) { JS_FreeValue(ctx, nx); break; } qjs_aot_fact_depend64(p, &rg_fw_%s, 1); }\n", c->hex);
    fprintf(c->o, "      rg_fxa_%s(JS_VALUE_GET_PTR(cur), (uint32_t)a, NULL, 1);\n", c->hex);
    fprintf(c->o, "      JS_FreeValue(ctx, cur); cur = nx; }\n  }\n");
    fprintf(c->o, "  JS_FreeValue(ctx, cur); JS_FreeAtom(ctx, a);\n  return ok;\n}\n");
  }

  if (rg_trust_on() && c->ngl > 0) {
    int q;
    fprintf(c->o, "static JSValue rgk_%s[%d]; static JSObject *rgk_ho_%s[%d]; static JSValue rgkh_%s[%d]; static JSObject *rgkh_o_%s[%d]; static uint8_t rgk_ok_%s, rgk_try_%s;\n", c->hex, c->ngl, c->hex, c->ngl, c->hex, c->ngl, c->hex, c->ngl, c->hex, c->hex);
    fprintf(c->o, "static void rg_kfacts_%s(JSContext *ctx)\n{\n  JSValue gv_ = JS_GetGlobalObject(ctx), gh_, dv_, fv_; JSAtom ga_, fa_; JSAotFact *k_; int ok_ = 1; JSValue val_[%d], dvh_[%d];\n  if (rgk_ok_%s) return;\n  rgk_try_%s++;\n", c->hex, c->ngl, c->ngl, c->hex, c->hex);
    for (q = 0; q < c->ngl; q++) {
      fprintf(c->o, "  gh_ = qjs_aot_global_holder(ctx, gv_, "); rg_cstr(c->o, c->gl[q].g); fprintf(c->o, ");\n");
      fprintf(c->o, "  dv_ = rg_rd(ctx, gh_, "); rg_cstr(c->o, c->gl[q].g);
      if (c->gl[q].f[0]) { fprintf(c->o, "); fv_ = JS_IsObject(dv_) ? rg_rd(ctx, dv_, "); rg_cstr(c->o, c->gl[q].f); fprintf(c->o, ") : JS_UNDEFINED;\n"); }
      else fprintf(c->o, "); fv_ = JS_UNDEFINED;\n");
      fprintf(c->o, "  val_[%d] = fv_;\n  if (ok_ && JS_IsObject(dv_) && %s) {\n", q, c->gl[q].f[0] ? "JS_VALUE_GET_TAG(fv_) == JS_TAG_INT" : "1");
      fprintf(c->o, "    ga_ = JS_NewAtom(ctx, "); rg_cstr(c->o, c->gl[q].g); fprintf(c->o, "); fa_ = JS_NewAtom(ctx, "); rg_cstr(c->o, c->gl[q].f); fprintf(c->o, ");\n");
      fprintf(c->o, "    k_ = qjs_aot_fact_new(ctx, gh_, JS_UNDEFINED, 0, &ga_, 0); if (k_ != NULL && qjs_aot_fact_expect(ctx, k_, ga_, dv_) == 0 && qjs_aot_fact_validate(ctx, k_) == 1) qjs_aot_fact_depend64(k_, &rg_fw_%s, 1); else ok_ = 0;\n", c->hex);
      if (c->gl[q].f[0]) fprintf(c->o, "    k_ = qjs_aot_fact_new(ctx, dv_, JS_UNDEFINED, 0, &fa_, 0); if (k_ != NULL && qjs_aot_fact_expect(ctx, k_, fa_, fv_) == 0 && qjs_aot_fact_validate(ctx, k_) == 1) qjs_aot_fact_depend64(k_, &rg_fw_%s, 1); else ok_ = 0;\n", c->hex);
      fprintf(c->o, "    JS_FreeAtom(ctx, ga_); JS_FreeAtom(ctx, fa_);\n  } else ok_ = 0;\n  dvh_[%d] = dv_;\n", q);
    }
    fprintf(c->o, "  JS_FreeValue(ctx, gv_);\n  if (ok_ && qjs_aot_facts_commit(ctx, &rg_fw_%s, 1)) { ", c->hex);
    for (q = 0; q < c->ngl; q++) {
      fprintf(c->o, "rgk_%s[%d] = val_[%d]; ", c->hex, q, q);
      /* (the function and the object it is read from are borrowed from the facts, which hold them while the word is valid; the function an exit builds a frame
         from is the one a thru-call held at learn time, rg_tf. Holding these two as well from here made the runtime's teardown assertion fail: not understood) */
    }
    /* the objects the globals name (the register of the global read is part of an exit's frame state) are held too */
    for (q = 0; q < c->ngl; q++) fprintf(c->o, "rgkh_%s[%d] = dvh_[%d]; ", c->hex, q, q);
    fprintf(c->o, "if (ok_) { rgk_ok_%s = 1; rg_armed_%s = 1; } }\n", c->hex, c->hex);
    /* the values read are owned: kept only when they were bound (ints, no reference), released otherwise */
    for (q = 0; q < c->ngl; q++) fprintf(c->o, "  if (!rgk_ok_%s) JS_FreeValue(ctx, val_[%d]);\n", c->hex, q);
    for (q = 0; q < c->ngl; q++) fprintf(c->o, "  JS_FreeValue(ctx, dvh_[%d]);\n", q);
    fprintf(c->o, "}\n");
  }
  FILE *o = c->o;
  int gi, t, k;
  if (rg_trust_on()) rg_emit_images(c);
  if (c->ncons > 0) {
    int ki;
    fprintf(o, "static int rg_data_%s(JSContext *ctx, JSValue obj, const char *name, JSValue *out)\n{\n  JSPropertyDescriptor d; JSAtom a; int r;\n", c->hex);
    fprintf(o, "  if (!JS_IsObject(obj) || JS_IsProxy(obj)) return 0;\n  obj = qjs_aot_global_holder(ctx, obj, name);   /* a top-level let, const or class: the lexical object, which a global read consults first */\n  a = JS_NewAtom(ctx, name); r = JS_GetOwnProperty(ctx, &d, obj, a); JS_FreeAtom(ctx, a);\n  if (r <= 0) return 0;\n");
    fprintf(o, "  JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter);\n  if ((d.flags & JS_PROP_GETSET) || JS_VALUE_GET_TAG(d.value) == JS_TAG_UNINITIALIZED) { JS_FreeValue(ctx, d.value); return 0; }   /* a binding in its temporal dead zone: the init fails, the generic body raises the ReferenceError */\n  *out = d.value;\n  return 1;\n}\n");
    for (ki = 0; ki < c->ncons; ki++) {
      const RCons *K = &c->cons[ki];
      const char *h = c->hex;
      if (K->kind == 2 || K->rslot) continue;
      int fs_ = getenv("QJS_AOT_FASTSTATS") != NULL, ni;
      fprintf(o, "static JSValue rgc_f_%s_%d; static JSObject *rgc_fo_%s_%d; static JSAtom rgc_at_%s_%d[32]; static uint8_t rgc_ok_%s_%d, rgc_try_%s_%d;\n", h, ki, h, ki, h, ki, h, ki, h, ki);
      fprintf(o, "static JSValue rgc_dv_%s_%d[16];   /* the prototype defaults a direct object starts with (primitives: no reference is held) */\n", h, ki);
      if (K->varcell) {
        if (K->kind == 0 && (K->direct || K->nlead > 0)) fprintf(o, "static void *rgc_s_%s_%d;\n", h, ki);
        fprintf(o, "static int rg_clearn_%s_%d(JSContext *ctx, JSValue fv_in)\n{\n", h, ki);
        fprintf(o, "  JSValue gv = JS_UNDEFINED, fv = JS_UNDEFINED, pv = JS_UNDEFINED, cur = JS_UNDEFINED, nx, hd[4] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED }; JSAtom ga, pa; JSAotFact *k_; int ok = 0, i, depth;\n");
        fprintf(o, "  if (rgc_try_%s_%d >= 4) return 0;\n  rgc_try_%s_%d++;\n  if (JS_VALUE_GET_TAG(fv_in) != JS_TAG_OBJECT) return 0;\n  fv = JS_DupValue(ctx, fv_in);\n", h, ki, h, ki);
        fprintf(o, "  { int z_; for (z_ = 0; z_ < 16; z_++) rgc_dv_%s_%d[z_] = JS_UNDEFINED; }\n  uint32_t dvs_ = 0; (void)dvs_;\n", h, ki);
      } else {
        fprintf(o, "static int rg_clearn_%s_%d(JSContext *ctx)\n{\n", h, ki);
        fprintf(o, "  JSValue gv = JS_UNDEFINED, fv = JS_UNDEFINED, pv = JS_UNDEFINED, cur = JS_UNDEFINED, nx, hd[4] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED }; JSAtom ga, pa; JSAotFact *k_; int ok = 0, i, depth;\n");
        fprintf(o, "  if (rgc_try_%s_%d >= 4) return 0;\n  rgc_try_%s_%d++;\n  gv = JS_GetGlobalObject(ctx);\n", h, ki, h, ki);
        fprintf(o, "  { int z_; for (z_ = 0; z_ < 16; z_++) rgc_dv_%s_%d[z_] = JS_UNDEFINED; }\n  uint32_t dvs_ = 0; (void)dvs_;\n", h, ki);
        {
          int np_ = K->npath > 0 ? K->npath : 1, li_;
          fprintf(o, "  hd[0] = qjs_aot_global_holder(ctx, gv, "); rg_cstr(o, K->npath > 0 ? K->path[0] : K->gname); fprintf(o, ");\n");
          for (li_ = 0; li_ < np_; li_++) {
            const char *dv_ = li_ == np_ - 1 ? "fv" : "nx";
            fprintf(o, "  if (!rg_data_%s(ctx, hd[%d], ", h, li_); rg_cstr(o, K->npath > 0 ? K->path[li_] : K->gname); fprintf(o, ", &%s) || JS_VALUE_GET_TAG(%s) != JS_TAG_OBJECT) goto out;\n", dv_, dv_);
            if (li_ < np_ - 1) fprintf(o, "  hd[%d] = nx;\n", li_ + 1);
          }
        }
      }
      if (K->kind == 1) {
        /* the builtin Array: a C function constructor that is the `constructor` of the prototype every array has */
        fprintf(o, "  if (*(const uint16_t *)((const unsigned char *)JS_VALUE_GET_PTR(fv) + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_C_FUNCTION || !JS_IsConstructor(ctx, fv)) goto out;\n");
        fprintf(o, "  { JSValue ap_ = JS_NewArray(ctx), pp_ = rg_gpt(ctx, ap_), cc_ = JS_UNDEFINED; int same_ = 0;\n");
        fprintf(o, "    if (JS_IsObject(pp_) && rg_data_%s(ctx, pp_, \"constructor\", &cc_)) same_ = JS_VALUE_GET_TAG(cc_) == JS_TAG_OBJECT && JS_VALUE_GET_PTR(cc_) == JS_VALUE_GET_PTR(fv);\n", h);
        fprintf(o, "    JS_FreeValue(ctx, cc_); JS_FreeValue(ctx, pp_); JS_FreeValue(ctx, ap_); if (!same_) goto out; }\n");
      } else {
        int bi;
        fprintf(o, "  { uint8_t dg_[16]; if (!qjs_aot_function_digest(fv, dg_) || ");
        for (bi = 0; bi < 16; bi++) fprintf(o, "%sdg_[%d] != 0x%02x", bi ? " || " : "", bi, K->tg->digest[bi]);
        fprintf(o, ") goto out; }\n");
        fprintf(o, "  if (!rg_data_%s(ctx, fv, \"prototype\", &pv) || !JS_IsObject(pv)) goto out;\n", h);
      }
      /* the global binding is the function (skipped for module-local closure-cell constructors, which check pointer equality at each construct) */
      if (!K->varcell) {
        int np_ = K->npath > 0 ? K->npath : 1, li_;
        for (li_ = 0; li_ < np_; li_++) {
          fprintf(o, "  ga = JS_NewAtom(ctx, "); rg_cstr(o, K->npath > 0 ? K->path[li_] : K->gname); fprintf(o, ");\n");
          fprintf(o, "  k_ = qjs_aot_fact_new(ctx, hd[%d], JS_UNDEFINED, 0, &ga, 0); i = k_ != NULL && qjs_aot_fact_expect(ctx, k_, ga, %s) == 0 && qjs_aot_fact_validate(ctx, k_) == 1;\n", li_, li_ == np_ - 1 ? "fv" : li_ == 0 ? "hd[1]" : li_ == 1 ? "hd[2]" : "hd[3]");
          fprintf(o, "  JS_FreeAtom(ctx, ga); if (!i) { %s goto out; } qjs_aot_fact_depend64(k_, &rg_fw_%s, 1);\n", fs_ ? "fprintf(stderr, \"region learn: path link fact\\n\");" : "", h);
        }
      }
      if (K->kind == 0) {
        /* F.prototype is the object learned, and the whole chain from it holds none of the fields the constructor adds */
        fprintf(o, "  pa = JS_NewAtom(ctx, \"prototype\");\n");
        fprintf(o, "  k_ = qjs_aot_fact_new(ctx, fv, JS_UNDEFINED, 0, &pa, 0); i = k_ != NULL && qjs_aot_fact_expect(ctx, k_, pa, pv) == 0 && qjs_aot_fact_validate(ctx, k_) == 1;\n");
        fprintf(o, "  JS_FreeAtom(ctx, pa); if (!i) { %s goto out; } qjs_aot_fact_depend64(k_, &rg_fw_%s, 1);\n", fs_ ? "fprintf(stderr, \"region learn: prototype fact\\n\");" : "", h);
        for (ni = 0; ni < K->nn; ni++) {
          fprintf(o, "  if (!rgc_at_%s_%d[%d]) { rgc_at_%s_%d[%d] = JS_NewAtom(ctx, ", h, ki, ni, h, ki, ni); rg_cstr(o, K->names[ni]); fprintf(o, "); }\n");
        }
        fprintf(o, "  cur = JS_DupValue(ctx, pv);\n  for (depth = 0; depth < 8 && JS_IsObject(cur) && !JS_IsProxy(cur); depth++) {\n");
        fprintf(o, "    k_ = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, NULL, 0);\n    if (k_ == NULL) goto out;\n");
        for (ni = 0; ni < K->nn; ni++) {
          fprintf(o, "    { JSPropertyDescriptor d_; int r_ = JS_GetOwnProperty(ctx, &d_, cur, rgc_at_%s_%d[%d]);\n", h, ki, ni);
          /* a field the prototype chain holds as a WRITABLE DATA property (a default such as `isHit: false` in the prototype literal): the constructor's `this.f = v` defines an own property over it
             exactly as it would with nothing there, so it is allowed under a fact that the property keeps this value (a change, a redefinition or a delete breaks the word). Anything else on the chain
             (an accessor, a read-only property) refuses. Reads of the field before its store are refused by the walk (it would see the default, the region's slot starts undefined). */
          fprintf(o, "      if (r_ < 0) { JS_FreeValue(ctx, JS_GetException(ctx)); goto out; }\n");
          /* a default the generator did not provide a slot value for (a direct object) is refused; a primitive only (nothing to hold) */
          fprintf(o, "      if (r_ > 0) { int okp_ = !(d_.flags & JS_PROP_GETSET) && (d_.flags & JS_PROP_WRITABLE)%s;\n", !K->direct ? "" : (K->pre & (1u << ni)) ? " && !JS_VALUE_HAS_REF_COUNT(d_.value)" : " && 0");
          fprintf(o, "        if (okp_) { JSAotFact *e_ = qjs_aot_fact_new(ctx, cur, JS_UNDEFINED, 0, &rgc_at_%s_%d[%d], 0); okp_ = e_ != NULL && qjs_aot_fact_expect(ctx, e_, rgc_at_%s_%d[%d], d_.value) == 0 && qjs_aot_fact_validate(ctx, e_) == 1; if (okp_%s) qjs_aot_fact_depend64(e_, &rg_fw_%s, 1); }\n", h, ki, ni, h, ki, ni, getenv("QJS_AOT_REGION_PDNOFACT") ? " && 0" : "", h);
          if (K->direct && (K->pre & (1u << ni))) fprintf(o, "        if (okp_ && !(dvs_ & %uu)) { dvs_ |= %uu; rgc_dv_%s_%d[%d] = d_.value; }\n", 1u << ni, 1u << ni, h, ki, ni);
          fprintf(o, "        JS_FreeValue(ctx, d_.value); JS_FreeValue(ctx, d_.getter); JS_FreeValue(ctx, d_.setter);\n");
          fprintf(o, "        if (!okp_) { %s goto out; } }\n", fs_ ? "fprintf(stderr, \"region learn: a field on the prototype chain is not a plain default\\n\");" : "");
          fprintf(o, "      else if (qjs_aot_fact_absent(ctx, k_, rgc_at_%s_%d[%d]) != 0) goto out; }\n", h, ki, ni);
        }
        fprintf(o, "    if (qjs_aot_fact_validate(ctx, k_) != 1) goto out;\n    qjs_aot_fact_depend64(k_, &rg_fw_%s, 1);\n", h);
        fprintf(o, "    nx = rg_gpt(ctx, cur);\n    { JSAotFact *p_ = qjs_aot_fact_proto_is(ctx, cur, nx); if (p_ == NULL) { JS_FreeValue(ctx, nx); goto out; } qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); }\n", h);
        fprintf(o, "    JS_FreeValue(ctx, cur); cur = nx;\n  }\n  if (JS_IsObject(cur)) goto out;\n");
      }
      fprintf(o, "  if (!qjs_aot_facts_commit(ctx, &rg_fw_%s, 1)) { %s goto out; }\n", h, fs_ ? "fprintf(stderr, \"region learn: construct facts refused\\n\");" : "");
      /* the region holds no reference to the function: the global binding owns it, and the fact above breaks before that changes */
      if (K->varcell) {
        if (K->kind == 0 && (K->direct || K->nlead > 0)) {
          int j_;
          const int np_ = K->direct ? K->nn : K->nlead;
          fprintf(o, "  qjs_aot_ctor_prepare(ctx, fv);\n");
          fprintf(o, "  { uint32_t at_[%d]; int i_;\n", np_ > 0 ? np_ : 1);
          for (j_ = 0; j_ < np_; j_++) { rg_emit_class_atom(o, K->names[j_], j_, "fv", fs_, "pv"); }
          fprintf(o, "    rgc_s_%s_%d = qjs_aot_class_shape(ctx, pv, at_, %d);\n    for (i_ = 0; i_ < %d; i_++) JS_FreeAtom(ctx, (JSAtom)at_[i_]); }\n", h, ki, np_, np_);
          fprintf(o, "  if (rgc_s_%s_%d == NULL || q2_phn >= Q2_PH_MAX) goto out;\n  q2_ph[q2_phn++] = rgc_s_%s_%d;\n", h, ki, h, ki);
          if (rg_img_ok(K)) fprintf(o, "  rg_imgok_%s_%d = (uint8_t)rg_img_build(ctx, rgc_s_%s_%d, %uu, rg_img_%s_%d, RGIMGW_%s_%d);\n", h, ki, h, ki, K->late ? rg_cons_cap(K) : 0u, h, ki, h, ki);
        }
        fprintf(o, "  { rgc_fo_%s_%d = q2_fh_hold(ctx, fv, &rgc_fo_%s_%d); if (rgc_fo_%s_%d == NULL) goto out; rgc_f_%s_%d = JS_MKPTR(JS_TAG_OBJECT, rgc_fo_%s_%d); }\n  rg_armed_%s = 1; rgc_ok_%s_%d = 1; ok = 1;\nout:\n", h, ki, h, ki, h, ki, h, ki, h, ki, h, h, ki);
      }
      else
        fprintf(o, "  rgc_f_%s_%d = fv; rg_armed_%s = 1; rgc_ok_%s_%d = 1; ok = 1;\nout:\n", h, ki, h, h, ki);
      fprintf(o, "  JS_FreeValue(ctx, cur); JS_FreeValue(ctx, pv); JS_FreeValue(ctx, fv); JS_FreeValue(ctx, hd[1]); JS_FreeValue(ctx, hd[2]); JS_FreeValue(ctx, hd[3]); JS_FreeValue(ctx, gv);\n  (void)nx; (void)ga; (void)pa;\n  return ok;\n}\n");
    }
  }
  if (rg_trust_on()) { rg_emit_init(c); return; }
  for (gi = 0; gi < c->ngd; gi++) {
    RGuard *G = &c->gd[gi];
    char hx[8][33];
    fprintf(o, "static const void *rg_sh_%s_%d[4]; static uint8_t rg_tg_%s_%d[4]; static uint8_t rg_n_%s_%d, rg_bad_%s_%d; static uint32_t rg_off_%s_%d[4][%d];\n", c->hex, gi, c->hex, gi, c->hex, gi, c->hex, gi, c->hex, gi, RG_MAXQ * 2);
    if (G->dispatch) for (t = 0; t < G->ntg; t++) rg_hexof(G->tg[t], hx[t]);
    fprintf(o, "static uint8_t rg_sk_%s_%d;\n", c->hex, gi);
    if (G->dispatch && !G->intr) fprintf(o, "static JSObject *rg_fv_%s_%d[%d];\n", c->hex, gi, RG_MAXT);
    if (G->thru) {
      /* `X.call(thisArg, ...)`: the value X is compared with the function object learned for each target. The learner takes X once: its digest is a target's, the `call`
         found through X's prototype chain is the engine's Function.prototype.call, and the chain's facts (and X having no own `call`, X's prototype link) are stated in
         the word. X is held by the unit (q2_fh_hold, released at runtime teardown): an exit builds the callee's frame from it, possibly after the facts broke. */
      int fs_ = getenv("QJS_AOT_FASTSTATS") != NULL, bi;
      fprintf(o, "static JSObject *rg_tf_%s_%d[%d];\n", c->hex, gi, RG_MAXT);
      fprintf(o, "static int rg_learn_%s_%d(JSContext *ctx, JSValue x)\n{\n  uint8_t dg_[16]; int t = -1, ok; JSValue fv = JS_UNDEFINED, pr; JSAtom a; JSAotFact *g_, *p_;\n", c->hex, gi);
      fprintf(o, "  if (JS_VALUE_GET_TAG(x) != JS_TAG_OBJECT || rg_bad_%s_%d >= 8 || !qjs_aot_function_digest(x, dg_)) return -1;\n", c->hex, gi);
      for (t = 0; t < G->ntg; t++) {
        fprintf(o, "  %sif (", t ? "else " : "");
        for (bi = 0; bi < 16; bi++) fprintf(o, "%sdg_[%d] == 0x%02x", bi ? " && " : "", bi, G->tg[t]->digest[bi]);
        fprintf(o, ") t = %d;\n", t);
      }
      fprintf(o, "  if (t < 0 || rg_tf_%s_%d[t] != NULL || q2_phn >= Q2_PH_MAX) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, gi, c->hex, gi, fs_ ? "fprintf(stderr, \"region learn: call target\\n\");" : "");
      /* (Function.prototype is a function object, which the shape walk does not accept: the engine's own property lookup, no code runs) */
      fprintf(o, "  a = JS_NewAtom(ctx, \"call\"); ok = 0; pr = rg_gpt(ctx, x);\n");
      fprintf(o, "  if (JS_IsObject(pr) && !JS_IsProxy(pr)) { JSPropertyDescriptor d_; if (JS_GetOwnProperty(ctx, &d_, pr, a) > 0) { JS_FreeValue(ctx, d_.getter); JS_FreeValue(ctx, d_.setter); fv = d_.value; ok = !(d_.flags & JS_PROP_GETSET) && q2_is_fn_call(fv); } }\n  JS_FreeValue(ctx, pr);\n");
      fprintf(o, "  if (ok) { ok = rg_fx_%s(ctx, x, \"call\", fv);\n", c->hex);
      fprintf(o, "    if (ok) { g_ = qjs_aot_fact_new(ctx, x, JS_UNDEFINED, 0, NULL, 0); if (g_ != NULL && qjs_aot_fact_absent(ctx, g_, a) == 0 && qjs_aot_fact_validate(ctx, g_) == 1) qjs_aot_fact_depend64(g_, &rg_fw_%s, 1); else ok = 0; }\n", c->hex);
      fprintf(o, "    if (ok) { pr = rg_gpt(ctx, x); p_ = qjs_aot_fact_proto_is(ctx, x, pr); JS_FreeValue(ctx, pr); if (p_ != NULL) qjs_aot_fact_depend64(p_, &rg_fw_%s, 1); else ok = 0; } }\n", c->hex);
      fprintf(o, "  JS_FreeAtom(ctx, a); JS_FreeValue(ctx, fv);\n");
      fprintf(o, "  if (!ok || !qjs_aot_facts_commit(ctx, &rg_fw_%s, 1) || (rg_tf_%s_%d[t] = q2_fh_hold(ctx, x, &rg_tf_%s_%d[t])) == NULL) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, c->hex, gi, c->hex, gi, c->hex, gi, fs_ ? "fprintf(stderr, \"region learn: call facts\\n\");" : "");
      fprintf(o, "  rg_armed_%s = 1;\n  return t;\n}\n", c->hex);
      continue;
    }
    if (G->intr == 2) continue;   /* an array builtin with a callback: no learner, the init binds its fact */
    if (G->intr) {
      /* the push or pop builtin on an array: the method found through the array's prototype must be the builtin, and the chain that leads to it is stated as facts */
      int fs_ = getenv("QJS_AOT_FASTSTATS") != NULL, pop_ = strcmp(G->method, "pop") == 0;
      fprintf(o, "static JSValue rg_pf_%s, rg_pp_%s;\n", c->hex, c->hex);
      fprintf(o, "static int rg_learn_%s_%d(JSContext *ctx, JSValue recv)\n{\n  JSAtom a; JSValue fv = JS_UNDEFINED, pr; JSPropertyDescriptor d; int ok = 0;\n", c->hex, gi);
      fprintf(o, "  if (JS_VALUE_GET_TAG(recv) != JS_TAG_OBJECT || rg_bad_%s_%d >= 8) return -1;\n", c->hex, gi);
      /* the method is an own data property of the array's prototype (found without running any code) */
      fprintf(o, "  pr = rg_gpt(ctx, recv); a = JS_NewAtom(ctx, \"%s\");\n", G->method);
      fprintf(o, "  if (JS_IsObject(pr) && !JS_IsProxy(pr) && JS_GetOwnProperty(ctx, &d, pr, a) > 0) { JS_FreeValue(ctx, d.getter); JS_FreeValue(ctx, d.setter); if (d.flags & JS_PROP_GETSET) JS_FreeValue(ctx, d.value); else { fv = d.value; ok = 1; } }\n");
      fprintf(o, "  JS_FreeAtom(ctx, a); JS_FreeValue(ctx, pr);\n");
      fprintf(o, "  if (!ok || !q2_builtin_is(fv, &%s, %d)) { JS_FreeValue(ctx, fv); rg_bad_%s_%d++; %s return -1; }\n", pop_ ? "e_arrpop_fn" : "e_arrpush_fn", pop_, c->hex, gi, fs_ ? "fprintf(stderr, \"region learn: the array method is not the builtin\\n\");" : "");
      fprintf(o, "  if (!rg_fx_%s(ctx, recv, \"%s\", fv) || !qjs_aot_facts_commit(ctx, &rg_fw_%s, 1)) { JS_FreeValue(ctx, fv); rg_bad_%s_%d++; %s return -1; }\n", c->hex, G->method, c->hex, c->hex, gi, fs_ ? "fprintf(stderr, \"region learn: array method facts refused\\n\");" : "");
      /* the helper compares the function it is handed with the engine's. The region holds no reference: Array.prototype owns the function and the fact
         above breaks, synchronously, before the property changes, and no entry reaches a push after that */
      fprintf(o, "  rg_p%c_%s = fv; JS_FreeValue(ctx, fv);\n  rg_armed_%s = 1;\n  return 0;\n}\n", pop_ ? 'p' : 'f', c->hex, c->hex);
      continue;
    }
    fprintf(o, "static int rg_learn_%s_%d(JSContext *ctx, JSValue recv)\n{\n", c->hex, gi);
    fprintf(o, "  const void *sh; uint32_t off; JSAtom a; int t = 0, ok = 1; JSValue fv = JS_UNDEFINED; (void)fv;\n");
    fprintf(o, "  if (JS_VALUE_GET_TAG(recv) != JS_TAG_OBJECT || rg_n_%s_%d >= 4 || rg_bad_%s_%d >= 8) { %s return -1; }\n", c->hex, gi, c->hex, gi, "");
    fprintf(o, "  sh = *(const void *const *)((const char *)JS_VALUE_GET_PTR(recv) + QJS_AOT_OFF_JSOBJECT_SHAPE);\n");
    if (G->dispatch) {
      fprintf(o, "  { a = JS_NewAtom(ctx, ");
      rg_cstr(o, G->method);
      fprintf(o, ");\n    ok = qjs_aot_shape_method(sh, a, &fv); JS_FreeAtom(ctx, a);\n    if (!ok) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, gi, getenv("QJS_AOT_FASTSTATS") != NULL ? "fprintf(stderr, \"region learn: method lookup failed\\n\");" : "");
      if (G->cls_mode) {
        /* the receiver's class: its prototype is the one the class's constructor (a global) has; the method found must be that class's target */
        fprintf(o, "    { JSValue gv_ = JS_GetGlobalObject(ctx), pr_ = rg_gpt(ctx, recv), c_, p_; uint8_t dg_[16]; t = -1;\n");
        for (t = 0; t < G->ntg; t++) {
          fprintf(o, "      c_ = rg_rd(ctx, qjs_aot_global_holder(ctx, gv_, ");
          rg_cstr(o, G->cls_ctor[t]);
          fprintf(o, "), ");
          rg_cstr(o, G->cls_ctor[t]);
          fprintf(o, "); p_ = JS_IsObject(c_) ? rg_rd(ctx, c_, \"prototype\") : JS_UNDEFINED;\n");
          fprintf(o, "      if (t < 0 && JS_IsObject(p_) && JS_IsObject(pr_) && JS_VALUE_GET_PTR(p_) == JS_VALUE_GET_PTR(pr_)) t = %d;\n", t);
          fprintf(o, "      JS_FreeValue(ctx, p_); JS_FreeValue(ctx, c_);\n");
        }
        fprintf(o, "      JS_FreeValue(ctx, gv_); JS_FreeValue(ctx, pr_);\n      if (t >= 0 && !qjs_aot_function_digest(fv, dg_)) t = -1;\n");
        fprintf(o, "      if (t >= 0) { int same_ = 0;\n");
        for (t = 0; t < G->ntg; t++) {
          int bi;
          fprintf(o, "        if (t == %d) same_ = ", t);
          for (bi = 0; bi < 16; bi++) fprintf(o, "%sdg_[%d] == 0x%02x", bi ? " && " : "", bi, G->tg[t]->digest[bi]);
          fprintf(o, ";\n");
        }
        fprintf(o, "        if (!same_) t = -1; } }\n");
      } else {
      fprintf(o, "    { uint8_t dg_[16]; t = -1;\n      if (qjs_aot_function_digest(fv, dg_)) {\n");
      for (t = 0; t < G->ntg; t++) {
        int bi;
        fprintf(o, "        %sif (", t ? "else " : "");
        for (bi = 0; bi < 16; bi++) fprintf(o, "%sdg_[%d] == 0x%02x", bi ? " && " : "", bi, G->tg[t]->digest[bi]);
        fprintf(o, ") t = %d;\n", t);
      }
      fprintf(o, "      } }\n");
      }
      fprintf(o, "    if (t < 0) { rg_bad_%s_%d++; %s return -1; } }\n", c->hex, gi, getenv("QJS_AOT_FASTSTATS") != NULL ? "fprintf(stderr, \"region learn: the method found is none of the targets\\n\");" : "");
    }
    /* The function object of the dispatch target, held at learn time: an exit inside the inlined callee builds the callee's frame from it, and by then the receiver
       may have another shape (the callee added a field), the method may have been replaced (the fact broke, the word is invalid and this very exit is the reaction,
       with the old function possibly freed by the replacing store). So the object is a counted reference of the unit (released at runtime teardown with the shape
       holds, q2_ph_release), kept per guard and target, first learned: callees with a variable area are refused, so the function object only identifies the frame. */
    if (G->dispatch) fprintf(o, "  if (rg_fv_%s_%d[t] == NULL) rg_fv_%s_%d[t] = q2_fh_hold(ctx, fv, &rg_fv_%s_%d[t]);\n", c->hex, gi, c->hex, gi, c->hex, gi);
    fprintf(o, "  switch (t) {\n");
    for (t = 0; t < (G->dispatch ? G->ntg : 1); t++) {
      int qn = 0;
      fprintf(o, "  case %d:\n", t);
      for (k = 0; k < G->ncommon; k++, qn++) {
        fprintf(o, "    a = JS_NewAtom(ctx, ");
        rg_cstr(o, G->common[k].name);
        fprintf(o, "); { int ok0_ = ok; ok = ok && %s(sh, a, &off); if (ok0_ && !ok && getenv(\"QJS_AOT_FASTSTATS\")) { const char *n_ = JS_AtomToCString(ctx, a); fprintf(stderr, \"region learn: field %%s not found (shape props %%d)\\n\", n_, (int)*(const int *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROP_COUNT)); } } JS_FreeAtom(ctx, a); rg_off_%s_%d[rg_n_%s_%d][%d] = off;\n", G->common[k].write ? "qjs_aot_shape_wslot" : "qjs_aot_shape_rslot", c->hex, gi, c->hex, gi, qn);
      }
      for (k = 0; k < G->nreq[t]; k++, qn++) {
        fprintf(o, "    a = JS_NewAtom(ctx, ");
        rg_cstr(o, G->req[t][k].name);
        fprintf(o, "); { int ok0_ = ok; ok = ok && %s(sh, a, &off); if (ok0_ && !ok && getenv(\"QJS_AOT_FASTSTATS\")) { const char *n_ = JS_AtomToCString(ctx, a); fprintf(stderr, \"region learn: field %%s not found (shape props %%d)\\n\", n_, (int)*(const int *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROP_COUNT)); } } JS_FreeAtom(ctx, a); rg_off_%s_%d[rg_n_%s_%d][%d] = off;\n", G->req[t][k].write ? "qjs_aot_shape_wslot" : "qjs_aot_shape_rslot", c->hex, gi, c->hex, gi, qn);
      }
      fprintf(o, "    break;\n");
    }
    fprintf(o, "  default: ok = 0;\n  }\n");
    fprintf(o, "  if (!ok || q2_phn >= Q2_PH_MAX) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, gi, getenv("QJS_AOT_FASTSTATS") != NULL ? "fprintf(stderr, \"region learn: a field is not where required (t=%d ok=%d phn=%d)\\n\", t, ok, q2_phn);" : "");
    if (rg_trust_on()) {
      int fs = getenv("QJS_AOT_FASTSTATS") != NULL;
      fprintf(o, "  { unsigned id_ = *(const uint16_t *)((const unsigned char *)sh + QJS_AOT_OFF_SHAPE_LAYOUT_ID);\n");
      if (getenv("QJS_AOT_REGION_UNSOUND_NOLAYOUT") != NULL) fprintf(o, "    if (id_ == 0) goto nolayout_;\n");
      fprintf(o, "    if (id_ == 0 || id_ > 63) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, gi, fs ? "fprintf(stderr, \"region learn: layout id %u (layouts %u, broken %llx, props %u/%u)\\n\", id_, (unsigned)Q2_LAYOUT_COUNT, (unsigned long long)Q2_LAYOUT_BROKEN(ctx), (unsigned)*(const uint16_t *)((const unsigned char *)sh + QJS_AOT_OFF_SHAPE_LAYOUT_ID), (unsigned)*(const int *)((const unsigned char *)sh + QJS_AOT_OFF_JSSHAPE_PROP_COUNT));" : "");
      fprintf(o, "    if (qjs_aot_layout_depend(ctx, id_, &rg_fw_%s, 1) != 1) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, c->hex, gi, fs ? "fprintf(stderr, \"region learn: layout depend\\n\");" : "");
      if (getenv("QJS_AOT_REGION_UNSOUND_NOLAYOUT") != NULL) fprintf(o, "    nolayout_:;\n");
      if (G->dispatch) { fprintf(o, "    if (!rg_fx_%s(ctx, recv, ", c->hex); rg_cstr(o, G->method); fprintf(o, ", fv)) { rg_bad_%s_%d++; %s return -1; }\n", c->hex, gi, fs ? "fprintf(stderr, \"region learn: method chain\\n\");" : ""); if (fs) fprintf(o, "    /* guard %d: %s */\n", gi, G->method); }
      fprintf(o, "    if (!qjs_aot_facts_commit(ctx, &rg_fw_%s, 1)) { rg_bad_%s_%d++; %s return -1; }\n    rg_armed_%s = 1; }\n", c->hex, c->hex, gi, fs ? "fprintf(stderr, \"region learn: commit refused\\n\");" : "", c->hex);
    }
    fprintf(o, "  q2_ph[q2_phn++] = qjs_aot_shape_hold(sh);\n  rg_sh_%s_%d[rg_n_%s_%d] = sh; rg_tg_%s_%d[rg_n_%s_%d] = (uint8_t)t; return rg_n_%s_%d++;\n}\n", c->hex, gi, c->hex, gi, c->hex, gi, c->hex, gi, c->hex, gi);
    if (G->dispatch) {
      /* the function object a receiver dispatches to, found again from its shape when an exit has to build the callee's frame (cold; the receiver has passed the guard, so the method is there) */
      { char pre_[160] = "";
        if (getenv("QJS_AOT_REGION_REFIND") == NULL) snprintf(pre_, sizeof(pre_), "if (rg_fv_%s_%d[t] != NULL) return rg_fv_%s_%d[t];\n  ", c->hex, gi, c->hex, gi);
        fprintf(o, "static JSObject *rg_fo_%s_%d(JSContext *ctx, JSValue recv, int t)\n{\n  JSValue fv = JS_UNDEFINED; JSAtom a;\n  (void)t; %s", c->hex, gi, pre_);
        fprintf(o, "a = JS_NewAtom(ctx, "); }
      rg_cstr(o, G->method);
      fprintf(o, ");\n  int ok = JS_VALUE_GET_TAG(recv) == JS_TAG_OBJECT && qjs_aot_shape_method(*(const void *const *)((const char *)JS_VALUE_GET_PTR(recv) + QJS_AOT_OFF_JSOBJECT_SHAPE), a, &fv);\n");
      fprintf(o, "  JS_FreeAtom(ctx, a);\n  if (!ok || JS_VALUE_GET_TAG(fv) != JS_TAG_OBJECT) { fprintf(stderr, \"region %s: no method at an exit\\n\"); abort(); }\n  return (JSObject *)JS_VALUE_GET_PTR(fv);\n}\n", c->hex);
    }
  }
}

/* The dry pass (before the unit's layouts are decided): the first walk of every region, recording the constructors of the classes whose layout a
   region's facts word would depend on. Region mode makes contracted layouts only for those (a layout costs the per-site backend checks). */
static int g_rg_dry;
static char g_rg_need[256][48];
static char g_rg_needdg[64][33];   /* constructors named by a path (`NS.P`): their layouts are wanted by the constructor function's digest */
static int g_rg_nneeddg;
static int g_rg_nneed;
/* ---- stack objects: the escape analysis ------------------------------------------------------------------------------------------------------------
   A construct of the region is made in the region's C frame (not the heap) when its object never leaves the region and is not live when its site runs again.
   The object is followed through the instance tree (moves, the receivers and arguments of inlined calls, field reads and writes); the one thing it may hold
   that is also followed is the Array its constructor stores in a field (`this.elms = new Array()`), used only by push, pop, length and element reads.
   Anything else (stored as a value, compared, returned, an argument or receiver of an out-of-line or unresolved call, an operation the analysis does not know)
   is an escape and the object stays on the heap. */
static int g_sr_line;
static int g_sr_at_n, g_sr_at_pc, g_sr_at_pos, g_sr_at_fline;
static int g_sr_wait;   /* set when a construct was refused only because its container is not decided yet */
static char g_sr_at_op[40], g_sr_at_fn[48];   /* the instance, pc and operand position of the use being checked (the first failure is reported with them) */
/* Whether every path from the entry of fn to the end of the function passes through instruction k's block (the block post-dominates the entry): a store there is made whenever the function runs to its end. */
static int sr_on_all_paths(const Q2Func *fn, int k) {
  int b, tb = -1, nb = fn->nblocks, top = 0, ok = 1;
  int *stk, *seen;
  for (b = 0; b < nb; b++) if (k >= fn->blocks[b].first_insn && k < fn->blocks[b].first_insn + fn->blocks[b].ninsns) tb = b;
  if (tb < 0 || nb <= 0) return 0;
  if (tb == 0) return 1;
  stk = malloc(sizeof(int) * (size_t)nb * 2); seen = calloc((size_t)nb, sizeof(int));
  if (stk == NULL || seen == NULL) { free(stk); free(seen); return 0; }
  stk[top++] = 0; seen[0] = 1;
  while (top > 0 && ok) {
    const Q2Block *B = &fn->blocks[stk[--top]];
    int sidx;
    if (B->nsucc == 0) { ok = 0; break; }
    for (sidx = 0; sidx < B->nsucc; sidx++) {
      int t = B->succ_block[sidx];
      if (t < 0 || t >= nb) { ok = 0; break; }
      if (t == tb || seen[t]) continue;
      seen[t] = 1; stk[top++] = t;
    }
  }
  free(stk); free(seen);
  return ok;
}
static void sr_vno_at(void *sp, int line, int n, int pc);
static int sr_no(int line, int n) { if (!g_sr_line) { g_sr_line = line; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj:   refused at line %d: instance %d pc %d position %d op %s in %s (js line %d)\n", line, g_sr_at_n, g_sr_at_pc, g_sr_at_pos, g_sr_at_op, g_sr_at_fn[0] ? g_sr_at_fn : "<anon>", g_sr_at_fline); } (void)n; return 0; }
typedef struct { RCtx *c; char arrname[40]; int arrinst, arrpc, arrfound; int fail, budget; int vis[256][3]; int nvis; int cinst, cpc, nmat, mat[4][5], nok, okinst[8]; unsigned long long okcnt[8]; const RCons *K; int latestore; int par, npar; char pfield[40]; int nst, stover; short st[64][4]; int vok, vstore, nvthis; unsigned vcov; short vthis[32]; int nls, ls[4][4]; int matacc[4], retmat; } RSR;
static void sr_vno_at(void *sp, int line, int n, int pc) {
  RSR *s = (RSR *)sp;
  if (s->vok && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "virtual:   not virtual at region.c:%d (instance %d pc %d)\n", line, n, pc);
  s->vok = 0;
}
static int sr_obj(RSR *s, int n, int v, int kind);
static unsigned rg_lent_pred_get(const char *hex);
static void rg_lent_assume(const char *callee, const char *caller, unsigned m);
/* A stack object handed to parameter `idx` of an out-of-line callee (instance j): allowed when that callee only reads the parameter (its lent mask) and the call is a direct native call; the site
   (instance, call instruction, value) is recorded, and after the whole object is known no alias of it may be live past the call (the callee may move the block to the heap). */
static int sr_lend_ok(RSR *s, int j, int idx, int n, int kidx, int v) {
  RInst *J = s->c->in[j];
  char hx[33];
  int q;
  if (getenv("QJS_AOT_REGION_NOLEND") != NULL || J->g == NULL || idx < 0 || idx > 7) return 0;
  rg_hexof(J->g, hx);
  if (!((rg_lent_pred_get(hx) >> idx) & 1)) return 0;
  for (q = 0; q < s->nls; q++) if (s->ls[q][0] == n && s->ls[q][1] == kidx && s->ls[q][2] == v) return 1;
  if (s->nls >= 4) return 0;
  s->ls[s->nls][0] = n; s->ls[s->nls][1] = kidx; s->ls[s->nls][2] = v; s->ls[s->nls][3] = idx;
  s->nls++;
  return 1;
}
/* An edge where the object may be moved to the heap instead of being an escape: the block runs rarely against the construct (a quarter or less of its count in the profile). The
   value must also be dead after the edge (checked once the whole object is known). */
unsigned long long qjs_aot_prof_pc_count(const uint8_t dg[16], int pc);
/* a moved object costs about a heap one plus the copy: a place the profile reaches a quarter of the times the object is made or less (raytrace's closest-hit `best = info`, 22%) */
static unsigned long long sr_mat_ratio(void) { const char *e = getenv("QJS_AOT_REGION_MATRATIO"); return e != NULL ? (unsigned long long)atoi(e) : 4ull; }
static int sr_accum_on(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_NOACCUM") == NULL; return v; }
/* The accumulator a move assigns into: a stack object of the root that the root returns, whose value the move's result joins (it flows over an edge into a parameter the accumulator reaches), with
   none of the accumulator's values used after the move. -1 when there is none. */
static int sr_acc_target(RSR *s, RInst *A, int n, int idx) {
  RCtx *c = s->c;
  const Q2Func *fn = &A->q;
  const Q2Insn *in = &fn->insns[idx];
  int k, b, sidx, j, w;
  if (!sr_accum_on() || n != 0 || in->ndef < 1) return -1;
  for (k = 0; k < c->ncons; k++) {
    const RCons *K = &c->cons[k];
    int found = 0;
    if (!K->stack || !K->accum || K->inst != 0 || K == s->K) continue;
    for (b = 0; b < fn->nblocks && !found; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (sidx = 0; sidx < B->nsucc && !found; sidx++) {
        const Q2Block *T = &fn->blocks[B->succ_block[sidx]];
        for (j = 0; j < B->nedge_args[sidx] && j < T->nparams && !found; j++)
          if ((int)B->edge_arg[sidx][j] == (int)in->def[0])
            for (w = 0; w < K->acn; w++) if (K->acv[w] == (int)T->param_val[j]) found = 1;
      }
    }
    if (!found) { if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj:   accumulator cons %d: the move at insn %d (value %d) does not reach its parameters\n", k, idx, (int)in->def[0]); continue; }
    for (w = 0; w < K->acn; w++) {
      int lv_;
      g_lw_param_kill = 1;
      lv_ = rg_live_walk(fn, idx + 1, (Q2ValueId)K->acv[w], -1);
      g_lw_param_kill = 0;
      if (lv_) { if (getenv("QJS_AOT_REGION_WHY")) { int vv_ = K->acv[w], bb_, ii_; fprintf(stderr, "stackobj:   accumulator cons %d: its value %d (block %d insn %d param %d) is used after the move at insn %d\n", k, vv_, fn->values[vv_].block, fn->values[vv_].insn, fn->values[vv_].param_of, idx);
          for (bb_ = 0; bb_ < fn->nblocks; bb_++) { const Q2Block *Bq_ = &fn->blocks[bb_]; int s_, j_; for (ii_ = Bq_->first_insn; ii_ < Bq_->first_insn + Bq_->ninsns; ii_++) { int u_; for (u_ = 0; u_ < fn->insns[ii_].nuse; u_++) if ((int)fn->insns[ii_].use[u_] == vv_) fprintf(stderr, "  use in block %d insn %d\n", bb_, ii_); } for (s_ = 0; s_ < Bq_->nsucc; s_++) for (j_ = 0; j_ < Bq_->nedge_args[s_]; j_++) if ((int)Bq_->edge_arg[s_][j_] == vv_) fprintf(stderr, "  edge arg block %d succ %d -> block %d arg %d\n", bb_, s_, Bq_->succ_block[s_], j_); } } return -1; }
    }
    return k;
  }
  return -1;
}
static int g_sr_nomat;   /* set during a walk that may not use the moves to the heap */
/* The moves of stack objects to the heap at rare places are opt-in (QJS_AOT_REGION_MAT=1): the engine's move costs more than the heap object it replaces, now that
   a region's class instance is a nursery cell (raytrace: 12.5G with moves, 11.7G without). A stack object that would need one is a heap object instead. */
static int sr_mat_on(void) { return getenv("QJS_AOT_REGION_MAT") != NULL && getenv("QJS_AOT_REGION_NOMAT") == NULL; }
/* Whether value `pv` is a parameter of the successor that a move on an edge (`mat`: kind 0, block, successor, the value moved) feeds with the moved value: the edge
   passes the heap object there (the migration rewrites the argument), so a use of the parameter after the edge sees the heap object, not the stack one. */
static int sr_mat_param(const Q2Func *fn, const int mat[5], int pv) {
  const Q2Block *B;
  const Q2Block *S;
  int k, sb;
  if (mat[1] != 0 || getenv("QJS_AOT_REGION_NOMATPARAM") != NULL) return 0;
  if (mat[2] < 0 || mat[2] >= fn->nblocks) return 0;
  B = &fn->blocks[mat[2]];
  if (mat[3] < 0 || mat[3] >= B->nsucc) return 0;
  sb = B->succ_block[mat[3]];
  if (sb < 0 || sb >= fn->nblocks || B->edge_arg == NULL || B->edge_arg[mat[3]] == NULL) return 0;
  S = &fn->blocks[sb];
  for (k = 0; k < S->nparams && k < B->nedge_args[mat[3]]; k++)
    if ((int)S->param_val[k] == pv && (int)B->edge_arg[mat[3]][k] == mat[4]) return 1;
  return 0;
}
static int sr_mat_edge(RSR *s, RInst *A, int n, int b, int sidx, int v) {
  const Q2Func *fn = &A->q;
  const Q2Block *B = &fn->blocks[b];
  unsigned long long cb, cc;
  int q;
  for (q = 0; q < s->nok && s->okinst[q] != n; q++) {}
  if (q == s->nok) return 0;   /* only where the object is held by this function's values alone: the construct's own instance and the callers it was returned to */
  if (g_sr_nomat || !sr_mat_on() || A->g == NULL || B->ninsns <= 0 || s->nmat >= 4 || A->ool) return 0;
  cb = qjs_aot_prof_pc_count(A->g->digest, fn->insns[B->first_insn + B->ninsns - 1].pc);
  cc = s->okcnt[q];   /* how often the object arrives in this function */
  if (cb == 0 || cc == 0 || cb * sr_mat_ratio() > cc) return 0;   /* a place the profile never ran is cold code (an exit), its frequency unknown */
  for (q = 0; q < s->nmat; q++) if (s->mat[q][0] == n && s->mat[q][1] == 0 && s->mat[q][2] == b && s->mat[q][3] == sidx && s->mat[q][4] == v) return 1;
  if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj:   edge of block %d in instance %d (%s): %llu times against %llu arrivals\n", b, n, A->g != NULL && A->g->name[0] ? A->g->name : "<anon>", cb, cc);
  s->mat[s->nmat][0] = n; s->mat[s->nmat][1] = 0; s->mat[s->nmat][2] = b; s->mat[s->nmat][3] = sidx; s->mat[s->nmat][4] = v;
  s->nmat++;
  return 1;
}
/* The same for a move (`best = info`): the result is the heap object. */
static int sr_mat_move(RSR *s, RInst *A, int n, int idx) {
  const Q2Func *fn = &A->q;
  const Q2Insn *in = &fn->insns[idx];
  unsigned long long cb, cc;
  int q, acc;
  for (q = 0; q < s->nok && s->okinst[q] != n; q++) {}
  if (q == s->nok || in->ndef < 1) return 0;
  if (g_sr_nomat || A->g == NULL || s->nmat >= 4 || A->ool) return 0;
  acc = sr_acc_target(s, A, n, idx);
  if (acc < 0 && !sr_mat_on()) return 0;   /* (an assignment into the accumulator moves nothing to the heap) */
  cb = qjs_aot_prof_pc_count(A->g->digest, in->pc);
  if (cb == 0 && getenv("QJS_AOT_REGION_NOMOVEBLK") == NULL) {
    /* a register move has no count of its own (the profile counts the instructions that record): the block it sits in runs as often, so its last instruction's count is the move's */
    int b_;
    for (b_ = 0; b_ < fn->nblocks; b_++) {
      const Q2Block *B_ = &fn->blocks[b_];
      if (idx >= B_->first_insn && idx < B_->first_insn + B_->ninsns && B_->ninsns > 0) { cb = qjs_aot_prof_pc_count(A->g->digest, fn->insns[B_->first_insn + B_->ninsns - 1].pc); break; }
    }
  }
  cc = s->okcnt[q];
  if (cb == 0 || cc == 0 || (acc < 0 && cb * sr_mat_ratio() > cc)) return 0;   /* a place the profile never ran is cold code (an exit), its frequency unknown */
  for (q = 0; q < s->nmat; q++) if (s->mat[q][0] == n && s->mat[q][1] == 1 && s->mat[q][2] == idx) return 1;
  if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj:   move at instance %d pc %d (%s): %llu times against %llu arrivals\n", n, in->pc, A->g != NULL && A->g->name[0] ? A->g->name : "<anon>", cb, cc);
  s->mat[s->nmat][0] = n; s->mat[s->nmat][1] = 1; s->mat[s->nmat][2] = idx; s->mat[s->nmat][3] = 0; s->mat[s->nmat][4] = (int)in->def[0];
  s->matacc[s->nmat] = acc + 1;
  s->nmat++;
  return 1;
}
static int sr_has_use(const Q2Insn *in, int v, int *pos) {
  int j;
  for (j = 0; j < in->nuse; j++) if ((int)in->use[j] == v) { *pos = j; return 1; }
  for (j = 0; j < in->win_n && in->win_val != NULL; j++) if ((int)in->win_val[j] == v) { *pos = 100 + j; return 1; }
  return 0;
}
/* Whether any alias of the container K0 (the ones its analysis followed) reads the field `nm`: such a read hands out whatever the field holds, and a field that holds a stack child is not a value
   that may flow on. */
static int sr_k_reads(RCtx *c, const RCons *K0, const char *nm) {
  int w;
  if (K0->nkvis <= 0) return 1;
  for (w = 0; w < K0->nkvis; w++) {
    RInst *A = c->in[K0->kvis[w][0]];
    int v = K0->kvis[w][1], k;
    if (A == NULL) return 1;
    for (k = 0; k < A->q.ninsns; k++) {
      const Q2Insn *in = &A->q.insns[k];
      int pos, a;
      char an[40];
      if (!sr_has_use(in, v, &pos)) continue;
      switch (in->rop) {
        case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own: case ROP_get_field_chain: case ROP_get_field_chain_own:
          if (pos != 0) break;
          for (a = 0; a < 3; a++) if (rg_atom_n(in, a, an, sizeof(an)) && strcmp(an, nm) == 0) return 1;
          break;
        default: break;
      }
    }
  }
  return 0;
}
/* Whether the object constructed by the instance A (a store of `this` in its constructor walk) may take the construct `s->K`'s place as a stack child of that container's field `nm`. */
/* WHY only: the first condition of the child-store rule that a refused put_field of a constructed object into a field fails */
static void sr_child_why(RSR *s, const RInst *A, const Q2Insn *in, int kind, int pos, const char *nm) {
  RCtx *c = s->c;
  const RCons *K0;
  const char *r = "?";
  int q;
  if (!getenv("QJS_AOT_REGION_WHY")) return;
  if (pos != 1) r = "the object is the stored value's container, not the stored value (position != 1)";
  else if (kind != 0) r = "the stored value is not a kind-0 object";
  else if (!A->fresh) r = "the store is not in a fresh constructor instance";
  else if (A->cons <= 0 || A->cons > c->ncons) r = "no container construct for this instance";
  else if (!rg_is_this(&A->q, in->use[0])) r = "the container is not `this` of the store's function (the store goes through another reference)";
  else if (getenv("QJS_AOT_REGION_NOCHILD") != NULL) r = "NOCHILD";
  else if (s->K == NULL || s->K->kind != 0) r = "the stored construct is not kind 0";
  else {
    K0 = &c->cons[A->cons - 1];
    if (K0 == s->K) r = "the container is the stored construct itself";
    else if (!K0->stack) r = "the container is a heap object (not a stack construct)";
    else if (K0->kind != 0) r = "the container is not kind 0";
    else if (K0->chi != 0) r = "the container is itself a child";
    else if (K0->par != 0) r = "the container has a parent";
    else if (K0->sk_pair >= 0) r = "the container is paired with an Array";
    else if (K0->nkvis <= 0) r = "the container's fields are not visible (late field / not walked in its constructor)";
    else if (s->npar != 0) r = "the stored construct already has a container";
    else { for (q = 0; q < K0->nn && strcmp(K0->names[q], nm) != 0; q++) {}
      if (q == K0->nn) r = "the field is not one of the container's constructor fields (late field)";
      else if (sr_k_reads(c, K0, nm)) r = "the container's field is read where the child could be seen (reads F)"; }
  }
  fprintf(stderr, "stackobj:   child store .%s refused: %s [inst %d fresh=%d cons=%d par=%d par_kind=%d par_call_pc=%d ool=%d; parent fresh=%d cons=%d par=%d par_kind=%d] (store pc %d in %s, %lld executions)\n", nm, r, A->id, A->fresh, A->cons, A->par, A->par_kind, A->par_call_pc, A->ool, A->par >= 0 ? c->in[A->par]->fresh : -1, A->par >= 0 ? c->in[A->par]->cons : -1, A->par >= 0 ? c->in[A->par]->par : -1, A->par >= 0 ? c->in[A->par]->par_kind : -1, in->pc, A->g != NULL ? A->g->name : "?", A->g != NULL ? (long long)qjs_aot_prof_pc_count(A->g->digest, in->pc) : 0LL);
}
static int sr_child_ok(RSR *s, const RInst *A, const char *nm) {
  RCtx *c = s->c;
  const RCons *K0;
  int q;
  if (getenv("QJS_AOT_REGION_NOCHILD") != NULL || s->K == NULL || s->K->kind != 0 || A->cons <= 0 || A->cons > c->ncons) return 0;
  K0 = &c->cons[A->cons - 1];
  if (!K0->stack && K0 > s->K && K0->kind == 0 && K0->direct && !K0->esc && A->fresh) g_sr_wait = 1;
  if (K0 == s->K || !K0->stack || K0->kind != 0 || K0->chi != 0 || K0->par != 0 || K0->sk_pair >= 0 || K0->nkvis <= 0 || s->npar != 0) return 0;
  for (q = 0; q < K0->nn && strcmp(K0->names[q], nm) != 0; q++) {}
  if (q == K0->nn || sr_k_reads(c, K0, nm)) return 0;
  s->par = A->cons;
  s->npar++;
  snprintf(s->pfield, sizeof(s->pfield), "%s", nm);
  return 1;
}
/* the uses of the receiver (`this`) of instance j */
static int sr_recv(RSR *s, int j, int kind) {
  RInst *A = s->c->in[j];
  int k;
  if (kind == 0) { if (s->nvthis < 32) s->vthis[s->nvthis++] = (short)j; else s->vok = 0; }   /* `this` of instance j is the object: the reads of its fields in j are virtual reads */
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    char nm[40];
    if (in->rop == ROP_load_this) { if (in->ndef < 1 || !sr_obj(s, j, (int)in->def[0], kind)) return sr_no(__LINE__, 0); }
    else if (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2) {
      if (!rg_atom(in, nm, sizeof(nm))) return sr_no(__LINE__, 0);
      if (in->ndef >= 2 && !sr_obj(s, j, (int)in->def[1], kind)) return sr_no(__LINE__, 0);   /* the copy of `this` the read hands on is the object too */
      if (kind == 0 && s->arrfound && strcmp(nm, s->arrname) == 0) { if (in->ndef < 1 || !sr_obj(s, j, (int)in->def[0], 1)) return sr_no(__LINE__, 0); }
    }
  }
  return 1;
}
static int sr_arg(RSR *s, int j, int idx, int kind) {
  RInst *A = s->c->in[j];
  int k;
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    if (in->rop != ROP_get_arg && in->rop != ROP_get_arg2) continue;
    if (in->narg >= 2 && (int)in->arg[1].val == idx && in->ndef >= 1 && !sr_obj(s, j, (int)in->def[0], kind)) return sr_no(__LINE__, 0);
    if (in->rop == ROP_get_arg2 && in->narg >= 4 && (int)in->arg[3].val == idx && in->ndef >= 2 && !sr_obj(s, j, (int)in->def[1], kind)) return sr_no(__LINE__, 0);
  }
  return 1;
}
/* Whether redefinition `rr` of instruction `ii` carries value v on: 1 yes, 0 no, -1 not known. A private read's result is the redefinition of its destination register, a value of its own; any
   other register keeps what it held just before, which is v only when no later value was put there. */
static int sr_redef_carries(const Q2Func *q, int ii, int rr, int v) {
  const Q2Insn *in = &q->insns[ii];
  int reg = in->redef_reg[rr], b, x, d;
  const Q2Block *B = NULL;
  if (in->rop == ROP_get_private && in->narg > 0 && (int)(in->arg[0].val / Q2_RS) == reg) return 0;
  if (in->rop != ROP_get_private && in->rop != ROP_put_private && in->rop != ROP_check_brand) return -1;
  for (b = 0; b < q->nblocks && B == NULL; b++) if (ii >= q->blocks[b].first_insn && ii < q->blocks[b].first_insn + q->blocks[b].ninsns) B = &q->blocks[b];
  if (B == NULL) return -1;
  for (x = ii - 1; x >= B->first_insn; x--) {
    const Q2Insn *p = &q->insns[x];
    for (d = 0; d < p->ndef; d++) if ((int)p->def[d] >= 0 && (int)p->def[d] < q->nvalues && q->values[p->def[d]].reg == reg) return (int)p->def[d] == v;
    for (d = 0; d < p->nredef; d++) if (p->redef_reg[d] == reg) return (int)p->redef_val[d] == v;
  }
  for (d = 0; d < B->nparams; d++) if (B->param_reg[d] == reg) return (int)B->param_val[d] == v;
  for (d = 0; d < B->nlive_in; d++) if (B->in_reg[d] == reg) return (int)B->in_val[d] == v;
  return -1;
}
/* Whether the walk follows a stack array of its own (K->lone): its stores are recorded, and every one must be of a number. */
static int sr_lone(const RSR *s) { return s->K != NULL && s->K->kind == 1; }
static int sr_obj(RSR *s, int n, int v, int kind) {
  RCtx *c = s->c;
  RInst *A = c->in[n];
  int k;
  if (--s->budget < 0) return sr_no(__LINE__, 0);
  { int q; for (q = 0; q < s->nvis; q++) if (s->vis[q][0] == n && s->vis[q][1] == v && s->vis[q][2] == kind) return 1; if (s->nvis >= 256) return sr_no(__LINE__, 0); s->vis[s->nvis][0] = n; s->vis[s->nvis][1] = v; s->vis[s->nvis][2] = kind; s->nvis++; }   /* a value met again (a loop variable) is being checked already */
  if (kind == 1) { if (c->nskal < 64) { int q; for (q = 0; q < c->nskal && !(c->skal[q].inst == n && c->skal[q].v == v); q++) {} if (q == c->nskal) { c->skal[q].inst = n; c->skal[q].v = v; c->nskal++; } } else return sr_no(__LINE__, 0); }
  {
    /* the value passed along a block edge (a loop variable, a join) is the same object in the target block's parameter */
    const Q2Func *fn = &A->q;
    int b, sidx, j;
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (sidx = 0; sidx < B->nsucc; sidx++) {
        const Q2Block *T = &fn->blocks[B->succ_block[sidx]];
        for (j = 0; j < B->nedge_args[sidx] && j < T->nparams; j++)
          if ((int)B->edge_arg[sidx][j] == v) {
            if (kind == 0 && sr_mat_edge(s, A, n, b, sidx, v)) continue;   /* moved to the heap here: the parameter is the heap object */
            if (kind == 0) sr_vno_at(s, __LINE__, n, -1);   /* a join: the receiver of a field access is not exactly the object */
            if (!sr_obj(s, n, (int)T->param_val[j], kind)) return sr_no(__LINE__, 0);
          }
      }
    }
  }
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    int pos;
    char nm[40];
    if (in->nredef > 0 && k > A->q.values[v].insn && A->q.values[v].reg >= 0) {
      /* a step the generator treats as writing every live register defines a new value of each: the object stays in its register, as the new value */
      int rr;
      for (rr = 0; rr < in->nredef; rr++)
        if (in->redef_reg[rr] == A->q.values[v].reg) {
          int held_ = getenv("QJS_AOT_REGION_REDEFALL") != NULL ? 1 : sr_redef_carries(&A->q, k, rr, v);
          if (held_ == 0) continue;
          if (held_ < 0 && kind == 0) sr_vno_at(s, __LINE__, n, in->pc);
          if (!sr_obj(s, n, (int)in->redef_val[rr], kind)) return sr_no(__LINE__, 0);
        }
    }
    if (!sr_has_use(in, v, &pos)) continue;
    g_sr_at_n = n; g_sr_at_pc = in->pc; g_sr_at_pos = pos;
    if (getenv("QJS_AOT_REGION_WHY")) { e_rop_name(in->rop, g_sr_at_op, sizeof(g_sr_at_op)); snprintf(g_sr_at_fn, sizeof(g_sr_at_fn), "%s", A->g != NULL ? A->g->name : ""); g_sr_at_fline = A->g != NULL ? A->g->line : 0; }
    switch (in->rop) {
    case ROP_move: case ROP_move_s: case ROP_move_xfer:
      if (kind == 0 && pos == 0 && sr_mat_move(s, A, n, (int)(in - A->q.insns))) break;   /* moved to the heap here: the result is the heap object */
      if (in->ndef < 1 || !sr_obj(s, n, (int)in->def[0], kind)) return sr_no(__LINE__, 0);
      break;
    case ROP_get_field: case ROP_get_field_own:
      if (pos != 0 || !rg_atom(in, nm, sizeof(nm))) return sr_no(__LINE__, 0);
      {
        /* an accessor read expanded as a call of the getter: the object is the getter's `this` */
        int kk, qq = 0;
        for (kk = 1; kk < c->nin_total; kk++)
          if (c->in[kk] != NULL && c->in[kk]->par == n && c->in[kk]->par_call_pc == in->pc && c->in[kk]->par_kind != 1) {
            qq = kk;
            if (c->in[qq]->ool) return sr_no(__LINE__, 0);
            if (!sr_recv(s, qq, kind)) return sr_no(__LINE__, 0);
          }
        /* a name no class position exists for, and no compare with the shapes seen at the read finds, is read by the engine (rg_native_get), which
           looks through the object's class and slots, and an accessor it finds gets the object as its `this`: only a heap object may go there */
        if (qq == 0 && kind == 0 && s->K != NULL) {
          int q, x0_ = 0, x2_ = 0;
          unsigned x1_ = 0;
          char tmp_[96];
          for (q = 0; q < s->K->nn && strcmp(s->K->names[q], nm) != 0; q++) {}
          if (q == s->K->nn && !rg_trust_field(A, in, 0, tmp_, sizeof(tmp_)) && !qjs_aot_bundle_field_named(A->g, in->pc, 0, nm, &x0_, &x1_, &x2_)) {
            RDisp dd_;
            const int emit_ = c->emit, quiet_ = g_disp_quiet;
            int cmp_;
            c->emit = 0;
            g_disp_quiet = 1;
            cmp_ = rg_poly_field(c, A, in, nm, "", "", "") || rg_disp_plan(c, A, in, nm, 0, 0, &dd_);
            c->emit = emit_;
            g_disp_quiet = quiet_;
            if (!cmp_) return sr_no(__LINE__, 0);
          }
        }
      }
      if (kind == 0 && s->arrfound && strcmp(nm, s->arrname) == 0) { if (in->ndef < 1 || !sr_obj(s, n, (int)in->def[0], 1)) return sr_no(__LINE__, 0); }
      break;
    case ROP_get_field2: case ROP_get_field2_own:
      if (pos != 0 || !rg_atom(in, nm, sizeof(nm)) || (kind == 0 && s->arrfound && strcmp(nm, s->arrname) == 0)) return sr_no(__LINE__, 0);
      if (kind == 0 && s->K != NULL) { int q; for (q = 0; q < s->K->nn && strcmp(s->K->names[q], nm) != 0; q++) {} if (q < s->K->nn) sr_vno_at(s, __LINE__, n, in->pc); }   /* a field read whose value is called: not a virtual read */
      if (in->ndef >= 2 && !sr_obj(s, n, (int)in->def[1], kind)) return sr_no(__LINE__, 0);
      break;
    case ROP_get_private:
      /* a read of the object's private field (the operands are the destination, the object, the key) */
      if (pos != 1) return sr_no(__LINE__, 0);
      break;
    case ROP_check_brand:
      /* the brand test looks for the brand in the object's shape, which a stack object has from its construction, and keeps no reference (a miss leaves, and the exit migrates) */
      if (pos == 0 && kind == 0 && getenv("QJS_AOT_REGION_NOBRANDUSE") == NULL) break;
      return sr_no(__LINE__, 0);
    case ROP_put_private:
    case ROP_put_field: case ROP_put_field_xfer:
      { const JSAotGenFunc *sg_ = g_rg_curg; int ok_; g_rg_curg = A->g; ok_ = rg_atom(in, nm, sizeof(nm)); g_rg_curg = sg_; if (!ok_) return sr_no(__LINE__, 0); }
      if (pos == 0) {
        /* a store into the object: the Array its constructor makes is the one value that is followed */
        if (kind != 0 || in->nuse < 2) return sr_no(__LINE__, 0);
        if (s->K != NULL) { int q; for (q = 0; q < s->K->nn && strcmp(s->K->names[q], nm) != 0; q++) {} if (q == s->K->nn) s->latestore = 1;   /* a field the construction walk did not add */
          /* the store, to be typed once the value types are decided: the fields that may come to hold a reference decide what the block's release reads */
          { const Q2Func *fq_ = &A->q; int ki_ = (int)(in - fq_->insns), q_, okc_ = rg_is_this(fq_, in->use[0]) && sr_on_all_paths(fq_, ki_);
            const RInst *H_ = A;
            /* the store is made on every path through the constructor: it is in the entry block of the function that makes it, and so is the call that reaches that function from the constructor (the wrapper's forward) */
            while (okc_ && !H_->fresh && H_->par >= 0 && H_->par_kind != 1 && H_->par < c->nin_total) { const RInst *P_ = c->in[H_->par]; okc_ = P_ != NULL && sr_on_all_paths(&P_->q, rg_insn_at(&P_->q, H_->par_call_pc)); H_ = P_; if (H_ == NULL) okc_ = 0; }
            if (okc_ && s->nvthis > 0) for (q_ = 0; q_ < s->K->nn && strcmp(s->K->names[q_], nm) != 0; q_++) {}
            else q_ = s->K->nn;
            if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "virtual:   store .%s in instance %d (%s): okc=%d fresh=%d par_kind=%d H=%d Hfresh=%d nvthis=%d\n", nm, n, A->g != NULL ? A->g->name : "", okc_, A->fresh, A->par_kind, H_->id, H_->fresh, s->nvthis);
            if (okc_ && q_ < s->K->nn && (H_->fresh || (H_->par_kind == 1 && H_->par_cons >= 0))) s->vcov |= 1u << q_; }

          if (s->nst < 64) { s->st[s->nst][0] = (short)n; s->st[s->nst][1] = (short)in->use[1]; s->st[s->nst][2] = (short)(q == s->K->nn ? -1 : q); s->st[s->nst][3] = (short)(in - A->q.insns); s->nst++; } else s->stover = 1; } else s->stover = 1;
        {
          int vd = A->q.values[in->use[1]].insn;
          const Q2Insn *d = vd >= 0 && vd < A->q.ninsns ? &A->q.insns[vd] : NULL;
          if (d != NULL && d->rop == ROP_construct) {
            int ki = -1, q;
            for (q = 0; q < c->ncons; q++) if (c->cons[q].inst == A->id && c->cons[q].pc == d->pc) ki = q;
            if (ki >= 0 && c->cons[ki].kind == 1 && d->win_n == 0) {   /* an array made with a length is not kept in the frame: its elements need storage of that size */
              if (s->arrfound && (strcmp(s->arrname, nm) != 0 || s->arrinst != n || s->arrpc != d->pc)) return sr_no(__LINE__, 0);
              snprintf(s->arrname, sizeof(s->arrname), "%s", nm);
              s->arrinst = n; s->arrpc = d->pc; s->arrfound = 1;
            }
          }
        }
      } else if (pos == 1 && kind == 1 && s->arrfound && n == s->arrinst && strcmp(nm, s->arrname) == 0 && rg_is_this(&A->q, in->use[0])) {
        /* the constructor's own store of the Array into the object */
      } else if (pos == 1 && kind == 0 && A->fresh && A->cons > 0 && rg_is_this(&A->q, in->use[0]) && sr_child_ok(s, A, nm)) {
        /* the constructor's own store of this object into a field of the stack object it constructs: the container holds it, and moves it with itself */
        sr_vno_at(s, __LINE__, n, in->pc);
      } else { sr_child_why(s, A, in, kind, pos, nm); return sr_no(__LINE__, 0); }
      break;
    case ROP_return:
      /* an inlined function's result is its caller's call result: the object goes on in the parent, where every use of it is checked in turn. The root's return, a constructor's, and an out-of-line
         callee's leave the region. */
      if (kind == 0 && pos == 0 && n == 0 && A->par < 0 && !A->ool && s->K != NULL && s->K->inst == 0 && sr_accum_on()) { s->retmat = 1; break; }   /* the root returns the object: it moves to the heap there (the accumulator) */
      if (pos != 0 || n == 0 || A->par < 0 || A->par_kind == 1 || A->par_dv < 0 || A->ool || getenv("QJS_AOT_REGION_NOSRRET") != NULL) return sr_no(__LINE__, 0);
      if (kind == 0 && s->nok < 8) {
        s->okcnt[s->nok] = c->in[A->par]->g != NULL ? qjs_aot_prof_pc_count(c->in[A->par]->g->digest, A->par_call_pc) : 0;
        s->okinst[s->nok++] = A->par;
      }
      if (!sr_obj(s, A->par, A->par_dv, kind)) return sr_no(__LINE__, 0);
      break;
    case ROP_get_length:
      if (kind != 1 || pos != 0) return sr_no(__LINE__, 0);
      break;
    case ROP_to_propkey2:
      /* the receiver's tag is tested, nothing keeps it */
      if (pos != 1) return sr_no(__LINE__, 0);
      break;
    case ROP_get_field_chain: case ROP_get_field_chain_own: {
      /* `this.elms.length`: the field that holds the Array, then its length */
      char n0[40] = "", n1[40] = "", n2[40] = "";
      if (pos == 0 && kind == 0 && !s->arrfound) { sr_vno_at(s, __LINE__, n, in->pc); break; }   /* an object without an Array: the chain's links are reads of its fields, and what they give is another object */
      if (pos != 0 || kind != 0 || !s->arrfound) return sr_no(__LINE__, 0);
      rg_atom_n(in, 0, n0, sizeof(n0)); rg_atom_n(in, 1, n1, sizeof(n1));
      if (rg_atom_n(in, 2, n2, sizeof(n2)) || strcmp(n0, s->arrname) != 0) return sr_no(__LINE__, 0);
      /* [arr field, X]: X read off the Array (its length, or the method a call goes through, whose receiver half is the Array) */
      /* def[0] is the first read's value (the Array), def[1] the second read's (the method called) */
      if (in->ndef >= 2) { if (!sr_obj(s, n, (int)in->def[0], 1)) return sr_no(__LINE__, 0); }
      else if (strcmp(n1, "length") != 0) return sr_no(__LINE__, 0);
      break;
    }
    case ROP_get_element:
      if (kind != 1 || pos != 0) return sr_no(__LINE__, 0);
      break;
    case ROP_put_element: case ROP_put_element_xfer:
      /* a store into a stack array of its own: the value is recorded, its type is checked when the types are decided */
      if (kind != 1 || pos != 0 || !sr_lone(s) || in->nuse < 3 || (int)in->use[2] == v || s->nst >= 64) return sr_no(__LINE__, 0);
      s->st[s->nst][0] = (short)n; s->st[s->nst][1] = (short)in->use[2]; s->st[s->nst][2] = 0; s->st[s->nst][3] = (short)k; s->nst++;
      break;
    case ROP_put_local_s0:
      /* a forwarding constructor's copy of `this` into its variable slot 0: the slot is read back only by the wrapper's own method read, and an exit
         writes the slot through SKFIX (the migrated heap object) */
      if (!A->wrap || pos != 0 || getenv("QJS_AOT_REGION_NOWRAPSLOT") != NULL) { if (getenv("QJS_AOT_REGION_WHY") && !g_sr_line) { fprintf(stderr, "stackobj:   used by put_local_s0 at pc %d of instance %d (%s), kind %d pos %d\n", in->pc, n, A->g->name[0] ? A->g->name : "<anon>", kind, pos); } return sr_no(__LINE__, 0); }
      if (kind != 0) return sr_no(__LINE__, 0);
      break;   /* the pointer only is copied into the slot: no field is read */
    case ROP_apply_arguments: {
      /* the wrapper's forward `this.m.apply(this, arguments)`: the object is the receiver (window slot 2) of the call the instance tree holds at this pc */
      int ch2[RG_MAXT], nch2 = 0, kk2, q2;
      if (!A->wrap || pos != 102 || kind != 0 || getenv("QJS_AOT_REGION_NOWRAPSLOT") != NULL) return sr_no(__LINE__, 0);
      for (kk2 = 1; kk2 < c->nin_total && nch2 < RG_MAXT; kk2++)
        if (c->in[kk2] != NULL && c->in[kk2]->par == n && c->in[kk2]->par_call_pc == in->pc && c->in[kk2]->par_kind != 1) ch2[nch2++] = kk2;
      if (nch2 == 0) return sr_no(__LINE__, 0);
      for (q2 = 0; q2 < nch2; q2++) {
        if (c->in[ch2[q2]]->ool) return sr_no(__LINE__, 0);
        if (!sr_recv(s, ch2[q2], kind)) return sr_no(__LINE__, 0);
      }
      break;
    }
    case ROP_construct: {
      /* a stack object given to a constructor as an argument: the argument reaches the constructor's parameter, directly or through the forwarding wrapper's apply (the constructor body is inlined, and what it does with the parameter is checked like any inlined callee's) */
      int jj, kk2, nf = 0;
      if (kind != 0 || pos < 100 || getenv("QJS_AOT_REGION_NOLEND") != NULL) return sr_no(__LINE__, 0);
      for (jj = 1; jj < c->nin_total; jj++) {
        if (c->in[jj] == NULL || c->in[jj]->par != n || c->in[jj]->par_call_pc != in->pc || c->in[jj]->par_kind != 1) continue;
        if (c->in[jj]->ool) return sr_no(__LINE__, 0);
        if (!c->in[jj]->wrap) { if (!sr_arg(s, jj, pos - 100, kind)) return sr_no(__LINE__, 0); nf++; continue; }
        for (kk2 = 1; kk2 < c->nin_total; kk2++) {
          if (c->in[kk2] == NULL || c->in[kk2]->par != jj) continue;
          if (c->in[kk2]->ool) return sr_no(__LINE__, 0);
          if (!sr_arg(s, kk2, pos - 100, kind)) return sr_no(__LINE__, 0);
          nf++;
        }
      }
      if (nf == 0) return sr_no(__LINE__, 0);
      break;
    }
    case ROP_call_method: case ROP_call: {
      int ch[RG_MAXT], nch = 0, kk, q;
      if (pos == 0) { if (getenv("QJS_AOT_REGION_WHY") && !g_sr_line) fprintf(stderr, "stackobj:   the value is a callee at pc %d of instance %d (%s) kind %d nuse %d use0=%d use1=%d v=%d\n", in->pc, n, A->g->name[0] ? A->g->name : "<anon>", kind, in->nuse, (int)in->use[0], in->nuse > 1 ? (int)in->use[1] : -1, v); return sr_no(__LINE__, 0); }
      for (kk = 1; kk < c->nin_total && nch < RG_MAXT; kk++)
        if (c->in[kk] != NULL && c->in[kk]->par == n && c->in[kk]->par_call_pc == in->pc && c->in[kk]->par_kind != 1) ch[nch++] = kk;
      if (nch == 0) {
        /* the builtin push / pop on the Array */
        int callee = in->nuse >= 1 ? rg_base(&A->q, in->use[0]) : -1;
        /* a call the region emits as an exit (a plain call, or a method call with no method name, that the profile never made: a class constructor's call of its
           field initialiser in a class without fields): the object reaches it only by leaving the region, and an exit moves the object to the heap first */
        if (getenv("QJS_AOT_REGION_NOCOLDESC") == NULL &&
            (in->rop == ROP_call ? rg_cold(A, in) : callee >= 0 && callee < A->q.nvalues && A->mname != NULL && A->mname[callee][0] == 0 && rg_cold(A, in))) break;
        if (A->fresh && A->cons > 0 && rg_field_init_call(A, in)) break;   /* the constructor's call of its fields initializer: elided, the object is built in its final shape */
        if (kind != 1 || pos != 1 || callee < 0 || callee >= A->q.nvalues || A->mname == NULL) return sr_no(__LINE__, 0);
        if (sr_lone(s)) return sr_no(__LINE__, 0);   /* its pushes are not recorded */
        if (strcmp(A->mname[callee], "push") != 0 && strcmp(A->mname[callee], "pop") != 0) return sr_no(__LINE__, 0);
        break;
      }
      for (q = 0; q < nch; q++) {
        if (c->in[ch[q]]->ool) {
          if (kind == 0 && pos >= 100 && sr_lend_ok(s, ch[q], pos - 100, n, (int)(in - A->q.insns), v)) continue;
          return sr_no(__LINE__, 0);
        }
        if (pos == 1) { if (!sr_recv(s, ch[q], kind)) return sr_no(__LINE__, 0); }
        else if (!sr_arg(s, ch[q], pos - 100, kind)) return sr_no(__LINE__, 0);
      }
      break;
    }
    case ROP_branch_null: case ROP_branch_not_null: case ROP_branch_nullish: case ROP_branch_not_nullish: case ROP_branch_if: case ROP_branch_if_not:
      /* a branch on the value's tag or truthiness (an object is true, defined and not null; an HTMLDDA object leaves, and the exit migrates) keeps no reference */
      if (pos == 0 && kind == 0) break;
      return sr_no(__LINE__, 0);
    case ROP_unary: case ROP_add: case ROP_sub: case ROP_mul: case ROP_div: {
      if (in->rop == ROP_unary) {
        /* `!v`, `v === undefined`, `v == null`: a test of the value that keeps no reference (the object is truthy, defined and not null; the region's LNOT leaves for an HTMLDDA object, and the exit migrates) */
        int sub = in->narg > 1 ? (int)in->arg[1].val : -1;
        if (pos == 0 && kind == 0 && (sub == REG_UN_LNOT || sub == REG_UN_IS_UNDEFINED || sub == REG_UN_IS_NULL || sub == REG_UN_IS_UNDEFINED_OR_NULL)) break;
      } else if (kind == 0 && pos <= 1 && rg_cold(A, in)) {
        /* arithmetic the profile never executed (the message of a throw): the region's arithmetic takes numbers and a string with a primitive only, so an object operand leaves before any effect, and the exit migrates the object */
        break;
      }
    }
    /* FALLTHROUGH */
    default:
      if (getenv("QJS_AOT_REGION_WHY") && !g_sr_line) { char rn[40]; e_rop_name(in->rop, rn, sizeof(rn)); fprintf(stderr, "stackobj:   used by %s at pc %d of instance %d (%s), kind %d pos %d\n", rn, in->pc, n, A->g->name[0] ? A->g->name : "<anon>", kind, pos); }
      return sr_no(__LINE__, 0);
    }
  }
  return 1;
}
/* The lent parameters each emitted region really implements (the protocol is in its code), and what the callers' code assumed of their callees; the driver compares them when every body is out. */
static struct { char hex[33]; unsigned m; } g_lent_real[1024];
static int g_nlent_real;
static struct { char callee[33], caller[33]; unsigned m; } g_lent_assume[256];
static int g_nlent_assume;
static char g_rs_real[64][33];
static int g_nrs_real;
/* Whether the region of root `hex` returns its accumulator into a shell the caller gives (an `aot_nr_` entry exists). */
int region_retslot_real(const char *hex) {
  int i;
  for (i = 0; i < g_nrs_real; i++) if (strcmp(g_rs_real[i], hex) == 0) return 1;
  return 0;
}
static void rg_lent_real_set(const char *hex, unsigned m) {
  int i;
  for (i = 0; i < g_nlent_real; i++) if (strcmp(g_lent_real[i].hex, hex) == 0) { g_lent_real[i].m = m; return; }
  if (g_nlent_real < 1024) { snprintf(g_lent_real[g_nlent_real].hex, 33, "%s", hex); g_lent_real[g_nlent_real++].m = m; }
}
unsigned region_lent_real(const char *hex) {
  int i;
  for (i = 0; i < g_nlent_real; i++) if (strcmp(g_lent_real[i].hex, hex) == 0) return g_lent_real[i].m;
  return 0;
}
static void rg_lent_assume(const char *callee, const char *caller, unsigned m) {
  if (g_nlent_assume < 256) { snprintf(g_lent_assume[g_nlent_assume].callee, 33, "%s", callee); snprintf(g_lent_assume[g_nlent_assume].caller, 33, "%s", caller); g_lent_assume[g_nlent_assume++].m = m; }
}
/* 0 when every region that lends a stack object to a callee finds the callee's emitted code taking it (the parameter is lent in the callee's real emission); else the number of mismatches, each named. */
int region_lent_verify(void) {
  int i, bad = 0;
  for (i = 0; i < g_nlent_assume; i++) {
    unsigned have = region_lent_real(g_lent_assume[i].callee);
    if ((have & g_lent_assume[i].m) != g_lent_assume[i].m) {
      fprintf(stderr, "qjsaot: FATAL region %s lends parameters %x to %s, whose emitted region takes only %x (the callee was not emitted as a region, or reads the parameter in a way the lent walk refuses)\n", g_lent_assume[i].caller, g_lent_assume[i].m, g_lent_assume[i].callee, have);
      bad++;
    }
  }
  return bad;
}
/* The lent parameters of every function whose region was walked (the dry pass walks them all, the real emission walks them again): a caller decides from this table what it may lend. */
static struct { char hex[33]; unsigned m; } g_lent_pred[1024];
static int g_nlent_pred;
static void rg_lent_pred_set(const char *hex, unsigned m) {
  int i;
  for (i = 0; i < g_nlent_pred; i++) if (strcmp(g_lent_pred[i].hex, hex) == 0) { g_lent_pred[i].m = m; return; }
  if (g_nlent_pred < 1024) { snprintf(g_lent_pred[g_nlent_pred].hex, 33, "%s", hex); g_lent_pred[g_nlent_pred++].m = m; }
}
static unsigned rg_lent_pred_get(const char *hex) {
  int i;
  for (i = 0; i < g_nlent_pred; i++) if (strcmp(g_lent_pred[i].hex, hex) == 0) return g_lent_pred[i].m;
  return 0;
}
/* LENT parameters. A caller may hand a stack object to this function's parameter k (it stays in the caller's frame) when the function only READS it: the value and every value loaded from
   its fields reach field reads, tests, arithmetic (which leaves the region for an object operand) and arguments of inlined instances, and nothing else (no store of it, no return, no
   construct argument, no call made out of line, no method call on it). The walk is over the instance tree of the root, so it sees the callee bodies the region inlined. */
typedef struct { RCtx *c; int vis[256][3]; int nvis, budget; } RLT;
static int g_lt_line;
static int lt_no(RLT *s, int line) {
  (void)s;
  if (!g_lt_line) { g_lt_line = line; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "lent:   refused at line %d: instance %d pc %d position %d op %s in %s\n", line, g_sr_at_n, g_sr_at_pc, g_sr_at_pos, g_sr_at_op, g_sr_at_fn[0] ? g_sr_at_fn : "<anon>"); }
  return 0;
}
static int lt_obj(RLT *s, int n, int v, int deriv);
static int lt_recv(RLT *s, int j, int deriv) {
  RInst *A = s->c->in[j];
  int k;
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    if (in->rop == ROP_load_this) { if (in->ndef < 1 || !lt_obj(s, j, (int)in->def[0], deriv)) return lt_no(s, __LINE__); }
    else if (in->rop == ROP_get_this_field || in->rop == ROP_get_this_field2) {
      if (in->ndef >= 1 && !lt_obj(s, j, (int)in->def[0], 1)) return lt_no(s, __LINE__);   /* the field's value: what the object holds in it */
      if (in->ndef >= 2 && !lt_obj(s, j, (int)in->def[1], deriv)) return lt_no(s, __LINE__);   /* the copy of `this` the read hands on */
    }
  }
  return 1;
}
static int lt_arg(RLT *s, int j, int idx, int deriv) {
  RInst *A = s->c->in[j];
  int k;
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    if (in->rop != ROP_get_arg && in->rop != ROP_get_arg2) continue;
    if (in->narg >= 2 && (int)in->arg[1].val == idx && in->ndef >= 1 && !lt_obj(s, j, (int)in->def[0], deriv)) return lt_no(s, __LINE__);
    if (in->rop == ROP_get_arg2 && in->narg >= 4 && (int)in->arg[3].val == idx && in->ndef >= 2 && !lt_obj(s, j, (int)in->def[1], deriv)) return lt_no(s, __LINE__);
  }
  return 1;
}
static int lt_obj(RLT *s, int n, int v, int deriv) {
  RCtx *c = s->c;
  RInst *A = c->in[n];
  int k;
  if (--s->budget < 0) return lt_no(s, __LINE__);
  { int q; for (q = 0; q < s->nvis; q++) if (s->vis[q][0] == n && s->vis[q][1] == v && s->vis[q][2] == deriv) return 1; if (s->nvis >= 256) return lt_no(s, __LINE__); s->vis[s->nvis][0] = n; s->vis[s->nvis][1] = v; s->vis[s->nvis][2] = deriv; s->nvis++; }
  {
    const Q2Func *fn = &A->q;
    int b, sidx, j;
    for (b = 0; b < fn->nblocks; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
      for (sidx = 0; sidx < B->nsucc; sidx++) {
        const Q2Block *T = &fn->blocks[B->succ_block[sidx]];
        for (j = 0; j < B->nedge_args[sidx] && j < T->nparams; j++)
          if ((int)B->edge_arg[sidx][j] == v && !lt_obj(s, n, (int)T->param_val[j], deriv)) return lt_no(s, __LINE__);
      }
    }
  }
  for (k = 0; k < A->q.ninsns; k++) {
    const Q2Insn *in = &A->q.insns[k];
    int pos;
    if (!sr_has_use(in, v, &pos)) continue;
    g_sr_at_n = n; g_sr_at_pc = in->pc; g_sr_at_pos = pos;
    if (getenv("QJS_AOT_REGION_WHY")) { e_rop_name(in->rop, g_sr_at_op, sizeof(g_sr_at_op)); snprintf(g_sr_at_fn, sizeof(g_sr_at_fn), "%s", A->g != NULL ? A->g->name : ""); }
    switch (in->rop) {
    case ROP_move: case ROP_move_s: case ROP_move_xfer:
      if (in->ndef < 1 || !lt_obj(s, n, (int)in->def[0], deriv)) return lt_no(s, __LINE__);
      break;
    case ROP_get_field: case ROP_get_field_own:
      if (pos != 0) return lt_no(s, __LINE__);
      if (in->ndef >= 1 && !lt_obj(s, n, (int)in->def[0], 1)) return lt_no(s, __LINE__);
      break;
    case ROP_get_field2: case ROP_get_field2_own:
      if (pos != 0) return lt_no(s, __LINE__);
      if (in->ndef >= 2 && !lt_obj(s, n, (int)in->def[1], deriv)) return lt_no(s, __LINE__);
      break;
    case ROP_branch_null: case ROP_branch_not_null: case ROP_branch_nullish: case ROP_branch_not_nullish: case ROP_branch_if: case ROP_branch_if_not:
      if (pos != 0) return lt_no(s, __LINE__);
      break;
    case ROP_unary: {
      int sub = in->narg > 1 ? (int)in->arg[1].val : -1;
      if (pos == 0 && (sub == REG_UN_LNOT || sub == REG_UN_IS_UNDEFINED || sub == REG_UN_IS_NULL || sub == REG_UN_IS_UNDEFINED_OR_NULL)) break;
      if (!deriv) return lt_no(s, __LINE__);
      break;
    }
    case ROP_add: case ROP_sub: case ROP_mul: case ROP_div: case ROP_mod: case ROP_neg: case ROP_inc: case ROP_dec: case ROP_add_imm_s: case ROP_sub_imm_s:
    case ROP_mul_add: case ROP_add_mul: case ROP_mul_sub: case ROP_sub_mul:
    case ROP_branch_cmp_loc_loc: case ROP_branch_cmp_loc_reg: case ROP_branch_cmp_reg_loc: case ROP_branch_cmp_reg_reg: case ROP_branch_cmp_reg_reg_s:
    case ROP_branch_eq_s: case ROP_branch_gt_s: case ROP_branch_gte_s: case ROP_branch_lt_s: case ROP_branch_lte_s: case ROP_branch_neq_s:
    case ROP_branch_ngt_s: case ROP_branch_ngte_s: case ROP_branch_nlt_s: case ROP_branch_nlte_s:
      if (!deriv) return lt_no(s, __LINE__);   /* an operand loaded from a field: a number, or an object the arithmetic or the comparison leaves the region for */
      break;
    case ROP_get_length:
      if (pos != 0) return lt_no(s, __LINE__);
      break;
    case ROP_get_field_chain: case ROP_get_field_chain_own: {
      int d_;
      if (pos != 0) return lt_no(s, __LINE__);
      for (d_ = 0; d_ < in->ndef; d_++) if (!lt_obj(s, n, (int)in->def[d_], 1)) return lt_no(s, __LINE__);
      break;
    }
    case ROP_call_method: case ROP_call: {
      int ch[RG_MAXT], nch = 0, kk, q;
      if (pos == 0) return lt_no(s, __LINE__);
      for (kk = 1; kk < c->nin_total && nch < RG_MAXT; kk++)
        if (c->in[kk] != NULL && c->in[kk]->par == n && c->in[kk]->par_call_pc == in->pc && c->in[kk]->par_kind != 1) ch[nch++] = kk;
      if (nch == 0) return lt_no(s, __LINE__);
      for (q = 0; q < nch; q++) {
        if (pos == 1) { if (!lt_recv(s, ch[q], deriv)) return lt_no(s, __LINE__); }
        else if (!lt_arg(s, ch[q], pos - 100, deriv)) return lt_no(s, __LINE__);
      }
      break;
    }
    default:
      return lt_no(s, __LINE__);
    }
  }
  return 1;
}
/* The parameters of the root (bit k: parameter k) that the function only reads. */
static unsigned rg_lent_mask(RCtx *c, const Q2Func *root) {
  unsigned m = 0;
  int k, na = root->g != NULL ? root->g->arg_count : 0, saved = c->nin_total;
  if (getenv("QJS_AOT_REGION_NOLEND") != NULL) return 0;
  if (getenv("QJS_AOT_REGION_LENDONLY") != NULL && strncmp(getenv("QJS_AOT_REGION_LENDONLY"), c->hex, strlen(getenv("QJS_AOT_REGION_LENDONLY"))) != 0) return 0;   /* (a debugging aid: only the root with this hex prefix lends) */
  c->nin_total = c->nin;
  for (k = 0; k < na && k < 8; k++) {
    RLT s;
    int i, used = 0, bad = 0;
    for (i = 0; i < root->ninsns; i++) {
      const Q2Insn *in = &root->insns[i];
      if ((in->rop == ROP_put_arg || in->rop == ROP_put_arg_xfer) && in->narg >= 2 && (int)in->arg[1].val == k) bad = 1;
      if ((in->rop == ROP_get_arg || in->rop == ROP_get_arg2) && ((in->narg >= 2 && (int)in->arg[1].val == k) || (in->rop == ROP_get_arg2 && in->narg >= 4 && (int)in->arg[3].val == k))) used = 1;
    }
    if (bad || !used) continue;
    memset(&s, 0, sizeof(s));
    s.c = c;
    s.budget = 3000;
    g_lt_line = 0;
    if (getenv("QJS_AOT_REGION_BORROWKNOCK") != NULL || lt_arg(&s, 0, k, 0)) m |= 1u << k;   /* (BORROWKNOCK lends every read parameter: rg_borrow_check must then refuse the root) */
    else if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "lent: root %.8s parameter %d is not lent (region.c:%d)\n", c->hex, k, g_lt_line);
  }
  c->nin_total = saved;
  if (m != 0 && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "lent: root %.8s parameters %x are lent\n", c->hex, m);
  return m;
}

/* BORROWCHECK. An independent check of the lent mask (a deny-list over a closure of the values derived from a lent parameter, where lt_obj is an allow-list walk): in the instance tree of a lent
   root, no store, definition, construct, return or out-of-line call may take a value derived from a lent parameter (the parameter, a copy of it, anything read from a field of it, and the
   same inside the inlined instances it is passed to). A violation aborts the generator: the caller would hand a stack object to a function that could keep it. QJS_AOT_REGION_BORROWKNOCK
   skips the walk for the mask (every object parameter the function reads is lent) so that this check is what refuses it. */
static int rg_borrow_deny(int rop) {
  switch (rop) {
    case ROP_put_field: case ROP_put_field_xfer: case ROP_put_element: case ROP_put_element_xfer: case ROP_put_global: case ROP_put_var_ref: case ROP_put_ref: case ROP_put_ref_value:
    case ROP_put_super_value: case ROP_put_private: case ROP_define_field: case ROP_define_element: case ROP_define_method: case ROP_define_global: case ROP_define_private:
    case ROP_array_from: case ROP_array_const: case ROP_construct: case ROP_return: case ROP_return_async: case ROP_set_proto: case ROP_set_home_object: case ROP_set_name:
      return 1;
    default: return 0;
  }
}
static int rg_borrow_check(RCtx *c, const Q2Func *root) {
  unsigned char **D;
  int n, pass, changed = 1, bad = 0, ni = c->nin;
  (void)root;
  if (c->lent == 0 || ni <= 0) return 0;
  D = calloc((size_t)ni, sizeof(*D));
  for (n = 0; n < ni; n++) D[n] = calloc((size_t)(c->in[n]->q.nvalues + 1), 1);
  for (pass = 0; pass < 12 && changed; pass++) {
    changed = 0;
    for (n = 0; n < ni; n++) {
      RInst *A = c->in[n];
      const Q2Func *fn = &A->q;
      int k, b, sidx, j;
#define BC_SET(v_) do { int vv_ = (int)(v_); if (vv_ >= 0 && vv_ < fn->nvalues && !D[n][vv_]) { D[n][vv_] = 1; changed = 1; } } while (0)
      for (k = 0; k < fn->ninsns; k++) {
        const Q2Insn *in = &fn->insns[k];
        int pos, d_;
        if (n == 0 && (in->rop == ROP_get_arg || in->rop == ROP_get_arg2)) {
          if (in->narg >= 2 && in->ndef >= 1 && (c->lent >> (int)in->arg[1].val & 1u) && (int)in->arg[1].val < 8) BC_SET(in->def[0]);
          if (in->rop == ROP_get_arg2 && in->narg >= 4 && in->ndef >= 2 && (c->lent >> (int)in->arg[3].val & 1u) && (int)in->arg[3].val < 8) BC_SET(in->def[1]);
        }
        {
          int any = 0;
          for (j = 0; j < in->nuse; j++) if ((int)in->use[j] >= 0 && (int)in->use[j] < fn->nvalues && D[n][in->use[j]]) any = 1;
          for (j = 0; j < in->win_n && in->win_val != NULL; j++) if ((int)in->win_val[j] >= 0 && (int)in->win_val[j] < fn->nvalues && D[n][in->win_val[j]]) any = 1;
          if (!any) continue;
        }
        if (rg_borrow_deny(in->rop)) { bad = 1; fprintf(stderr, "qjsaot: BORROWCHECK: root %.8s: %s at pc %d of instance %d takes a value derived from a lent parameter\n", c->hex, "a store/construct/return", in->pc, n); continue; }
        switch (in->rop) {
          case ROP_move: case ROP_move_s: case ROP_move_xfer: case ROP_get_field: case ROP_get_field_own: case ROP_get_field2: case ROP_get_field2_own:
          case ROP_get_field_chain: case ROP_get_field_chain_own:
            for (d_ = 0; d_ < in->ndef; d_++) BC_SET(in->def[d_]);
            break;
          case ROP_call: case ROP_call_method: {
            int kk;
            if (!sr_has_use(in, -1, &pos)) pos = 0;
            for (kk = 1; kk < c->nin; kk++) {
              RInst *C1 = c->in[kk];
              int q, m2;
              if (C1 == NULL || C1->par != n || C1->par_call_pc != in->pc || C1->par_kind == 1) continue;
              if (C1->ool || C1->wrap) {
                /* a lent site (the caller lends its own block) is a use of the container; here the callee is out of line: a derived value is passed to it only where its own mask lends that position */
                continue;
              }
              for (q = 0; q < C1->q.ninsns; q++) {
                const Q2Insn *g2 = &C1->q.insns[q];
                if (g2->rop == ROP_load_this || g2->rop == ROP_get_this_field || g2->rop == ROP_get_this_field2) {
                  for (m2 = 0; m2 < in->nuse; m2++) if (m2 == 1 && (int)in->use[1] < fn->nvalues && D[n][in->use[1]]) { int dd; for (dd = 0; dd < g2->ndef; dd++) if ((int)g2->def[dd] < C1->q.nvalues && !D[kk][g2->def[dd]]) { D[kk][g2->def[dd]] = 1; changed = 1; } }
                } else if (g2->rop == ROP_get_arg || g2->rop == ROP_get_arg2) {
                  for (m2 = 0; m2 < in->win_n && in->win_val != NULL; m2++)
                    if (in->win_val[m2] >= 0 && (int)in->win_val[m2] < fn->nvalues && D[n][in->win_val[m2]]) {
                      if (g2->narg >= 2 && (int)g2->arg[1].val == m2 && g2->ndef >= 1 && !D[kk][g2->def[0]]) { D[kk][g2->def[0]] = 1; changed = 1; }
                      if (g2->rop == ROP_get_arg2 && g2->narg >= 4 && (int)g2->arg[3].val == m2 && g2->ndef >= 2 && !D[kk][g2->def[1]]) { D[kk][g2->def[1]] = 1; changed = 1; }
                    }
                }
              }
            }
            break;
          }
          default: break;   /* tests, arithmetic, lengths: they leave nothing derived that a store could keep */
        }
      }
      for (b = 0; b < fn->nblocks; b++) {
        const Q2Block *B = &fn->blocks[b];
        if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
        for (sidx = 0; sidx < B->nsucc; sidx++) {
          const Q2Block *T = &fn->blocks[B->succ_block[sidx]];
          for (j = 0; j < B->nedge_args[sidx] && j < T->nparams; j++)
            if ((int)B->edge_arg[sidx][j] >= 0 && (int)B->edge_arg[sidx][j] < fn->nvalues && D[n][B->edge_arg[sidx][j]]) BC_SET(T->param_val[j]);
        }
      }
#undef BC_SET
    }
  }
  for (n = 0; n < ni; n++) free(D[n]);
  free(D);
  return bad;
}

/* Whether the value `val` of instance `inst` is used after the call (instruction kidx of instance n) in the frame of `inst`: the instance itself, or one the call is inlined into. An instance below
   the call's is gone when the call runs. */
static int sr_is_lent_site(RCtx *c, const int (*ls)[4], int nls, const Q2Func *fn, int k) {
  int m;
  for (m = 0; m < nls; m++) if (c->in[ls[m][0]] != NULL && &c->in[ls[m][0]]->q == fn && ls[m][1] == k) return 1;
  return 0;
}
/* Whether value v is read by an instruction that can run at or after instruction `from`, other than as the source of a copy whose destination nothing reads (a variable's register that is written
   again before any read still receives the copy). Followed through copies and block edges. */
static int sr_reach_use(RCtx *c, const int (*ls)[4], int nls, const Q2Func *fn, int from, int v, int depth) {
  int b, k, u, sidx, j, b0 = -1, nb = fn->nblocks, res = 0, defblk = -1;
  unsigned char *rb;
  int *stk, top = 0;
  if (depth > 8 || from < 0 || from > fn->ninsns) return 1;
  for (b = 0; b < nb; b++) if (from >= fn->blocks[b].first_insn && from <= fn->blocks[b].first_insn + fn->blocks[b].ninsns) { b0 = b; break; }
  if (b0 < 0) return 1;
  rb = calloc((size_t)nb, 1);
  stk = malloc(sizeof(int) * (size_t)nb * 4 + 4);
  if (rb == NULL || stk == NULL) { free(rb); free(stk); return 1; }
  /* the block that defines v (as an instruction's result or as a block parameter): a path that enters it defines v again, and what it reaches uses the new value, not this one */
  {
    int dv = (int)v < fn->nvalues ? fn->values[v].insn : -1, p_;
    for (b = 0; b < nb && defblk < 0; b++) {
      const Q2Block *B = &fn->blocks[b];
      if (dv >= 0 && dv >= B->first_insn && dv < B->first_insn + B->ninsns) defblk = b;
      for (p_ = 0; p_ < B->nparams && defblk < 0; p_++) if ((int)B->param_val[p_] == v) defblk = b;
    }
  }
  /* the blocks the start block's end reaches (the start block itself only if a path leads back to it) */
  stk[top++] = b0;
  while (top > 0) {
    const Q2Block *B = &fn->blocks[stk[--top]];
    for (sidx = 0; sidx < B->nsucc; sidx++) { int t = B->succ_block[sidx]; if (t >= 0 && t < nb && !rb[t] && t != defblk) { rb[t] = 1; stk[top++] = t; } }
  }
  for (b = 0; b < nb && !res; b++) {
    const Q2Block *B = &fn->blocks[b];
    int lo = B->first_insn, hi = B->first_insn + B->ninsns;
    if (fn->rpo_pos != NULL && fn->rpo_pos[b] < 0) continue;
    if (b == b0 && !rb[b]) lo = from;
    else if (!rb[b]) continue;
    for (k = lo; k < hi && !res; k++) {
      const Q2Insn *in = &fn->insns[k];
      int used = 0;
      for (u = 0; u < in->nuse; u++) if ((int)in->use[u] == v) used = 1;
      for (u = 0; u < in->win_n && in->win_val != NULL; u++) if ((int)in->win_val[u] == v) used = 1;
      if (!used) continue;
      if ((in->rop == ROP_move || in->rop == ROP_move_s || in->rop == ROP_move_xfer) && in->nuse == 1 && in->ndef >= 1) { if (sr_reach_use(c, ls, nls, fn, k + 1, (int)in->def[0], depth + 1)) res = 1; }
      else if (sr_is_lent_site(c, ls, nls, fn, k)) {}   /* another call the object is lent to: it takes the object (the heap one if an earlier call moved it) */
      else { res = 1; if (getenv("QJS_AOT_REGION_WHY")) { char un_[40]; e_rop_name(in->rop, un_, sizeof(un_)); fprintf(stderr, "stackobj:    (reach) value %d used by %s at pc %d, depth %d (use positions:", v, un_, in->pc, depth); for (u = 0; u < in->nuse; u++) fprintf(stderr, " %d", (int)in->use[u]); fprintf(stderr, " | win:"); for (u = 0; u < in->win_n && in->win_val != NULL; u++) fprintf(stderr, " %d", (int)in->win_val[u]); fprintf(stderr, ")\n"); } }
    }
    /* the edges out of a block that runs at or after `from` */
    if (!res && (b != b0 || rb[b] || 1)) {
      int run = (b == b0) ? 1 : rb[b];
      if (run) for (sidx = 0; sidx < B->nsucc && !res; sidx++) {
        const Q2Block *T = &fn->blocks[B->succ_block[sidx]];
        for (j = 0; j < B->nedge_args[sidx] && j < T->nparams && !res; j++)
          if ((int)B->edge_arg[sidx][j] == v && sr_reach_use(c, ls, nls, fn, T->first_insn, (int)T->param_val[j], depth + 1)) { res = 1; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj:    (reach) value %d passed on an edge of block %d to a live parameter, depth %d\n", v, b, depth); }
      }
    }
  }
  free(rb);
  free(stk);
  return res;
}
static int sr_live_past_call(RCtx *c, const int (*ls)[4], int nls, int n, int kidx, int inst, int val) {
  int a, prev = n;
  if (inst == n) return sr_reach_use(c, ls, nls, &c->in[n]->q, kidx + 1, val, 0);
  for (a = c->in[n]->par; a >= 0; prev = a, a = c->in[a]->par) {
    if (a == inst) {
      int pk = rg_insn_at(&c->in[a]->q, c->in[prev]->par_call_pc);
      return pk < 0 ? 1 : sr_reach_use(c, ls, nls, &c->in[a]->q, pk + 1, val, 0);
    }
    if (a == 0) break;
  }
  return 0;
}
/* The arrays of a small constant length (`new Array(4)`) that only this region reads and writes: each becomes a stack array of its own when nothing takes it out of the region and it is
   not alive when its site runs again. Its stores are listed for rg_lone_types, which gives it back to the heap when one is not of a number. */
static void rg_lone_decide(RCtx *c) {
  int ki;
  if (!rg_trust_on() || getenv("QJS_AOT_REGION_NOLONEARR") != NULL) return;
  for (ki = 0; ki < c->ncons; ki++) {
    RCons *K = &c->cons[ki];
    RSR s;
    RInst *I;
    int di, dv, ok, nskal0 = c->nskal;
    if (K->kind != 1 || K->alen <= 0 || K->stack || c->nstack >= RG_MAXSTK || K->inst < 0 || K->inst >= c->nin_total || (I = c->in[K->inst]) == NULL) continue;
    di = rg_insn_at(&I->q, K->pc);
    if (di < 0 || I->q.insns[di].ndef < 1) continue;
    dv = (int)I->q.insns[di].def[0];
    memset(&s, 0, sizeof(s));
    s.c = c;
    s.budget = 400;
    s.cinst = K->inst;
    s.cpc = K->pc;
    s.K = K;
    g_sr_line = 0;
    ok = sr_obj(&s, K->inst, dv, 1);
    if (ok && (I->ploop || I->curloop || rg_val_in_loop(&I->q, dv)) && rg_carried_up(c, K->inst, dv)) { ok = 0; g_sr_line = -1; }
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d (inst %d pc %d) new Array(%d): %s (region.c:%d)\n", c->hex, ki, K->inst, K->pc, K->alen, ok ? "in the frame" : "heap", g_sr_line);
    if (!ok) { c->nskal = nskal0; continue; }
    K->stack = K->lone = 1;
    K->nst = s.nst;
    memcpy(K->st, s.st, sizeof(K->st));
    c->nstack++;
  }
}
/* After the types are decided: a stack array of its own with a store that is not of a number is the heap's after all (its frame slot stays unused). */
static void rg_lone_types(RCtx *c) {
  int ki, q;
  for (ki = 0; ki < c->ncons; ki++) {
    RCons *K = &c->cons[ki];
    if (!K->lone) continue;
    for (q = 0; q < K->nst; q++) {
      int ty = rg_tyof(c->in[K->st[q][0]], K->st[q][1]);
      if (ty != RT_I32 && ty != RT_F64) break;
    }
    if (q == K->nst) continue;
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d holds a value that is not known to be a number: heap\n", c->hex, ki);
    K->stack = K->lone = 0;
  }
}
/* The constructs that become stack objects: cons records of kind 0 (direct, complete) and the Array they hold. */
static void rg_sr_decide(RCtx *c) {
  int ki, pass2, ndefer = 0;
  unsigned char defer[RG_MAXC] = {0};
  g_nmatdef = 0;
  if (!rg_trust_on() || getenv("QJS_AOT_REGION_NOSTACKOBJ") != NULL) return;
  /* A construct whose only way to be a stack object is as the stack child of a container the loop has not reached yet (a constructor's argument is made before the object it is given to) waits:
     once every construct has had its turn, the waiting ones are decided again, in order. That is the whole of the second turn: nothing else about a refused construct changes between the turns
     (its own walk reads the same instances), so a construct refused for another reason is refused again. */
  for (pass2 = 0; pass2 < 2; pass2++) {
  if (pass2 == 1 && ndefer == 0) break;
  for (ki = 0; ki < c->ncons; ki++) {
    RCons *K = &c->cons[ki];
    RSR s;
    RInst *I;
    int ii, ctor = -1, q, dv = -1, di, ok, tried_nomat = 0;
    if (pass2 == 1 && !defer[ki]) continue;
    g_sr_wait = 0;
    if (getenv("QJS_AOT_REGION_WHY") && K->kind == 0) fprintf(stderr, "stackobj: root %.8s cons %d (inst %d pc %d) %s direct=%d esc=%d\n", c->hex, ki, K->inst, K->pc, K->gname, K->direct, K->esc);
    if (K->kind != 0 || !K->direct || K->esc || K->stack || c->nstack >= RG_MAXSTK) continue;   /* the region's frame holds this many stack objects */
    ii = K->inst;
    if (ii < 0 || ii >= c->nin_total || c->in[ii] == NULL) continue;
    I = c->in[ii];
    di = rg_insn_at(&I->q, K->pc);
    if (di < 0 || I->q.insns[di].ndef < 1) continue;
    dv = (int)I->q.insns[di].def[0];
    for (q = 1; q < c->nin_total; q++) if (c->in[q] != NULL && c->in[q]->par == ii && c->in[q]->par_kind == 1 && c->in[q]->par_cons == ki) ctor = q;
    if (ctor < 0 && !K->rslot) continue;
  sr_again:
    memset(&s, 0, sizeof(s));
    s.c = c;
    s.budget = 400;
    s.cinst = ii;
    s.cpc = K->pc;
    s.K = K;
    s.vok = 1;
    s.vstore = 1;
    s.okcnt[s.nok] = I->g != NULL ? qjs_aot_prof_pc_count(I->g->digest, K->pc) : 0;
    s.okinst[s.nok++] = ii;
    g_sr_line = 0;
    {
      int nskal0 = c->nskal;
      g_sr_nomat = tried_nomat;
      ok = (K->rslot || sr_recv(&s, ctor, 0)) && sr_obj(&s, ii, dv, 0);
      g_sr_nomat = 0;
      /* the Array: every use of the construct's own value in the constructor is the store and the pushes/pops that follow, all checked through the field reads above */
      if (ok && s.arrfound) {
        int ai = -1, ad, av;
        for (q = 0; q < c->ncons; q++) if (c->cons[q].inst == s.arrinst && c->cons[q].pc == s.arrpc) ai = q;
        ad = ai >= 0 ? rg_insn_at(&c->in[s.arrinst]->q, s.arrpc) : -1;
        if (ai < 0 || ad < 0 || c->in[s.arrinst]->q.insns[ad].ndef < 1) ok = 0;
        else {
          av = (int)c->in[s.arrinst]->q.insns[ad].def[0];
          ok = sr_obj(&s, s.arrinst, av, 1) && !(((c->in[s.arrinst]->ploop || c->in[s.arrinst]->curloop)) && rg_carried_up(c, s.arrinst, av));
          if (ok && c->cons[ai].stack == 0) { K->sk_pair = ai; c->cons[ai].sk_pair = ki; c->cons[ai].stack = 1; }
        }
      } else K->sk_pair = -1;
      if (ok && s.nmat > 0) {
        /* the moves to the heap: no alias of the object may be used after an edge that moves it, and an object with its Array stays whole */
        int m, w;
        if (s.arrfound) ok = 0;
        for (m = 0; ok && m < s.nmat; m++) {
          const Q2Func *fq = &c->in[s.mat[m][0]]->q;
          int from = s.mat[m][1] == 1 ? s.mat[m][2] + 1 : fq->blocks[fq->blocks[s.mat[m][2]].succ_block[s.mat[m][3]]].first_insn;
          for (w = 0; ok && w < s.nvis; w++)
            if (s.vis[w][0] == s.mat[m][0] && !sr_mat_param(fq, s.mat[m], s.vis[w][1]) && rg_live_walk(fq, from, (Q2ValueId)s.vis[w][1], -1)) { ok = 0; if (getenv("QJS_AOT_REGION_WHY")) { const Q2Value *vv_ = &fq->values[s.vis[w][1]]; char rn_[32] = "param"; if (vv_->insn >= 0) e_rop_name(fq->insns[vv_->insn].rop, rn_, sizeof(rn_));
              fprintf(stderr, "stackobj: root %.8s cons %d value %d (%s, block %d, param %d, reg %d) is used after the place that moves it (mat kind %d block %d succ %d value %d)\n", c->hex, ki, s.vis[w][1], rn_, vv_->block, vv_->param_of, vv_->reg, s.mat[m][1], s.mat[m][2], s.mat[m][3], s.mat[m][4]); } }
          if (!ok && !tried_nomat && getenv("QJS_AOT_REGION_NORETRYNOMAT") == NULL) { tried_nomat = 1; goto sr_again; }   /* the moves the profile chose leave a use of the moved object (a loop variable a rare back edge would move): followed to its uses instead, no move */
        }
      }
      if (ok && s.retmat) {
        /* the root returns this object: it is an accumulator, one stack object that the moves of other objects assign into; it moves to the heap at the return */
        int w, n0_ = 0;
        for (w = 0; w < s.nvis; w++) if (s.vis[w][2] == 0 && s.vis[w][0] == 0) n0_++;
        if (s.nmat > 0 || s.arrfound || s.par > 0 || s.nls > 0 || n0_ > 16) { ok = 0; g_sr_line = -1; }
        /* an object that is only made and returned is made in the heap: on the stack it would be copied there. An accumulator joins other values at a loop's header. */
        for (w = 0; w < s.nvis; w++) {
          const Q2Value *V = &I->q.values[s.vis[w][1]];
          if (s.vis[w][2] == 0 && s.vis[w][0] == 0 && V->insn < 0 && V->block >= 0 && !rg_loop_only(I, V->block)) break;
        }
        if (w == s.nvis) { ok = 0; g_sr_line = -1; }
      }
      if (ok && (I->ploop || I->curloop || (getenv("QJS_AOT_KO_CURLOOP") == NULL && rg_val_in_loop(&I->q, dv)))) {
        /* alive when the construct runs again (carried over a back edge) is the heap's: the edges that move the object to the heap are not such a carry */
        int carried_ = 0, m;
        if (getenv("QJS_AOT_REGION_PARKALL") != NULL) carried_ = 1;
        else {
          g_nmskip = s.nmat;
          for (m = 0; m < s.nmat; m++) { g_mskip_fn[m] = &c->in[s.mat[m][0]]->q; g_mskip[m][0] = s.mat[m][1]; g_mskip[m][1] = s.mat[m][2]; g_mskip[m][2] = s.mat[m][3]; g_mskip[m][3] = s.mat[m][4]; }
          carried_ = rg_carried_up(c, ii, dv);
          g_nmskip = 0;
        }
        if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d carry test: nmat %d carried %d\n", c->hex, ki, s.nmat, carried_);
        if (carried_) { ok = 0; if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d carried over a loop edge\n", c->hex, ki); g_sr_line = -1; }
      }
      if (ok && s.par > 0 && (s.arrfound || s.nmat > 0)) { ok = 0; g_sr_line = -1; }   /* a stack child is one level: no Array of its own, no move to the heap of its own */
      if (ok && s.nls > 0) {
        /* lent to a callee that may move it to the heap: neither the object nor anything the walk followed may be used after the call */
        int m, w;
        if (s.arrfound || s.nmat > 0 || s.par > 0) ok = 0;
        { int n0_ = 0; for (w = 0; w < s.nvis; w++) if (s.vis[w][2] == 0) n0_++; if (n0_ > 48) ok = 0; }   /* the aliases are named after the call (K->kvis holds 48) */
        for (m = 0; ok && m < s.nls; m++)
          for (w = 0; ok && w < s.nvis; w++)
            if (s.vis[w][2] == 0 && sr_live_past_call(c, s.ls, s.nls, s.ls[m][0], s.ls[m][1], s.vis[w][0], s.vis[w][1])) {
              ok = 0;
              g_sr_line = -1;
              if (getenv("QJS_AOT_REGION_DUMPPC")) {
                int lo_ = 0, hi_ = 0, k_;
                sscanf(getenv("QJS_AOT_REGION_DUMPPC"), "%d-%d", &lo_, &hi_);
                for (k_ = 0; k_ < c->in[s.vis[w][0]]->q.ninsns; k_++) {
                  const Q2Insn *di_ = &c->in[s.vis[w][0]]->q.insns[k_];
                  char dn_[40]; int u_;
                  if (di_->pc < lo_ || di_->pc > hi_) continue;
                  e_rop_name(di_->rop, dn_, sizeof(dn_));
                  fprintf(stderr, "dump: pc %d insn %d %s def:", di_->pc, k_, dn_);
                  for (u_ = 0; u_ < di_->ndef; u_++) fprintf(stderr, " %d", (int)di_->def[u_]);
                  fprintf(stderr, " use:");
                  for (u_ = 0; u_ < di_->nuse; u_++) fprintf(stderr, " %d", (int)di_->use[u_]);
                  fprintf(stderr, " win:");
                  for (u_ = 0; u_ < di_->win_n && di_->win_val != NULL; u_++) fprintf(stderr, " %d", (int)di_->win_val[u_]);
                  fprintf(stderr, "\n");
                }
              }
              if (getenv("QJS_AOT_REGION_WHY")) { int w2_; for (w2_ = 0; w2_ < s.nvis; w2_++) fprintf(stderr, "stackobj:    vis[%d] = (inst %d fn line %d, value %d, kind %d)\n", w2_, s.vis[w2_][0], c->in[s.vis[w2_][0]]->g != NULL ? c->in[s.vis[w2_][0]]->g->line : -1, s.vis[w2_][1], s.vis[w2_][2]); }
              if (getenv("QJS_AOT_REGION_WHY")) { const Q2Func *vq_ = &c->in[s.vis[w][0]]->q; int vi_ = vq_->values[s.vis[w][1]].insn; char rn_[40] = "-"; if (vi_ >= 0 && vi_ < vq_->ninsns) e_rop_name(vq_->insns[vi_].rop, rn_, sizeof(rn_)); fprintf(stderr, "stackobj: root %.8s cons %d is lent at instance %d insn %d (pc %d) but value %d of instance %d (defined by %s at pc %d) is used after the call (vis kind %d)\n", c->hex, ki, s.ls[m][0], s.ls[m][1], c->in[s.ls[m][0]]->q.insns[s.ls[m][1]].pc, s.vis[w][1], s.vis[w][0], rn_, vi_ >= 0 ? vq_->insns[vi_].pc : -1, s.vis[w][2]);
              { int u_, uu_; for (u_ = 0; u_ < vq_->ninsns; u_++) { const Q2Insn *ui_ = &vq_->insns[u_]; for (uu_ = 0; uu_ < ui_->nuse; uu_++) if ((int)ui_->use[uu_] == s.vis[w][1]) { char un_[40]; e_rop_name(ui_->rop, un_, sizeof(un_)); fprintf(stderr, "stackobj:    value %d is used by %s at pc %d (pos %d)\n", s.vis[w][1], un_, ui_->pc, uu_); } } } }
            }
      }
      if (ok && s.par > 0) {
        /* a child of a container that is lent: the callee may move the child with it, so the child must not be used after that call either */
        const RCons *K0 = &c->cons[s.par - 1];
        int m, w;
        for (m = 0; ok && m < K0->nls; m++)
          for (w = 0; ok && w < s.nvis; w++)
            if (s.vis[w][2] == 0 && sr_live_past_call(c, K0->ls, K0->nls, K0->ls[m][0], K0->ls[m][1], s.vis[w][0], s.vis[w][1])) {
              ok = 0;
              g_sr_line = -1;
              if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d is a child of cons %d, lent at instance %d insn %d, but its value %d of instance %d is used after the call\n", c->hex, ki, s.par - 1, K0->ls[m][0], K0->ls[m][1], s.vis[w][1], s.vis[w][0]);
            }
      }
      K->late = s.latestore;
      if (ok && s.latestore && rg_stack_room(K) == 0) {
        /* a field the class gains after its construction is added to the object here: the add needs room the engine's inline capacity cannot name (it would leave the region at every object) */
        ok = 0;
        g_sr_line = -1;
        if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d has late fields (%u slots wanted, %d in the block)\n", c->hex, ki, rg_cons_cap(K), K->nn);
      }
      if (!ok && g_sr_line >= 0 && getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d (inst %d pc %d) escapes (region.c:%d)\n", c->hex, ki, K->inst, K->pc, g_sr_line);
      if (!ok && getenv("QJS_AOT_REGION_SRNOESC") != NULL) {
        /* the vkit knock-out build: an object the analysis refuses is made a stack object anyway, but only when the run sets QJS_AOT_REGION_SRKNOCK (otherwise the construct leaves
           for the generic body), so the case's ordinary run is right and the knocked run shows what the escape rules protect */
        int ai = -1;
        for (q = 0; q < c->ncons; q++) if (s.arrfound && c->cons[q].inst == s.arrinst && c->cons[q].pc == s.arrpc) ai = q;
        K->sk_pair = ai;
        K->knock = 1;
        if (ai >= 0) { c->cons[ai].sk_pair = ki; c->cons[ai].stack = 1; c->cons[ai].knock = 1; }
        ok = 1;
      }
      if (!ok) { c->nskal = nskal0; if (K->sk_pair >= 0 && c->cons[K->sk_pair].stack) c->cons[K->sk_pair].stack = 0; K->sk_pair = -1; if (pass2 == 0 && g_sr_wait && getenv("QJS_AOT_REGION_NOLEND") == NULL) { defer[ki] = 1; ndefer++; } continue; }
    }
    if (s.par > 0) {
      /* a stack child: its container's field holds it (the constructor's store), and the container migrates and releases it */
      RCons *K0 = &c->cons[s.par - 1];
      K0->chi = ki + 1;
      snprintf(K0->cfield, sizeof(K0->cfield), "%s", s.pfield);
      K->par = s.par;
      if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d is held by field .%s of cons %d\n", c->hex, ki, s.pfield, s.par - 1);
    }
    {
      /* the aliases of the object that were followed: a later child of it checks that none reads the field it holds */
      int w, n0 = 0;
      for (w = 0; w < s.nvis; w++) if (s.vis[w][2] == 0) n0++;
      if (n0 <= 48) {
        n0 = 0;
        for (w = 0; w < s.nvis; w++) if (s.vis[w][2] == 0) { K->kvis[n0][0] = s.vis[w][0]; K->kvis[n0][1] = s.vis[w][1]; n0++; }
        K->nkvis = n0;
      } else K->nkvis = 0;
    }
    K->stack = 1;
    K->nls = s.nls;
    memcpy(K->ls, s.ls, sizeof(K->ls));
    K->nst = s.nst;
    K->stover = s.stover;
    K->vok = s.vok;
    K->vcov = s.vcov;
    K->nvthis = s.nvthis;
    { int m; for (m = 0; m < s.nvthis; m++) { K->vthis[m][0] = s.vthis[m]; K->vthis[m][1] = 0; } }
    memcpy(K->st, s.st, sizeof(K->st));
    K->nmat = s.nmat;
    memcpy(K->mat, s.mat, sizeof(K->mat));
    memcpy(K->matacc, s.matacc, sizeof(K->matacc));
    if (s.retmat) {
      int w;
      K->accum = 1;
      K->acn = 0;
      for (w = 0; w < s.nvis; w++) if (s.vis[w][2] == 0 && s.vis[w][0] == 0 && K->acn < 16) K->acv[K->acn++] = s.vis[w][1];
      if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d is an accumulator (returned by the root, %d values)\n", c->hex, ki, K->acn);
    }
    { int m; for (m = 0; m < s.nmat && g_nmatdef < 16; m++) if (s.mat[m][1] == 1 && !s.matacc[m]) { g_matdef_fn[g_nmatdef] = &c->in[s.mat[m][0]]->q; g_matdef_v[g_nmatdef++] = s.mat[m][4]; } }
    if (s.nmat > 0) rg_note_park(c, ii);
    c->nstack++;
  }
  }
  {
    /* an accumulator's block is as large as the largest object assigned into it */
    int kq, m;
    for (kq = 0; kq < c->ncons; kq++) {
      const RCons *Kq = &c->cons[kq];
      if (!Kq->stack) continue;
      for (m = 0; m < Kq->nmat; m++) if (Kq->matacc[m] > 0) {
        RCons *K0 = &c->cons[Kq->matacc[m] - 1];
        unsigned r = rg_stack_room(Kq);
        if (r > 0 && (int)r > K0->accroom) K0->accroom = (int)r;
      }
    }
  }
  rg_lone_decide(c);
  {
    /* the stack slots: one per stack object and per Array of a pair; every block has the same size (the region's frame holds them as one array) */
    int need = 0;
    c->nss = 0;
    for (ki = 0; ki < c->ncons; ki++) {
      RCons *K = &c->cons[ki];
      int b = K->lone ? 176 + (K->alen > 4 ? K->alen : 4) * Q2_RS : K->kind == 1 ? 640 : (int)(8 + 48 + (rg_stack_room(K) > 0 ? (int)rg_stack_room(K) : (K->nn > 0 ? K->nn : 1)) * Q2_RS);
      if (!K->stack) continue;
      K->ss = c->nss++;
      if (b > need) need = b;
    }
    c->skstride = (need + 15) / 16 * 16;
  }
  if (getenv("QJS_AOT_REGION_WHY")) for (ki = 0; ki < c->ncons; ki++) if (c->cons[ki].stack) fprintf(stderr, "stackobj: root %.8s cons %d (inst %d pc %d) kind %d%s\n", c->hex, ki, c->cons[ki].inst, c->cons[ki].pc, c->cons[ki].kind, c->cons[ki].kind == 0 && c->cons[ki].sk_pair >= 0 ? " with its Array" : "");
}

int region_emit(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn);
void region_dry_collect(const Q2Func *root, const char hex[33], int fi) {
  char why[220];
  g_rg_dry = 1;
  region_emit(NULL, root, hex, fi, why, sizeof(why));
  g_rg_dry = 0;
}
int region_needs_ctor(const char *name) {
  int i;
  for (i = 0; i < g_rg_nneed; i++) if (strcmp(g_rg_need[i], name) == 0) return 1;
  return 0;
}
int region_dry_count(void) { return g_rg_nneed + g_rg_nneeddg; }
int region_needs_digest(const char *hex) {
  int i;
  for (i = 0; i < g_rg_nneeddg; i++) if (strcmp(g_rg_needdg[i], hex) == 0) return 1;
  return 0;
}

int region_layout_for(char (*names)[40], int nn);
int region_class_ambiguous(char (*names)[40], int nn);
/* The fields of each stack object that can come to hold a counted reference: the release of its block reads only those. A field is left out when every store the analysis met into it
   (the construct's own stores, the late adds, the stores through aliases) has a value of a number type (an int32 or a double the region guards where it is defined). An object with a
   store the analysis did not list (more than 64, or a receiver it could not name), an Array pair, or a pointer to a child keeps the engine's full release.
   QJS_AOT_REGION_NOSKIP=1 keeps every field in the loop. QJS_AOT_REGION_SKIPALL=1 (a vkit knock-out) leaves every field out, which leaks what a field holds. */
static void rg_sk_fref(RCtx *c) {
  int ki;
  static int noskip = -1, skipall = -1;
  if (noskip < 0) { noskip = getenv("QJS_AOT_REGION_NOSKIP") != NULL; skipall = getenv("QJS_AOT_REGION_SKIPALL") != NULL; }
  for (ki = 0; ki < c->ncons; ki++) {
    RCons *K = &c->cons[ki];
    uint32_t mask = 0;
    int q;
    K->fref = ~0u;
    if (!K->stack || K->kind != 0 || K->sk_pair >= 0 || noskip || K->accum || K->rslot) continue;
    if (K->stover || K->nst == 0) { if (!skipall) continue; }
    for (q = 0; q < K->nst && !skipall; q++) {
      int n = K->st[q][0], v = K->st[q][1], fidx = K->st[q][2], ty;
      if (n < 0 || n >= c->nin_total || c->in[n] == NULL) { mask = ~0u; break; }
      ty = rg_tyof(c->in[n], v);
      if (ty != RT_I32 && ty != RT_F64) mask |= fidx < 0 ? (K->nn < 32 && getenv("QJS_AOT_REGION_NOLATEMASK") == NULL ? ~0u << K->nn : ~0u) : 1u << fidx;   /* a late field's slot is not named here: every slot past the construction's own */
    }
    mask |= K->firef;   /* the fields initializer's held values (constant paths) are counted references too */
    if (K->late && getenv("QJS_AOT_REGION_NOLATEMASK") == NULL) { unsigned room_ = rg_stack_room(K); if (room_ > 0 && room_ < 32) mask &= (1u << room_) - 1u; }   /* an object with late fields holds no more than its block's room: the late region of the mask ends there */
    K->fref = mask;
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "stackobj: root %.8s cons %d release reads fields %x of %d%s\n", c->hex, ki, mask, K->nn, K->late ? " + late" : "");
  }
}

/* Virtual stack fields: a stack object whose every field access is one the analysis knows (a read or a write at a named field of an alias that is exactly the object) keeps its
   fields in locals; the block is made as before (its header and shape are real) and the fields are written into it only where it is observed (an exit, before the migration).
   vcls: the boxing the old store gave the field's value: 0 an int (JS_MKVAL INT), 1 a double made by arithmetic (double-tagged), 2 a typed double through the normalised box. A field
   is virtual only if every store to it has the same class, so the block a materialise writes holds what the last store of the old code held. */
static int rg_virt_off(void) { static int v = -1; if (v < 0) v = getenv("QJS_AOT_REGION_NOVIRT") != NULL || getenv("QJS_AOT_REGION_F64NARROWEXIT") != NULL || getenv("QJS_AOT_REGION_F64NOCLAIM") != NULL; return v; }
static int rg_virt_brand(const RCons *K, int j) { return strncmp(K->names[j], "#<brand:", 8) == 0 && getenv("QJS_AOT_REGION_NOVBRAND") == NULL; }
static void rg_virt_decide(RCtx *c) {
  int ki, nv = 0, nmix = 0, nrej = 0;
  int why = getenv("QJS_AOT_REGION_WHY") != NULL;
  for (ki = 0; ki < c->ncons; ki++) {
    RCons *K = &c->cons[ki];
    unsigned full;
    int q, j, cls[16], ok = 1, fresh_;
    unsigned mixf_ = 0, noint_ = 0, seen_ = 0, brand_ = 0;
    const char *r = "";
    K->virt = 0;
    if (rg_virt_off() || !K->stack || K->kind != 0) continue;
    full = K->nn >= 32 ? 0xffffffffu : (1u << K->nn) - 1;
    /* the brand of the class's private methods: its slot holds undefined, as the block is made, and nothing reads or stores it (a brand test looks at the shape) */
    for (j = 0; j < K->nn && j < 32; j++) if (rg_virt_brand(K, j)) brand_ |= 1u << j;
    { static char rb_[160]; rb_[0] = 0;
      if (!K->direct) strcat(rb_, "!direct ");
      if (K->fref != 0) strcat(rb_, "fref ");
      if (K->stover) strcat(rb_, "stover ");
      if (K->nst == 0) strcat(rb_, "nst0 ");
      if (K->late) strcat(rb_, "late ");
      if (K->sk_pair >= 0) strcat(rb_, "pair ");
      if (K->chi) strcat(rb_, "child ");
      if (K->par) strcat(rb_, "isChild ");
      if (K->nmat) strcat(rb_, "mat ");
      if (K->accum) strcat(rb_, "accum ");
      if (K->nrbs) strcat(rb_, "rbs ");
      if (K->knock) strcat(rb_, "knock ");
      if (!K->vok) strcat(rb_, "unclassified-use ");
      if (K->nn <= 0 || K->nn > 16) strcat(rb_, "nn ");
      if (K->nkvis <= 0) strcat(rb_, "nokvis ");
      if (rb_[0]) r = rb_; }
    if (!r[0] && ((K->vcov | brand_) & full) != full) r = "a field the constructor does not store on every path";
    if (r[0]) { if (why) fprintf(stderr, "virtual: root %.8s cons %d stays a block (%s)\n", c->hex, ki, r); nrej++; continue; }
    for (j = 0; j < 16; j++) cls[j] = (brand_ >> j) & 1u ? 0 : -1;
    for (q = 0; ok && q < K->nst; q++) {
      int n = K->st[q][0], v = K->st[q][1], fx = K->st[q][2], ix = K->st[q][3], ty, cl;
      RInst *I;
      char tmp_[96];
      if (n < 0 || n >= c->nin_total || c->in[n] == NULL || fx < 0 || ix < 0 || ix >= c->in[n]->q.ninsns) { ok = 0; r = "a store the analysis cannot place"; break; }
      I = c->in[n];
      ty = rg_tyof(I, v);
      if (ty != RT_I32 && ty != RT_F64) { ok = 0; r = "a store of a value that is not a number"; break; }
      /* the constructor's own store of a direct object is by slot index with no claim check, boxed through the normalised form; every other store is the plain one at a fixed slot */
      fresh_ = I->fresh && I->cons > 0 && rg_is_this(&I->q, I->q.insns[ix].use[0]);
      if (!fresh_) {
        int tf_ = rg_trust_field(I, &I->q.insns[ix], 1, tmp_, sizeof(tmp_));
        if (!tf_) { ok = 0; r = "a store with no fixed slot (trust_field)"; break; }
        if (!g_rg_plain && __builtin_popcount(g_rg_cls) < 2) { ok = 0; r = "a store into a field of one kind that may be a reference (a claim may be broken by the store)"; break; }
        if (rg_store_narrow(I, v, g_rg_cls)) { ok = 0; r = "a double store the layout claim narrows to an int"; break; }
        seen_ |= 1u << fx;
        if (!(g_rg_cls & (8u | 16u)) || !(g_rg_cls & (32u | 64u))) noint_ |= 1u << fx;   /* the claim must allow BOTH tags: an int (K_INT|K_INTOV) and a double (K_DBL|K_NUM) */
      }
      cl = ty == RT_I32 ? 0 : (!fresh_ && I->rw != NULL && I->rw[v] ? 1 : 2);
      if (cls[fx] < 0) cls[fx] = cl;
      else if (cls[fx] != cl) {
        /* int and double stores of one number field: a number is the same JS value whichever tag the block holds, so the field is one double local and the block gets the normalised box
           (int when exact, else double). Sound only where every plain store's claim already allows an int in the field (the block may then hold either tag at every store) */
        if (cls[fx] != 3 && getenv("QJS_AOT_REGION_NOMIXBOX") == NULL) { cls[fx] = 3; mixf_ |= 1u << fx; }
        else if (cls[fx] != 3) { ok = 0; r = "stores of different boxing classes"; nmix++; if (why) fprintf(stderr, "virtual:   mixed classes in cons %d field %d: %d then %d (store %d: fresh=%d rw=%d ty=%d)\n", ki, fx, cls[fx], cl, q, fresh_, I->rw != NULL && I->rw[v], ty); break; }
      }
    }
    if (ok) for (j = 0; j < K->nn; j++) if (cls[j] < 0) { ok = 0; r = "a field that is never stored"; break; }
    /* a fields initializer's value is held by the field's local: a number, and an int for an int field */
    if (ok) for (j = 0; j < K->nn; j++) if ((((K->fibad & ~brand_) >> j) & 1u) || (((K->fidbl >> j) & 1u) && cls[j] == 0)) { ok = 0; r = "a fields initializer value the field's local cannot hold"; break; }
    if (ok && getenv("QJS_AOT_REGION_MIXLOOSE") == NULL && (mixf_ & (noint_ | ~seen_))) { ok = 0; r = "stores of different boxing classes (no plain store whose claim allows both an int and a double)"; nmix++; }
    if (ok) for (j = 0; j < K->nn; j++) if (cls[j] == 3) cls[j] = 2;
    if (!ok) { if (why) fprintf(stderr, "virtual: root %.8s cons %d stays a block (%s)\n", c->hex, ki, r); nrej++; continue; }
    for (j = 0; j < K->nn; j++) { K->vcls[j] = (unsigned char)cls[j]; K->vty[j] = cls[j] == 0 ? RT_I32 : RT_F64; }
    { static int cnt_ = 0; const char *mx_ = getenv("QJS_AOT_REGION_VIRTMAX"), *mn_ = getenv("QJS_AOT_REGION_VIRTMIN"); int me_ = cnt_++; if ((mx_ != NULL && me_ >= atoi(mx_)) || (mn_ != NULL && me_ < atoi(mn_))) continue; }   /* bisection of a fault: only the constructs numbered [MIN, MAX) */
    K->virt = 1;
    nv++;
    if (why) fprintf(stderr, "virtual: root %.8s cons %d (%s, %d fields) is virtual\n", c->hex, ki, K->gname, K->nn);
  }
  if (why || getenv("QJS_AOT_REGION_VIRTSTAT") != NULL) fprintf(stderr, "virtual: root %.8s: %d virtual, %d stay blocks (%d of them for mixed boxing classes)\n", c->hex, nv, nrej, nmix);
}
/* The virtual construct whose field `nm` an access of instance I (the receiver value u0, or the instance's `this` when thisop) reaches, and the field's index. */
static int rg_virt_at(RCtx *c, const RInst *I, int u0, int thisop, const char *nm, int *fio) {
  int ki, w, j;
  for (ki = 0; ki < c->ncons; ki++) {
    const RCons *K = &c->cons[ki];
    int hit = 0;
    if (!K->virt) continue;
    if (thisop) { for (w = 0; w < K->nvthis; w++) if (K->vthis[w][0] == I->id) hit = 1; }
    else for (w = 0; w < K->nkvis; w++) if (K->kvis[w][0] == I->id && K->kvis[w][1] == u0) hit = 1;
    if (!hit) continue;
    for (j = 0; j < K->nn && strcmp(K->names[j], nm) != 0; j++) {}
    if (j == K->nn) return -1;
    *fio = j;
    return ki;
  }
  return -1;
}
/* the boxed form of virtual field j of construct ki, as the old store wrote it */
static void rg_virt_box(const RCons *K, int ki, int j, char *buf, size_t cap) {
  if (K->vcls[j] == 0) snprintf(buf, cap, "JS_MKVAL(JS_TAG_INT, vf_%d_%d)", ki, j);
  else if (K->vcls[j] == 1) snprintf(buf, cap, "__JS_NewFloat64(vf_%d_%d)", ki, j);
  else snprintf(buf, cap, "qjs_aot_box_num(vf_%d_%d, qjs_aot_fitsi(vf_%d_%d))", ki, j, ki, j);
}
/* a store into a virtual field: the local, the mask bit, and under VFCHECK the old store as well */
static void rg_virt_put(RCtx *c, FILE *o, const RInst *I, int ki, int j, int u1, const char *recv) {
  const RCons *K = &c->cons[ki];
  char bx[160];
  if (K->vty[j] == RT_F64 && rg_tyof(I, u1) == RT_I32) fprintf(o, "        vf_%d_%d = (double)%si%d; vs_%d |= %uu;\n", ki, j, I->pfx, u1, ki, 1u << j);
  else fprintf(o, "        vf_%d_%d = %s%c%d; vs_%d |= %uu;\n", ki, j, I->pfx, K->vty[j] == RT_I32 ? 'i' : 'd', u1, ki, 1u << j);
  if (getenv("QJS_AOT_REGION_VFCHECK") != NULL) {
    rg_virt_box(K, ki, j, bx, sizeof(bx));
    fprintf(o, "        if (Q2_CLAIM_BAD(%s, %du * QJS_AOT_SIZEOF_JSPROPERTY, %s) && !(Q2_LAYOUT_BROKEN(ctx) & (1ull << (*(const uint16_t *)(*(const unsigned char *const *)((const unsigned char *)JS_VALUE_GET_PTR(%s) + QJS_AOT_OFF_JSOBJECT_SHAPE) + QJS_AOT_OFF_SHAPE_LAYOUT_ID) - 1u)))) { fprintf(stderr, \"VFCHECK: the old store of cons %d field %d would have failed its layout claim\\n\"); abort(); }\n", recv, j, bx, recv, ki, j);
    fprintf(o, "        *q2_slotp(%s, %du * QJS_AOT_SIZEOF_JSPROPERTY) = %s;   /* VFCHECK: the block the old code would hold */\n", recv, j, bx);
  }
}
/* a read of a virtual field into the JSValue `dst` */
/* where a virtual read's result goes: the typed local when the value is typed, else the boxed value */
static void rg_virt_dst(const RInst *I, int dv, char *buf, size_t cap) {
  int t = getenv("QJS_AOT_REGION_VTYOFF") != NULL ? RT_ANY : rg_tyof(I, dv);
  if (t == RT_I32 || t == RT_F64) g_vty_dv = dv;
  if (t == RT_I32) snprintf(buf, cap, "%si%d", I->pfx, dv);
  else if (t == RT_F64) snprintf(buf, cap, "%sd%d", I->pfx, dv);
  else snprintf(buf, cap, "%sv%d", I->pfx, dv);
}
static void rg_virt_get(RCtx *c, FILE *o, int ki, int j, const char *dst, const char *recv, int dty) {
  if (getenv("QJS_AOT_REGION_VTYOFF") != NULL) dty = RT_ANY;
  const RCons *K = &c->cons[ki];
  char bx[160];
  rg_virt_box(K, ki, j, bx, sizeof(bx));
  if (getenv("QJS_AOT_REGION_VFCHECK") != NULL)
    fprintf(o, "        { JSValue b_ = *q2_slotp(%s, %du * QJS_AOT_SIZEOF_JSPROPERTY), e_ = %s; if (!(vs_%d & %uu) || rg_vdiff(b_, e_)) { fprintf(stderr, \"VFCHECK read cons %d field %d: block %%llx local %%llx stored %%d\\n\", (unsigned long long)*(uint64_t *)&b_, (unsigned long long)*(uint64_t *)&e_, !!(vs_%d & %uu)); abort(); } }\n",
            recv, j, bx, ki, 1u << j, ki, j, ki, 1u << j);
  if (dty == RT_I32 || dty == RT_F64) fprintf(o, "        %s = vf_%d_%d;\n", dst, ki, j);
  else fprintf(o, "        %s = %s;\n", dst, bx);
}

/* A region's context is large (its fixed tables), made zeroed for every attempt at a region, and mostly untouched: taken
   straight from the kernel, whose fresh pages read as zero and cost nothing until written, instead of being cleared. */
static RCtx *rg_ctx_new(void) {
  void *p = mmap(NULL, sizeof(RCtx), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return p == MAP_FAILED ? NULL : (RCtx *)p;
}
static void rg_ctx_free(RCtx *c) {
  if (c != NULL) munmap(c, sizeof(RCtx));
}
/* Skips a token of emitted C at p; *id and *n name it when it is an identifier. */
static const char *rg_ctok(const char *p, const char **id, size_t *n) {
  *id = NULL; *n = 0;
  if ((*p >= '0' && *p <= '9') || (*p == '.' && p[1] >= '0' && p[1] <= '9')) {
    while (isalnum((unsigned char)*p) || *p == '.' || ((*p == '+' || *p == '-') && (p[-1] == 'p' || p[-1] == 'e'))) p++;
    return p;
  }
  if (isalpha((unsigned char)*p) || *p == '_') {
    *id = p;
    while (isalnum((unsigned char)*p) || *p == '_') p++;
    *n = (size_t)(p - *id);
    return p;
  }
  return p + 1;
}
/* Whether the identifier is a region's local: r<instance>_<kind><number>, kind one of `kinds`. */
static int rg_ctok_local(const char *id, size_t n, const char *kinds) {
  size_t k = 1;
  if (n < 5 || id[0] != 'r' || !isdigit((unsigned char)id[1])) return 0;
  while (k < n && isdigit((unsigned char)id[k])) k++;
  if (k + 2 >= n || id[k] != '_' || strchr(kinds, id[k + 1]) == NULL) return 0;
  for (k += 2; k < n; k++) if (!isdigit((unsigned char)id[k])) return 0;
  return 1;
}
static int rg_ctok_count(const char *buf, const char *id, size_t n) {
  int c = 0;
  const char *p = buf;
  while ((p = memmem(p, strlen(p), id, n)) != NULL) {
    if ((p == buf || !(isalnum((unsigned char)p[-1]) || p[-1] == '_')) && !(isalnum((unsigned char)p[n]) || p[n] == '_')) c++;
    p += n;
  }
  return c;
}
/* Whether the code from p to the statement at `to` only computes numbers in the region's locals: no call, no exit, no load, no branch. A block boundary may lie in
   between when the block is entered from the code before it alone. */
static int rg_text_pure(const char *buf, const char *p, const char *to) {
  static const char *const ok[] = { "double", "int32_t", "uint32_t", "void", "q2_toi32", "rggen_", "x_" };
  while (p < to) {
    const char *id;
    size_t n, k;
    if (p[0] == '/' && p[1] == '*') { p = strstr(p, "*/"); if (p == NULL) return 0; p += 2; continue; }
    if (*p == '#' || *p == '[' || *p == '"' || *p == '?' || (*p == '-' && p[1] == '>')) return 0;
    p = rg_ctok(p, &id, &n);
    if (id == NULL) continue;
    if (n == 4 && memcmp(id, "goto", 4) == 0) {
      const char *l1, *l2;
      size_t n1, n2;
      while (*p == ' ') p++;
      p = rg_ctok(p, &l1, &n1);
      if (l1 == NULL || !rg_ctok_local(l1, n1, "B") || *p != ';') return 0;
      for (p++; *p == ' ' || *p == '\n'; p++) {}
      p = rg_ctok(p, &l2, &n2);
      if (l2 == NULL || n1 != n2 || memcmp(l1, l2, n1) != 0 || *p != ':' || rg_ctok_count(buf, l1, n1) != 2) return 0;
      continue;
    }
    if (rg_ctok_local(id, n, "vid")) continue;
    for (k = 0; k < sizeof(ok) / sizeof(ok[0]); k++) if (strlen(ok[k]) == n && memcmp(ok[k], id, n) == 0) break;
    if (k == sizeof(ok) / sizeof(ok[0])) return 0;
  }
  return 1;
}
/* A number stored to a captured variable that is stored again before anything can look at it: the first store goes. The later store lets the value go that the variable
   held before both. The reads in between already take the stored number from its local (rg_cellm_find). */
static void rg_dead_cells(char *buf) {
  static const char head[] = "{ JSValue *vp_ = q2_vref_ptr(", num[] = "*vp_ = n_; Q2_FREEC(ctx, o_); }";
  char *p = buf;
  while (p != NULL && (p = strstr(p, head)) != NULL) {
    char *cell = p + sizeof(head) - 1, *ce = strstr(cell, ", o_ = *vp_, n_ = "), *end, *q, *t;
    int local = 0;
    if (ce == NULL) return;
    for (t = cell; t < ce; t++) if (*t == 'r' && isdigit((unsigned char)t[1])) local = 1;   /* the function object is in a local, which can change */
    end = strchr(ce, '\n');
    if (end == NULL) return;
    while (*end == ' ' || *end == '\n') end++;
    if (local || strncmp(end, num, sizeof(num) - 1) != 0) { p = ce; continue; }
    end += sizeof(num) - 1;
    q = strstr(end, head);
    if (q != NULL && strncmp(q + sizeof(head) - 1, cell, (size_t)(ce - cell) + 8) == 0 && rg_text_pure(buf, end, q))
      for (t = p; t < end; t++) if (*t != '\n') *t = ' ';
    p = q;
  }
}
static int region_emit1(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn, int loopinl) {
  RCtx *c;
  char (*rootcur)[40];
  int i, ok = 0, g;
  char *buf = NULL;
  g_fcut_mark = 0;
  size_t blen = 0;
  FILE *o;
  {
    /* bisection knobs: regions whose digest starts with ..._SKIP are refused, and with ..._ONLY set only those regions are made */
    const char *sk_ = getenv("QJS_AOT_REGION_SKIP"), *on_ = getenv("QJS_AOT_REGION_ONLY");
    if ((sk_ != NULL && *sk_ && strncmp(hex, sk_, strlen(sk_)) == 0) || (on_ != NULL && *on_ && strncmp(hex, on_, strlen(on_)) != 0)) {
      snprintf(why, whyn, "skipped by QJS_AOT_REGION_SKIP/ONLY");
      return 0;
    }
  }
  if (qjsaot_region_mode() == 0) { snprintf(why, whyn, "off (QJS_AOT_REGION=0)"); return 0; }
  g_meas_s = g_meas_d = g_meas_np = g_meas_nn = 0; g_meas_kind[0] = g_meas_kind[1] = g_meas_kind[2] = 0;
  c = rg_ctx_new();
  g_rgm_c = c;
  rootcur = calloc(256, 40);
  if (c == NULL || rootcur == NULL) { snprintf(why, whyn, "no memory"); rg_ctx_free(c); free(rootcur); return 0; }
  c->hex = hex;
  c->fi = fi;
  c->loopinl = loopinl;
  if (!root->ok || root->g->func_kind != 0 || root->g->ctl_count != 0) { snprintf(why, whyn, "not a plain function"); goto done; }
  {
    int has_loop = 0, b;
    for (b = 0; b < root->nblocks; b++) {
      int s;
      if (root->rpo_pos != NULL && root->rpo_pos[b] < 0) continue;
      for (s = 0; s < root->blocks[b].nsucc; s++)
        if (root->rpo_pos != NULL && root->rpo_pos[root->blocks[b].succ_block[s]] <= root->rpo_pos[b]) has_loop = 1;
    }
    if (!has_loop && !sel_is_root(fi)) {
      int k_, has_cons = 0;
      for (k_ = 0; k_ < root->ninsns; k_++)
        if (root->insns[k_].rop == ROP_construct) { has_cons = 1; break; }
      if (!has_cons) { snprintf(why, whyn, "no loop and not a selected root"); goto done; }
    }
    if (rg_trust_on() && getenv("QJS_AOT_REGION_VIRT") == NULL) {
      /* the ordinary body replaces some object of this function by its fields (a virtual object): a region would allocate it */
      int k_;
      for (k_ = 0; k_ < root->ninsns; k_++) if (root->insns[k_].vk != 0) { snprintf(why, whyn, "the ordinary body keeps an object virtual"); goto done; }
    }
    if (!has_loop && rg_trust_on()) {
      /* a recursion with no loop of its own: a region adds nothing to the ordinary compiled body (no loop to keep in registers), and its calls
         cost a C frame per level */
      int k_;
      for (k_ = 0; k_ < root->ninsns; k_++) {
        const Q2Insn *ci_ = &root->insns[k_];
        const JSAotGenFunc *tg_[4];
        int nt_, t_;
        if (ci_->rop != ROP_call && ci_->rop != ROP_call_method) continue;
        nt_ = qjs_aot_bundle_targets(root->g, ci_->pc, tg_, 4);
        for (t_ = 0; t_ < nt_; t_++) if (tg_[t_] == root->g) { snprintf(why, whyn, "a recursion with no loop (the ordinary body serves it)"); goto done; }
      }
    }
  }
  g_rgc = c;
  /* the root is instance 0; it is the caller's Q2Func (not owned) */
  rg_newinst(c, 0);
  c->in[0]->q = *root;
  c->in[0]->g = root->g;
  snprintf(c->in[0]->pfx, sizeof(c->in[0]->pfx), "r0_");
  c->in[0]->id = 0;
  c->in[0]->owner_g = -1;
  snprintf(c->in[0]->self, sizeof(c->in[0]->self), "f_this");
  c->nin = 1;
  { int k_; for (k_ = 0; k_ < root->ninsns; k_++) if (root->insns[k_].rop == ROP_make_closure) c->cbany = 1; }
  c->emit = 0;
  c->nck2 = 0; c->ck_epoch = 0;
  if (!rg_walk_inst(c, 0, NULL, root)) { snprintf(why, whyn, "%s", c->why[0] ? c->why : "the region does not compile"); goto cleanup; }
  c->lent = rg_lent_mask(c, root);
  rg_lent_pred_set(hex, c->lent);
  if (rg_trust_on()) {
    /* profitability: one C function holding thousands of inlined values compiles to spill-bound code (and minutes of compile); until a region can call a
       hot callee out of line, such a tree stays with the regions of its parts */
    int vt = 0, ia;
    for (ia = 0; ia < c->nin; ia++) if (!c->in[ia]->ool) vt += c->in[ia]->q.nvalues;
    if (rg_line_cap() > 0 && g_ncut < 1000) {
      /* the line cap: estimate = lines-per-value * values of the instances not called out of line; cut the largest subtrees first, preserving small leaf callees */
      int cap = rg_line_cap(), lpv = rg_lines_per_value(), nin = c->nin, cut_any = 0, rounds = 0;
      int hotv_ = getenv("QJS_AOT_REGION_HOTKEEP") != NULL ? atoi(getenv("QJS_AOT_REGION_HOTKEEP")) : RG_CUT_HOT_VALUES, over_ = 0;
      unsigned long long rent_ = c->in[0]->g != NULL ? qjs_aot_prof_entries(c->in[0]->g->digest) : 0;
      long est;
      int *sub = calloc((size_t)nin, sizeof(int)), *gone = calloc((size_t)nin, sizeof(int)), *has_ch = calloc((size_t)nin, sizeof(int));
      unsigned long long *cnt = calloc((size_t)nin, sizeof(unsigned long long));
      if (sub == NULL || gone == NULL || has_ch == NULL || cnt == NULL) { free(sub); free(gone); free(has_ch); free(cnt); snprintf(why, whyn, "no memory"); goto cleanup; }
      for (ia = 0; ia < nin; ia++) {
        const RInst *Ia = c->in[ia];
        cnt[ia] = Ia != NULL && Ia->par >= 0 && c->in[Ia->par] != NULL && c->in[Ia->par]->g != NULL ? qjs_aot_prof_site_calls(c->in[Ia->par]->g->digest, Ia->par_pc_after) : ~0ull;
      }
      for (;;) {
        int best = -1, k, a, pass_;
        est = 0;
        for (ia = 0; ia < nin; ia++) { sub[ia] = 0; has_ch[ia] = 0; }
        for (ia = nin - 1; ia >= 0; ia--) {
          const RInst *Ia = c->in[ia];
          int anc_gone = 0;
          if (Ia == NULL) continue;
          for (a = ia; a >= 0 && !anc_gone; a = c->in[a]->par) { if (gone[a]) anc_gone = 1; if (a == 0) break; }
          if (anc_gone || Ia->ool) continue;
          sub[ia] += Ia->q.nvalues;
          if (Ia->par >= 0) { sub[Ia->par] += sub[ia]; has_ch[Ia->par] = 1; }
          est += (long)Ia->q.nvalues * lpv;
        }
        if (est <= cap || (over_ && est <= RG_HOT_MAXV * lpv) || rounds++ > 400) break;
        for (pass_ = 0; pass_ < 2 && best < 0; pass_++) {
          for (k = 1; k < nin; k++) {
            const RInst *Ik = c->in[k];
            int anc_gone = 0;
            if (Ik == NULL || gone[k] || Ik->ool || Ik->fresh || Ik->wrap || Ik->cons > 0 || Ik->par < 0) continue;
            if (pass_ == 0 && !has_ch[k] && Ik->q.nvalues <= 120) continue;
            if (!has_ch[k] && Ik->q.nvalues <= RG_CUT_MIN_VALUES) continue;
            /* A callee that is not light can end up with no compiled entry (a region root has none): called out of line it goes through the interpreter, which costs more than
               a small body. A small one is kept whole: its own callees stay expanded in it, as they are in its body out of line. */
            if (hotv_ > 0) { int kept_ = 0; for (a = k; a > 0 && !kept_; a = c->in[a]->par) kept_ = sub[a] <= hotv_ && cnt[a] != ~0ull && cnt[a] >= rent_ && rent_ > 0; if (kept_) continue; }
            { int kept_ = 0; for (a = k; a > 0 && !kept_; a = c->in[a]->par) kept_ = c->in[a]->g != NULL && !c->in[a]->g->light_ok && sub[a] <= RG_CUT_NOENTRY_VALUES; if (kept_) continue; }
            for (a = Ik->par; a >= 0 && !anc_gone; a = c->in[a]->par) { if (gone[a]) anc_gone = 1; if (a == 0) break; }
            if (anc_gone) continue;
            if (best < 0 || cnt[k] < cnt[best] || (cnt[k] == cnt[best] && sub[k] > sub[best])) best = k;
          }
        }
        if (best < 0 && hotv_ > 0 && est > RG_HOT_MAXV * lpv) { hotv_ = 0; over_ = 1; continue; }   /* too large even so: the hot callees go too, the least called first, until it fits */
        if (best < 0) break;
        if (hotv_ > 0 && rent_ > 0 && cnt[best] != ~0ull && cnt[best] >= rent_ && est <= 2l * cap && (long)sub[best] * lpv * 10 > est * 9) break;   /* nearly the whole region, a little over the cap: out of line, it is a call on every entry and leaves an empty caller */
        /* a callee the region's own loops run many times per entry: the call is paid on every turn of the loop, the size only once */
        if (hotv_ > 0 && rent_ > 0 && cnt[best] != ~0ull && cnt[best] / rent_ >= RG_CUT_LOOP_CALLS && est <= RG_HOT_MAXV * lpv && getenv("QJS_AOT_REGION_NOLOOPKEEP") == NULL) break;
        gone[best] = 1;
        if (g_ncut < 1024) { g_cut[g_ncut++] = c->in[best]->key; cut_any = 1; }
      }
      if (cut_any) {
        if (getenv("QJS_AOT_REGION_INSTS") != NULL || getenv("QJS_AOT_FN_LINE_CAP_LOG") != NULL)
          fprintf(stderr, "fn-line-cap root=%s cap=%d est_before=%ld est_after=%ld cut=%d of %d instances\n", hex, cap, (long)vt * lpv, est, g_ncut, nin);
        free(sub); free(gone); free(has_ch); free(cnt);
        g_cut_retry = 1;
        snprintf(why, whyn, "line cap: walking again with %d instances out of line", g_ncut);
        goto cleanup;
      }
      free(sub); free(gone); free(has_ch); free(cnt);
    }
    /* the size the cut above settles for: a region it kept whole at this size is made of callees called at least as often as the region is entered */
    if (vt > (getenv("QJS_AOT_REGION_MAXV") ? atoi(getenv("QJS_AOT_REGION_MAXV")) : RG_HOT_MAXV)) { snprintf(why, whyn, "too large: %d values in %d inlined instances (profitability)", vt, c->nin); goto cleanup; }
  }
  {
    /* a profiled method dispatch with no bound receiver shapes would emit a helper that always fails */
    int gi_, q_, nprof_ = 0;
    for (q_ = 0; q_ < c->ndsh; q_++) if (c->dsh[q_].k == RG_KPROF) nprof_++;
    for (gi_ = 0; gi_ < c->ngd; gi_++) {
      if (c->gd[gi_].dispatch && c->gd[gi_].pmeth && (c->gd[gi_].npq == 0 || (c->gd[gi_].npq < 0 && nprof_ == 0))) {
        snprintf(why, whyn, "pc %d: .%s: profiled method dispatch has no bound receiver shape", c->gd[gi_].pc, c->gd[gi_].method);
        goto cleanup;
      }
    }
  }
  if (rg_trust_on() && c->ncb == 0 && getenv("QJS_AOT_REGION_NUMERIC") == NULL && !rg_any_construct(c) && (!rg_any_ool(c) || (c->ncls == 0 && c->ngd == 0 && rg_stores_double(c))) &&
      ((c->ncls == 0 && (c->nin == 1 || (getenv("QJS_AOT_REGION_NOINLGATE") == NULL && rg_stores_double(c))) && !rg_any_dispatch(c)) || (getenv("QJS_AOT_REGION_DBLGATE") != NULL && c->ngd == 0 && rg_stores_double(c)))) {   /* rule (b) is off by default (f64 S2): QJS_AOT_REGION_DBLGATE=1 brings it back */
    /* nothing a region does better than the ordinary body: no object is made, nothing is called out of line (unless the work only stores doubles and binds no class:
       the ordinary body makes the same calls, and checks the arrays of a loop once instead of at each access), and either nothing is inlined and no class is bound (a loop of
       numbers and arrays), or no call is resolved by class or method (no guard at all: plain calls of constant functions,
       field reads and writes of one known class, element reads, numbers), nothing is called out of line, and the work stores doubles. The ordinary body is typed and unboxed
       (a double stays in a register); the region would box every double it stores. */
    snprintf(why, whyn, "nothing for a region (monomorphic field, element and double work only: the ordinary body is typed and unboxed)%s", c->nin > 1 && c->ncls == 0 ? " [inlined numeric work that stores doubles; QJS_AOT_REGION_NOINLGATE=1 lifts it]" : "");
    goto cleanup;
  }
  if (g_rg_dry) {
    int k_, j_;
    for (k_ = 0; k_ < c->ncls; k_++) {
      if (!c->cls[k_].need_layout) continue;
      if (c->cls[k_].nn > 0 && region_class_ambiguous(c->cls[k_].names, c->cls[k_].nn)) continue;   /* no layout is asked for a class the region may not use */
      for (j_ = 0; j_ < g_rg_nneed && strcmp(g_rg_need[j_], c->cls[k_].ctor) != 0; j_++) {}
      if (j_ == g_rg_nneed && g_rg_nneed < 256) snprintf(g_rg_need[g_rg_nneed++], 48, "%s", c->cls[k_].ctor);
      {
        /* a class whose constructor function carries no name of its own (a class declaration reads its name from the binding) is found by its digest */
        char dg_[33];
        int dj_;
        if (qjs_aot_bundle_site_ctor_digest(c->cls[k_].site, dg_)) {
          for (dj_ = 0; dj_ < g_rg_nneeddg && strcmp(g_rg_needdg[dj_], dg_) != 0; dj_++) {}
          if (dj_ == g_rg_nneeddg && g_rg_nneeddg < 64) snprintf(g_rg_needdg[g_rg_nneeddg++], 33, "%s", dg_);
        }
      }
      if (strchr(c->cls[k_].ctor, '.') != NULL) {
        int sj_, dj_;
        for (sj_ = 0; sj_ < c->nsc; sj_++) if (c->sc_site[sj_] == c->cls[k_].site && c->sc_dg[sj_][0]) {
          for (dj_ = 0; dj_ < g_rg_nneeddg && strcmp(g_rg_needdg[dj_], c->sc_dg[sj_]) != 0; dj_++) {}
          if (dj_ == g_rg_nneeddg && g_rg_nneeddg < 64) snprintf(g_rg_needdg[g_rg_nneeddg++], 33, "%s", c->sc_dg[sj_]);
        }
      }
    }
    snprintf(why, whyn, "dry pass");
    goto cleanup;
  }
  {
    /* a class whose fixed-slot reads the word depends on needs a contracted layout in the unit; without one the init fails at run time and the root falls to the generic body (slower than no region) */
    int k_;
    for (k_ = 0; k_ < c->ncls; k_++) {
      int ok_ = c->cls[k_].nn > 0 ? region_layout_for(c->cls[k_].names, c->cls[k_].nn) : 1;
      if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "why: layout check root %.8s class %s need=%d nn=%d -> %d\n", hex, c->cls[k_].ctor, c->cls[k_].need_layout, c->cls[k_].nn, ok_);
      if (c->cls[k_].need_layout && !ok_ && getenv("QJS_AOT_REGION_NOLAYOUTCHECK") == NULL) {
        snprintf(why, whyn, "class %s has no usable contracted layout in the unit (its init would fail at run time and the generic body would run for good)", c->cls[k_].ctor);
        goto cleanup;
      }
    }
  }
  /* the second pass: the instances are created again in the same order */
  {
    c->nin_total = c->nin;
    c->nin = 1;
    rg_sr_decide(c);
    rg_ty_decide(c);
    rg_lone_types(c);
    rg_sk_fref(c);
    rg_virt_decide(c);
    if (getenv("QJS_AOT_REGION_NOVIRTTY") == NULL) {
      int kv_, anyv_ = 0;
      for (kv_ = 0; kv_ < c->ncons; kv_++) if (c->cons[kv_].virt) anyv_ = 1;
      if (anyv_) {
        /* the second type round may only refine the typed locals: every construct's storage decision (stack, virtual, escape, pairing, field boxing classes and coverage) must come out unchanged */
        RCons *snap_ = getenv("QJS_AOT_REGION_VIRTCHECK") != NULL ? malloc((size_t)c->ncons * sizeof(RCons)) : NULL;
        if (snap_ != NULL) memcpy(snap_, c->cons, (size_t)c->ncons * sizeof(RCons));
        rg_ty_decide(c);
        if (snap_ != NULL) {
          for (kv_ = 0; kv_ < c->ncons; kv_++) {
            const RCons *a_ = &snap_[kv_], *b_ = &c->cons[kv_];
            if (a_->virt != b_->virt || a_->stack != b_->stack || a_->esc != b_->esc || a_->sk_pair != b_->sk_pair || a_->vok != b_->vok || a_->vcov != b_->vcov || a_->nn != b_->nn || a_->chi != b_->chi || a_->par != b_->par || memcmp(a_->vcls, b_->vcls, sizeof(a_->vcls)) != 0 || memcmp(a_->vty, b_->vty, sizeof(a_->vty)) != 0) {
              fprintf(stderr, "VIRTCHECK: cons %d changed its storage decision in the second type round\n", kv_);
              e_fatal("internal inconsistency (see the message above)", NULL);
            }
          }
          free(snap_);
        }
      }
    }
    if (c->nnative > 0 && getenv("QJS_AOT_REGION_NATGATE") != NULL) {
      int ia, va, nf = 0;
      for (ia = 0; ia < c->nin_total; ia++) if (c->in[ia] != NULL && c->in[ia]->ty != NULL) for (va = 0; va < c->in[ia]->q.nvalues; va++) if (c->in[ia]->ty[va] == RT_F64) nf++;
      if (nf > 0) { snprintf(why, whyn, "a typed (double) region calls %d native function(s) out of line [gate on by QJS_AOT_REGION_NATGATE=1: the temporary gate of f64 S2, off since Math inlining]", c->nnative); goto cleanup; }
    }
  }
  o = open_memstream(&buf, &blen);
  if (o == NULL) { snprintf(why, whyn, "no memory"); goto cleanup; }
  c->o = o;
  c->emit = 1;
  if (getenv("QJS_AOT_FASTSTATS") != NULL) {
    fprintf(o, "static unsigned long rgx_%s[%d], rgw_%s[4097];\n", hex, RG_MAXX + 1, hex);
    if (getenv("QJS_AOT_FASTSTATS") != NULL) fprintf(o, "static unsigned long rgn_%s[%d], rgm_%s[%d];\n", hex, RG_MAXC + 1, hex, RG_MAXC + 1);
    
    fprintf(o, "static int rgxpc_%s[%d];\n", hex, RG_MAXX + 1);
  }
  {
    /* the constant paths whose value the bundle shows (an int stored once): the code uses the int, the init checks the bound value is it */
    int q_;
    for (q_ = 0; q_ < c->ncp; q_++)
      c->cpk[q_] = c->cpn[q_] == 2 && getenv("QJS_AOT_REGION_NOCPK") == NULL && qjs_aot_bundle_const_int(c->cp[q_][0], c->cp[q_][1], &c->cpv[q_]);
    if (getenv("QJS_AOT_REGION_NOCPK") == NULL) rg_gfold(c);   /* F64: a global the profile saw hold one int is a literal too */
  }
  rg_emit_learners(c);
  if (getenv("QJS_AOT_REGION_INSTS") != NULL) {
    /* census: the instances of this region (r<id> in the C text), for tools/aot/inline-census.py */
    int ia;
    for (ia = 0; ia < c->nin_total; ia++) {
      char hx[33];
      if (c->in[ia] == NULL) continue;
      rg_hexof(c->in[ia]->g, hx);
      {
        const RInst *Ia = c->in[ia];
        unsigned long long sc = 0;
        if (Ia->par >= 0 && c->in[Ia->par] != NULL) sc = qjs_aot_prof_site_calls(c->in[Ia->par]->g->digest, Ia->par_pc_after);
        else sc = qjs_aot_prof_entries(Ia->g->digest);
        fprintf(stderr, "region-inst root=%s id=%d fn=%s name=%s line=%d par=%d depth=%d call_pc=%d sitecalls=%llu entries=%llu rootent=%llu\n", hex, ia, hx, Ia->g->name[0] ? Ia->g->name : "<anon>", Ia->g->line, Ia->par, Ia->depth, Ia->par_call_pc, sc, qjs_aot_prof_entries(Ia->g->digest), qjs_aot_prof_entries(c->in[0]->g->digest));
      }
    }
  }
  if (c->nin_total > 1) {
    /* what an exit inside inlined code needs: the callees' generic bodies, their frame sizes, and the function that builds the chain of frames and runs it */
    int ia, ib;
    for (ia = 1; ia < c->nin_total; ia++) {
      char hx[33], hy[33];
      int dup = 0;
      rg_hexof(c->in[ia]->g, hx);
      for (ib = 1; ib < ia && !dup; ib++) { rg_hexof(c->in[ib]->g, hy); dup = strcmp(hx, hy) == 0; }
      if (dup) continue;
      if (!e_nogeneric())
        fprintf(o, "%sJSValue aot_g_%s(JSContext *, JSRegRun *, JSValue *, uint32_t);\n#ifndef Q2_FR_%s\n#error \"region %s: the inlined function %s is not in the unit\"\n#endif\n", e_linkage(), hx, hx, hex, hx);
      else   /* a function without a body here has its program's registers; one with a body is scanned over that body's, whoever runs the frame */
        fprintf(o, "#ifndef Q2_FR_%s\n#define Q2_FR_%s %d\n#endif\n", hx, hx, qjs_aot_regs_of_gen(c->in[ia]->g));
    }
    if (e_nogeneric())
      fprintf(o, "static JSValue rg_cont_%s(JSContext *c_, JSRegRun *f_, JSValue *fr_, uint32_t pc_) { return qjs_aot_deopt(c_, f_, fr_, pc_, QJS_AOT_NO_SITE); }\n", hex);
    fprintf(o, "static int rg_pollp_%s;\n", hex);
    if (getenv("QJS_AOT_REGION_WRAPEXIT_BUILD") != NULL) fprintf(o, "static int rg_wrapexit_%s(void) { static int n = -1, k; if (n < 0) { const char *e = getenv(\"QJS_AOT_REGION_WRAPEXIT\"); n = e ? atoi(e) : 0; } return n > 0 && ++k %% n == 0; }\n", hex);
    fprintf(o, "static int rg_nof_%s(void) { static int v = -1; if (v < 0) v = getenv(\"QJS_AOT_REGION_NOFRAMES\") != NULL; return v; }\n", hex);
    fprintf(o, "#ifndef RGFC_T\n#define RGFC_T 1\n/* one frame of an exit's chain: the generic body to continue in, where, the register that takes the next frame's result, the frame size, and the registers handed over */\n");
    fprintf(o, "typedef struct RgFC { JSValue (*g)(JSContext *, JSRegRun *, JSValue *, uint32_t); uint32_t pc, cap_pc; uint16_t dst, slots, nlv, nargs; uint8_t ctor, pic, nvar, v0, v1; const uint16_t *offs; const uint32_t *ctl; uint8_t nctl; } RgFC;\n#endif\n");
    fprintf(o, "static JSValue rg_chain_%s(JSContext *ctx, JSRegRun *parent, const RgFC *fc, JSObject *const *cos, const JSValue *dv, int n)\n{\n", hex);
    fprintf(o, "  const RgFC *c = fc;\n  JSObject *co = cos[0];\n  uint8_t *cb = *(uint8_t **)((uint8_t *)co + QJS_AOT_OFF_OBJECT_FUNC_BYTECODE);\n");
    fprintf(o, "  JSContext *realm = *(JSContext **)(cb + QJS_AOT_OFF_FNBC_REALM);\n  uint8_t *rt = *(uint8_t **)((uint8_t *)ctx + QJS_AOT_OFF_CTX_RT);\n");
    /* a frame with try/finally: it is built as an engine record with its control stack (the callee it waits on runs first; an exception it throws is the record's to unwind) */
    fprintf(o, "  if (__builtin_expect(c->ctl != NULL, 0)) {\n    JSValue lvv[c->nlv + 1]; uint16_t of2[c->nlv + 1]; int nn = c->nlv, exc = 0, k2; uint32_t rpc = c->pc;\n");
    fprintf(o, "    for (k2 = 0; k2 < c->nlv; k2++) { lvv[k2] = (dv + 1 + c->nargs)[k2]; of2[k2] = c->offs[k2]; }\n");
    fprintf(o, "    if (n > 1) {\n      JSValue r2 = rg_chain_%s(ctx, parent, fc + 1, cos + 1, dv + 1 + c->nargs + c->nlv, n - 1);\n", hex);
    fprintf(o, "      if (JS_IsException(r2)) { exc = 1; rpc = c->cap_pc; }\n      else if (fc[1].ctor) { JS_FreeValue(ctx, r2); lvv[nn] = dv[1 + c->nargs + c->nlv]; of2[nn++] = c->dst; }\n      else { lvv[nn] = r2; of2[nn++] = c->dst; }\n    }\n");
    fprintf(o, "    return qjs_aot_resume_ctl(ctx, co, dv[0], (JSValue *)(dv + 1), c->nargs, rpc, lvv, of2, nn, c->ctl, c->nctl, exc);\n  }\n");
    fprintf(o, "  JSValue mem[c->slots] __attribute__((aligned(16)));\n  uint8_t *nf = (uint8_t *)mem;\n  JSValue *vb = mem + QJS_AOT_LIGHT_PREFIX_SLOTS;\n  JSValue *regs = vb + c->nvar;\n");
    fprintf(o, "  const JSValue *lv = dv + 1 + c->nargs;\n  JSRegRun *prev;\n  JSValue ret;\n  int k;\n");
    fprintf(o, "  if (c->pic && *(void **)(cb + QJS_AOT_OFF_FNBC_REGVM_PIC) == NULL) { if (qjs_aot_pic_ensure(ctx, co) < 0) return JS_EXCEPTION; }\n");
    fprintf(o, "  *(JSRegRun **)(nf + QJS_AOT_OFF_REGRUN_CALLER) = parent;\n  *(void **)(nf + QJS_AOT_OFF_REGRUN_RET_IP) = NULL;\n  *(void **)(nf + QJS_AOT_OFF_REGRUN_B) = cb;\n");
    fprintf(o, "  *(void **)(nf + QJS_AOT_OFF_REGRUN_PIC) = *(void **)(cb + QJS_AOT_OFF_FNBC_REGVM_PIC);\n  *(JSValue **)(nf + QJS_AOT_OFF_REGRUN_FR) = regs;\n");
    fprintf(o, "  *(void **)(nf + QJS_AOT_OFF_REGRUN_VAR_REFS) = *(void **)((uint8_t *)co + QJS_AOT_OFF_OBJECT_FUNC_VAR_REFS);\n  *(JSValue **)(nf + QJS_AOT_OFF_REGRUN_VAR_BUF) = c->nvar ? vb : NULL;\n");
    fprintf(o, "  *(JSValue **)(nf + QJS_AOT_OFF_REGRUN_ARG_BUF) = (JSValue *)(dv + 1);\n");
    fprintf(o, "  *(uint64_t *)(nf + QJS_AOT_OFF_REGRUN_HDR_PACK) = ((uint64_t)(uint16_t)c->nargs << 16) | ((uint64_t)(uint32_t)(QJS_AOT_REGVM_FLAG_LIGHT | QJS_AOT_REGVM_FLAG_C_ENTRY | QJS_AOT_REGVM_FLAG_STACK | (c->nvar ? 0 : QJS_AOT_REGVM_FLAG_TRIVIAL_RET) | (realm == ctx ? QJS_AOT_REGVM_FLAG_SAME_REALM : 0)) << 32);\n");
    fprintf(o, "  *(JSObject **)(nf + QJS_AOT_OFF_REGRUN_FUNC) = co;\n  *(void **)(nf + QJS_AOT_OFF_REGRUN_CAP_IP) = NULL;\n  *(void **)(nf + QJS_AOT_OFF_REGRUN_SF) = NULL;\n  *(JSValue *)(nf + QJS_AOT_OFF_REGRUN_THIS_OBJ) = dv[0];\n");
    fprintf(o, "  for (k = 0; k < (int)c->slots - QJS_AOT_LIGHT_PREFIX_SLOTS; k++) __builtin_memcpy(&vb[k], &e_undefined_value, sizeof(JSValue));\n");
    fprintf(o, "  if (c->v1) vb[c->v1 - 1] = JS_UNINITIALIZED;\n  if (c->v0) vb[c->v0 - 1] = JS_DupValue(ctx, dv[0]);\n");
    fprintf(o, "  for (k = 0; k < c->nlv; k++) AOT_SET_B(ctx, regs, c->offs[k], lv[k]);\n");
    fprintf(o, "  prev = *(JSRegRun **)(rt + QJS_AOT_OFF_RT_REGVM_CUR);\n  *(JSRegRun **)(rt + QJS_AOT_OFF_RT_REGVM_CUR) = (JSRegRun *)nf;\n");
    fprintf(o, "  if (n > 1) {\n    JSValue r;\n    *(const uint8_t **)(nf + QJS_AOT_OFF_REGRUN_CAP_IP) = *(const uint8_t *const *)(cb + QJS_AOT_OFF_FNBC_REGVM_CODE) + c->cap_pc;\n");
    fprintf(o, "    r = rg_chain_%s(ctx, (JSRegRun *)nf, fc + 1, cos + 1, dv + 1 + c->nargs + c->nlv, n - 1);\n", hex);
    fprintf(o, "    if (__builtin_expect(JS_IsException(r), 0)) { *(JSRegRun **)(rt + QJS_AOT_OFF_RT_REGVM_CUR) = prev; if (c->nvar) qjs_aot_light_release(realm, (JSRegRun *)nf); return r; }\n");
    fprintf(o, "    if (fc[1].ctor) { JS_FreeValue(ctx, r); AOT_SET_B(ctx, regs, c->dst, dv[1 + c->nargs + c->nlv]); }\n");
    fprintf(o, "    else if (JS_VALUE_HAS_REF_COUNT(r)) qjs_aot_set_reg_p(ctx, regs, c->dst, r);\n    else AOT_SET_B(ctx, regs, c->dst, r);\n  }\n");
    fprintf(o, "  if (n == 1 && __builtin_expect(rg_pollp_%s, 0)) { rg_pollp_%s = 0; if (qjs_aot_poll_fl(ctx) < 0) { *(JSRegRun **)(rt + QJS_AOT_OFF_RT_REGVM_CUR) = prev; if (c->nvar) qjs_aot_light_release(realm, (JSRegRun *)nf); return JS_EXCEPTION; } }\n  ret = c->g(realm, (JSRegRun *)nf, regs, c->pc);\n  *(JSRegRun **)(rt + QJS_AOT_OFF_RT_REGVM_CUR) = prev;\n  if (c->nvar) qjs_aot_light_release(realm, (JSRegRun *)nf);\n  return ret;\n}\n", hex, hex);
  }
  if (getenv("QJS_AOT_FASTSTATS") != NULL) {
    int gg;
    fprintf(o, "static void __attribute__((destructor)) rg_stat_print_%s(void) { int i; for (i = 0; i < %d; i++) if (rgx_%s[i]) fprintf(stderr, \"region %s exit %%d at pc %%d: %%lu\\n\", i, rgxpc_%s[i], rgx_%s[i]);\n", hex, RG_MAXX, hex, hex, hex, hex);
    fprintf(o, "  fprintf(stderr, \"region %s entered %%lu\\n\", rgx_%s[%d]);\n", hex, hex, RG_MAXX);
    for (gg = 0; gg < c->ngd && !rg_trust_on(); gg++) fprintf(o, "  fprintf(stderr, \"region %s guard %d learned=%%d bad=%%d\\n\", rg_n_%s_%d, rg_bad_%s_%d);\n", hex, gg, hex, gg, hex, gg);
    fprintf(o, "}\n");
  }
  fprintf(o, "#ifndef RG_OWN_T\n#define RG_OWN_T 1\n/* the references an out-of-line call makes the region hold until it returns or leaves */\n");
  /* the list starts in the region's stack buffer (a negative capacity) and moves to the heap when it fills */
  fprintf(o, "static __attribute__((noinline)) void rg_own_grow(JSValue **p, int *cap) { int oc = *cap < 0 ? -*cap : *cap, nc = oc * 2; JSValue *q = *cap < 0 ? malloc((size_t)nc * sizeof(JSValue)) : realloc(*p, (size_t)nc * sizeof(JSValue)); if (q == NULL) abort(); if (*cap < 0) { memcpy(q, *p, (size_t)oc * sizeof(JSValue));\n#ifdef Q2_REGION_YOUNG\n  for (int i = 0; i < oc; i++) if (Q2_YVAL(q[i])) q2_note_young_(q[i]); /* the young collection does not scan the heap */\n#endif\n  } *p = q; *cap = nc; }\n");
  if (getenv("QJS_AOT_KO_NUMNORM") != NULL)   /* (the knock-out: the unguarded conversion, whose result for a double outside int32 the optimizer may assume away) */
    fprintf(o, "static inline __attribute__((always_inline)) JSValue rg_numnorm(JSValue v)\n{\n  if (Q2_ISF64(v)) { double d = JS_VALUE_GET_FLOAT64(v); int32_t i = (int32_t)d; if (d == (double)i && !(i == 0 && __builtin_signbit(d))) return JS_MKVAL(JS_TAG_INT, i); }\n  return v;\n}\n");
  else
  fprintf(o, "static inline __attribute__((always_inline)) JSValue rg_numnorm(JSValue v)\n{\n  if (Q2_ISF64(v)) { double d = JS_VALUE_GET_FLOAT64(v); if (d >= -2147483648.0 && d <= 2147483647.0) { int32_t i = (int32_t)d; if (d == (double)i && !(i == 0 && __builtin_signbit(d))) return JS_MKVAL(JS_TAG_INT, i); } }\n  return v;\n}\n");
  fprintf(o, "static inline __attribute__((always_inline)) void rg_own_add(JSValue **p, int *n, int *cap, JSValue v) { if (*n >= (*cap < 0 ? -*cap : *cap)) rg_own_grow(p, cap); (*p)[(*n)++] = v; }\n");
  /* A young cell is held like any other: the stack scan pins it only while it is young, and once promoted a full collection frees one in a dead cycle that no count
     holds, so the list takes a reference for a borrowed value and keeps the one it is handed. */
  fprintf(o, "static inline __attribute__((always_inline)) void rg_own_put(JSContext *ctx, JSValue **p, int *n, int *cap, JSValue v) { (void)ctx; if (!JS_VALUE_HAS_REF_COUNT(v)) return; %srg_own_add(p, n, cap, v);\n#ifdef Q2_REGION_YOUNG\n  if (__builtin_expect(*cap > 0, 0) && Q2_YVAL(v)) q2_note_young_(v); /* a reference handed over unrecorded (a new object's own) is found on the native stack only: in the heap list it is recorded */\n#endif\n}\n",
          getenv("QJS_AOT_REGION_KOYPUT") != NULL ? "\n#ifdef Q2_REGION_YOUNG\n  if (Q2_YVAL(v)) { JS_FreeValue(ctx, v); return; }\n#endif\n  " : "");
  fprintf(o, "static inline __attribute__((always_inline)) void rg_own_dup(JSContext *ctx, JSValue **p, int *n, int *cap, JSValue v) { if (!JS_VALUE_HAS_REF_COUNT(v)) return;%s (void)ctx; q2_dup_p(v); rg_own_add(p, n, cap, v); }\n",
          getenv("QJS_AOT_REGION_KOYDUP") != NULL ? "\n#ifdef Q2_REGION_YOUNG\n  if (Q2_YVAL(v)) return;\n#endif\n " : "");
  if (getenv("QJS_AOT_REGION_OWNSTAT") != NULL) fprintf(o, "static unsigned long q2_os_[4096]; __attribute__((destructor)) static void q2_os_dump(void) { int i; for (i = 0; i < 4096; i++) if (q2_os_[i]) fprintf(stderr, \"OWNRUN site %%d: %%lu\\n\", i, q2_os_[i]); }\n");
  fprintf(o, "static inline void rg_own_compact(JSContext *ctx, JSValue *p, int *n, int mark, const JSValue *keep, int nk) { int i, w = mark; for (i = mark; i < *n; i++) { int k, kept = 0; for (k = 0; k < nk; k++) if (JS_VALUE_GET_TAG(keep[k]) == JS_VALUE_GET_TAG(p[i]) && JS_VALUE_GET_PTR(keep[k]) == JS_VALUE_GET_PTR(p[i])) { kept = 1; break; } if (kept) p[w++] = p[i]; else JS_FreeValue(ctx, p[i]); } *n = w; }\n");
  fprintf(o, "static inline void rg_own_free(JSContext *ctx, JSValue *p, int n, int heap) { int i; for (i = 0; i < n; i++) JS_FreeValue(ctx, p[i]); if (heap) free(p); }\n#endif\n");
  fprintf(o, "#ifndef RG_IMG_T\n#define RG_IMG_T 1\n"
             "/* A stack object's block is made by copying an image: the bytes the engine's own qjs_aot_stack_object_init_cap writes for the class shape, taken once from a call of it. The words\n"
             "   that point into the block itself (the gc list head, twice, and the property array) are written for the block they are copied to. The size of the image comes from the engine's\n"
             "   layout header; an engine whose block is not the shape this assumes builds no image and every object is made by the call. */\n"
             "#ifndef RG_IMGW\n#define RG_IMGW(room) ((8 + QJS_AOT_OFF_OBJECT_U + (room) * QJS_AOT_SIZEOF_JSPROPERTY) / 8)\n#define RG_IMGPW ((8 + QJS_AOT_OFF_JSOBJECT_PROP) / 8)\n#define RG_IMGPU (8 + QJS_AOT_OFF_OBJECT_U)\n#endif\n"
             "static int rg_img_build(JSContext *ctx, void *shape, unsigned cap, uint64_t *img, unsigned nw)\n{\n"
             "  _Alignas(64) uint64_t b_[48] = {0};\n  JSValue t_;\n  unsigned i;\n  uintptr_t lo = (uintptr_t)b_, hi = lo + (uintptr_t)nw * 8;\n"
             "  if (nw > 48 || (QJS_AOT_OFF_JSOBJECT_PROP & 7) != 0 || RG_IMGPW <= 2 || RG_IMGPW >= nw) return 0;\n"
             "  t_ = qjs_aot_stack_object_init_cap(b_, (size_t)nw * 8, shape, cap);\n  if (JS_VALUE_GET_TAG(t_) != JS_TAG_OBJECT) return 0;\n"
             "  for (i = 0; i < nw; i++) {\n    uint64_t w = b_[i];\n    int self = w >= lo && w < hi;\n"
             "    if (i == 1 || i == 2) { if (w != lo + 8) goto bad; }\n    else if (i == RG_IMGPW) { if (w != lo + RG_IMGPU) goto bad; }\n    else if (self) goto bad;\n  }\n"
             "  memcpy(img, b_, (size_t)nw * 8);\n  img[1] = img[2] = img[RG_IMGPW] = 0;\n  qjs_aot_stack_release(ctx, t_, JS_UNDEFINED);\n  return 1;\n bad:\n  qjs_aot_stack_release(ctx, t_, JS_UNDEFINED);\n  return 0;\n}\n"
             "/* The release of a stack object none of whose fields can hold a reference: the shape's reference count goes down exactly as js_free_shape does it when the count stays above zero (the decrement,\n"
             "   no other work); when it would reach zero the engine's release does it, with the count untouched. */\n"
             "static inline __attribute__((always_inline)) void rg_skrel0(JSContext *ctx, JSValue v)\n{\n"
             "  uint8_t *p_ = (uint8_t *)JS_VALUE_GET_PTR(v);\n  void **shp_ = (void **)(p_ + QJS_AOT_OFF_JSOBJECT_SHAPE);\n  int *rc_ = (int *)((uint8_t *)*shp_ - QJS_AOT_RC_BACK);\n"
             "  if (__builtin_expect(*rc_ > 1, 1)) { --*rc_; *shp_ = NULL; } else qjs_aot_stack_release_m(ctx, v, 0u);\n}\n"
             "/* the release of a stack object whose reference-holding fields are the bits of a constant mask (below 8): those fields are tested in line, then the shape reference is dropped */\n"
             "#define RG_SKF_(i_) if (((m) >> (i_)) & 1u && (i_) < n_ && JS_VALUE_HAS_REF_COUNT(f_[i_])) JS_FreeValue(ctx, f_[i_]);\n"
             "static inline __attribute__((always_inline)) void rg_skrelm(JSContext *ctx, JSValue v, uint32_t m)\n{\n"
             "  uint8_t *p_ = (uint8_t *)JS_VALUE_GET_PTR(v);\n  void **shp_ = (void **)(p_ + QJS_AOT_OFF_JSOBJECT_SHAPE);\n"
             "  int n_ = *(const int *)((const uint8_t *)*shp_ + QJS_AOT_OFF_JSSHAPE_PROP_COUNT);\n  JSValue *f_ = q2_slotp(v, 0);\n"
             "  RG_SKF_(0) RG_SKF_(1) RG_SKF_(2) RG_SKF_(3) RG_SKF_(4) RG_SKF_(5) RG_SKF_(6) RG_SKF_(7)\n"
             "  { int *rc_ = (int *)((uint8_t *)*shp_ - QJS_AOT_RC_BACK);\n"
             "    if (__builtin_expect(*rc_ > 1, 1)) { --*rc_; *shp_ = NULL; } else qjs_aot_stack_release_m(ctx, v, 0u); }\n}\n#undef RG_SKF_\n"
             "static inline __attribute__((always_inline)) void rg_img_fix(uint64_t *d)\n{\n"
             "  d[1] = d[2] = (uint64_t)(uintptr_t)(d + 1);\n  d[RG_IMGPW] = (uint64_t)((uintptr_t)d + RG_IMGPU);\n}\n"
             "/* the copy is made in line, in constant pieces of at most 128 bytes (the width is a constant at every use), which the compiler makes vector moves: a library call or a\n"
             "   string move costs more than the dozen-odd moves */\n"
             "#define RG_IMGC_(n_, k_) if ((n_) > 16u * (k_)) memcpy(dd_ + 16u * (k_), is_ + 16u * (k_), ((n_) - 16u * (k_) < 16u ? (n_) - 16u * (k_) : 16u) * 8u);\n"
             "#define rg_img_copy(d_, img_, nw_) do { uint64_t *dd_ = (d_); const uint64_t *is_ = (img_); _Static_assert((nw_) <= 64u, \"the image fits four pieces\"); "
             "RG_IMGC_(nw_, 0) RG_IMGC_(nw_, 1) RG_IMGC_(nw_, 2) RG_IMGC_(nw_, 3) rg_img_fix(dd_); } while (0)\n"
             "#endif\n");
  fprintf(o, "#ifndef RG_EQV_T\n#define RG_EQV_T 1\n/* a == b (strict: ===) when the tags decide it with no code run: 1 with the answer, 0 to leave */\n");
  fprintf(o, "static inline __attribute__((always_inline)) int rg_eqv(JSValue a, JSValue b, int strict, int *out)\n{\n  int ta = JS_VALUE_GET_TAG(a), tb = JS_VALUE_GET_TAG(b);\n");
  fprintf(o, "  int na = ta == JS_TAG_NULL || ta == JS_TAG_UNDEFINED, nb = tb == JS_TAG_NULL || tb == JS_TAG_UNDEFINED;\n");
  fprintf(o, "  if ((ta == JS_TAG_INT || ta == JS_TAG_FLOAT64) && (tb == JS_TAG_INT || tb == JS_TAG_FLOAT64)) { double x_ = ta == JS_TAG_INT ? (double)JS_VALUE_GET_INT(a) : JS_VALUE_GET_FLOAT64(a), y_ = tb == JS_TAG_INT ? (double)JS_VALUE_GET_INT(b) : JS_VALUE_GET_FLOAT64(b); *out = x_ == y_; return 1; }\n");
  fprintf(o, "  if (ta == tb) { if (ta == JS_TAG_INT || ta == JS_TAG_BOOL) { *out = JS_VALUE_GET_INT(a) == JS_VALUE_GET_INT(b); return 1; } if (ta == JS_TAG_OBJECT || ta == JS_TAG_SYMBOL) { *out = JS_VALUE_GET_PTR(a) == JS_VALUE_GET_PTR(b); return 1; } if (na) { *out = 1; return 1; } if (ta == JS_TAG_STRING) return q2_str_eq(a, b, out); return 0; }\n");
  fprintf(o, "  if (na && nb) { *out = !strict; return 1; }\n");
  /* null or undefined against any other language value is false for == and === alike: neither converts the other side */
  fprintf(o, "  if (na || nb) { int to_ = na ? tb : ta; if (to_ == JS_TAG_INT || to_ == JS_TAG_BOOL || to_ == JS_TAG_OBJECT || to_ == JS_TAG_STRING || to_ == JS_TAG_STRING_ROPE || to_ == JS_TAG_SYMBOL || to_ == JS_TAG_FLOAT64 || to_ == JS_TAG_BIG_INT || to_ == JS_TAG_SHORT_BIG_INT) { *out = 0; return 1; } return 0; }\n");
  fprintf(o, "  if ((ta == JS_TAG_INT && tb == JS_TAG_BOOL) || (ta == JS_TAG_BOOL && tb == JS_TAG_INT)) { *out = strict ? 0 : JS_VALUE_GET_INT(a) == JS_VALUE_GET_INT(b); return 1; }\n");
  fprintf(o, "  if (strict && (ta == JS_TAG_OBJECT || tb == JS_TAG_OBJECT) && (ta == JS_TAG_INT || ta == JS_TAG_BOOL || tb == JS_TAG_INT || tb == JS_TAG_BOOL || ta == JS_TAG_OBJECT || tb == JS_TAG_OBJECT)) { *out = 0; return 1; }\n");
  /* a symbol is equal to itself only, and a strict equality of a symbol with another kind of value is false */
  fprintf(o, "  if (strict && (ta == JS_TAG_SYMBOL) != (tb == JS_TAG_SYMBOL)) { *out = 0; return 1; }\n");
  fprintf(o, "  return 0;\n}\n#endif\n");
  fprintf(o, "#ifndef RG_PUTEL_T\n#define RG_PUTEL_T 2\n/* a[i] = v on a plain fast array (*gen counts the stores that appended, which move the storage and the count): 1 when stored (*old is the replaced counted value, or undefined), 0 when nothing was done */\n");
  /* a[k1] = v1; a[k2] = v2 when the two elements hold exactly v2 and v1: the elements change places, and no reference is taken or dropped. 0: nothing was done */
  fprintf(o, "static inline __attribute__((always_inline)) int rg_swap_elem(JSValue arr, JSValue k1, JSValue v1, JSValue k2, JSValue v2)\n{\n"
             "  const unsigned char *p; uint32_t n; JSValue *t;\n"
             "  if (JS_VALUE_GET_TAG(arr) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(k1) != JS_TAG_INT || JS_VALUE_GET_TAG(k2) != JS_TAG_INT) return 0;\n"
             "  p = (const unsigned char *)JS_VALUE_GET_PTR(arr);\n"
             "  if (*(const uint16_t *)(p + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(p[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(p)) return 0;\n"
             "  n = *(const uint32_t *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT);\n"
             "  if ((uint32_t)JS_VALUE_GET_INT(k1) >= n || (uint32_t)JS_VALUE_GET_INT(k2) >= n) return 0;\n"
             "  t = *(JSValue *const *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES);\n"
             "  if (!Q2_SAMEV(t[JS_VALUE_GET_INT(k1)], v2) || !Q2_SAMEV(t[JS_VALUE_GET_INT(k2)], v1)) return 0;\n"
             "  t[JS_VALUE_GET_INT(k1)] = v1; t[JS_VALUE_GET_INT(k2)] = v2;\n  return 1;\n}\n");
  fprintf(o, "static inline __attribute__((always_inline)) int rg_put_elem(JSContext *ctx, JSValue arr, JSValue k, JSValue v, JSValue *old, uint32_t *gen)\n{\n");
  fprintf(o, "  unsigned char *p; uint32_t i, count; JSValue *slot, *lenp;\n");
  fprintf(o, "  if (JS_VALUE_GET_TAG(arr) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(k) != JS_TAG_INT) return 0;\n");
  fprintf(o, "  p = (unsigned char *)JS_VALUE_GET_PTR(arr);\n");
  /* a typed array: an in-range store of a number (an int, or a double converted as the element type says); anything else leaves before any effect */
  fprintf(o, "  { unsigned cl_ = *(const uint16_t *)(p + QJS_AOT_OFF_JSOBJECT_CLASS_ID);\n");
  fprintf(o, "    if (cl_ == QJS_AOT_CLASS_ARRAY) goto ra_;\n");
  fprintf(o, "    if (cl_ == QJS_AOT_CLASS_INT8_ARRAY || cl_ == QJS_AOT_CLASS_UINT8_ARRAY || cl_ == QJS_AOT_CLASS_INT16_ARRAY || cl_ == QJS_AOT_CLASS_UINT16_ARRAY || cl_ == QJS_AOT_CLASS_INT32_ARRAY || cl_ == QJS_AOT_CLASS_UINT32_ARRAY || cl_ == QJS_AOT_CLASS_FLOAT32_ARRAY || cl_ == QJS_AOT_CLASS_FLOAT64_ARRAY) {\n");
  fprintf(o, "      double d_; int32_t n_; void *base_ = *(void **)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES); uint32_t len_ = *(const uint32_t *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT);\n");
  fprintf(o, "      if ((uint32_t)JS_VALUE_GET_INT(k) >= len_ || QJS_AOT_TA_RO(p)) return 0;\n      i = (uint32_t)JS_VALUE_GET_INT(k);\n");
  fprintf(o, "      if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) { n_ = JS_VALUE_GET_INT(v); d_ = (double)n_; }\n");
  fprintf(o, "      else if (Q2_ISF64(v)) { d_ = JS_VALUE_GET_FLOAT64(v); n_ = q2_toi32(d_); }\n      else return 0;\n");
  fprintf(o, "      if (cl_ == QJS_AOT_CLASS_FLOAT32_ARRAY) ((q2_f32 *)base_)[i] = (float)d_;\n      else if (cl_ == QJS_AOT_CLASS_FLOAT64_ARRAY) ((q2_f64 *)base_)[i] = d_;\n");
  fprintf(o, "      else if (cl_ == QJS_AOT_CLASS_INT32_ARRAY || cl_ == QJS_AOT_CLASS_UINT32_ARRAY) ((q2_i32 *)base_)[i] = n_;\n");
  fprintf(o, "      else if (cl_ == QJS_AOT_CLASS_INT16_ARRAY || cl_ == QJS_AOT_CLASS_UINT16_ARRAY) ((q2_i16 *)base_)[i] = (int16_t)n_;\n");
  fprintf(o, "      else ((int8_t *)base_)[i] = (int8_t)n_;\n");
  fprintf(o, "      *old = JS_UNDEFINED; return 1;\n    } }\n");
  /* an Array is tested first, so the typed-array kinds are not compared on every store to one */
  fprintf(o, "  ra_:\n  if (*(const uint16_t *)(p + QJS_AOT_OFF_JSOBJECT_CLASS_ID) != QJS_AOT_CLASS_ARRAY || !(p[QJS_AOT_OFF_JSOBJECT_FAST_ARRAY_BYTE] & QJS_AOT_JSOBJECT_FAST_ARRAY_MASK) || QJS_AOT_ARR_ODD(p)) return 0;\n");
  fprintf(o, "  i = (uint32_t)JS_VALUE_GET_INT(k);\n  count = *(const uint32_t *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT);\n");
  fprintf(o, "  if (__builtin_expect(i < count, 1)) {\n    slot = &(*(JSValue **)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES))[i];\n");
  fprintf(o, "    if (JS_VALUE_GET_TAG(*slot) == JS_TAG_UNINITIALIZED) return 0;\n"
             "    if (Q2_YCR(arr)) { *old = JS_UNDEFINED; *slot = v; return 1; }   /* a nursery array counts none of its elements */\n"
             "    *old = *slot; q2_dup_p(v); *slot = v; return 1;\n  }\n");
  fprintf(o, "  if (i != count) return 0;\n  if (!q2_array_plain(ctx, p, &count, &lenp)) { if (!q2_elem_fill(ctx, arr, i, v)) return 0; *old = JS_UNDEFINED; ++*gen; return 1; }\n  if (count >= 0x7fffffffu) return 0;\n");
  fprintf(o, "  *old = JS_UNDEFINED; ++*gen;\n");
  fprintf(o, "  if (count + 1 > *(const uint32_t *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_SIZE)) { JSValue o_; return qjs_aot_array_push_slow(ctx, arr, v, &o_); }\n");
  fprintf(o, "  if (!Q2_YCR(arr)) q2_dup_p(v);\n  (*(JSValue **)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_VALUES))[count] = v;\n  *(uint32_t *)(p + QJS_AOT_OFF_JSOBJECT_ARRAY_COUNT) = count + 1;\n");
  fprintf(o, "  *lenp = JS_MKVAL(JS_TAG_INT, (int32_t)(count + 1));\n  return 1;\n}\n#endif\n");
  /* function header, entry gate (as the speculative body's) */
  if (c->nss > 0) {
    /* the exits' work on the stack blocks (migrating the live ones to the heap, releasing them) is two functions per region, not text in every exit stub: the blocks are an array of
       equal blocks (b), their liveness (on) and the heap objects migration made (h); pr[i] is the Array slot paired with object slot i, -1 for none, -2 for an Array slot */
    int g1, w = c->skstride / 8;
    fprintf(o, "static const signed char rg_skp_%s[%d] = {", hex, c->nss);
    for (g1 = 0; g1 < c->nss; g1++) {
      int pr = -2, q;
      for (q = 0; q < c->ncons; q++)
        if (c->cons[q].stack && c->cons[q].ss == g1) pr = c->cons[q].lone ? -4 : c->cons[q].kind == 1 ? -2 : c->cons[q].par > 0 ? -3 : c->cons[q].sk_pair >= 0 ? c->cons[c->cons[q].sk_pair].ss : -1;
      fprintf(o, "%s%d", g1 ? ", " : "", pr);
    }
    fprintf(o, "};\n");
    /* a container's stack child (the slot of the object its field holds) and a child's container: the pair migrates together, and a child whose container is gone moves alone */
    fprintf(o, "static const signed char rg_skc_%s[%d] = {", hex, c->nss);
    for (g1 = 0; g1 < c->nss; g1++) {
      int pc_ = -1, q;
      for (q = 0; q < c->ncons; q++)
        if (c->cons[q].stack && c->cons[q].ss == g1 && c->cons[q].chi > 0) pc_ = c->cons[c->cons[q].chi - 1].ss;
      fprintf(o, "%s%d", g1 ? ", " : "", pc_);
    }
    fprintf(o, "};\nstatic const signed char rg_skq_%s[%d] = {", hex, c->nss);
    for (g1 = 0; g1 < c->nss; g1++) {
      int pc_ = -1, q;
      for (q = 0; q < c->ncons; q++)
        if (c->cons[q].stack && c->cons[q].ss == g1 && c->cons[q].par > 0) pc_ = c->cons[c->cons[q].par - 1].ss;
      fprintf(o, "%s%d", g1 ? ", " : "", pc_);
    }
    fprintf(o, "};\n");
    {
      /* the materialise of each virtual object: its fields into the block, with the boxing the old stores gave them (only the fields stored so far: vs bit j) */
      int kv, any_ = 0;
      for (kv = 0; kv < c->ncons; kv++) if (c->cons[kv].virt) any_ = 1;
      if (any_) {
        fprintf(o, "#ifndef RG_VDIFF\n#define RG_VDIFF\nstatic inline int rg_vdiff(JSValue a, JSValue b) {\n  if (JS_VALUE_GET_TAG(a) != JS_VALUE_GET_TAG(b)) return 1;\n"
                   "  if (JS_VALUE_GET_TAG(a) == JS_TAG_INT) return JS_VALUE_GET_INT(a) != JS_VALUE_GET_INT(b);\n"
                   "  { double x = JS_VALUE_GET_FLOAT64(a), y = JS_VALUE_GET_FLOAT64(b); return memcmp(&x, &y, sizeof x) != 0; }\n}\n#endif\n");
        for (kv = 0; kv < c->ncons; kv++) {
          const RCons *VK = &c->cons[kv];
          int j;
          if (!VK->virt) continue;
          fprintf(o, "static __attribute__((noinline, cold)) void rg_vmat_%s_%d(JSContext *ctx, uint64_t *blk, unsigned vs", hex, kv);
          for (j = 0; j < VK->nn; j++) fprintf(o, ", %s vf%d", VK->vty[j] == RT_I32 ? "int32_t" : "double", j);
          fprintf(o, ") {\n  JSValue ob_ = JS_MKPTR(JS_TAG_OBJECT, (void *)((uint8_t *)blk + 8)); (void)ctx;\n");
          if (getenv("QJS_AOT_REGION_VFCHECK") == NULL) {
            /* the block of a virtual object is made here, when something first observes it: as the construct would have made it (the image copy and the shape's reference, or the engine's init), then the defaults of the prototype */
            if (rg_img_ok(VK))
              fprintf(o, "  if (__builtin_expect(rg_imgok_%s_%d, 1)) { rg_img_copy(blk, rg_img_%s_%d, RGIMGW_%s_%d); ++*(int *)((uint8_t *)rgc_s_%s_%d - QJS_AOT_RC_BACK); }\n  else ", hex, kv, hex, kv, hex, kv, hex, kv);
            fprintf(o, "{ JSValue t_ = qjs_aot_stack_object_init_cap(blk, %du, rgc_s_%s_%d, 0u); if (JS_VALUE_GET_TAG(t_) == JS_TAG_UNINITIALIZED) abort(); }\n", c->skstride, hex, kv);
            for (j = 0; j < VK->nn; j++)
              if (VK->pre & (1u << j)) fprintf(o, "  *q2_slotp(ob_, %uu * QJS_AOT_SIZEOF_JSPROPERTY) = rgc_dv_%s_%d[%d];\n", j, hex, kv, j);
          }
          for (j = 0; j < VK->nn; j++) {
            char bx[160];
            if (VK->vcls[j] == 0) snprintf(bx, sizeof(bx), "JS_MKVAL(JS_TAG_INT, vf%d)", j);
            else if (VK->vcls[j] == 1) snprintf(bx, sizeof(bx), "__JS_NewFloat64(vf%d)", j);
            else snprintf(bx, sizeof(bx), "qjs_aot_box_num(vf%d, qjs_aot_fitsi(vf%d))", j, j);
            if (getenv("QJS_AOT_REGION_VFCHECK") != NULL)
              fprintf(o, "  if (vs & %uu) { JSValue b_ = *q2_slotp(ob_, %uu * QJS_AOT_SIZEOF_JSPROPERTY), e_ = %s; if (rg_vdiff(b_, e_)) { fprintf(stderr, \"VFCHECK materialise cons %d field %d\\n\"); abort(); } }\n", 1u << j, j, bx, kv, j);
            fprintf(o, "  if (vs & %uu) *q2_slotp(ob_, %uu * QJS_AOT_SIZEOF_JSPROPERTY) = %s;\n", 1u << j, j, bx);
          }
          fprintf(o, "}\n");
        }
      }
    }
    fprintf(o, "#define RG_SKV(i_) JS_MKPTR(JS_TAG_OBJECT, (void *)((uint8_t *)(b + (size_t)(i_) * %d) + 8))\n", w);
    fprintf(o, "static __attribute__((noinline, cold)) int rg_skm_%s(JSContext *ctx, uint64_t *b, int *on, JSValue *h) {\n  JSValue ha_ = JS_UNDEFINED; int i;\n  h[%d] = JS_NULL;   /* heap objects may be parked in h: the release looks */\n  for (i = 0; i < %d; i++) {\n    int a = rg_skp_%s[i], ch = rg_skc_%s[i];\n"
               "    if (a == -2 || !(on[i] || (a >= 0 && on[a]))) continue;\n"
               "    if (a == -4) { if (!qjs_aot_stack_migrate(ctx, JS_UNDEFINED, RG_SKV(i), &ha_, &h[i])) return 0; on[i] = 0; continue; }   /* an array of its own */\n"
               "    if (a == -3 && on[rg_skq_%s[i]]) continue;   /* a child moves with its container */\n"
               "    if (ch >= 0 && on[ch]) { if (!qjs_aot_stack_migrate_child(ctx, on[i] ? RG_SKV(i) : JS_UNDEFINED, RG_SKV(ch), &h[i], &h[ch])) return 0; on[i] = 0; on[ch] = 0; continue; }\n"
               "    if (!qjs_aot_stack_migrate(ctx, on[i] ? RG_SKV(i) : JS_UNDEFINED, a >= 0 && on[a] ? RG_SKV(a) : JS_UNDEFINED, &h[i], a >= 0 ? &h[a] : &ha_)) return 0;\n"
               "    on[i] = 0; if (a >= 0) on[a] = 0;\n  }\n  return 1;\n}\n", hex, c->nss, c->nss, hex, hex, hex);
    /* the release of every live block, one straight-line test per slot (the slot's pair and field mask are known here) */
    fprintf(o, "static void rg_skr_%s(JSContext *ctx, uint64_t *b, int *on, JSValue *h) {\n", hex);
    for (g1 = 0; g1 < c->nss; g1++) {
      int q, kq = -1;
      for (q = 0; q < c->ncons; q++) if (c->cons[q].stack && c->cons[q].ss == g1) kq = q;
      if (kq >= 0 && c->cons[kq].lone) fprintf(o, "  if (on[%d]) { qjs_aot_stack_release(ctx, JS_UNDEFINED, RG_SKV(%d)); on[%d] = 0; }\n", g1, g1, g1);
      if (kq >= 0 && c->cons[kq].kind != 1) {
        const RCons *Kq = &c->cons[kq];
        if (Kq->sk_pair >= 0) {
          int pj = c->cons[Kq->sk_pair].ss;
          fprintf(o, "  if (on[%d] || on[%d]) { qjs_aot_stack_release(ctx, on[%d] ? RG_SKV(%d) : JS_UNDEFINED, on[%d] ? RG_SKV(%d) : JS_UNDEFINED); on[%d] = 0; on[%d] = 0; }\n", g1, pj, g1, g1, pj, pj, g1, pj);
        } else if (Kq->fref == 0 && getenv("QJS_AOT_REGION_MASKCHECK") == NULL && getenv("QJS_AOT_REGION_NOINLREL") == NULL)
          fprintf(o, "  if (on[%d]) { rg_skrel0(ctx, RG_SKV(%d)); on[%d] = 0; }\n", g1, g1, g1);
        else if (Kq->fref != ~0u && (Kq->fref >> 8) == 0 && getenv("QJS_AOT_REGION_MASKCHECK") == NULL && getenv("QJS_AOT_REGION_NOINLREL") == NULL)
          fprintf(o, "  if (on[%d]) { rg_skrelm(ctx, RG_SKV(%d), %uu); on[%d] = 0; }\n", g1, g1, Kq->fref, g1);
        else if (Kq->fref != ~0u)
          fprintf(o, "  if (on[%d]) { qjs_aot_stack_release_m(ctx, RG_SKV(%d), %uu); on[%d] = 0; }\n", g1, g1, Kq->fref, g1);
        else
          fprintf(o, "  if (on[%d]) { qjs_aot_stack_release(ctx, RG_SKV(%d), JS_UNDEFINED); on[%d] = 0; }\n", g1, g1, g1);
      }
    }
    fprintf(o, "  if (__builtin_expect(JS_VALUE_GET_TAG(h[%d]) != JS_TAG_UNDEFINED, 0)) { int i; for (i = 0; i <= %d; i++) { if (JS_VALUE_HAS_REF_COUNT(h[i])) JS_FreeValue(ctx, h[i]); h[i] = JS_UNDEFINED; } }\n", c->nss, c->nss);
    fprintf(o, "}\n#undef RG_SKV\n");
  }
  if (c->lent != 0) {
    /* parameters a caller may have lent as stack blocks: whatever leaves this body for another body that reads the arguments (the generic or the speculative one, an exit stub) first moves them to
       the heap, and the arguments the callee sees are the heap objects. Every `aot_g_`/`aot_fs_` call in this function goes through the move. */
    int k_;
    fprintf(o, "#define RG_BORP() ({ JSValue *ba_ = *(JSValue **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_ARG_BUF); int bc_ = (int)((*(uint64_t *)((uint8_t *)f + QJS_AOT_OFF_REGRUN_HDR_PACK) >> 16) & 0xffffu); (void)ba_; (void)bc_;");
    for (k_ = 0; k_ < 8; k_++) if ((c->lent >> k_) & 1) fprintf(o, " if (%d < bc_ && __builtin_expect(!qjs_aot_stack_unlend(ctx, &ba_[%d]), 0)) return JS_EXCEPTION;", k_, k_);
    fprintf(o, " 0; })\n");
    fprintf(o, "#define aot_g_%s(a_, b_, c_, d_) (RG_BORP(), (aot_g_%s)(a_, b_, c_, d_))\n#define aot_fs_%s(a_, b_, c_, d_) (RG_BORP(), (aot_fs_%s)(a_, b_, c_, d_))\n", hex, hex, hex, hex);
  }
  fprintf(o, "/*@RGT3@*/\n");
  if (qjs_aot_rat_mode()) fputs("#line 1 \"NOFRAME\"\n", o);
  fprintf(o, "E_TEXT %sJSValue aot_f_%s(JSContext *ctx, JSRegRun *f, JSValue *fr, uint32_t entry_pc)\n{\n", e_linkage(), hex);
  if (rg_has_retslot(c)) fprintf(o, "    JSValue *rs_ = q2_rs_pending; q2_rs_pending = NULL;   /* the shell the entry handed over, if any */\n");
  fprintf(o, "    if (__builtin_expect(e_gate[%d] != 0 || entry_pc != 0, 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n", fi, hex);
  fprintf(o, "    _Static_assert(%d < QJS_AOT_NFUNCS, \"function index\");\n    E_SEAL(ctx, f);\n", fi);
  fprintf(o, "    {\n    JSValue *f_argv = *(JSValue **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_ARG_BUF);\n");
  fprintf(o, "    int f_argc = (int)((*(uint64_t *)((uint8_t *)f + QJS_AOT_OFF_REGRUN_HDR_PACK) >> 16) & 0xffffu);\n");
  fprintf(o, "    JSValue f_this = *(JSValue *)((uint8_t *)f + QJS_AOT_OFF_REGRUN_THIS_OBJ);\n");
  fprintf(o, "    (void)f_argv; (void)f_argc;\n");
  {
    /* a root that reads `this` takes it as an object (a plain call's `this` is coerced by the generic body); one that never reads it does not care */
    int ti_, uses_this_ = 0;
    for (ti_ = 0; ti_ < root->ninsns && !uses_this_; ti_++)
      if (root->insns[ti_].rop == ROP_load_this || root->insns[ti_].rop == ROP_get_this_field || root->insns[ti_].rop == ROP_get_this_field2) uses_this_ = 1;
    if (uses_this_)
      fprintf(o, "    if (__builtin_expect(JS_VALUE_GET_TAG(f_this) != JS_TAG_OBJECT, 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n", hex);
  }
  fprintf(o, "    E_ENTER_NOTE(%d);\n", fi);
  if (getenv("QJS_AOT_FASTSTATS") != NULL) fprintf(o, "    rgx_%s[%d]++;\n", hex, RG_MAXX);
  if (rg_trust_on()) {
    /* TRUST: the region's facts are bound once (rg_init, a few tries if a global is not defined yet); after that the word is the only test */
    fprintf(o, "    if (__builtin_expect(!rg_ini_%s, 0)) { if (rg_itry_%s >= 4) { rg_byp_%s++; return aot_fs_%s(ctx, f, fr, entry_pc); } rg_itry_%s++; if (!rg_init_%s(ctx)) { rg_ifail_%s++; rg_byp_%s++; return aot_fs_%s(ctx, f, fr, entry_pc); } }\n", hex, hex, hex, hex, hex, hex, hex, hex, hex);
    fprintf(o, "    if (__builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1), 0)) { rg_byp_%s++; return aot_fs_%s(ctx, f, fr, entry_pc); }\n", hex, hex, hex);
    {
      /* F21: the root arguments a trusted fixed-slot access reads through are objects of the classes the accesses assume; anything else runs the generic body */
      int ra_;
      if (getenv("QJS_AOT_REGION_DOMCHECK") != NULL) fprintf(stderr, "domcheck: region %s: %d trusted accesses have a receiver nothing proves (tested at the access), root arguments tested once at the entry: mask %x\n", hex, c->ra_flag, c->ra_mask);
      for (ra_ = 0; ra_ < 9; ra_++) {
        int kq_, first_ = 1;
        if (!((c->ra_mask >> ra_) & 1u)) continue;
        if (ra_ == 8) fprintf(o, "    { JSValue ra_ = f_this;\n      if (__builtin_expect(JS_VALUE_GET_TAG(ra_) != JS_TAG_OBJECT");
        else fprintf(o, "    { JSValue ra_ = E_SEL(%d < f_argc, f_argv[%d], JS_UNDEFINED);\n      if (__builtin_expect(JS_VALUE_GET_TAG(ra_) != JS_TAG_OBJECT", ra_, ra_);
        if (!c->ra_any[ra_] && c->ra_cls[ra_] != 0) {
          fprintf(o, " || (");
          for (kq_ = 0; kq_ < 32; kq_++) if ((c->ra_cls[ra_] >> kq_) & 1u) { fprintf(o, "%s*(const void *const *)((const char *)JS_VALUE_GET_PTR(ra_) + QJS_AOT_OFF_JSOBJECT_SHAPE) != rk_s_%s[%d]", first_ ? "" : " && ", hex, kq_); first_ = 0; }
          fprintf(o, ")");
        }
        fprintf(o, ", 0)) return aot_g_%s(ctx, f, fr, entry_pc); }\n", hex);
      }
    }
    if (c->in[0]->kcls > 0)
      fprintf(o, "    if (__builtin_expect(JS_VALUE_GET_TAG(f_this) != JS_TAG_OBJECT || *(const void *const *)((const char *)JS_VALUE_GET_PTR(f_this) + QJS_AOT_OFF_JSOBJECT_SHAPE) != rk_s_%s[%d], 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n", hex, c->in[0]->kcls - 1, hex);
    for (g = 0; g < c->ngl; g++) fprintf(o, "    JSValue rgc_%d = rgk_%s[%d];\n", g, hex, g);
    fprintf(o, "/*@RGM@*/\n");
  } else {
  /* the learned tables are good for one prototype epoch */
  fprintf(o, "    { static uint32_t rg_ep = ~0u; uint32_t ep_ = *(const uint32_t *)(*(const uint8_t *const *)((const uint8_t *)ctx + QJS_AOT_OFF_CTX_RT) + QJS_AOT_OFF_RT_PIC_EPOCH);\n");
  /* a vkit knob: the learned tables survive prototype epoch moves, so only the facts word can catch a change to what they learned */
  /* TRUST: a learned shape is held (immutable) and what depends on the prototypes is the facts word's, so an epoch move forgets nothing; resetting re-learned and re-held shapes until the hold table was full */
  if (getenv("QJS_AOT_REGION_NOEPOCH") != NULL || rg_trust_on()) fprintf(o, "      if (rg_ep == ~0u) rg_ep = ep_;\n");
  fprintf(o, "      if (__builtin_expect(ep_ != rg_ep, 0)) { rg_ep = ep_;");
  for (g = 0; g < c->ngd; g++) fprintf(o, " rg_n_%s_%d = 0; rg_bad_%s_%d = 0; memset(rg_sh_%s_%d, 0, sizeof(rg_sh_%s_%d));", hex, g, hex, g, hex, g, hex, g);
  fprintf(o, " } }\n");
  if (rg_trust_on()) fprintf(o, "    if (rg_armed_%s && __builtin_expect(!QJS_AOT_FACTS_OK(&rg_fw_%s, 1), 0)) return aot_g_%s(ctx, f, fr, entry_pc);\n", hex, hex, hex);
  /* the functions the region's constructs name, learned (with their facts) before anything is borrowed */
  for (g = 0; g < c->ncons; g++) if (c->cons[g].kind != 2 && !c->cons[g].rslot && !c->cons[g].varcell) fprintf(o, "    if (__builtin_expect(!rgc_ok_%s_%d, 0) && !rg_clearn_%s_%d(ctx)) return aot_g_%s(ctx, f, fr, entry_pc);\n", hex, g, hex, g, hex);
  /* the globals the region reads as constants */
  for (g = 0; g < c->ngl; g++) fprintf(o, "    JSValue rgc_%d;\n", g);
  if (c->ngl > 0 && rg_trust_on()) {
    /* armed: the constants were read once and each is held by facts of the word (the global's binding, the holder's property), so no lookup per entry */
    fprintf(o, "    if (rg_armed_%s && rgk_ok_%s) {", hex, hex);
    for (g = 0; g < c->ngl; g++) fprintf(o, " rgc_%d = rgk_%s[%d];", g, hex, g);
    fprintf(o, " } else {\n");
  }
  for (g = 0; g < c->ngl; g++) {
    if (!c->gl[g].f[0]) {
      /* a function constant is only used from the facts' table: learn it (once, a few tries) or run the generic body */
      fprintf(o, "    { if (!rgk_ok_%s && rgk_try_%s < 4) rg_kfacts_%s(ctx); if (!rgk_ok_%s) return aot_g_%s(ctx, f, fr, entry_pc); rgc_%d = rgk_%s[%d]; }\n", hex, hex, hex, hex, hex, g, hex, g);
      continue;
    }
    fprintf(o, "    { JSValue gv_ = JS_GetGlobalObject(ctx), dv_, fv_;\n      dv_ = rg_rd(ctx, qjs_aot_global_holder(ctx, gv_, ");
    rg_cstr(o, c->gl[g].g);
    fprintf(o, "), ");
    rg_cstr(o, c->gl[g].g);
    fprintf(o, "); fv_ = JS_IsObject(dv_) ? rg_rd(ctx, dv_, ");
    rg_cstr(o, c->gl[g].f);
    fprintf(o, ") : JS_UNDEFINED;\n      JS_FreeValue(ctx, gv_); JS_FreeValue(ctx, dv_);\n      if (JS_VALUE_GET_TAG(fv_) != JS_TAG_INT) { JS_FreeValue(ctx, fv_); return aot_g_%s(ctx, f, fr, entry_pc); }\n      rgc_%d = fv_; }\n", hex, g);
  }
  if (c->ngl > 0 && rg_trust_on()) fprintf(o, "    if (rg_armed_%s && rgk_try_%s < 4) rg_kfacts_%s(ctx);\n    }\n", hex, hex, hex);
  }
  for (g = 0; g < c->ncons; g++) fprintf(o, "    JSValue rn_%d = JS_UNDEFINED;\n", g);
  for (g = 0; g < c->ncons; g++)
    if (c->cons[g].virt) {
      int j;
      fprintf(o, "    unsigned vs_%d = 0; int vk_%d = 0; (void)vs_%d; (void)vk_%d;\n", g, g, g, g);
      for (j = 0; j < c->cons[g].nn; j++) fprintf(o, "    %s vf_%d_%d = 0; (void)vf_%d_%d;\n", c->cons[g].vty[j] == RT_I32 ? "int32_t" : "double", g, j, g, j);
    }
  if (c->nss > 0) {
    /* the stack blocks of the frame: [JSMallocBlockHeader][body] each, the object 8 bytes in. Their references are counted ones held by native code (the collector's trial decrement
       leaves them positive: roots). sks_on: the block is alive; sks_h: the heap object a migration made of it (the region owns it). */
    fprintf(o, "    _Alignas(16) uint64_t sks_b[%d][%d]; int sks_on[%d] = {0}; JSValue sks_h[%d], sks_m[%d]; JSValue sk_ha = JS_UNDEFINED; (void)sk_ha; (void)sks_b; (void)sks_m;\n    { int i_; for (i_ = 0; i_ <= %d; i_++) { sks_h[i_] = JS_UNDEFINED; } }\n",
            c->nss, c->skstride / 8, c->nss, c->nss + 1, c->nss, c->nss);
    for (g = 0; g < c->ncons; g++)
      if (c->cons[g].stack)
        fprintf(o, "#define skb_%d sks_b[%d]\n#define sk_%d sks_on[%d]\n#define rnh_%d sks_h[%d]\n#define SKV_%d JS_MKPTR(JS_TAG_OBJECT, (void *)((uint8_t *)sks_b[%d] + 8))\n", g, c->cons[g].ss, g, c->cons[g].ss, g, c->cons[g].ss, g, c->cons[g].ss);
    /* SKFIX(x): x, or the heap object a migration made when x is a stack block (only meaningful after the exit's migration) */
    fprintf(o, "#define SKFIX(...) ({ JSValue skx_ = (__VA_ARGS__); E_SEL(JS_VALUE_GET_TAG(skx_) == JS_TAG_OBJECT && (uintptr_t)JS_VALUE_GET_PTR(skx_) - (uintptr_t)sks_b < sizeof sks_b, sks_h[((uintptr_t)JS_VALUE_GET_PTR(skx_) - (uintptr_t)sks_b) / %d], %s); })\n", c->skstride, c->lent != 0 ? "qjs_aot_stack_forward(skx_)" : "skx_");
  } else if (c->lent != 0) fprintf(o, "#define SKFIX(...) qjs_aot_stack_forward(__VA_ARGS__)\n");
  else fprintf(o, "#define SKFIX(...) (__VA_ARGS__)\n");
  fprintf(o, "#define RG_PM(R_, I_) ({ JSValue pmr_ = JS_GetPropertyStr(ctx, SKFIX(R_), rg_pmn_[I_]); JS_FreeValue(ctx, pmr_); pmr_; })\n");
  fprintf(o, "    JSValue rgo_b_[64]; JSValue *rgo_ = rgo_b_; int rgon_ = 0, rgoc_ = -64; (void)rgon_; (void)rgoc_;\n");
  fprintf(o, "    int rgmk_[48] = {0}; (void)rgmk_;\n    int rg_xi_ = 0; (void)rg_xi_;\n");
  /* the owned list is bounded: past this many entries a site that parked one leaves the region through its ordinary exit (the frame state takes what it needs, the list is freed, the
     generic body goes on). QJS_AOT_REGION_OWNCAP=n sets the bound; QJS_AOT_REGION_NOOWNCAP removes it (the test knock-out) */
  if (getenv("QJS_AOT_REGION_KNOCKOWNCAP") != NULL) fprintf(o, "#define RG_OWNCAP (getenv(\"QJS_AOT_REGION_NOOWNCAP\") || getenv(\"QJS_AOT_REGION_NOCOMPACT\") ? 0x7fffffff : 65536)   /* the knock-out build: the run lifts the bound */\n");
  else fprintf(o, "#define RG_OWNCAP %d\n", getenv("QJS_AOT_REGION_NOOWNCAP") != NULL ? 0x7fffffff : getenv("QJS_AOT_REGION_OWNCAP") ? atoi(getenv("QJS_AOT_REGION_OWNCAP")) : 65536);
  fprintf(o, "#define RG_FREE_OWNED() do {");
  for (g = 0; g < c->ncons; g++) {
    if (!c->cons[g].stack) fprintf(o, " JS_FreeValue(ctx, rn_%d);", g);
  }
  if (c->nss > 0) fprintf(o, " rg_skr_%s(ctx, &sks_b[0][0], sks_on, sks_h);", hex);
  fprintf(o, " if (rgon_) { rg_own_free(ctx, rgo_, rgon_, rgoc_ > 0); rgo_ = rgo_b_; rgon_ = 0; rgoc_ = -64; }");
  fprintf(o, " } while (0)\n");
  /* the values of every instance are locals of the function: an exit stub builds the inlined frames from them */
  for (i = 0; i < c->nin_total; i++) {
    int v;
    /* declared only: a value is defined before every use on the paths of the region; the ones an exit stub can read (its frame state may name a value of
       another branch) are set to undefined where their instance begins (root: here), not all of them at every entry */
    for (v = 0; v < c->in[i]->q.nvalues; v++) rg_ty_decl(c, o, c->in[i], v);   /* a typed value: its local and the macro of its boxed view */
    if (c->in[i]->ctlb != NULL) fprintf(o, "    JSValue %svar0 = JS_UNDEFINED; int %sgs = 0; (void)%svar0; (void)%sgs;   /* the variable slot and the gosub return point of a function with try/finally */\n", c->in[i]->pfx, c->in[i]->pfx, c->in[i]->pfx, c->in[i]->pfx);
    if (i == 0) fprintf(o, "/*@RGI 0@*/\n");
  }
  rg_cb_decls(c, o);
  c->nin = 1;
  c->nck2 = 0; c->ck_epoch = 0;
  if (!rg_walk_inst(c, 0, rootcur, root)) { snprintf(why, whyn, "%s", c->why[0] ? c->why : "the region does not compile (second pass)"); fclose(o); free(buf); goto cleanup; }
  if (getenv("QJS_AOT_FASTSTATS") != NULL) {
    int si;
    for (si = 0; si < c->nsite; si++)
      fprintf(o, "    rgs_%d:; rgw_%s[%d]++; goto rx_%d;\n", si, hex, si, c->site[si].xi);
  }
  /* exit stubs and poll exits (only the ones some jump names) */
  if (c->bad) { snprintf(why, whyn, "too many or too deep exit states"); fclose(o); free(buf); goto cleanup; }
  if (c->npmn > 0) {
    int pi_;
    fprintf(o, "    static const char *const rg_pmn_[] = {");
    for (pi_ = 0; pi_ < c->npmn; pi_++) fprintf(o, "%s\"%s\"", pi_ ? ", " : "", c->pmn[pi_]);
    fprintf(o, "};\n");
  }
  {
    uint8_t *used = calloc((size_t)(c->nxit > 0 ? c->nxit : 1), 1);
    size_t q;
    if (used == NULL) abort();
    fflush(o);
    for (q = 0; q + 8 < blen; q++) {
      if (buf[q] == 'g' && memcmp(buf + q, "goto r", 6) == 0 && (buf[q + 6] == 'x' || buf[q + 6] == 'p') && buf[q + 7] == '_') {
        size_t z = q + 8;
        int num = 0;
        while (z < blen && buf[z] >= '0' && buf[z] <= '9') num = num * 10 + (buf[z++] - '0');
        if (z < blen && buf[z] == ';' && num < c->nxit) used[num] = 1;
      }
    }
    if (getenv("QJS_AOT_REGION_EPCENSUS") != NULL) {
      int *seen = calloc((size_t)c->effn + 2, sizeof(int)), *cnt = calloc((size_t)c->effn + 2, sizeof(int));
      int nus = 0, nep = 0, multi = 0, nd = 0, ndok = 0, sumlive = 0, k;
      unsigned char *cu = calloc((size_t)c->nxit + 1, 1);
      if (seen == NULL || cnt == NULL || cu == NULL) abort();
      for (k = 0; k < c->ncen; k++) {
        if (c->cen[k].xi >= c->nxit || !used[c->cen[k].xi]) continue;
        cnt[c->cen[k].ep]++;
      }
      for (k = 0; k < c->ncen; k++) {
        int e_ = c->cen[k].ep, xi_ = c->cen[k].xi;
        if (xi_ >= c->nxit || !used[xi_] || cu[xi_]) continue;
        cu[xi_] = 1; nus++;
        if (!seen[e_]) { seen[e_] = 1; nep++; sumlive += c->effcnt[e_]; }
        if (cnt[e_] >= 2) multi++;
        if (c->cen[k].d > 0) { nd++; if (c->cen[k].outerok) ndok++; }
      }
      fprintf(stderr, "epcensus %s: used stubs %d, distinct effect points %d, stubs in a stretch of 2+ exits %d, summed live-in values %d, stubs in inlined frames %d, of those with no effect in the inner frames %d\n", hex, nus, nep, multi, sumlive, nd, ndok);
      free(seen); free(cnt); free(cu);
    }
    /* tier 3: the prelude of a stub (lent block, virtual objects, stack migration) is the same text for every stub of the region, so it is written once (rx_pre) and the stubs reach it by a jump and
       come back through a switch on the stub's number (rg_xi_): a cold path, the fast path is untouched */
    int pre_shared = 0;
    {
      const char *p0 = NULL;
      int n_ = 0, same = 1;
      for (i = 0; i < c->nxit; i++) {
        RXit *x = &c->xit[i];
        if (!used[i] || x->t3 == NULL || x->t3pre == NULL) continue;
        if (p0 == NULL) p0 = x->t3pre; else if (strcmp(p0, x->t3pre) != 0) same = 0;
        n_++;
      }
      pre_shared = same && n_ >= 2 && getenv("QJS_AOT_REGION_T3PRE") != NULL;   /* opt-in: measured +1.9% Minstr on deltablue/raytrace (the stub-number local and the switch cost the fast path) */
    }
    for (i = 0; i < c->nxit; i++) {
      RXit *x = &c->xit[i];
      if (!used[i]) continue;
      if (x->raw != NULL) {
        if (x->poison) { snprintf(why, whyn, "an exit after a store to a captured variable in an array builtin's callback"); free(used); fclose(o); free(buf); goto cleanup; }
        fprintf(o, "    rx_%d:;\n%s", i, x->raw);
        continue;
      }
      if (getenv("QJS_AOT_REGION_NOSPENT") != NULL) fprintf(o, "    rx_%d:;\n    E_EXIT_NOTE_PC(%d, %d, \"%s\");\n", i, fi, x->pc, hex);
      else fprintf(o, "    rx_%d:;\n    if (!e_rg_spent(%d, &rg_ini_%s, &rg_itry_%s)) E_EXIT_NOTE_PC(%d, %d, \"%s\");\n", i, fi, hex, hex, fi, x->pc, hex);
      if (pre_shared && x->t3 != NULL && x->t3pre != NULL) fprintf(o, "    rg_xi_ = %d; goto rx_pre;\n    rxb_%d:;\n", i, i);
      else if (x->t3pre != NULL && x->t3 != NULL) fputs(x->t3pre, o);
      if (getenv("QJS_AOT_FASTSTATS") != NULL) fprintf(o, "    rgx_%s[%d]++; rgxpc_%s[%d] = %d;\n", hex, i, hex, i, x->pc);
      if (x->t3 != NULL) fputs(x->t3, o);
      else {
        fputs(x->root, o);
        fputs(x->rest, o);
      }
      fprintf(o, "    RG_FREE_OWNED();\n    E_RET_G(%s, %d);\n", hex, x->rpc);
      if (x->d > 0) {
        /* a poll in an inlined loop: the frames are materialised as at any exit and the innermost one polls (rg_chain) before it goes on in its generic body */
        fprintf(o, "    rp_%d:; rg_pollp_%s = 1; goto rx_%d;\n", i, hex, i);
      } else {
        fprintf(o, "    rp_%d:;\n", i);
        if (pre_shared && x->t3 != NULL && x->t3pre != NULL) fprintf(o, "    rg_xi_ = %d; goto rx_pre;\n    rpb_%d:;\n", RG_MAXX + i, i);
        else if (x->t3pre != NULL && x->t3 != NULL) fputs(x->t3pre, o);
        if (x->t3 != NULL) fputs(x->t3, o);
        else
        fputs(x->root, o);
        fprintf(o, "    RG_FREE_OWNED();\n    if (qjs_aot_poll_fl(ctx) < 0) return JS_EXCEPTION;\n    E_RET_G(%s, %d);\n", hex, x->rpc);
      }
    }
    if (pre_shared) {
      const char *p0 = NULL;
      for (i = 0; i < c->nxit && p0 == NULL; i++) if (used[i] && c->xit[i].t3 != NULL && c->xit[i].t3pre != NULL) p0 = c->xit[i].t3pre;
      fprintf(o, "    rx_pre:;\n%s    switch (rg_xi_) {\n", p0);
      for (i = 0; i < c->nxit; i++) {
        RXit *x = &c->xit[i];
        if (!used[i] || x->t3 == NULL || x->t3pre == NULL) continue;
        fprintf(o, "    case %d: goto rxb_%d;\n", i, i);
        if (x->d <= 0) fprintf(o, "    case %d: goto rpb_%d;\n", RG_MAXX + i, i);
      }
      fprintf(o, "    default: __builtin_unreachable();\n    }\n");
    }
    free(used);
  }
  fprintf(o, "#undef RG_FREE_OWNED\n");
  fprintf(o, "    }\n}\n\n");
  fprintf(o, "#undef SKFIX\n#undef RG_PM\n");
  if (c->lent != 0) fprintf(o, "#undef RG_BORP\n#undef aot_g_%s\n#undef aot_fs_%s\n", hex, hex);
  for (g = 0; g < c->ncons; g++) if (c->cons[g].stack) fprintf(o, "#undef skb_%d\n#undef sk_%d\n#undef rnh_%d\n#undef SKV_%d\n", g, g, g, g);
  rg_ty_undefs(c, o);   /* the boxed-view macros of typed values end with the function */
  if (getenv("QJS_AOT_FASTSTATS") != NULL) {
    int si;
    fprintf(o, "static void __attribute__((destructor)) rg_site_print_%s(void) {\n", hex);
    for (si = 0; si < c->nsite; si++) fprintf(o, "  if (rgw_%s[%d]) fprintf(stderr, \"region %s exit source %s: %%lu\\n\", rgw_%s[%d]);\n", hex, si, hex, c->site[si].what, hex, si);
    for (si = 0; si < c->ncons; si++) {
      const RCons *K = &c->cons[si];
      fprintf(o, "  if (rgn_%s[%d]) fprintf(stderr, \"region %s alloc cons %d inst %d pc %d kind %d class %s fields %d direct %d stack %d esc %d fwd %d: %%lu\\n\", rgn_%s[%d]);\n",
              hex, si, hex, si, K->inst, K->pc, K->kind, K->gname[0] ? K->gname : (K->npath > 0 ? K->path[K->npath - 1] : "?"), K->nn, K->direct, K->stack, K->esc, K->fwd, hex, si);
      if (K->stack && K->nmat > 0) fprintf(o, "  if (rgm_%s[%d]) fprintf(stderr, \"region %s moved cons %d inst %d pc %d class %s: %%lu\\n\", rgm_%s[%d]);\n", hex, si, hex, si, K->inst, K->pc, K->gname, hex, si);
    }
    fprintf(o, "}\n");
  }
  fclose(o);
  if (rg_trust_on() && (memmem(buf, blen, "rg_learn_", 9) != NULL || memmem(buf, blen, "rg_off_", 7) != NULL || memmem(buf, blen, "rg_sh_", 6) != NULL ||
                        memmem(buf, blen, "rg_tg_", 6) != NULL)) {
    /* the rule of TRUST (reviewer item 7): no compiled path learns at run time */
    snprintf(why, whyn, "the region would learn at run time (a learner or a learned table was emitted)");
    free(buf);
    goto cleanup;
  }
  {
    /* the values an exit stub names: set at their instance's start */
    unsigned char **mk = calloc((size_t)c->nin_total, sizeof(*mk));
    size_t q2, z;
    int xi2;
    if (mk == NULL) abort();
    for (i = 0; i < c->nin_total; i++) { mk[i] = calloc((size_t)(c->in[i]->q.nvalues > 0 ? c->in[i]->q.nvalues : 1), 1); if (mk[i] == NULL) abort(); }
    for (xi2 = 0; xi2 <= c->nxit; xi2++) {
      const char *ss[2] = { xi2 < c->nxit ? c->xit[xi2].root : c->ools.p, xi2 < c->nxit ? c->xit[xi2].rest : NULL };
      int si2;
      for (si2 = 0; si2 < 2; si2++) {
        const char *t = ss[si2];
        if (t == NULL) continue;
        for (; *t; t++) {
          int a_, b_;
          const char *u;
          if (*t != 'r' || (t > ss[si2] && ((t[-1] >= 'a' && t[-1] <= 'z') || (t[-1] >= '0' && t[-1] <= '9') || t[-1] == '_'))) continue;
          u = t + 1; a_ = 0;
          if (*u < '0' || *u > '9') continue;
          while (*u >= '0' && *u <= '9') a_ = a_ * 10 + (*u++ - '0');
          if (u[0] != '_' || u[1] != 'v') continue;
          u += 2; b_ = 0;
          if (*u < '0' || *u > '9') continue;
          while (*u >= '0' && *u <= '9') b_ = b_ * 10 + (*u++ - '0');
          for (i = 0; i < c->nin_total; i++) {
            int pi_ = -1;
            if (sscanf(c->in[i]->pfx, "r%d_", &pi_) == 1 && pi_ == a_) { if (b_ < c->in[i]->q.nvalues) mk[i][b_] = 1; break; }
          }
        }
      }
    }
    {
      char *nb = NULL;
      size_t nn = 0;
      FILE *o2 = open_memstream(&nb, &nn);
      if (o2 == NULL) abort();
      for (q2 = 0; q2 < blen; q2++) {
        if (buf[q2] == '/' && q2 + 8 < blen && memcmp(buf + q2, "/*@RGI ", 7) == 0) {
          int id_ = 0, ii2 = -1;
          z = q2 + 7;
          while (z < blen && buf[z] >= '0' && buf[z] <= '9') id_ = id_ * 10 + (buf[z++] - '0');
          for (i = 0; i < c->nin_total; i++) if (c->in[i]->id == id_) { ii2 = i; break; }
          if (ii2 >= 0) { int v2; for (v2 = 0; v2 < c->in[ii2]->q.nvalues; v2++) if (mk[ii2][v2]) rg_ty_init(o2, c->in[ii2], v2); }
          while (z < blen && buf[z] != '\n') z++;
          q2 = z;
          continue;
        }
        fputc(buf[q2], o2);
      }
      fclose(o2);
      free(buf);
      buf = nb;
      blen = nn;
    }
    for (i = 0; i < c->nin_total; i++) free(mk[i]);
    free(mk);
  }
  rg_two_loops(&buf, &blen);
  if (getenv("QJS_AOT_REGION_NODEADCELL") == NULL) rg_dead_cells(buf);
  {
    /* the owned list's stack buffer: one entry per site that can hold a reference when the root has no loop (a recursion's every level pays for it),
       a few otherwise (the list moves to the heap when it fills) */
    int nsite_ = 0, cap_;
    size_t q3;
    char cs_[16];
    for (q3 = 0; q3 + 12 < blen; q3++) if (memcmp(buf + q3, "rg_own_dup(ctx", 14) == 0 || memcmp(buf + q3, "rg_own_put(ctx", 14) == 0) nsite_++;
    cap_ = rg_has_loop(root) ? (getenv("QJS_AOT_REGION_OWNBUF") ? atoi(getenv("QJS_AOT_REGION_OWNBUF")) : 8) : (nsite_ > 0 ? nsite_ : 1);
    if (cap_ > 8) cap_ = 8;
    snprintf(cs_, sizeof(cs_), "%d", cap_);
    for (q3 = 0; q3 + 10 < blen; q3++) {
      if (memcmp(buf + q3, "rgo_b_[64]", 10) == 0 || memcmp(buf + q3, "rgoc_ = -64", 11) == 0) {
        size_t at_ = memcmp(buf + q3, "rgo_b_[64]", 10) == 0 ? q3 + 7 : q3 + 9;
        /* rewrite the two digits in place, padded with spaces (the buffer keeps its length) */
        char pad_[3];
        snprintf(pad_, sizeof(pad_), "%-2s", cs_);
        if (cap_ < 10) { buf[at_] = cs_[0]; buf[at_ + 1] = ' '; } else { buf[at_] = cs_[0]; buf[at_ + 1] = cs_[1]; }
        (void)pad_;
      }
    }
  }
  {
    char *m3_ = blen ? memmem(buf, blen, "/*@RGT3@*/\n", 11) : NULL;
    if (m3_ != NULL) {
      size_t pre_ = (size_t)(m3_ - buf);
      RStr b3 = {0};
      char *nb_;
      if (c->t3used) {
        rs_add(&b3, "#ifndef RGX3_T\n#define RGX3_T 1\n/* an exit's frame state, described: root stores, the chain of inlined frames (tier 3) */\n"
                    "typedef struct RgX3 { uint16_t nroot, d, par_kind, dst; uint32_t call_pc; uint16_t total; const void *fc; const uint16_t *offs; } RgX3;\n#endif\n");
        rs_add(&b3, "static __attribute__((noinline, cold)) int rg_t3b_%s(JSContext *ctx, JSRegRun *f, JSValue *fr, const RgX3 *x, const JSValue *v, JSObject *const *cos)\n{\n", hex);
        rs_add(&b3, "  int i;\n  for (i = 0; i < x->nroot; i++) AOT_SET_B(ctx, fr, x->offs[i], v[i]);\n  if (x->d == 0) return 0;\n");
        if (c->nin_total > 1)
          rs_add(&b3, "  if (__builtin_expect(rg_nof_%s(), 0)) return 1;\n"
                      "  if (x->par_kind) AOT_SET_B(ctx, fr, x->dst, v[x->nroot]);\n"
                      "  *(const uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_CAP_IP) = *(const uint8_t *const *)(*(uint8_t **)((uint8_t *)f + QJS_AOT_OFF_REGRUN_B) + QJS_AOT_OFF_FNBC_REGVM_CODE) + x->call_pc;\n"
                      "  {\n    JSValue rr_ = rg_chain_%s(ctx, f, (const RgFC *)x->fc, cos, v + x->nroot + (x->par_kind != 0), x->d);\n"
                      "    if (__builtin_expect(JS_IsException(rr_), 0)) return 2;\n"
                      "    if (x->par_kind) { JS_FreeValue(ctx, rr_); AOT_SET_B(ctx, fr, x->dst, v[x->nroot]); }\n"
                      "    else if (JS_VALUE_HAS_REF_COUNT(rr_)) qjs_aot_set_reg_p(ctx, fr, x->dst, rr_);\n"
                      "    else AOT_SET_B(ctx, fr, x->dst, rr_);\n  }\n", hex, hex);
        rs_add(&b3, "  (void)cos;\n  return 0;\n}\n");
      }
      nb_ = malloc(blen - 11 + b3.n + 1);
      if (nb_ == NULL) abort();
      memcpy(nb_, buf, pre_);
      if (b3.n) memcpy(nb_ + pre_, b3.p, b3.n);
      memcpy(nb_ + pre_ + b3.n, m3_ + 11, blen - pre_ - 11);
      free(buf);
      free(b3.p);
      buf = nb_;
      blen = blen - 11 + b3.n;
    }
  }
  {
    /* the memo slots of invariant reads, declared where the marker stands */
    char *mk_ = blen ? memmem(buf, blen, "/*@RGM@*/", 9) : NULL;
    if (mk_ != NULL) {
      size_t pre_ = (size_t)(mk_ - buf);
      int k_;
      fwrite(buf, 1, pre_, f);
      for (k_ = 0; k_ < c->ncp; k_++) if (!c->cpk[k_] && rg_f64_on() && getenv("QJS_AOT_REGION_NOCPLOCAL") == NULL) fprintf(f, "    JSValue rgq_%d = rgp_%s[%d]; (void)rgq_%d;\n", k_, hex, k_, k_);
      if (c->t3maxv > 0) fprintf(f, "    JSValue rg_xv_[%d]; (void)rg_xv_;\n", c->t3maxv);
      if (c->t3maxc > 0) fprintf(f, "    JSObject *rg_xc_[%d]; (void)rg_xc_;\n", c->t3maxc);
      if (c->max_ifr > 0) fprintf(f, "    JSAotFlRec rg_ifr_[%d]; (void)rg_ifr_;\n", c->max_ifr);
      fprintf(f, "    uint32_t rgag_ = 1; (void)rgag_; int rgsw_ = 0; (void)rgsw_;\n");
      fprintf(f, "    uint32_t rggen_ = 1; (void)rggen_;\n");
      for (k_ = 0; k_ < c->nrcls; k_++) fprintf(f, "    int rgdt_%d = -1; uint32_t rgdtg_%d = 0; const void *rgdto_%d = NULL; (void)rgdt_%d; (void)rgdtg_%d; (void)rgdto_%d;\n", k_, k_, k_, k_, k_, k_);
      for (k_ = 0; k_ < c->nrfm; k_++) fprintf(f, "    JSValue rgmf_%d = JS_UNDEFINED; uint32_t rgmfg_%d = 0; const void *rgmfo_%d = NULL; (void)rgmf_%d; (void)rgmfg_%d; (void)rgmfo_%d;\n", k_, k_, k_, k_, k_, k_);
      for (k_ = 0; k_ < c->npmm; k_++) fprintf(f, "    uint32_t rgpg_%d = 0; const void *rgpo_%d = NULL; (void)rgpg_%d; (void)rgpo_%d;\n", k_, k_, k_, k_);
      for (k_ = 0; k_ < c->nmemo; k_++)
        fprintf(f, "    JSValue rgm_%d; JSValue *rgma_%d; uint32_t rgmc_%d; uint8_t rgmv_%d = 0; uint32_t rgmg_%d = 0; (void)rgm_%d; (void)rgma_%d; (void)rgmc_%d; (void)rgmg_%d;\n", k_, k_, k_, k_, k_, k_, k_, k_, k_);
      for (k_ = 0; k_ < c->ndx; k_++) fprintf(f, "    int rgd_%d = -1; (void)rgd_%d;\n", k_, k_);
      if (c->hoist.p) fputs(c->hoist.p, f);
      fwrite(mk_ + 9, 1, blen - pre_ - 9, f);
    } else fwrite(buf, 1, blen, f);
  }
  free(buf);
  {
    int ia;
    if (!e_nogeneric()) for (ia = 1; ia < c->nin_total; ia++) { char hy[33]; rg_hexof(c->in[ia]->g, hy); qjs_aot_region_dep(hex, hy); }
    /* QJS_AOT_REGION_CENSUS: which functions an emitted region holds (the census script reads the generator's stderr) */
    if (f != NULL && getenv("QJS_AOT_REGION_CENSUS") != NULL) {
      fprintf(stderr, "census: region %s inlines", hex);
      for (ia = 1; ia < c->nin_total; ia++) { char hy[33]; rg_hexof(c->in[ia]->g, hy); fprintf(stderr, " %s", hy); }
      fprintf(stderr, "\n");
    }
  }
  if (f != NULL && getenv("QJS_AOT_REGION_NOBORROWCHECK") == NULL && rg_borrow_check(c, root)) { fprintf(stderr, "qjsaot: a lent root stores or keeps a lent value (BORROWCHECK)\n"); e_fatal("a lent root stores or keeps a lent value", NULL); }
  if (f != NULL) rg_lent_real_set(hex, c->lent);
  if (f != NULL && rg_has_retslot(c) && g_nrs_real < 64 && !region_retslot_real(hex)) snprintf(g_rs_real[g_nrs_real++], 33, "%s", hex);
  ok = 1;
  goto done;
cleanup:
  if (g_meas_on > 0 && !c->emit) rg_measure_report(hex, root->g);
  /* free the callee IRs built for the walks */
  for (i = 1; i < c->nincap; i++) if (c->in[i] != NULL && c->in[i]->g != NULL) q2_free(&c->in[i]->q);
done:
  if (ok) for (i = 1; i < c->nincap; i++) if (c->in[i] != NULL && c->in[i]->g != NULL) q2_free(&c->in[i]->q);
  for (i = 0; i < c->nincap; i++) if (c->in[i] != NULL) { free(c->in[i]->mname); free(c->in[i]->mpc); free(c->in[i]->ty); free(c->in[i]->rw); if (i > 0) free(c->in[i]->cur); free(c->in[i]); }
  for (i = 0; i < c->nxit; i++) { free(c->xit[i].root); free(c->xit[i].rest); free(c->xit[i].t3); free(c->xit[i].t3pre); }
  free(c->cen); free(c->effcnt);
  if (ok && f != NULL && e_report_file() != NULL) {
    /* what the body holds of the profile: the root's share and that of every function expanded in it (the build decides by it whether a long body is
       worth optimising) */
    extern double qjs_aot_prof_weight(const uint8_t dg[16]);
    double w_ = 0;
    int a_, b_;
    for (a_ = 0; a_ < c->nin; a_++) {
      if (c->in[a_] == NULL) continue;
      for (b_ = 0; b_ < a_; b_++) if (c->in[b_] != NULL && memcmp(c->in[b_]->g->digest, c->in[a_]->g->digest, 16) == 0) break;
      if (b_ == a_) w_ += qjs_aot_prof_weight(c->in[a_]->g->digest);
    }
    fprintf(e_report_file(), "body hex=%s weight=%.1f%%\n", hex, w_);
  }
  free(c->in);
  free(c->xit);
  free(c->ools.p); free(c->hseen); free(c->hoist.p); free(c->orig);
  free(c->invn);
  g_rgc = NULL;
  rg_ctx_free(c);
  free(rootcur);
  return ok;
}

/* A region with the small loop callees expanded in place, else the same region as before (they out of line): a root that compiled without the first still does. */
static int region_emit_capped(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn);
int region_emit(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn) {
  int r, k;
  if (rg_root_packed_elems(root)) { snprintf(why, whyn, "an element site saw packed storage"); return 0; }
  {   /* bisect aid: QJS_AOT_REGION_ONLYHEX="prefix,prefix" keeps only these roots, QJS_AOT_REGION_SKIPHEX removes these */
    const char *on = getenv("QJS_AOT_REGION_ONLYHEX"), *sk = getenv("QJS_AOT_REGION_SKIPHEX");
    if (on != NULL || sk != NULL) {
      const char *q;
      int hit_on = 0, hit_sk = 0;
      for (q = on; q != NULL && *q;) { char t[40]; int n = 0; while (*q && *q != ',' && n < 38) t[n++] = *q++; t[n] = 0; if (*q == ',') q++; if (n > 0 && strncmp(hex, t, (size_t)n) == 0) hit_on = 1; }
      for (q = sk; q != NULL && *q;) { char t[40]; int n = 0; while (*q && *q != ',' && n < 38) t[n++] = *q++; t[n] = 0; if (*q == ',') q++; if (n > 0 && strncmp(hex, t, (size_t)n) == 0) hit_sk = 1; }
      if ((on != NULL && !hit_on) || hit_sk) { snprintf(why, whyn, "excluded by QJS_AOT_REGION_ONLYHEX/SKIPHEX"); return 0; }
    }
  }
  if (rg_line_cap() <= 0 && !(rg_trust_on() && rg_failcut_on())) return region_emit_capped(f, root, hex, fi, why, whyn);
  g_ncut = 0;
  for (k = 0; k < 32; k++) {
    g_cut_retry = 0;
    r = region_emit_capped(f, root, hex, fi, why, whyn);
    if (!g_cut_retry) break;
  }
  if (g_cut_retry && !r) {
    /* the cut set kept moving: the region without a cap */
    g_cut_retry = 0;
    g_ncut = 0;
    r = region_emit_capped(f, root, hex, fi, why, whyn);
  }
  g_ncut = 0;
  return r;
}
static int region_emit_capped(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn) {
  int r;
  if (getenv("QJS_AOT_REGION_OOLLOOP") == NULL && rg_trust_on()) {
    r = region_emit1(f, root, hex, fi, why, whyn, 1);
    if (r) return 1;
    if (g_cut_retry) return 0;   /* the line cap asks for another walk with its cut set */
    if (getenv("QJS_AOT_REGION_WHY")) fprintf(stderr, "loopinl: root %.8s [%s@%d] refused with loops inlined (%s); retrying out of line\n", hex, root->g->name[0] ? root->g->name : "<anon>", root->g->line, why);
  }
  return region_emit1(f, root, hex, fi, why, whyn, 0);
}
