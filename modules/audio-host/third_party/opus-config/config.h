/* third_party/opus-config/config.h: the build configuration of the vendored libopus
 * (third_party/opus, BSD-3): audio-host's own file (MIT). Fixed-point, plain C (no SIMD, no run-time CPU
 * detection: the console SDK's copy has no SIMD variants either), C99 variable-length arrays, no float API, no DNN
 * extras. SPDX-License-Identifier: MIT */
#ifndef AUDIOHOST_OPUS_FIXED_CONFIG_H
#define AUDIOHOST_OPUS_FIXED_CONFIG_H
#define OPUS_BUILD 1
#define FIXED_POINT 1
#define DISABLE_FLOAT_API 1
#define VAR_ARRAYS 1
#define HAVE_LRINT 1
#define HAVE_LRINTF 1
#define HAVE_STDINT_H 1
#define HAVE_STRING_H 1
#define HAVE_STDLIB_H 1
#define PACKAGE_VERSION "1.5.2-fixed"
#endif
