/*
 * Copyright (c) Ammar Ahmed.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * Ahead-of-time regexp matchers.
 *
 * One pattern's bytecode (the engine's own lre_compile output) becomes two C functions, one for a subject of 8-bit units and one for
 * 16-bit units. The functions run the machine of libregexp-backtrack.c.inc (capture array, backtrack stack of split and run frames, undo
 * log, register counters in the capture array) with everything the interpreter decodes per step known: every jump target is a label, the
 * immediates are literals, a character class is an inline test or a constant bitmap, a greedy run of a one-character atom is a tight
 * loop. The backtrack stack stores label addresses where the interpreter stores code pointers. The results are those of the interpreter
 * because the translation is of the same bytecode, opcode by opcode; a pattern with an opcode this file does not translate is left to the
 * interpreter (rx_emit returns 0 and writes nothing).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cutils.h"
#include "libregexp.h"
#include "libregexp-exec.h"

#include "regexp.h"

static const uint8_t rx_opsize[REOP_COUNT] = {
#define DEF(id, size) size,
#include "libregexp-opcode.h"
#undef DEF
};

typedef struct RX {
  FILE *o;
  const uint8_t *code;
  int len;
  int ncap;
  int uni;      /* unicode mode: canonicalisation folds to lower case */
  int w;        /* 8 or 16: subject unit width */
  uint8_t *tgt; /* tgt[pc]: a label is needed at pc */
  uint8_t *skip;/* skip[pc]: the instruction is the body of a greedy run, which the run code replaces */
  const char *name;
  int nalts;    /* tables of alternatives emitted so far in this function */
  int ncls;     /* classes emitted so far in this function */
  int nlabels;  /* label addresses the function pushes (splits and runs): the backtrack dispatch exists only if there are some */
} RX;

static int rx_insn_len(const uint8_t *code, int pc)
{
  switch (code[pc]) {
  case REOP_range: case REOP_range_i: return 3 + 4 * (int)get_u16(code + pc + 1);
  case REOP_range32: case REOP_range32_i: return 3 + 8 * (int)get_u16(code + pc + 1);
  case REOP_back_reference: case REOP_back_reference_i: case REOP_backward_back_reference: case REOP_backward_back_reference_i:
    return 2 + code[pc + 1];
  default: return rx_opsize[code[pc]];
  }
}

/* the one-character atom the greedy loop at the split at pc runs: the atom's pc and the exit pc, and its length; 0 when the split is not
   such a loop (the interpreter's own test, on the same bytes) */
static int rx_run_of(const uint8_t *code, int pc, int *atom, int *exitpc)
{
  int32_t val = (int32_t)get_u32(code + pc + 1);
  int next = pc + 5;
  if (code[pc] == REOP_split_next_first) {
    int alen = lre_simple_atom_len(code + next);
    if (alen && code[next + alen] == REOP_goto && next + alen + 5 + (int32_t)get_u32(code + next + alen + 1) == pc) {
      *atom = next; *exitpc = next + val; return alen;
    }
  } else if (code[pc] == REOP_split_goto_first && val < 0) {
    int a = next + val;
    int alen = lre_simple_atom_len(code + a);
    if (alen && a + alen == pc) { *atom = a; *exitpc = next; return alen; }
  }
  return 0;
}

/* the length of a one-character atom, the wide characters and classes of unicode mode included; 0 for anything else */
static int rx_atom_len(const uint8_t *code, int pc)
{
  switch (code[pc]) {
  case REOP_char32: case REOP_char32_i: case REOP_range32: case REOP_range32_i: return rx_insn_len(code, pc);
  default: return lre_simple_atom_len(code + pc);
  }
}

/* A counted loop over a one-character atom, `x{max}` or the greedy `x{min,max}`, at the instruction that sets its counter: nothing inside can
   choose, so no resume point ever needs the counter's value and it is kept in a C local. The pc after the loop, or 0. */
static int rx_counted(const uint8_t *code, int len, int pc, uint32_t *min, uint32_t *max)
{
  int a = pc + 6, alen, l;
  uint32_t limit;
  if (code[pc] != REOP_set_i32 || a >= len || getenv("QJS_AOT_NORXCOUNT") != NULL) return 0;
  *max = get_u32(code + pc + 2);
  alen = rx_atom_len(code, a);
  l = a + alen;
  if (alen == 0 || l >= len || *max < 1 || *max > (1u << 20) || code[l + 1] != code[pc + 1]) return 0;
  if (code[l] == REOP_loop) {
    if (l + 6 + (int32_t)get_u32(code + l + 2) != a) return 0;
    *min = *max;
    return l + 6;
  }
  if (code[l] != REOP_loop_split_goto_first || l + 10 + (int32_t)get_u32(code + l + 6) != a) return 0;
  limit = get_u32(code + l + 2);
  if (limit >= *max) return 0;
  *min = *max - limit;
  return l + 10;
}

static int rx_mark(RX *x, int pc)
{
  if (pc < 0 || pc >= x->len) return 0;
  x->tgt[pc] = 1;
  return 1;
}

