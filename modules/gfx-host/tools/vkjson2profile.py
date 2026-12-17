#!/usr/bin/env python3
# Convert a device capture into a Khronos Profiles-layer JSON (VK_LAYER_KHRONOS_profiles) for the CI device
# (lavapipe masked to a real device, CONTRACTS §4). Inputs:
#   - Android `cmd gpu vkjson` output (vkjson: {"devices": [{"properties", "features", "core12", "formats", ...}]});
#   - `vulkaninfo --json` output, both the profiles-style file current vulkaninfo writes ("capabilities") and the
#     older devsim-style one ("VkPhysicalDeviceProperties" at the top).
# Output: extensions, core features (1.0, the 1.1 structs, 1.2, 1.3), the 1.0 limits and the formats. vkjson has no
# feature structs for most extensions (only VK_KHR_shader_float16_int8 and VK_KHR_variable_pointers), so a profile
# from it doesn't mask extension features; that is said in the profile's description.
#   tools/vkjson2profile.py [--vk-header /usr/include/vulkan/vulkan_core.h] --name VP_GFXHOST_<id> \
#       --label "<device, driver>" --source "<where the capture came from>" in.json out.json
# Device capabilities are not game data, so the output is committed (tests/profiles/). Profile exports from
# vulkan.gpuinfo.org are already in this format (with all extension feature structs): commit them as they are.
import argparse, json, re, sys

ap = argparse.ArgumentParser()
ap.add_argument("input"); ap.add_argument("output")
ap.add_argument("--name", required=True); ap.add_argument("--label", required=True)
ap.add_argument("--source", required=True); ap.add_argument("--date", default="2026-11-06")
ap.add_argument("--vk-header", default="/usr/include/vulkan/vulkan_core.h")
args = ap.parse_args()

hdr = open(args.vk_header).read()

def enum_values(enum):
    body = re.search(r'typedef enum ' + enum + r' \{(.*?)\} ' + enum + ';', hdr, re.S).group(1)
    out = {}
    for name, val in re.findall(r'^\s*(VK_\w+)\s*=\s*(-?0x[0-9A-Fa-f]+|-?\d+),', body, re.M):
        v = int(val, 0)
        if name.endswith("_MAX_ENUM"):
            continue
        vendor = re.search(r'_(KHR|EXT|IMG|ARM|QCOM|NV|AMD)$', name) is not None
        if v not in out or (out[v][1] and not vendor):      # prefer the core name over a vendor alias
            out[v] = (name, vendor)
    return {v: n for v, (n, _) in out.items()}

FORMATS = enum_values("VkFormat")
FMT_FEATURES = enum_values("VkFormatFeatureFlagBits")
SAMPLES = enum_values("VkSampleCountFlagBits")

def bits(v, table):
    v = int(v)
    return [table[1 << i] for i in range(32) if v >> i & 1 and (1 << i) in table]

FLOAT_LIMITS = {"maxSamplerLodBias", "maxSamplerAnisotropy", "minInterpolationOffset", "maxInterpolationOffset",
                "pointSizeRange", "lineWidthRange", "pointSizeGranularity", "lineWidthGranularity", "timestampPeriod",
                "viewportBoundsRange"}
SAMPLE_LIMITS = {"framebufferColorSampleCounts", "framebufferDepthSampleCounts", "framebufferStencilSampleCounts",
                 "framebufferNoAttachmentsSampleCounts", "sampledImageColorSampleCounts",
                 "sampledImageIntegerSampleCounts", "sampledImageDepthSampleCounts",
                 "sampledImageStencilSampleCounts", "storageImageSampleCounts"}

def num(x, as_float=False):
    if isinstance(x, list):
        return [num(e, as_float) for e in x]
    if isinstance(x, str):
        x = int(x, 0)
    return float(x) if as_float else int(x)

def limits_of(lim):
    out = {}
    for k, v in sorted(lim.items()):
        if k in SAMPLE_LIMITS:
            out[k] = bits(num(v), SAMPLES)
        elif isinstance(v, bool):
            out[k] = v
        else:
            out[k] = num(v, k in FLOAT_LIMITS)
    return out

def bools(d):
    return {k: bool(v) for k, v in sorted(d.items()) if not isinstance(v, (dict, list))}

def api_str(v):
    v = int(v)
    return f"{v >> 22 & 0x7f}.{v >> 12 & 0x3ff}.{v & 0xfff}"

def fmt_props(p):
    return {"VkFormatProperties": {k: bits(num(p.get(k, 0)), FMT_FEATURES)
                                   for k in ("linearTilingFeatures", "optimalTilingFeatures", "bufferFeatures")}}

