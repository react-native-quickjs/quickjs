/*
 * The proof backend (AOT-REDESIGN.md R2): fast bodies for leaf functions, built on the bundle analysis.
 */
#ifndef QJSAOT_FAST_H
#define QJSAOT_FAST_H

#include <stdint.h>
#include <stdio.h>

#include "ir.h"

/* bundle.c: the code generator's view of the bundle analysis. */
void qjs_aot_bundle_init(JSContext *ctx, const JSAotGenFunc *funcs, int n);
int qjs_aot_bundle_report(const char *path);
int qjs_aot_bundle_field(const JSAotGenFunc *g, int pc, int kind, int *slot, unsigned *cls, int *is_add);
int qjs_aot_bundle_field_named(const JSAotGenFunc *g, int pc, int kind, const char *name, int *slot, unsigned *cls, int *is_add);
/* the class bit of a value kind the analysis does not know (K_UNK of bundle.c) */
#define QJS_AOT_KCLS_UNK 512u
/* The keys under which the getter calls of the two reads of a chained field read are also recorded (the instruction's own pc holds both together). */
#define QJS_AOT_PC_LINK1 0x40000000
#define QJS_AOT_PC_LINK2 0x20000000
int qjs_aot_bundle_cls_plain(unsigned cls);
int qjs_aot_bundle_cls_object(unsigned cls);
int qjs_aot_bundle_atom_name(uint32_t atom, char *out, size_t cap);
int qjs_aot_bundle_private_name(const JSAotGenFunc *g, int pc, char *out, size_t cap);
int qjs_aot_bundle_private_written(const char *name);
int qjs_aot_bundle_private_slot(const JSAotGenFunc *g, int pc, int *slot);
int qjs_aot_bundle_targets(const JSAotGenFunc *g, int pc, const JSAotGenFunc **out, int max);
int qjs_aot_bundle_thru_targets(const JSAotGenFunc *g, int pc, const JSAotGenFunc **out, int max);
/* The bundle's call record for a site: its target count and why the callee is not a set of functions (a builtin, a value
   not known to be a function, or none resolved). 1 when the bundle has a record there, 0 when it has none. */
int qjs_aot_bundle_call_record(const JSAotGenFunc *g, int pc, int *nt, int *unknown, int *builtin, int *thru, char *callee, size_t cap);
/* Whether the prototype chain of a construct site's class holds a program-written default for `name` (a region pre-fills such
   a default; the speculative body's direct construct keeps the generic allocation then). */
int qjs_aot_bundle_site_proto_field(int site, const char *name);

/* Class-keyed facts (bundle.c). One receiver class = one abstract allocation site (a constructor call or an object/array literal). */
typedef struct QjsAotRecvClass {
  int site;                 /* the allocation site's id (stable within one generator run) */
  char label[80];           /* "new Foo@pc" or the literal's label */
  char ctor_global[48];     /* the constructor's global name when the constructor function is reachable as a global, else "" */
  int proto_site;           /* the prototype object's site id when the class has exactly one prototype object, else -1 */
  int one_shape;            /* every field is added unconditionally in the construction walk and no other code adds a field */
  int nfields;              /* fields added by the construction walk, in order (slot i = i-th add) */
  int escapes;              /* the object reaches unknown code: fields/shape may change under any fact */
  int ntargets;             /* call sites: distinct functions the method name resolves to for this class (0 = none found) */
  const JSAotGenFunc *target; /* call sites: the one target when ntargets == 1, else NULL */
} QjsAotRecvClass;
/* kind 0 read, 1 write (union of the accesses at pc), 2 method call. Returns the number of classes written to out, or -1 = UNPROVEN: no such
   access, a receiver that is ext/native/unknown/primitive/not an instance-or-literal object, a call whose targets were not resolved per
   object, or more than max classes. 0 = the analysis found no receiver object at all. */
int qjs_aot_bundle_receivers(const JSAotGenFunc *g, int pc, int kind, QjsAotRecvClass *out, int max);
int qjs_aot_bundle_receivers_for(const JSAotGenFunc *g, int pc, int kind, int site, QjsAotRecvClass *out, int max);
/* the slot (position in the add order) and value-class bits of `name` in objects of `site`; 0 if the field is not added unconditionally */
int qjs_aot_bundle_site_field(int site, const char *name, int *slot, unsigned *cls);
/* the name of field `slot` of objects of `site` (the class shape's field list, in add order); 0 if not added unconditionally */
int qjs_aot_bundle_site_field_name(int site, int slot, char *out, size_t cap);
/* the site of `new F()` at (g, pc) when the class has one shape (every context adds the same fields, unconditionally, none later); -1 otherwise */
int qjs_aot_bundle_alloc_site(const JSAotGenFunc *g, int pc);
int qjs_aot_bundle_alloc_site_late(const JSAotGenFunc *g, int pc);
int qjs_aot_bundle_alloc_site_any(const JSAotGenFunc *g, int pc);
/* the number of writes of global `name` in the bundle (a declaration is one); -1 when unknown */
int qjs_aot_bundle_global_writes(const char *name);
int qjs_aot_bundle_closure_immutable(const JSAotGenFunc *g, int slot);
int qjs_aot_bundle_const_int(const char *gname, const char *fname, int32_t *out);
/* the candidate targets of a method call at (g, pc) for receivers of `site`; -1 when more than max */
int qjs_aot_bundle_class_targets(const JSAotGenFunc *g, int pc, int site, const JSAotGenFunc **out, int max);

