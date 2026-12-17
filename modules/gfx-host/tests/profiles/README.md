# Device profiles for the CI device

Khronos Profiles-layer files (`VK_LAYER_KHRONOS_profiles`) that mask lavapipe down to one of our real devices,
after intersecting with lavapipe's own capture (below)
(CONTRACTS §4). They hold device capabilities only (extensions, core features, 1.0 limits, formats), not game
data. Made with `tools/vkjson2profile.py` from Android `cmd gpu vkjson` or `vulkaninfo --json` captures kept
outside the repository. **Profile exports from vulkan.gpuinfo.org** are already in the Profiles format (schema
profiles-0.8, with full extension feature structs) and are committed as they are, renamed, without conversion.

| File | Device | Vulkan / driver | Device-policy row | Source |
|---|---|---|---|---|
| `rgvitapro-libmali-g52.json` | Anbernic RG Vita Pro: RK3576, Mali-G52 (Bifrost) | 1.3.283, Arm g25p0 | `GFXHOST_DEVCLASS_LIBMALI` | `cmd gpu vkjson`, 2026-11-06 (`vkprofile-adb.sh`) |
| `rg476h-libmali-g57.json` | Anbernic RG476H: Unisoc T820, Mali-G57 | 1.3.225, Arm | `GFXHOST_DEVCLASS_LIBMALI` | `cmd gpu vkjson`, 2026-11-05 |
| `rg477m-libmali-g615.json` | Anbernic RG477M: Dimensity 8300, Mali-G615 MC6 | 1.3.247, Arm | `GFXHOST_DEVCLASS_LIBMALI` | `cmd gpu vkjson`, 2026-11-05 |
| `odin2p-adreno740.json` | AYN Odin 2 Portal: Snapdragon 8 Gen 2, Adreno 740 | 1.3.128, Qualcomm | `GFXHOST_DEVCLASS_QCOM` | `cmd gpu vkjson`, 2026-11-05 |
| `rp4pro-libmali-g77.json` | Retroid Pocket 4 Pro: Dimensity 1100, Mali-G77 (GPU per the SoC; the export drops deviceName, vendor Arm) | 1.3.303, Arm, reported 54.1.0 (Android 13) | `GFXHOST_DEVCLASS_LIBMALI` | vulkan.gpuinfo.org profile export, used as is; original name `vp_gpuinfo_moorechip_retroid_pocket_4_pro_54_1_0_android_13_0.json` |
| `steamdeck-radv-vangogh.json` | Steam Deck: AMD Van Gogh (Custom GPU 0932), RADV | 1.4.354, Mesa 26.2.6 (CachyOS) | `GFXHOST_DEVCLASS_DESKTOP` | vulkan.gpuinfo.org profile export, used as is; original name `vp_gpuinfo_amd_custom_gpu_0932__radv_vangogh__26_2_6_cachyos_unknown.json` |
| `xiaomi-m332bf-adreno830.json` | Xiaomi M332BF: Snapdragon 8 Elite, Adreno 830 (stand-in for the AYN Odin 3, same GPU) | 1.3.284, Qualcomm 512.800.75 (Android 17) | `GFXHOST_DEVCLASS_QCOM` | vulkan.gpuinfo.org profile export, used as is; original name `vp_gpuinfo_xiaomi_m332bf_512_800_75_android_17_0.json`; GPU name read from the gpuinfo report page (the export drops deviceName) |
| `rk3588-libmali-g610.json` | Radxa Rock 5B: RK3588, Mali-G610 MC4, libmali g29p1 | 1.4.305, Arm 29.1.0 (ROCKNIX fork image, kernel 6.1.75 kbase) | `GFXHOST_DEVCLASS_LIBMALI` | `vulkaninfo -j` on the board, 2026-11-06 |
| `rk3588-panvk-g610.json` | Radxa Rock 5B: RK3588, Mali-G610 MC4, PanVK | 1.4.354, Mesa 26.2.4 (Batocera 44-dev system driver) | `GFXHOST_DEVCLASS_PANVK` | `vulkaninfo -j` on the board, 2026-11-06 |
| `rk3588-panvk-g610-mesamain.json` | the same, PanVK from Mesa main (70227af06, the bench build) | 1.4.367, Mesa 26.99.99 | `GFXHOST_DEVCLASS_PANVK` | `vulkaninfo -j` on the board, 2026-11-06; for comparing PanVK releases, not a separate device class |
| `qcs6490-turnip-a643.json` | Radxa Dragon Q6A: QCS6490, Adreno 643, Turnip | 1.3.348, Mesa 26.1.3 | `GFXHOST_DEVCLASS_TURNIP` | `vulkaninfo -j` on the board, 2026-11-06 |
| `lavapipe-host.json` | **the CI host**, not a target device: lavapipe (llvmpipe, 256 bits) | 1.4.318, Mesa 25.2.8, LLVM 20.1.2, Ubuntu 24.04 | none | `vulkaninfo -j` (Vulkan-Tools `vulkan-sdk-1.4.363.0`, built from source), 2026-11-06 |

## How CI uses them: intersect, then layer

The Profiles layer reports the profile's capabilities even where the real driver lacks them; it has no mode that
only hides. Loading `rk3588-panvk-g610.json` directly made lavapipe claim ASTC, `VK_EXT_map_memory_placed` and 186
extensions (it has 164), so tests would take paths lavapipe can't run. CI therefore never loads these files
directly:

1. `make profiles-ci` runs `tools/profile_intersect.py <device> lavapipe-host.json` for every file here except
   `lavapipe-host.json`, writing `build/profiles-ci/<name>.json`. That file has only what both support: the
   extensions in both, features ANDed, format features ANDed per format and tiling, each limit at the more
   restrictive value (vk.xml `limittype`), the host's queue families, and the lower API version.
2. Tests load the intersected file with the layer (CONTRACTS §4 has the environment).
3. `make profiles-check` proves it on lavapipe with `tools/profile_probe`: the extension count is ≤ the host's,
   BC / ETC2 / ASTC equal device AND host, and `maxImageDimension2D` / `maxPushConstantsSize` are ≤ both.

When lavapipe on the CI box changes (a Mesa or LLVM update), recapture `lavapipe-host.json` with `vulkaninfo -j`.

**Limits of these profiles.**
- vkjson has no feature structs for most extensions (it has `VK_KHR_shader_float16_int8` and
  `VK_KHR_variable_pointers` only), so the Android profiles don't mask extension features. Each profile's
  description says so. The gpuinfo exports (Steam Deck, Retroid Pocket 4 Pro, Xiaomi Adreno 830) and the `vulkaninfo -j` board captures have them all. The gpuinfo exports drop deviceName and deviceID; the device is recorded here instead.
- Masking only removes what lavapipe has. A test that needs a feature lavapipe lacks, or dma-buf, udmabuf or host
  import (lavapipe imports none of them), is tagged `hw` and runs on the boards instead (CONTRACTS §4).
