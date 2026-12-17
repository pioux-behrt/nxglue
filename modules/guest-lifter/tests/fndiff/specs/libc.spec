# family libc: lifted-function differentials (lifter correctness, arms x86 / a64 against native) on the C library
# functions the SDK module exports: block copies and scans (SIMD loads/stores, misaligned pointers, length edges) and
# single-precision maths (FP: NaN, inf, denormal, signed zero, large arguments). research diffharness-20261201.
fn memcpy ret=ptr args=out:600,buf:600,size:1 must=self
fn memset ret=ptr args=out:600,i32,size:0 must=self
fn strlen ret=u64 args=strz:300 must=self
fn sinf ret=f32 args=f32 must=self
fn cosf ret=f32 args=f32
fn atan2f ret=f32 args=f32,f32
fn powf ret=f32 args=f32,f32
fn expf ret=f32 args=f32
fn logf ret=f32 args=f32
fn fmodf ret=f32 args=f32,f32
fn sqrtf ret=f32 args=f32
