# nxglue on Android

nxglue is an independent project. It is not affiliated with, endorsed by or sponsored by Nintendo or any game publisher. Game titles are trademarks of their owners and are listed only to say which games each port supports. nxglue contains no game code or data: you need your own legally obtained dump of each game.

The Android app is one APK, `nxglue-<version>-android-arm64.apk`, from the release page. It is not on a store: you install it yourself ("sideload"). It does not contain any game. It builds each game's library on your own device from your own dump, the first time you add the game.

## What you need

- An arm64 Android device, Android 11 or newer, with Vulkan 1.1 (most handhelds and phones from 2020 on).
- Free space: the app is about 100 MB; each game needs room for your dump plus its built library (a few GB per game).
- Your own dump of each game, copied onto the device's storage (any folder).
- A controller is recommended. Touch controls are being added.

## Install (sideload)

1. Download `nxglue-<version>-android-arm64.apk` from the release page onto the device (or onto a PC).
2. Install it one of two ways:
   - On the device: open the file in a file manager (or the browser's download list). Android asks to allow "Install unknown apps" for that app: allow it once, go back, and tap **Install**.
   - From a PC with USB debugging on: `adb install nxglue-<version>-android-arm64.apk`.
3. Open **nxglue** from the app list.

To check that the file is ours, compare its signing certificate (from a PC with the Android build-tools: `apksigner verify --print-certs nxglue-<version>-android-arm64.apk`). The SHA-256 digest of the signer must be:

`357d4af656aa81f7aaaf58a21cebb5da91a6f7d6b9956b55d1ac7a8bfed917b3`

The release page also lists a SHA256SUMS file for the APK itself.

**Updating:** install the new APK over the old one; your games, saves and settings stay. Every release is signed with the same key, so this always works. If Android says the package conflicts, the APK was not signed by us: do not install it.

## Allow "All files access"

nxglue reads your dump in place, from whichever folder you keep it in, so it asks for **All files access**. Dumps are several GB; copying them into the app would use double the space.

1. The first time you add a game, nxglue opens the Android settings page for this permission. (Or: Settings, Apps, Special app access, **All files access**, nxglue.)
2. Turn **Allow access to manage all files** on, and go back.

Nothing else is read: nxglue opens only the folders you point it at. Saves, settings and mods live in the app's own folder, `Android/data/org.nxglue.app/files`, which you can reach over USB for backups. The game library and caches stay in the app's private storage.

## Add a game

1. Open nxglue: it shows the game list.
2. Tap **Add game** and pick the folder (or file) of your dump. nxglue identifies it from the dump itself (title ID and build ID) and tells you if that version is not supported.
3. The first start builds the game's library on the device. This takes several minutes and warms the phone; keep it plugged in and let it finish. Later starts are fast.

Games you add can also be pinned to the home screen as their own launcher entry.

## Picking a GPU driver (Turnip or MaliSX2)

By default nxglue uses the driver that came with your device. On many devices a newer community driver runs better, so the app lets you swap one in:

- **Adreno devices (Snapdragon):** a **Turnip** build, packaged as an adrenotools driver pack.
- **Mali devices:** a **MaliSX2** driver pack.

A driver pack is a zip file holding a `meta.json` and the driver library. We do not ship drivers: you get one from a source you trust and put it on the device.

1. In nxglue open **Settings**, then the **GPU driver** row. It lists **System** and every pack you added.
2. Choose **Add driver**, then pick the pack's zip. nxglue copies it into its own store and checks it.
3. Pick the pack in the list. The choice takes effect the next time the game starts.

If a pack fails to load, nxglue switches back to the system driver at once and shows a notice; if it crashes before the first frame, the system driver is used from the next start. To go back yourself, pick **System**, or **Remove** a pack from its entry.

Driver packs are code that runs inside nxglue: use only packs from authors you trust.

## Temperature and battery

Handhelds get hot while the first build runs and while playing. nxglue shows the device's thermal state; if it reports "severe", take a break. Charging while playing is fine on devices with charge bypass; otherwise expect the battery to warm up.

## Games

The games each port supports, with title ID and version, are in [ports/GAMES.md](../ports/GAMES.md) (under the same not-affiliated notice as above). The release notes of each version say which of them run on Android in that release.

## Problems

- *"App not installed" / signature conflict:* uninstall any older test build of nxglue (`org.nxglue.app`) first, or use the APK from the official release page.
- *The game list is empty / "needs All files access":* see the permission steps above.
- *Black screen after picking a driver:* start nxglue again; it falls back to the system driver by itself. Remove the pack if it keeps failing.
- *The app is killed during the build:* keep the screen on and nxglue in the foreground; on devices with aggressive battery savers, exempt nxglue from battery optimisation.
