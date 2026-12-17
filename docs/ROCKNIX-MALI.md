# nxglue on ROCKNIX with a Mali GPU (RK3588)

nxglue is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo, Arm, Rockchip, the ROCKNIX project or the MaliSX2 project.

This page is for RK3588 handhelds and boards (Mali-G610) running ROCKNIX. It covers:

- which ROCKNIX builds can run nxglue
- how to add the MaliSX2 Vulkan driver where the system driver is too old
- how to check which driver nxglue is using

Draft, 2026-12-15. Each fact has a tag:

- **[VERIFIED]**: checked on our boards. The tag names the board: a Radxa Rock 5 or an Indiedroid Nova, both RK3588.
- **[UNVERIFIED]**: not checked yet. Treat it as a best guess.

## Which driver you need

nxglue needs a Vulkan driver with these features:

- timeline semaphores
- buffer device address
- 16-bit storage access
- dynamic rendering
- synchronization2
- extended dynamic state 1 and 2

On ROCKNIX for RK3588 you may meet three Vulkan drivers:

| Driver | What it is | Runs nxglue | Notes |
|---|---|---|---|
| libmali g29p1 | Arm's own driver, Vulkan 1.4 | yes [VERIFIED, Nova] | The fastest on RK3588. It needs a kernel with the matching kbase driver (g29p1). |
| MaliSX2 0.7.1 or newer | An open (MIT) Vulkan 1.3 driver for Arm's kbase kernel driver, built on Mesa | yes [VERIFIED, Nova; driver loads on Rock 5] | Uses more GPU time than libmali g29p1 but less CPU. Use it where the system libmali is too old. |
| libmali g6p0 | The Vulkan libmali in the stock ROCKNIX release 20261202 | **no** [VERIFIED, Nova] | Vulkan 1.2, and 4 of the needed features are missing. nxglue stops with `FATAL: no usable Vulkan device: ... missing VK_KHR_dynamic_rendering, VK_KHR_synchronization2, VK_EXT_extended_dynamic_state, VK_EXT_extended_dynamic_state2`. |

MaliSX2 and libmali run only on Arm's **kbase** kernel driver. ROCKNIX uses it on RK3588: it is part of the Rockchip vendor kernel, and its device node is `/dev/mali0`.

Neither runs on the mainline **Panthor** kernel driver. Batocera and other mainline-kernel systems use Panthor, with Mesa's PanVK as the Vulkan driver. nxglue runs on PanVK, but too slowly on RK3588 to be playable, so this page does not cover it.

## Which ROCKNIX builds

| ROCKNIX build | Kernel Mali driver | Vulkan libmali | nxglue with the system driver | nxglue with MaliSX2 |
|---|---|---|---|---|
| Release 20261202 (image 20261201), RK3588 | kbase g21p0 (CSF interface 1.22), Linux 6.1.75 [VERIFIED from the release image] | g6p0 [VERIFIED from the release image] | no [VERIFIED, Nova] | expected to work, **[UNVERIFIED]**: MaliSX2 needs CSF interface 1.20 or newer, and this kernel has 1.22, but we have not booted it yet |
| Nightly 20261214, RK3588 | kbase g21p0 (CSF 1.22), Linux 6.1.75 [VERIFIED from the image] | g29p1 [VERIFIED from the image] | **[UNVERIFIED]**: nobody has tried the g29p1 libmali on a g21p0 kernel driver | as for the release, **[UNVERIFIED]** |
| Builds with the g29p1 kernel driver (ROCKNIX `next` moves RK3588 to g29p1) | kbase g29p1 (CSF 1.30) | g29p1 | yes [VERIFIED: Nova on vendor kernel 6.1.172; Rock 5 on 6.1.75 with kbase g29p1-12eac0] | yes [VERIFIED, Nova: games run; Rock 5: driver loads, vulkaninfo below] |

The stock RK3588 release has device trees for three handhelds only [VERIFIED from the release image]:

- GameForce Ace
- Retro Lite CM5
- RetroLED CM5