/* labels at every jump target, split resume point and run exit; 0 when an opcode is not translated or the code is malformed */
static int rx_prepass(RX *x)
{
  const uint8_t *code = x->code;
  int pc = 0, ent = 11, end;
  uint32_t mn, mx;
  x->tgt = calloc((size_t)x->len + 1, 1);
  x->skip = calloc((size_t)x->len + 1, 1);
  if (!x->tgt || !x->skip) return 0;
  while (pc < x->len) {
    int op = code[pc], n = rx_insn_len(code, pc), a, e;
    if (pc + n > x->len) return 0;
    if (x->skip[pc]) { pc += n; continue; }
    if ((end = rx_counted(code, x->len, pc, &mn, &mx)) != 0) {
      int k;
      if (!rx_mark(x, end)) return 0;
      for (k = pc + n; k < end; k++) x->skip[k] = 1;
      pc = end;
      continue;
    }
    switch (op) {
    case REOP_char: case REOP_char_i: case REOP_char32: case REOP_char32_i: case REOP_dot: case REOP_any: case REOP_space: case REOP_not_space:
    case REOP_line_start: case REOP_line_start_m: case REOP_line_end: case REOP_line_end_m: case REOP_match:
      break;
    case REOP_save_start: case REOP_save_end:
      if (code[pc + 1] >= x->ncap) return 0;
      break;
    case REOP_save_reset:
      if (code[pc + 1] > code[pc + 2] || code[pc + 2] >= x->ncap) return 0;
      break;
    case REOP_set_i32: case REOP_set_char_pos: case REOP_check_advance:
    case REOP_word_boundary: case REOP_word_boundary_i: case REOP_not_word_boundary: case REOP_not_word_boundary_i:
    case REOP_range: case REOP_range_i: case REOP_range32: case REOP_range32_i: case REOP_prev:
    case REOP_back_reference: case REOP_back_reference_i: case REOP_backward_back_reference: case REOP_backward_back_reference_i:
    case REOP_lookahead_match: case REOP_negative_lookahead_match:
      break;
    case REOP_goto: case REOP_lookahead: case REOP_negative_lookahead:
      if (!rx_mark(x, pc + 5 + (int32_t)get_u32(code + pc + 1))) return 0;
      break;
    case REOP_split_goto_first: case REOP_split_next_first:
      if (rx_run_of(code, pc, &a, &e)) {
        if (!rx_mark(x, e)) return 0;
        if (op == REOP_split_next_first) { int k; for (k = pc + 5; k < pc + 5 + lre_simple_atom_len(code + pc + 5) + 5; k++) x->skip[k] = 1; }
        break;
      }
      if (!rx_mark(x, pc + 5 + (int32_t)get_u32(code + pc + 1)) || !rx_mark(x, pc + 5)) return 0;
      break;
    case REOP_loop:
      if (!rx_mark(x, pc + 6 + (int32_t)get_u32(code + pc + 2))) return 0;
      break;
    case REOP_loop_split_goto_first: case REOP_loop_split_next_first:
    case REOP_loop_check_adv_split_goto_first: case REOP_loop_check_adv_split_next_first:
      if (!rx_mark(x, pc + 10 + (int32_t)get_u32(code + pc + 6)) || !rx_mark(x, pc + 10)) return 0;
      break;
    default:
      return 0;
    }
    pc += n;
  }
  if (x->len > ent + 1 && code[ent] == REOP_save_start && code[ent + 1] == 0) x->tgt[ent] = 1;
  x->tgt[0] = 1;
  for (pc = 0; pc < x->len; pc++) if (x->skip[pc] && x->tgt[pc]) return 0;   /* a jump into code that a loop replaces */
  return 1;
}

/* the test of one unit against the class of the range operand at pc (n intervals), as a C expression over the unit c. 8-bit subjects use a
   bitmap built here from the interpreter's own lre_range_has (with the case folding when ci). */
static void rx_class(RX *x, int pc, int ci, char *expr, size_t en)
{
  FILE *o = x->o;
  const uint8_t *ops = x->code + pc + 3;
  int n = (int)get_u16(x->code + pc + 1), k = x->ncls++;
  if (x->w == 8) {
    uint64_t bm[4] = {0, 0, 0, 0};
    uint32_t c;
    for (c = 0; c < 256; c++) {
      uint32_t d = ci ? lre_canon_fast(c, x->uni) : c;
      if (lre_range_has(ops, n, d)) bm[c >> 6] |= (uint64_t)1 << (c & 63);
    }
    fprintf(o, "  static const uint64_t rb%d[4] = {0x%llxull, 0x%llxull, 0x%llxull, 0x%llxull};\n", k, (unsigned long long)bm[0], (unsigned long long)bm[1],
            (unsigned long long)bm[2], (unsigned long long)bm[3]);
    snprintf(expr, en, "((rb%d[(%%s) >> 6] >> ((%%s) & 63)) & 1)", k);
    return;
  }
  if (n <= 8) {
    int i;
    fprintf(o, "  #define RC%d(c_) (", k);
    for (i = 0; i < n; i++) {
      uint32_t lo = get_u16(ops + i * 4), hi = get_u16(ops + i * 4 + 2);
      if (i) fprintf(o, " || ");
      if (i == n - 1 && hi == 0xffff) fprintf(o, "(c_) >= %u", lo);
      else if (lo == hi) fprintf(o, "(c_) == %u", lo);
      else fprintf(o, "((c_) >= %u && (c_) <= %u)", lo, hi);
    }
    fprintf(o, ")\n");
  } else {
    int i;
    fprintf(o, "  static const uint8_t rr%d[%d] = {", k, n * 4);
    for (i = 0; i < n * 4; i++) fprintf(o, "%s%u", i ? "," : "", ops[i]);
    fprintf(o, "};\n  #define RC%d(c_) lre_range_has(rr%d, %d, (c_))\n", k, k, n);
  }
  snprintf(expr, en, "RC%d(%%s)", k);
}

/* the same test for a class of 32-bit intervals; the 16-bit form is a search of the interval table */
static int rx_range32_has(const uint8_t *ops, int n, uint32_t c)
{
  int i;
  for (i = 0; i < n; i++) if (c >= get_u32(ops + i * 8) && c <= get_u32(ops + i * 8 + 4)) return 1;
  return 0;
}
static void rx_class32(RX *x, int pc, int ci, char *expr, size_t en)
{
  FILE *o = x->o;
  const uint8_t *ops = x->code + pc + 3;
  int n = (int)get_u16(x->code + pc + 1), k = x->ncls++, i;
  if (x->w == 8) {
    uint64_t bm[4] = {0, 0, 0, 0};
    uint32_t c;
    for (c = 0; c < 256; c++)
      if (rx_range32_has(ops, n, ci ? lre_canonicalize(c, x->uni) : c)) bm[c >> 6] |= (uint64_t)1 << (c & 63);
    fprintf(o, "  static const uint64_t rb%d[4] = {0x%llxull, 0x%llxull, 0x%llxull, 0x%llxull};\n", k, (unsigned long long)bm[0], (unsigned long long)bm[1],
            (unsigned long long)bm[2], (unsigned long long)bm[3]);
    snprintf(expr, en, "((rb%d[(%%s) >> 6] >> ((%%s) & 63)) & 1)", k);
    return;
  }
  if (n > 0 && get_u32(ops + (n - 1) * 8 + 4) - get_u32(ops) < 64) {
    /* a class whose characters all lie within 64 of its first is one bit test */
    uint32_t lo = get_u32(ops), c;
    uint64_t m = 0;
    for (c = lo; c - lo < 64; c++) if (rx_range32_has(ops, n, c)) m |= (uint64_t)1 << (c - lo);
    fprintf(o, "  #define RC%d(c_) ((c_) - %uu < 64u && ((0x%llxull >> (((c_) - %uu) & 63)) & 1))\n", k, lo, (unsigned long long)m, lo);
    snprintf(expr, en, "RC%d(%%s)", k);
    return;
  }
  fprintf(o, "  static const uint32_t rw%d[%d] = {", k, n * 2);
  for (i = 0; i < n * 2; i++) fprintf(o, "%s%uu", i ? "," : "", get_u32(ops + i * 4));
  fprintf(o, "};\n  #define RC%d(c_) rx_range32(rw%d, %d, (c_))\n", k, k, n);
  snprintf(expr, en, "RC%d(%%s)", k);
}

