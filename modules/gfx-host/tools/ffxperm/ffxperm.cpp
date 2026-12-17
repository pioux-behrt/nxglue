// ffxperm: gfx-host's offline FidelityFX permutation generator (FSR 3.1 upscaler S1, owner 11-29 fsr31-1129).
// Turns AMD FidelityFX SDK GLSL passes + a list of defines into `*_permutations.h` headers in the SDK's layout (a
// PermutationKey bitfield union, an IndirectionTable from key index to blob, a PermutationInfo table with the SPIR-V and
// its binding name / index / count / space tables), the headers the SDK's blob accessors include. It compiles only the
// permutations a spec file lists. Our own tool in place of the SDK's Windows FidelityFX_SC.exe; never run by make (the
// generated headers are committed; `make ffxperm-check` compares them with the MANIFEST this run writes through gen.sh).
// Compiler: glslang through the shaderc library (nxglue-deps); reflection: SPIRV-Reflect (vendored here, Apache-2.0).
//
// Usage: ffxperm <spec> <deps-out>   (paths in the spec are relative to the spec's directory)
// Spec lines (# comments):
//   root <dir>                       the SDK tree (the GLSL and its include dirs are relative to it)
//   out <dir>                        where the headers go
//   include <dir>                    an include dir (relative to root)
//   define NAME=VALUE                a define for every pass
//   option NAME v[,v]                a key bit (bit order = line order); the values compiled (0 and / or 1)
//   shader <glsl> <16bit|32bit> [NAME=v[,v] ...]   a pass and its variant (FFX_HALF 1 / 0; header suffix _16bit / none),
//                                    with per-pass option values in place of the global ones
//   stub <stem> <suffix>             an empty header (every key -> one empty blob) for a variant the runtime never asks
//                                    for (the accessor still names its tables): e.g. "stub ffx_fsr3upscaler_rcas_pass _wave64"
// Missing keys of a real header point at its last entry, an empty blob (size 0): the backend refuses an empty blob.
// SPDX-License-Identifier: MIT
#include <shaderc/shaderc.h>
#include "SPIRV-Reflect/spirv_reflect.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Opt { std::string name; std::vector<int> vals; };
struct Shader { std::string glsl; bool half; std::map<std::string, std::vector<int>> over; };
struct Stub { std::string stem, suffix; };
struct Spec {
    std::string dir, root, out;
    std::vector<std::string> incs, defs;
    std::vector<Opt> opts;
    std::vector<Shader> shaders;
    std::vector<Stub> stubs;
};

[[noreturn]] void die(const std::string &m) { fprintf(stderr, "ffxperm: %s\n", m.c_str()); exit(1); }

std::string read_file(const std::string &p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) die("cannot read " + p);
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

std::vector<int> parse_vals(const std::string &s) {
    std::vector<int> v;
    std::stringstream ss(s);
    std::string t;
    while (std::getline(ss, t, ',')) {
        if (t != "0" && t != "1") die("option value must be 0 or 1: " + s);
        v.push_back(t[0] - '0');
    }
    if (v.empty()) die("option without values");
    return v;
}

Spec parse_spec(const std::string &path) {
    Spec s;
    size_t sl = path.rfind('/');
    s.dir = sl == std::string::npos ? "." : path.substr(0, sl);
    std::stringstream in(read_file(path));
    std::string line;
    int ln = 0;
    while (std::getline(in, line)) {
        ln++;
        size_t h = line.find('#');
        if (h != std::string::npos) line.resize(h);
        std::stringstream ls(line);
        std::string k;
        if (!(ls >> k)) continue;
        std::vector<std::string> a;
        for (std::string t; ls >> t;) a.push_back(t);
        auto need = [&](size_t n) { if (a.size() < n) die("spec line " + std::to_string(ln) + ": " + k + " needs " + std::to_string(n) + " args"); };
        if (k == "root") need(1), s.root = s.dir + "/" + a[0];
        else if (k == "out") need(1), s.out = s.dir + "/" + a[0];
        else if (k == "include") need(1), s.incs.push_back(a[0]);
        else if (k == "define") need(1), s.defs.push_back(a[0]);
        else if (k == "option") need(2), s.opts.push_back({a[0], parse_vals(a[1])});
        else if (k == "shader") {
            need(2);
            if (a[1] != "16bit" && a[1] != "32bit") die("spec line " + std::to_string(ln) + ": variant must be 16bit or 32bit");
            Shader sh{a[0], a[1] == "16bit", {}};
            for (size_t i = 2; i < a.size(); i++) {
                size_t e = a[i].find('=');
                if (e == std::string::npos) die("spec line " + std::to_string(ln) + ": NAME=v expected: " + a[i]);
                sh.over[a[i].substr(0, e)] = parse_vals(a[i].substr(e + 1));
            }
            s.shaders.push_back(sh);
        } else if (k == "stub") need(2), s.stubs.push_back({a[0], a[1] == "-" ? "" : a[1]});
        else die("spec line " + std::to_string(ln) + ": unknown keyword " + k);
    }
    if (s.root.empty() || s.out.empty() || s.opts.empty()) die("spec needs root, out and at least one option");
    if (s.opts.size() > 16) die("too many options");
    for (auto &sh : s.shaders)
        for (auto &o : sh.over)
            if (std::none_of(s.opts.begin(), s.opts.end(), [&](const Opt &x) { return x.name == o.first; })) die("unknown option " + o.first);
    return s;
}

