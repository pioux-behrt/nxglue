# gfx-host on Windows (test notes)

Windows 10/11 x64 is the v0.3.0 target (zig, the same toolchain as Linux: `NXGLUE_ZTARGET=x86_64-windows-gnu`; a port links `libgfxhost.a`
like on Linux). This page holds the pinned test tools. Nothing here is committed output: install under
`C:\gfxhost` (or any folder outside the checkout).

## GPU choice

`NXGLUE_GPU` (docs/SETTINGS.md) picks the Vulkan device: an index (`=0`), a case-insensitive name substring
(`=2060`, `=intel`, `=radeon`) or `=discrete` / `=integrated`. Default: a discrete GPU before an integrated one.
The log names every device (`[vk] gpu <i>: <name>, <type>, vendor, driver`) and the choice
(`[vk] chosen gpu <i>: <name> (<reason>)`). Desktops with an iGPU enabled in the BIOS list it first.

## Vulkan validation layers (pinned)

| item | value |
|---|---|
| package | LunarG Vulkan SDK for Windows 1.4.363.0 (2026-09-27) |
| URL | https://sdk.lunarg.com/sdk/download/1.4.363.0/windows/vulkansdk-windows-X64-1.4.363.0.exe |
| SHA256 | `94a82d378f7a5e3e54c9db7d2fb7016af136e14ac0a18dbf0f2f67a36352d141` (= LunarG's https://sdk.lunarg.com/sdk/sha/1.4.363.0/windows/vulkansdk-windows-X64-1.4.363.0.exe.txt) |
| size | 303,082,720 bytes |
| licence | the SDK's own terms (installer `--accept-licenses`); the validation layer is Apache-2.0 |

Install (elevated shell; an administrator's SSH session is one): `powershell -ExecutionPolicy Bypass -File
tools\fetch_vvl_windows.ps1` (default root `C:\gfxhost\VulkanSDK`). The script checks the hash before it runs the
installer. The installer also sets the machine variables `VULKAN_SDK` / `VK_SDK_PATH`, adds `<root>\Bin` to the
machine `Path` and registers its layers as explicit layers in `HKLM\SOFTWARE\Khronos\Vulkan\ExplicitLayers`
(explicit: off unless asked for). Undo: `<root>\1.4.363.0\maintenancetool.exe purge --confirm-command`.

**VC++ runtime (VERIFIED 11-12 on two Win11 boxes):** the 1.4.363.0 layer DLL needs the VC++ runtime 14.40 or
newer. With none, the loader logs `Failed to open dynamic library ...VkLayer_khronos_validation.dll with error 126`
and gfx-host logs `validation layer unavailable (-6)`. With 14.32 (what the SDK's own `Helpers\VC_redist.X64.exe`
installs) every process that enables the layer, vulkaninfo too, dies at vkCreateInstance with 0xC0000005 in
msvcp140.dll (the std::mutex change in 14.40). Fix: a current VC++ 2015-2022 redistributable, or app-local copies of
msvcp140.dll, vcruntime140.dll and vcruntime140_1.dll (14.40+, e.g. the Microsoft-signed ones Edge ships) next to
the exe. Copies next to the layer DLL are not used.

Run with the layer:

    NXGLUE_DEBUG_TEST=validation=log                       (the library enables the layer + its debug messenger;
                                                            the first 500 warnings/errors go to the log as "[vk] ...")
    VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation          (or this alone)
    VK_ADD_LAYER_PATH=C:\gfxhost\VulkanSDK\1.4.363.0\Bin    (not needed while the registry entries exist)
    VK_KHRONOS_VALIDATION_DEBUG_ACTION=VK_DBG_LAYER_ACTION_LOG_MSG
    VK_KHRONOS_VALIDATION_LOG_FILENAME=<run>\vvl.txt        (every message, for counting by VUID)
    VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT=1000      (default 10 per message id)
    VK_KHRONOS_VALIDATION_VALIDATE_SYNC=true                (synchronization validation; much slower)

Count by message id: `Select-String -Path vvl.txt -Pattern "MessageID|VUID-[A-Za-z0-9_-]+"` or, on Linux,
`grep -o "VUID-[A-Za-z0-9_-]*\|SYNC-HAZARD-[A-Z-]*\|UNASSIGNED-[A-Za-z0-9_.-]*" vvl.txt | sort | uniq -c | sort -rn`.
