// a back-end file that reaches for the public, Horizon-facing header (seam-check must refuse it)
#include "public_api.h"
int f(void);
int f(void) { return 0; }