// ---- includes: resolved against the including file's dir, then the spec's include dirs; every file read is a dep
struct Inc { const Spec *s; std::set<std::string> deps; };
struct IncRes { shaderc_include_result r; std::string name, body; };

bool exists(const std::string &p) { std::ifstream f(p); return (bool)f; }

shaderc_include_result *inc_resolve(void *ud, const char *req, int type, const char *from, size_t) {
    Inc *ic = (Inc *)ud;
    auto *x = new IncRes();
    std::vector<std::string> cand;
    if (type == shaderc_include_type_relative) {
        std::string f = from;
        size_t sl = f.rfind('/');
        cand.push_back((sl == std::string::npos ? std::string(".") : f.substr(0, sl)) + "/" + req);
    }
    for (auto &d : ic->s->incs) cand.push_back(ic->s->root + "/" + d + "/" + req);
    for (auto &c : cand)
        if (exists(c)) { x->name = c, x->body = read_file(c); ic->deps.insert(c); break; }
    if (x->name.empty()) x->body = std::string("include not found: ") + req;
    x->r = {x->name.c_str(), x->name.size(), x->body.c_str(), x->body.size(), x};
    return &x->r;
}
void inc_release(void *, shaderc_include_result *r) { delete (IncRes *)r->user_data; }

struct Res { std::string name; uint32_t binding, count, set; };
struct Refl { std::vector<Res> cbv, srv_tex, uav_tex, srv_buf, uav_buf, samp, rt; };
struct Blob { std::vector<uint32_t> spv; Refl refl; std::set<uint32_t> caps; };

Refl reflect(const std::vector<uint32_t> &spv, const std::string &what) {
    SpvReflectShaderModule m;
    if (spvReflectCreateShaderModule(spv.size() * 4, spv.data(), &m) != SPV_REFLECT_RESULT_SUCCESS) die(what + ": SPIRV-Reflect failed");
    uint32_t n = 0;
    spvReflectEnumerateDescriptorBindings(&m, &n, nullptr);
    std::vector<SpvReflectDescriptorBinding *> b(n);
    spvReflectEnumerateDescriptorBindings(&m, &n, b.data());
    Refl r;
    for (auto *x : b) {
        // (the SDK matches resources by name: a uniform block by its instance name, as FidelityFX_SC reports it)
        if (!x->name || !*x->name) die(what + ": a binding without a name (set " + std::to_string(x->set) + " binding " + std::to_string(x->binding) + ")");
        Res e{x->name, x->binding, x->count, x->set};
        switch (x->descriptor_type) {
        case SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER: r.cbv.push_back(e); break;
        case SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE: r.srv_tex.push_back(e); break;
        case SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER: r.samp.push_back(e); break;
        case SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_IMAGE: r.uav_tex.push_back(e); break;
        case SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER: (x->resource_type == SPV_REFLECT_RESOURCE_FLAG_SRV ? r.srv_buf : r.uav_buf).push_back(e); break;
        case SPV_REFLECT_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR: r.rt.push_back(e); break;
        default: die(what + ": unsupported descriptor type " + std::to_string((int)x->descriptor_type) + " (" + x->name + ")");
        }
    }
    spvReflectDestroyShaderModule(&m);
    for (auto *v : {&r.cbv, &r.srv_tex, &r.uav_tex, &r.srv_buf, &r.uav_buf, &r.samp, &r.rt})
        std::sort(v->begin(), v->end(), [](const Res &a, const Res &c) { return a.set != c.set ? a.set < c.set : a.binding < c.binding; });
    return r;
}