/* the condition (true: the unit matches) of a one-character atom on the unit variable v; the class tables go before the code that uses them */
static void rx_atom_cond(RX *x, int apc, const char *v, char *cond, size_t cn)
{
  const uint8_t *code = x->code;
  char cls[160];
  switch (code[apc]) {
  case REOP_space: snprintf(cond, cn, "lre_is_space(%s)", v); break;
  case REOP_not_space: snprintf(cond, cn, "!lre_is_space(%s)", v); break;
  case REOP_dot: snprintf(cond, cn, "!is_line_terminator(%s)", v); break;
  case REOP_any: snprintf(cond, cn, "1"); break;
  case REOP_char: snprintf(cond, cn, "%s == %u", v, get_u16(code + apc + 1)); break;
  case REOP_char32: snprintf(cond, cn, "%s == %uu", v, get_u32(code + apc + 1)); break;
  case REOP_char_i: snprintf(cond, cn, "lre_canon_fast(%s, %d) == %u", v, x->uni, get_u16(code + apc + 1)); break;
  case REOP_char32_i: snprintf(cond, cn, "lre_canon_fast(%s, %d) == %uu", v, x->uni, get_u32(code + apc + 1)); break;
  case REOP_range: case REOP_range_i: {
    int ci = code[apc] == REOP_range_i;
    rx_class(x, apc, ci, cls, sizeof(cls));
    if (x->w == 8) snprintf(cond, cn, cls, v, v);
    else snprintf(cond, cn, cls, v);   /* a 16-bit case-insensitive class is tested on the folded unit: the caller folds first (rx_pre) */
    break;
  }
  case REOP_range32: case REOP_range32_i:
    rx_class32(x, apc, code[apc] == REOP_range32_i, cls, sizeof(cls));
    if (x->w == 8) snprintf(cond, cn, cls, v, v);
    else snprintf(cond, cn, cls, v);
    break;
  default: snprintf(cond, cn, "0");
  }
}

#define LBL(pc) pc
static void rx_push_split(RX *x, int resume_pc)
{
  x->nlabels++;
  fprintf(x->o, "    RX_PUSH_SPLIT(&&L%d);\n", resume_pc);
}

/* The characters a match of the code at q can start with, as intervals: through captures and counters (a failure undoes them), forward jumps and both
   branches of an alternation. 0 when it can be empty, folds case, or is not a plain set. */
#define RX_NFIRST 128
static int rx_first_set(RX *x, int q, uint32_t (*iv)[2], int *n, int depth)
{
  const uint8_t *code = x->code;
  int a, e, i, k, steps = 0;
  for (; steps < 64 && q >= 0 && q < x->len; steps++) {
    int op = code[q];
    switch (op) {
    case REOP_save_start: case REOP_save_reset: case REOP_set_i32:
      q += rx_insn_len(code, q);
      continue;
    case REOP_goto:
      k = q + 5 + (int32_t)get_u32(code + q + 1);
      if (k <= q) return 0;
      q = k;
      continue;
    case REOP_split_next_first: case REOP_split_goto_first:
      k = q + 5 + (int32_t)get_u32(code + q + 1);
      if (depth > 24 || k <= q || rx_run_of(code, q, &a, &e)) return 0;
      return rx_first_set(x, q + 5, iv, n, depth + 1) && rx_first_set(x, k, iv, n, depth + 1);
    case REOP_char: case REOP_char32:
      if (*n >= RX_NFIRST) return 0;
      iv[*n][0] = iv[*n][1] = op == REOP_char ? get_u16(code + q + 1) : get_u32(code + q + 1);
      (*n)++;
      return 1;
    case REOP_range: case REOP_range32:
      k = (int)get_u16(code + q + 1);
      if (k == 0 || *n + k > RX_NFIRST) return 0;
      for (i = 0; i < k; i++, (*n)++) {
        iv[*n][0] = op == REOP_range ? get_u16(code + q + 3 + i * 4) : get_u32(code + q + 3 + i * 8);
        iv[*n][1] = op == REOP_range ? get_u16(code + q + 5 + i * 4) : get_u32(code + q + 7 + i * 8);
        if (op == REOP_range && i == k - 1 && iv[*n][1] == 0xffff) iv[*n][1] = 0xffffffffu;   /* the last bound means "and above" */
      }
      return 1;
    default:
      return 0;
    }
  }
  return 0;
}

/* A branch whose first character is known is tested before its resume point is pushed: when the character cannot start it, control goes to the other
   branch with nothing to undo. Only when both branches are further on, so every backward jump still polls. 1 when no character that passes the test
   can start the other branch: a failure after the test has nothing to resume there, so no resume point is needed. */
static int rx_first_test(RX *x, int pc, int next, int other)
{
  uint32_t iv[RX_NFIRST][2], ov[RX_NFIRST][2], lo = 0xffffffffu, hi = 0, c;
  char cond[200];
  int n = 0, m = 0, i, k;
  if (other <= pc || next <= pc || getenv("QJS_AOT_NORXFIRST") != NULL || !rx_first_set(x, next, iv, &n, 0) || n == 0) return 0;
  for (i = 0; i < n; i++) { if (iv[i][0] < lo) lo = iv[i][0]; if (iv[i][1] > hi) hi = iv[i][1]; }
  if (x->w == 8) {
    uint64_t bm[4] = {0, 0, 0, 0};
    for (i = 0; i < n; i++) for (c = iv[i][0]; c <= iv[i][1] && c < 256; c++) bm[c >> 6] |= (uint64_t)1 << (c & 63);
    k = x->ncls++;
    fprintf(x->o, "  static const uint64_t rb%d[4] = {0x%llxull, 0x%llxull, 0x%llxull, 0x%llxull};\n", k, (unsigned long long)bm[0], (unsigned long long)bm[1],
            (unsigned long long)bm[2], (unsigned long long)bm[3]);
    snprintf(cond, sizeof(cond), "(rb%d[c >> 6] >> (c & 63)) & 1", k);
  } else if (hi - lo < 64) {
    uint64_t m = 0;
    for (i = 0; i < n; i++) for (c = iv[i][0]; c <= iv[i][1]; c++) m |= (uint64_t)1 << (c - lo);
    snprintf(cond, sizeof(cond), "c - %uu < 64u && ((0x%llxull >> ((c - %uu) & 63)) & 1)", lo, (unsigned long long)m, lo);
  } else if (n <= 3) {
    int w = 0;
    for (i = 0; i < n; i++) w += snprintf(cond + w, sizeof(cond) - (size_t)w, "%s(c >= %uu && c <= %uu)", i ? " || " : "", iv[i][0], iv[i][1]);
  } else return 0;
  fprintf(x->o, "    if (cptr >= cbuf_end) goto L%d;\n    { const uint8_t *q_ = cptr; GET_CHAR(c, q_, cbuf_end, cbuf_type); (void)q_; if (!(%s)) goto L%d; }\n", other, cond, other);
  if (getenv("QJS_AOT_NORXDISJOINT") != NULL || !rx_first_set(x, other, ov, &m, 0)) return 0;
  for (i = 0; i < n; i++) for (k = 0; k < m; k++) if (iv[i][0] <= ov[k][1] && ov[k][0] <= iv[i][1]) return 0;
  return 1;
}

