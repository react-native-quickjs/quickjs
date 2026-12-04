/*
 * Environment reads for the generator. The generator's switches are read where they apply, often once per
 * instruction or site, and a large program asks millions of times; getenv walks the whole environment each time.
 * qjsaot_getenv answers from a cache of the names already asked about, so a lookup is a hash probe.
 * The generator changes its environment in one place (setenv at option parsing); qjsaot_setenv drops the cache.
 */
#ifndef QJSAOT_GENV_H
#define QJSAOT_GENV_H

#include <stdlib.h>

char *qjsaot_getenv(const char *name);
int qjsaot_setenv(const char *name, const char *value, int overwrite);
#define getenv(name) qjsaot_getenv(name)
#define setenv(name, value, overwrite) qjsaot_setenv(name, value, overwrite)

#endif
