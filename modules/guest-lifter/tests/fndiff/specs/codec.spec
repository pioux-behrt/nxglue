# family codec: audio-host src/sdk/codec.c (codec.packet L0, codec.opus L1) against the module's own nn::codec code
# fn <SDK export name> ret=<type> args=<generators> (fndiff.h, fd_osk.h). The decoder rows read and write only the
# OpusDecoderType fields (+0x00..+0x20); thr plants the calling thread in case the SDK takes its lock.
# Not here yet (uncovered, never a pass): InitializeOpusDecoder and DecodeOpusInterleaved need the host Opus decoder
# linked into the row arm and the work buffer as scratch (the SDK keeps libopus state there, the row on the host).
fn _ZN2nn5codec17GetOpusPacketSizeEPKhm ret=u64 args=opkt:64,size:0
fn _ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE ret=i32 args=thr,buf:40
fn _ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE ret=i32 args=thr,buf:40
fn _ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE ret=void args=thr,buf:40
fn _ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE ret=void args=thr,buf:40