/* whether the code from q on reaches the match without anything that can fail */
static int rx_infallible(RX *x, int q)
{
  int steps = 0, k;
  for (; steps < 64 && q >= 0 && q < x->len; steps++) {
    switch (x->code[q]) {
    case REOP_match: return 1;
    case REOP_save_start: case REOP_save_end: case REOP_save_reset: q += rx_insn_len(x->code, q); break;
    case REOP_goto:
      k = q + 5 + (int32_t)get_u32(x->code + q + 1);
      if (k <= q) return 0;
      q = k;
      break;
    default: return 0;
    }
  }
  return 0;
}

/* The alternatives of the pattern side by side. Each gets a bit; for each of the first few characters of an attempt a table gives, by character, the
   alternatives that accept it there, and an attempt whose masks have no common bit cannot match. An alternative accepts anything from the first place
   its characters are not known: past a choice, an assertion or its own end. */
#define RX_NALT 32
#define RX_ALTDEPTH 8
#define RX_ALTSPAN 256
typedef struct RXAlts {
  int n, depth, minlen;                              /* alternatives, characters looked at, the fewest characters of any alternative */
  uint32_t lo, span;                                 /* the characters the tables cover; the rest share the last entry */
  int known[RX_NALT];                                /* how many leading characters of the alternative are known */
  uint32_t start[RX_NALT][RX_ALTDEPTH];              /* the atom's pc at each of them */
} RXAlts;

/* the atoms alternative k starts with, from q on */
static void rx_alt_walk(RX *x, RXAlts *A, int k, int q)
{
  const uint8_t *code = x->code;
  int steps = 0, t, end, op;
  uint32_t mn, mx, i;
  A->known[k] = 0;
  for (; steps < 64 && q >= 0 && q < x->len && A->known[k] < RX_ALTDEPTH; steps++) {
    op = code[q];
    if ((end = rx_counted(code, x->len, q, &mn, &mx)) != 0) {
      op = code[q + 6];
      if (op != REOP_char && op != REOP_char32 && op != REOP_range && op != REOP_range32) return;
      for (i = 0; i < mn && A->known[k] < RX_ALTDEPTH; i++) A->start[k][A->known[k]++] = (uint32_t)(q + 6);
      if (mn != mx) return;
      q = end;
      continue;
    }
    switch (op) {
    case REOP_save_start: case REOP_save_end: case REOP_save_reset: q += rx_insn_len(code, q); break;
    case REOP_goto:
      t = q + 5 + (int32_t)get_u32(code + q + 1);
      if (t <= q) return;
      q = t;
      break;
    case REOP_char: case REOP_char32: case REOP_range: case REOP_range32:
      A->start[k][A->known[k]++] = (uint32_t)q;
      q += rx_insn_len(code, q);
      break;
    default: return;
    }
  }
}

/* the alternatives reached from q through splits that only go forward; 0 when there are too many */
static int rx_alt_collect(RX *x, RXAlts *A, int q, int depth)
{
  const uint8_t *code = x->code;
  int a, e, t, from = q;
  while (q < x->len && (code[q] == REOP_save_start || code[q] == REOP_save_reset)) q += rx_insn_len(code, q);
  if (q < x->len && (code[q] == REOP_split_goto_first || code[q] == REOP_split_next_first) && !rx_run_of(code, q, &a, &e)) {
    t = q + 5 + (int32_t)get_u32(code + q + 1);
    if (t > q && depth < 40) return rx_alt_collect(x, A, q + 5, depth + 1) && rx_alt_collect(x, A, t, depth + 1);
  }
  if (A->n >= RX_NALT) return 0;
  rx_alt_walk(x, A, A->n, from);
  return A->known[A->n++] > 0;   /* one that can start with anything leaves nothing to test */
}

/* the intervals of the plain atom at pc */
static int rx_atom_sets(RX *x, int pc, uint32_t (*iv)[2])
{
  int n = 0;
  return rx_first_set(x, pc, iv, &n, 0) ? n : 0;
}

/* The test at the start of an attempt at pc that goes on at other when none of the alternatives from q on can match here. 0 when the pattern has no
   use for it, and nothing was written. */
