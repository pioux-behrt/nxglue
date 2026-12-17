# family util: sys-host src/sdk/util.c (tier L0) against the module's own nn::util code (research diffharness-20261201)
# fn <SDK export name> ret=<type> args=<generators> [must=self|<export>,...]   (fndiff.h lists the generators)
fn _ZN2nn4util11ReferSymbolEPKv ret=void args=buf:16
fn _ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc ret=i32 args=out:4,u8q must=self
fn _ZN2nn4util30PickOutCharacterFromUtf8StringEPcPPKc ret=i32 args=out:4,ppu8q must=self
fn _ZN2nn4util30ConvertStringUtf8ToUtf16NativeEPtiPKci ret=i32 args=out:512,cap:0:2,u8s:160,len:2 must=self
fn _ZN2nn4util30ConvertStringUtf16NativeToUtf8EPciPKti ret=i32 args=out:512,cap:0:1,u16s:96,len:2 must=self
fn _ZN2nn4util16BinaryFileHeader12SetRelocatedEb ret=void args=bfh,bool
fn _ZN2nn4util16BinaryFileHeader13GetFirstBlockEv ret=ptr args=bfh
fn _ZN2nn4util16BinaryFileHeader18GetRelocationTableEv ret=ptr args=bfh
fn _ZN2nn4util15RelocationTable8RelocateEv ret=void args=rlt
fn _ZN2nn4util15RelocationTable10UnrelocateEv ret=void args=rlt
