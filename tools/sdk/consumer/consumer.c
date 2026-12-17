// tools/sdk/consumer/consumer.c: the SDK bundle's smoke consumer (make test-sdk). SPDX-License-Identifier: MIT
// Includes every part's main header through the bundle's -I list and links gfx-host's version entry through
// NXGLUE_LIBS: a bundle whose headers or archives do not resolve on their own fails here.
#include <stdio.h>
#include <string.h>
#include "nxglue.h"
#include "nxglue_rt.h"
#include "gfxhost_next.h"  // (the stage-B header: gfxhost_version_string; a TU includes one of gfxhost.h / gfxhost_next.h)
#include "syshost.h"
#include "audiohost.h"
#include "inputhost.h"
#include "config.h"

int main(int argc, char **argv) {
    const char *v = gfxhost_version_string();
    printf("consumer: sdk %s gfx-host %s NXGLUE_ABI %d\n", NXGLUE_SDK_VERSION, v, (int)NXGLUE_ABI);
    // gfx-host's build id names the monorepo commit the bundle was built from
    return (argc > 1 && !strstr(v, argv[1])) ? 1 : 0;
}