static int rx_alt_test(RX *x, int q, int other)
{
  FILE *o = x->o;
  RXAlts A;
  uint32_t iv[RX_NFIRST][2], hi = 0, all, c, m;
  int i, k, d, n, id;
  if (getenv("QJS_AOT_NORXALTS") != NULL) return 0;
  memset(&A, 0, sizeof(A));
  if (!rx_alt_collect(x, &A, q, 0) || A.n < 2) return 0;
  A.lo = 0xffffffffu;
  A.minlen = RX_ALTDEPTH;
  for (k = 0; k < A.n; k++) {
    if (A.known[k] < A.minlen) A.minlen = A.known[k];
    if (A.known[k] > A.depth) A.depth = A.known[k];
    for (d = 0; d < A.known[k]; d++) {
      if ((n = rx_atom_sets(x, (int)A.start[k][d], iv)) == 0) return 0;
      for (i = 0; i < n; i++) { if (iv[i][0] < A.lo) A.lo = iv[i][0]; if (iv[i][1] > hi) hi = iv[i][1]; }
    }
  }
  if (A.depth < 2 || hi - A.lo >= RX_ALTSPAN) return 0;
  A.span = hi - A.lo + 1;
  all = A.n == 32 ? 0xffffffffu : (1u << A.n) - 1;
  id = x->nalts++;
  /* rm: by place and character; re: the alternatives that are over, or no longer known, when the subject ends before the place */
  fprintf(o, "  static const uint%d_t rm%d[%d][%u] = {\n", A.n <= 8 ? 8 : A.n <= 16 ? 16 : 32, id, A.depth, A.span + 1);
  for (d = 0; d < A.depth; d++) {
    fprintf(o, "    {");
    for (c = 0; c <= A.span; c++) {
      m = 0;
      for (k = 0; k < A.n; k++) {
        if (d >= A.known[k]) { m |= 1u << k; continue; }
        if (c == A.span) continue;
        n = rx_atom_sets(x, (int)A.start[k][d], iv);
        for (i = 0; i < n; i++) if (A.lo + c >= iv[i][0] && A.lo + c <= iv[i][1]) { m |= 1u << k; break; }
      }
      fprintf(o, "%s0x%x", c ? "," : "", m);
    }
    fprintf(o, "},\n");
  }
  fprintf(o, "  };\n");
  if (A.minlen > 1) fprintf(o, "    if (cbuf_end - cptr < %d) goto L%d;\n", A.minlen * (x->w / 8), other);
  else fprintf(o, "    if (cptr >= cbuf_end) goto L%d;\n", other);
  fprintf(o, "    { const uint8_t *q_ = cptr; uint32_t m_;\n");
  for (d = 0; d < A.depth; d++) {
    m = 0;
    for (k = 0; k < A.n; k++) if (d >= A.known[k]) m |= 1u << k;
    if (d > 0) fprintf(o, "      if (q_ >= cbuf_end) { m_ &= 0x%xu; goto rm%d_end; }\n", m, id);
    fprintf(o, "      GET_CHAR(c, q_, cbuf_end, cbuf_type); c -= %uu; m_ %s rm%d[%d][c < %uu ? c : %uu];\n", A.lo, d ? "&=" : "=", id, d, A.span, A.span);
    if (d == 0) fprintf(o, "      if (m_ == 0) goto L%d;\n", other);
  }
  fprintf(o, "      rm%d_end: if ((m_ & 0x%xu) == 0) goto L%d;\n    }\n", id, all, other);
  return 1;
}

static void rx_poll(RX *x) { fprintf(x->o, "    if (lre_poll_timeout(s)) return LRE_RET_TIMEOUT;\n"); }

/* the statement that folds the unit c before the class test of a 16-bit case-insensitive class, else empty */
static const char *rx_pre(RX *x, int apc)
{
  return x->w == 16 && (x->code[apc] == REOP_range_i || x->code[apc] == REOP_range32_i) ? "c = lre_canon_fast(c, is_unicode); " : "";
}

/* a greedy run of the atom at apc, then the exit */
static void rx_run(RX *x, int apc, int alen, int exitpc)
{
  FILE *o = x->o;
  char cond[400];
  (void)alen;
  fprintf(o, "    {\n    const uint8_t *p = cptr, *e = cbuf_end;\n");
  if (x->code[apc] == REOP_any) {
    fprintf(o, "    p = e;\n");
  } else {
    rx_atom_cond(x, apc, "c", cond, sizeof(cond));
    if (x->w == 8) fprintf(o, "    while (p < e) { c = *p; if (!(%s)) break; p++; }\n", cond);
    else if (x->uni) fprintf(o, "    while (p < e) { const uint8_t *q = p; GET_CHAR(c, q, e, cbuf_type); %sif (!(%s)) break; p = q; }\n", rx_pre(x, apc), cond);
    else fprintf(o, "    while (p < e) { c = *(const uint16_t *)p; %sif (!(%s)) break; p += 2; }\n", rx_pre(x, apc), cond);
  }
  x->nlabels++;
  fprintf(o, "    if (p > cptr) { RX_PUSH_RUN(&&L%d, p); cptr = p; }\n", exitpc);
  rx_poll(x);
  fprintf(o, "    goto L%d;\n    }\n", exitpc);
}

/* the counted loop of the atom at apc: as many as match up to max, given back one at a time down to min when what follows fails */
static void rx_count(RX *x, int apc, uint32_t min, uint32_t max, int exitpc)
{
  FILE *o = x->o;
  char cond[400];
  int resume = min < max && !rx_infallible(x, exitpc);
  rx_atom_cond(x, apc, "c", cond, sizeof(cond));
  fprintf(o, "    {\n    const uint8_t *p = cptr%s;\n    uint32_t n_ = 0;\n", resume ? ", *m_ = cptr" : "");
  fprintf(o, "    while (n_ < %uu && p < cbuf_end) { const uint8_t *q = p; GET_CHAR(c, q, cbuf_end, cbuf_type); %sif (!(%s)) break; p = q; n_++; }\n", max,
          rx_pre(x, apc), cond);
  if (resume) fprintf(o, "    if (n_ < %uu) goto no_match;\n    { uint32_t k_; for (k_ = 0; k_ < %uu; k_++) GET_CHAR(c, m_, cbuf_end, cbuf_type); }\n", min, min);
  else fprintf(o, "    if (n_ < %uu) goto no_match;\n", min);
  if (resume) {
    x->nlabels++;
    fprintf(o, "    cptr = m_;\n    if (p > cptr) { RX_PUSH_RUN(&&L%d, p); cptr = p; }\n", exitpc);
  } else fprintf(o, "    cptr = p;\n");
  if (max > 64) rx_poll(x);
  fprintf(o, "    }\n");
}

static void rx_char_test(RX *x, int apc)
{
  FILE *o = x->o;
  char cond[400];
  const uint8_t *code = x->code;
  int op = code[apc];
  fprintf(o, "    if (cptr >= cbuf_end) goto no_match;\n");
  if (op == REOP_any || op == REOP_dot || op == REOP_space || op == REOP_not_space) {
    fprintf(o, "    GET_CHAR(c, cptr, cbuf_end, cbuf_type);\n");
    if (op != REOP_any) {
      rx_atom_cond(x, apc, "c", cond, sizeof(cond));
      fprintf(o, "    if (!(%s)) goto no_match;\n", cond);
    }
    return;
  }
  fprintf(o, "    GET_CHAR(c, cptr, cbuf_end, cbuf_type);\n");
  rx_atom_cond(x, apc, "c", cond, sizeof(cond));
  fprintf(o, "    %sif (!(%s)) goto no_match;\n", rx_pre(x, apc), cond);
}

