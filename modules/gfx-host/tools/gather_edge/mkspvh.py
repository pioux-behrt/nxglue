# gather_edge: a SPIR-V file as a C array (gather_edge_spv.h). SPDX-License-Identifier: MIT
import struct, sys
b = open(sys.argv[1], "rb").read()
w = struct.unpack("<%dI" % (len(b) // 4), b)
print("static const uint32_t gather_edge_spv[] = {" + ",".join("0x%08x" % x for x in w) + "};")
