// tests/golden/synth.h. SPDX-License-Identifier: MIT
#pragma once
// corrupt != 0: the last IEcho reply byte 0 is flipped (the replay must report it)
int synth_write(const char *path, int corrupt);
