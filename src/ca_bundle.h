#ifndef CA_BUNDLE_H
#define CA_BUNDLE_H

#include <stddef.h>

/* One PEM certificate per entry. */
extern const char *const ca_bundle[];
extern const size_t ca_bundle_count;

#endif