Boards such as the Radxa Rock 5 or the Indiedroid Nova need a ROCKNIX build made for them.

### Find out what your system has

Run these over SSH or in the ROCKNIX terminal [VERIFIED, Rock 5]:

```
uname -r                                        # kernel version
cat /sys/class/misc/mali0/device/gpuinfo        # "No such file": not a kbase kernel, so neither MaliSX2 nor libmali runs
dmesg | grep "Kernel DDK version"               # the kbase driver version, e.g. g29p1-12eac0 or g21p0-01eac0
ls /usr/lib/libmali-valhall-*                   # the libmali version, e.g. libmali-valhall-g610-g29p1.so
vulkaninfo --summary 2>/dev/null | grep -E "apiVersion|deviceName|driverInfo"
```

Rock 5 on a g29p1 build, for example:

```
Mali-G610 4 cores r0p0 0x0A080607
[   11.909900] mali fb000000.gpu: Kernel DDK version g29p1-12eac0
/usr/lib/libmali-valhall-g610-g29p1.so
	apiVersion         = 1.4.305
	deviceName         = Mali-G610
	driverInfo         = v1.g29p1-11eac1.528caf8643955a60261c5636fa191232
```

If `driverInfo` starts with `v1.g29p1`, you need nothing else. If it starts with `v1.g6p0`, or the API version is 1.2, install MaliSX2.

## Install MaliSX2

MaliSX2 is a separate project with its own releases: https://github.com/bmdhacks/malisx2 (MIT licence). nxglue does not ship it.

Use release 0.7.1 or newer. Older releases lack things nxglue uses on the Mali-G610; for example, native block-compressed (BC) textures arrived in 0.7.1.

1. From the project's release page, download `malisx2-<version>-aarch64.tar.gz` and its `.sha256` file. Copy both to `/storage` on the device, over the network share or with `scp`.
2. Check the files and unpack them. The package is built to live in `/storage/malisx2/<version>/`, and its driver file (`malisx2_icd.aarch64.json`) already names that folder. Commands [VERIFIED, Rock 5, 0.7.1]:

```
cd /storage
sha256sum -c malisx2-0.7.1-aarch64.tar.gz.sha256      # must say OK
tar xzf malisx2-0.7.1-aarch64.tar.gz -C /storage      # makes /storage/malisx2/0.7.1/
cd /storage/malisx2/0.7.1 && sha256sum -c SHA256SUMS  # every file must say OK
```

Nothing in the system changes. The driver is used only by programs you start with it (next section). To remove it, delete `/storage/malisx2/<version>`.

## Run nxglue with MaliSX2

### Today: one variable, set for each run

You pick the driver for one run with the Vulkan loader's own variable, or with the package's wrapper script, which sets that variable for the one program it starts:

```
# one run, with the loader variable
VK_DRIVER_FILES=/storage/malisx2/0.7.1/malisx2_icd.aarch64.json ./nxglue --port <code>

# the same, with the package's wrapper
/storage/malisx2/0.7.1/run-with-malisx2.sh -- ./nxglue --port <code>

# what the wrapper would use (no game run)
/storage/malisx2/0.7.1/run-with-malisx2.sh --check
```

The variable and `--check` are [VERIFIED, Rock 5]. A full game run with the variable is [VERIFIED, Nova].

Your game launcher can do the same: put `VK_DRIVER_FILES=/storage/malisx2/<version>/malisx2_icd.aarch64.json` in front of its `nxglue --port <code>` line, or start that line through `run-with-malisx2.sh --`.

There is one catch with launchers made by our launcher tool with its libmali option. On ROCKNIX, such a launcher points the loader at `/storage/libmali-g29/` whenever that folder exists, and that replaces any `VK_DRIVER_FILES` you set before it. On such a system, start `nxglue` directly as shown above to use MaliSX2 [VERIFIED by reading the launcher template].

### Coming: a driver setting [UNVERIFIED: not in a release yet]

nxglue is getting a driver store, with a `[video] driver` setting: `system`, or a stored driver. On Linux:

- An unpacked MaliSX2 folder dropped into `~/.local/share/nxglue/vulkan-drivers/` will be added to the store and listed in the settings menu.
- nxglue will load the chosen driver itself, with no environment variable.
- A launcher will be able to pass `--set video.driver=<id>`.
- If the stored driver finds no GPU (for example on a Panthor kernel), nxglue falls back to the system driver.

This page will be updated when the setting ships.

## Check which driver nxglue uses

1. **The driver itself.** Give `vulkaninfo --summary` the same variable, and it shows the device and driver [VERIFIED, Rock 5]:

   ```
   VK_DRIVER_FILES=/storage/malisx2/0.7.1/malisx2_icd.aarch64.json vulkaninfo --summary 2>/dev/null | grep -E "apiVersion|deviceName|driverInfo"
   	apiVersion         = 1.3.368
   	deviceName         = Mali-G610 MC4
   	driverInfo         = v1.r44p1-malisx2.0.7.1.saa444b58f8fc
   ```

   For MaliSX2, `driverInfo` contains `malisx2`. For libmali g29p1, it starts with `v1.g29p1-`.

2. **nxglue's own log.** At start, nxglue writes the driver it found for each GPU, and whether it can use it [VERIFIED, Nova, game log]:

   ```
   [vk] gpu 0: Mali-G610 MC4, integrated, vendor 0x13b5, driver Mali-G610 MC4 v1.r44p1-malisx2.0.7.1.saa444b58f8fc (0xb001000)
   [vk] gpu 0: Mali-G610 MC4 (api 1.3.368): usable; SPIR-V 1.6 (Vulkan 1.3 core)
   ```

   The log is in the `logs/` folder of nxglue's data folder. A device that is `not usable` has its missing features named on that line.

3. **Launcher check.** A launcher made by our launcher tool has a `--check` option. It runs no game. It checks:

   - the binary
   - the settings file
   - that the data and log folders can be written
   - that Vulkan sees the intended GPU

   Its last line is one of:

   - `launcher-check OK`
   - `launcher-check FAIL <reason>`
   - `launcher-check NODISPLAY <reason>`: everything else is right, but there is no screen session now.

## Known limits

- **Speed.** MaliSX2 0.7.1 takes about 1.4x the GPU time of libmali g29p1. ctoad at 1280x720 output, uncapped:

  | Driver | GPU time per frame (ms) | Frame rate (fps) |
  |---|---|---|
  | libmali g29p1 | 19.0 | 52.2 |
  | MaliSX2 0.7.1 | 27.2 | 35.2 |

  [VERIFIED, Nova on the ROCKNIX vendor kernel: GPU up to 1000 MHz at 825 mV, A76 at 2352 MHz and 1.0 V.] Where libmali g29p1 runs, use it. MaliSX2 is for systems whose libmali is too old.
- **No transform feedback.** MaliSX2 0.7.1 does not offer `VK_EXT_transform_feedback`. A port that needs it may lose those effects or fail to start. [UNVERIFIED: which ports are affected is still being measured.]
- **Fewer multisample counts and vertex bindings.** MaliSX2 offers 1 and 4 samples (libmali: 1, 4, 8 and 16) and 16 vertex input bindings (libmali: 32). nxglue works within both limits [VERIFIED for ctoad, Nova].
- **Kernel version.** MaliSX2 needs Arm's kbase driver with CSF interface 1.20 or newer. We have verified it on CSF 1.30 kernels, but not on the stock release's 1.22 [UNVERIFIED].
- **Panthor / Batocera.** MaliSX2 finds no GPU there, because there is no `/dev/mali0`.
- **Other Mali GPUs.** MaliSX2 supports other kbase Mali GPUs too (G52, G57, G610, G710 and more). We have tested only the Mali-G610 on RK3588.

## Getting help

When you report a problem, include:

- the output of the checks under "Find out what your system has"
- `vulkaninfo --summary`
- the `[vk] gpu` lines from nxglue's log

Problems with MaliSX2 itself go to the MaliSX2 project.