/* The region compiler's mode, read once from the environment: 0 = off (QJS_AOT_REGION=0), 1 = regions without TRUST (QJS_AOT_REGION_TRUST=0), 2 = regions with TRUST
   (the default). Every other QJS_AOT_REGION_* knob is read where it applies. */
int qjsaot_region_mode(void);

/* region.c (R3): the region compiler. Writes the body of `aot_f_HEX` for a root whose calls the bundle resolves and whose loop it can compile with
   everything it inlines; 0 with `why` otherwise. */
int region_emit(FILE *f, const Q2Func *root, const char hex[33], int fi, char *why, size_t whyn);

/* fast.c: write `aot_p_HEX`, the fast body of `fn`, to `f` and return 1; or return 0 with `why` set when the function is not one the backend
   compiles (it then runs as before). */
int fast_emit(FILE *f, const Q2Func *fn, const char hex[33], char *why, size_t whyn);
/* Why the leaf bodies were or were not made, for the report. */
void e_report_fast(const char *hex, const char *name, int ok, const char *why);

/* Whether fast_emit wrote a body for this function. */
int fast_has(const char hex[33]);
/* The lines the native entry adds to try the fast body first. */
const char *fast_entry_text(const char hex[33]);
void fast_emit_entry_call(FILE *f, const char hex[33]);

void fast_counts(int *ok, int *no);
int fast_any(void);
int qjs_aot_layout_claims_any(void); /* driver.c */
int qjs_aot_layout_claims_obj_any(void); /* driver.c */
/* The 1-based class layout row of constructor `hex` that holds `field` and the field's slot, when exactly one row has
   it; 0 otherwise (driver.c). */
int qjs_aot_layout_store_slot(const char *hex, const char *field, int *slot, int *nfields);
/* The 1-based class layout row (proto 1) of constructor `hex` with exactly the given ordered field names, or 0 when none or
   several match; *nf gets its field count (driver.c). */
int qjs_aot_layout_for_ctor(const char *hex, const char *const *fields, int nfields, int *nf);


/* ---- the profile's shapes of one class (patch 0449's prototype key; E1/E2 of the raytrace push) ----------------------------------------------------
   A class whose instances gain fields after construction has several shapes over its life. The class table keeps up to QJS_AOT_MAXSHAPES of them, the ones the profile
   OBSERVED, keyed by (prototype key, ordered field list). shape 0 is always the construction walk's final shape (the `base`); shapes 1.. are profile shapes that extend
   it by fields the analysis knows are added late (qjs_aot_bundle_site_late_names), ordered by (field count, field names) so the table is deterministic. `parent[i]` is the
   shape one field shorter, when that shape is in the table, and `add[i]` the field that goes from it to shape i: an add-transition parent[i] --add[i]--> i is a constant of
   the region. A shape whose parent is -1 is reachable only through an unobserved intermediate (no transition into it is known). */
#define QJS_AOT_MAXSHAPES 16   /* storage; the cap of a class is 4 (QJS_AOT_REGION_MSHAPE_CAP=n raises it, for experiments, to at most 16) */
enum { QJS_AOT_MS_OK = 0, QJS_AOT_MS_NOPROF = 1, QJS_AOT_MS_AMBIG = 2, QJS_AOT_MS_CAP = 3 };
typedef struct QjsAotClassShapes {
  int n;                    /* shapes in the table (>= 1; 1 = only the base, nothing extra was observed) */
  int status;               /* QJS_AOT_MS_*: NOPROF no profile / no shapes of the constructor, AMBIG shapes of two different prototypes (more than one prototype key), CAP more than MAXSHAPES */
  unsigned long long pk;    /* the prototype key of the observed shapes (0 when none was observed) */
  int nn[QJS_AOT_MAXSHAPES];
  char names[QJS_AOT_MAXSHAPES][32][40];
  int parent[QJS_AOT_MAXSHAPES];
  char add[QJS_AOT_MAXSHAPES][40];
} QjsAotClassShapes;
/* driver.c: the profile's shapes of the class whose constructor has digest `hex`, given the base field list and the names added late. Always fills out->n >= 1. */
/* driver.c: QJS_AOT_REGION_MSHAPE set to something other than "" or "0" (the multi-shape class table is opt-in) */
int qjs_aot_mshape_on(void);
int qjs_aot_prof_class_shapes(const char *hex, char (*base)[40], int nbase, char (*late)[40], int nlate, QjsAotClassShapes *out);
/* bundle.c: the constructor's digest of an allocation site (1 and 32 hex chars), and the names fields are added to its objects outside the construction walk
   (deduplicated; the count, or -1 when the construction walk's own adds are not all unconditional or the site is not an instance). */