static void rx_func(RX *x)
{
  FILE *o = x->o;
  const uint8_t *code = x->code;
  int pc = 0, ent = 11;
  fprintf(o, "static intptr_t rxf_%s_%d(REExecContext *s, uint8_t **capture, const uint8_t *cptr, uint32_t off)\n{\n", x->name, x->w);
  fprintf(o, "  const int cbuf_type = %d;\n  const bool is_unicode = %d;\n  uint32_t c;\n  const uint8_t *cbuf_end = s->cbuf_end;\n  void *rpc;\n", x->w == 8 ? 0 : x->uni ? 2 : 1, x->uni);
  fprintf(o, "  StackElem *sp = s->stack_buf, *bp = s->stack_buf, *stack_end = s->stack_buf + s->stack_size;\n  (void)is_unicode; (void)c; (void)cbuf_end;\n");
  fprintf(o, "  switch (off) {\n  case 0: goto L0;\n");
  if (x->tgt[ent] && x->len > ent + 1 && code[ent] == REOP_save_start && code[ent + 1] == 0) fprintf(o, "  case %d: goto L%d;\n", ent, ent);
  fprintf(o, "  default: return LRE_RET_AOT_NOENTRY;\n  }\n");
  while (pc < x->len) {
    int op = code[pc], n = rx_insn_len(code, pc), a, e;
    uint32_t idx;
    if (x->skip[pc]) { pc += n; continue; }
    if (x->tgt[pc]) fprintf(o, " L%d:;\n", pc);
    { uint32_t mn, mx; int end = rx_counted(code, x->len, pc, &mn, &mx); if (end) { rx_count(x, pc + n, mn, mx, end); pc = end; continue; } }
    switch (op) {
    case REOP_match: fprintf(o, "    return 1;\n"); break;
    case REOP_char: case REOP_char_i: case REOP_char32: case REOP_char32_i: case REOP_dot: case REOP_any: case REOP_space: case REOP_not_space:
      rx_char_test(x, pc);
      break;
    case REOP_range: case REOP_range_i: case REOP_range32: case REOP_range32_i:
      rx_char_test(x, pc);
      break;
    case REOP_prev:
      fprintf(o, "    if (cptr == s->cbuf) goto no_match;\n    PREV_CHAR(cptr, s->cbuf, cbuf_type);\n");
      break;
    case REOP_lookahead: case REOP_negative_lookahead:
      x->nlabels++;
      fprintf(o, "    RX_PUSH_LOOK(&&L%d, %s);\n", pc + 5 + (int32_t)get_u32(code + pc + 1),
              op == REOP_lookahead ? "RE_EXEC_STATE_LOOKAHEAD" : "RE_EXEC_STATE_NEGATIVE_LOOKAHEAD");
      break;
    case REOP_lookahead_match:
      /* the frames above the lookahead's own go; the undo entries stay if an older frame can still backtrack */
      fprintf(o,
              "    {\n      StackElem *sp1, *sp_top = sp, *next_sp;\n      REExecStateEnum type;\n      for (;;) {\n        sp1 = sp; sp = bp;\n"
              "        rpc = sp[-3].ptr; cptr = sp[-2].ptr; type = sp[-1].bp.type;\n        bp = s->stack_buf + sp[-1].bp.val;\n        sp[-1].ptr = (void *)sp1;\n"
              "        if (type == RE_EXEC_STATE_RUN) { sp[-4].ptr = (uint8_t *)&rx_run_mark; sp -= 1; }\n        sp -= 3;\n"
              "        if (type == RE_EXEC_STATE_LOOKAHEAD) break;\n      }\n"
              "      if (sp != s->stack_buf) {\n        sp1 = sp;\n        while (sp1 < sp_top) {\n"
              "          if (sp1[0].ptr == (uint8_t *)&rx_run_mark) { next_sp = (void *)sp1[3].ptr; sp1 += 4; } else { next_sp = (void *)sp1[2].ptr; sp1 += 3; }\n"
              "          while (sp1 < next_sp) *sp++ = *sp1++;\n        }\n      }\n      goto *rpc;\n    }\n");
      break;
    case REOP_negative_lookahead_match:
      fprintf(o,
              "    for (;;) {\n      REExecStateEnum type;\n      while (sp > bp) { capture[sp[-2].val] = sp[-1].ptr; sp -= 2; }\n"
              "      cptr = sp[-2].ptr; type = sp[-1].bp.type;\n      bp = s->stack_buf + sp[-1].bp.val;\n      sp -= 3 + (type == RE_EXEC_STATE_RUN);\n"
              "      if (type == RE_EXEC_STATE_NEGATIVE_LOOKAHEAD) break;\n    }\n    goto no_match;\n");
      break;
    case REOP_back_reference: case REOP_back_reference_i: case REOP_backward_back_reference: case REOP_backward_back_reference_i: {
      /* the first group of the list that took part in the match */
      int i, nr = code[pc + 1], ci = op == REOP_back_reference_i || op == REOP_backward_back_reference_i;
      int back = op == REOP_backward_back_reference || op == REOP_backward_back_reference_i;
      const char *fold = ci ? " c1 = lre_canonicalize(c1, is_unicode); c2 = lre_canonicalize(c2, is_unicode);" : "";
      fprintf(o, "    do {\n      const uint8_t *q, *qs, *qe;\n      uint32_t c1, c2;\n");
      for (i = 0; i < nr; i++) {
        int v = code[pc + 2 + i];
        if (v >= x->ncap) { fprintf(o, "      goto no_match;\n"); break; }
        fprintf(o, "      qs = capture[%d]; qe = capture[%d];\n      if (qs && qe) {\n", 2 * v, 2 * v + 1);
        if (!back)
          fprintf(o, "        q = qs;\n        while (q < qe) {\n          if (cptr >= cbuf_end) goto no_match;\n          GET_CHAR(c1, q, qe, cbuf_type);\n"
                     "          GET_CHAR(c2, cptr, cbuf_end, cbuf_type);%s\n          if (c1 != c2) goto no_match;\n        }\n", fold);
        else
          fprintf(o, "        q = qe;\n        while (q > qs) {\n          if (cptr == s->cbuf) goto no_match;\n          GET_PREV_CHAR(c1, q, qs, cbuf_type);\n"
                     "          GET_PREV_CHAR(c2, cptr, s->cbuf, cbuf_type);%s\n          if (c1 != c2) goto no_match;\n        }\n", fold);
        fprintf(o, "        break;\n      }\n");
      }
      fprintf(o, "    } while (0);\n");
      break;
    }
    case REOP_line_start: case REOP_line_start_m:
      fprintf(o, "    if (cptr != s->cbuf) {\n");
      if (op == REOP_line_start) fprintf(o, "      goto no_match;\n");
      else fprintf(o, "      PEEK_PREV_CHAR(c, cptr, s->cbuf, cbuf_type);\n      if (!is_line_terminator(c)) goto no_match;\n");
      fprintf(o, "    }\n");
      break;
    case REOP_line_end: case REOP_line_end_m:
      fprintf(o, "    if (cptr != cbuf_end) {\n");
      if (op == REOP_line_end) fprintf(o, "      goto no_match;\n");
      else fprintf(o, "      PEEK_CHAR(c, cptr, cbuf_end, cbuf_type);\n      if (!is_line_terminator(c)) goto no_match;\n");
      fprintf(o, "    }\n");
      break;
    case REOP_goto: {
      int t = pc + 5 + (int32_t)get_u32(code + pc + 1);
      if (t <= pc) rx_poll(x);
      fprintf(o, "    goto L%d;\n", t);
      break;
    }
    case REOP_split_goto_first: case REOP_split_next_first: {
      int alen = rx_run_of(code, pc, &a, &e);
      int t = pc + 5 + (int32_t)get_u32(code + pc + 1);
      if (alen) { rx_run(x, a, alen, e); break; }
      if (op == REOP_split_next_first) { if (!rx_first_test(x, pc, pc + 5, t)) rx_push_split(x, t); }
      else if (pc == 0 && t == ent && rx_alt_test(x, t, pc + 5)) { rx_push_split(x, pc + 5); fprintf(o, "    goto L%d;\n", t); }   /* an attempt of the search */
      else { if (!rx_first_test(x, pc, t, pc + 5)) rx_push_split(x, pc + 5); fprintf(o, "    goto L%d;\n", t); }
      break;
    }
    case REOP_save_start: case REOP_save_end:
      idx = 2u * code[pc + 1] + (op == REOP_save_end);
      if ((int)code[pc + 1] >= x->ncap) return;
      fprintf(o, "    SAVE_CAPTURE(%u, (uint8_t *)cptr);\n", idx);
      break;
    case REOP_save_reset: {
      uint32_t v1 = code[pc + 1], v2 = code[pc + 2], v;
      fprintf(o, "    CHECK_STACK_SPACE(%u);\n", 2 * (v2 - v1 + 1));
      for (v = v1; v <= v2; v++) fprintf(o, "    SAVE_CAPTURE(%u, NULL); SAVE_CAPTURE(%u, NULL);\n", 2 * v, 2 * v + 1);
      break;
    }
    case REOP_set_i32:
      idx = 2u * x->ncap + code[pc + 1];
      fprintf(o, "    SAVE_CAPTURE_CHECK(%u, (void *)(uintptr_t)%uu);\n", idx, get_u32(code + pc + 2));
      break;
    case REOP_set_char_pos:
      idx = 2u * x->ncap + code[pc + 1];
      fprintf(o, "    SAVE_CAPTURE_CHECK(%u, (uint8_t *)cptr);\n", idx);
      break;
    case REOP_check_advance:
      idx = 2u * x->ncap + code[pc + 1];
      fprintf(o, "    if (capture[%u] == cptr) goto no_match;\n", idx);
      break;
    case REOP_loop: {
      int t = pc + 6 + (int32_t)get_u32(code + pc + 2);
      idx = 2u * x->ncap + code[pc + 1];
      fprintf(o, "    { uint32_t val2 = (uintptr_t)capture[%u] - 1;\n      SAVE_CAPTURE_CHECK(%u, (void *)(uintptr_t)val2);\n      if (val2 != 0) {\n", idx, idx);
      if (t <= pc) fprintf(o, "        if (lre_poll_timeout(s)) return LRE_RET_TIMEOUT;\n");
      fprintf(o, "        goto L%d;\n      } }\n", t);
      break;
    }
    case REOP_loop_split_goto_first: case REOP_loop_split_next_first:
    case REOP_loop_check_adv_split_goto_first: case REOP_loop_check_adv_split_next_first: {
      int next = pc + 10, t = next + (int32_t)get_u32(code + pc + 6);
      int adv = op == REOP_loop_check_adv_split_goto_first || op == REOP_loop_check_adv_split_next_first;
      int nextfirst = op == REOP_loop_split_next_first || op == REOP_loop_check_adv_split_next_first;
      uint32_t limit = get_u32(code + pc + 2);
      idx = 2u * x->ncap + code[pc + 1];
      fprintf(o, "    { uint32_t val2 = (uintptr_t)capture[%u] - 1;\n      SAVE_CAPTURE_CHECK(%u, (void *)(uintptr_t)val2);\n", idx, idx);
      fprintf(o, "      if (val2 > %uu) {\n", limit);
      if (t <= pc) fprintf(o, "        if (lre_poll_timeout(s)) return LRE_RET_TIMEOUT;\n");
      fprintf(o, "        goto L%d;\n      }\n", t);
      if (adv) fprintf(o, "      if (capture[%u] == cptr && val2 != %uu) goto no_match;\n", idx + 1, limit);
      fprintf(o, "      if (val2 != 0) {\n");
      x->nlabels++;
      if (nextfirst) { fprintf(o, "        RX_PUSH_SPLIT(&&L%d);\n      }\n", t); }
      else { fprintf(o, "        RX_PUSH_SPLIT(&&L%d);\n        goto L%d;\n      }\n", next, t); }
      fprintf(o, "    }\n");
      break;
    }
    case REOP_word_boundary: case REOP_word_boundary_i: case REOP_not_word_boundary: case REOP_not_word_boundary_i: {
      int ci = op == REOP_word_boundary_i || op == REOP_not_word_boundary_i;
      int isb = op == REOP_word_boundary || op == REOP_word_boundary_i;
      fprintf(o, "    { bool v1, v2;\n      if (cptr == s->cbuf) v1 = false; else { PEEK_PREV_CHAR(c, cptr, s->cbuf, cbuf_type); v1 = c < 256 ? (lre_is_word_byte(c) != 0) : %s; }\n",
              ci ? "(c == 0x017f || c == 0x212a)" : "false");
      fprintf(o, "      if (cptr >= cbuf_end) v2 = false; else { PEEK_CHAR(c, cptr, cbuf_end, cbuf_type); v2 = c < 256 ? (lre_is_word_byte(c) != 0) : %s; }\n",
              ci ? "(c == 0x017f || c == 0x212a)" : "false");
      fprintf(o, "      if (v1 ^ v2 ^ %d) goto no_match;\n    }\n", isb);
      break;
    }
    default: return;
    }
    pc += n;
  }
  /* the end of the code is reached only through a match opcode: nothing falls off it */
  /* Nothing pushes a resume point without a label address, so a function with none has an empty stack at no_match: the failure is final. clang rejects a computed goto in a function that never takes a label address. */
  if (x->nlabels == 0) {
    fprintf(o, "  no_match:\n  (void)rpc; (void)sp; (void)bp; (void)stack_end;\n  return 0;\n");
  } else {
    fprintf(o, "  no_match:\n  for (;;) {\n    REExecStateEnum type;\n    if (bp == s->stack_buf) return 0;\n");
    fprintf(o, "    while (sp > bp) { capture[sp[-2].val] = sp[-1].ptr; sp -= 2; }\n");
    fprintf(o, "    rpc = sp[-3].ptr; cptr = sp[-2].ptr; type = sp[-1].bp.type;\n");
    fprintf(o, "    if (type == RE_EXEC_STATE_RUN) {\n      PREV_CHAR(cptr, s->cbuf, cbuf_type);\n");
    fprintf(o, "      if (cptr > sp[-4].ptr) { sp[-2].ptr = (uint8_t *)cptr; } else { bp = s->stack_buf + sp[-1].bp.val; sp -= 4; }\n      break;\n    }\n");
    fprintf(o, "    bp = s->stack_buf + sp[-1].bp.val; sp -= 3;\n    if (type != RE_EXEC_STATE_LOOKAHEAD) break;\n  }\n");
    fprintf(o, "  if (lre_poll_timeout(s)) return LRE_RET_TIMEOUT;\n  goto *rpc;\n");
  }
  fprintf(o, "  /* (the class macros end here) */\n}\n");
  { int k; for (k = 0; k < x->ncls; k++) fprintf(o, "#undef RC%d\n", k); }
}