src = json.load(open(args.input))
notes = []
if "devices" in src:                                   # Android vkjson
    dev = src["devices"][0]
    props = dev["properties"]
    exts = {e["extensionName"]: int(e["specVersion"]) for e in dev.get("extensions", [])}
    feats = {"VkPhysicalDeviceFeatures": bools(dev["features"])}
    for key, struct in (("16bitStorageFeatures", "VkPhysicalDevice16BitStorageFeatures"),
                        ("multiviewFeatures", "VkPhysicalDeviceMultiviewFeatures"),
                        ("variablePointerFeatures", "VkPhysicalDeviceVariablePointersFeatures"),
                        ("protectedMemoryFeatures", "VkPhysicalDeviceProtectedMemoryFeatures"),
                        ("samplerYcbcrConversionFeatures", "VkPhysicalDeviceSamplerYcbcrConversionFeatures"),
                        ("shaderDrawParameterFeatures", "VkPhysicalDeviceShaderDrawParametersFeatures")):
        if key in dev:
            feats[struct] = bools(dev[key])
    if "VK_KHR_shader_float16_int8" in dev:
        feats["VkPhysicalDeviceShaderFloat16Int8FeaturesKHR"] = bools(
            dev["VK_KHR_shader_float16_int8"]["shaderFloat16Int8FeaturesKHR"])
    for key, struct in (("core12", "VkPhysicalDeviceVulkan12Features"), ("core13", "VkPhysicalDeviceVulkan13Features")):
        if key in dev and "features" in dev[key]:
            feats[struct] = bools(dev[key]["features"])
    limits = limits_of(props["limits"])
    formats = {FORMATS[int(f)]: fmt_props(p) for f, p in dev.get("formats", [])
               if int(f) in FORMATS and any(num(p.get(k, 0)) for k in p)}
    unknown = [int(f) for f, _ in dev.get("formats", []) if int(f) not in FORMATS]
    if unknown:
        notes.append(f"{len(unknown)} formats unknown to the Vulkan header used were skipped")
    api, name = api_str(props["apiVersion"]), props["deviceName"]
    drv = dev.get("VK_KHR_driver_properties", {}).get("driverPropertiesKHR", {}).get("driverInfo", "")
    notes.append("from vkjson: extension feature structs are absent except VK_KHR_shader_float16_int8, so extension "
                 "features are not masked")
elif "capabilities" in src:                            # vulkaninfo --json, profiles style
    caps = next(iter(src["capabilities"].values()))
    exts = caps.get("extensions", {})
    feats = {k: v for k, v in caps.get("features", {}).items()
             if k in ("VkPhysicalDeviceFeatures", "VkPhysicalDeviceVulkan11Features",
                      "VkPhysicalDeviceVulkan12Features", "VkPhysicalDeviceVulkan13Features")}
    p = caps["properties"]["VkPhysicalDeviceProperties"]
    limits = p["limits"]
    formats = caps.get("formats", {})
    api, name, drv = (p["apiVersion"] if isinstance(p["apiVersion"], str) else api_str(p["apiVersion"]),
                      p["deviceName"], "")
elif "VkPhysicalDeviceProperties" in src:              # vulkaninfo --json, older devsim style
    p = src["VkPhysicalDeviceProperties"]
    exts = {e["extensionName"]: e["specVersion"] for e in src.get("ArrayOfVkExtensionProperties", [])}
    feats = {"VkPhysicalDeviceFeatures": bools(src.get("VkPhysicalDeviceFeatures", {}))}
    limits = limits_of(p["limits"])
    formats = {FORMATS[f["formatID"]]: fmt_props(f) for f in src.get("ArrayOfVkFormatProperties", [])
               if f["formatID"] in FORMATS}
    api, name, drv = api_str(p["apiVersion"]), p["deviceName"], ""
else:
    sys.exit("unknown input format")

desc = f"{name}, Vulkan {api}" + (f", driver {drv}" if drv else "") + f". Source: {args.source}."
if notes:
    desc += " Notes: " + "; ".join(notes) + "."
out = {
    "$schema": "https://schema.khronos.org/vulkan/profiles-0.8-latest.json#",
    "capabilities": {"device": {"extensions": dict(sorted(exts.items())), "features": feats,
                                "properties": {"VkPhysicalDeviceProperties": {"limits": limits}},
                                "formats": dict(sorted(formats.items()))}},
    "profiles": {args.name: {"version": 1, "api-version": api, "label": args.label, "description": desc,
                             "contributors": {}, "history": [{"revision": 1, "date": args.date,
                                                              "author": "gfx-host tools/vkjson2profile.py",
                                                              "comment": "generated from a device capture"}],
                             "capabilities": ["device"]}},
}
json.dump(out, open(args.output, "w"), indent=1, sort_keys=False)
open(args.output, "a").write("\n")
print(f"{args.output}: {name}, Vulkan {api}, {len(exts)} extensions, {len(formats)} formats", file=sys.stderr)