int qjs_aot_bundle_site_ctor_digest(int site, char hex[33]);
int qjs_aot_bundle_site_late_names(int site, char (*names)[40], int max);
/* the same, united over the allocation sites of the same constructor and construction-walk fields (the class) */
int qjs_aot_bundle_class_late_names(int site, char (*names)[40], int max);
int qjs_aot_bundle_late_count_by_fields(char (*base)[40], int nbase);

/* ---- the shapes one property access saw (the per-site profile set of the dispatch; T13) ----------------------------------------------------------------
   Unlike QjsAotClassShapes (every shape of a class), this is what the profile saw AT ONE READ/WRITE SITE of one function, hottest first. `saturated`: the engine counted
   more fills than it recorded (it keeps four shapes per site), so the list is not the site's whole set. Each shape is a constructor-made, hashed, non-prototype shape with
   plain data properties only (flags 7) and no deleted slot, so (pk, ordered field list) rebuilds it at run time; `slot[i]` is the index of the accessed name in shape i. */
#define QJS_AOT_SITE_MAXF 128  /* the most fields a per-site shape lists */
typedef struct QjsAotSiteShapes {
  int n, saturated;
  unsigned long long pk[4];
  char digest[4][33];
  int nf[4];
  int proto[4];             /* 1: a constructor's prototype (digest), 2: Object.prototype (an object literal's shape) */
  char f[4][QJS_AOT_SITE_MAXF][40];
  int slot[4];
  int absent[4];            /* the receiver census (not a cache fill) saw this shape read at the site, and the shape has no such field: the read is expected to find nothing on the prototype chain (the init proves it) */
  unsigned hits[4];
} QjsAotSiteShapes;
/* driver.c: the shapes the profile saw at the `which`-th (0-based) property access of function `dg` at regvm pc `pc` (a chain read has two at one pc), for the field `name`. 1 and
   the shapes; 0 when the profile has no record or the mapping/shapes cannot be used (the reason is printed under QJS_AOT_REGION_WHY). */
int qjs_aot_prof_access_shapes(const uint8_t dg[16], int pc, int which, const char *name, int write, QjsAotSiteShapes *out);
/* driver.c: the union of the shapes the profile saw for `name` at any access of function `dg` (for an access with no record of its own) */
int qjs_aot_prof_name_shapes(const uint8_t dg[16], const char *name, QjsAotSiteShapes *out);
/* bundle.c: the union of the whole-program value classes (K_*) the access at (g, pc, kind) of field `name` reads/stores, and the number of receiver allocation sites; 0 when the access is unknown
   or a receiver holds an unknown value. */
int qjs_aot_bundle_receivers_named(const JSAotGenFunc *g, int pc, int kind, const char *name, QjsAotRecvClass *out, int max);   /* qjs_aot_bundle_receivers for the accesses of one field name */
int qjs_aot_bundle_access_cls(const JSAotGenFunc *g, int pc, int kind, const char *name, unsigned *cls);

/* Emit a #line directive to the JS source file before an instruction's C when QJS_AOT_JSLINES=1. */
static inline void aot_emit_js_line(FILE *f, const JSAotGenFunc *g, int pc) {
  static int on = -1;
  static const char *last_file;
  static int last_line;
  int ln;
  const char *p, *root;
  if (on < 0) on = getenv("QJS_AOT_JSLINES") != NULL && getenv("QJS_AOT_JSLINES")[0] != '0';
  if (!on || f == NULL || g == NULL || g->pc_line == NULL || pc < 0 || pc >= g->len) return;
  ln = g->pc_line[pc];
  if (ln <= 0 || g->file[0] == '\0') return;
  if (last_file == g->file && last_line == ln) return;
  last_file = g->file;
  last_line = ln;
  if (strncmp(g->file, "./workloads/", 12) == 0) {
    root = getenv("QJS_AOT_JSROOT");
    if (root == NULL || root[0] == '\0') root = "/home/ammar/Work/quickjs/tools/benchmark/jetstream3/JetStream";
    fprintf(f, "#line %d \"%s/%s\"\n", ln, root, g->file + 2);
  } else {
    fprintf(f, "#line %d \"", ln);
    for (p = g->file; *p; p++) { if (*p == '"' || *p == '\\') fputc('\\', f); fputc(*p, f); }
    fputs("\"\n", f);
  }
}

#endif