/* the preamble every generated file needs once: the interpreter's stack macros */
void rx_preamble(FILE *o)
{
  fputs(
    "#ifndef RX_PREAMBLE\n#define RX_PREAMBLE 1\n#include \"libregexp-exec.h\"\n"
    "#define CHECK_STACK_SPACE(n) if (unlikely((stack_end - sp) < (n))) { size_t saved_sp = sp - s->stack_buf; size_t saved_bp = bp - s->stack_buf; \\\n"
    "    if (lre_stack_realloc(s, sp - s->stack_buf + (n))) return LRE_RET_MEMORY_ERROR; stack_end = s->stack_buf + s->stack_size; \\\n"
    "    sp = s->stack_buf + saved_sp; bp = s->stack_buf + saved_bp; }\n"
    "#define SAVE_CAPTURE(idx, value) { CHECK_STACK_SPACE(2); sp[0].val = idx; sp[1].ptr = capture[idx]; sp += 2; capture[idx] = (value); }\n"
    "#define SAVE_CAPTURE_CHECK(idx, value) { StackElem *sp1 = sp; for (;;) { if (sp1 > bp) { if (sp1[-2].val == idx) break; sp1 -= 2; } else { \\\n"
    "      CHECK_STACK_SPACE(2); sp[0].val = idx; sp[1].ptr = capture[idx]; sp += 2; break; } } capture[idx] = (value); }\n"
    "#define RX_PUSH_SPLIT(lbl) { CHECK_STACK_SPACE(3); sp[0].ptr = (uint8_t *)(lbl); sp[1].ptr = (uint8_t *)cptr; sp[2].bp.val = bp - s->stack_buf; \\\n"
    "    sp[2].bp.type = RE_EXEC_STATE_SPLIT; sp += 3; bp = sp; }\n"
    "#define RX_PUSH_LOOK(lbl, type_) { CHECK_STACK_SPACE(3); sp[0].ptr = (uint8_t *)(lbl); sp[1].ptr = (uint8_t *)cptr; sp[2].bp.val = bp - s->stack_buf; \\\n"
    "    sp[2].bp.type = (type_); sp += 3; bp = sp; }\n"
    "static const uint8_t rx_run_mark __attribute__((unused));\n"
    "static inline __attribute__((unused)) int rx_range32(const uint32_t *t, int n, uint32_t c) {\n"
    "  int a = 0, b = n - 1; while (a <= b) { int m = (a + b) / 2; if (c < t[2 * m]) b = m - 1; else if (c > t[2 * m + 1]) a = m + 1; else return 1; } return 0; }\n"
    "#define RX_PUSH_RUN(lbl, end) { CHECK_STACK_SPACE(4); sp[0].ptr = (uint8_t *)cptr; sp[1].ptr = (uint8_t *)(lbl); sp[2].ptr = (uint8_t *)(end); \\\n"
    "    sp[3].bp.val = bp - s->stack_buf; sp[3].bp.type = RE_EXEC_STATE_RUN; sp += 4; bp = sp; }\n"
    "#endif\n", o);
}

int rx_emit(FILE *o, const char *name, const uint8_t *bc, size_t len, int want16, int *has16)
{
  RX x;
  int flags;
  memset(&x, 0, sizeof(x));
  if (len < RE_HEADER_LEN) return 0;
  x.len = (int)get_u32(bc + RE_HEADER_BYTECODE_LEN);
  if ((size_t)x.len > len - RE_HEADER_LEN) return 0;
  x.code = bc + RE_HEADER_LEN;
  x.ncap = bc[RE_HEADER_CAPTURE_COUNT];
  flags = lre_get_flags(bc);
  x.uni = (flags & (LRE_FLAG_UNICODE | LRE_FLAG_UNICODE_SETS)) != 0;
  x.name = name;
  x.o = o;
  if (!rx_prepass(&x)) { free(x.tgt); free(x.skip); return 0; }
  rx_preamble(o);
  x.w = 8; x.ncls = 0; x.nlabels = 0;
  rx_func(&x);
  *has16 = want16 && (!x.uni || getenv("QJS_AOT_NORXUNI16") == NULL);
  if (*has16) { x.w = 16; x.ncls = 0; x.nlabels = 0; rx_func(&x); }
  free(x.tgt); free(x.skip);
  return 1;
}
