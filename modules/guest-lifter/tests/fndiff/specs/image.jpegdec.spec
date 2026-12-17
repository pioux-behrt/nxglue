# family image.jpegdec: sys-host src/sdk/image_jpeg.c (tier L2, layout variant jd1) against the module's own nn::image JpegDecoder::Decode
# (IJG libjpeg 8c in the SDK). The decoder object, the stream (our own writer, tools/sdkbind/sb_jpegw.h), the output and the
# work buffer come from the jdec generator (fndiff.h); the work buffer is scratch (libjpeg's private state, not compared).
fn _ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m ret=i32 args=jdec,jout,jlen,jal,jwork,jwsz
# libjpeg's modules are reached through method pointers (constants in the lifted code, not calls) and its error hook
# (nn::image::detail::HandleLibjpegError, which longjmps) through the error manager: keep all of nn::image::detail
# plus the decoder in the closure.
keep span=_ZN2nn5image6detail
keep span=_ZN2nn5image11JpegDecoder
