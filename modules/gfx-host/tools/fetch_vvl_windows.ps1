# fetch_vvl_windows.ps1 [-Root C:\gfxhost\VulkanSDK]: a pinned LunarG Vulkan SDK for Windows, for the Khronos validation
# layer (VK_LAYER_KHRONOS_validation) in test runs. The download is checked against its SHA256 before it runs; the SDK
# installs unattended under -Root\<version> (Bin\VkLayer_khronos_validation.json + .dll). Never commit it.
# Use: VK_ADD_LAYER_PATH=<Root>\<version>\Bin plus NXGLUE_DEBUG_TEST=validation=log (or VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation);
# see docs/WINDOWS.md. Needs an elevated shell (an administrator's SSH session is one).
# Uninstall: <Root>\<version>\maintenancetool.exe purge --confirm-command
param([string]$Root = "C:\gfxhost\VulkanSDK", [string]$Cache = "$env:LOCALAPPDATA\gfxhost-deps")
$ErrorActionPreference = "Stop"
$Ver = "1.4.363.0"   # (2026-09-27)
$Name = "vulkansdk-windows-X64-$Ver.exe"
$Url = "https://sdk.lunarg.com/sdk/download/$Ver/windows/$Name"
$Sha256 = "94a82d378f7a5e3e54c9db7d2fb7016af136e14ac0a18dbf0f2f67a36352d141"  # (= https://sdk.lunarg.com/sdk/sha/<Ver>/windows/<Name>.txt)
New-Item -ItemType Directory -Force $Cache | Out-Null
$exe = Join-Path $Cache $Name
if (-not (Test-Path $exe)) {
  $ProgressPreference = "SilentlyContinue"
  Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile "$exe.part"
  Move-Item -Force "$exe.part" $exe
}
$got = (Get-FileHash -Algorithm SHA256 $exe).Hash.ToLower()
if ($got -ne $Sha256) { Remove-Item $exe; throw "Vulkan SDK download: SHA256 $got, expected $Sha256 (deleted)" }
$dst = Join-Path $Root $Ver
if (-not (Test-Path "$dst\Bin\VkLayer_khronos_validation.json")) {
  $p = Start-Process -FilePath $exe -ArgumentList "--root", $dst, "--accept-licenses", "--default-answer", "--confirm-command", "install" -Wait -PassThru -NoNewWindow
  if ($p.ExitCode -ne 0) { throw "Vulkan SDK installer exit $($p.ExitCode)" }
}
if (-not (Test-Path "$dst\Bin\VkLayer_khronos_validation.json")) { throw "no VkLayer_khronos_validation.json in $dst\Bin" }
# The layer DLL is MSVC-built and needs the VC++ runtime 14.40 or newer (msvcp140.dll, vcruntime140.dll,
# vcruntime140_1.dll). Without one the loader fails it (error 126); with an older one (the SDK's own
# Helpers\VC_redist.X64.exe is 14.32) vkCreateInstance crashes in msvcp140.dll. Either install a current VC++ 2015-2022
# redistributable, or put those three DLLs (14.40+) next to the game's exe for validation runs (docs/WINDOWS.md).
$rt = "$env:SystemRoot\System32\msvcp140.dll"
if (-not (Test-Path $rt) -or [version](Get-Item $rt).VersionInfo.FileVersion -lt [version]"14.40") {
  "vvl: note: system VC++ runtime missing or older than 14.40: put msvcp140 / vcruntime140 / vcruntime140_1 (14.40+) next to the exe"
}
"vvl: Vulkan SDK $Ver -> $dst (VK_ADD_LAYER_PATH=$dst\Bin)"