std::set<uint32_t> capabilities(const std::vector<uint32_t> &spv) {
    std::set<uint32_t> c;
    for (size_t i = 5; i < spv.size();) {
        uint32_t wc = spv[i] >> 16, op = spv[i] & 0xffff;
        if (!wc) break;
        if (op == 17 && i + 1 < spv.size()) c.insert(spv[i + 1]);   // OpCapability
        i += wc;
    }
    return c;
}

uint64_t fnv64(const std::vector<uint32_t> &v) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t w : v)
        for (int k = 0; k < 4; k++) h = (h ^ ((w >> (8 * k)) & 0xff)) * 1099511628211ull;
    return h;
}

std::string stem_of(const std::string &glsl) {
    size_t sl = glsl.rfind('/');
    std::string b = sl == std::string::npos ? glsl : glsl.substr(sl + 1);
    size_t d = b.rfind('.');
    return d == std::string::npos ? b : b.substr(0, d);
}

const char *kFields =
    "    const uint32_t       blobSize;\n"
    "    const unsigned char* blobData;\n"
    "    const uint32_t  numConstantBuffers;\n    const char**    constantBufferNames;\n    const uint32_t* constantBufferBindings;\n    const uint32_t* constantBufferCounts;\n    const uint32_t* constantBufferSpaces;\n"
    "    const uint32_t  numSRVTextures;\n    const char**    srvTextureNames;\n    const uint32_t* srvTextureBindings;\n    const uint32_t* srvTextureCounts;\n    const uint32_t* srvTextureSpaces;\n"
    "    const uint32_t  numUAVTextures;\n    const char**    uavTextureNames;\n    const uint32_t* uavTextureBindings;\n    const uint32_t* uavTextureCounts;\n    const uint32_t* uavTextureSpaces;\n"
    "    const uint32_t  numSRVBuffers;\n    const char**    srvBufferNames;\n    const uint32_t* srvBufferBindings;\n    const uint32_t* srvBufferCounts;\n    const uint32_t* srvBufferSpaces;\n"
    "    const uint32_t  numUAVBuffers;\n    const char**    uavBufferNames;\n    const uint32_t* uavBufferBindings;\n    const uint32_t* uavBufferCounts;\n    const uint32_t* uavBufferSpaces;\n"
    "    const uint32_t  numSamplers;\n    const char**    samplerNames;\n    const uint32_t* samplerBindings;\n    const uint32_t* samplerCounts;\n    const uint32_t* samplerSpaces;\n"
    "    const uint32_t  numRTAccelerationStructures;\n    const char**    rtAccelerationStructureNames;\n    const uint32_t* rtAccelerationStructureBindings;\n    const uint32_t* rtAccelerationStructureCounts;\n    const uint32_t* rtAccelerationStructureSpaces;\n";

void key_union(std::ostream &o, const Spec &s, const std::string &stem) {
    std::string g = stem;
    std::transform(g.begin(), g.end(), g.begin(), ::toupper);
    o << "#ifndef " << g << "_PERMUTATION_KEY_DEFINED   // (one key type for a pass's variant headers)\n#define " << g << "_PERMUTATION_KEY_DEFINED\n";
    o << "typedef union " << stem << "_PermutationKey {\n    struct {\n";
    for (auto &op : s.opts) o << "        uint32_t " << op.name << " : 1;\n";
    o << "    };\n    uint32_t index;\n} " << stem << "_PermutationKey;\n#endif\n\n";
}

void info_struct(std::ostream &o, const std::string &nm) {
    o << "typedef struct " << nm << "_PermutationInfo {\n" << kFields << "} " << nm << "_PermutationInfo;\n\n";
}

void res_tables(std::ostream &o, const std::string &p, const char *kind, const std::vector<Res> &v) {
    if (v.empty()) return;
    o << "static const char* " << p << "_" << kind << "Names[] = {";
    for (auto &r : v) o << " \"" << r.name << "\",";
    o << " };\nstatic const uint32_t " << p << "_" << kind << "Bindings[] = {";
    for (auto &r : v) o << " " << r.binding << ",";
    o << " };\nstatic const uint32_t " << p << "_" << kind << "Counts[] = {";
    for (auto &r : v) o << " " << r.count << ",";
    o << " };\nstatic const uint32_t " << p << "_" << kind << "Spaces[] = {";
    for (auto &r : v) o << " " << r.set << ",";
    o << " };\n";
}

void res_ref(std::ostream &o, const std::string &p, const char *kind, const std::vector<Res> &v) {
    if (v.empty()) { o << " 0, nullptr, nullptr, nullptr, nullptr,"; return; }
    o << " " << v.size() << ", " << p << "_" << kind << "Names, " << p << "_" << kind << "Bindings, " << p << "_" << kind << "Counts, " << p << "_" << kind << "Spaces,";
}

