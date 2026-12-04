/*
 * The cache behind qjsaot_getenv (genv.h): names already asked about, with what getenv answered. This file
 * calls the C library directly.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GENV_CAP 4096 /* slots; the generator reads a few hundred distinct names */

typedef struct GenvSlot {
  char *name; /* NULL: empty */
  char *value;
} GenvSlot;

static GenvSlot g_genv[GENV_CAP];
static int g_genv_n;

static unsigned genv_hash(const char *s) {
  uint32_t h = 2166136261u;
  for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
  return h;
}

static void genv_clear(void) {
  int i;
  for (i = 0; i < GENV_CAP; i++) {
    free(g_genv[i].name);
    g_genv[i].name = NULL;
    g_genv[i].value = NULL;
  }
  g_genv_n = 0;
}

char *qjsaot_getenv(const char *name) {
  unsigned h;
  char *v;
  if (name == NULL) return NULL;
  for (h = genv_hash(name) & (GENV_CAP - 1); g_genv[h].name != NULL; h = (h + 1) & (GENV_CAP - 1))
    if (strcmp(g_genv[h].name, name) == 0) return g_genv[h].value;
  v = getenv(name);
  if (g_genv_n < GENV_CAP / 2) {
    char *k = strdup(name);
    if (k != NULL) {
      g_genv[h].name = k;
      g_genv[h].value = v;
      g_genv_n++;
    }
  }
  return v;
}

int qjsaot_setenv(const char *name, const char *value, int overwrite) {
  int r = setenv(name, value, overwrite);
  genv_clear();
  return r;
}
