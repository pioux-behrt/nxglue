// tests/sdk/sdk_dump.c: the SDK rows as TSV (mangled, sig, family, tier) for tests/sdk/sdk_lint.sh. SPDX-License-Identifier: MIT
#include <stdio.h>
#include "audiohost_sdk.h"
int main(void) {
    uint32_t n = 0;
    const NxSdkRow *r = audiohost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) printf("%s\t%s\t%s\t%u\n", r[i].mangled, r[i].sig, r[i].family, r[i].tier);
    return 0;
}
