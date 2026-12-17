// tests/sampler stand-in for a port's rt.h (LOG only). SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)