void write_if_changed(const std::string &path, const std::string &body) {
    std::ifstream f(path, std::ios::binary);
    if (f) { std::stringstream s; s << f.rdbuf(); if (s.str() == body) return; }
    std::ofstream o(path, std::ios::binary);
    if (!o) die("cannot write " + path);
    o << body;
}

}   // namespace

int main(int argc, char **argv) {
    if (argc != 3) die("usage: ffxperm <spec> <deps-out>");
    Spec s = parse_spec(argv[1]);
    // (the spec by its name in tools/ffxperm only: no build path in a committed header)
    std::string spec_name = argv[1];
    if (size_t sl = spec_name.rfind('/'); sl != std::string::npos) spec_name = spec_name.substr(sl + 1);
    spec_name = "tools/ffxperm/" + spec_name;
    Inc ic{&s, {}};
    std::set<uint32_t> all_caps;
    std::vector<std::string> written;
    shaderc_compiler_t cc = shaderc_compiler_initialize();
    unsigned nkeys = 1u << s.opts.size();

    for (auto &sh : s.shaders) {
        std::string src_path = s.root + "/" + sh.glsl, src = read_file(src_path);
        ic.deps.insert(src_path);
        std::string stem = stem_of(sh.glsl), suffix = sh.half ? "_16bit" : "", nm = stem + suffix;
        // every key the spec asks for: the cartesian product of the option values
        std::vector<std::vector<int>> vals;
        for (auto &op : s.opts) vals.push_back(sh.over.count(op.name) ? sh.over[op.name] : op.vals);
        std::vector<unsigned> keys{0};
        for (size_t i = 0; i < vals.size(); i++) {
            std::vector<unsigned> nk;
            for (unsigned k : keys) for (int v : vals[i]) nk.push_back(k | ((unsigned)v << i));
            keys = nk;
        }
        std::vector<Blob> blobs;
        std::map<uint64_t, int> by_hash;
        std::vector<int> table(nkeys, -1);
        for (unsigned key : keys) {
            shaderc_compile_options_t co = shaderc_compile_options_initialize();
            shaderc_compile_options_set_source_language(co, shaderc_source_language_glsl);
            shaderc_compile_options_set_target_env(co, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
            shaderc_compile_options_set_optimization_level(co, shaderc_optimization_level_zero);
            shaderc_compile_options_set_include_callbacks(co, inc_resolve, inc_release, &ic);
            auto def = [&](const std::string &d) {
                size_t e = d.find('=');
                std::string n = d.substr(0, e), v = e == std::string::npos ? "1" : d.substr(e + 1);
                shaderc_compile_options_add_macro_definition(co, n.data(), n.size(), v.data(), v.size());
            };
            for (auto &d : s.defs) def(d);
            def(std::string("FFX_HALF=") + (sh.half ? "1" : "0"));
            for (size_t i = 0; i < s.opts.size(); i++) def(s.opts[i].name + "=" + std::to_string((key >> i) & 1));
            shaderc_compilation_result_t r = shaderc_compile_into_spv(cc, src.data(), src.size(), shaderc_compute_shader, src_path.c_str(), "main", co);
            std::string what = nm + " key " + std::to_string(key);
            if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success)
                die(what + ": " + shaderc_result_get_error_message(r));
            size_t len = shaderc_result_get_length(r);
            std::vector<uint32_t> spv(len / 4);
            memcpy(spv.data(), shaderc_result_get_bytes(r), len);
            shaderc_result_release(r);
            shaderc_compile_options_release(co);
            uint64_t h = fnv64(spv);
            auto it = by_hash.find(h);
            if (it != by_hash.end() && blobs[it->second].spv == spv) { table[key] = it->second; continue; }
            Blob b{spv, reflect(spv, what), capabilities(spv)};
            all_caps.insert(b.caps.begin(), b.caps.end());
            by_hash[h] = (int)blobs.size();
            table[key] = (int)blobs.size();
            blobs.push_back(std::move(b));
        }
        std::ostringstream o;
        o << "// " << nm << "_permutations.h: generated by gfx-host tools/ffxperm from " << sh.glsl << " (spec "
          << spec_name << "); do not edit.\n// " << keys.size() << " keys compiled, " << blobs.size()
          << " distinct SPIR-V blobs; other keys -> the last entry (an empty blob). FFX_HALF=" << (sh.half ? 1 : 0) << ".\n";
        o << "#pragma once\n#include <stdint.h>\n\n";
        key_union(o, s, stem);
        info_struct(o, nm);
        for (size_t i = 0; i < blobs.size(); i++) {
            std::string p = "g_" + nm + "_" + std::to_string(i);
            const Refl &r = blobs[i].refl;
            res_tables(o, p, "CBVResource", r.cbv);
            res_tables(o, p, "TextureSRVResource", r.srv_tex);
            res_tables(o, p, "TextureUAVResource", r.uav_tex);
            res_tables(o, p, "BufferSRVResource", r.srv_buf);
            res_tables(o, p, "BufferUAVResource", r.uav_buf);
            res_tables(o, p, "SamplerResource", r.samp);
            res_tables(o, p, "RTAccelerationStructureResource", r.rt);
            o << "alignas(4) static const uint32_t " << p << "_data[" << blobs[i].spv.size() << "] = {";
            for (size_t w = 0; w < blobs[i].spv.size(); w++) {
                if (w % 12 == 0) o << "\n   ";
                char t[16];
                snprintf(t, sizeof t, " 0x%08x,", blobs[i].spv[w]);
                o << t;
            }
            o << "\n};\n\n";
        }
        o << "static const int32_t g_" << nm << "_IndirectionTable[] = {";
        for (unsigned k = 0; k < nkeys; k++) o << (k % 16 == 0 ? "\n   " : "") << " " << (table[k] < 0 ? (int)blobs.size() : table[k]) << ",";
        o << "\n};\n\nstatic const " << nm << "_PermutationInfo g_" << nm << "_PermutationInfo[] = {\n";
        for (size_t i = 0; i < blobs.size(); i++) {
            std::string p = "g_" + nm + "_" + std::to_string(i);
            const Refl &r = blobs[i].refl;
            o << "    { " << blobs[i].spv.size() * 4 << ", (const unsigned char*)" << p << "_data,";
            res_ref(o, p, "CBVResource", r.cbv);
            res_ref(o, p, "TextureSRVResource", r.srv_tex);
            res_ref(o, p, "TextureUAVResource", r.uav_tex);
            res_ref(o, p, "BufferSRVResource", r.srv_buf);
            res_ref(o, p, "BufferUAVResource", r.uav_buf);
            res_ref(o, p, "SamplerResource", r.samp);
            res_ref(o, p, "RTAccelerationStructureResource", r.rt);
            o << " },\n";
        }
        o << "    { 0, nullptr },   // (keys not generated)\n};\n";
        std::string out = s.out + "/" + nm + "_permutations.h";
        write_if_changed(out, o.str());
        written.push_back(out);
        printf("ffxperm: %s: %zu keys, %zu blobs\n", nm.c_str(), keys.size(), blobs.size());
    }
    for (auto &st : s.stubs) {
        std::string nm = st.stem + st.suffix;
        std::ostringstream o;
        o << "// " << nm << "_permutations.h: generated by gfx-host tools/ffxperm (spec " << spec_name
          << "); do not edit.\n// A stub: gfx-host never asks for this variant; every key -> one empty blob.\n#pragma once\n#include <stdint.h>\n\n";
        key_union(o, s, st.stem);
        info_struct(o, nm);
        o << "static const int32_t g_" << nm << "_IndirectionTable[" << nkeys << "] = {0};\n";
        o << "static const " << nm << "_PermutationInfo g_" << nm << "_PermutationInfo[] = {\n    { 0, nullptr },\n};\n";
        std::string out = s.out + "/" + nm + "_permutations.h";
        write_if_changed(out, o.str());
        written.push_back(out);
    }
    // the SPIR-V capabilities of every generated blob: the backend's device probe checks them (upscaler_fsr3.cpp)
    {
        std::ostringstream o;
        o << "// ffxperm_caps.h: generated by gfx-host tools/ffxperm (spec " << spec_name << "); do not edit.\n"
          << "// The SPIR-V capabilities (OpCapability operands) any generated blob declares, sorted.\n#pragma once\n"
          << "#define GFXHOST_FFXPERM_CAPS {";
        for (uint32_t c : all_caps) o << " " << c << ",";
        o << " }\n";
        std::string out = s.out + "/ffxperm_caps.h";
        write_if_changed(out, o.str());
        written.push_back(out);
    }
    shaderc_compiler_release(cc);
    std::ofstream d(argv[2]);
    for (auto &p : ic.deps) d << "in " << p << "\n";
    for (auto &p : written) d << "out " << p << "\n";
    return 0;
}
