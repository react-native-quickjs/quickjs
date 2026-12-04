/*
 * Differential corpus: switch over many symbol cases compiled to a table.
 *
 * A duplicate case (DUP is S5) must keep the first match; a case read from a
 * variable that changes later (L0) must use its current value.
 */
const S0 = Symbol("S0");
const S1 = Symbol("S1");
const S2 = Symbol("S2");
const S3 = Symbol("S3");
const S4 = Symbol("S4");
const S5 = Symbol("S5");
const S6 = Symbol("S6");
const S7 = Symbol("S7");
const S8 = Symbol("S8");
const S9 = Symbol("S9");
const S10 = Symbol("S10");
const S11 = Symbol("S11");
const S12 = Symbol("S12");
const S13 = Symbol("S13");
const S14 = Symbol("S14");
const S15 = Symbol("S15");
const S16 = Symbol("S16");
const S17 = Symbol("S17");
const S18 = Symbol("S18");
const S19 = Symbol("S19");
const S20 = Symbol("S20");
const S21 = Symbol("S21");
const S22 = Symbol("S22");
const S23 = Symbol("S23");
const S24 = Symbol("S24");
const S25 = Symbol("S25");
const S26 = Symbol("S26");
const S27 = Symbol("S27");
const S28 = Symbol("S28");
const S29 = Symbol("S29");
const S30 = Symbol("S30");
const S31 = Symbol("S31");
const S32 = Symbol("S32");
const S33 = Symbol("S33");
const S34 = Symbol("S34");
const S35 = Symbol("S35");
const S36 = Symbol("S36");
const S37 = Symbol("S37");
const S38 = Symbol("S38");
const S39 = Symbol("S39");
const DUP = S5;
let L0 = Symbol("L0"), L1 = Symbol("L1");
function f(x) {
  switch (x) {
  case S0: return 0;
  case S1: return 1;
  case S2: return 2;
  case S3: return 3;
  case S4: return 4;
  case S5: return 5;
  case S6: return 6;
  case S7: return 7;
  case S8: return 8;
  case S9: return 9;
  case S10: return 10;
  case S11: return 11;
  case S12: return 12;
  case S13: return 13;
  case S14: return 14;
  case S15: return 15;
  case S16: return 16;
  case S17: return 17;
  case S18: return 18;
  case S19: return 19;
  case DUP: return 999;
  case S20: return 20;
  case S21: return 21;
  case S22: return 22;
  case S23: return 23;
  case S24: return 24;
  case S25: return 25;
  case S26: return 26;
  case S27: return 27;
  case S28: return 28;
  case S29: return 29;
  case S30: return 30;
  case S31: return 31;
  case S32: return 32;
  case S33: return 33;
  case S34: return 34;
  case S35: return 35;
  case S36: return 36;
  case S37: return 37;
  case S38: return 38;
  case S39: return 39;
  default: return -1;
  }
}
function g(x) { switch (x) { case L0: return 1; case L1: return 2; case S1: return 3; case S2: return 4; case S3: return 5; case S4: return 6; case S6: return 7; case S7: return 8; case S8: return 9; default: return 0; } }
var all = [S0,S1,S2,S3,S4,S5,S6,S7,S8,S9,S10,S11,S12,S13,S14,S15,S16,S17,S18,S19,S20,S21,S22,S23,S24,S25,S26,S27,S28,S29,S30,S31,S32,S33,S34,S35,S36,S37,S38,S39, 7, "S1", undefined, null, {}, L0, L1];
var acc = 0; for (var r = 0; r < 3000; r++) for (var i = 0; i < all.length; i++) acc += f(all[i]) * (i + 1) + g(all[i]);
print(acc);
L0 = S7; var acc2 = 0; for (var i = 0; i < all.length; i++) acc2 += g(all[i]) * (i+1); print(acc2);
